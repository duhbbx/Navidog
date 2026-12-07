#include "quesail/hive_catalog.hpp"
#include "quesail/transwarp_catalog.hpp"
#include "quesail/package_design.hpp"
#include "quesail/sequence_design.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/source_design.hpp"
#include "quesail/sql.hpp"
#include "table_design_internal.hpp"
#include <QMap>
#include <algorithm>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>

namespace quesail {
namespace {
constexpr auto hive=DatabaseKind::Hive;

[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QueryResult run(Database& db,const QString& sql,const Cancellation& cancel,int maxRows=10000) {
    auto result=db.execute(sql,{maxRows,24*1024*1024,1024*1024},cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("Hive 目录或定义超过完整读取上限。");
    return result;
}

QString hiveSchema(const ConnectionProfile& profile,const CatalogNode& node) {
    if (!node.schema.isEmpty()) return node.schema;
    return profile.database.isEmpty() ? QString("default") : profile.database;
}

QString qualified(const ConnectionProfile& profile,const CatalogNode& node) {
    const auto schema=hiveSchema(profile,node);
    if (schema.contains(QChar(0)) || node.object.isEmpty() || node.object.contains(QChar(0)))
        fail("Hive 对象名称不完整。");
    return quoteIdentifier(schema,profile.driver)+'.'+quoteIdentifier(node.object,profile.driver);
}

void readPrimaryKey(Database& db,TableDefinition& table,const Cancellation& cancel) {
    const auto result=db.jdbcMetadata(JdbcMetadata::PrimaryKeys,table.node.schema,table.node.object,
        {4096,4*1024*1024,4096},cancel);
    if (cancel->load() || result.cancelled) fail("操作已停止。");
    if (!result.error.isEmpty()) {
        table.node.tableProperties["hivePrimaryKeyNotice"]=result.error;
        return;
    }
    const auto name=result.columns.indexOf("COLUMN_NAME");
    const auto position=result.columns.indexOf("KEY_SEQ");
    const auto constraint=result.columns.indexOf("PK_NAME");
    if (result.truncated || result.cellTruncated || (!result.rows.isEmpty() &&
        (name<0 || position<0 || constraint<0))) fail("Hive 主键目录未完整返回。");
    for (const auto& row:result.rows) {
        const auto found=std::find_if(table.columns.begin(),table.columns.end(),[&](const auto& column) {
            return column.name.compare(row.value(name).toString(),Qt::CaseInsensitive)==0;
        });
        if (found==table.columns.end() || row.value(position).toInt()<1)
            fail("Hive 主键与表字段不一致。");
        found->primaryKey=row.value(position).toInt();
        table.primaryKeyName=row.value(constraint).toString();
    }
}

void readFormattedConstraints(TableDefinition& table,const QueryResult& details) {
    enum class Section { None, Primary, Foreign, Unique, Default, NotNull, Check };
    auto section=Section::None;
    QString constraint;
    QMap<QString,TableObject> objects;
    QMap<QString,QMap<int,QPair<QString,QString>>> foreignColumns;
    QMap<QString,QMap<int,QString>> uniqueColumns;
    int primaryPosition=0;
    QVariantMap notNullNames;
    const auto field=[&](const QString& name)->TableColumn& {
        const auto found=std::find_if(table.columns.begin(),table.columns.end(),[&](const auto& c){
            return c.name.compare(name,Qt::CaseInsensitive)==0;
        });
        if (found==table.columns.end()) fail("Hive 约束目录与字段不一致。");
        return *found;
    };
    const auto textAfter=[](const QString& value,const QString& label) {
        return value.startsWith(label,Qt::CaseInsensitive) ? value.mid(label.size()).trimmed() : QString{};
    };
    for (const auto& row:details.rows) {
        const auto first=row.value(0).toString().trimmed();
        const auto second=row.value(1).toString().trimmed();
        const auto third=row.value(2).toString().trimmed();
        if (first.startsWith('#')) {
            constraint.clear();
            if (first=="# Primary Key") section=Section::Primary;
            else if (first=="# Foreign Keys") section=Section::Foreign;
            else if (first=="# Unique Constraints") section=Section::Unique;
            else if (first=="# Default Constraints") section=Section::Default;
            else if (first=="# Not Null Constraints") section=Section::NotNull;
            else if (first=="# Check Constraints") section=Section::Check;
            else section=Section::None;
            continue;
        }
        if (section==Section::None) continue;
        if (first=="Constraint Name:") {
            constraint=second;
            if (section==Section::Primary) table.primaryKeyName=constraint;
            continue;
        }
        if (constraint.isEmpty()) continue;
        if (section==Section::Primary && first=="Column Name:") {
            field(second).primaryKey=++primaryPosition;
        } else if (section==Section::NotNull && first=="Column Name:") {
            auto& column=field(second);
            column.nullable=false;
            notNullNames[column.name]=constraint;
        } else if (section==Section::Default && first.startsWith("Column Name:")) {
            auto& column=field(textAfter(first,"Column Name:"));
            column.defaultConstraint=constraint;
            column.defaultExpression=textAfter(second,"Default Value:");
        } else if (section==Section::Check && first.startsWith("Column Name:")) {
            auto& rule=objects[constraint];
            rule.kind=TableObjectKind::Check;
            rule.originalName=rule.name=constraint;
            rule.expression=textAfter(second,"Check Value:");
        } else if (section==Section::Unique && first.startsWith("Column Name:")) {
            auto& rule=objects[constraint];
            rule.kind=TableObjectKind::Index;
            rule.originalName=rule.name=constraint;
            rule.constraint=rule.unique=true;
            const auto position=textAfter(second,"Key Sequence:").toInt();
            if (position<1) fail("Hive 唯一约束的字段顺序不完整。");
            uniqueColumns[constraint][position]=field(textAfter(first,"Column Name:")).name;
        } else if (section==Section::Foreign && first.startsWith("Parent Column Name:")) {
            auto& rule=objects[constraint];
            rule.kind=TableObjectKind::ForeignKey;
            rule.originalName=rule.name=constraint;
            const auto parent=textAfter(first,"Parent Column Name:").split('.');
            const auto local=textAfter(second,"Column Name:");
            const auto sequence=textAfter(third,"Key Sequence:").toInt();
            if (parent.size()!=3 || sequence<1 || local.isEmpty()) {
                rule.protectedReason="Hive 外键文本目录未返回可唯一识别的引用字段。";
                continue;
            }
            rule.referenceSchema=parent[0];
            rule.referenceTable=parent[1];
            foreignColumns[constraint][sequence]={field(local).name,parent[2]};
        }
    }
    table.node.tableProperties["hiveNotNullConstraints"]=notNullNames;
    for (auto rule:objects) {
        const auto& order=foreignColumns[rule.name];
        for (const auto& [column,referenced]:order) {
            rule.columns<<column;
            rule.referenceColumns<<referenced;
        }
        if (rule.kind==TableObjectKind::Index) {
            const auto& fields=uniqueColumns[rule.name];
            for (const auto& name:fields) rule.columns<<name;
            rule.expression=formatIdentifierList(rule.columns,hive);
        }
        if (rule.kind==TableObjectKind::ForeignKey && order.isEmpty())
            rule.protectedReason="Hive 外键定义未完整返回。";
        table.objects<<std::move(rule);
    }
}

void readFormatted(TableDefinition& table,const QueryResult& details) {
    enum class Section { Columns, Partitions, Details };
    auto section=Section::Columns;
    QStringList partitions;
    for (const auto& row:details.rows) {
        const auto label=row.value(0).toString().trimmed();
        const auto value=row.value(1).toString().trimmed();
        if (label.startsWith("# Partition Information",Qt::CaseInsensitive)) section=Section::Partitions;
        else if (label.startsWith("# Detailed Table Information",Qt::CaseInsensitive)) section=Section::Details;
        if (label.isEmpty() || label.startsWith('#') || value.isEmpty()) continue;
        if (section==Section::Details) {
            auto key=label;
            if (key.endsWith(':')) key.chop(1);
            table.node.tableProperties[key.toLower()]=value;
            continue;
        }
        const auto found=std::find_if(table.columns.begin(),table.columns.end(),[&](const auto& column) {
            return column.name.compare(label,Qt::CaseInsensitive)==0;
        });
        if (found!=table.columns.end()) continue;
        TableColumn column;
        column.name=column.originalName=label;
        column.type=value;
        column.comment=row.value(2).toString();
        if (section==Section::Partitions) {
            partitions<<label;
            column.protectedReason="使用 Hive 分区管理维护该字段。";
        }
        table.columns<<std::move(column);
    }
    table.node.tableProperties["hivePartitionColumns"]=partitions;
    auto bucketing=table.node.tableProperties.value("bucket columns").toString().trimmed();
    if (bucketing.startsWith('[') && bucketing.endsWith(']')) bucketing=bucketing.mid(1,bucketing.size()-2);
    auto bucketColumns=bucketing.split(',',Qt::SkipEmptyParts);
    for (auto& name:bucketColumns) name=name.trimmed();
    table.node.tableProperties["hiveBucketColumns"]=bucketColumns;
    table.node.detail=table.node.tableProperties.value("table type").toString();
    table.node.key=table.node.tableProperties.value("createtime",table.node.tableProperties.value("create time")).toString();
    const auto storage=table.node.tableProperties.value("inputformat").toString();
    if (storage.contains("Orc",Qt::CaseInsensitive)) table.engine="ORC";
    if (storage.contains("Parquet",Qt::CaseInsensitive)) table.engine="PARQUET";
    table.comment=table.node.tableProperties.value("comment",table.node.comment).toString();
}
}

QString hiveSqlLiteral(QString value) {
    value.replace("\\","\\\\").replace("'","\\'").replace("\n","\\n").replace("\r","\\r").replace("\t","\\t");
    return "'"+value+"'";
}

QString hiveDefinitionText(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                           const Cancellation& cancel) {
    const auto name=qualified(profile,node);
    const bool materialized=node.kind=="materializedView";
    const bool argoV2=profile.driver==DatabaseKind::ArgoDb && node.tableProperties.value("argoMaterializedV2").toBool();
    try {
        const auto rows=run(db,"SHOW CREATE TABLE "+name,cancel,10000);
        QStringList lines;
        for (const auto& row:rows.rows) lines<<row.value(0).toString();
        const auto ddl=lines.join('\n').trimmed();
        if (argoV2 && ddl.startsWith("CREATE VIEW",Qt::CaseInsensitive) &&
            QRegularExpression("\\bWITH\\s+MATERIALIZED\\b",QRegularExpression::CaseInsensitiveOption).match(ddl).hasMatch())
            return ddl;
        if (ddl.startsWith(materialized ? "CREATE MATERIALIZED VIEW" : "CREATE",Qt::CaseInsensitive)) return ddl;
        if (!materialized) fail("HiveServer2 未返回完整 CREATE 定义。");
    } catch (const std::exception&) {
        if (!materialized || cancel->load()) throw;
    }
    const auto rows=run(db,"DESCRIBE FORMATTED "+name,cancel);
    TableDefinition metadata;
    metadata.node=node;
    readFormatted(metadata,rows);
    const auto& options=metadata.node.tableProperties;
    const auto query=options.value("expanded query",options.value("original query")).toString().trimmed();
    const auto bytes=query.toUtf8();
    std::string diagnostic;
    if (!query.startsWith("SELECT",Qt::CaseInsensitive) && !query.startsWith("WITH",Qt::CaseInsensitive))
        fail("HiveServer2 未返回完整物化视图查询。");
    if (!sql::isSingleStatement({bytes.constData(),std::size_t(bytes.size())},sql::Dialect::SparkSql,diagnostic))
        fail("Hive 物化视图查询无法安全还原。");
    if (argoV2) fail("服务端仅返回查询正文，无法无损还原 ArgoDB 物化视图 2.0 的存储和刷新定义。");
    if (!QStringList{"ORC","PARQUET"}.contains(metadata.engine) ||
        !options.value("hiveBucketColumns").toStringList().isEmpty())
        fail("HiveServer2 未返回此物化视图完整的存储定义。");
    auto ddl="CREATE MATERIALIZED VIEW "+name;
    if (options.value("rewrite enabled").toString().compare("No",Qt::CaseInsensitive)==0) ddl+=" DISABLE REWRITE";
    if (!metadata.comment.isEmpty()) ddl+=" COMMENT "+hiveSqlLiteral(metadata.comment);
    const auto partitions=options.value("hivePartitionColumns").toStringList();
    if (!partitions.isEmpty()) ddl+=" PARTITIONED ON ("+formatIdentifierList(partitions,hive)+")";
    ddl+=" STORED AS "+metadata.engine;
    const auto location=options.value("location").toString();
    if (!location.isEmpty()) ddl+=" LOCATION "+hiveSqlLiteral(location);
    return ddl+" AS\n"+query;
}

SourceDefinition readHiveSource(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                                 const Cancellation& cancel) {
    SourceDefinition source;
    source.exists=true;
    source.node=node;
    source.node.schema=hiveSchema(profile,node);
    if (node.kind!="function") {
        source.sql=hiveDefinitionText(db,profile,source.node,cancel);
        if (node.kind=="materializedView") {
            source.creationContext["readOnlyDefinition"]=true;
            source.creationContext["readOnlyReason"]="Hive 物化视图可以重建数据并切换查询重写。修改查询需创建新物化视图。";
        }
        return source;
    }
    const auto names=loadHiveObjectCatalog(db,profile,CatalogNode{"functions",{},node.database,source.node.schema},cancel);
    if (std::none_of(names.nodes.cbegin(),names.nodes.cend(),[&](const auto& entry){
        return entry.object.compare(node.object,Qt::CaseInsensitive)==0;
    })) fail("Hive 函数不在所选 Schema 的持久函数目录中。");
    const auto rows=run(db,"DESCRIBE FUNCTION EXTENDED "+qualified(profile,source.node),cancel,256);
    QString javaClass,nativeType;
    QStringList jars,notes;
    bool allResourcesKnown=true;
    for (const auto& row:rows.rows) {
        const auto line=row.value(0).toString().trimmed();
        if (line.startsWith("Function class:")) javaClass=line.mid(15).trimmed();
        else if (line.startsWith("Function type:")) nativeType=line.mid(14).trimmed();
        else if (line.startsWith("Resource:")) {
            const auto uri=line.mid(9).trimmed();
            if (uri.section('?',0,0).endsWith(".jar",Qt::CaseInsensitive)) jars<<"JAR "+hiveSqlLiteral(uri);
            else allResourcesKnown=false;
        } else if (!line.isEmpty()) notes<<line;
    }
    source.creationContext["javaClass"]=javaClass;
    source.creationContext["description"]=notes.join('\n');
    if (javaClass.isEmpty() || !allResourcesKnown || nativeType.compare("PERSISTENT",Qt::CaseInsensitive)!=0) {
        source.sql=notes.join('\n');
        source.creationContext["readOnlyDefinition"]=true;
        source.creationContext["readOnlyReason"]="HiveServer2 没有返回可完整重建的函数注册定义。";
        return source;
    }
    source.sql="CREATE FUNCTION "+qualified(profile,source.node)+" AS "+hiveSqlLiteral(javaClass)+
        (jars.isEmpty() ? QString{} : " USING "+jars.join(", "))+";";
    return source;
}

TableDefinition readHiveTable(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                              const Cancellation& cancel,bool details) {
    TableDefinition table;
    table.exists=true;
    table.node=node;
    table.node.schema=hiveSchema(profile,node);
    table.node.database=profile.database;
    const auto description=run(db,"DESCRIBE FORMATTED "+qualified(profile,table.node),cancel);
    readFormatted(table,description);
    readFormattedConstraints(table,description);
    if (table.columns.isEmpty()) fail("HiveServer2 未返回字段目录。");
    if (!node.key.isEmpty() && !table.node.key.isEmpty() && node.key!=table.node.key)
        fail("Hive 表已经变化，请刷新目录。");
    if (node.kind=="table" && (profile.driver==hive || usesTranswarpWarehouse(profile.driver)) &&
        table.primaryKeyName.isEmpty()) readPrimaryKey(db,table,cancel);
    if (node.kind=="table" && profile.driver==hive) {
        const auto properties=run(db,"SHOW TBLPROPERTIES "+qualified(profile,table.node),cancel);
        for (const auto& row:properties.rows) {
            const auto key=row.value(0).toString().trimmed().toLower();
            if (key=="transactional" || key=="transactional_properties" || key=="external")
                table.node.tableProperties[key]=row.value(1);
        }
    }
    if (details) table.rawSql=hiveDefinitionText(db,profile,table.node,cancel);
    else table.objects.clear();
    table.detailsLoaded=details;
    return table;
}

CatalogResult loadHiveObjectCatalog(Database& db,const ConnectionProfile& profile,const CatalogNode& parent,
                                    const Cancellation& cancel) {
    CatalogResult result;
    const auto schema=hiveSchema(profile,parent);
    const auto q=quoteIdentifier(schema,profile.driver);
    const auto node=[&](const QString& kind,const QString& name,bool expandable=true) {
        auto child=parent;
        child.kind=kind;
        child.name=name;
        child.schema=schema;
        child.expandable=expandable;
        if (kind=="table" || kind=="view" || kind=="materializedView" || kind=="function") child.object=name;
        return child;
    };
    if (parent.kind=="connection") {
        for (const auto& row:run(db,"SHOW DATABASES",cancel).rows) {
            const auto name=row.value(0).toString();
            if (name.isEmpty()) continue;
            auto current=node("schema",name);
            current.schema=name;
            result.nodes<<std::move(current);
        }
    } else if (parent.kind=="schema") {
        result.nodes<<node("tables","表")<<node("views","视图")<<node("materializedViews","物化视图")<<node("functions","函数");
    } else if (parent.kind=="tables" || parent.kind=="views") {
        const auto rows=db.jdbcMetadata(JdbcMetadata::Tables,schema,{}, {10000,16*1024*1024,16384},cancel);
        result.cancelled=rows.cancelled || cancel->load();
        result.error=rows.error;
        result.truncated=rows.truncated || rows.cellTruncated;
        if (result.cancelled || !result.error.isEmpty()) return result;
        const auto schemaColumn=rows.columns.indexOf("TABLE_SCHEM");
        const auto nameColumn=rows.columns.indexOf("TABLE_NAME");
        const auto typeColumn=rows.columns.indexOf("TABLE_TYPE");
        const auto comments=rows.columns.indexOf("REMARKS");
        if (schemaColumn<0 || nameColumn<0 || typeColumn<0) fail("HiveServer2 未返回关系目录标识。");
        for (const auto& row:rows.rows) {
            if (row.value(schemaColumn).toString().compare(schema,Qt::CaseInsensitive)!=0) continue;
            const auto type=row.value(typeColumn).toString().toUpper();
            if (type.contains("MATERIALIZED")) continue;
            const bool view=type.contains("VIEW");
            const auto name=row.value(nameColumn).toString();
            if (name.isEmpty() || view!=(parent.kind=="views")) continue;
            auto current=node(view ? "view" : "table",name);
            current.detail=type;
            current.comment=row.value(comments).toString();
            result.nodes<<std::move(current);
        }
    } else if (parent.kind=="materializedViews") {
        for (const auto& row:run(db,"SHOW MATERIALIZED VIEWS IN "+q,cancel).rows) {
            const auto name=row.value(0).toString();
            if (name.isEmpty()) continue;
            auto current=node("materializedView",name);
            current.detail=row.value(1).toString();
            current.tableProperties["refresh_mode"]=row.value(2);
            result.nodes<<std::move(current);
        }
    } else if (parent.kind=="functions") {
        const auto prefix=schema+'.';
        for (const auto& row:run(db,"SHOW FUNCTIONS",cancel).rows) {
            const auto value=row.value(0).toString();
            if (!value.startsWith(prefix,Qt::CaseInsensitive)) continue;
            result.nodes<<node("function",value.mid(prefix.size()),false);
        }
    } else if (parent.kind=="table" || parent.kind=="view" || parent.kind=="materializedView") {
        result.nodes<<node("columns","字段");
        if (parent.kind=="table") {
            const auto definition=readHiveTable(db,profile,parent,cancel,false);
            if (!definition.node.tableProperties.value("hivePartitionColumns").toStringList().isEmpty())
                result.nodes<<node("hivePartitions","分区");
            result.nodes<<node("indexes","键约束")<<node("foreignKeys","外键")<<node("checks","检查");
        }
        for (auto& child:result.nodes) child.tableProperties["hiveParentKind"]=parent.kind;
    } else if (parent.kind=="columns" || parent.kind=="indexes" || parent.kind=="foreignKeys" || parent.kind=="checks") {
        auto relation=parent;
        relation.kind=parent.tableProperties.value("hiveParentKind","table").toString();
        if (!QStringList{"table","view","materializedView"}.contains(relation.kind)) relation.kind="table";
        const auto definition=readHiveTable(db,profile,relation,cancel,parent.kind!="columns");
        if (parent.kind=="columns") {
            for (const auto& field:definition.columns) {
                auto current=node("column",field.name,false);
                current.detail=field.type;
                current.comment=field.comment;
                result.nodes<<std::move(current);
            }
        } else {
            if (parent.kind=="indexes" && !definition.primaryKeyName.isEmpty())
                result.nodes<<node("primaryKey",definition.primaryKeyName,false);
            for (const auto& object:definition.objects) {
                if ((object.kind==TableObjectKind::ForeignKey && parent.kind=="foreignKeys") ||
                    (object.kind==TableObjectKind::Check && parent.kind=="checks") ||
                    (object.kind==TableObjectKind::Index && parent.kind=="indexes"))
                    result.nodes<<node(tableObjectKindKey(object.kind),object.name,false);
            }
        }
    } else if (parent.kind=="hivePartitions") {
        for (const auto& row:run(db,"SHOW PARTITIONS "+qualified(profile,parent),cancel).rows)
            if (!row.value(0).toString().isEmpty()) result.nodes<<node("hivePartition",row.value(0).toString(),false);
    }
    return result;
}
MetadataSnapshot collectHiveMetadata(Database& db,const ConnectionProfile& profile,const QString& selectedSchema,
                                     const Cancellation& cancel,bool definitions) {
    MetadataSnapshot snapshot;
    snapshot.profileId=profile.id;
    snapshot.identity=metadataIdentity(profile);
    snapshot.driver=profile.driver;
    snapshot.serverVersion=db.serverVersion();
    snapshot.caseSensitive=false;
    snapshot.database=profile.database;
    snapshot.schema=selectedSchema;
    snapshot.key=metadataKey(profile,profile.database,selectedSchema);
    snapshot.definitionsRead=definitions;
    snapshot.commentsRead=true;
    snapshot.tablesComplete=snapshot.columnsComplete=snapshot.routinesComplete=snapshot.commentsComplete=true;
    snapshot.definitionsComplete=definitions;
    const auto add=[&](const CatalogNode& node)->MetadataObject& {
        if (snapshot.objects.size()>=20000) fail("Hive 目录超过上限，请选择单个 Schema。");
        MetadataObject object;
        object.kind=node.kind;
        object.database=profile.database;
        object.schema=node.schema;
        object.name=node.name;
        object.comments=node.comment;
        object.type=node.detail;
        object.key=metadataObjectFingerprint(node.kind,node.schema,node.object.isEmpty() ? node.name : node.object);
        snapshot.objects<<std::move(object);
        return snapshot.objects.last();
    };
    CatalogNode root;
    const auto databases=loadHiveObjectCatalog(db,profile,root,cancel);
    const auto appendWarning=[&](const std::exception& e) {
        if (cancel->load()) fail("操作已停止。");
        if (snapshot.objectWarning.isEmpty()) snapshot.objectWarning=QString::fromUtf8(e.what());
    };
    for (auto schema:databases.nodes) {
        if (!selectedSchema.isEmpty() && selectedSchema.compare(schema.schema,Qt::CaseInsensitive)!=0) continue;
        add(schema);
        for (auto group:loadHiveObjectCatalog(db,profile,schema,cancel).nodes) {
            try {
                const auto objects=loadHiveObjectCatalog(db,profile,group,cancel);
                if (!objects.error.isEmpty()) fail(objects.error);
                if (objects.truncated || objects.cancelled) fail("Hive 搜索目录未完整读取。");
                for (const auto& item:objects.nodes) {
                    auto& object=add(item);
                    if (item.kind=="function") {
                        if (definitions) {
                            try {
                                const auto info=run(db,"DESCRIBE FUNCTION EXTENDED "+qualified(profile,item),cancel,256);
                                QStringList lines;
                                for (const auto& row:info.rows) lines<<row.value(0).toString();
                                object.definition=lines.join('\n');
                            } catch (const std::exception& e) {
                                appendWarning(e);
                                snapshot.definitionsComplete=false;
                            }
                        }
                        continue;
                    }
                    try {
                        const auto structure=readHiveTable(db,profile,item,cancel,false);
                        object.comments=structure.comment;
                        int ordinal=0;
                        for (const auto& c:structure.columns) {
                            MetadataColumn column;
                            column.name=c.name;
                            column.type=c.type;
                            column.ordinal=++ordinal;
                            column.comments=c.comment;
                            object.columns<<std::move(column);
                            if (c.primaryKey) object.primaryKey<<c.name;
                        }
                    } catch (const std::exception& e) {
                        appendWarning(e);
                        snapshot.columnsComplete=snapshot.commentsComplete=false;
                    }
                }
            } catch (const std::exception& e) {
                appendWarning(e);
                if (group.kind=="functions") snapshot.routinesComplete=snapshot.definitionsComplete=false;
                else snapshot.tablesComplete=snapshot.columnsComplete=snapshot.commentsComplete=false;
            }
        }
    }
    snapshot.refreshedMs=QDateTime::currentMSecsSinceEpoch();
    return snapshot;
}

QString exportHiveSchema(const ConnectionProfile& profile,const CatalogNode& node,const QString& path,
                         const TaskContext& task) {
    const auto cancel=task.cancel;
    try {
        const bool inceptor=usesTranswarpWarehouse(profile.driver);
        if ((!inceptor && profile.driver!=hive) || node.kind!="schema" || node.schema.isEmpty() || path.isEmpty())
            fail("请选择数据库命名空间和导出路径。");
        auto scoped=profile;
        scoped.database=node.schema;
        scoped.advanced.initialSql.clear();
        auto db=connectDatabase(scoped);
        const auto schema=quoteIdentifier(node.schema,hive);
        const auto info=run(*db,"DESCRIBE DATABASE EXTENDED "+schema,cancel,2);
        if (info.rows.size()!=1) fail("Hive 未返回唯一的 Schema 定义。");
        const auto description=info.rows[0].value(1).toString();
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly)) fail(file.errorString());
        const auto write=[&](QString sql) {
            if (cancel->load()) fail("导出已停止。");
            sql=sql.trimmed();
            if (!sql.endsWith(';') && !sql.endsWith("\n/")) sql+=';';
            const auto bytes=(sql+"\n\n").toUtf8();
            if (file.write(bytes)!=bytes.size()) fail(file.errorString());
        };
        write("CREATE DATABASE IF NOT EXISTS "+schema+(description.isEmpty() ? QString{} : " COMMENT "+hiveSqlLiteral(description)));
        write("USE "+schema);
        QMap<QString,QString> dependentViews;
        QStringList postTableStatements;
        qint64 completed=0;
        if (inceptor) write("SET plsql.use.slash=true");
        const auto groups=inceptor ? QStringList{"sequences","tables","functions","procedures","packages","views","materializedViews"}
            : QStringList{"functions","tables","views","materializedViews"};
        for (const auto& kind:groups) {
            auto group=node;
            group.kind=kind;
            const auto objects=inceptor ? loadCatalog(*db,scoped,group,cancel) : loadHiveObjectCatalog(*db,scoped,group,cancel);
            if (!objects.error.isEmpty() || objects.truncated || objects.cancelled)
                fail("Hive 导出对象目录不完整。"+objects.error);
            for (const auto& object:objects.nodes) {
                if (inceptor && kind=="sequences") {
                    const auto sequence=readSequenceDefinition(*db,scoped,object,cancel);
                    write(sequence.sql);
                } else if (inceptor && kind=="packages") {
                    const auto parts=loadPackageCatalog(*db,scoped,object,cancel);
                    if (!parts.error.isEmpty() || parts.truncated || parts.cancelled)
                        fail("Inceptor 包目录未完整返回。");
                    for (const auto& part:parts.nodes) {
                        auto sql=readPackageDefinition(*db,scoped,part,cancel).sql.trimmed();
                        if (sql.isEmpty()) fail("Inceptor 程序包源码为空："+part.object);
                        if (!sql.endsWith("\n/")) sql+="\n/";
                        write(sql);
                    }
                } else if (inceptor && (kind=="functions" || kind=="procedures")) {
                    auto sql=readSourceDefinition(*db,scoped,object,cancel).sql.trimmed();
                    if (sql.isEmpty()) fail("Inceptor 例程源码为空："+object.object);
                    if (!sql.endsWith("\n/")) sql+="\n/";
                    write(sql);
                } else if (kind=="functions") {
                    const auto source=readHiveSource(*db,scoped,object,cancel);
                    if (source.creationContext.value("readOnlyDefinition").toBool())
                        fail("无法完整导出 Hive 函数："+object.object);
                    write(source.sql);
                } else if (kind=="tables") {
                    auto table=inceptor ? readTranswarpTable(*db,scoped,object,cancel,true) : readHiveTable(*db,scoped,object,cancel,true);
                    const auto bytes=table.rawSql.toUtf8();
                    const std::string_view source(bytes.constData(),std::size_t(bytes.size()));
                    for (const auto& span:sql::splitStatements(source,sql::Dialect::SparkSql)) {
                        const auto statement=QString::fromUtf8(bytes.constData()+span.begin,span.end-span.begin).trimmed();
                        if (statement.startsWith("ALTER TABLE",Qt::CaseInsensitive)) postTableStatements<<statement;
                        else write(statement);
                    }
                } else {
                    dependentViews.insert(object.object,hiveDefinitionText(*db,scoped,object,cancel));
                }
                if (task.report) task.report({++completed,0,TaskUnit::Items,"正在导出 Hive Schema"});
            }
        }
        for (const auto& statement:postTableStatements) {
            if (!statement.contains("FOREIGN KEY",Qt::CaseInsensitive)) write(statement);
        }
        for (const auto& statement:postTableStatements) {
            if (statement.contains("FOREIGN KEY",Qt::CaseInsensitive)) write(statement);
        }
        // Hive emits qualified references in expanded view definitions.
        const QRegularExpression dependency(
            R"(\b(?:FROM|JOIN)\s+((?:`[^`]+`|[A-Za-z0-9_]+)\s*\.\s*)?(`[^`]+`|[A-Za-z0-9_]+))",
            QRegularExpression::CaseInsensitiveOption);
        while (!dependentViews.isEmpty()) {
            QStringList ready;
            for (auto it=dependentViews.cbegin();it!=dependentViews.cend();++it) {
                bool blocked=false;
                auto refs=dependency.globalMatch(it.value());
                while (refs.hasNext()) {
                    const auto ref=refs.next();
                    auto referenceSchema=ref.captured(1).trimmed();
                    if (referenceSchema.endsWith('.')) referenceSchema.chop(1);
                    referenceSchema=referenceSchema.trimmed().remove('`');
                    const auto name=ref.captured(2).remove('`');
                    if (!referenceSchema.isEmpty() && referenceSchema.compare(node.schema,Qt::CaseInsensitive)!=0)
                        continue;
                    if (name.compare(it.key(),Qt::CaseInsensitive)!=0 && dependentViews.contains(name)) {
                        blocked=true;
                        break;
                    }
                }
                if (!blocked) ready<<it.key();
            }
            if (ready.isEmpty()) fail("无法从 Hive 视图定义确定安全的创建顺序。");
            for (const auto& name:ready) write(dependentViews.take(name));
        }
        if (cancel->load()) fail("导出已停止。");
        if (!file.commit()) fail(file.errorString());
        return {};
    } catch (const std::exception& e) {
        return QString::fromUtf8(e.what());
    }
}

}
