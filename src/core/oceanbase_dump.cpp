#include "navidog/oceanbase_dump.hpp"
#include "navidog/database_sql.hpp"
#include "navidog/mysql_event_design.hpp"
#include <QMap>
#include <QSet>
#include <QVersionNumber>
#include <stdexcept>

namespace navidog {
namespace {
[[noreturn]] void fail(const QString& message) {
    throw std::runtime_error(message.toStdString());
}

QueryResult read(Database& db, const QString& sql, const Cancellation& cancel) {
    if (cancel->load()) fail("转储已停止。");
    const auto rows = db.execute(sql, {50000, 32*1024*1024, 1024*1024}, cancel);
    if (rows.cancelled || cancel->load()) fail("转储已停止。");
    if (!rows.error.isEmpty()) fail(rows.error);
    if (rows.truncated || rows.cellTruncated) fail("OceanBase 对象目录超出完整转储上限。");
    return rows;
}

QString viewDefinition(Database& db, const QString& relation, bool materialized, const Cancellation& cancel) {
    const auto rows = read(db, (materialized ? QString("SHOW CREATE TABLE ") : "SHOW CREATE VIEW ") + relation, cancel);
    const auto column = rows.columns.indexOf("Create View");
    if (rows.rows.size() != 1 || column < 0) fail("无法读取 OceanBase 视图定义：" + relation);
    const auto ddl = rows.rows.front().value(column).toString().trimmed();
    if (ddl.isEmpty() || (materialized && !ddl.startsWith("CREATE MATERIALIZED VIEW ", Qt::CaseInsensitive)))
        fail("无法确认 OceanBase 物化视图定义：" + relation);
    return ddl.endsWith(';') ? ddl : ddl + ';';
}
} // namespace

OceanBaseDumpObjects readOceanBaseDumpObjects(Database& db, const ConnectionProfile& profile, const Cancellation& cancel) {
    OceanBaseDumpObjects dump;
    const auto version = db.serverVersion();
    dump.events = supportsMysqlEventServer(DatabaseKind::OceanBase, version);
    if (!dump.events) dump.definitions = "\n-- Scheduled events are unavailable on this OceanBase server version.\n";
    const auto nativeVersion = QVersionNumber::fromString(distributedMySqlVersionNumber(DatabaseKind::OceanBase, version));
    if (!nativeVersion.isNull() && nativeVersion < QVersionNumber(4,3)) return dump;

    const auto database = profile.database;
    const auto qualified = [&](const QString& name) {
        return quoteIdentifier(database, profile.driver) + '.' + quoteIdentifier(name, profile.driver);
    };
    const auto settings = read(db, "SELECT @@lower_case_table_names", cancel);
    const auto normalized = [&](const QString& name) {
        return settings.rows.value(0).value(0).toInt() ? name.toCaseFolded() : name;
    };
    const auto ignore = [&](const QString& name) {
        if (!name.isEmpty()) dump.ignoredTables << database + '.' + name;
    };
    QMap<QString, QString> views;
    QHash<QString, QString> containers;
    QSet<QString> materialized;
    const auto inventory = read(db, "SELECT MVIEW_NAME,CONTAINER_NAME FROM oceanbase.DBA_MVIEWS "
                                    "WHERE BINARY OWNER=BINARY DATABASE()", cancel);
    for (const auto& row : inventory.rows) {
        const auto name = row.value(0).toString();
        if (name.isEmpty()) fail("OceanBase 返回了空的物化视图名称。");
        const auto key = normalized(name);
        materialized.insert(key);
        views.insert(key, name);
        const auto container = row.value(1).toString();
        if (!container.isEmpty()) containers.insert(normalized(container), key);
        ignore(container);
    }

    // Default logs can be recreated without exporting server-managed rows.
    // A custom filtered/purge configuration cannot be recovered from this
    // catalog alone, so do not silently produce an incomplete dump.
    QHash<QString, QString> viewLogs;
    const auto logs = read(db, "SELECT MASTER,LOG_TABLE,ROWIDS,PRIMARY_KEY,OBJECT_ID,FILTER_COLUMNS,"
        "SEQUENCE,INCLUDE_NEW_VALUES,PURGE_ASYNCHRONOUS,PURGE_DEFERRED,COMMIT_SCN_BASED,STAGING_LOG,PURGE_DOP "
        "FROM oceanbase.DBA_MVIEW_LOGS WHERE BINARY LOG_OWNER=BINARY DATABASE()", cancel);
    for (const auto& row : logs.rows) {
        const auto master = row.value(0).toString();
        const auto log = row.value(1).toString();
        const auto flag = [&](int i) { return row.value(i).toString() == "YES"; };
        if (master.isEmpty() || log.isEmpty() || flag(2) || !flag(3) || flag(4) || flag(5) ||
            !flag(6) || !flag(7) || flag(8) || flag(9) || !flag(10) || flag(11) || row.value(12).toInt() != 1)
            fail("无法完整转储自定义物化视图日志：" + master);
        ignore(log);
        viewLogs.insert(normalized(master), "CREATE MATERIALIZED VIEW LOG ON " + qualified(master) + ";\n");
    }
    if (materialized.isEmpty() && viewLogs.isEmpty()) return dump;

    for (const auto& row : read(db, "SELECT TABLE_NAME FROM information_schema.VIEWS "
                                    "WHERE BINARY TABLE_SCHEMA=BINARY DATABASE()", cancel).rows) {
        const auto name = row.value(0).toString();
        if (!name.isEmpty()) views.insert(normalized(name), name);
    }
    for (const auto& name : views) ignore(name);
    dump.ignoredTables.removeDuplicates();

    // A dependency may be represented by the logical view, the physical
    // container, or both. Restore each logical object exactly once.
    QHash<QString, QSet<QString>> prerequisites;
    QHash<QString, QStringList> dependents;
    if (views.size() > 1) {
        const auto links = read(db, "SELECT VIEW_NAME,TABLE_NAME FROM information_schema.VIEW_TABLE_USAGE "
            "WHERE BINARY VIEW_SCHEMA=BINARY DATABASE() AND BINARY TABLE_SCHEMA=BINARY DATABASE()", cancel);
        for (const auto& row : links.rows) {
            const auto from = normalized(row.value(0).toString());
            const auto object = normalized(row.value(1).toString());
            const auto to = containers.value(object, object);
            if (!views.contains(from) || !views.contains(to) || (from == to && containers.contains(object)))
                continue;
            if (!prerequisites[from].contains(to)) {
                prerequisites[from].insert(to);
                dependents[to] << from;
            }
        }
    }
    QStringList ready;
    for (auto view = views.cbegin(); view != views.cend(); ++view)
        if (prerequisites.value(view.key()).isEmpty()) ready << view.key();
    QStringList definitionOrder;
    for (qsizetype index = 0; index < ready.size(); ++index) {
        const auto key = ready.at(index);
        definitionOrder << key;
        for (const auto& dependent : dependents.value(key)) {
            auto& required = prerequisites[dependent];
            required.remove(key);
            if (required.isEmpty()) ready << dependent;
        }
    }
    if (definitionOrder.size() != views.size()) fail("OceanBase 视图存在循环依赖，无法完整转储。");

    dump.definitions += "\n-- Restore in a database with the original name for qualified view references.\n"
                        "-- OceanBase rebuilds materialized view rows and internal logs from the restored data.\n"
                        "SET @navidog_saved_view_charset=@@character_set_client, "
                        "@navidog_saved_view_collation=@@collation_connection;\n"
                        "SET character_set_client=utf8mb4, collation_connection=utf8mb4_bin;\n";
    for (const auto& master : viewLogs.keys())
        if (!views.contains(master)) dump.definitions += viewLogs.take(master).toUtf8();
    for (const auto& key : definitionOrder) {
        dump.definitions += (viewDefinition(db, qualified(views.value(key)), materialized.contains(key), cancel) + '\n').toUtf8();
        if (viewLogs.contains(key)) dump.definitions += viewLogs.take(key).toUtf8();
        if (dump.definitions.size() > 32*1024*1024) fail("OceanBase 视图定义超出完整转储上限。");
    }
    dump.definitions += "SET character_set_client=@navidog_saved_view_charset, "
                        "collation_connection=@navidog_saved_view_collation;\n";
    return dump;
}
}
