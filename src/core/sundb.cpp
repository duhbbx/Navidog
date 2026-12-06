#include "navidog/sundb.hpp"
#include "navidog/database_tools.hpp"
#include "navidog/view_design.hpp"
#include "jdbc_catalog.hpp"
#include <QJsonArray>
#include <QSet>
#include <stdexcept>

namespace navidog {
namespace {
constexpr auto kind = DatabaseKind::SunDb;

[[noreturn]] void fail(const QString& message) {
    throw std::runtime_error(message.toStdString());
}
bool complete(const QueryResult& result) {
    return !result.cancelled && result.error.isEmpty() && !result.truncated && !result.cellTruncated;
}
QString objectIdentity(Database& db, const CatalogNode& node, const QString& type, const Cancellation& cancel) {
    const auto result = db.executeBound(
        "SELECT OBJECT_ID, CREATED, LAST_DDL_TIME FROM DICTIONARY_SCHEMA.ALL_OBJECTS "
        "WHERE SCHEMA_NAME=? AND OBJECT_NAME=? AND OBJECT_TYPE=?",
        {node.schema, node.object, type}, {2, 8192, 1024}, cancel);
    if (cancel->load() || result.cancelled) fail("操作已停止");
    if (!complete(result) || result.rows.size()!=1)
        return {};
    const auto& row=result.rows.front();
    if (row.size()!=3 || row[0].toString().isEmpty() || row[1].isNull() || row[2].isNull())
        return {};
    return row[0].toString()+'/'+row[1].toString()+'/'+row[2].toString();
}
}

QString sunDbCurrentSchema(Database& db, const Cancellation& cancel) {
    const auto result=db.execute("SELECT CURRENT_SCHEMA FROM DUAL",{2,8192,1024},cancel);
    if (cancel->load() || result.cancelled) fail("操作已停止");
    if (!complete(result) || result.rows.size()!=1 || result.rows.front().value(0).toString().isEmpty())
        fail(result.error.isEmpty() ? QString("无法取得 SUNDB 当前 Schema。") : result.error);
    return result.rows.front().value(0).toString();
}

QString sunDbTableIdentity(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    if (node.kind!="table" || node.schema.isEmpty() || node.object.isEmpty() || isSystemCatalogNode(kind,node))
        return {};
    const auto table=db.executeBound(
        "SELECT TABLE_NAME FROM INFORMATION_SCHEMA.TABLES "
        "WHERE TABLE_SCHEMA=? AND TABLE_NAME=? AND TABLE_TYPE='BASE TABLE'",
        {node.schema,node.object},{2,8192,1024},cancel);
    if (cancel->load() || table.cancelled) fail("操作已停止");
    if (!complete(table) || table.rows.size()!=1 || table.rows.front().value(0).toString()!=node.object)
        return {};
    return objectIdentity(db,node,"TABLE",cancel);
}

bool sunDbScalarColumn(const TableColumn& column) {
    // JDBC bindings preserve these scalars without server-side text conversions.
    static const QSet<QString> supported{
        "BOOLEAN","SMALLINT","INTEGER","BIGINT","NATIVE_SMALLINT","NATIVE_INTEGER","NATIVE_BIGINT",
        "REAL","FLOAT","DOUBLE","DOUBLE PRECISION","NATIVE_REAL","NATIVE_DOUBLE",
        "DECIMAL","NUMERIC","NUMBER","CHAR","CHARACTER","VARCHAR","VARCHAR2","CHARACTER VARYING",
        "BINARY","VARBINARY","BINARY VARYING"
    };
    const auto type=column.type.toUpper().section('(',0,0).simplified();
    return supported.contains(type);
}

SourceDefinition readSunDbView(Database& db, const ConnectionProfile& profile,
                               const CatalogNode& node, const Cancellation& cancel) {
    if (node.kind!="view" || node.schema.isEmpty() || node.object.isEmpty())
        fail("请选择 SUNDB 视图。");
    const auto identity=objectIdentity(db,node,"VIEW",cancel);
    const auto view=db.executeBound(
        "SELECT VIEW_DEFINITION, IS_COMPILED FROM INFORMATION_SCHEMA.VIEWS WHERE TABLE_SCHEMA=? AND TABLE_NAME=?",
        {node.schema,node.object},{2,4*1024*1024,2*1024*1024},cancel);
    if (cancel->load() || view.cancelled) fail("操作已停止");
    if (!complete(view) || view.rows.size()!=1 || identity.isEmpty())
        fail(view.error.isEmpty() ? QString("未能唯一读取 SUNDB 视图目录。") : view.error);
    const auto& row=view.rows.front();
    auto query=row.value(0).toString().trimmed();
    if (query.isEmpty()) fail("当前账号看不到完整的 SUNDB 视图查询。");
    const auto relation=readJdbcTable(db,node,cancel,false,true);
    QStringList columns;
    for (const auto& column:relation.columns)
        columns << quoteIdentifier(column.name,kind);
    const auto privileges=db.executeBound(
        "SELECT GRANTOR,GRANTEE,PRIVILEGE_TYPE,IS_GRANTABLE FROM INFORMATION_SCHEMA.TABLE_PRIVILEGES "
        "WHERE TABLE_SCHEMA=? AND TABLE_NAME=? ORDER BY GRANTOR,GRANTEE,PRIVILEGE_TYPE",
        {node.schema,node.object},{4096,2*1024*1024,4096},cancel);
    if (cancel->load() || privileges.cancelled) fail("操作已停止");
    if (!complete(privileges))
        fail("未能完整读取 SUNDB 视图的授权目录。");
    QJsonArray grants;
    for (const auto& privilege:privileges.rows) {
        if (privilege.size()!=4) fail("SUNDB 视图授权信息不完整。");
        QJsonArray grant;
        for (const auto& field:privilege) grant<<QJsonValue::fromVariant(field);
        grants<<grant;
    }
    if (identity!=objectIdentity(db,node,"VIEW",cancel)) fail("视图在读取期间发生变化，请刷新。");
    if (!query.endsWith(';')) query+=';';
    SourceDefinition definition;
    definition.node=node;
    definition.exists=true;
    definition.sql="CREATE VIEW "+viewQualifiedName(profile,node)+" ("+columns.join(", ")+") AS\n"+query;
    definition.creationContext["sunDbViewIdentity"]=identity;
    definition.creationContext["sunDbViewGrants"]=grants;
    definition.creationContext["sunDbViewCompiled"]=row.value(1).toBool();
    return definition;
}
}
