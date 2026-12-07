#include "quesail/databricks_catalog.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/source_design.hpp"
#include <QUuid>
#include <QJsonDocument>
#include <QMap>
#include <QSet>
#include "table_design_internal.hpp"
#include <QSaveFile>
#include <algorithm>

namespace quesail {
namespace {
constexpr auto kind=DatabaseKind::DatabricksSql;

[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QString identifier(const QString& name) {
    if (name.trimmed().isEmpty() || name.size()>255 || name.contains(QChar(0)))
        fail("Databricks 对象名称无效。");
    return quoteIdentifier(name,kind);
}

QString catalogName(const ConnectionProfile& profile,const CatalogNode& node) {
    return node.database.isEmpty() ? profile.database : node.database;
}

QString information(const QString& catalog,const QString& relation) {
    return identifier(catalog)+".information_schema."+relation;
}

bool hiveMetastore(const QString& catalog) { return catalog.compare("hive_metastore",Qt::CaseInsensitive)==0; }

bool complete(const QueryResult& rows) {
    return rows.error.isEmpty() && !rows.cancelled && !rows.truncated && !rows.cellTruncated;
}

QueryResult query(Database& db,const QString& sql,const Cancellation& cancel,int maxRows=10000,int maxCell=65536) {
    auto rows=db.execute(sql,{maxRows,32*1024*1024,maxCell},cancel);
    if (rows.cancelled || cancel->load()) fail("操作已停止。");
    return rows;
}

QueryResult checked(Database& db,const QString& sql,const Cancellation& cancel,int maxRows=10000,int maxCell=65536) {
    auto rows=query(db,sql,cancel,maxRows,maxCell);
    if (!rows.error.isEmpty()) fail(rows.error);
    if (!complete(rows)) fail("Databricks 目录或定义超过完整读取上限。");
    return rows;
}

QString relationKind(const QString& nativeType) {
    if (nativeType=="MATERIALIZED_VIEW") return "materializedView";
    if (nativeType=="VIEW" || nativeType=="METRIC_VIEW") return "view";
    return "table";
}

CatalogNode relationNode(const QString& catalog,const QVector<QVariant>& row) {
    CatalogNode node;
    node.database=catalog;
    node.schema=row.value(0).toString();
    node.name=node.object=row.value(1).toString();
    node.detail=row.value(2).toString();
    node.kind=relationKind(node.detail);
    node.comment=row.value(3).toString();
    node.tableProperties["owner"]=row.value(4);
    node.key=row.value(5).toString();
    node.tableProperties["provider"]=row.value(6);
    node.tableProperties["created_on"]=row.value(5);
    return node;
}

QString relationCatalogSql(const QString& catalog,const QString& schema,const QString& name={}) {
    return "SELECT table_schema,table_name,table_type,comment,table_owner,CAST(created AS STRING),data_source_format FROM "+
        information(catalog,"tables")+" WHERE 1=1"+
        (schema.isEmpty() ? QString{} : " AND table_schema="+databricksLiteral(schema.toLower()))+
        (name.isEmpty() ? QString{} : " AND table_name="+databricksLiteral(name.toLower()))+" ORDER BY 1,2";
}

QString routineCatalogSql(const QString& catalog,const QString& schema,bool definitions) {
    return "SELECT routine_schema,routine_name,routine_type,comment,specific_name,"+
        QString(definitions ? "routine_definition" : "NULL")+" FROM "+information(catalog,"routines")+
        (schema.isEmpty() ? QString{} : " WHERE routine_schema="+databricksLiteral(schema.toLower()))+" ORDER BY 1,2,5";
}

CatalogNode routineNode(const QString& catalog,const QVector<QVariant>& row) {
    CatalogNode node;
    node.database=catalog;
    node.schema=row.value(0).toString();
    node.name=node.object=row.value(1).toString();
    node.kind=row.value(2).toString().toLower();
    node.comment=row.value(3).toString();
    node.key=row.value(4).toString();
    node.expandable=true;
    return node;
}

void readColumnDdl(TableDefinition& table) {
    const auto tokens=design::tokens(table.rawSql,kind);
    int depth=0;
    int angles=0;
    QString field;
    bool nextField=false;
    for (int i=0;i<tokens.size();++i) {
        const auto& token=tokens[i];
        if (token.kind==sql::TokenKind::Comment) continue;
        if (token.text=="(") {
            if (++depth==1) nextField=true;
        } else if (token.text==")") {
            if (--depth==0) break;
        } else if (depth==1) {
            const auto word=token.text.toUpper();
            if (token.text=="<" && (angles || (i>0 &&
                QStringList{"ARRAY","MAP","STRUCT"}.contains(tokens[i-1].text.toUpper())))) ++angles;
            else if ((token.text==">" || token.text==">>") && angles) angles=qMax(0,angles-int(token.text.size()));
            if (angles) continue;
            if (token.text==",") {
                nextField=true;
                continue;
            }
            if (nextField) {
                field=design::unquote(token.text);
                nextField=false;
                continue;
            }
            if (token.kind!=sql::TokenKind::Word || (word!="GENERATED" && word!="MASK" && word!="DEFAULT")) continue;
            const auto column=std::find_if(table.columns.begin(),table.columns.end(),[&](const auto& c){return c.name==field;});
            if (column==table.columns.end()) continue;
            if (word=="DEFAULT" && column->defaultExpression.isEmpty() && column->protectedReason.isEmpty()) {
                int end=i+1;
                int parentheses=0;
                while (end<tokens.size()) {
                    const auto next=tokens[end].text.toUpper();
                    if (parentheses==0 && (QStringList{",",")","COMMENT","NOT","MASK","CONSTRAINT"}.contains(next))) break;
                    if (next=="(") ++parentheses;
                    else if (next==")") --parentheses;
                    ++end;
                }
                if (end>i+1) column->defaultExpression=design::slice(table.rawSql,tokens[i+1].begin,tokens[end-1].end);
            } else if (word!="DEFAULT") {
                column->protectedReason="生成、标识或带屏蔽策略的字段需通过原生 SQL 修改。";
            }
        }
    }
}

void readConstraints(Database& db,TableDefinition& table,const Cancellation& cancel) {
    const auto catalog=table.node.database;
    const auto local=information(catalog,"key_column_usage");
    const auto scope=" WHERE t.table_catalog="+databricksLiteral(catalog.toLower())+
        " AND t.table_schema="+databricksLiteral(table.node.schema.toLower())+
        " AND t.table_name="+databricksLiteral(table.node.object.toLower());
    const QString key="constraint_catalog,constraint_schema,constraint_name";
    const auto rows=checked(db,"SELECT t.constraint_name,k.column_name,r.unique_constraint_catalog,"
        "r.unique_constraint_schema,r.unique_constraint_name,k.position_in_unique_constraint FROM "+
        information(catalog,"table_constraints")+" t JOIN "+local+" k USING("+key+") LEFT JOIN "+
        information(catalog,"referential_constraints")+" r USING("+key+")"+scope+
        " AND t.constraint_type='FOREIGN KEY' ORDER BY t.constraint_name,k.ordinal_position",cancel,4096);
    QMap<QString,TableObject> foreignKeys;
    QMap<QString,QVector<QVector<QVariant>>> parentKeys;
    for (const auto& row:rows.rows) {
        const auto name=row.value(0).toString();
        auto& object=foreignKeys[name];
        object.kind=TableObjectKind::ForeignKey;
        object.name=object.originalName=name;
        object.columns<<row.value(1).toString();
        const auto remoteCatalog=row.value(2).toString();
        const auto remoteSchema=row.value(3).toString();
        const auto remoteKey=row.value(4).toString();
        const auto foreignPosition=row.value(5).toInt();
        if (remoteCatalog.isEmpty() || remoteSchema.isEmpty() || remoteKey.isEmpty() || foreignPosition<1) {
            object.protectedReason="当前权限无法读取外键引用详情。";
            continue;
        }
        const auto parentId=identifier(remoteCatalog)+'.'+identifier(remoteSchema)+'.'+identifier(remoteKey);
        if (!parentKeys.contains(parentId)) {
            const auto referenced=query(db,"SELECT table_name,column_name,ordinal_position FROM "+
                information(remoteCatalog,"key_column_usage")+" WHERE constraint_schema="+databricksLiteral(remoteSchema)+
                " AND constraint_name="+databricksLiteral(remoteKey)+" ORDER BY ordinal_position",cancel,4096);
            parentKeys.insert(parentId,complete(referenced) ? referenced.rows : QVector<QVector<QVariant>>{});
        }
        for (const auto& values:parentKeys.value(parentId)) {
            if (values.value(2).toInt()!=foreignPosition) continue;
            object.referenceDatabase=remoteCatalog;
            object.referenceSchema=remoteSchema;
            object.referenceTable=values.value(0).toString();
            object.referenceColumns<<values.value(1).toString();
            break;
        }
        if (object.referenceColumns.size()!=object.columns.size())
            object.protectedReason="当前权限无法读取外键引用详情。";
    }
    for (const auto& foreign:foreignKeys) table.objects<<foreign;
    if (table.engine!="DELTA") return;
    const auto properties=checked(db,"SHOW TBLPROPERTIES "+databricksQualifiedName({},table.node),cancel,4096);
    for (const auto& row:properties.rows) {
        const auto key=row.value(0).toString();
        if (!key.startsWith("delta.constraints.",Qt::CaseInsensitive)) continue;
        TableObject object;
        object.kind=TableObjectKind::Check;
        object.name=object.originalName=key.mid(QStringLiteral("delta.constraints.").size());
        object.expression=row.value(1).toString();
        table.objects<<std::move(object);
    }
}

QString normalizeDdl(QString sql) {
    sql=sql.trimmed();
    if (!sql.endsWith(';')) sql+=';';
    return sql;
}
}

QString databricksLiteral(QString value) {
    value.replace("\\","\\\\").replace("'","\\'");
    return "'"+value+"'";
}

QString databricksQualifiedName(const ConnectionProfile& profile,const CatalogNode& node) {
    QStringList parts{identifier(catalogName(profile,node))};
    if (node.kind!="database") parts<<identifier(node.schema);
    if (node.kind!="database" && node.kind!="schema") parts<<identifier(node.object);
    return parts.join('.');
}

QString databricksDefinitionSql(const ConnectionProfile& profile,const CatalogNode& node) {
    const auto qualified=databricksQualifiedName(profile,node);
    if (node.kind=="database") return "DESCRIBE CATALOG EXTENDED "+qualified;
    if (node.kind=="schema") return "DESCRIBE SCHEMA EXTENDED "+qualified;
    if (node.kind=="function" || node.kind=="procedure") {
        return "SELECT routine_definition FROM "+information(catalogName(profile,node),"routines")+
            " WHERE routine_schema="+databricksLiteral(node.schema.toLower())+
            " AND routine_name="+databricksLiteral(node.object.toLower())+
            " AND routine_type="+databricksLiteral(node.kind.toUpper())+
            (node.key.isEmpty() ? QString{} : " AND specific_name="+databricksLiteral(node.key));
    }
    return "SHOW CREATE TABLE "+qualified;
}

CatalogResult loadDatabricksCatalog(Database& db,const ConnectionProfile& profile,const CatalogNode& parent,
                                   const Cancellation& cancel) {
    CatalogResult out;
    const auto catalog=catalogName(profile,parent);
    const auto child=[&](const QString& type,const QString& name) {
        CatalogNode node;
        node.kind=type;
        node.name=name;
        node.database=catalog;
        node.schema=parent.schema;
        node.object=parent.object;
        return node;
    };
    const auto collect=[&](const QString& command) {
        auto rows=query(db,command,cancel);
        out.error=rows.error;
        out.truncated|=rows.truncated || rows.cellTruncated;
        return rows.rows;
    };
    if (parent.kind=="connection") {
        for (const auto& row:collect("SHOW CATALOGS")) {
            const auto name=row.value(0).toString();
            if (name.isEmpty()) continue;
            auto node=child("database",name);
            node.database=name;
            out.nodes<<std::move(node);
        }
    } else if (parent.kind=="database") {
        for (const auto& row:collect("SHOW SCHEMAS IN "+identifier(catalog))) {
            const auto name=row.value(0).toString();
            if (name.isEmpty()) continue;
            auto node=child("schema",name);
            node.schema=name;
            out.nodes<<std::move(node);
        }
    } else if (parent.kind=="schema") {
        out.nodes<<child("tables","表")<<child("views","视图")<<child("functions","函数");
        if (!hiveMetastore(catalog))
            out.nodes<<child("materializedViews","物化视图")<<child("procedures","存储过程");
    } else if (parent.kind=="tables" || parent.kind=="views" || parent.kind=="materializedViews") {
        const QString objects=parent.kind=="tables" ? "table" : parent.kind=="views" ? "view" : "materializedView";
        if (hiveMetastore(catalog)) {
            if (parent.kind=="materializedViews") return out;
            const auto schema=identifier(catalog)+'.'+identifier(parent.schema);
            QSet<QString> views;
            for (const auto& row:collect("SHOW VIEWS IN "+schema))
                if (!row.value(2).toBool() && row.value(0).toString()==parent.schema) views.insert(row.value(1).toString());
            if (!out.error.isEmpty()) return out;
            for (const auto& row:collect("SHOW TABLES IN "+schema)) {
                const auto name=row.value(1).toString();
                if (row.value(2).toBool() || row.value(0).toString()!=parent.schema ||
                    name.isEmpty() || views.contains(name)!=(parent.kind=="views")) continue;
                auto node=child(objects,name);
                node.object=name;
                node.detail=objects=="table" ? "HIVE" : "VIEW";
                out.nodes<<std::move(node);
            }
        } else {
            for (const auto& row:collect(relationCatalogSql(catalog,parent.schema))) {
                auto node=relationNode(catalog,row);
                if (!node.object.isEmpty() && node.kind==objects) out.nodes<<std::move(node);
            }
        }
    } else if (parent.kind=="functions" || parent.kind=="procedures") {
        const QString object=parent.kind=="functions" ? "function" : "procedure";
        if (hiveMetastore(catalog)) {
            if (object=="procedure") return out;
            const auto schema=identifier(catalog)+'.'+identifier(parent.schema);
            const auto prefix=catalog+'.'+parent.schema+'.';
            for (const auto& row:collect("SHOW USER FUNCTIONS IN "+schema)) {
                const auto qualified=row.value(0).toString();
                if (!qualified.startsWith(prefix,Qt::CaseInsensitive)) continue;
                auto node=child(object,qualified.mid(prefix.size()));
                node.object=node.name;
                node.expandable=false;
                node.tableProperties["hiveRoutine"]=true;
                out.nodes<<std::move(node);
            }
        } else {
            for (const auto& row:collect(routineCatalogSql(catalog,parent.schema,false))) {
                auto node=routineNode(catalog,row);
                if (!node.object.isEmpty() && node.kind==object) out.nodes<<std::move(node);
            }
        }
    }
    return out;
}

CatalogNode readDatabricksObject(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                                 const Cancellation& cancel) {
    const auto catalog=catalogName(profile,node);
    if (QStringList{"table","view","materializedView"}.contains(node.kind) && !hiveMetastore(catalog)) {
        const auto rows=checked(db,relationCatalogSql(catalog,node.schema,node.object),cancel,2);
        if (rows.rows.size()!=1) fail("目录中没有唯一匹配的 Databricks 对象，请刷新。");
        auto found=relationNode(catalog,rows.rows.front());
        if (found.kind!=node.kind || (!node.key.isEmpty() && node.key!=found.key))
            fail("Databricks 对象已变化，请刷新后重试。");
        return found;
    }
    auto exact=node;
    exact.database=catalog;
    if (node.kind=="database" || node.kind=="schema") {
        const auto description=checked(db,databricksDefinitionSql(profile,exact),cancel,128);
        if (description.rows.isEmpty()) fail("Databricks 没有返回命名空间属性。");
        for (const auto& row:description.rows) {
            const auto key=row.value(0).toString().trimmed().toLower();
            if (key=="comment") exact.comment=row.value(1).toString();
            else if (!key.isEmpty()) exact.tableProperties[key]=row.value(1);
        }
        return exact;
    }
    auto parent=exact;
    parent.kind=node.kind=="table" ? "tables" : node.kind=="view" ? "views" :
        node.kind=="function" ? "functions" : "procedures";
    const auto found=loadDatabricksCatalog(db,profile,parent,cancel);
    if (!found.error.isEmpty()) fail(found.error);
    if (found.truncated) fail("Databricks 目录超过完整读取上限。");
    QVector<CatalogNode> matches;
    for (const auto& candidate:found.nodes)
        if (candidate.object.compare(node.object,Qt::CaseInsensitive)==0 &&
            (node.key.isEmpty() || candidate.key==node.key)) matches<<candidate;
    if (matches.size()!=1) fail("目录中没有唯一匹配的 Databricks 对象，请刷新。");
    return matches.front();
}

bool databricksManagedTable(const CatalogNode& node) {
    const auto format=node.tableProperties.value("provider").toString().toUpper();
    return node.kind=="table" && node.detail=="MANAGED" && !node.key.isEmpty() &&
        !isSystemCatalogNode(kind,node) && (format=="DELTA" || format=="ICEBERG");
}

TableDefinition readDatabricksTable(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                                    const Cancellation& cancel,bool details) {
    TableDefinition table;
    table.node=readDatabricksObject(db,profile,node,cancel);
    if (node.tableProperties.contains("queryEditIdentity"))
        table.node.tableProperties["queryEditIdentity"]=node.tableProperties.value("queryEditIdentity");
    table.exists=true;
    table.comment=table.node.comment;
    table.engine=table.node.tableProperties.value("provider").toString().toUpper();
    const auto catalog=table.node.database;
    const auto qualified=databricksQualifiedName(profile,table.node);
    const auto scope=" WHERE table_schema="+databricksLiteral(table.node.schema.toLower())+
        " AND table_name="+databricksLiteral(table.node.object.toLower());
    const auto hive=hiveMetastore(catalog);
    if (hive) {
        const auto rows=checked(db,"DESCRIBE TABLE "+qualified,cancel,4096);
        for (const auto& row:rows.rows) {
            const auto name=row.value(0).toString();
            if (name.trimmed().isEmpty() || name.startsWith("#")) break;
            TableColumn column;
            column.name=column.originalName=name;
            column.type=row.value(1).toString();
            column.comment=row.value(2).toString();
            table.columns<<std::move(column);
        }
    } else {
        const auto rows=checked(db,"SELECT column_name,full_data_type,column_default,is_nullable,comment FROM "+
            information(catalog,"columns")+scope+" ORDER BY ordinal_position",cancel,4096);
        for (const auto& row:rows.rows) {
            TableColumn column;
            column.name=column.originalName=row.value(0).toString();
            column.type=row.value(1).toString();
            column.defaultExpression=row.value(2).toString();
            column.nullable=row.value(3).toString()!="NO";
            column.comment=row.value(4).toString();
            table.columns<<std::move(column);
        }
    }
    if (table.columns.isEmpty()) fail("Databricks 没有返回字段。");
    if (node.kind=="table" && !hive) {
        const auto constraints=information(catalog,"table_constraints");
        const auto keys=information(catalog,"key_column_usage");
        const auto rows=checked(db,"SELECT k.column_name,k.ordinal_position,t.constraint_name FROM "+constraints+" t JOIN "+
            keys+" k USING(constraint_catalog,constraint_schema,constraint_name) WHERE t.table_schema="+
            databricksLiteral(table.node.schema.toLower())+" AND t.table_name="+databricksLiteral(table.node.object.toLower())+
            " AND t.constraint_type='PRIMARY KEY' ORDER BY k.ordinal_position",cancel,4096);
        for (const auto& row:rows.rows) {
            const auto name=row.value(0).toString();
            const auto column=std::find_if(table.columns.begin(),table.columns.end(),[&](const auto& c){return c.name==name;});
            const auto position=row.value(1).toInt();
            if (column==table.columns.end() || position<1) fail("Databricks 主键目录与字段不一致。");
            column->primaryKey=position;
            table.primaryKeyName=row.value(2).toString();
        }
    }
    if (details || node.kind=="table") {
        const auto result=checked(db,databricksDefinitionSql(profile,table.node),cancel,2,1024*1024);
        if (result.rows.size()!=1) fail("Databricks 没有返回唯一的对象定义。");
        table.rawSql=result.rows.front().value(0).toString();
        if (table.rawSql.trimmed().isEmpty()) fail("Databricks 没有返回完整的对象定义。");
    }
    if (node.kind=="table") readColumnDdl(table);
    if (node.kind=="table" && !hive) {
        if (details) readConstraints(db,table,cancel);
        const auto described=query(db,"DESCRIBE TABLE EXTENDED "+qualified+" AS JSON",cancel,1,1024*1024);
        const auto document=complete(described) ? QJsonDocument::fromJson(described.rows.value(0).value(0).toByteArray()) : QJsonDocument{};
        if (document.isObject()) {
            const auto props=document.object();
            table.node.tableProperties["storage_location"]=props.value("location").toString();
            table.node.tableProperties["databricksJsonVerified"]=true;
        }
    }
    if (databricksManagedTable(table.node)) {
        const auto detail=query(db,"DESCRIBE DETAIL "+qualified,cancel,1);
        if (complete(detail) && detail.rows.size()==1) {
            const auto names=detail.columns;
            const auto row=detail.rows.front();
            const auto raw=row.value(names.indexOf("tableFeatures")).toString();
            if (raw.split(QRegularExpression("[^A-Za-z0-9_]+"),Qt::SkipEmptyParts).contains("catalogManaged"))
                table.node.tableProperties["databricksCatalogCommits"]=true;
        }
        const auto properties=query(db,"SHOW TBLPROPERTIES "+qualified,cancel,4096);
        if (complete(properties)) {
            for (const auto& row:properties.rows) {
                const auto key=row.value(0).toString();
                const auto value=row.value(1).toString();
                if ((key=="delta.feature.catalogManaged" && value=="supported") ||
                    (key=="catalogManaged" && value=="true"))
                    table.node.tableProperties["databricksCatalogCommits"]=true;
            }
        }
    }
    table.detailsLoaded=details;
    return table;
}

SourceDefinition readDatabricksSource(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                                      const Cancellation& cancel) {
    SourceDefinition result;
    result.node=readDatabricksObject(db,profile,node,cancel);
    result.exists=true;
    const auto catalog=result.node.database;
    if (result.node.tableProperties.value("hiveRoutine").toBool()) {
        const auto described=checked(db,"DESCRIBE FUNCTION EXTENDED "+databricksQualifiedName(profile,result.node),cancel,256);
        QStringList lines;
        for (const auto& row:described.rows) lines<<row.value(0).toString();
        result.sql=lines.join('\n');
        result.creationContext["readOnlyDefinition"]=true;
        result.creationContext["readOnlyReason"]="Hive metastore 外部函数主体由其注册资源提供。";
        return result;
    }
    const auto ddl=checked(db,databricksDefinitionSql(profile,result.node),cancel,2,1024*1024);
    if (ddl.rows.size()!=1) fail("未定位到唯一的 Databricks 源对象。");
    result.sql=ddl.rows.front().value(0).toString().trimmed();
    if (isRoutineObject(node.kind)) {
        const auto identity=" WHERE specific_schema="+databricksLiteral(result.node.schema)+
            " AND specific_name="+databricksLiteral(result.node.key);
        const auto routine=checked(db,"SELECT data_type,full_data_type,routine_body FROM "+
            information(catalog,"routines")+identity,cancel,2);
        if (routine.rows.size()!=1) fail("Databricks 例程在读取期间发生变化。");
        result.creationContext["databricksReturnsTable"]=routine.rows.front().value(0).toString().compare("TABLE",Qt::CaseInsensitive)==0;
        result.creationContext["language"]=routine.rows.front().value(2).toString();
        const auto parameters=checked(db,"SELECT parameter_name,parameter_mode,full_data_type FROM "+
            information(catalog,"parameters")+identity+" AND ordinal_position>0 ORDER BY ordinal_position",cancel,256);
        for (const auto& row:parameters.rows) {
            auto argument=result.node;
            argument.kind="parameter";
            argument.name=row.value(0).toString();
            argument.detail=row.value(1).toString()+" "+row.value(2).toString();
            argument.expandable=false;
            result.parameters<<std::move(argument);
        }
    }
    if (!result.sql.startsWith("CREATE",Qt::CaseInsensitive)) {
        result.creationContext["readOnlyDefinition"]=true;
        result.creationContext["readOnlyReason"]="当前权限未返回可重新执行的完整定义。";
    }
    return result;
}

QString databricksCallSql(const ConnectionProfile& profile,const SourceDefinition& source) {
    const auto routine=databricksQualifiedName(profile,source.node);
    QStringList args,setup,outputs;
    const auto invocationId=QUuid::createUuid().toString(QUuid::Id128).left(8);
    for (const auto& parameter:source.parameters) {
        const auto mode=parameter.detail.section(' ',0,0).toUpper();
        const auto type=parameter.detail.section(' ',1).trimmed();
        if (!QStringList{"IN","OUT","INOUT"}.contains(mode) || type.isEmpty()) fail("Databricks 参数目录不完整。");
        design::expression("("+type+")",kind);
        auto label=parameter.name;
        label.replace("*/","* /").replace('\n',' ').replace('\r',' ');
        if (mode=="IN") {
            args<<"CAST(NULL AS "+type+") /* "+label+" */";
        } else {
            const auto symbol=identifier("ndg_"+invocationId+"_"+QString::number(args.size()+1));
            setup<<"DECLARE VARIABLE "+symbol+" "+type+" DEFAULT NULL;";
            args<<"session."+symbol;
            outputs<<"session."+symbol+" AS "+identifier(parameter.name);
        }
    }
    const auto call=routine+"("+args.join(", ")+")";
    if (source.node.kind=="function")
        return source.creationContext.value("databricksReturnsTable").toBool() ?
            "SELECT * FROM "+call+";" : "SELECT "+call+" AS result;";
    setup<<"CALL "+call+";";
    if (!outputs.isEmpty()) setup<<"SELECT "+outputs.join(", ")+";";
    return setup.join('\n');
}

MetadataSnapshot collectDatabricksMetadata(Database& db,const ConnectionProfile& profile,const QString& schema,
                                          const Cancellation& cancel,bool definitions) {
    MetadataSnapshot snapshot;
    snapshot.driver=kind;
    snapshot.profileId=profile.id;
    snapshot.identity=metadataIdentity(profile);
    snapshot.caseSensitive=false;
    snapshot.database=profile.database;
    snapshot.schema=schema;
    snapshot.serverVersion=db.serverVersion();
    snapshot.definitionsRead=definitions;
    snapshot.refreshedMs=QDateTime::currentMSecsSinceEpoch();
    if (snapshot.database.isEmpty())
        snapshot.database=checked(db,"SELECT current_catalog()",cancel,1).rows.value(0).value(0).toString();
    if (snapshot.database.isEmpty()) fail("无法确定当前 Databricks Catalog。");
    const auto catalog=snapshot.database;
    snapshot.key=metadataKey(profile,catalog,schema);
    const auto append=[&](const CatalogNode& node)->MetadataObject& {
        if (snapshot.objects.size()>=20000) fail("Databricks 目录超过上限，请选择单个 Schema。");
        MetadataObject object;
        object.kind=node.kind;
        object.database=catalog;
        object.schema=node.schema;
        object.name=node.name;
        object.comments=node.comment;
        object.type=node.detail;
        object.key=metadataObjectFingerprint(node.kind,node.schema,node.name+node.key);
        snapshot.objects<<std::move(object);
        return snapshot.objects.last();
    };
    CatalogNode root;
    root.kind="database";
    root.database=root.name=catalog;
    append(root);
    if (hiveMetastore(catalog)) {
        const auto listed=loadDatabricksCatalog(db,profile,root,cancel);
        if (!listed.error.isEmpty()) fail(listed.error);
        snapshot.tablesComplete=!listed.truncated;
        for (auto group:listed.nodes) {
            if (!schema.isEmpty() && group.schema.compare(schema,Qt::CaseInsensitive)!=0) continue;
            append(group);
            for (const auto& type:{"tables","views","functions"}) {
                group.kind=type;
                const auto leaf=loadDatabricksCatalog(db,profile,group,cancel);
                if (!leaf.error.isEmpty()) fail(leaf.error);
                snapshot.tablesComplete&=!leaf.truncated;
                for (const auto& node:leaf.nodes) append(node);
            }
        }
        snapshot.objectWarning="Hive metastore 仅提供基础对象目录。";
        return snapshot;
    }
    const auto schemaFilter=databricksLiteral(schema.toLower());
    const auto schemas=query(db,"SELECT schema_name,comment FROM "+information(catalog,"schemata")+
        (schema.isEmpty() ? QString{} : " WHERE schema_name="+schemaFilter),cancel);
    for (const auto& row:schemas.rows) {
        CatalogNode node;
        node.kind="schema";
        node.name=node.schema=row.value(0).toString();
        node.comment=row.value(1).toString();
        append(node);
    }
    const auto relations=query(db,relationCatalogSql(catalog,schema),cancel);
    if (!relations.error.isEmpty()) fail(relations.error);
    QMap<QPair<QString,QString>,int> relationOffsets;
    for (const auto& row:relations.rows) {
        const auto& object=append(relationNode(catalog,row));
        relationOffsets[{object.schema,object.name}]=snapshot.objects.size()-1;
    }
    const auto columns=query(db,"SELECT table_schema,table_name,column_name,full_data_type,ordinal_position,comment FROM "+
        information(catalog,"columns")+(schema.isEmpty() ? QString{} : " WHERE table_schema="+schemaFilter)+
        " ORDER BY 1,2,5",cancel,100000);
    for (const auto& row:columns.rows) {
        const auto offset=relationOffsets.value({row.value(0).toString(),row.value(1).toString()},-1);
        if (offset<0) continue;
        MetadataColumn column;
        column.name=row.value(2).toString();
        column.type=row.value(3).toString();
        column.ordinal=row.value(4).toInt();
        column.comments=row.value(5).toString();
        snapshot.objects[offset].columns<<std::move(column);
    }
    const auto routines=query(db,routineCatalogSql(catalog,schema,definitions),cancel);
    bool definitionsVisible=true;
    for (const auto& row:routines.rows) {
        auto& object=append(routineNode(catalog,row));
        object.type=row.value(4).toString();
        object.definition=row.value(5).toString();
        definitionsVisible&=!object.definition.isEmpty();
    }
    snapshot.tablesComplete=complete(schemas) && complete(relations);
    snapshot.columnsComplete=complete(columns);
    snapshot.routinesComplete=complete(routines);
    snapshot.commentsRead=true;
    snapshot.commentsComplete=snapshot.tablesComplete && snapshot.columnsComplete && snapshot.routinesComplete;
    snapshot.definitionsComplete=definitions && snapshot.routinesComplete && definitionsVisible;
    if (definitions && !snapshot.definitionsComplete)
        snapshot.objectWarning="当前 Databricks 权限可能不包含全部例程正文。";
    snapshot.refreshedMs=QDateTime::currentMSecsSinceEpoch();
    return snapshot;
}QString exportDatabricksNamespace(const ConnectionProfile& profile,const CatalogNode& node,
                                  const QString& path,const TaskContext& task) {
    try {
        if (profile.driver!=kind || (node.kind!="database" && node.kind!="schema") ||
            isSystemCatalogNode(kind,node) || path.isEmpty())
            fail("请选择要导出的 Databricks Catalog 或 Schema。");
        auto scoped=profile;
        scoped.database=catalogName(profile,node);
        scoped.advanced.initialSql.clear();
        auto connection=connectDatabase(scoped);
        const auto namespaceNode=readDatabricksObject(*connection,scoped,node,task.cancel);
        const auto catalog=namespaceNode.database;
        const auto scope=[&](const CatalogNode& parent) {
            const auto result=loadDatabricksCatalog(*connection,scoped,parent,task.cancel);
            if (!result.error.isEmpty()) fail(result.error);
            if (result.truncated || result.cancelled) fail("对象目录未完整读取。");
            return result.nodes;
        };
        const auto schemas=node.kind=="schema" ? QVector<CatalogNode>{namespaceNode} : scope(namespaceNode);
        struct ExportObject { CatalogNode node; QString ddl; QVector<int> dependencies; };
        QVector<ExportObject> objects;
        QMap<QString,int> offsets;
        const auto nameKey=[](const QString& owner,const QString& name) {
            return owner.toLower()+QChar(0x1f)+name.toLower();
        };
        const auto append=[&](const CatalogNode& object) {
            if (objects.size()>=10000) fail("Databricks 结构导出最多支持 10000 个对象。");
            if (isSystemCatalogNode(kind,object)) return;
            QString ddl;
            if (isRoutineObject(object.kind)) ddl=readDatabricksSource(*connection,scoped,object,task.cancel).sql;
            else {
                const auto result=checked(*connection,databricksDefinitionSql(scoped,object),task.cancel,2,1024*1024);
                if (result.rows.size()==1) ddl=result.rows.front().value(0).toString().trimmed();
            }
            if (!ddl.startsWith("CREATE",Qt::CaseInsensitive))
                fail("无法导出对象 "+databricksQualifiedName(scoped,object)+" 的完整定义。");
            const auto key=nameKey(object.schema,object.object);
            // Relations and routines occupy separate namespaces.
            offsets[(isRoutineObject(object.kind) ? "routine:" : "relation:")+key]=objects.size();
            objects<<ExportObject{object,normalizeDdl(std::move(ddl)),{}};
        };
        for (const auto& schema:schemas) {
            if (isSystemCatalogNode(kind,schema)) continue;
            for (auto folder:scope(schema))
                for (const auto& object:scope(folder)) append(object);
        }
        for (int index=0;index<objects.size();++index) {
            auto& item=objects[index];
            const auto tokens=design::tokens(item.ddl,kind);
            for (int i=0;i<tokens.size();++i) {
                const auto& token=tokens[i];
                const auto word=token.text.toUpper();
                const bool followsRelation=token.kind==sql::TokenKind::Word &&
                    (word=="FROM" || word=="JOIN" || word=="REFERENCES");
                const bool followsCall=token.kind==sql::TokenKind::Word && word=="CALL";
                int next=i+(followsRelation || followsCall ? 1 : 0);
                QStringList parts;
                for (;next<tokens.size();next+=2) {
                    const auto& candidate=tokens[next];
                    if (candidate.kind!=sql::TokenKind::Identifier && candidate.kind!=sql::TokenKind::Word) break;
                    parts<<design::unquote(candidate.text);
                    if (next+1>=tokens.size() || tokens[next+1].text!=".") { ++next;break; }
                }
                if (parts.isEmpty() || parts.size()>3 ||
                    (parts.size()==3 && parts.front().compare(catalog,Qt::CaseInsensitive)!=0)) continue;
                const bool function=next<tokens.size() && tokens[next].text=="(" && !followsRelation;
                if (!followsRelation && !followsCall && !function) continue;
                const auto owner=parts.size()>1 ? parts[parts.size()-2] : item.node.schema;
                const auto key=nameKey(owner,parts.last());
                auto dependency=offsets.value(QString(followsCall || function ? "routine:" : "relation:")+key,-1);
                if (followsRelation && dependency<0 && next<tokens.size() && tokens[next].text=="(" && word!="REFERENCES")
                    dependency=offsets.value("routine:"+key,-1);
                if (dependency>=0 && dependency!=index && !item.dependencies.contains(dependency))
                    item.dependencies<<dependency;
            }
        }
        QSaveFile output(path);
        if (!output.open(QIODevice::WriteOnly)) fail(output.errorString());
        const auto write=[&](const QString& value) {
            if (task.cancel->load()) fail("操作已停止。");
            const auto bytes=value.toUtf8();
            if (output.write(bytes)!=bytes.size()) fail(output.errorString());
        };
        write("-- Quesail Databricks SQL structure export. Prepare referenced storage and objects in other catalogs before restoring.\n");
        if (node.kind=="database" && !hiveMetastore(catalog))
            write("CREATE CATALOG IF NOT EXISTS "+identifier(catalog)+
                (namespaceNode.comment.isEmpty() ? QString{} : " COMMENT "+databricksLiteral(namespaceNode.comment))+";\n");
        write("USE CATALOG "+identifier(catalog)+";\n");
        for (const auto& schema:schemas) {
            if (isSystemCatalogNode(kind,schema)) continue;
            write("CREATE SCHEMA IF NOT EXISTS "+databricksQualifiedName(scoped,schema)+";\n");
        }
        QSet<int> written;
        QString currentSchema;
        while (written.size()<objects.size()) {
            const auto previousSize=written.size();
            for (int i=0;i<objects.size();++i) {
                const auto& item=objects[i];
                if (written.contains(i) || std::any_of(item.dependencies.cbegin(),item.dependencies.cend(),
                    [&](int dependency){return !written.contains(dependency);})) continue;
                if (currentSchema!=item.node.schema) {
                    currentSchema=item.node.schema;
                    write("\nUSE SCHEMA "+identifier(currentSchema)+";\n");
                }
                write(item.ddl+"\n");
                written.insert(i);
                if (task.report) task.report({written.size(),objects.size(),TaskUnit::Items,"正在导出 Databricks 结构"});
            }
            if (written.size()==previousSize)
                fail("检测到循环依赖，无法生成有顺序保证的 Databricks 结构脚本。");
        }
        if (task.cancel->load()) fail("操作已停止。");
        if (!output.commit()) fail(output.errorString());
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}

}
