#include "navidog/sqlserver_indexed_views.hpp"
#include "navidog/sql.hpp"
#include "navidog/view_design.hpp"

#include <algorithm>
#include <QSet>

namespace navidog {
namespace {
constexpr auto driver = DatabaseKind::SQLServer;
const QStringList sessionOptions{
    "SET ANSI_NULLS, ANSI_PADDING, ANSI_WARNINGS, ARITHABORT, CONCAT_NULL_YIELDS_NULL, QUOTED_IDENTIFIER ON",
    "SET NUMERIC_ROUNDABORT OFF"
};

[[noreturn]] void fail(const QString& reason) { throw std::runtime_error(reason.toStdString()); }

QueryResult read(Database& db, const QString& statement, const Cancellation& cancel,
                 const QVector<QVariant>& args = {}, int maxRows = 1024) {
    if (cancel->load()) fail("操作已停止");
    const QueryLimits limits{maxRows, 2 * 1024 * 1024, 262144};
    auto result = args.isEmpty() ? db.execute(statement, limits, cancel)
                                 : db.executeBound(statement, args, limits, cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("SQL Server 返回的索引视图信息超出读取上限。");
    return result;
}

void validateName(const QString& name) {
    if (name.trimmed().isEmpty() || name.size() > 128 ||
        std::any_of(name.cbegin(), name.cend(), [](QChar ch) { return ch.unicode() < 32 || ch.unicode() == 127; }))
        fail("名称须为 1–128 个有效字符。");
}

QString selectBody(const QString& select) {
    const auto utf8 = select.toUtf8();
    if (utf8.size() > 262144 || select.contains(QChar(0))) fail("查询定义超出 256 KiB 或包含空字符。");
    const std::string_view source(utf8.constData(), utf8.size());
    const auto dialect = sql::Dialect::SQLServer;
    std::string sqlError;
    if (!sql::isSingleStatement(source, dialect, sqlError))
        fail("请输入一条 SELECT 查询。\n" + QString::fromStdString(sqlError));
    const auto lexed = sql::lex(source, dialect);
    if (!lexed.diagnostics.empty()) fail(QString::fromStdString(lexed.diagnostics.front().message));
    const auto first = std::find_if(lexed.tokens.cbegin(), lexed.tokens.cend(),
        [](const auto& token) { return token.kind != sql::TokenKind::Comment; });
    if (first == lexed.tokens.cend() || first->kind != sql::TokenKind::Word ||
        utf8.mid(first->begin, first->end - first->begin).toUpper() != "SELECT")
        fail("索引视图定义必须以 SELECT 开始。");
    static const QSet<QByteArray> statementWords{
        "SELECT", "INTO", "GO", "CREATE", "ALTER", "DROP", "TRUNCATE", "DECLARE", "SET", "USE",
        "INSERT", "UPDATE", "DELETE", "MERGE", "EXEC", "EXECUTE", "GRANT", "REVOKE", "DENY", "BEGIN",
        "COMMIT", "ROLLBACK", "PRINT", "WAITFOR", "DBCC", "BACKUP", "RESTORE", "UNION", "INTERSECT", "EXCEPT"
    };
    for (auto token = first + 1; token != lexed.tokens.cend(); ++token) {
        if (token->kind != sql::TokenKind::Word) continue;
        if (statementWords.contains(utf8.mid(token->begin, token->end - token->begin).toUpper()))
            fail("索引视图只接受一条 SELECT 查询，且不支持子查询或集合运算。");
    }
    return select.trimmed();
}

ConnectionProfile indexedViewProfile(const ConnectionProfile& profile, const CatalogNode& node) {
    auto scope = node;
    if (scope.database.isEmpty()) scope.database = profile.database;
    if (!supportsSqlServerIndexedViewTarget(profile.driver, scope) || profile.http.enabled)
        fail("请选择 SQL Server 中的用户 Schema 或视图。");
    auto target = profile;
    target.database = scope.database;
    if (target.database.isEmpty()) fail("请选择视图所在的数据库。");
    target.advanced.initialSql.clear();
    return target;
}

QStringList viewColumns(Database& db, const QString& objectId, const Cancellation& cancel) {
    const auto result = read(db, "SELECT name FROM sys.columns WHERE object_id=? ORDER BY column_id", cancel, {objectId.toInt()});
    QStringList columns;
    for (const auto& row : result.rows) columns << row.value(0).toString();
    return columns;
}

QStringList describeSelect(Database& db, const QString& select, const Cancellation& cancel) {
    const auto result = read(db, "SELECT name, error_message FROM sys.dm_exec_describe_first_result_set(?,NULL,0) "
        "WHERE is_hidden=0 OR error_number IS NOT NULL ORDER BY column_ordinal", cancel, {selectBody(select)});
    QStringList names;
    for (const auto& row : result.rows) {
        if (!row.value(1).toString().isEmpty()) fail(row.value(1).toString());
        const auto name = row.value(0).toString();
        validateName(name);
        if (names.contains(name)) fail("请为重名的查询字段指定不同的别名。");
        names << name;
    }
    if (names.isEmpty()) fail("未能识别视图的查询字段。");
    return names;
}

bool keysMatch(const QStringList& keys, const QStringList& columns) {
    return std::all_of(keys.cbegin(), keys.cend(), [&](const QString& key) { return columns.contains(key); });
}
}

bool supportsSqlServerIndexedViewTarget(DatabaseKind kind, const CatalogNode& node) {
    return kind == driver && !node.schema.isEmpty() &&
        (node.kind == "view" || node.kind == "views" || node.kind == "materializedViews" || node.kind == "schema") &&
        !isSystemCatalogNode(driver, node);
}

SqlServerIndexedViewState readSqlServerIndexedView(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    if (node.kind != "view" || node.object.isEmpty()) fail("请选择现有视图。");
    const auto result = read(db,
        "SELECT v.object_id,CONVERT(varchar(33),v.create_date,126),CONVERT(varchar(33),v.modify_date,126),"
        "m.is_schema_bound,s.name,v.name "
        "FROM sys.views v JOIN sys.schemas s ON s.schema_id=v.schema_id "
        "LEFT JOIN sys.sql_modules m ON m.object_id=v.object_id WHERE s.name=? AND v.name=?", cancel,
        {node.schema, node.object}, 2);
    if (result.rows.size() != 1) fail("视图不存在，或当前会话无权读取其元数据。");
    const auto& row = result.rows.front();
    SqlServerIndexedViewState state;
    state.objectId = row.value(0).toString();
    if (state.objectId.isEmpty() || row.value(4).toString() != node.schema || row.value(5).toString() != node.object ||
        (!node.key.isEmpty() && node.key != state.objectId))
        fail("视图身份已变化，请刷新目录后重新选择。");
    state.identity = state.objectId + '/' + row.value(1).toString() + '/' + row.value(2).toString();
    state.schemaBound = row.value(3).toInt() == 1;
    const auto indexed = read(db,
        "SELECT name,type_desc,is_unique,is_disabled,index_id FROM sys.indexes "
        "WHERE object_id=? AND index_id>0 AND name IS NOT NULL ORDER BY index_id", cancel, {state.objectId.toInt()});
    for (const auto& index : indexed.rows) {
        if (index.value(4).toInt() == 1) state.indexed = true;
        auto type = index.value(1).toString();
        if (index.value(2).toBool()) type += " · UNIQUE";
        if (index.value(3).toBool()) type += " · 已禁用";
        state.indexes << qMakePair(index.value(0).toString(), type);
    }
    state.columns = viewColumns(db, state.objectId, cancel);
    return state;
}

SqlServerIndexedViewState inspectSqlServerIndexedView(const ConnectionProfile& profile, const CatalogNode& node,
                                                      const QString& select, const Cancellation& cancel) {
    SqlServerIndexedViewState state;
    try {
        auto db = connectDatabase(indexedViewProfile(profile, node));
        if (node.kind == "view") return readSqlServerIndexedView(*db, node, cancel);
        state.columns = describeSelect(*db, select, cancel);
    } catch (const std::exception& error) {
        state.error = QString::fromUtf8(error.what());
    }
    return state;
}

QStringList sqlServerIndexedViewStatements(const ConnectionProfile& profile, const CatalogNode& node,
                                           const SqlServerIndexedViewDraft& draft) {
    indexedViewProfile(profile, node);
    if (profile.readOnly) fail("此连接为只读连接。");
    validateName(node.schema);
    validateName(node.object);
    validateName(draft.indexName);
    if (draft.keys.isEmpty() || draft.keys.size() > 16) fail("请选择 1–16 个唯一聚集索引键。");
    QStringList keys;
    QSet<QString> names;
    for (const auto& key : draft.keys) {
        validateName(key);
        if (names.contains(key)) fail("聚集索引键不能重复。");
        names.insert(key);
        keys << quoteIdentifier(key, driver);
    }
    const auto target = viewQualifiedName(profile, node);
    QStringList statements = sessionOptions;
    if (draft.expectedIdentity.isEmpty())
        statements << "CREATE VIEW " + target + " WITH SCHEMABINDING AS\n" + selectBody(draft.select);
    statements << "CREATE UNIQUE CLUSTERED INDEX " + quoteIdentifier(draft.indexName, driver) + " ON " +
        target + " (" + keys.join(", ") + ");";
    return statements;
}

CatalogObjectChangeResult createSqlServerIndexedView(const ConnectionProfile& profile, const CatalogNode& node,
                                                     const SqlServerIndexedViewDraft& draft, const Cancellation& cancel) {
    CatalogObjectChangeResult outcome;
    std::unique_ptr<Database> db;
    bool transaction = false, commitAttempted = false;
    try {
        const auto statements = sqlServerIndexedViewStatements(profile, node, draft);
        const bool existing = !draft.expectedIdentity.isEmpty();
        if (node.kind != "view") fail("请选择视图名称。");
        db = connectDatabase(indexedViewProfile(profile, node));
        QString objectId;
        for (const auto& option : sessionOptions) read(*db, option, cancel);
        read(*db, "BEGIN TRANSACTION", cancel);
        transaction = true;
        if (existing) {
            const auto current = readSqlServerIndexedView(*db, node, cancel);
            if (current.identity != draft.expectedIdentity) fail("视图已变化，请重新读取。");
            if (!current.schemaBound || !current.indexes.isEmpty())
                fail("只有具备 SCHEMABINDING 且尚未建立索引的视图可以添加首个聚集索引。");
            if (!keysMatch(draft.keys, current.columns)) fail("索引键须来自此视图的查询字段。");
            objectId = current.objectId;
        } else {
            const auto sql = statements.at(sessionOptions.size());
            read(*db, sql, cancel);
            const auto current = readSqlServerIndexedView(*db, node, cancel);
            if (!current.schemaBound || !keysMatch(draft.keys, current.columns))
                fail("索引键须来自此次新建视图的查询字段。");
            objectId = current.objectId;
        }
        read(*db, statements.last(), cancel);
        const auto verified = readSqlServerIndexedView(*db, node, cancel);
        if (verified.objectId != objectId || !verified.indexed ||
            verified.indexes.size() != 1 || verified.indexes.front().first != draft.indexName)
            fail("无法确认已建立唯一聚集索引。");
        commitAttempted = true;
        read(*db, "COMMIT TRANSACTION", cancel);
        transaction = false;
        outcome.applied = true;
    } catch (const std::exception& error) {
        outcome.cancelled = cancel->load();
        outcome.error = QString::fromUtf8(error.what());
        if (transaction && db) {
            try { read(*db, "ROLLBACK TRANSACTION", cancellation()); }
            catch (const std::exception&) { db.reset(); }
        }
        if (commitAttempted) outcome.error += "\n请刷新视图目录，核对服务器上的对象和索引后再重试。";
    }
    return outcome;
}
}
