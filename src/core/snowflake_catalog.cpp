#include "quesail/snowflake_catalog.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/vendor_routines.hpp"
#include <QFileInfo>
#include <QHash>
#include <QMap>
#include <QTemporaryFile>
#include <algorithm>

namespace quesail {
namespace {
constexpr auto kind = DatabaseKind::Snowflake;

[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QString identifier(const QString& name) {
    if (name.trimmed().isEmpty() || name.size()>255 || name.contains(QChar(0)))
        fail("Snowflake 对象名称无效。");
    return quoteIdentifier(name, kind);
}

QString databaseName(const ConnectionProfile& profile, const CatalogNode& node) {
    return node.database.isEmpty() ? profile.database : node.database;
}

class CatalogRows {
public:
    QueryResult result;
    explicit CatalogRows(QueryResult value,const Cancellation& cancel) : result(std::move(value)) {
        if (result.cancelled || cancel->load()) fail("操作已停止。");
        if (!result.error.isEmpty()) fail(result.error);
        if (result.truncated || result.cellTruncated) fail("Snowflake 目录超过完整读取上限。");
        for (int i=0;i<result.columns.size();++i) columns_.insert(result.columns[i].toLower(),i);
    }
    QVariant get(const QVector<QVariant>& row,const QString& field) const {
        return row.value(columns_.value(field,-1));
    }
private:
    QHash<QString,int> columns_;
};

QString referentialRule(int rule) {
    switch (rule) {
    case 0: return "CASCADE";
    case 1: return "RESTRICT";
    case 2: return "SET NULL";
    case 4: return "SET DEFAULT";
    default: return "NO ACTION";
    }
}
}

QString snowflakeLiteral(QString value) {
    value.replace("\\", "\\\\").replace("'", "''");
    return "'" + value + "'";
}

QString snowflakeQualifiedName(const ConnectionProfile& profile, const CatalogNode& node) {
    QStringList names;
    names << identifier(databaseName(profile,node));
    if (node.kind!="database") names << identifier(node.schema);
    if (node.kind!="database" && node.kind!="schema") names << identifier(node.object);
    return names.join('.');
}

QString snowflakeDefinitionSql(const ConnectionProfile& profile, const CatalogNode& node) {
    const QString type = node.kind=="database" ? "DATABASE" : node.kind=="schema" ? "SCHEMA" :
        node.kind=="table" ? "TABLE" : node.kind=="view" || node.kind=="materializedView" ? "VIEW" : "";
    if (type.isEmpty()) fail("请选择 Snowflake 数据库、Schema、表或视图。");
    return "SELECT GET_DDL('" + type + "'," + snowflakeLiteral(snowflakeQualifiedName(profile,node)) + ",TRUE) AS DEFINITION";
}

CatalogResult loadSnowflakeCatalog(Database& db, const ConnectionProfile& profile, const CatalogNode& root,
                                  const Cancellation& cancel) {
    CatalogResult result;
    const auto database = databaseName(profile,root);
    const auto makeNode = [&root,&database](const QString& type, const QString& name) {
        CatalogNode node;
        node.kind=type;
        node.name=name;
        node.database=database;
        node.schema=root.schema;
        node.object=root.object;
        return node;
    };
    if (root.kind=="schema") {
        for (const auto& [type,label] : {std::pair{"tables","表"}, {"views","视图"},
             {"materializedViews","物化视图"}, {"functions","函数"}, {"procedures","存储过程"}, {"sequences","序列"}})
            result.nodes << makeNode(type,label);
        return result;
    }

    QString sql, objectKind;
    if (root.kind=="connection") {
        sql="SHOW DATABASES";
        objectKind="database";
    } else if (root.kind=="database") {
        sql="SHOW SCHEMAS IN DATABASE "+identifier(database);
        objectKind="schema";
    } else {
        const auto schema = identifier(database)+'.'+identifier(root.schema);
        if (root.kind=="tables") {
            sql="SHOW TABLES IN SCHEMA "+schema;
            objectKind="table";
        } else if (root.kind=="views") {
            sql="SHOW VIEWS IN SCHEMA "+schema;
            objectKind="view";
        } else if (root.kind=="materializedViews") {
            sql="SHOW MATERIALIZED VIEWS IN SCHEMA "+schema;
            objectKind="materializedView";
        }
    }
    if (sql.isEmpty()) return result;
    const auto rows=db.execute(sql,{10000,8*1024*1024,8192},cancel);
    result.error=rows.error;
    result.cancelled=rows.cancelled;
    result.truncated=rows.truncated || rows.cellTruncated || rows.rows.size()>=10000;
    if (result.cancelled || !result.error.isEmpty()) return result;
    QStringList columns;
    for (const auto& column:rows.columns) columns << column.toLower();
    const auto nameColumn=columns.indexOf("name");
    if (nameColumn<0 && !rows.rows.isEmpty()) {
        result.error="Snowflake 目录结果缺少名称列。";
        return result;
    }
    for (const auto& row:rows.rows) {
        const auto cell=[&](const QString& key) { return row.value(columns.indexOf(key)); };
        if (objectKind=="view" && cell("is_materialized").toString()=="Y") continue;
        const auto name=row.value(nameColumn).toString();
        if (name.isEmpty()) continue;
        auto node=makeNode(objectKind,name);
        node.comment=cell("comment").toString();
        node.key=cell("created_on").toString();
        node.detail=cell("kind").toString();
        for (const auto& field : {"owner","retention_time","options","created_on","cluster_by","rows","bytes",
                                  "is_secure","is_managed_access","origin","kind"})
            if (const auto value=cell(field); value.isValid() && !value.isNull()) node.tableProperties[field]=value;
        if (objectKind=="database") node.database=name;
        else if (objectKind=="schema") node.schema=name;
        else node.object=name;
        if (objectKind=="table") {
            const auto yes=[&](const QString& key) { return cell(key).toString().compare("Y",Qt::CaseInsensitive)==0; };
            node.tableProperties["snowflakeHybrid"]=yes("is_hybrid");
            node.tableProperties["snowflakeExternal"]=yes("is_external");
            node.tableProperties["snowflakeIceberg"]=yes("is_iceberg");
            node.tableProperties["snowflakeDynamic"]=yes("is_dynamic");
            node.tableProperties["snowflakeImmutable"]=yes("is_immutable");
            node.tableProperties["snowflakeEvent"]=yes("is_event");
        }
        result.nodes << std::move(node);
    }
    return result;
}

CatalogNode readSnowflakeObject(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                                const Cancellation& cancel) {
    auto parent=node;
    const auto name=node.kind=="database" ? databaseName(profile,node) : node.kind=="schema" ? node.schema : node.object;
    if (node.kind=="database") parent.kind="connection";
    else if (node.kind=="schema") parent.kind="database";
    else if (node.kind=="table") parent.kind="tables";
    else if (node.kind=="view") parent.kind="views";
    else if (node.kind=="materializedView") parent.kind="materializedViews";
    else fail("请选择 Snowflake 目录中的数据库、Schema、表或视图。");
    const auto catalog=loadSnowflakeCatalog(db,profile,parent,cancel);
    if (catalog.cancelled || cancel->load()) fail("操作已停止。");
    if (!catalog.error.isEmpty()) fail(catalog.error);
    const auto found=std::find_if(catalog.nodes.cbegin(),catalog.nodes.cend(),[&](const auto& candidate) {
        return candidate.name==name;
    });
    if (found==catalog.nodes.cend() ||
        std::any_of(found+1,catalog.nodes.cend(),[&](const auto& candidate){return candidate.name==name;}))
        fail("无法确认所选对象在当前目录中的唯一身份，请刷新后重试。");
    return *found;
}

bool snowflakeWritableTable(const CatalogNode& node) {
    return node.kind=="table" && !node.key.isEmpty() && !isSystemCatalogNode(kind,node) &&
        QStringList{"TABLE","TRANSIENT","HYBRID"}.contains(node.detail.toUpper()) &&
        !node.tableProperties.value("snowflakeExternal").toBool() &&
        !node.tableProperties.value("snowflakeIceberg").toBool() &&
        !node.tableProperties.value("snowflakeDynamic").toBool() &&
        !node.tableProperties.value("snowflakeImmutable").toBool() &&
        !node.tableProperties.value("snowflakeEvent").toBool();
}

TableDefinition readSnowflakeTable(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                                   const Cancellation& cancel,bool details) {
    TableDefinition definition;
    definition.node=readSnowflakeObject(db,profile,node,cancel);
    if (node.tableProperties.contains("queryEditIdentity"))
        definition.node.tableProperties["queryEditIdentity"]=node.tableProperties.value("queryEditIdentity");
    definition.comment=definition.node.comment;
    if (definition.node.tableProperties.value("snowflakeHybrid").toBool()) definition.engine="HYBRID";
    definition.exists=true;
    const auto table=snowflakeQualifiedName(profile,definition.node);
    const auto read=[&](const QString& command,const QVector<QVariant>& bindings={}) {
        const QueryLimits limits{4096,8*1024*1024,1024*1024};
        return CatalogRows(bindings.isEmpty() ? db.execute(command,limits,cancel)
            : db.executeBound(command,bindings,limits,cancel),cancel);
    };
    const auto description=read("DESCRIBE TABLE "+table);
    for (const auto& row:description.result.rows) {
        TableColumn column;
        column.name=column.originalName=description.get(row,"name").toString();
        column.type=description.get(row,"type").toString();
        if (column.name.isEmpty() || column.type.isEmpty()) fail("Snowflake 字段目录不完整。");
        column.nullable=description.get(row,"null?").toString()!="N";
        column.defaultExpression=description.get(row,"default").toString();
        column.comment=description.get(row,"comment").toString();
        column.generatedExpression=description.get(row,"expression").toString();
        column.autoIncrement=column.defaultExpression.startsWith("AUTOINCREMENT",Qt::CaseInsensitive) ||
            column.defaultExpression.startsWith("IDENTITY",Qt::CaseInsensitive);
        if (column.autoIncrement) {
            column.generation=column.defaultExpression;
            column.defaultExpression.clear();
        }
        if (column.autoIncrement || !column.generatedExpression.isEmpty() ||
            !description.get(row,"policy name").toString().isEmpty())
            column.protectedReason="标识、虚拟或带屏蔽策略的字段请用原生 SQL 修改。";
        definition.columns << std::move(column);
    }
    if (definition.columns.isEmpty()) fail("Snowflake 没有返回字段。");
    if (node.kind!="table") return definition;
    const auto primary=read("SHOW PRIMARY KEYS IN TABLE "+table);
    for (const auto& row:primary.result.rows) {
        const auto name=primary.get(row,"column_name").toString();
        const auto position=primary.get(row,"key_sequence").toInt();
        auto column=std::find_if(definition.columns.begin(),definition.columns.end(),[&](const auto& field) {
            return field.name==name;
        });
        if (column==definition.columns.end() || position<1) fail("Snowflake 主键目录与表结构不一致。");
        column->primaryKey=position;
        definition.primaryKeyName=primary.get(row,"constraint_name").toString();
    }
    if (!details) return definition;
    definition.rawSql=read(snowflakeDefinitionSql(profile,definition.node)).result.rows.value(0).value(0).toString();
    if (definition.rawSql.isEmpty()) fail("未获得完整的 Snowflake 表定义。");
    const auto schema=definition.node.schema;
    const auto database=definition.node.database;
    const auto info=identifier(database)+".INFORMATION_SCHEMA.";
    const auto foreign=CatalogRows(db.jdbcMetadata(JdbcMetadata::ImportedKeys,schema,node.object,
        {4096,8*1024*1024,65536},cancel),cancel);
    QMap<QString,QMap<int,QVector<QVariant>>> keys;
    for (const auto& row:foreign.result.rows) {
        if (foreign.get(row,"fktable_cat").toString()!=database ||
            foreign.get(row,"fktable_schem").toString()!=schema ||
            foreign.get(row,"fktable_name").toString()!=node.object) continue;
        keys[foreign.get(row,"fk_name").toString()].insert(foreign.get(row,"key_seq").toInt(),row);
    }
    for (auto key=keys.cbegin();key!=keys.cend();++key) {
        TableObject object;
        object.kind=TableObjectKind::ForeignKey;
        object.name=object.originalName=key.key();
        const auto& first=key.value().first();
        object.referenceDatabase=foreign.get(first,"pktable_cat").toString();
        object.referenceSchema=foreign.get(first,"pktable_schem").toString();
        object.referenceTable=foreign.get(first,"pktable_name").toString();
        object.onDelete=referentialRule(foreign.get(first,"delete_rule").toInt());
        object.onUpdate=referentialRule(foreign.get(first,"update_rule").toInt());
        for (const auto& row:key.value()) {
            object.columns<<foreign.get(row,"fkcolumn_name").toString();
            object.referenceColumns<<foreign.get(row,"pkcolumn_name").toString();
        }
        definition.objects << std::move(object);
    }
    const auto checks=read("SELECT CONSTRAINT_NAME,CHECK_CLAUSE FROM "+info+
        "CHECK_CONSTRAINTS WHERE CONSTRAINT_SCHEMA=? AND CONSTRAINT_TABLE=? ORDER BY CONSTRAINT_NAME",{schema,node.object});
    for (const auto& row:checks.result.rows) {
        TableObject object;
        object.kind=TableObjectKind::Check;
        object.name=object.originalName=row.value(0).toString();
        object.expression=row.value(1).toString();
        definition.objects << std::move(object);
    }
    if (definition.node.tableProperties.value("snowflakeHybrid").toBool()) {
        const auto indexes=read("SELECT INDEX_NAME,NAME,IS_INCLUDED_COLUMN,CONSTRAINT_NAME,IS_UNIQUE "
            "FROM "+info+"INDEX_COLUMNS WHERE TABLE_SCHEMA=? AND TABLE_NAME=? "
            "ORDER BY INDEX_NAME,KEY_SEQUENCE",{schema,node.object});
        QMap<QString,TableObject> objects;
        for (const auto& row:indexes.result.rows) {
            auto& index=objects[row.value(0).toString()];
            index.name=index.originalName=row.value(0).toString();
            index.unique=row.value(4).toString()=="YES";
            if (!row.value(3).toString().isEmpty())
                index.protectedReason="约束的支撑索引随约束管理。";
            if (row.value(2).toString()=="YES") index.referenceColumns<<row.value(1).toString();
            else index.columns<<row.value(1).toString();
        }
        for (auto index:objects) {
            index.expression=formatIdentifierList(index.columns,kind);
            definition.objects<<std::move(index);
        }
    }
    definition.detailsLoaded=true;
    return definition;
}

MetadataSnapshot collectSnowflakeMetadata(Database& db,const ConnectionProfile& profile,const QString& schema,
                                         const Cancellation& cancel,bool readDefinitions) {
    MetadataSnapshot snapshot;
    snapshot.driver=kind;
    snapshot.profileId=profile.id;
    snapshot.identity=metadataIdentity(profile);
    snapshot.database=profile.database;
    snapshot.schema=schema;
    snapshot.serverVersion=db.serverVersion();
    snapshot.key=metadataKey(profile,profile.database,schema);
    if (snapshot.database.isEmpty()) {
        const auto current=db.execute("SELECT CURRENT_DATABASE()",{1,8192,1024},cancel);
        if (!current.error.isEmpty()) fail(current.error);
        snapshot.database=current.rows.value(0).value(0).toString();
    }
    if (snapshot.database.isEmpty() || cancel->load()) return snapshot;
    const auto prefix=identifier(snapshot.database)+".INFORMATION_SCHEMA.";
    const auto scope=[&](const QString& column) {
        return schema.isEmpty() ? QString{} : " AND "+column+"="+snowflakeLiteral(schema);
    };
    const auto query=[&](const QString& command,int maxRows=10000) {
        const auto result=db.execute(command,{maxRows,12*1024*1024,65536},cancel);
        if (cancel->load() || result.cancelled) fail("操作已停止。");
        return result;
    };
    const auto complete=[](const QueryResult& rows) {
        return rows.error.isEmpty() && !rows.truncated && !rows.cellTruncated;
    };
    const auto append=[&](QString type,QString owner,QString name,QString comment) -> MetadataObject& {
        if (snapshot.objects.size()>=20000) fail("Snowflake 对象目录超过上限，请选择单个 Schema。");
        MetadataObject object;
        object.kind=std::move(type);
        object.database=snapshot.database;
        object.schema=std::move(owner);
        object.name=std::move(name);
        object.comments=std::move(comment);
        object.key=metadataObjectFingerprint(object.kind,object.schema,object.name);
        snapshot.objects<<std::move(object);
        return snapshot.objects.last();
    };
    append("database",{},snapshot.database,{});
    const auto schemas=query("SELECT SCHEMA_NAME,COMMENT FROM "+prefix+"SCHEMATA WHERE 1=1"+scope("SCHEMA_NAME"));
    for (const auto& row:schemas.rows) append("schema",row.value(0).toString(),row.value(0).toString(),row.value(1).toString());
    const auto tables=query("SELECT TABLE_SCHEMA,TABLE_NAME,TABLE_TYPE,COMMENT FROM "+prefix+
        "TABLES WHERE TABLE_TYPE<>'TEMPORARY TABLE'"+scope("TABLE_SCHEMA")+" ORDER BY 1,2");
    if (!tables.error.isEmpty()) fail(tables.error);
    QMap<QPair<QString,QString>,int> relations;
    for (const auto& row:tables.rows) {
        const auto type=row.value(2).toString();
        auto& object=append(type=="MATERIALIZED VIEW" ? "materializedView" : type=="VIEW" ? "view" : "table",
                            row.value(0).toString(),row.value(1).toString(),row.value(3).toString());
        relations[{object.schema,object.name}]=snapshot.objects.size()-1;
    }
    snapshot.tablesComplete=complete(tables) && complete(schemas);
    const auto columns=query("SELECT TABLE_SCHEMA,TABLE_NAME,COLUMN_NAME,DATA_TYPE,ORDINAL_POSITION,COMMENT "
        "FROM "+prefix+"COLUMNS WHERE 1=1"+scope("TABLE_SCHEMA")+" ORDER BY 1,2,5",100000);
    for (const auto& row:columns.rows) {
        const auto index=relations.value({row.value(0).toString(),row.value(1).toString()},-1);
        if (index<0) continue;
        MetadataColumn field;
        field.name=row.value(2).toString();
        field.type=row.value(3).toString();
        field.ordinal=row.value(4).toInt();
        field.comments=row.value(5).toString();
        snapshot.objects[index].columns<<std::move(field);
    }
    snapshot.columnsComplete=complete(columns);
    snapshot.routinesComplete=true;
    for (const bool procedure:{false,true}) {
        const auto type=QString(procedure ? "PROCEDURE" : "FUNCTION");
        const auto code=readDefinitions ? type+"_DEFINITION" : QString("NULL");
        const auto routines=query("SELECT "+type+"_SCHEMA,"+type+"_NAME,COMMENT,ARGUMENT_SIGNATURE,"+
            code+" FROM "+prefix+type+"S WHERE 1=1"+scope(type+"_SCHEMA")+" ORDER BY 1,2,4");
        snapshot.routinesComplete&=complete(routines);
        for (const auto& row:routines.rows) {
            auto& object=append(type.toLower(),row.value(0).toString(),row.value(1).toString(),row.value(2).toString());
            object.type=snowflakeCatalogSignature(row.value(3).toString());
            object.key=metadataObjectFingerprint(object.kind,object.schema,object.name+object.type);
            object.definition=row.value(4).toString();
        }
    }
    const auto sequences=query("SELECT SEQUENCE_SCHEMA,SEQUENCE_NAME,COMMENT FROM "+prefix+
        "SEQUENCES WHERE 1=1"+scope("SEQUENCE_SCHEMA")+" ORDER BY 1,2");
    for (const auto& row:sequences.rows)
        append("sequence",row.value(0).toString(),row.value(1).toString(),row.value(2).toString());
    if (readDefinitions) {
        const auto indexes=query("SELECT DISTINCT TABLE_SCHEMA,INDEX_NAME,TABLE_NAME FROM "+prefix+
            "INDEX_COLUMNS WHERE 1=1"+scope("TABLE_SCHEMA")+" ORDER BY 1,2,3");
        for (const auto& row:indexes.rows) {
            auto& object=append("index",row.value(0).toString(),row.value(1).toString(),{});
            object.type=row.value(2).toString();
            object.key=metadataObjectFingerprint(object.kind,object.schema,object.type+"."+object.name);
        }
        if (!complete(indexes)) snapshot.objectWarning="索引目录受当前 Snowflake 区域或角色权限限制。";
    }
    snapshot.commentsRead=true;
    snapshot.commentsComplete=snapshot.tablesComplete && snapshot.columnsComplete && snapshot.routinesComplete;
    snapshot.definitionsRead=readDefinitions;
    snapshot.definitionsComplete=readDefinitions && snapshot.routinesComplete;
    snapshot.refreshedMs=QDateTime::currentMSecsSinceEpoch();
    return snapshot;
}

QString exportSnowflakeNamespace(const ConnectionProfile& profile, const CatalogNode& node,
                                 const QString& path, const TaskContext& task) {
    try {
        if (profile.driver!=kind || (node.kind!="database" && node.kind!="schema"))
            fail("请选择 Snowflake 数据库或 Schema。");
        if (path.isEmpty() || QFileInfo::exists(path)) fail("请选择尚不存在的 SQL 文件。");
        auto target=profile;
        target.advanced.initialSql.clear();
        auto connection=connectDatabase(target);
        const auto sql="WITH source AS ("+snowflakeDefinitionSql(target,node)+"), "
            "parts AS (SELECT ROW_NUMBER() OVER (ORDER BY SEQ4()) AS n FROM TABLE(GENERATOR(ROWCOUNT=>256))) "
            "SELECT LENGTH(DEFINITION),SUBSTR(DEFINITION,1+(n-1)*65536,65536) "
            "FROM source CROSS JOIN parts WHERE 1+(n-1)*65536<=LENGTH(DEFINITION) ORDER BY n";
        const auto result=connection->execute(sql,{256,40*1024*1024,1024*1024},task.cancel);
        if (result.cancelled || task.cancel->load()) fail("操作已停止。");
        if (!result.error.isEmpty()) fail(result.error);
        QString ddl;
        for (const auto& part:result.rows) ddl+=part.value(1).toString();
        if (result.truncated || result.cellTruncated || ddl.isEmpty() ||
            ddl.toUcs4().size()!=result.rows.value(0).value(0).toLongLong())
            fail("未读取到完整的 Snowflake 结构。");
        if (!ddl.endsWith(';')) ddl+=';';
        const auto bytes=(ddl+'\n').toUtf8();
        QTemporaryFile file(QFileInfo(path).absolutePath()+"/.quesail-snowflake-XXXXXX");
        if (!file.open() || !file.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner) ||
            file.write(bytes)!=bytes.size() || !file.flush()) fail(file.errorString());
        file.close();
        if (task.cancel->load()) fail("操作已停止。");
        if (!file.rename(path)) fail(file.errorString());
        file.setAutoRemove(false);
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}
}
