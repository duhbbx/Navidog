#include "h2_objects.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/database_tools.hpp"
#include "table_design_internal.hpp"
#include <QRegularExpression>
#include <algorithm>
#include <QSet>
#include <QVersionNumber>
#include <stdexcept>

namespace quesail {
namespace {
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }
constexpr auto materializedClass="org.h2.table.MaterializedView";

QString name(const ConnectionProfile& p,const CatalogNode& node) {
    if (node.schema.isEmpty() || node.object.isEmpty() || node.schema.contains(QChar::Null) ||
        node.object.contains(QChar::Null)) fail("请选择带完整 Schema 的 H2 对象。");
    return tableQualifiedName(p,node);
}
}
bool h2MaterializedViews(const QString& version) {
    return QVersionNumber::fromString(version)>=QVersionNumber(2,3,230);
}
bool h2WritableMaterializedViews(const ConnectionProfile& profile,const QString& version) {
    // A reopened file loses materialized view definitions in H2 2.5.252. Older versions can fail to reopen at all.
    return !profile.h2File && profile.database.startsWith("mem:") && profile.database.size()>4 &&
        QVersionNumber::fromString(version)>=QVersionNumber(2,5,252);
}
bool h2WritableBaseTable(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    if (node.schema.isEmpty() || node.object.isEmpty() || node.schema.compare("INFORMATION_SCHEMA",Qt::CaseInsensitive)==0)
        return false;
    const auto result=db.executeBound("SELECT t.STORAGE_TYPE FROM INFORMATION_SCHEMA.TABLES t "
        "WHERE t.TABLE_SCHEMA=? AND t.TABLE_NAME=? AND t.TABLE_TYPE='BASE TABLE' "
        "AND NOT EXISTS (SELECT 1 FROM INFORMATION_SCHEMA.TABLES m WHERE m.TABLE_SCHEMA=t.TABLE_SCHEMA "
        "AND m.TABLE_NAME||'$1'=t.TABLE_NAME AND m.TABLE_CLASS='org.h2.table.MaterializedView')",
        {node.schema,node.object},{2,8192,1024},cancel);
    if (result.cancelled || cancel->load()) fail("H2 表目录读取已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    return !result.truncated && !result.cellTruncated && result.rows.size()==1 &&
        QStringList{"MEMORY","CACHED"}.contains(result.rows.front().value(0).toString());
}

CatalogResult readH2Relations(Database& db,const CatalogNode& parent,const Cancellation& cancel) {
    CatalogResult out;
    const auto result=db.executeBound("SELECT TABLE_NAME,TABLE_TYPE,TABLE_CLASS,REMARKS FROM INFORMATION_SCHEMA.TABLES "
        "WHERE TABLE_SCHEMA=? ORDER BY TABLE_NAME",{parent.schema},{10000,8*1024*1024,8192},cancel);
    out.error=result.error;
    out.cancelled=result.cancelled || cancel->load();
    out.truncated=result.truncated || result.cellTruncated;
    if (out.cancelled || !out.error.isEmpty() || out.truncated) return out;
    QSet<QString> backingTables;
    for (const auto& row:result.rows)
        if (row.value(2).toString()==materializedClass) backingTables.insert(row.value(0).toString()+"$1");
    for (const auto& row:result.rows) {
        const auto object=row.value(0).toString(), type=row.value(1).toString();
        const bool mv=row.value(2).toString()==materializedClass;
        const bool view=type=="VIEW" && !mv;
        if (object.isEmpty() || backingTables.contains(object) ||
            (parent.kind=="views" && !view) || (parent.kind=="materializedViews" && !mv) ||
            (parent.kind=="tables" && (mv || view))) continue;
        auto node=parent;
        node.name=node.object=object;
        node.kind=mv?"materializedView":view?"view":"table";
        node.detail=mv?QString("MATERIALIZED VIEW"):type;
        node.comment=row.value(3).toString();
        node.expandable=true;
        out.nodes<<std::move(node);
    }
    return out;
}

QString h2ScriptSql(const ConnectionProfile& p,const CatalogNode& node,bool withData) {
    const auto prefix=QString(withData?"SCRIPT COLUMNS":"SCRIPT NODATA")+" NOPASSWORDS NOSETTINGS NOVERSION";
    if (node.kind=="table" || node.kind=="view") return prefix+" TABLE "+name(p,node);
    if (node.schema.isEmpty() || node.schema.contains(QChar::Null)) fail("请选择 H2 Schema。");
    // H2 2.3 resolves SCRIPT TABLE <materialized-view> to its backing table.
    return prefix+" SCHEMA "+quoteIdentifier(node.schema,p.driver);
}

QStringList readH2Script(Database& db,const ConnectionProfile& p,const CatalogNode& node,const Cancellation& cancel,bool withData) {
    const auto result=db.execute(h2ScriptSql(p,node,withData),{10000,32*1024*1024,1024*1024},cancel);
    if (result.cancelled || cancel->load()) fail("H2 导出已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("H2 定义或数据达到完整导出上限。");
    QStringList output;
    for (const auto& row:result.rows) {
        const auto statement=row.value(0).toString().trimmed();
        if (statement.isEmpty()) continue;
        auto tokens=design::tokens(statement,p.driver);
        tokens.erase(std::remove_if(tokens.begin(),tokens.end(),[](const auto& token) {
            return token.kind==sql::TokenKind::Comment;
        }),tokens.end());
        if (tokens.size()<2) continue;
        const auto type=tokens[1].text.toUpper();
        const auto first=tokens[0].text.toUpper();
        // SCRIPT emits user/role declarations and standalone grants even
        // when scoped to a table. They are managed separately.
        if (first=="GRANT" || (first=="CREATE" && (type=="USER" || type=="ROLE")) ||
            (first=="COMMENT" && type=="ON" && tokens.value(2).text.compare("USER",Qt::CaseInsensitive)==0)) continue;
        output<<statement;
    }
    if (output.isEmpty()) fail("H2 未返回完整 SQL 定义。");
    return output;
}

SourceDefinition readH2MaterializedSource(Database& db,const ConnectionProfile& p,const CatalogNode& node,const Cancellation& cancel) {
    if (!h2MaterializedViews(db.serverVersion())) fail("当前 H2 版本没有物化视图目录。");
    auto folder=node;
    folder.kind="materializedViews";
    const auto catalog=readH2Relations(db,folder,cancel);
    if (catalog.cancelled || cancel->load()) fail("H2 目录读取已停止。");
    if (!catalog.error.isEmpty()) fail(catalog.error);
    if (catalog.truncated || std::none_of(catalog.nodes.cbegin(),catalog.nodes.cend(),
        [&](const auto& item) { return item.object==node.object; })) fail("未能确认对应的 H2 物化视图。");
    const auto target=name(p,node);
    const QRegularExpression statement("\\A(?i:CREATE\\s+(?:FORCE\\s+)?MATERIALIZED\\s+VIEW)\\s+"+
        QRegularExpression::escape(target)+"(?=\\s)");
    SourceDefinition out;
    out.node=node;
    for (auto ddl:readH2Script(db,p,node,cancel,false)) {
        if (!statement.match(ddl).hasMatch()) continue;
        if (out.exists) fail("H2 返回多份物化视图定义。");
        ddl.replace(QRegularExpression(R"(\ACREATE\s+FORCE\s+)",QRegularExpression::CaseInsensitiveOption),"CREATE ");
        out.sql=ddl;
        out.exists=true;
    }
    if (!out.exists) fail("未能读取 H2 物化视图的完整定义。");
    out.creationContext["readOnlyDefinition"]=true;
    out.creationContext["h2MaterializedRevisionAvailable"]=h2WritableMaterializedViews(p,db.serverVersion());
    out.creationContext["readOnlyReason"]=out.creationContext.value("h2MaterializedRevisionAvailable").toBool()
        ? "使用另存新版编辑查询。H2 原位替换会与已有存储表冲突。"
        : "另存新版需要 H2 2.5.252 或更新版本的命名内存数据库。文件库重新打开后无法可靠恢复物化视图。";
    return out;
}

TableDefinition readH2MaterializedColumns(Database& db,const ConnectionProfile& p,const CatalogNode& node,const Cancellation& cancel) {
    const auto result=db.execute("SELECT * FROM "+name(p,node)+" FETCH FIRST 0 ROWS ONLY",{1,1048576,8192},cancel);
    if (result.cancelled || cancel->load()) fail("H2 查询已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated || result.columns.isEmpty() ||
        result.columns.size()!=result.columnTypes.size()) fail("未完整读取 H2 物化视图列。");
    TableDefinition out;out.node=node;out.exists=true;
    for (int i=0;i<result.columns.size();++i) {
        TableColumn field;
        field.name=field.originalName=result.columns[i];
        field.type=result.columnTypes[i];
        out.columns<<field;
    }
    return out;
}
}
