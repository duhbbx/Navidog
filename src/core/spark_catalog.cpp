#include "navidog/spark_catalog.hpp"
#include "navidog/hive_catalog.hpp"
#include "navidog/metadata_cache.hpp"
#include "navidog/source_design.hpp"
#include "navidog/sql.hpp"
#include <QSaveFile>
#include <QSet>
#include <algorithm>

namespace navidog {
namespace {
constexpr auto kind=DatabaseKind::SparkSql;
const QString sessionCatalog="spark_catalog";

[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QueryResult query(Database& db,const QString& statement,const Cancellation& cancel,int rows=10000) {
    auto result=db.execute(statement,{rows,24*1024*1024,1024*1024},cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("Spark 目录超出完整读取的范围。");
    return result;
}

QString q(const QString& identifier) {
    if (identifier.isEmpty() || identifier.contains(QChar(0))) fail("Spark 对象标识不完整。");
    return quoteIdentifier(identifier,kind);
}

QString catalog(const CatalogNode& node) {
    return node.database.isEmpty() ? sessionCatalog : node.database;
}

QStringList namespaceParts(const ConnectionProfile& profile,const CatalogNode& node) {
    const auto path=node.tableProperties.value("sparkNamespaceParts").toStringList();
    if (!path.isEmpty()) return path;
    if (!node.schema.isEmpty()) return {node.schema};
    const auto initial=profile.sparkJdbcSchema.isNull() ? profile.database : profile.sparkJdbcSchema;
    return {initial.isEmpty() ? QString("default") : initial};
}

int column(const QueryResult& result,const QString& name) {
    for (int i=0;i<result.columns.size();++i)
        if (result.columns[i].compare(name,Qt::CaseInsensitive)==0) return i;
    return -1;
}

CatalogNode child(const CatalogNode& parent,QString type,const QString& name) {
    CatalogNode result=parent;
    result.kind=std::move(type);
    result.name=name;
    result.key.clear();
    result.comment.clear();
    result.detail.clear();
    result.expandable=true;
    return result;
}

QString functionDefinition(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                            const Cancellation& cancel,SourceDefinition* output) {
    const auto res=query(db,"DESCRIBE FUNCTION EXTENDED "+sparkQualifiedName(profile,node),cancel,1000);
    QStringList entries,resources;
    QString implementation;
    for (const auto& row:res.rows) {
        const auto line=row.value(0).toString().trimmed();
        if (line.isEmpty()) continue;
        entries<<line;
        if (line.startsWith("Class:",Qt::CaseInsensitive)) implementation=line.mid(6).trimmed();
        if (line.startsWith("Resource:",Qt::CaseInsensitive)) {
            const auto uri=line.mid(9).trimmed();
            if (uri.section('?',0,0).endsWith(".jar",Qt::CaseInsensitive)) resources<<"JAR "+hiveSqlLiteral(uri);
        }
    }
    if (entries.isEmpty()) fail("Spark 没有返回此永久函数的定义。");
    if (!output) return entries.join('\n');
    output->exists=true;
    output->node=node;
    output->creationContext["description"]=entries.join('\n');
    output->creationContext["javaClass"]=implementation;
    if (implementation.isEmpty()) {
        output->creationContext["readOnlyDefinition"]=true;
        output->creationContext["readOnlyReason"]="Spark 未返回此函数的可编辑定义。";
        return entries.join('\n');
    }
    output->creationContext["sparkNeedsResources"]=resources.isEmpty();
    return "CREATE FUNCTION "+sparkQualifiedName(profile,node)+" AS "+hiveSqlLiteral(implementation)+
        (resources.isEmpty() ? "\n-- 请添加原有或替换后的 USING JAR / FILE / ARCHIVE 资源" : "\nUSING "+resources.join(", "))+";";
}

void readSparkDescription(TableDefinition& table,const QueryResult& description) {
    enum class Section { Columns, Partitions, Details, Defaults };
    auto section=Section::Columns;
    QStringList partitionColumns;
    for (const auto& row:description.rows) {
        const auto label=row.value(0).toString().trimmed();
        const auto value=row.value(1).toString().trimmed();
        if (label.startsWith("# Partition Information")) section=Section::Partitions;
        else if (label.startsWith("# Detailed Table Information")) section=Section::Details;
        else if (label.startsWith("# Column Default Values")) section=Section::Defaults;
        if (label.isEmpty() || label.startsWith('#')) continue;
        if (section==Section::Details) {
            table.node.tableProperties[label.toLower()]=value;
            continue;
        }
        const auto found=std::find_if(table.columns.begin(),table.columns.end(),[&](const auto& existing){
            return existing.name==label;
        });
        if (section==Section::Defaults) {
            if (found!=table.columns.end()) found->defaultExpression=row.value(2).toString();
            continue;
        }
        if (section==Section::Partitions) {
            partitionColumns<<label;
        }
        if (found!=table.columns.end() || value.isEmpty()) continue;
        TableColumn field;
        field.name=field.originalName=label;
        field.type=value;
        field.comment=row.value(2).toString();
        table.columns<<std::move(field);
    }
    table.node.tableProperties["sparkPartitionColumns"]=partitionColumns;
    table.engine=table.node.tableProperties.value("provider").toString().toUpper();
    table.node.detail=table.node.tableProperties.value("type").toString();
    table.comment=table.node.tableProperties.value("comment",table.node.comment).toString();
    table.node.key=table.node.tableProperties.value("created time").toString();
}
}

ConnectionProfile scopeSparkCatalog(ConnectionProfile profile,const QString& selected) {
    if (selected.isEmpty() && !profile.sparkJdbcSchema.isNull()) return profile;
    if (profile.sparkJdbcSchema.isNull()) {
        profile.sparkJdbcSchema=profile.database;
        if (profile.sparkJdbcSchema.isNull()) profile.sparkJdbcSchema=QString("");
    }
    profile.database=selected.isEmpty() ? sessionCatalog : selected;
    return profile;
}

QString sparkNamespaceSql(const ConnectionProfile& profile,const CatalogNode& node) {
    const auto name=node.database.isEmpty() && !profile.sparkJdbcSchema.isNull() ? profile.database : catalog(node);
    QStringList parts{q(name)};
    for (const auto& item:namespaceParts(profile,node)) parts<<q(item);
    return parts.join('.');
}

QString sparkQualifiedName(const ConnectionProfile& profile,const CatalogNode& node) {
    if (node.kind=="database") return q(catalog(node));
    if (node.kind=="schema") return sparkNamespaceSql(profile,node);
    return sparkNamespaceSql(profile,node)+'.'+q(node.object);
}

CatalogResult loadSparkCatalog(Database& db,const ConnectionProfile& profile,const CatalogNode& parent,
                               const Cancellation& cancel) {
    CatalogResult result;
    if (cancel->load()) { result.cancelled=true; return result; }
    try {
        if (parent.kind.isEmpty() || parent.kind=="connection") {
            const auto rows=query(db,"SHOW CATALOGS",cancel);
            for (const auto& row:rows.rows) {
                const auto name=row.value(0).toString();
                if (name.isEmpty()) continue;
                auto item=child(parent,"database",name);
                item.database=name;
                item.schema.clear();
                item.object.clear();
                if (profile.driver==DatabaseKind::Kyuubi) item.tableProperties["kyuubiSparkCatalog"]=true;
                result.nodes<<std::move(item);
            }
            return result;
        }
        if (parent.kind=="database") {
            const auto rows=query(db,"SHOW NAMESPACES IN "+q(catalog(parent)),cancel);
            for (const auto& row:rows.rows) {
                const auto name=row.value(0).toString();
                if (name.isEmpty()) continue;
                auto item=child(parent,"schema",name);
                item.schema=name;
                item.object.clear();
                item.tableProperties["sparkNamespaceParts"]=QStringList{name};
                if (profile.driver==DatabaseKind::Kyuubi) item.tableProperties["kyuubiSparkCatalog"]=true;
                result.nodes<<std::move(item);
            }
            return result;
        }
        const auto scope=sparkNamespaceSql(profile,parent);
        if (parent.kind=="schema") {
            result.nodes<<child(parent,"tables","表");
            if (catalog(parent)==sessionCatalog)
                result.nodes<<child(parent,"views","视图")<<child(parent,"functions","函数");
        } else if (parent.kind=="tables" || parent.kind=="views") {
            const auto add=[&](const auto& rows,QString type,const QSet<QString>& exclude) {
                const auto nameIndex=column(rows,type=="table" ? "tableName" : "viewName");
                const auto temporary=column(rows,"isTemporary");
                if (nameIndex<0 && !rows.rows.isEmpty()) fail("Spark 目录未返回对象名称。");
                for (const auto& row:rows.rows) {
                    const auto name=row.value(nameIndex).toString();
                    if (name.isEmpty() || row.value(temporary).toBool() || exclude.contains(name)) continue;
                    auto item=child(parent,type,name);
                    item.object=name;
                    result.nodes<<std::move(item);
                }
            };
            if (parent.kind=="views") add(query(db,"SHOW VIEWS IN "+scope,cancel),"view",{});
            else {
                QSet<QString> views;
                if (catalog(parent)==sessionCatalog) {
                    const auto rows=query(db,"SHOW VIEWS IN "+scope,cancel);
                    const auto name=column(rows,"viewName");
                    const auto temporary=column(rows,"isTemporary");
                    for (const auto& row:rows.rows)
                        if (!row.value(temporary).toBool()) views.insert(row.value(name).toString());
                }
                add(query(db,"SHOW TABLES IN "+scope,cancel),"table",views);
            }
        } else if (parent.kind=="functions" && catalog(parent)==sessionCatalog) {
            const auto rows=query(db,"SHOW USER FUNCTIONS IN "+scope,cancel);
            const auto prefix=namespaceParts(profile,parent).join('.')+'.';
            for (const auto& row:rows.rows) {
                auto name=row.value(0).toString();
                if (name.startsWith(sessionCatalog+'.')) name.remove(0,sessionCatalog.size()+1);
                if (!name.startsWith(prefix,Qt::CaseInsensitive)) continue;
                name.remove(0,prefix.size());
                auto item=child(parent,"function",name);
                item.object=name;
                item.expandable=false;
                result.nodes<<std::move(item);
            }
        } else if (parent.kind=="table" || parent.kind=="view") {
            const auto table=readSparkTable(db,profile,parent,cancel,false);
            auto fields=child(parent,"columns","字段");
            fields.tableProperties["sparkParentKind"]=parent.kind;
            result.nodes<<fields;
            if (!table.node.tableProperties.value("sparkPartitionColumns").toStringList().isEmpty())
                result.nodes<<child(parent,"hivePartitions","分区");
            if (table.engine=="DELTA") result.nodes<<child(parent,"checks","检查约束");
        } else if (parent.kind=="columns" || parent.kind=="checks") {
            auto relation=parent;
            relation.kind=parent.tableProperties.value("sparkParentKind","table").toString();
            const auto table=readSparkTable(db,profile,relation,cancel,false);
            if (parent.kind=="columns") {
                for (const auto& field:table.columns) {
                    auto item=child(parent,"column",field.name);
                    item.detail=field.type;
                    item.comment=field.comment;
                    item.expandable=false;
                    result.nodes<<std::move(item);
                }
            } else {
                for (const auto& object:table.objects) {
                    auto item=child(parent,"check",object.name);
                    item.detail=object.expression;
                    item.expandable=false;
                    result.nodes<<std::move(item);
                }
            }
        } else if (parent.kind=="hivePartitions") {
            for (const auto& row:query(db,"SHOW PARTITIONS "+sparkQualifiedName(profile,parent),cancel).rows) {
                const auto name=row.value(0).toString();
                if (name.isEmpty()) continue;
                auto item=child(parent,"hivePartition",name);
                item.expandable=false;
                result.nodes<<std::move(item);
            }
        }
    } catch (const std::exception& e) {
        result.nodes.clear();
        result.cancelled=cancel->load();
        if (!result.cancelled) result.error=QString::fromUtf8(e.what());
    }
    return result;
}

QString sparkDefinitionText(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                            const Cancellation& cancel) {
    QStringList ddl;
    for (const auto& row:query(db,"SHOW CREATE TABLE "+sparkQualifiedName(profile,node),cancel,10000).rows)
        ddl<<row.value(0).toString();
    const auto text=ddl.join('\n').trimmed();
    if (!text.startsWith("CREATE",Qt::CaseInsensitive)) fail("Spark 没有返回原生 CREATE 定义。");
    return text;
}

TableDefinition readSparkTable(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                               const Cancellation& cancel,bool details) {
    TableDefinition table;
    table.node=node;
    table.node.database=catalog(node);
    const auto parts=namespaceParts(profile,node);
    table.node.schema=parts.join('.');
    table.node.tableProperties["sparkNamespaceParts"]=parts;
    if (profile.driver==DatabaseKind::Kyuubi) table.node.tableProperties["kyuubiSparkCatalog"]=true;
    const auto name=sparkQualifiedName(profile,table.node);
    readSparkDescription(table,query(db,"DESCRIBE TABLE EXTENDED "+name,cancel));
    if (table.columns.isEmpty()) fail("Spark 没有返回表字段。");
    if (table.engine=="DELTA") {
        const auto info=query(db,"DESCRIBE DETAIL "+name,cancel,2);
        const auto id=column(info,"id");
        if (info.rows.size()!=1 || id<0) fail("Spark Delta 未返回可唯一识别的表。");
        table.node.key=info.rows.front().value(id).toString();
        const auto properties=query(db,"SHOW TBLPROPERTIES "+name,cancel);
        for (const auto& row:properties.rows) {
            const auto key=row.value(0).toString(),value=row.value(1).toString();
            if (key.compare("delta.enableRowTracking",Qt::CaseInsensitive)==0)
                table.node.tableProperties["sparkDeltaRowTracking"]=value.compare("true",Qt::CaseInsensitive)==0;
            if (!key.startsWith("delta.constraints.",Qt::CaseInsensitive)) continue;
            TableObject check;
            check.kind=TableObjectKind::Check;
            check.name=check.originalName=key.mid(18);
            check.expression=value;
            table.objects<<std::move(check);
        }
    }
    if (!node.key.isEmpty() && node.kind=="table" && node.key!=table.node.key)
        fail("Spark 表身份已变化，请刷新目录。");
    if (details) table.rawSql=sparkDefinitionText(db,profile,table.node,cancel);
    table.detailsLoaded=details;
    table.exists=true;
    return table;
}

SourceDefinition readSparkSource(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                                 const Cancellation& cancel) {
    SourceDefinition result;
    result.node=node;
    result.exists=true;
    result.sql=node.kind=="function" ? functionDefinition(db,profile,node,cancel,&result) :
        sparkDefinitionText(db,profile,node,cancel);
    return result;
}

MetadataSnapshot collectSparkMetadata(Database& db,const ConnectionProfile& profile,const QString& selectedCatalog,
                                      const QString& selectedSchema,const Cancellation& cancel,bool definitions) {
    MetadataSnapshot snapshot;
    snapshot.profileId=profile.id;
    snapshot.identity=metadataIdentity(profile);
    snapshot.driver=profile.driver;
    snapshot.serverVersion=db.serverVersion();
    snapshot.database=selectedCatalog;
    snapshot.schema=selectedSchema;
    snapshot.key=metadataKey(profile,selectedCatalog,selectedSchema);
    snapshot.definitionsRead=definitions;
    snapshot.commentsRead=true;
    snapshot.tablesComplete=snapshot.columnsComplete=snapshot.routinesComplete=snapshot.commentsComplete=true;
    snapshot.definitionsComplete=definitions;
    const auto append=[&](const CatalogNode& entry)->MetadataObject& {
        if (snapshot.objects.size()>=20000) fail("Spark 目录超过上限，请选择单个 Schema。");
        MetadataObject object;
        object.database=entry.database;
        object.schema=entry.schema;
        object.name=entry.name;
        object.kind=entry.kind;
        object.type=entry.detail;
        object.key=metadataObjectFingerprint(object.kind,entry.database+"."+object.schema,object.name);
        object.comments=entry.comment;
        snapshot.objects<<std::move(object);
        return snapshot.objects.last();
    };
    const auto list=[&](const CatalogNode& scope) {
        auto result=loadSparkCatalog(db,profile,scope,cancel);
        if (cancel->load() || result.cancelled) fail("搜索已停止。");
        if (!result.error.isEmpty()) fail(result.error);
        return result.nodes;
    };
    for (const auto& database:list({})) {
        if (!selectedCatalog.isEmpty() && database.database!=selectedCatalog) continue;
        const auto schemas=list(database);
        if (selectedSchema.isEmpty() || (!schemas.isEmpty() && schemas.front().schema==selectedSchema)) append(database);
        for (const auto& schema:schemas) {
            if (!selectedSchema.isEmpty() && schema.schema!=selectedSchema) continue;
            append(schema);
            for (const auto& group:list(schema)) {
                try {
                    for (const auto& entry:list(group)) {
                        auto& object=append(entry);
                        if (entry.kind=="function") {
                            if (definitions) object.definition=functionDefinition(db,profile,entry,cancel,nullptr);
                            continue;
                        }
                        const auto table=readSparkTable(db,profile,entry,cancel,false);
                        object.comments=table.comment;
                        int position=0;
                        for (const auto& field:table.columns) {
                            MetadataColumn item;
                            item.name=field.name;
                            item.type=field.type;
                            item.comments=field.comment;
                            item.ordinal=++position;
                            object.columns<<std::move(item);
                        }
                    }
                } catch (const std::exception& e) {
                    if (cancel->load()) throw;
                    if (snapshot.objectWarning.isEmpty()) snapshot.objectWarning=QString::fromUtf8(e.what());
                    if (group.kind=="functions") snapshot.routinesComplete=snapshot.definitionsComplete=false;
                    else snapshot.tablesComplete=snapshot.columnsComplete=snapshot.commentsComplete=false;
                }
            }
        }
    }
    snapshot.refreshedMs=QDateTime::currentMSecsSinceEpoch();
    return snapshot;
}
QString exportSparkSchema(const ConnectionProfile& profile,const CatalogNode& node,const QString& path,
                          const TaskContext& task) {
    try {
        if (!usesSparkObjectDialect(profile.driver) || node.kind!="schema" || node.schema.isEmpty() || path.isEmpty())
            fail("请选择 Spark Schema 和导出路径。");
        auto scoped=scopeSparkCatalog(profile,node.database);
        scoped.advanced.initialSql.clear();
        auto db=connectDatabase(scoped);
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly)) fail(file.errorString());
        const auto write=[&](QString text,bool statement=true) {
            if (task.cancel->load()) fail("导出已停止。");
            text=text.trimmed();
            if (statement && !text.endsWith(';')) text+=';';
            const auto bytes=(text+"\n\n").toUtf8();
            if (bytes.size()!=file.write(bytes)) fail(file.errorString());
        };
        const auto scope=sparkNamespaceSql(scoped,node);
        write("CREATE NAMESPACE IF NOT EXISTS "+scope);
        write("USE "+scope);
        QMap<QString,QString> views;
        qint64 done=0;
        for (const auto& group:loadSparkCatalog(*db,scoped,node,task.cancel).nodes) {
            const auto children=loadSparkCatalog(*db,scoped,group,task.cancel);
            if (!children.error.isEmpty() || children.cancelled || children.truncated)
                fail("Spark Schema 导出目录不完整。"+children.error);
            for (const auto& item:children.nodes) {
                if (item.kind=="function") {
                    const auto source=readSparkSource(*db,scoped,item,task.cancel);
                    if (source.creationContext.value("readOnlyDefinition").toBool() ||
                        source.creationContext.value("sparkNeedsResources").toBool()) {
                        QStringList lines;
                        for (const auto& line:source.sql.split('\n')) lines<<"-- "+line;
                        write("-- Spark 未提供完整函数资源。使用原始构件注册后再恢复依赖此函数的视图。\n"+
                            lines.join('\n'),false);
                    } else write(source.sql);
                } else {
                    const auto sql=sparkDefinitionText(*db,scoped,item,task.cancel);
                    if (item.kind=="view") views.insert(item.object,sql);
                    else write(sql);
                }
                if (task.report) task.report({++done,0,TaskUnit::Items,"正在导出 Spark Schema"});
            }
        }
        while (!views.isEmpty()) {
            QStringList ready;
            for (auto it=views.cbegin();it!=views.cend();++it) {
                const auto bytes=it.value().toUtf8();
                const std::string_view text(bytes.constData(),std::size_t(bytes.size()));
                const auto tokens=sql::lex(text,sql::Dialect::SparkSql).tokens;
                const auto term=[&](const auto& token) {
                    return QString::fromUtf8(bytes.constData()+token.begin,token.end-token.begin);
                };
                bool blocked=false;
                for (std::size_t i=0;i+1<tokens.size();++i) {
                    if (tokens[i].kind!=sql::TokenKind::Word ||
                        !QStringList{"FROM","JOIN"}.contains(term(tokens[i]).toUpper())) continue;
                    auto j=i+1;
                    QStringList names;
                    while (j<tokens.size() && (tokens[j].kind==sql::TokenKind::Word ||
                        tokens[j].kind==sql::TokenKind::Identifier)) {
                        auto name=term(tokens[j]);
                        if (name.startsWith('`') && name.endsWith('`')) name=name.mid(1,name.size()-2).replace("``","`");
                        names<<name;
                        if (j+1>=tokens.size() || term(tokens[j+1])!=".") break;
                        j+=2;
                    }
                    const auto sameScope=names.size()==1 || (names.size()==2 && names.front()==node.schema) ||
                        (names.size()==3 && names[0]==catalog(node) && names[1]==node.schema);
                    if (sameScope && names.back()!=it.key() && views.contains(names.back())) {
                        blocked=true;
                        break;
                    }
                }
                if (!blocked) ready<<it.key();
            }
            if (ready.isEmpty()) fail("无法确定 Spark 视图的创建顺序。");
            for (const auto& name:ready) write(views.take(name));
        }
        if (task.cancel->load()) fail("导出已停止。");
        if (!file.commit()) fail(file.errorString());
        return {};
    } catch (const std::exception& e) {
        return QString::fromUtf8(e.what());
    }
}

}
