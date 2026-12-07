#include "quesail/oscar.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/view_design.hpp"
#include "jdbc_catalog.hpp"
#include <QJsonArray>
#include <QRegularExpression>
#include <stdexcept>

namespace quesail {
namespace {
constexpr auto kind=DatabaseKind::Oscar;
constexpr auto materializedCatalog="INFO_SCHEM.V_SYS_MVIEWS";

[[noreturn]] void fail(const QString& message) {
    throw std::runtime_error(message.toStdString());
}
bool complete(const QueryResult& result) {
    return !result.cancelled && result.error.isEmpty() && !result.truncated && !result.cellTruncated;
}
QueryResult viewCatalog(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    return db.executeBound(QString("SELECT MVIEWOID, REFRESHMODE, ENABLE_REWRITE, CTIME, REFJOB_ID, KIND, SNAPTIME FROM ")+
        materializedCatalog+" WHERE SCHEMANAME=? AND MVIEWNAME=?",
        {node.schema,node.object},{2,16384,2048},cancel);
}
void validView(const CatalogNode& node) {
    if (node.schema.isEmpty() || node.object.isEmpty())
        fail("请选择神通视图。");
}
QString materializedHeader(const ConnectionProfile& profile, const CatalogNode& node,
                           const QJsonObject& options) {
    return "CREATE MATERIALIZED VIEW " + viewQualifiedName(profile, node) +
        " (" + options.value("aliases").toString() + ")" +
        " TABLESPACE " + quoteIdentifier(options.value("tablespace").toString(), kind) +
        " BUILD IMMEDIATE REFRESH COMPLETE ON DEMAND " +
        QString(options.value("rewrite").toBool() ? "ENABLE" : "DISABLE") + " QUERY REWRITE AS";
}
QJsonObject oscarMaterializedOptions(Database& db, const CatalogNode& node,
                                    const QVector<QVariant>& view, const Cancellation& cancel) {
    // The OSCAR catalog stores demand (D) independently of the complete refresh method (C).
    if (view.size() != 7 || view[1].toString() != "D" || view[5].toString() != "C" ||
        view[3].toString().isEmpty() || view[6].isNull() ||
        (!view[4].isNull() && view[4].toString() != "0") || isSystemCatalogNode(kind,node))
        return {};
    const auto storage = db.executeBound(
        "SELECT CURRENT_DATABASE(), CURRENT_USER_ID(), C.RELOWNER, SYS_GET_TABLESPACE_NAME(C.OID), "
        "C.RELACL IS NULL AND NOT C.RELHASINDEX AND C.RELTRIGGERS=0 "
        "AND NOT EXISTS (SELECT 1 FROM INFO_SCHEM.V_SYS_DESCRIPTION D WHERE D.OBJOID=C.OID AND D.CLASSOID=1259) "
        "AND NOT EXISTS (SELECT 1 FROM INFO_SCHEM.V_SYS_ATTRIBUTE A WHERE A.ATTRELID=C.OID AND A.ATTACL IS NOT NULL) "
        "FROM INFO_SCHEM.V_SYS_CLASS C JOIN INFO_SCHEM.V_SYS_NAMESPACE N ON N.OID=C.RELNAMESPACE "
        "WHERE C.OID=? AND N.NSPNAME=? AND C.RELNAME=?",
        {node.key.toLongLong(), node.schema, node.object}, {2, 16384, 1024}, cancel);
    if (cancel->load() || storage.cancelled)
        fail("操作已停止");
    if (!complete(storage) || storage.rows.size() != 1 || storage.rows.front().size() != 5)
        return {};
    const auto& row = storage.rows.front();
    if (row[0].toString().isEmpty() || (!node.database.isEmpty() && node.database != row[0].toString()) ||
        row[1].toLongLong() <= 0 || row[1].toString() != row[2].toString() ||
        row[3].toString().isEmpty() || !row[4].toBool())
        return {};
    const auto columns = db.executeBound(
        "SELECT ATTNAME FROM INFO_SCHEM.V_SYS_ATTRIBUTE "
        "WHERE ATTRELID=? AND ATTNUM>0 AND NOT ATTISDROPPED ORDER BY ATTNUM",
        {node.key.toLongLong()}, {1024, 256 * 1024, 1024}, cancel);
    if (cancel->load() || columns.cancelled) fail("操作已停止");
    if (!complete(columns) || columns.rows.isEmpty()) return {};
    QStringList aliases;
    for (const auto& column : columns.rows) {
        const auto name = column.value(0).toString();
        if (name.isEmpty()) return {};
        aliases << quoteIdentifier(name, kind);
    }
    return {{"database",row[0].toString()}, {"owner",row[2].toString()},
            {"tablespace",row[3].toString()}, {"rewrite",view[2].toBool()},
            {"aliases",aliases.join(", ")}};
}
}

QString oscarCurrentSchema(Database& db, const Cancellation& cancel) {
    const auto result=db.execute("SELECT CURRENT_SCHEMA()", {2,8192,1024},cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止");
    if (!complete(result) || result.rows.size()!=1 || result.rows.front().value(0).toString().isEmpty())
        fail(result.error.isEmpty() ? QString("无法读取神通当前 Schema。") : result.error);
    return result.rows.front().value(0).toString();
}

QString oscarTableIdentity(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    if (node.kind!="table" || node.schema.isEmpty() || node.object.isEmpty() || isSystemCatalogNode(kind,node))
        return {};
    const auto result=db.executeBound(
        "SELECT CURRENT_DATABASE(), C.OID, C.RELSID FROM INFO_SCHEM.V_SYS_CLASS C "
        "JOIN SYS_NAMESPACE N ON N.OID=C.RELNAMESPACE "
        "WHERE N.NSPNAME=? AND C.RELNAME=? AND C.RELKIND='r'",
        {node.schema,node.object},{2,8192,1024},cancel);
    if (cancel->load() || result.cancelled) fail("操作已停止");
    if (!complete(result) || result.rows.size()!=1) return {};
    const auto& row=result.rows.front();
    if (row.size()!=3 || row[0].toString().isEmpty() || row[1].toLongLong()<=0 || row[2].isNull())
        return {};
    if (!node.database.isEmpty() && node.database.compare(row[0].toString(),Qt::CaseInsensitive)!=0)
        return {};
    const auto mv=viewCatalog(db,node,cancel);
    if (mv.cancelled || cancel->load()) fail("操作已停止");
    if (!complete(mv) || !mv.rows.isEmpty()) return {};
    return row[0].toString()+'/'+row[1].toString()+'/'+row[2].toString();
}

bool oscarMaterializedCatalogAvailable(Database& db, const Cancellation& cancel) {
    const auto result=db.execute(QString("SELECT MVIEWOID FROM ")+materializedCatalog+" WHERE 1=0",
        {1,4096,1024},cancel);
    if (cancel->load() || result.cancelled) fail("操作已停止");
    return complete(result);
}

CatalogResult loadOscarMaterializedViews(Database& db, const CatalogNode& folder, const Cancellation& cancel) {
    CatalogResult out;
    const auto result=db.executeBound(QString("SELECT MVIEWNAME,MVIEWOID,REFRESHMODE,ENABLE_REWRITE FROM ")+
        materializedCatalog+" WHERE SCHEMANAME=? ORDER BY MVIEWNAME",
        {folder.schema},{10000,4*1024*1024,2048},cancel);
    out.error=result.error;
    out.cancelled=result.cancelled || cancel->load();
    out.truncated=result.truncated || result.cellTruncated;
    if (out.cancelled || !out.error.isEmpty()) return out;
    for (const auto& row:result.rows) {
        if (row.size()!=4 || row[0].toString().isEmpty() || row[1].toLongLong()<=0)
            fail("神通物化视图目录返回了不完整的身份。");
        auto object=folder;
        object.kind="materializedView";
        object.object=object.name=row[0].toString();
        object.key=row[1].toString();
        object.detail=row[2].toString();
        object.expandable=true;
        object.tableProperties["rewrite"]=row[3].toBool() ? "Y" : "N";
        out.nodes<<std::move(object);
    }
    return out;
}

SourceDefinition readOscarView(Database& db, const ConnectionProfile& profile,
                               const CatalogNode& node, const Cancellation& cancel) {
    validView(node);
    SourceDefinition definition;
    definition.node=node;
    definition.exists=true;
    if (node.kind=="materializedView") {
        const auto info=viewCatalog(db,node,cancel);
        if (cancel->load() || info.cancelled) fail("操作已停止");
        if (!complete(info) || info.rows.size()!=1) fail("未能唯一读取神通物化视图。");
        const auto& row=info.rows.front();
        const auto oid=row.value(0).toString();
        if (oid.isEmpty() || (!node.key.isEmpty() && oid!=node.key))
            fail("物化视图身份已变化，请刷新目录。");
        definition.node.key=oid;
        definition.node.tableProperties["rewrite"]=row.value(2).toBool() ? "Y" : "N";
        definition.creationContext["oscarMaterializedCreated"]=row.value(3).toString();
        definition.creationContext["oscarMaterializedJob"]=row.value(4).toString();
        definition.creationContext["oscarMaterializedRefreshMode"]=row.value(1).toString();
        const auto query=db.executeBound("SELECT SYS_GET_VIEWDEF(C.OID) FROM INFO_SCHEM.V_SYS_CLASS C WHERE C.OID=?",
            {oid.toLongLong()},{2,4*1024*1024,1024*1024},cancel);
        if (cancel->load() || query.cancelled) fail("操作已停止");
        const auto text=query.rows.value(0).value(0).toString().trimmed();
        static const QRegularExpression queryStart(R"(^(SELECT|WITH)\b)", QRegularExpression::CaseInsensitiveOption);
        if (complete(query) && query.rows.size()==1 && queryStart.match(text).hasMatch()) definition.sql=text;
        else definition.sql="-- 服务器目录未返回物化视图查询。\n-- "+viewQualifiedName(profile,node);
        QJsonObject options;
        if (!definition.sql.startsWith("--")) {
            try {
                options=oscarMaterializedOptions(db,definition.node,row,cancel);
            } catch (const std::exception&) {
                if (cancel->load()) throw;
            }
        }
        definition.creationContext["readOnlyDefinition"]=true;
        definition.creationContext["oscarMaterializedRevisionAvailable"]=!options.isEmpty();
        if (options.isEmpty()) {
            definition.creationContext["readOnlyReason"]="另存新版适用于已填充、按需全量刷新且无独立授权、索引、触发器或注释的自有物化视图。";
        } else {
            definition.creationContext["oscarMaterializedOptions"]=options;
            definition.creationContext["readOnlyReason"]="使用另存新版编辑查询。OSCAR 的物化视图删除可能无法回滚。";
            definition.sql=materializedHeader(profile,node,options)+"\n"+definition.sql;
        }
        return definition;
    }
    const auto result=db.executeBound(
        "SELECT C.OID, V.DEFINITION, V.CHECKOPTION FROM INFO_SCHEM.V_SYS_CLASS C "
        "JOIN SYS_NAMESPACE N ON N.OID=C.RELNAMESPACE JOIN INFO_SCHEM.V_SYS_VIEWS V "
        "ON V.SCHEMANAME=N.NSPNAME AND V.VIEWNAME=C.RELNAME "
        "WHERE N.NSPNAME=? AND C.RELNAME=? AND C.RELKIND='v'",
        {node.schema,node.object},{2,4*1024*1024,1024*1024},cancel);
    if (cancel->load() || result.cancelled) fail("操作已停止");
    if (!complete(result) || result.rows.size()!=1) fail("未能唯一读取神通视图定义。");
    const auto& row=result.rows.front();
    const auto oid=row.value(0).toString();
    auto query=row.value(1).toString().trimmed();
    if (oid.isEmpty() || query.isEmpty()) fail("神通未返回完整视图定义。");
    while (query.endsWith(';')) query.chop(1);
    const auto check=row.value(2).toString().trimmed().toUpper();
    if (!QStringList{"","NONE","NO"}.contains(check))
        fail("无法完整还原视图的 CHECK OPTION。");
    const auto columns=readJdbcTable(db,node,cancel,false,true);
    QStringList aliases;
    for (const auto& column:columns.columns) aliases<<quoteIdentifier(column.name,kind);
    definition.sql="CREATE VIEW "+viewQualifiedName(profile,node)+" ("+aliases.join(", ")+") AS\n"+query;
    definition.sql+=";";
    definition.creationContext["oscarViewOid"]=oid;
    const auto privileges=db.executeBound(
        "SELECT GRANTOR,GRANTEE,PRIVILEGE,IS_GRANTABLE FROM INFO_SCHEM.V_SYS_VIEW_PRIVILEGES "
        "WHERE TABLE_SCHEM=? AND VIEWNAME=? ORDER BY GRANTOR,GRANTEE,PRIVILEGE",
        {node.schema,node.object},{4096,2*1024*1024,4096},cancel);
    if (cancel->load() || privileges.cancelled) fail("操作已停止");
    if (!complete(privileges)) fail("未能完整读取神通视图授权。");
    QJsonArray grants;
    for (const auto& privilege:privileges.rows) {
        QJsonArray fields;
        for (const auto& field:privilege) fields<<QJsonValue::fromVariant(field);
        grants<<fields;
    }
    definition.creationContext["oscarViewGrants"]=grants;
    return definition;
}

QString oscarMaterializedViewRefreshSql(const ConnectionProfile& profile, const CatalogNode& node) {
    validView(node);
    if (profile.readOnly || profile.http.enabled || node.kind!="materializedView" || isSystemCatalogNode(kind,node))
        fail("请选择可刷新的神通物化视图。");
    auto name=viewQualifiedName(profile,node);
    return R"(CALL "PUBLIC"."DBMS_MVIEW"."REFRESH"(')"+name.replace("'","''")+"', 'C')";
}

}
