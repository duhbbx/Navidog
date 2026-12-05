#include "navidog/db2_materialized_query.hpp"
#include "navidog/database_sql.hpp"
#include "navidog/namespace_design.hpp"
#include "navidog/sql.hpp"
#include <algorithm>
#include <QSet>

namespace navidog {
namespace {
constexpr auto db2 = DatabaseKind::Db2;

[[noreturn]] void fail(const QString& reason) { throw std::runtime_error(reason.toStdString()); }

QueryResult read(Database& database, const QString& sql, const QVector<QVariant>& args, const Cancellation& token,
                 int maxRows = 3, int bytes = 2 * 1024 * 1024) {
    if (token->load()) fail("操作已停止");
    const QueryLimits limits{maxRows, bytes, qMin(bytes, 1048576)};
    auto result = args.isEmpty() ? database.execute(sql, limits, token) : database.executeBound(sql, args, limits, token);
    if (result.cancelled || token->load()) fail("操作已停止");
    if (!result.error.isEmpty()) fail(result.error);
    return result;
}

QString identifier(const QString& value) {
    if (value.trimmed().isEmpty() || value.toUtf8().size() > 128 ||
        std::any_of(value.cbegin(), value.cend(), [](QChar ch) { return ch.unicode() < 32 || ch.unicode() == 127; }))
        fail("Db2 对象名称不能为空，长度上限为 128 字节。");
    return quoteIdentifier(value, db2);
}

QString literal(QString value) {
    if (value.contains(QChar(0))) fail("注释不能包含空字符。");
    return "'" + value.replace("'", "''") + "'";
}

QString relationName(const CatalogNode& node) {
    return identifier(node.schema) + '.' + identifier(node.object);
}

QString queryBody(QString query) {
    auto bytes = query.toUtf8();
    if (bytes.size() > 262144 || query.contains(QChar(0))) fail("完整查询超过 256 KiB 或包含空字符。");
    const std::string_view text(bytes.constData(), bytes.size());
    const auto dialect = scriptDialect(db2);
    std::string error;
    if (!sql::isSingleStatement(text, dialect, error)) fail(QString::fromStdString(error));
    const auto parsed = sql::lex(text, dialect);
    const auto first = std::find_if(parsed.tokens.cbegin(), parsed.tokens.cend(), [](const auto& token) {
        return token.kind != sql::TokenKind::Comment;
    });
    if (first == parsed.tokens.cend() || first->kind != sql::TokenKind::Word)
        fail("请输入完整的 SELECT 查询。");
    const auto word = [&](const sql::Token& token) {
        return bytes.mid(token.begin, token.end - token.begin).toUpper();
    };
    if (word(*first) != "SELECT" && word(*first) != "WITH") fail("请输入以 SELECT 或 WITH 开始的查询。");
    static const QSet<QByteArray> controls{"INSERT","UPDATE","DELETE","MERGE","DROP","ALTER","TRUNCATE",
        "CALL","CREATE","EXECUTE","CONNECT","COMMIT","ROLLBACK","INTO"};
    int depth = 0;
    qsizetype terminator = -1;
    for (auto it = first; it != parsed.tokens.cend(); ++it) {
        if (it->kind == sql::TokenKind::Comment) continue;
        const auto value = word(*it);
        if (it->kind == sql::TokenKind::Word && controls.contains(value)) fail("物化查询表只接受读取数据的查询。");
        if (it->kind != sql::TokenKind::Symbol) continue;
        if (value == "(") ++depth;
        if (value == ")" && --depth < 0) fail("查询内的括号不匹配。");
        if (value == ";") {
            if (terminator >= 0) fail("查询只能有一个结束分号。");
            terminator = qsizetype(it->begin);
        }
    }
    if (depth) fail("查询内的括号不匹配。");
    if (terminator >= 0) bytes.remove(terminator, 1);
    return QString::fromUtf8(bytes).trimmed();
}

QString identity(const QVector<QVariant>& row) {
    if (row.value(0).isNull() || row.value(1).isNull() || row.value(2).isNull()) return {};
    return row.value(0).toString() + '/' + row.value(1).toString() + '/' + row.value(2).toString();
}

QString maintenance(const QString& properties, const QString& definition = {}) {
    if (!properties.isEmpty() && properties.at(0) == 'Y') return "user";
    if (properties.size() > 22 && properties.at(22) == 'Y') return "replication";
    if (definition.contains("MAINTAINED BY FEDERATED_TOOL", Qt::CaseInsensitive)) return "federated";
    return "system";
}

QString maintenanceName(const QString& key) {
    if (key == "user") return "用户";
    if (key == "replication") return "复制";
    if (key == "federated") return "联邦工具";
    return "系统";
}

QString modeName(const QString& refresh) {
    if (refresh == "D") return "延迟刷新";
    if (refresh == "I") return "立即刷新";
    if (refresh == "O") return "单次刷新";
    return refresh;
}

struct State {
    QString key, alterTime, refresh, refreshedAt, status, storage, owner, comment, definition, maintainedBy;
};

State current(Database& database, const CatalogNode& node, const Cancellation& token) {
    const auto result = read(database,
        "SELECT t.TABLEID,t.TBSPACEID,CHAR(t.CREATE_TIME),CHAR(t.ALTER_TIME),t.REFRESH,CHAR(t.REFRESH_TIME),"
        "t.STATUS,t.TBSPACE,t.OWNER,t.REMARKS,t.PROPERTY,v.TEXT FROM SYSCAT.TABLES t "
        "LEFT JOIN SYSCAT.VIEWS v ON t.TABSCHEMA=v.VIEWSCHEMA AND t.TABNAME=v.VIEWNAME "
        "WHERE t.TYPE='S' AND t.TABSCHEMA=? AND t.TABNAME=?", {node.schema, node.object}, token);
    if (result.truncated || result.cellTruncated || result.rows.size() != 1)
        fail("未能完整读取物化查询表目录。请确认对象身份、权限和定义大小。");
    const auto& row = result.rows.front();
    State state{identity(row), row.value(3).toString(), row.value(4).toString().trimmed(), row.value(5).toString(),
        row.value(6).toString().trimmed(), row.value(7).toString(), row.value(8).toString(),
        row.value(9).toString(), row.value(11).toString(), maintenance(row.value(10).toString(), row.value(11).toString())};
    if (state.key.isEmpty() || (!node.key.isEmpty() && state.key != node.key))
        fail("物化查询表已变化，请刷新目录后重新选择。");
    return state;
}

QString refreshSql(const CatalogNode& node, bool immediate) {
    if (immediate) return "SET INTEGRITY FOR " + relationName(node) + " IMMEDIATE CHECKED NOT INCREMENTAL";
    return "REFRESH TABLE " + relationName(node);
}
}

bool supportsDb2Mqt(DatabaseKind kind, const CatalogNode& node) {
    return kind == db2 && !node.schema.isEmpty() && !protectedSchema(kind, node.schema) &&
        (node.kind == "schema" || node.kind == "materializedViews" || node.kind == "materializedView");
}

CatalogResult loadDb2Mqts(Database& database, const CatalogNode& folder, const Cancellation& token) {
    CatalogResult out;
    try {
        const auto result = read(database,
            "SELECT TABLEID,TBSPACEID,CHAR(CREATE_TIME),TABNAME,REFRESH,REMARKS,PROPERTY FROM SYSCAT.TABLES "
            "WHERE TYPE='S' AND TABSCHEMA=? ORDER BY TABNAME", {folder.schema}, token, 1000);
        out.truncated = result.truncated || result.cellTruncated;
        for (const auto& row : result.rows) {
            auto node = folder;
            node.kind = "materializedView";
            node.name = node.object = row.value(3).toString();
            node.key = identity(row);
            node.detail = modeName(row.value(4).toString().trimmed());
            node.comment = row.value(5).toString();
            node.tableProperties["db2Maintenance"] = maintenance(row.value(6).toString());
            node.tableProperties["db2Refresh"] = row.value(4).toString().trimmed();
            if (!node.object.isEmpty()) out.nodes << node;
        }
    } catch (const std::exception& error) {
        out.cancelled = token->load();
        if (!out.cancelled) out.error = QString::fromUtf8(error.what());
    }
    return out;
}

CatalogObjectDetails readDb2Mqt(Database& database, const ConnectionProfile& profile, const CatalogNode& node,
                                const Cancellation& token) {
    CatalogObjectDetails out;
    try {
        const auto state = current(database, node, token);
        out.properties = {
            {"名称", node.object}, {"对象类型", "Db2 物化查询表"}, {"连接", profile.name},
            {"Schema", node.schema}, {"所有者", state.owner}, {"表空间", state.storage},
            {"刷新模式", modeName(state.refresh)}, {"维护方式", maintenanceName(state.maintainedBy)},
            {"状态", state.status}, {"上次刷新", state.refreshedAt}, {"注释", state.comment}
        };
        out.settings = {{"alterTime", state.alterTime}, {"maintenance", state.maintainedBy},
            {"refresh", state.refresh}, {"comment", state.comment}, {"identity", state.key}};
        out.sql = state.definition;
        if (state.definition.trimmed().isEmpty()) out.warning = "当前账号无法读取完整的创建定义。";
    } catch (const std::exception& error) {
        out.cancelled = token->load();
        if (!out.cancelled) out.error = QString::fromUtf8(error.what());
    }
    return out;
}

QStringList db2MqtStatements(const ConnectionProfile& profile, const CatalogNode& scope, const Db2MqtRequest& request) {
    if (!supportsDb2Mqt(profile.driver, scope) || profile.readOnly || profile.http.enabled)
        fail("此连接或对象不支持物化查询表变更。");
    if (request.comment.toUtf8().size() > 254) fail("Db2 表注释最多 254 字节。");
    auto node = scope;
    if (request.action == Db2MqtAction::Create) {
        if (scope.kind == "materializedView") fail("请从目录新建物化查询表。");
        node.kind = "materializedView";
        node.name = node.object = request.name;
        const auto name = relationName(node);
        const QString refresh = request.immediate ? "IMMEDIATE" : "DEFERRED";
        const QString optimize = request.optimize ? "ENABLE" : "DISABLE";
        QStringList ddl{"CREATE TABLE " + name + " AS (\n" + queryBody(request.fullselect) +
            "\n) DATA INITIALLY DEFERRED REFRESH " + refresh + " MAINTAINED BY SYSTEM " +
            optimize + " QUERY OPTIMIZATION ORGANIZE BY ROW"};
        if (request.populate) ddl << refreshSql(node, request.immediate);
        if (!request.comment.isEmpty()) ddl << "COMMENT ON TABLE " + name + " IS " + literal(request.comment);
        return ddl;
    }
    if (scope.kind != "materializedView" || scope.key.isEmpty()) fail("请刷新目录并选择带标识的物化查询表。");
    const auto name = relationName(scope);
    if (request.action == Db2MqtAction::Drop) return {"DROP TABLE " + name};
    if (request.action == Db2MqtAction::Refresh) return {refreshSql(node, false)};
    return {"COMMENT ON TABLE " + name + " IS " + literal(request.comment)};
}

CatalogObjectChangeResult applyDb2Mqt(const ConnectionProfile& profile, const CatalogNode& scope,
                                      const Db2MqtRequest& request, const Cancellation& token) {
    CatalogObjectChangeResult result;
    std::unique_ptr<Database> database;
    bool transaction = false, commitAttempted = false;
    try {
        auto sql = db2MqtStatements(profile, scope, request);
        auto target = profile;
        if (!scope.database.isEmpty()) target.database = scope.database;
        target.advanced.initialSql.clear();
        database = connectDatabase(target);
        if (token->load()) fail("操作已停止");
        const auto callTransaction = [&](TransactionAction action, const Cancellation& cancel) {
            const auto outcome = database->transaction(action, cancel);
            if (outcome.cancelled || cancel->load()) fail("操作已停止");
            if (!outcome.error.isEmpty()) fail(outcome.error);
        };
        callTransaction(TransactionAction::Begin, token);
        transaction = true;
        auto node = scope;
        if (request.action == Db2MqtAction::Create) {
            node.kind = "materializedView";
            node.object = node.name = request.name;
            node.key.clear();
        } else {
            const auto before = current(*database, scope, token);
            if (request.action == Db2MqtAction::Edit &&
                (before.alterTime != request.expectedAlterTime || before.comment != request.expectedComment))
                fail("物化查询表属性已变化，请重新读取。");
            if (request.action == Db2MqtAction::Refresh) {
                if (before.maintainedBy != "system" || (before.refresh != "D" && before.refresh != "I"))
                    fail("只有系统维护的延迟或立即刷新查询表可执行此操作。");
            }
        }
        for (const auto& statement : sql) read(*database, statement, {}, token);
        if (request.action != Db2MqtAction::Drop) {
            const auto after = current(*database, node, token);
            if (request.action == Db2MqtAction::Edit && after.comment != request.comment)
                fail("未能确认 Db2 保存的注释。");
            if (request.action == Db2MqtAction::Create && (after.refresh != (request.immediate ? "I" : "D") ||
                (request.populate && after.status != "N")))
                fail("未能确认物化查询表的创建状态。");
        }
        commitAttempted = true;
        callTransaction(TransactionAction::Commit, token);
        transaction = false;
        result.applied = true;
    } catch (const std::exception& error) {
        result.cancelled = token->load();
        result.error = QString::fromUtf8(error.what());
        if (transaction && database) {
            try {
                const auto restored = database->transaction(TransactionAction::Rollback, cancellation());
                if (restored.cancelled || !restored.error.isEmpty()) database.reset();
            }
            catch (const std::exception&) { database.reset(); }
        }
        if (commitAttempted) result.error += "\n请刷新目录并核对服务器状态后再重试。";
    }
    return result;
}
}
