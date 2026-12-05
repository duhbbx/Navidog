#include "navidog/clickhouse_database_export.hpp"
#include "navidog/database_tools.hpp"
#include "navidog/sql.hpp"

#include <algorithm>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryFile>

namespace navidog {
namespace {
constexpr auto kind = DatabaseKind::ClickHouse;
constexpr qint64 exportBytes = 64 * 1024 * 1024;
const QString catalogSettings =
    " SETTINGS format_display_secrets_in_show_and_select=0, show_table_uuid_in_table_create_query_if_not_nil=0";

[[noreturn]] void fail(const QString& reason) { throw std::runtime_error(reason.toStdString()); }

QString identifier(const QString& name) {
    if (name.isEmpty() || name.contains(QChar(0))) fail("ClickHouse 对象名称无效。");
    return quoteIdentifier(name, kind);
}

QString commentName(const QString& name) {
    auto escaped = identifier(name);
    return escaped.replace('\r', ' ').replace('\n', ' ');
}

QVector<QVector<QVariant>> query(Database& db, const QString& sql, const Cancellation& cancel,
                                const QVector<QVariant>& values = {}, int maxRows = 8000) {
    if (cancel->load()) fail("操作已停止。");
    const QueryLimits limits{maxRows, exportBytes, 1024 * 1024};
    const auto result = values.isEmpty() ? db.execute(sql, limits, cancel) : db.executeBound(sql, values, limits, cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("ClickHouse 结构超过完整导出上限。");
    return result.rows;
}

QVector<QVector<QVariant>> inventory(Database& db, const QString& database, const Cancellation& cancel) {
    return query(db, "SELECT name,engine,toString(uuid),create_table_query FROM system.tables "
                     "WHERE database={ndg_b1:String} AND NOT is_temporary "
                     "AND NOT startsWith(name,'.inner.') AND NOT startsWith(name,'.inner_id.') "
                     "ORDER BY name" + catalogSettings, cancel, {database});
}

bool localTable(const QString& engine) {
    static const QSet<QString> engines{"MergeTree", "ReplacingMergeTree", "SummingMergeTree",
        "AggregatingMergeTree", "CollapsingMergeTree", "VersionedCollapsingMergeTree", "GraphiteMergeTree",
        "Memory", "Log", "TinyLog", "StripeLog", "Null", "Set", "Join"};
    return engines.contains(engine);
}

struct Definition {
    QString name;
    QString engine;
    QString ddl;
    QSet<int> requiresBefore;
    bool view() const { return engine == "View" || engine == "MaterializedView"; }
};

// EXPLAIN AST parses the stored DDL and lists table identifiers without running the view query.
QString astName(QString name) {
    return name.replace("\\", "\\\\").replace("'", "\\'").replace("\r", "\\r").replace("\n", "\\n")
        .replace("\t", "\\t").replace(QChar(0), "\\0");
}

QSet<int> viewDependencies(Database& db, const QString& ddl, const QHash<QString, int>& names,
                           const Cancellation& cancel) {
    static const QRegularExpression reference("^TableIdentifier (.+?)(?: \\(alias .*\\))?$");
    QSet<int> dependencies;
    for (const auto& row : query(db, "EXPLAIN AST " + ddl, cancel, {}, 24000)) {
        const auto ref = reference.match(row.value(0).toString().trimmed());
        if (!ref.hasMatch()) continue;
        const auto source = names.constFind(ref.captured(1));
        if (source != names.constEnd()) dependencies.insert(source.value());
    }
    return dependencies;
}

// Recreating a refresh schedule must not immediately populate the destination.
QString schemaOnlyMaterializedView(const QString& ddl) {
    const auto bytes = ddl.toUtf8();
    const auto lexed = sql::lex(std::string_view(bytes.constData(), bytes.size()), sql::Dialect::MySQL);
    int depth = 0, securityStart = -1;
    bool refresh = false, empty = false;
    for (int i = 0; i + 1 < int(lexed.tokens.size()); ++i) {
        const auto& token = lexed.tokens[i];
        const auto value = bytes.mid(token.begin, token.end - token.begin);
        if (value == "(") ++depth;
        if (value == ")") --depth;
        if (depth || token.kind != sql::TokenKind::Word) continue;
        const auto upper = value.toUpper();
        const auto& next = lexed.tokens[i + 1];
        const auto following = bytes.mid(next.begin, next.end - next.begin).toUpper();
        if (upper == "REFRESH" && (following == "EVERY" || following == "AFTER" || following == "DEPENDS"))
            refresh = true;
        if (upper == "EMPTY" && (following == "AS" || following == "DEFINER" || following == "SQL")) empty = true;
        if (securityStart < 0 && ((upper == "DEFINER" && following == "=") ||
                                 (upper == "SQL" && following == "SECURITY")))
            securityStart = static_cast<int>(token.begin);
        if (upper == "POPULATE" && following == "AS")
            return QString::fromUtf8(bytes.left(token.begin) + bytes.mid(next.begin));
        if (upper == "AS" && (following == "SELECT" || following == "WITH")) {
            if (!refresh || empty) return ddl;
            const auto insertion = securityStart < 0 ? static_cast<int>(token.begin) : securityStart;
            return QString::fromUtf8(bytes.left(insertion) + "EMPTY " + bytes.mid(insertion));
        }
    }
    if (refresh) fail("无法确认刷新型物化视图的定义和初始刷新方式。");
    return ddl;
}

QVector<int> restoreOrder(const QVector<Definition>& objects) {
    QVector<int> emitted;
    QSet<int> ready;
    for (int i = 0; i < objects.size(); ++i)
        if (!objects[i].view()) {
            emitted << i;
            ready.insert(i);
        }
    while (emitted.size() < objects.size()) {
        const auto previous = emitted.size();
        for (int i = 0; i < objects.size(); ++i) {
            if (ready.contains(i)) continue;
            if (!std::all_of(objects[i].requiresBefore.cbegin(), objects[i].requiresBefore.cend(),
                             [&](int dependency) { return ready.contains(dependency); })) continue;
            emitted << i;
            ready.insert(i);
        }
        if (emitted.size() == previous) fail("目录中存在无法按依赖顺序导出的 ClickHouse 视图。");
    }
    return emitted;
}

void writeDatabase(Database& db, const QString& database, QTemporaryFile& output, const TaskContext& task) {
    const auto engine = query(db, "SELECT engine FROM system.databases WHERE name={ndg_b1:String}",
                              task.cancel, {database}, 2).value(0).value(0).toString();
    if (engine != "Atomic" && engine != "Ordinary")
        fail("仅可导出可访问的 Atomic 或 Ordinary 本地数据库结构。");
    const auto databaseName = identifier(database);
    const auto ddl = query(db, "SHOW CREATE DATABASE " + databaseName + catalogSettings,
                            task.cancel, {}, 2).value(0).value(0).toString().trimmed();
    if (ddl.isEmpty()) fail("ClickHouse 未返回数据库定义。");
    const auto catalog = inventory(db, database, task.cancel);
    QVector<Definition> objects;
    QHash<QString, int> views;
    QStringList omissions;
    for (const auto& row : catalog) {
        Definition object{row.value(0).toString(), row.value(1).toString(), row.value(3).toString().trimmed(), {}};
        if ((!object.view() && !localTable(object.engine)) || object.ddl.contains("'[HIDDEN]'")) {
            omissions << commentName(object.name) + " (" + object.engine + ")";
            continue;
        }
        if (object.ddl.isEmpty()) fail("未能读取对象 " + commentName(object.name) + " 的定义。");
        if (object.ddl.endsWith(';')) object.ddl.chop(1);
        if (object.view()) {
            views.insert(astName(object.name), objects.size());
            views.insert(astName(database + '.' + object.name), objects.size());
        }
        objects << std::move(object);
    }
    for (int i = 0; i < objects.size(); ++i) {
        auto& object = objects[i];
        if (!object.view()) continue;
        object.requiresBefore = viewDependencies(db, object.ddl, views, task.cancel);
        object.requiresBefore.remove(i);
        if (object.engine == "MaterializedView") object.ddl = schemaOnlyMaterializedView(object.ddl);
    }
    const auto order = restoreOrder(objects);
    if (catalog != inventory(db, database, task.cancel)) fail("导出期间 ClickHouse 目录发生变化，请重试。");

    qint64 bytesWritten = 0;
    const auto write = [&](const QString& text) {
        if (task.cancel->load()) fail("操作已停止。");
        const auto bytes = text.toUtf8();
        if (bytesWritten + bytes.size() > exportBytes) fail("ClickHouse 结构 SQL 超过 64 MiB。");
        if (output.write(bytes) != bytes.size()) fail(output.errorString());
        bytesWritten += bytes.size();
    };
    write("-- Navidog ClickHouse 数据库结构导出\n-- 请在独立目标服务器执行。"
          "跨库依赖、自定义函数、权限与数据需分别迁移。\n"
          "-- 刷新型物化视图延后首次刷新，保留调度配置。\n");
    for (const auto& omission : omissions)
        write("-- 需单独迁移 " + omission + "\n");
    write("\n" + ddl + (ddl.endsWith(';') ? "\n" : ";\n") + "USE " + databaseName + ";\n\n");
    for (int i = 0; i < order.size(); ++i) {
        const auto& object = objects[order[i]];
        if (task.report) task.report({i, order.size(), TaskUnit::Items, "正在导出 " + object.name});
        write(object.ddl + ";\n\n");
    }
}
}

QString exportClickHouseDatabaseSql(const ConnectionProfile& profile, const CatalogNode& node,
                                    const QString& destination, const TaskContext& task) {
    try {
        if (profile.driver != kind || node.kind != "database" || node.database.isEmpty() ||
            profile.http.enabled || isSystemCatalogNode(kind, node))
            fail("请选择 ClickHouse 用户数据库。");
        if (destination.isEmpty() || QFileInfo::exists(destination)) fail("请选择尚不存在的 SQL 文件。");
        QTemporaryFile staging(QFileInfo(destination).absolutePath() + "/.navidog-clickhouse-XXXXXX");
        if (!staging.open()) fail(staging.errorString());
        if (!staging.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)) fail(staging.errorString());
        auto target = scopeDatabase(profile, node);
        target.advanced.initialSql.clear();
        // Only fixed metadata reads and server-side syntax inspection use this dedicated connection.
        target.readOnly = false;
        writeDatabase(*connectDatabase(target), node.database, staging, task);
        if (!staging.flush()) fail(staging.errorString());
        staging.close();
        if (task.cancel->load()) fail("操作已停止。");
        if (!staging.rename(destination)) fail(staging.errorString());
        staging.setAutoRemove(false);
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}
}
