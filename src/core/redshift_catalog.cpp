#include "quesail/redshift_catalog.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/view_design.hpp"
#include "jdbc_catalog.hpp"
#include <QRegularExpression>
#include <algorithm>

namespace quesail {
namespace {
using K=DatabaseKind;
[[noreturn]] void fail(const QString& message) {
    throw std::runtime_error(message.toStdString());
}
QueryResult read(Database& db, const QString& sql, QueryLimits limits, const Cancellation& cancel) {
    const auto result=db.executeDefinition(sql,limits,cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("Redshift 对象目录超过完整读取上限。");
    return result;
}
QString identifier(const QString& name) {
    if (name.isEmpty() || name.toUtf8().size()>127 || name.contains(QChar::Null))
        fail("请指定有效的 Redshift 对象名称。");
    return quoteIdentifier(name,K::Redshift);
}
QString literal(QString value) {
    return "'"+value.replace("'","''")+"'";
}
}
QString redshiftCurrentDatabase(Database& db,const QString& expected,const Cancellation& cancel) {
    const auto result=read(db,"SELECT current_database()",{2,8192,1024},cancel);
    const auto name=result.rows.value(0).value(0).toString();
    if (result.rows.size()!=1 || name.isEmpty() || (!expected.isEmpty() && name!=expected))
        fail("Redshift 会话当前数据库与所选对象不一致。");
    return name;
}

CatalogResult loadRedshiftRelations(Database& db,const CatalogNode& parent,const Cancellation& cancel) {
    CatalogResult output;
    const auto database=redshiftCurrentDatabase(db,parent.database,cancel);
    const auto prefix="SHOW TABLES FROM SCHEMA "+identifier(database)+"."+identifier(parent.schema);
    const auto result=read(db,prefix,{10000,12*1024*1024,16384},cancel);
    QHash<QString,qsizetype> columns;
    for(qsizetype i=0;i<result.columns.size();++i) columns.insert(result.columns[i].toLower(),i);
    if (!columns.contains("table_subtype") && columns.contains("table_sub_type"))
        columns.insert("table_subtype",columns.value("table_sub_type"));
    for (const auto& name:{"table_name","database_name","schema_name","table_type","table_subtype"})
        if (!columns.contains(name)) fail("Redshift SHOW TABLES 未返回完整关系分类。");
    for (const auto& row:result.rows) {
        const auto column=[&](const QString& name){return row.value(columns.value(name,-1)).toString();};
        if (column("database_name")!=database || column("schema_name")!=parent.schema) continue;
        const auto name=column("table_name");
        if (name.isEmpty() || (!parent.object.isEmpty() && name!=parent.object)) continue;
        const auto subtype=column("table_subtype").toUpper();
        const auto type=column("table_type").toUpper();
        const auto kind=subtype.endsWith("MATERIALIZED VIEW") ? QString("materializedView") :
            type=="VIEW" ? QString("view") : QString("table");
        if (parent.object.isEmpty() &&
            ((parent.kind=="views" && kind!="view") || (parent.kind=="materializedViews" && kind!="materializedView") ||
             (parent.kind=="tables" && kind!="table"))) continue;
        auto node=parent;
        node.database=database;
        node.kind=kind;
        node.name=node.object=name;
        node.detail=type;
        node.comment=column("remarks");
        node.tableProperties["redshiftSubtype"]=subtype;
        node.tableProperties["redshiftOwner"]=column("owner");
        node.expandable=true;
        output.nodes<<std::move(node);
    }
    return output;
}

SourceDefinition readRedshiftView(Database& db,const ConnectionProfile& profile,
                                  const CatalogNode& input,const Cancellation& cancel) {
    auto matches=loadRedshiftRelations(db,input,cancel);
    if (matches.nodes.size()!=1 || matches.nodes.front().kind!=input.kind)
        fail("Redshift 视图类型或名称已变化，请刷新目录。");
    auto node=matches.nodes.front();
    const auto identity=db.executeBound(
        "SELECT c.oid::varchar FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n "
        "ON n.oid=c.relnamespace WHERE n.nspname=? AND c.relname=?",
        {node.schema,node.object},{2,8192,1024},cancel);
    if (identity.cancelled || cancel->load()) fail("操作已停止。");
    if (!identity.error.isEmpty()) fail(identity.error);
    const auto oid=identity.rows.value(0).value(0).toString();
    const auto type=node.tableProperties.value("redshiftSubtype").toString();
    if (type!="ICEBERG MATERIALIZED VIEW" && (identity.truncated || identity.cellTruncated ||
        identity.rows.size()!=1 || oid.isEmpty() || (!input.key.isEmpty() && input.key!=oid)))
        fail("未能确认 Redshift 视图身份，请刷新目录。");
    node.key=oid;
    SourceDefinition result;
    result.node=node;
    result.exists=true;
    const auto query=read(db,"SHOW VIEW "+viewQualifiedName(profile,node),{2,4*1024*1024,2*1024*1024},cancel);
    auto source=query.rows.value(0).value(0).toString().trimmed();
    if (query.rows.size()!=1 || source.isEmpty()) fail("未能完整读取 Redshift 视图定义。");
    if (node.kind=="materializedView") {
        result.sql=source;
        result.creationContext["readOnlyDefinition"]=true;
        result.creationContext["readOnlyReason"]="在物化视图设置中调整刷新计划。替换查询定义需要重新创建视图。";
        if (type=="MATERIALIZED VIEW") {
            const auto info=read(db,"SELECT * FROM svv_mv_info WHERE TRIM(database_name)="+
                literal(node.database)+" AND TRIM(schema_name)="+literal(node.schema)+
                " AND TRIM(name)="+literal(node.object),{2,8192,1024},cancel);
            if (info.rows.size()==1) {
                const auto& row=info.rows.front();
                const auto column=[&](const QString& key) {
                    const auto index=std::find_if(info.columns.cbegin(),info.columns.cend(),[&](const QString& name) {
                        return name.compare(key,Qt::CaseInsensitive)==0;
                    });
                    return index==info.columns.cend() ? QVariant{} : row.value(index-info.columns.cbegin());
                };
                const auto flag=[&](const QString& key) {
                    return column(key).toString().trimmed().toLower();
                };
                const auto automatic=flag("autorefresh");
                if (automatic=="t" || automatic=="true" || automatic=="1") result.node.tableProperties["refreshMode"]="YES";
                else if (automatic=="f" || automatic=="false" || automatic=="0") result.node.tableProperties["refreshMode"]="NO";
                bool validInterval=false;
                const auto interval=column("autorefresh_interval").toInt(&validInterval);
                if (validInterval && interval>=60 && interval<=86400) {
                    const auto usesDefault=flag("has_default_autorefresh_interval");
                    if (usesDefault=="t" || usesDefault=="true" || usesDefault=="1")
                        result.node.tableProperties["refreshInterval"]="DEFAULT";
                    else if (usesDefault=="f" || usesDefault=="false" || usesDefault=="0")
                        result.node.tableProperties["refreshInterval"]=QString::number(interval);
                }
                if (result.node.tableProperties.value("refreshMode")=="NO" &&
                    std::any_of(info.columns.cbegin(),info.columns.cend(),[](const QString& name) {
                        return name.compare("autorefresh_interval",Qt::CaseInsensitive)==0;
                    }) && !result.node.tableProperties.contains("refreshInterval"))
                    result.node.tableProperties["refreshInterval"]="DEFAULT";
                result.creationContext["stale"]=column("is_stale").toString();
                result.creationContext["state"]=column("state").toString();
            }
        } else {
            result.creationContext["readOnlyReason"]="此入口仅管理 Redshift 原生物化视图的刷新。";
        }
        return result;
    }
    if (!source.startsWith("CREATE ",Qt::CaseInsensitive)) {
        const auto columns=readJdbcTable(db,node,cancel,false,true);
        QStringList aliases;
        for (const auto& column:columns.columns) aliases<<identifier(column.name);
        while (source.endsWith(';')) source.chop(1);
        if (type=="LATE BINDING VIEW" && !QRegularExpression(R"(\bWITH\s+NO\s+SCHEMA\s+BINDING\s*$)",QRegularExpression::CaseInsensitiveOption).match(source).hasMatch())
            source+="\nWITH NO SCHEMA BINDING";
        source="CREATE VIEW "+viewQualifiedName(profile,node)+" ("+aliases.join(", ")+") AS\n"+source+";";
    }
    result.sql=source;
    return result;
}
}
