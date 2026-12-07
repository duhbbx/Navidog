#include "quesail/sqlite_view_rename.hpp"
#include "quesail/sql.hpp"

#include <QScopeGuard>
#include <algorithm>

namespace quesail {
namespace {
constexpr auto driver = DatabaseKind::SQLite;

[[noreturn]] void fail(const QString& message) {
    throw std::runtime_error(message.toStdString());
}

QString identifier(QString text) {
    if (text.size() >= 2) {
        const auto opener = text.front();
        const auto closer = opener == '[' ? QChar(']') : opener;
        if ((opener == '"' || opener == '\'' || opener == '`' || opener == '[') && text.back() == closer) {
            text = text.mid(1, text.size() - 2);
            text.replace(QString(2, closer), QString(closer));
        }
    }
    return text;
}

bool sameName(const QString& left, const QString& right) {
    return left.toUtf8().toLower() == right.toUtf8().toLower();
}

QString qualified(const QString& name) {
    return "main." + quoteIdentifier(name, driver);
}

struct ViewRename {
    QString create;
    QString drop;
};

ViewRename statements(const CatalogNode& node, const QString& name) {
    if (!canRenameSqliteView(node)) fail("请刷新目录并选择 main 中的用户视图。");
    if (name.trimmed().isEmpty() || name.toUtf8().size() > 128 || sameName(name, node.object) ||
        name.startsWith("sqlite_", Qt::CaseInsensitive) || sameName(name, "harbor_meta") ||
        std::any_of(name.cbegin(), name.cend(), [](QChar c) { return c.unicode() < 32 || c.unicode() == 127; }))
        fail("请输入不同的有效视图名称，最长 128 字节。");
    const auto ddl = node.tableProperties.value("sqliteViewDefinition").toString().toUtf8();
    const auto source = ddl.toStdString();
    std::string error;
    if (!sql::isSingleStatement(source, sql::Dialect::SQLite, error))
        fail("无法核对视图的单条创建语句。");
    auto parsed = sql::lex(source, sql::Dialect::SQLite);
    auto& tokens = parsed.tokens;
    tokens.erase(std::remove_if(tokens.begin(), tokens.end(), [](const auto& token) {
        return token.kind == sql::TokenKind::Comment;
    }), tokens.end());
    const auto part = [&](std::size_t position) {
        if (position >= tokens.size()) return QString{};
        const auto& token = tokens[position];
        return QString::fromUtf8(ddl.mid(token.begin, token.end - token.begin));
    };
    if (!parsed.diagnostics.empty() || part(0).toUpper() != "CREATE" || part(1).toUpper() != "VIEW")
        fail("此对象没有可重命名的持久视图定义。");
    std::size_t position = 2;
    if (part(position).toUpper() == "IF" && part(position + 1).toUpper() == "NOT" &&
        part(position + 2).toUpper() == "EXISTS") position += 3;
    auto sourceName = identifier(part(position++));
    if (part(position) == ".") {
        if (!sameName(sourceName, "main")) fail("视图定义所在的文件别名已变化。");
        sourceName = identifier(part(++position));
        ++position;
    }
    if (!sameName(sourceName, node.object) || (part(position) != "(" && part(position).toUpper() != "AS"))
        fail("视图名称和目录定义不符。");
    return {"CREATE VIEW " + qualified(name) + ' ' + QString::fromUtf8(ddl.mid(tokens[position].begin)).trimmed(),
            "DROP VIEW " + qualified(node.object)};
}

bool referencesName(const QString& ddl, const QString& previous, const QString& next) {
    const auto bytes = ddl.toUtf8();
    const auto parsed = sql::lex(bytes.toStdString(), sql::Dialect::SQLite);
    if (!parsed.diagnostics.empty()) fail("无法完整分析现有的视图或触发器定义。");
    for (const auto& token : parsed.tokens) {
        if (token.kind != sql::TokenKind::Word && token.kind != sql::TokenKind::Identifier &&
            token.kind != sql::TokenKind::String) continue;
        const auto value = identifier(QString::fromUtf8(bytes.mid(token.begin, token.end - token.begin)));
        if (sameName(value, previous) || sameName(value, next)) return true;
    }
    return false;
}
}

bool canRenameSqliteView(const CatalogNode& node) {
    return node.kind == "view" && node.schema == "main" && !node.key.isEmpty() && !node.object.isEmpty() &&
        !node.object.startsWith("sqlite_", Qt::CaseInsensitive) &&
        node.tableProperties.contains("sqliteViewSchemaVersion") &&
        !node.tableProperties.value("sqliteViewDefinition").toString().isEmpty();
}

QString sqliteViewRenamePreview(const CatalogNode& node, const QString& name) {
    const auto plan = statements(node, name);
    return "-- 在事务内核对定义和依赖后执行\n" + plan.create +
        (plan.create.endsWith(';') ? "\n" : ";\n") + plan.drop + ';';
}

CatalogObjectChangeResult renameSqliteView(const ConnectionProfile& profile, const CatalogNode& node,
                                           const QString& name, const Cancellation& cancel) {
    CatalogObjectChangeResult out;
    bool committing = false;
    try {
        if (profile.driver != driver || profile.readOnly || profile.http.enabled)
            fail("请选择可写的 SQLite 文件连接。");
        const auto plan = statements(node, name);
        if (cancel->load()) { out.cancelled = true; return out; }
        auto isolated = profile;
        isolated.advanced.initialSql.clear();
        auto db = connectDatabase(isolated);
        const auto check = [&](QueryResult result) {
            if (result.cancelled || cancel->load()) fail("操作已停止。");
            if (!result.error.isEmpty()) fail(result.error);
            if (result.truncated || result.cellTruncated) fail("SQLite 目录超过可完整核对的上限。");
            return result.rows;
        };
        const auto run = [&](const QString& sql, QueryLimits limits = {}) {
            return check(db->execute(sql, limits, cancel));
        };
        run("BEGIN IMMEDIATE");
        const auto rollback = qScopeGuard([&] {
            if (!out.applied) {
                try { db->execute("ROLLBACK", {}, cancellation()); }
                catch (const std::exception&) {}
            }
        });
        const auto version = run("PRAGMA main.schema_version", {2, 4096, 256});
        const auto schema = check(db->executeBound(
            "SELECT rowid,sql FROM main.sqlite_schema WHERE type='view' AND name=? COLLATE NOCASE",
            {node.object}, {2, 512*1024, 256*1024}, cancel));
        if (schema.size() != 1 || schema.front().value(0).toString() != node.key ||
            schema.front().value(1) != node.tableProperties.value("sqliteViewDefinition") ||
            version.size() != 1 || version.front().value(0) != node.tableProperties.value("sqliteViewSchemaVersion"))
            fail("视图或目录已变化，请刷新后重新选择。");
        const auto conflict = check(db->executeBound(
            "SELECT name FROM main.sqlite_schema WHERE name=? COLLATE NOCASE",
            {name}, {2, 4096, 1024}, cancel));
        if (!conflict.isEmpty()) fail("新名称已被 SQLite 对象使用。");
        const auto dependents = check(db->executeBound(
            "SELECT name,tbl_name,sql FROM main.sqlite_schema WHERE type IN ('view','trigger') "
            "AND NOT (type='view' AND rowid=?)",
            {node.key.toLongLong()}, {4096, 32*1024*1024, 256*1024}, cancel));
        for (const auto& dependent : dependents) {
            if (cancel->load()) fail("操作已停止。");
            if (sameName(dependent.value(1).toString(), node.object) ||
                referencesName(dependent.value(2).toString(), node.object, name))
                fail("视图名称可能由对象 " + dependent.value(0).toString() + " 引用，请先处理该对象。");
        }
        run(plan.create);
        run("SELECT * FROM " + qualified(name) + " LIMIT 0", {1, 65536, 16384});
        run(plan.drop);
        committing = true;
        run("COMMIT");
        out.applied = true;
    } catch (const std::exception& e) {
        out.cancelled = cancel->load();
        if (!out.cancelled) out.error = QString::fromUtf8(e.what());
        if (committing) out.error += "\n请刷新目录确认视图名称。";
    }
    return out;
}
}
