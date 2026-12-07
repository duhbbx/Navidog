#include "navidog/sql_file_task.hpp"
#include "navidog/cql_indexes.hpp"
#include "navidog/cql_views.hpp"
#include "navidog/cql_table_design.hpp"
#include "navidog/cql_schema_export.hpp"
#include "navidog/clickhouse_database_export.hpp"
#include <QUuid>
#include <QScopeGuard>
#include "navidog/query_context.hpp"
#include "navidog/query_data_source.hpp"
#include "navidog/catalog.hpp"
#include "navidog/database.hpp"
#include "navidog/database_sql.hpp"
#include "navidog/data_edit.hpp"
#include "navidog/tablespaces.hpp"
#include "navidog/innodb_tablespace_transport.hpp"
#include "navidog/server_accounts.hpp"
#include "navidog/sqlserver_schema_export.hpp"
#include "navidog/duckdb_schema_export.hpp"
#include "navidog/firebird_schema_export.hpp"
#include "navidog/db2_materialized_query.hpp"
#include "navidog/db2_schema_export.hpp"
#include "navidog/sql.hpp"
#include "navidog/metadata_cache.hpp"
#include "navidog/query_parameters.hpp"
#include "navidog/query_service.hpp"
#include "navidog/query_plan.hpp"
#include "navidog/redis_commands.hpp"
#include "navidog/sql/compiler/completion.hpp"
#include "navidog/sql/compiler/conversion.hpp"
#include "navidog/node_actions.hpp"
#include "navidog/ssh_session.hpp"
#include <QtTest>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <future>
#ifdef NAVIDOG_TEST_HAS_DUCKDB
#include <duckdb.h>
#endif
#ifdef NAVIDOG_TEST_HAS_FIREBIRD
#include <ibase.h>
#include <array>
#endif

using namespace navidog;
#ifdef NAVIDOG_TEST_HAS_FIREBIRD
namespace {
void writeFirebirdArrayFixture(const ConnectionProfile &profile, const QByteArray &table) {
    ISC_STATUS_ARRAY status{};
    isc_db_handle database = 0;
    isc_tr_handle transaction = 0;
    const auto check = [&](ISC_STATUS code) {
        if (!code) return;
        const ISC_STATUS *cursor = status;
        char error[512]{};
        fb_interpret(error, sizeof(error), &cursor);
        throw std::runtime_error(error);
    };
    const auto detach = qScopeGuard([&] {
        if (transaction) isc_rollback_transaction(status, &transaction);
        if (database) isc_detach_database(status, &database);
    });
    QByteArray parameters(1, char(isc_dpb_version1));
    const auto add = [&](char tag, const QByteArray &value) {
        if (value.size() > 255) throw std::runtime_error("Firebird test connection option is too long");
        parameters += tag;
        parameters += char(value.size());
        parameters += value;
    };
    add(isc_dpb_user_name, profile.user.toUtf8());
    add(isc_dpb_password, profile.password.toUtf8());
    add(isc_dpb_lc_ctype, "UTF8");
    const auto address = QString("inet://127.0.0.1:%1/%2").arg(profile.port).arg(profile.database).toUtf8();
    const auto connected = isc_attach_database(status, short(address.size()), address.constData(),
                                               &database, short(parameters.size()), parameters.constData());
    parameters.fill('\0');
    check(connected);
    check(isc_start_transaction(status, &transaction, 1, &database, 0, nullptr));
    std::array<ISC_QUAD, 3> ids{};
    const auto write = [&](std::size_t index, const char *column, auto &elements) {
        ISC_ARRAY_DESC shape{};
        check(isc_array_lookup_bounds(status, &database, &transaction, table.constData(), column, &shape));
        ISC_LONG size = sizeof(elements);
        check(isc_array_put_slice(status, &database, &transaction, &ids[index], &shape, elements.data(), &size));
    };
    std::array<ISC_LONG, 9> items{1, 2, 3, 4, 5, 6, 7, 8, 9};
    std::array<ISC_INT64, 4> prices{123456789012345678LL, -125, 0, -123456789012345678LL};
    std::array<unsigned char, 3> flags{1, 0, 1};
    write(0, "ITEMS", items);
    write(1, "PRICES", prices);
    write(2, "FLAGS", flags);
    alignas(XSQLDA) char storage[XSQLDA_LENGTH(3)]{};
    auto *input = reinterpret_cast<XSQLDA *>(storage);
    input->version = SQLDA_VERSION1;
    input->sqln = input->sqld = 3;
    for (int i = 0; i < input->sqld; ++i) {
        auto &field = input->sqlvar[i];
        field.sqltype = SQL_ARRAY;
        field.sqllen = sizeof(ISC_QUAD);
        field.sqldata = reinterpret_cast<char *>(&ids[i]);
    }
    const auto sql = "INSERT INTO " + table + " (id, items, prices, flags) VALUES (1, ?, ?, ?)";
    check(isc_dsql_execute_immediate(status, &database, &transaction, 0, sql.constData(), SQL_DIALECT_V6, input));
    check(isc_commit_transaction(status, &transaction));
}
}
#endif
class NativeDriverTest final : public QObject {
    Q_OBJECT
private slots:
    void redisLogicalDatabasesOwned() {
        const int port = qEnvironmentVariableIntValue("NAVIDOG_TEST_REDIS_LOGICAL_DB_PORT");
        if (!port || !availableDrivers().contains(DatabaseKind::Redis)) QSKIP("需要临时 Redis 多库实例");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Redis;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = "8";
        profile.tls = false;
        profile.credentialSource = CredentialSource::Passwordless;
        const auto token = cancellation();
        auto admin = connectDatabase(profile);
        const auto seed = admin->execute("SET catalog:db8 marker", {}, token);
        QVERIFY2(seed.error.isEmpty(), qPrintable(seed.error));

        const auto check = [&](Database &db, const ConnectionProfile &connection) {
            const auto catalog = loadCatalog(db, connection, CatalogNode{}, token);
            QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
            QList<CatalogNode> databases;
            for (const auto& node:catalog.nodes)
                if (node.kind=="redisDatabase") databases<<node;
            QCOMPARE(databases.size(), 19);
            for (int index = 0; index < databases.size(); ++index) {
                const auto &node = databases.at(index);
                QCOMPARE(node.kind, QString("redisDatabase"));
                QCOMPARE(node.name, QString("db%1").arg(index));
                QCOMPARE(node.database, QString::number(index));
            }
            QVERIFY(databases[8].tableProperties.value("REDIS_KEY_COUNT").toLongLong() >= 1);
            QCOMPARE(databases[1].tableProperties.value("REDIS_KEY_COUNT").toLongLong(), 0);
            const auto key = db.execute("GET catalog:db8", {}, token);
            QCOMPARE(key.rows.value(0).value(1).toString(), QString("marker"));
        };

        check(*admin, profile);
        auto readonly = profile;
        readonly.user = "catalog-" + QUuid::createUuid().toString(QUuid::Id128);
        readonly.password = QUuid::createUuid().toString(QUuid::Id128);
        readonly.credentialSource = CredentialSource::Prompt;
        readonly.readOnly = true;
        const auto acl = admin->execute("ACL SETUSER " + readonly.user + " on >" + readonly.password
                                        + " ~catalog:* +select +info +get", {}, token);
        QVERIFY2(acl.error.isEmpty(), qPrintable(acl.error));
        const auto cleanup = qScopeGuard([&] { admin->execute("ACL DELUSER " + readonly.user, {}, token); });
        auto restricted = connectDatabase(readonly);
        check(*restricted, readonly);
    }

    void redisBrowserFiltersAndEditsOwned() {
        const int port = qEnvironmentVariableIntValue("NAVIDOG_TEST_REDIS_LOGICAL_DB_PORT");
        if (!port || !availableDrivers().contains(DatabaseKind::Redis)) QSKIP("需要临时 Redis 浏览实例");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Redis;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = "6";
        profile.tls = false;
        profile.credentialSource = CredentialSource::Passwordless;
        auto db = connectDatabase(profile);
        const auto token = cancellation();
        for (const auto &command : QStringList{
                 "SET view:permanent needle", "SET view:expires needle PX 60000",
                 "ZADD view:scores 1 alpha 2 beta 3 bravo", "SET view:raw \"\\x00\\xff\""}) {
            const auto result = db->execute(command, {}, token);
            QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        }

        RedisScanRequest scan;
        scan.pattern = "view:*";
        scan.scope = RedisScanRequest::Scope::Value;
        scan.valueContains = "needle";
        scan.type = "string";
        scan.persistentOnly = true;
        scan.includeMetadata = true;
        const auto keys = db->redisScan(scan, {}, token);
        QCOMPARE(keys.rows.size(), 1);
        QCOMPARE(keys.rows.first().value(0).toByteArray(), QByteArray("view:permanent"));
        QCOMPARE(keys.rows.first().value(1).toString(), QString("string"));
        QCOMPARE(keys.rows.first().value(2).toLongLong(), -1);
        QVERIFY(keys.redisKeyCount && *keys.redisKeyCount >= 4);
        const auto raw = db->redisPreview("view:raw", {}, token);
        QCOMPARE(raw.redisRawValue, QByteArray::fromHex("00ff"));
        QCOMPARE(raw.redisValueLength, std::optional<qint64>(2));
        const auto largeJson = QByteArray("{\"text\":\"") + QByteArray(80 * 1024, 'x') + "\"}";
        const auto stored = db->execute("SET view:large " + quoteRedisArgument(largeJson), {}, token);
        QVERIFY2(stored.error.isEmpty(), qPrintable(stored.error));
        QVERIFY(db->redisPreview("view:large", {}, token).truncated);
        RedisValuePage jsonPage;
        jsonPage.stringPreviewBytes = 256 * 1024;
        const auto completeValue = db->redisPreview("view:large", {}, token, jsonPage);
        QCOMPARE(completeValue.redisRawValue, largeJson);
        QVERIFY(!completeValue.truncated);

        RedisValuePage page;
        page.memberContains = "br";
        const auto members = db->redisPreview("view:scores", {}, token, page);
        QCOMPARE(members.rows.size(), 1);
        QCOMPARE(members.redisMembers.first(), std::optional<QByteArray>("bravo"));
        QCOMPARE(members.redisValueLength, std::optional<qint64>(3));

        RedisOperationRequest request;
        request.operation = RedisOperation::Create;
        request.editKind = RedisEditKind::SortedMember;
        request.keys = {"view:new"};
        request.value = "member";
        request.score = "5";
        QCOMPARE(db->redisOperation(request, {}, token).affectedRows, 1);
        QCOMPARE(db->redisOperation(request, {}, token).affectedRows, 0);
        request.operation = RedisOperation::Snapshot;
        const auto snapshot = db->redisOperation(request, {}, token);
        QCOMPARE(snapshot.redisSnapshots.size(), 1);
        request.operation = RedisOperation::RemoveMember;
        request.entries = snapshot.redisSnapshots;
        request.field = "member";
        QCOMPARE(db->redisOperation(request, {}, token).affectedRows, 1);
        QVERIFY(!db->redisPreview("view:new", {}, token).error.isEmpty());
    }

    void redisWorkspacePubSubAndSlowLogOwned() {
        const int port = qEnvironmentVariableIntValue("NAVIDOG_TEST_REDIS_LOGICAL_DB_PORT");
        if (!port || !availableDrivers().contains(DatabaseKind::Redis)) QSKIP("需要临时 Redis 工作区实例");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Redis;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.tls = false;
        profile.credentialSource = CredentialSource::Passwordless;
        auto db = connectDatabase(profile);
        const auto token = cancellation();
        RedisOperationRequest request;
        request.operation = RedisOperation::PubSubOpen;
        QVERIFY(db->redisOperation(request, {}, token).error.isEmpty());
        request.operation = RedisOperation::PubSubSubscribe;
        request.number = 1;
        request.field = "nav:pub:*";
        QVERIFY(db->redisOperation(request, {}, token).error.isEmpty());
        request.operation = RedisOperation::PubSubPublish;
        request.field = "nav:pub:fixture";
        request.value = "publish-fixture";
        QCOMPARE(db->redisOperation(request, {}, token).affectedRows, 1);
        auto readonly = profile;
        readonly.readOnly = true;
        QVERIFY(!connectDatabase(readonly)->redisOperation(request, {}, token).error.isEmpty());
        request.operation = RedisOperation::PubSubRead;
        const auto messages = db->redisOperation(request, {}, token);
        QCOMPARE(messages.rows.size(), 1);
        QCOMPARE(messages.rows.first().value(2).toString(), QString("nav:pub:*"));
        QCOMPARE(messages.rows.first().value(3).toString(), QString("publish-fixture"));
        request.operation = RedisOperation::SlowLog;
        request.number = 100;
        const auto log = db->redisOperation(request, {}, token);
        QVERIFY2(log.error.isEmpty(), qPrintable(log.error));
        QCOMPARE(log.columns.size(), 6);
        QVERIFY(std::any_of(log.rows.cbegin(), log.rows.cend(), [](const auto &row) {
            return row.value(3).toString().startsWith("PUBLISH nav:pub:fixture");
        }));
    }

    void redisP123OwnedEditsBackupAndDiagnostics() {
        const int port = qEnvironmentVariableIntValue("NAVIDOG_TEST_REDIS_P123_PORT");
        if (!port || !availableDrivers().contains(DatabaseKind::Redis)) QSKIP("需要临时 Redis P1–P3 实例");
        ConnectionProfile profile;
        profile.id = "redis-p123-owned";
        profile.driver = DatabaseKind::Redis;
        profile.tls = false;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = "3";
        auto db = connectDatabase(profile);
        const auto token = cancellation();
        const auto execute = [&](const QString &command) { return db->execute(command, {}, token); };
        const auto key = QByteArray("p123:binary\0key", 15);
        const auto bytes = QByteArray("\0\xff\x11", 3);
        QVERIFY(execute("SET " + quoteRedisArgument(key) + " " + quoteRedisArgument(bytes) + " PX 60000").error.isEmpty());
        RedisOperationRequest request;
        request.operation = RedisOperation::Snapshot;
        request.keys = {key};
        const auto captured = db->redisOperation(request, {}, token);
        QCOMPARE(captured.redisSnapshots.size(), 1);
        QCOMPARE(captured.redisSnapshots.first().key, key);
        QVERIFY(captured.redisSnapshots.first().expiresAtMs > QDateTime::currentMSecsSinceEpoch());

        request.operation = RedisOperation::Restore;
        request.entries = captured.redisSnapshots;
        request.entries.first().key = "p123:restored";
        QVERIFY(execute("DEL p123:restored").error.isEmpty());
        QCOMPARE(db->redisOperation(request, {}, token).affectedRows, 1);
        QCOMPARE(db->redisOperation(request, {}, token).affectedRows, 0);
        request.operation = RedisOperation::Snapshot;
        request.keys = {"p123:restored"};
        const auto copied = db->redisOperation(request, {}, token);
        QCOMPARE(copied.redisSnapshots.first().dump, captured.redisSnapshots.first().dump);
        QCOMPARE(copied.redisSnapshots.first().expiresAtMs, captured.redisSnapshots.first().expiresAtMs);

        request.operation = RedisOperation::Edit;
        request.entries = captured.redisSnapshots;
        request.value = "updated";
        QCOMPARE(db->redisOperation(request, {}, token).affectedRows, 1);
        request.operation = RedisOperation::Remove;
        QCOMPARE(db->redisOperation(request, {}, token).affectedRows, 0);
        request.operation = RedisOperation::Snapshot;
        request.keys = {key};
        auto edited = db->redisOperation(request, {}, token);
        QCOMPARE(edited.redisSnapshots.first().expiresAtMs, captured.redisSnapshots.first().expiresAtMs);
        request.operation = RedisOperation::Expire;
        request.entries = edited.redisSnapshots;
        request.number = -1;
        QCOMPARE(db->redisOperation(request, {}, token).affectedRows, 1);
        request.operation = RedisOperation::Snapshot;
        QCOMPARE(db->redisOperation(request, {}, token).redisSnapshots.first().expiresAtMs, -1);

        request.operation = RedisOperation::Info;
        const auto metrics = db->redisOperation(request, {}, token);
        QVERIFY(!metrics.rows.isEmpty());
        request.operation = RedisOperation::Analyze;
        request.pattern = "p123:*";
        request.number = 200;
        QVERIFY(db->redisOperation(request, {}, token).rows.size() >= 2);
        request.operation = RedisOperation::Monitor;
        request.number = 1;
        const auto emitter = std::async(std::launch::async, [profile] {
            auto writer = connectDatabase(profile);
            for (int i = 0; i < 10; ++i) {
                QThread::msleep(65);
                writer->execute("ECHO monitor-secret-value", {}, cancellation());
            }
        });
        const auto trace = db->redisOperation(request, {}, token);
        QVERIFY(!trace.rows.isEmpty());
        for (const auto &row : trace.rows)
            for (const auto &cell : row)
                QVERIFY(!cell.toString().contains("monitor-secret-value"));

        profile.readOnly = true;
        auto readOnly = connectDatabase(profile);
        QVERIFY(!readOnly->redisOperation(request, {}, token).error.isEmpty());
        request.operation = RedisOperation::Restore;
        QVERIFY(!readOnly->redisOperation(request, {}, token).error.isEmpty());
        QCOMPARE(execute("SELECT 4").redisSelectedDatabase.value_or(-1), 4);
        QueryService sessions;
        QSignalSpy completed(&sessions, &QueryService::completed);
        QueryExecutionOptions options;
        options.sessionId = "redis-select-database";
        profile.readOnly = false;
        QVERIFY(sessions.run(profile, "SET p123:lane scoped\nSELECT 5", {}, options));
        QTRY_COMPARE(completed.size(), 1);
        const auto outcome = qvariant_cast<QueryOutcome>(completed.takeFirst().first());
        QVERIFY(outcome.result.error.contains("当前逻辑库"));
        QCOMPARE(outcome.executedStatements, 0);
        options.sessionId = "redis-second-console";
        QVERIFY(sessions.run(profile, "EXISTS p123:lane", {}, options));
        QTRY_COMPARE(completed.size(), 1);
        const auto isolated = qvariant_cast<QueryOutcome>(completed.takeFirst().first());
        QCOMPARE(isolated.result.rows.first().last().toLongLong(), 0);
    }

    void redisConsoleFlushRequiresConfirmationOwned() {
        const int port = qEnvironmentVariableIntValue("NAVIDOG_TEST_REDIS_FLUSH_PORT");
        if (!port || !availableDrivers().contains(DatabaseKind::Redis)) QSKIP("需要专用临时 Redis 清库实例");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Redis;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = "8";
        profile.tls = false;
        profile.credentialSource = CredentialSource::Passwordless;
        auto db8 = connectDatabase(profile);
        auto profile0 = profile;
        profile0.database = "0";
        auto db0 = connectDatabase(profile0);
        const auto token = cancellation();
        QVERIFY(db8->execute("SET nav:db8 owned", {}, token).error.isEmpty());
        QVERIFY(db0->execute("SET nav:db0 owned", {}, token).error.isEmpty());

        QueryService service;
        QSignalSpy completed(&service, &QueryService::completed);
        QueryExecutionOptions options;
        options.sessionId = "owned-flush-confirmation";
        QVERIFY(service.run(profile, "SET nav:preflight written\nfLuShDb", {}, options));
        QTRY_COMPARE(completed.size(), 1);
        const auto unapproved = qvariant_cast<QueryOutcome>(completed.takeFirst().first());
        QVERIFY(unapproved.result.error.contains("确认"));
        QCOMPARE(unapproved.executedStatements, 0);
        const auto keyExists = [&](Database &db, const QString &key) {
            return db.execute("EXISTS " + key, {}, token).rows.value(0).value(1).toLongLong();
        };
        QCOMPARE(keyExists(*db8, "nav:preflight"), 0);
        QCOMPARE(keyExists(*db8, "nav:db8"), 1);
        QVERIFY(service.run(profile, "RESET", {}, options));
        QTRY_COMPARE(completed.size(), 1);
        QVERIFY(qvariant_cast<QueryOutcome>(completed.takeFirst().first()).result.error.contains("当前逻辑库"));

        options.confirmedRedisFlush = true;
        QVERIFY(service.run(profile, "FLUSHDB SYNC", {}, options));
        QTRY_COMPARE(completed.size(), 1);
        QVERIFY(qvariant_cast<QueryOutcome>(completed.takeFirst().first()).result.error.isEmpty());
        QCOMPARE(keyExists(*db8, "nav:db8"), 0);
        QCOMPARE(keyExists(*db0, "nav:db0"), 1);

        auto readOnly = profile;
        readOnly.readOnly = true;
        QVERIFY(service.run(readOnly, "FLUSHALL", {}, options));
        QTRY_COMPARE(completed.size(), 1);
        QVERIFY(qvariant_cast<QueryOutcome>(completed.takeFirst().first()).result.error.contains("只读"));
        QCOMPARE(keyExists(*db0, "nav:db0"), 1);

        QVERIFY(service.run(profile, "FLUSHALL ASYNC", {}, options));
        QTRY_COMPARE(completed.size(), 1);
        QVERIFY(qvariant_cast<QueryOutcome>(completed.takeFirst().first()).result.error.isEmpty());
        QCOMPARE(keyExists(*db0, "nav:db0"), 0);
    }

    void redisP1OwnedCluster() {
        const int port = qEnvironmentVariableIntValue("NAVIDOG_TEST_REDIS_CLUSTER_PORT");
        const int destination = qEnvironmentVariableIntValue("NAVIDOG_TEST_REDIS_CLUSTER_PORT2");
        const int third = qEnvironmentVariableIntValue("NAVIDOG_TEST_REDIS_CLUSTER_PORT3");
        if (!port || !destination || !third || !availableDrivers().contains(DatabaseKind::Redis))
            QSKIP("需要临时 Redis 三主 Cluster");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Redis;
        profile.tls = false;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.redis.mode = RedisMode::Cluster;
        auto db = connectDatabase(profile);
        const auto token = cancellation();
        const auto execute = [&](const QString &command) { return db->execute(command, {}, token); };
        for (int index = 0; index < 18; ++index) {
            const auto result = execute(QString("SET p123:cluster:%1 value").arg(index));
            QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        }
        QVERIFY(execute("SET p123:{same}:a a").error.isEmpty());
        QVERIFY(execute("SET p123:{same}:b b").error.isEmpty());
        QVERIFY(execute("MGET p123:{same}:a p123:{same}:b").error.isEmpty());
        QVERIFY(execute("MGET p123:{same}:a p123:{other}:a").error.contains("CROSSSLOT"));
        QVERIFY(!execute("SELECT 0").error.isEmpty());
        RedisOperationRequest request;
        request.operation = RedisOperation::Topology;
        const auto topology = db->redisOperation(request, {}, token);
        QCOMPARE(topology.rows.size(), 3);
        const auto catalog = loadCatalog(*db, profile, CatalogNode{}, token);
        QCOMPARE(catalog.nodes.size(), 1);
        QCOMPARE(catalog.nodes.first().name, QString("db0"));
        RedisScanRequest scan{"0", "p123:cluster:*"};
        QSet<QByteArray> seen;
        for (int page = 0; page < 16; ++page) {
            const auto result = db->redisScan(scan, {}, token);
            for (const auto &row : result.rows) seen.insert(row.first().toByteArray());
            scan.cursor = result.redisNextCursor;
            if (scan.cursor == "0") break;
        }
        QCOMPARE(seen.size(), 18);
        QCOMPARE(scan.cursor, QByteArray("0"));

        const auto cli = QStandardPaths::findExecutable("redis-cli");
        QVERIFY(!cli.isEmpty());
        const auto control = [&](int target, const QStringList &args) -> QString {
            QProcess process;
            process.start(cli, QStringList{"-p", QString::number(target)} + args);
            if (!process.waitForFinished(3000) || process.exitCode() != 0) return {};
            return QString::fromUtf8(process.readAllStandardOutput()).trimmed();
        };
        const auto srcId = control(port, {"CLUSTER", "MYID"});
        const auto dstId = control(destination, {"CLUSTER", "MYID"});
        QVERIFY(srcId.size() == 40 && dstId.size() == 40);
        QString key, slot;
        for (int i = 0; i < 40; ++i) {
            key = QString("p123:ask:%1").arg(i);
            slot = control(port, {"CLUSTER", "KEYSLOT", key});
            if (!slot.isEmpty() && slot.toInt() < 5461) break;
        }
        QVERIFY(!slot.isEmpty() && slot.toInt() < 5461);
        QCOMPARE(control(destination, {"CLUSTER", "SETSLOT", slot, "IMPORTING", srcId}), QString("OK"));
        QCOMPARE(control(port, {"CLUSTER", "SETSLOT", slot, "MIGRATING", dstId}), QString("OK"));
        const auto ask = execute("SET " + key + " asked");
        QVERIFY2(ask.error.isEmpty(), qPrintable(ask.error));
        QCOMPARE(execute("GET " + key).rows.first().last().toString(), QString("asked"));
        QCOMPARE(control(destination, {"CLUSTER", "SETSLOT", slot, "NODE", dstId}), QString("OK"));
        QCOMPARE(control(port, {"CLUSTER", "SETSLOT", slot, "NODE", dstId}), QString("OK"));
        QCOMPARE(control(third, {"CLUSTER", "SETSLOT", slot, "NODE", dstId}), QString("OK"));
        const auto moved = execute("GET " + key);
        QVERIFY2(moved.error.isEmpty(), qPrintable(moved.error));
        QCOMPARE(moved.rows.first().last().toString(), QString("asked"));
        QCOMPARE(control(destination, {"DEL", key}), QString("1"));
        QCOMPARE(control(port, {"CLUSTER", "SETSLOT", slot, "NODE", srcId}), QString("OK"));
        QCOMPARE(control(destination, {"CLUSTER", "SETSLOT", slot, "NODE", srcId}), QString("OK"));
        QCOMPARE(control(third, {"CLUSTER", "SETSLOT", slot, "NODE", srcId}), QString("OK"));
    }

    void redisP1OwnedSentinelFailover() {
        const int port = qEnvironmentVariableIntValue("NAVIDOG_TEST_REDIS_SENTINEL_PORT");
        if (!port || !availableDrivers().contains(DatabaseKind::Redis)) QSKIP("需要临时 Redis Sentinel");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Redis;
        profile.tls = false;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.redis.mode = RedisMode::Sentinel;
        profile.redis.sentinelMaster = "navidog-fixture";
        profile.redis.sentinelAuthentication = true;
        profile.redis.sentinelPassword = qEnvironmentVariable("NAVIDOG_TEST_REDIS_SENTINEL_AUTH");
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_REDIS_SENTINEL_NODE_AUTH");
        QVERIFY(!profile.redis.sentinelPassword.isEmpty() && !profile.password.isEmpty());
        auto db = connectDatabase(profile);
        const auto token = cancellation();
        const auto setup = db->execute("SET p123:failover original", {}, token);
        QVERIFY2(setup.error.isEmpty(), qPrintable(setup.error));
        const auto replicated = db->execute("WAIT 1 3000", {}, token);
        QCOMPARE(replicated.rows.first().last().toInt(), 1);

        const auto cli = QStandardPaths::findExecutable("redis-cli");
        QVERIFY(!cli.isEmpty());
        const auto control = [&](const QStringList &args) -> QString {
            QProcess process;
            auto environment = QProcessEnvironment::systemEnvironment();
            environment.insert("REDISCLI_AUTH", profile.redis.sentinelPassword);
            process.setProcessEnvironment(environment);
            process.start(cli, QStringList{"-p", QString::number(port)} + args);
            if (!process.waitForFinished(2000) || process.exitCode() != 0) return {};
            return QString::fromUtf8(process.readAllStandardOutput()).trimmed();
        };
        const auto current = control({"SENTINEL", "get-master-addr-by-name", profile.redis.sentinelMaster});
        QVERIFY(current.startsWith("127.0.0.1\n"));
        QCOMPARE(control({"SENTINEL", "FAILOVER", profile.redis.sentinelMaster}), QString("OK"));
        QTRY_VERIFY_WITH_TIMEOUT(control({"SENTINEL", "get-master-addr-by-name", profile.redis.sentinelMaster}) != current, 25000);
        const auto found = control({"SENTINEL", "get-master-addr-by-name", profile.redis.sentinelMaster});
        QVERIFY(found.startsWith("127.0.0.1\n"));
        auto promoted = connectDatabase(profile);
        QCOMPARE(promoted->execute("GET p123:failover", {}, token).rows.first().last().toString(), QString("original"));
        const auto changed = promoted->execute("SET p123:failover promoted", {}, token);
        QVERIFY2(changed.error.isEmpty(), qPrintable(changed.error));
        auto oldNode = profile;
        oldNode.redis = {};
        oldNode.port = current.section('\n', 1, 1).toInt();
        const auto oldRole = [&] {
            try {
                auto oldPrimary = connectDatabase(oldNode);
                const auto result = oldPrimary->execute("ROLE", {}, token);
                return result.rows.isEmpty() ? QString{} : result.rows.first().last().toString();
            } catch (const std::exception &) {
                return QString{};
            }
        };
        QTRY_COMPARE_WITH_TIMEOUT(oldRole(), QString("slave"), 20000);
        const auto reused = db->execute("SET p123:failover reused-session", {}, token);
        QVERIFY2(reused.error.isEmpty(), qPrintable(reused.error));
        QCOMPARE(promoted->execute("GET p123:failover", {}, token).rows.first().last().toString(),
                 QString("reused-session"));
    }

    void redisP0OwnedBrowserAndTls() {
        const int port = qEnvironmentVariableIntValue("NAVIDOG_TEST_REDIS_P0_PORT");
        if (!port || !availableDrivers().contains(DatabaseKind::Redis)) QSKIP("需要临时 Redis P0 测试实例");
        ConnectionProfile profile;
        profile.id = "redis-p0-owned";
        profile.driver = DatabaseKind::Redis;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = "2";
        profile.tls = false;
        profile.credentialSource = CredentialSource::Passwordless;
        auto database = connectDatabase(profile);
        const auto token = cancellation();
        const auto write = [&](const QString &command) {
            const auto result = database->execute(command, {}, token);
            if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
        };
        for (int index = 0; index < 140; ++index) {
            write(QString("SET p0:match:%1 v").arg(index));
            write(QString("SET p0:ignore:%1 v").arg(index));
        }
        write("SET p0:string value");
        write("PEXPIRE p0:string 60000");
        write("HSET p0:hash f v");
        write("RPUSH p0:list first second");
        write("SADD p0:set one two");
        write("ZADD p0:zset 2 second 1 first");
        write("DEL p0:stream");
        write("XADD p0:stream * message hello");
        write("XGROUP CREATE p0:stream workers 0");
        const QList<QPair<QByteArray, QStringList>> expected{
            {"string", {"值"}}, {"hash", {"字段", "值"}}, {"list", {"索引", "值"}},
            {"set", {"成员"}}, {"zset", {"成员", "Score"}}, {"stream", {"消息 ID", "字段与值"}}
        };
        for (const auto &item : expected) {
            const auto result = database->redisPreview("p0:" + item.first, {}, token);
            QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
            QCOMPARE(result.redisType, QString::fromLatin1(item.first));
            QCOMPARE(result.columns, item.second);
            QVERIFY(!result.rows.isEmpty());
            if (item.first == "string") {
                QVERIFY(result.redisTtlMs && *result.redisTtlMs > 0);
                QCOMPARE(result.rows.first().first().toString(), QString("value"));
            }
        }

        QueryLimits tiny;
        tiny.maxRows = 1;
        auto first = database->redisPreview("p0:list", tiny, token);
        QCOMPARE(first.rows.first().last().toString(), QString("first"));
        RedisValuePage valuePage;
        valuePage.cursor = first.redisNextCursor;
        QCOMPARE(database->redisPreview("p0:list", tiny, token, valuePage).rows.first().last().toString(), QString("second"));
        valuePage = {};
        valuePage.minimumScore = "1.5";
        QCOMPARE(database->redisPreview("p0:zset", {}, token, valuePage).rows.first().first().toString(), QString("second"));
        valuePage = {};
        valuePage.streamGroups = true;
        QCOMPARE(database->redisPreview("p0:stream", {}, token, valuePage).rows.first().first().toString(), QString("workers"));
        tiny.maxCellBytes = 2;
        first = database->redisPreview("p0:string", tiny, token);
        QCOMPARE(first.rows.first().first().toString(), QString("va"));
        valuePage = {};
        valuePage.cursor = first.redisNextCursor;
        QCOMPARE(database->redisPreview("p0:string", tiny, token, valuePage).rows.first().first().toString(), QString("lu"));

        RedisScanRequest request{"0", "p0:match:*"};
        QSet<QByteArray> seen;
        int pages = 0;
        do {
            const auto result = database->redisScan(request, {}, token);
            QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
            QVERIFY(!result.redisNextCursor.isEmpty());
            for (const auto &row : result.rows) {
                const auto key = row.first().toByteArray();
                QVERIFY(key.startsWith("p0:match:"));
                seen.insert(key);
            }
            request.cursor = result.redisNextCursor;
            ++pages;
        } while (request.cursor != "0" && pages < 100);
        QCOMPARE(request.cursor, QByteArray("0"));
        QVERIFY(pages > 1);
        QCOMPARE(seen.size(), 140);
        auto stopped = cancellation();
        stopped->store(true);
        QVERIFY(database->redisScan(request, {}, stopped).cancelled);
        QVERIFY(!database->execute("KEYS p0:*", {}, token).error.isEmpty());
        QVERIFY(!database->execute("FLUSHDB", {}, token).error.isEmpty());

        profile.readOnly = true;
        auto readOnly = connectDatabase(profile);
        QVERIFY(readOnly->execute("GET p0:string", {}, token).error.isEmpty());
        QVERIFY(!readOnly->execute("DEL p0:string", {}, token).error.isEmpty());
        QVERIFY(!readOnly->execute("XREADGROUP GROUP group consumer STREAMS p0:stream >", {}, token).error.isEmpty());
        QVERIFY(!readOnly->execute("CLIENT KILL TYPE normal", {}, token).error.isEmpty());
        QVERIFY(!readOnly->execute("CONFIG SET timeout 0", {}, token).error.isEmpty());
        QCOMPARE(readOnly->execute("GET p0:string", {}, token).rows.first().last().toString(), QString("value"));

        const auto user = "p0-fixture-" + QUuid::createUuid().toString(QUuid::Id128);
        const auto password = QUuid::createUuid().toString(QUuid::Id128);
        write("ACL SETUSER " + user + " on >" + password + " ~p0:* +get +select +info");
        const auto cleanup = qScopeGuard([&] {
            try { write("ACL DELUSER " + user); } catch (const std::exception &) {}
        });
        auto acl = profile;
        acl.user = user;
        acl.password = password;
        acl.credentialSource = CredentialSource::Prompt;
        auto authenticated = connectDatabase(acl);
        QCOMPARE(authenticated->execute("GET p0:string", {}, token).rows.first().last().toString(), QString("value"));
        acl.password += "-incorrect";
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, connectDatabase(acl));

        const auto tlsPort = qEnvironmentVariableIntValue("NAVIDOG_TEST_REDIS_P0_TLS_PORT");
        if (!tlsPort) return;
        profile.port = tlsPort;
        profile.tls = true;
        profile.ssl.caFile = qEnvironmentVariable("NAVIDOG_TEST_REDIS_P0_CA");
        profile.ssl.serverName = "localhost";
        auto secure = connectDatabase(profile);
        QCOMPARE(secure->execute("PING", {}, token).rows.first().last().toString(), QString("PONG"));
        profile.ssl.serverName = "wrong-name.test";
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, connectDatabase(profile));
        profile.ssl.serverName = "localhost";
        profile.ssl.caFile.clear();
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, connectDatabase(profile));
    }

    void valkeyOwnedAcl() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_VALKEY_PORT");
        if (!port || !availableDrivers().contains(DatabaseKind::Valkey)) QSKIP("需要自建 Valkey ACL 测试实例");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Valkey;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = "viewer";
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_VALKEY_PASSWORD");
        profile.tls = false;
        const auto cancel = cancellation();
        auto db = connectDatabase(profile);
        QVERIFY(!db->serverVersion().isEmpty());
        CatalogNode root;
        root.kind = "connection";
        const auto folders = loadCatalog(*db, profile, root, cancel);
        QCOMPARE(folders.nodes.size(), 1);
        const auto keys = loadCatalog(*db, profile, folders.nodes.first(), cancel);
        QVERIFY(!keys.nodes.isEmpty());
        const auto data = db->redisPreview("navidog:owned", {}, cancel);
        QVERIFY2(data.error.isEmpty(), qPrintable(data.error));
        QVERIFY(!data.rows.isEmpty());
        QCOMPARE(data.rows.first().last().toString(), QString("fixture"));
        const auto ttl = db->execute("TTL navidog:owned", {}, cancel);
        QVERIFY(ttl.error.isEmpty() && !ttl.rows.isEmpty());
        QVERIFY(ttl.rows.first().last().toLongLong() > 0);
        QVERIFY(!db->execute("SET navidog:owned changed", {}, cancel).error.isEmpty());
        profile.password += "wrong";
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, connectDatabase(profile));
    }

    void openSearchOwnedCatalogAndPaging() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_OPENSEARCH_PORT");
        if (!port) QSKIP("需要自建 OpenSearch 测试实例");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::OpenSearch;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.tls = false;
        auto db = connectDatabase(profile);
        const auto cancel = cancellation();
        CatalogNode root;
        root.kind = "connection";
        const auto folders = loadCatalog(*db, profile, root, cancel);
        QCOMPARE(folders.nodes.size(), 3);
        const auto indexes = loadCatalog(*db, profile, folders.nodes.at(1), cancel);
        QVERIFY2(indexes.error.isEmpty(), qPrintable(indexes.error));
        const auto owned = std::find_if(indexes.nodes.cbegin(), indexes.nodes.cend(),
                                        [](const auto &node) { return node.name == "owned"; });
        QVERIFY(owned != indexes.nodes.cend());
        const auto aliases = loadCatalog(*db, profile, folders.nodes.at(2), cancel);
        QVERIFY2(aliases.error.isEmpty() && aliases.nodes.size() == 1, qPrintable(aliases.error));
        QCOMPARE(aliases.nodes.first().name, QString("owned-alias"));
        const auto mapping = db->execute(definitionSql(profile, *owned), {}, cancel);
        QVERIFY2(mapping.error.isEmpty() && !mapping.rows.isEmpty(), qPrintable(mapping.error));
        QVERIFY(mapping.rows.first().last().toString().contains("rank"));
        QueryLimits limits;
        limits.maxRows = 1;
        const auto first = db->execute(R"({"operation":"search","index":"owned","body":{"sort":["rank"]}})", limits, cancel);
        QVERIFY2(first.error.isEmpty() && first.rows.size() == 1 && first.truncated, qPrintable(first.error));
        QCOMPARE(first.rows.first().first().toString(), QString("one"));
        const auto next = db->execute(R"({"operation":"search","index":"owned","body":{"sort":["rank"],"search_after":[1]}})", limits, cancel);
        QVERIFY2(next.error.isEmpty() && next.rows.size() == 1, qPrintable(next.error));
        QCOMPARE(next.rows.first().first().toString(), QString("two"));
        QVERIFY(!db->execute(R"({"operation":"search","index":"*"})", {}, cancel).error.isEmpty());
    }

    void natsOwnedPreviewKeepsConsumerPosition() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_NATS_PORT");
        if (!port || !availableDrivers().contains(DatabaseKind::Nats)) QSKIP("需要自建 NATS JetStream 测试实例");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Nats;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.tls = false;
        const auto cancel = cancellation();
        auto db = connectDatabase(profile);
        CatalogNode root;
        root.kind = "connection";
        const auto folders = loadCatalog(*db, profile, root, cancel);
        QCOMPARE(folders.nodes.size(), 2);
        const auto streams = loadCatalog(*db, profile, folders.nodes.first(), cancel);
        QVERIFY2(streams.error.isEmpty() && streams.nodes.size() == 1, qPrintable(streams.error));
        QCOMPARE(streams.nodes.first().name, QString("OWNED"));
        const auto command = previewSql(profile, streams.nodes.first());
        const auto before = db->execute(command, {}, cancel);
        QVERIFY2(before.error.isEmpty() && before.rows.size() == 1, qPrintable(before.error));
        QCOMPARE(before.rows.first().first().toString(), QString("viewer"));
        const auto result = db->execute(R"({"operation":"preview","stream":"OWNED","sequence":"1"})", {}, cancel);
        QVERIFY2(result.error.isEmpty() && result.rows.size() == 1, qPrintable(result.error));
        QCOMPARE(result.rows.first().last().toByteArray(), QByteArray("fixture"));
        QCOMPARE(db->execute(command, {}, cancel).rows, before.rows);
        QVERIFY(!db->execute(R"({"operation":"purge","stream":"OWNED"})", {}, cancel).error.isEmpty());
    }

    void couchbaseOwnedDocuments() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_COUCHBASE_PORT");
        if (!port) QSKIP("需要自建 Couchbase Query Service");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Couchbase;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.tls = false;
        profile.user = "navidog";
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_COUCHBASE_PASSWORD");
        const auto cancel = cancellation();
        auto db = connectDatabase(profile);
        CatalogNode root;
        root.kind = "connection";
        const auto folder = loadCatalog(*db, profile, root, cancel);
        QCOMPARE(folder.nodes.size(), 2);
        const auto buckets = loadCatalog(*db, profile, folder.nodes.at(1), cancel);
        QVERIFY2(buckets.error.isEmpty() && buckets.nodes.size() == 1, qPrintable(buckets.error));
        const auto scopes = loadCatalog(*db, profile, buckets.nodes.first(), cancel);
        QVERIFY2(scopes.error.isEmpty(), qPrintable(scopes.error));
        const auto owned = std::find_if(scopes.nodes.cbegin(), scopes.nodes.cend(),
                                        [](const auto &node) { return node.name == "owned"; });
        QVERIFY(owned != scopes.nodes.cend());
        const auto collections = loadCatalog(*db, profile, *owned, cancel);
        QVERIFY2(collections.error.isEmpty() && collections.nodes.size() == 1, qPrintable(collections.error));
        const auto result = db->execute(previewSql(profile, collections.nodes.first()), {}, cancel);
        QVERIFY2(result.error.isEmpty() && result.rows.size() == 1, qPrintable(result.error));
        QCOMPARE(result.rows.first().first().toString(), QString("one"));
        QVERIFY(result.rows.first().last().toString().contains("fixture"));
        QVERIFY(!db->execute(R"({"operation":"delete","bucket":"fixture"})", {}, cancel).error.isEmpty());
        profile.password += "wrong";
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, connectDatabase(profile));
    }

    void additionalHttpBrowsersUseBoundedReadPaths();

    void timescaleOwnedHypertable() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_TIMESCALE_PORT");
        if (!port || !availableDrivers().contains(DatabaseKind::TimescaleDb)) QSKIP("需要自建 TimescaleDB 实例");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::TimescaleDb;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = "navidog";
        profile.user = "postgres";
        profile.tls = false;
        auto db = connectDatabase(profile);
        QVERIFY(!db->serverVersion().isEmpty());
        const auto cancel = cancellation();
        CatalogNode root;
        root.kind = "connection";
        const auto databases = loadCatalog(*db, profile, root, cancel);
        QCOMPARE(databases.nodes.size(), 1);
        QCOMPARE(databases.nodes.first().name, QString("navidog"));
        CatalogNode schema;
        schema.kind = "schema";
        schema.database = "navidog";
        schema.schema = "public";
        const auto folders = loadCatalog(*db, profile, schema, cancel);
        const auto types = std::find_if(folders.nodes.cbegin(), folders.nodes.cend(),
                                        [](const auto &node) { return node.kind == "timescaleHypertables"; });
        QVERIFY(types != folders.nodes.cend());
        const auto listed = loadCatalog(*db, profile, *types, cancel);
        QVERIFY2(listed.error.isEmpty() && listed.nodes.size() == 1, qPrintable(listed.error));
        QCOMPARE(listed.nodes.first().name, QString("owned"));
        const auto data = db->execute(previewSql(profile, listed.nodes.first()), {}, cancel);
        QVERIFY2(data.error.isEmpty() && data.rows.size() == 1, qPrintable(data.error));
        QCOMPARE(data.rows.first().last().toInt(), 7);
    }

    void documentDbOwnedCompatibleWireReadOnly() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_DOCUMENTDB_COMPAT_PORT");
        if (!port || !availableDrivers().contains(DatabaseKind::DocumentDb)) QSKIP("需要自建 MongoDB 兼容路径测试实例");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::DocumentDb;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = "owned";
        profile.tls = false;
        auto db = connectDatabase(profile);
        const auto cancel = cancellation();
        CatalogNode root;
        root.kind = "connection";
        const auto databases = loadCatalog(*db, profile, root, cancel);
        const auto database = std::find_if(databases.nodes.cbegin(), databases.nodes.cend(),
                                           [](const auto &node) { return node.name == "owned"; });
        QVERIFY(database != databases.nodes.cend());
        const auto collections = loadCatalog(*db, profile, *database, cancel);
        QVERIFY2(collections.error.isEmpty() && collections.nodes.size() == 1, qPrintable(collections.error));
        const auto data = db->execute(previewSql(profile,collections.nodes.first()), {}, cancel);
        QVERIFY2(data.error.isEmpty() && data.rows.size() == 1, qPrintable(data.error));
        QVERIFY(data.rows.first().first().toString().contains("fixture"));
        QVERIFY(!db->execute(R"({"delete":"docs","deletes":[{"q":{},"limit":0}]})", {}, cancel).error.isEmpty());
    }

    void scyllaOwnedCql() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_SCYLLA_PORT");
        if (!port || !availableDrivers().contains(DatabaseKind::ScyllaDb)) QSKIP("需要自建 ScyllaDB 实例");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::ScyllaDb;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = "owned";
        profile.tls = false;
        auto db = connectDatabase(profile);
        const auto cancel = cancellation();
        const auto table = db->execute("SELECT value FROM owned.events WHERE id=1 LIMIT 1", {}, cancel);
        QVERIFY2(table.error.isEmpty() && table.rows.size() == 1, qPrintable(table.error));
        QCOMPARE(table.rows.first().first().toString(), QString("fixture"));
        QVERIFY(!db->serverVersion().isEmpty());
        QCOMPARE(databaseKindFromKey("scylladb"), DatabaseKind::ScyllaDb);
    }

    void sshTwoJumpRoute() {
        const int port = qEnvironmentVariableIntValue("NAVIDOG_TEST_STANDALONE_SSH_PORT");
        const auto secondKey = qEnvironmentVariable("NAVIDOG_TEST_SSH_SECOND_KEY");
        const auto targetKey = qEnvironmentVariable("NAVIDOG_TEST_SSH_TARGET_KEY");
        if (!port || secondKey.isEmpty() || targetKey.isEmpty() || !sshAvailable())
            QSKIP("需要隔离的两级 OpenSSH 跳板环境");
        SshConnectionOptions first;
        first.enabled = true;
        first.host = "127.0.0.1";
        first.port = port;
        first.user = "navidog";
        first.hostKey = qEnvironmentVariable("NAVIDOG_TEST_STANDALONE_SSH_HOST_KEY");
        first.authentication = SshAuthentication::PublicKey;
        first.keyFile = qEnvironmentVariable("NAVIDOG_TEST_STANDALONE_SSH_PRIVATE_KEY");
        auto second = first;
        second.host = "second";
        second.port = 2222;
        second.hostKey = secondKey;
        second.authentication = SshAuthentication::Password;
        second.password = qEnvironmentVariable("NAVIDOG_TEST_STANDALONE_SSH_PASSWORD");
        ConnectionProfile target;
        target.driver = DatabaseKind::Ssh;
        target.ssh = second;
        target.ssh.host = "target";
        target.ssh.hostKey = targetKey;
        target.ssh.jumpIds = QStringList{"first", "second"};
        target.sshJumps = {first, second};
        QVector<int> progress;
        const auto session = openSshSession(target, {}, [&](int index) { progress.append(index); });
        QCOMPARE(progress, QVector<int>({0, 1, 2}));
        QCOMPARE(session->list(".").path, QString("/home/navidog"));
        target.sshJumps[1].hostKey = "ssh-ed25519 invalid";
        try {
            openSshSession(target);
            QFAIL("第二跳的指纹变化必须终止连接");
        } catch (const SshHostKeyError &error) {
            QCOMPARE(error.hop, 1);
            QVERIFY(error.mismatch);
        }
        target.sshJumps[1].hostKey = secondKey;
        target.sshJumps[1].password += "wrong";
        try {
            openSshSession(target);
            QFAIL("第二跳的错误密码必须终止连接");
        } catch (const std::runtime_error &error) {
            QVERIFY(QString::fromUtf8(error.what()).contains("第 2 跳"));
        }
        const auto cancel = cancellation();
        progress.clear();
        target.sshJumps[1].password = second.password;
        try {
            openSshSession(target, cancel, [&](int index) { progress.append(index); if (!index) cancel->store(true); });
            QFAIL("取消必须阻止后续跳板的连接");
        } catch (const std::runtime_error &error) {
            QVERIFY(QString::fromUtf8(error.what()).contains("已取消"));
            QCOMPARE(progress, QVector<int>({0}));
        }
    }

    void sshP1SftpRecoveryAndEdits() {
        const int port = qEnvironmentVariableIntValue("NAVIDOG_TEST_STANDALONE_SSH_PORT");
        if (!port || !sshAvailable()) QSKIP("需要临时 OpenSSH 服务器");
        ConnectionProfile profile;
        profile.id = "ssh-p1-files";
        profile.driver = DatabaseKind::Ssh;
        profile.ssh.enabled = true;
        profile.ssh.host = "127.0.0.1";
        profile.ssh.port = port;
        profile.ssh.user = "navidog";
        profile.ssh.password = qEnvironmentVariable("NAVIDOG_TEST_STANDALONE_SSH_PASSWORD");
        profile.ssh.hostKey = qEnvironmentVariable("NAVIDOG_TEST_STANDALONE_SSH_HOST_KEY");
        QTemporaryDir local;
        QVERIFY(local.isValid());
        auto session = openSshSession(profile);
        const auto directory = session->list(".").path + "/p1-" + QUuid::createUuid().toString(QUuid::Id128);
        session->mkdir(directory);
        const auto cleanup = qScopeGuard([&] {
            try {
                for (const auto &entry : session->list(directory).entries)
                    session->remove(directory + '/' + entry.name, entry.directory);
                session->remove(directory, true);
            } catch (const std::exception &) {}
        });

        const auto original = directory + "/edit.txt";
        const auto copy = directory + "/edit-copy.txt";
        QVERIFY(!session->saveFile(original, "one\n", std::nullopt));
        auto before = session->readFile(original);
        QCOMPARE(before.content, QByteArray("one\n"));
        QCOMPARE(before.permissions, 0600);
        session->setPermissions(original, before.permissions, 0640);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, session->setPermissions(original, 0600, 0777));
        before = session->readFile(original);
        QCOMPARE(before.permissions, 0640);
        navidog::SftpFileSnapshot saved;
        QVERIFY(!session->saveFile(original, "two\n", before, &saved));
        QCOMPARE(saved.permissions, 0640);
        const auto conflict = session->saveFile(original, "mine\n", before);
        QVERIFY(conflict.has_value());
        QCOMPARE(conflict->content, QByteArray("two\n"));
        QCOMPARE(session->readFile(original).content, QByteArray("two\n"));
        QVERIFY(!session->saveFile(copy, "mine\n", std::nullopt));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, session->saveFile(copy, "replace\n", std::nullopt));

        const auto uploaded = directory + "/resume.bin";
        const auto input = local.filePath("upload.bin");
        const auto output = local.filePath("download.bin");
        const auto checkpoints = local.filePath("checkpoints");
        QByteArray content(4 * 1024 * 1024 + 17, Qt::Uninitialized);
        for (int i = 0; i < content.size(); ++i) content[i] = char(i ^ (i >> 12));
        QFile file(input);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(content), qint64(content.size()));
        file.close();
        for (const bool upload : {true, false}) {
            const auto path = upload ? input : output;
            auto cancel = cancellation();
            QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                session->transferFile(upload, path, uploaded, false, checkpoints, false, cancel, [&](qint64 offset) {
                    if (offset >= 262144) cancel->store(true);
                }));
            if (upload) {
                const auto entries = session->list(directory).entries;
                QVERIFY(std::none_of(entries.cbegin(), entries.cend(), [](const auto &entry) { return entry.name == "resume.bin"; }));
            } else {
                QVERIFY(!QFileInfo::exists(output));
            }
            session.reset();
            session = openSshSession(profile);
            qint64 resumed = -1;
            session->transferFile(upload, path, uploaded, false, checkpoints, false, {}, [&](qint64 offset) {
                if (resumed < 0) resumed = offset;
            });
            QVERIFY(resumed >= 262144 && resumed < content.size());
        }
        QFile result(output);
        QVERIFY(result.open(QIODevice::ReadOnly));
        QCOMPARE(QCryptographicHash::hash(result.readAll(), QCryptographicHash::Sha256),
                 QCryptographicHash::hash(content, QCryptographicHash::Sha256));
        QVERIFY(QDir(checkpoints).entryList(QDir::Files).isEmpty());

        const auto replacement = directory + "/changed.bin";
        auto cancel = cancellation();
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
            session->transferFile(true, input, replacement, false, checkpoints, false, cancel, [&](qint64 n) {
                if (n > 0) cancel->store(true);
            }));
        QVERIFY(file.open(QIODevice::Append));
        QCOMPARE(file.write("changed"), qint64(7));
        file.close();
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
            session->transferFile(true, input, replacement, false, checkpoints, false, {}, {}));
        session->transferFile(true, input, replacement, false, checkpoints, true, {}, {});
        QVERIFY(QDir(checkpoints).entryList(QDir::Files).isEmpty());
    }

    void sshP1DeployOwnedKey() {
        if (!qEnvironmentVariableIntValue("NAVIDOG_TEST_SSH_DEPLOY_OWNED"))
            QSKIP("仅对本次测试创建的 OpenSSH 账号部署公钥");
        const int port = qEnvironmentVariableIntValue("NAVIDOG_TEST_STANDALONE_SSH_PORT");
        const auto keygen = QStandardPaths::findExecutable("ssh-keygen");
        if (!port || !sshAvailable() || keygen.isEmpty()) QSKIP("需要隔离 OpenSSH 和 ssh-keygen");
        QTemporaryDir local;
        const auto path = local.filePath("identity");
        QVERIFY(local.isValid());
        QCOMPARE(QProcess::execute(keygen, {"-q", "-t", "ed25519", "-f", path, "-N", ""}), 0);
        QFile publicKey(path + ".pub");
        QVERIFY(publicKey.open(QIODevice::ReadOnly));
        const auto key = publicKey.readAll();
        QVERIFY(sshPublicKeyFingerprint(key).startsWith("SHA256:"));
        QVERIFY(sshPublicKeyFingerprint(key + "ssh-ed25519 invalid").isEmpty());
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Ssh;
        profile.ssh.enabled = true;
        profile.ssh.host = "127.0.0.1";
        profile.ssh.port = port;
        profile.ssh.user = "navidog";
        profile.ssh.password = qEnvironmentVariable("NAVIDOG_TEST_STANDALONE_SSH_PASSWORD");
        profile.ssh.hostKey = qEnvironmentVariable("NAVIDOG_TEST_STANDALONE_SSH_HOST_KEY");
        auto session = openSshSession(profile);
        const auto authorized = session->list(".").path + "/.ssh/authorized_keys";
        const auto before = session->readFile(authorized);
        QVERIFY(session->authorizePublicKey(key));
        const auto cleanup = qScopeGuard([&] {
            try { session->saveFile(authorized, before.content, session->readFile(authorized)); }
            catch (const std::exception &) {}
        });
        QVERIFY(!session->authorizePublicKey(key));
        profile.ssh.authentication = SshAuthentication::PublicKey;
        profile.ssh.password.clear();
        profile.ssh.keyFile = path;
        QVERIFY(openSshSession(profile)->serverBanner().contains("OpenSSH"));
    }

    void sshStandaloneOwnedServer() {
        const int port = qEnvironmentVariableIntValue("NAVIDOG_TEST_STANDALONE_SSH_PORT");
        if (!port || !sshAvailable()) QSKIP("需要临时 OpenSSH 服务器");
        QTemporaryDir local;
        QVERIFY(local.isValid());
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Ssh;
        profile.ssh.enabled = true;
        profile.ssh.host = "127.0.0.1";
        profile.ssh.port = port;
        profile.ssh.user = "navidog";
        profile.ssh.password = qEnvironmentVariable("NAVIDOG_TEST_STANDALONE_SSH_PASSWORD");
        profile.ssh.knownHostsFile = local.filePath("empty-known_hosts");
        QVERIFY_THROWS_EXCEPTION(SshHostKeyError, openSshSession(profile));
        profile.ssh.hostKey = "ssh-ed25519 invalid";
        try {
            openSshSession(profile);
            QFAIL("Changed host key was accepted");
        } catch (const SshHostKeyError &error) {
            QVERIFY(error.mismatch);
            QVERIFY(error.fingerprint.startsWith("SHA256:"));
        }
        profile.ssh.hostKey = qEnvironmentVariable("NAVIDOG_TEST_STANDALONE_SSH_HOST_KEY");
        auto session = openSshSession(profile);
        QVERIFY(session->serverBanner().contains("OpenSSH"));
        auto shell = openSshSession(profile);
        shell->openShell(80, 26);
        shell->resizeShell(100, 30);
        shell->sendShell("printf 'shell-%s\\n' 'verified'\rexit 7\r");
        QByteArray received;
        bool finished = false;
        QElapsedTimer timeout;
        timeout.start();
        while (!finished && timeout.elapsed() < 5000) {
            const auto output = shell->pollShell();
            received += output.bytes;
            finished = output.finished;
            if (finished) QCOMPARE(output.exitStatus, 7);
            else QTest::qWait(20);
        }
        QVERIFY2(finished, received.constData());
        QVERIFY(received.contains("shell-verified"));

        auto startup = openSshSession(profile);
        startup->openShell(80, 26, "cd /tmp\nprintf '%s\\n' 'startup-ran'");
        received.clear();
        timeout.restart();
        while (!received.contains("startup-ran") && timeout.elapsed() < 5000) {
            received += startup->pollShell().bytes;
            QTest::qWait(20);
        }
        QVERIFY2(received.contains("startup-ran"), received.constData());
        startup->sendShell(QStringLiteral("pwd\rprintf '%s\\n' '中文输入'\rexit 0\r").toUtf8());
        finished = false;
        timeout.restart();
        while (!finished && timeout.elapsed() < 5000) {
            const auto result = startup->pollShell();
            received += result.bytes;
            finished = result.finished;
            if (!finished) QTest::qWait(20);
        }
        QVERIFY2(finished, received.constData());
        QVERIFY(received.contains("\r\n/tmp\r\n"));
        QVERIFY(received.contains(QStringLiteral("\r\n中文输入\r\n").toUtf8()));

        const auto home = session->list(".");
        const auto directory = home.path + "/navidog-" + QUuid::createUuid().toString(QUuid::Id128);
        session->mkdir(directory);
        const auto cleanup = qScopeGuard([&] {
            try {
                for (const auto &entry : session->list(directory).entries)
                    session->remove(directory + '/' + entry.name, entry.directory);
                session->remove(directory, true);
            } catch (const std::exception &) {
                // The fixture container is disposable if its connection has already dropped.
            }
        });
        const auto original = directory + "/remote.bin";
        const auto renamed = directory + "/renamed.bin";
        const auto source = local.filePath("upload.bin");
        const auto output = local.filePath("download.bin");
        const auto content = QByteArray(100000, '\0') + QByteArray::fromHex("00ff7f");
        {
            QFile file(source);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write(content), qint64(content.size()));
        }
        const auto cancelled = cancellation();
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
            session->upload(source, original, cancelled, [&](qint64){ cancelled->store(true); }));
        QVERIFY(session->list(directory).entries.isEmpty());

        const auto token = cancellation();
        session->upload(source, original, token);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, session->upload(source, original, token));
        session->rename(original, renamed);
        QCOMPARE(session->list(directory).entries.first().name, QString("renamed.bin"));
        session->download(renamed, output, token);
        QFile downloaded(output);
        QVERIFY(downloaded.open(QIODevice::ReadOnly));
        QCOMPARE(downloaded.readAll(), content);
        session->remove(renamed, false);
        QVERIFY(session->list(directory).entries.isEmpty());

        profile.host = "127.0.0.1";
        const auto remotePort = qEnvironmentVariableIntValue("NAVIDOG_TEST_STANDALONE_SSH_REMOTE_PORT");
        profile.port = remotePort ? remotePort : port;
        auto tunnel = openSshTunnel(profile);
        QVERIFY(tunnel->active());
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, openSshTunnel(profile, tunnel->port()));
        QTcpSocket forwarded;
        forwarded.connectToHost("127.0.0.1", static_cast<quint16>(tunnel->port()));
        QVERIFY(forwarded.waitForConnected(3000));
        QVERIFY(forwarded.bytesAvailable() > 0 || forwarded.waitForReadyRead(3000));
        QVERIFY(forwarded.readAll().startsWith("SSH-2.0-OpenSSH"));

        profile.ssh.password += "incorrect";
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, openSshSession(profile));
        profile.ssh.authentication = SshAuthentication::PublicKey;
        profile.ssh.keyFile = qEnvironmentVariable("NAVIDOG_TEST_STANDALONE_SSH_PRIVATE_KEY");
        profile.ssh.passphrase = qEnvironmentVariable("NAVIDOG_TEST_STANDALONE_SSH_KEY_PASSPHRASE");
        QVERIFY(openSshSession(profile)->serverBanner().contains("OpenSSH"));
        if (!qEnvironmentVariableIsEmpty("SSH_AUTH_SOCK")) {
            profile.ssh.authentication = SshAuthentication::Agent;
            QVERIFY(openSshSession(profile)->serverBanner().contains("OpenSSH"));
        }
    }

    void sqliteSshOwnedWorker() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_SQLITE_SSH_PORT");
        if (!port || !sshAvailable()) QSKIP("需要临时 SSH 服务器及 SQLite Worker");
        ConnectionProfile profile;
        profile.driver=DatabaseKind::SQLite;
        profile.database=qEnvironmentVariable("NAVIDOG_TEST_SQLITE_SSH_PATH");
        profile.ssh.enabled=true;
        profile.ssh.host="127.0.0.1";
        profile.ssh.port=port;
        profile.ssh.user="owned";
        profile.ssh.password=qEnvironmentVariable("NAVIDOG_TEST_SQLITE_SSH_PASSWORD");
        profile.ssh.knownHostsFile=profile.database+".known_hosts";
        profile.tls=false;
        const auto token=cancellation();
        QVERIFY_THROWS_EXCEPTION(SshHostKeyError,connectDatabase(profile));
        profile.ssh.hostKey=qEnvironmentVariable("NAVIDOG_TEST_SQLITE_SSH_HOST_KEY");
        try {
            const auto db=connectDatabase(profile);
            QVERIFY(!db->serverVersion().isEmpty());
            const auto check=[&](Database &handle,const QString &sql) {
                const auto result=handle.execute(sql,{},token);
                if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
                return result;
            };
            QCOMPARE(db->tables(),QStringList{"owned"});
            const auto updated=db->executeBound("INSERT INTO owned VALUES(?,?)",
                {2,QByteArray::fromHex("00ff")},{},token);
            QVERIFY2(updated.error.isEmpty(),qPrintable(updated.error));
            QCOMPARE(updated.affectedRows,1);
            const auto data=check(*db,"SELECT id,payload FROM owned ORDER BY id");
            QCOMPARE(data.rows.size(),2);
            QCOMPARE(data.rows.last().value(1).toByteArray(),QByteArray::fromHex("00ff"));
            check(*db,"BEGIN IMMEDIATE");
            QCOMPARE(db->transactionState(),TransactionState::Active);
            check(*db,"INSERT INTO owned VALUES(3,X'aa')");
            const auto second=connectDatabase(profile);
            const auto locked=second->execute("INSERT INTO owned VALUES(4,X'bb')",{},token);
            QVERIFY2(locked.error.contains("locked",Qt::CaseInsensitive),qPrintable(locked.error));
            check(*db,"ROLLBACK");
            QCOMPARE(db->transactionState(),TransactionState::Idle);
            QCOMPARE(check(*second,"SELECT count(*) FROM owned").rows.value(0).value(0).toInt(),2);
            auto readOnly=profile;
            readOnly.readOnly=true;
            const auto viewer=connectDatabase(readOnly);
            const auto readOnlyError=viewer->execute("DELETE FROM owned",{},token);
            QVERIFY2(readOnlyError.error.contains("readonly",Qt::CaseInsensitive),qPrintable(readOnlyError.error));
            QVERIFY(!viewer->execute("ATTACH DATABASE ':memory:' AS extra",{},token).error.isEmpty());
            auto outside=profile;
            outside.database=qEnvironmentVariable("NAVIDOG_TEST_SQLITE_SSH_OUTSIDE");
            QVERIFY_THROWS_EXCEPTION(std::runtime_error,connectDatabase(outside));
            auto unavailable=profile;
            unavailable.database+=".missing";
            QVERIFY_THROWS_EXCEPTION(std::runtime_error,connectDatabase(unavailable));

            const auto stop=cancellation();
            auto interrupt=std::async(std::launch::async,[stop] {
                std::this_thread::sleep_for(std::chrono::milliseconds(150));
                stop->store(true);
            });
            const auto cancelled=db->execute("WITH RECURSIVE n(i) AS (VALUES(1) UNION ALL "
                "SELECT i+1 FROM n WHERE i<1000000000) SELECT sum(i) FROM n",{},stop);
            interrupt.get();
            QVERIFY2(cancelled.cancelled,qPrintable(cancelled.error));
            QVERIFY(db->healthy());
            QCOMPARE(check(*db,"SELECT 42").rows.value(0).value(0).toInt(),42);

            check(*db,"BEGIN IMMEDIATE");
            check(*db,"INSERT INTO owned VALUES(5,X'cc')");
            QVERIFY_THROWS_EXCEPTION(std::runtime_error,db->execute("SELECT 42 /* disconnect owned SSH fixture */",{},token));
            QVERIFY(!db->healthy());
            auto recovered=connectDatabase(profile);
            const auto rolledBack=check(*recovered,"SELECT count(*) FROM owned WHERE id=5");
            QCOMPARE(rolledBack.rows.value(0).value(0).toInt(),0);
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void iotDbOwnedModels_data() {
        QTest::addColumn<bool>("tableModel");
        QTest::newRow("tree") << false;
        QTest::newRow("table") << true;
    }

    void iotDbOwnedModels() {
        QFETCH(bool, tableModel);
        const int port = qEnvironmentVariableIntValue("NAVIDOG_TEST_IOTDB_PORT");
        const auto password = qEnvironmentVariable("NAVIDOG_TEST_IOTDB_PASSWORD");
        if (!port || password.isEmpty()) QSKIP("需要 IoTDB 2 自建环回 RPC 服务");
        ConnectionProfile p;
        p.driver = DatabaseKind::IoTDb;
        p.host = "127.0.0.1";
        p.port = port;
        p.user = "root";
        p.password = password;
        p.tls = false;
        p.iotdbTable = tableModel;
        const auto token = cancellation();
        try {
            const auto db = connectDatabase(p);
            QCOMPARE(detectVersion(p.driver,db->serverVersion()),DatabaseVersion::IoTDb2);
            QCOMPARE(db->transactionState(),TransactionState::Unavailable);
            const auto database = QString(tableModel ? "" : "root.") + "navidog_owned_" + QUuid::createUuid().toString(QUuid::Id128).left(12);
            const auto checked = [&](const QString &sql, QueryLimits limits={}) {
                const auto result = db->execute(sql,limits,token);
                if (!result.error.isEmpty()) throw std::runtime_error((sql + ": " + result.error).toStdString());
                return result;
            };
            checked("CREATE DATABASE " + database);
            QScopeGuard cleanup([&] { db->execute((tableModel ? "DROP DATABASE " : "DELETE DATABASE ") + database,{},cancellation()); });
            const auto object = tableModel ? "sensors" : database + ".`north lane`";
            const auto qualified = tableModel ? database + '.' + object : object;
            if (tableModel) {
                checked("USE " + database);
                checked("CREATE TABLE sensors (station STRING TAG, reading INT64 FIELD, raw BLOB FIELD)");
                checked("INSERT INTO sensors (time,station,reading,raw) VALUES (123,'测点',9007199254740993,X'00FF'),(233,'测点',8,X'AA')");
                auto preset = p;
                preset.database = database;
                const auto second = connectDatabase(preset);
                const auto active = second->execute("SHOW TABLES",{},token);
                QVERIFY2(active.error.isEmpty(),qPrintable(active.error));
                QCOMPARE(active.rows.value(0).value(0).toString(),QString("sensors"));
            } else {
                checked("CREATE TIMESERIES " + object + ".reading WITH DATATYPE=INT64, ENCODING=RLE");
                checked("INSERT INTO " + object + " (timestamp,reading) VALUES (123,9007199254740993),(233,8)");
            }
            const auto root = loadCatalog(*db,p,{},token);
            QVERIFY2(root.error.isEmpty(),qPrintable(root.error));
            const auto found = std::find_if(root.nodes.cbegin(),root.nodes.cend(),[&](const auto &node) { return node.database == database; });
            QVERIFY(found != root.nodes.cend());
            const auto folder = loadCatalog(*db,p,*found,token).nodes.first();
            const auto objects = loadCatalog(*db,p,folder,token);
            QVERIFY2(objects.error.isEmpty(),qPrintable(objects.error));
            QCOMPARE(objects.nodes.size(),1);
            const auto node = objects.nodes.first();
            QCOMPARE(node.object,object);
            const auto details = loadCatalog(*db,p,loadCatalog(*db,p,node,token).nodes.first(),token);
            QVERIFY2(details.error.isEmpty(),qPrintable(details.error));
            const auto reading = std::find_if(details.nodes.cbegin(),details.nodes.cend(),[](const auto &entry) { return entry.name.endsWith("reading"); });
            QVERIFY(reading!=details.nodes.cend());
            QVERIFY(reading->detail.contains("INT64"));
            QVERIFY(!checked(definitionSql(p,node)).rows.isEmpty());
            QCOMPARE(checked(previewSql(p,node)).rows.size(),2);
            const auto result = checked("SELECT * FROM " + qualified + " WHERE time >= 100 AND time < 150");
            QCOMPARE(result.rows.size(),1);
            QCOMPARE(result.rows.first().first().toLongLong(),123);
            const auto index = tableModel ? result.columns.indexOf("reading") : result.columns.indexOf(object + ".reading");
            QCOMPARE(result.rows.first().value(index).toLongLong(),9007199254740993LL);
            if (tableModel)
                QCOMPARE(result.rows.first().value(result.columns.indexOf("raw")).toByteArray(),QByteArray::fromHex("00ff"));
            const auto limited = checked("SELECT * FROM " + qualified,{1,8192,128});
            QCOMPARE(limited.rows.size(),1);
            QVERIFY(limited.truncated);
        } catch (const std::exception &error) { QFAIL(error.what()); }
    }

    void cassandraOwnedTlsAndAuthentication() {
        const int port = qEnvironmentVariableIntValue("NAVIDOG_TEST_CASSANDRA_TLS_PORT");
        const auto ca = qEnvironmentVariable("NAVIDOG_TEST_CASSANDRA_CA");
        const auto untrusted = qEnvironmentVariable("NAVIDOG_TEST_CASSANDRA_UNTRUSTED_CA");
        const auto password = qEnvironmentVariable("NAVIDOG_TEST_CASSANDRA_PASSWORD");
        if (!port || ca.isEmpty() || untrusted.isEmpty() || password.isEmpty())
            QSKIP("需要 Cassandra TLS 夹具的 CA 和临时账号");
        ConnectionProfile p;
        p.driver = DatabaseKind::Cassandra;
        p.host = "127.0.0.1";
        p.port = port;
        p.ssl.caFile = ca;
        p.user = "cassandra";
        p.password = password;
        p.tls = true;
        try {
            const auto db = connectDatabase(p);
            QCOMPARE(detectVersion(p.driver,db->serverVersion()),DatabaseVersion::Cassandra4);
            auto wrongPassword = p;
            wrongPassword.password += "-unrecognized";
            QVERIFY_EXCEPTION_THROWN(connectDatabase(wrongPassword),std::runtime_error);
            auto wrongCa = p;
            wrongCa.ssl.caFile = untrusted;
            QVERIFY_EXCEPTION_THROWN(connectDatabase(wrongCa),std::runtime_error);
        } catch (const std::exception &error) { QFAIL(error.what()); }
    }

    void cassandraOwnedFixture() {
        const int port = qEnvironmentVariableIntValue("NAVIDOG_TEST_CASSANDRA_PORT");
        if (!port) QSKIP("需要 C/C++ SDK 和环回 Cassandra 自建实例");
        ConnectionProfile p;
        p.driver = DatabaseKind::Cassandra;
        p.host = "127.0.0.1";
        p.port = port;
        p.tls = false;
        p.cassandraConsistency = "QUORUM";
        const auto token = cancellation();
        try {
            const auto db = connectDatabase(p);
            QCOMPARE(detectVersion(p.driver,db->serverVersion()),DatabaseVersion::Cassandra4);
            QCOMPARE(db->transactionState(),TransactionState::Unavailable);
            const auto schema = "navidog_owned_" + QUuid::createUuid().toString(QUuid::Id128).left(12);
            const auto checked = [&](const QString &cql, const QVector<QVariant> &params = {}, QueryLimits limits={}) {
                try {
                    const auto result = db->executeBound(cql,params,limits,token);
                    if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
                    return result;
                } catch (const std::exception &error) {
                    throw std::runtime_error((cql+": "+error.what()).toStdString());
                }
            };
            checked("CREATE KEYSPACE " + schema + " WITH replication = {'class':'SimpleStrategy','replication_factor':1}");
            QScopeGuard cleanup([&] {
                try { db->execute("DROP KEYSPACE IF EXISTS " + schema,{},cancellation()); }
                catch (...) {}
            });
            applyQuerySchema(*db,p,schema,token);
            checked("CREATE TABLE device_history (device text, seq int, event_time timestamp, payload blob, "
                "amount decimal, big varint, tags list<text>, PRIMARY KEY (device, seq)) WITH CLUSTERING ORDER BY (seq DESC)");
            checked("INSERT INTO device_history (device,seq,event_time,payload,amount,big,tags) VALUES "
                "(?, ?, '2026-01-01T00:00:00.123Z', ?, -12345678901234567890.123456, 12345678901234567890123456789, ['tag','历史'])",
                {QString("fixture"),qlonglong(0),QByteArray::fromHex("00ff")});
            for (int i=1; i<151; ++i)
                checked(QString("INSERT INTO device_history (device,seq) VALUES ('fixture',%1)").arg(i));
            const auto data = checked("SELECT * FROM device_history WHERE device=? AND seq=?",{QString("fixture"),qlonglong(0)});
            QCOMPARE(data.rows.size(),1);
            QCOMPARE(data.rows[0][data.columns.indexOf("event_time")].toString(),QString("2026-01-01T00:00:00.123Z"));
            QCOMPARE(data.rows[0][data.columns.indexOf("payload")].toByteArray(),QByteArray::fromHex("00ff"));
            QCOMPARE(data.rows[0][data.columns.indexOf("amount")].toString(),QString("-12345678901234567890.123456"));
            QCOMPARE(data.rows[0][data.columns.indexOf("big")].toString(),QString("12345678901234567890123456789"));
            QVERIFY(data.rows[0][data.columns.indexOf("tags")].toString().contains("历史"));
            const auto pages = checked("SELECT seq FROM device_history WHERE device=?",{QString("fixture")},{140,1024*1024,1024});
            QCOMPARE(pages.rows.size(),140);
            QCOMPARE(pages.rows.first().first().toInt(),150);
            QCOMPARE(pages.rows.last().first().toInt(),11);
            QVERIFY(pages.truncated);
            const auto root = loadCatalog(*db,p,{},token);
            QVERIFY2(root.error.isEmpty(),qPrintable(root.error));
            const auto keyspace = std::find_if(root.nodes.cbegin(),root.nodes.cend(),[&](const auto &n) { return n.schema==schema; });
            QVERIFY(keyspace!=root.nodes.cend());
            auto folder = *keyspace;
            folder.kind = "tables";
            const auto tables = loadCatalog(*db,p,folder,token);
            QVERIFY2(tables.error.isEmpty(),qPrintable(tables.error));
            QCOMPARE(tables.nodes.size(),1);
            const auto table = tables.nodes.first();
            QCOMPARE(table.object,QString("device_history"));
            QVERIFY(checked(previewSql(p,table)).rows.size()<=100);
            const auto columns = loadCatalog(*db,p,loadCatalog(*db,p,table,token).nodes.first(),token);
            QVERIFY2(columns.error.isEmpty(),qPrintable(columns.error));
            QCOMPARE(columns.nodes.size(),7);
            QVERIFY(std::any_of(columns.nodes.cbegin(),columns.nodes.cend(),[](const auto &n) { return n.name=="device" && n.detail.contains("分区键 1"); }));
            QVERIFY(std::any_of(columns.nodes.cbegin(),columns.nodes.cend(),[](const auto &n) { return n.name=="seq" && n.detail.contains("聚簇键 1 DESC"); }));
            QCOMPARE(checked(definitionSql(p,table)).rows.size(),7);
            const auto stop = cancellation();
            stop->store(true);
            QVERIFY(db->execute("SELECT release_version FROM system.local",{},stop).cancelled);
            QVERIFY(!checked("SELECT release_version FROM system.local").rows.isEmpty());
            auto unsupported = p;
            unsupported.cassandraConsistency = "IGNORE";
            QVERIFY_EXCEPTION_THROWN(connectDatabase(unsupported),std::runtime_error);
        } catch (const std::exception &error) { QFAIL(error.what()); }
    }

    void ignite3OwnedFixture() {
        const auto port=qEnvironmentVariableIntValue("NAVIDOG_TEST_IGNITE3_PORT");
        if (!port || !availableDrivers().contains(DatabaseKind::Ignite3))
            QSKIP("需要 Ignite 3 C++ SDK 和独立集群");
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Ignite3;
        profile.host="127.0.0.1";
        profile.port=port;
        profile.database="PUBLIC";
        profile.tls=false;
        profile.advanced.readTimeout=15;
        const auto token=cancellation();
        try {
            const auto db=connectDatabase(profile);
            const auto check=[&](const QString &sql) {
                const auto result=db->execute(sql,{},token);
                if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
                return result;
            };
            check("CREATE TABLE IF NOT EXISTS NAVIDOG_NATIVE (ID INTEGER PRIMARY KEY, COST DECIMAL(28,2), RAW VARBINARY, MOMENT TIMESTAMP(9))");
            check("DELETE FROM NAVIDOG_NATIVE");
            const auto inserted=db->executeBound(
                "INSERT INTO NAVIDOG_NATIVE VALUES (?,12345678901234567890.12,?,TIMESTAMP '2026-01-01 00:00:00.123')",
                {7,QByteArray::fromHex("00ff")},{},token);
            QVERIFY2(inserted.error.isEmpty(),qPrintable(inserted.error));
            QCOMPARE(inserted.affectedRows,1);
            QCOMPARE(db->transactionState(),TransactionState::Idle);
            QVERIFY(db->transaction(TransactionAction::Begin,token).error.isEmpty());
            check("INSERT INTO NAVIDOG_NATIVE (ID) VALUES (9)");
            QCOMPARE(check("SELECT COUNT(*) FROM NAVIDOG_NATIVE").rows.value(0).value(0).toInt(),2);
            QVERIFY(db->transaction(TransactionAction::Rollback,token).error.isEmpty());
            const auto schemas=loadCatalog(*db,profile,{},token);
            QVERIFY2(schemas.error.isEmpty(),qPrintable(schemas.error));
            const auto schema=std::find_if(schemas.nodes.cbegin(),schemas.nodes.cend(),
                [](const auto &node){return node.name=="PUBLIC";});
            QVERIFY(schema!=schemas.nodes.cend());
            db->setQuerySchema("PUBLIC",token);
            auto folder=*schema;
            folder.kind="tables";
            const auto tables=loadCatalog(*db,profile,folder,token);
            QVERIFY2(tables.error.isEmpty(),qPrintable(tables.error));
            const auto table=std::find_if(tables.nodes.cbegin(),tables.nodes.cend(),
                [](const auto &node){return node.name=="NAVIDOG_NATIVE";});
            QVERIFY(table!=tables.nodes.cend());
            const auto preview=check(previewSql(profile,*table));
            QCOMPARE(preview.rows.size(),1);
            QCOMPARE(preview.rows.first().value(1).toString(),QString("12345678901234567890.12"));
            QCOMPARE(preview.rows.first().value(2).toByteArray(),QByteArray::fromHex("00ff"));
            QCOMPARE(preview.rows.first().value(3).toString(),QString("2026-01-01T00:00:00.123000000"));
            auto columns=*table;
            columns.kind="columns";
            const auto fields=loadCatalog(*db,profile,columns,token);
            QCOMPARE(fields.nodes.size(),4);
            QVERIFY(fields.nodes.value(0).detail.contains("PK"));
            const auto range=db->execute("SELECT X FROM TABLE(SYSTEM_RANGE(1,1000))",{750},token);
            QVERIFY2(range.error.isEmpty(),qPrintable(range.error));
            QCOMPARE(range.rows.size(),750);
            QVERIFY(range.truncated);
            const auto stop=cancellation();
            auto cancelQuery=std::async(std::launch::async,[stop] {
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                stop->store(true);
            });
            const auto cancelled=db->execute("SELECT SUM(X) FROM TABLE(SYSTEM_RANGE(1,1000000000)) WHERE MOD(X,7)=0",
                                              {},stop);
            cancelQuery.get();
            QVERIFY2(cancelled.cancelled,qPrintable(cancelled.error));
            QCOMPARE(check("SELECT 42").rows.value(0).value(0).toInt(),42);
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void tdengineOwnedFixture() {
        const auto port=qEnvironmentVariableIntValue("NAVIDOG_TEST_TDENGINE_PORT");
        const auto library=qEnvironmentVariable("NAVIDOG_TEST_TDENGINE_LIB");
        if (!port || library.isEmpty() || !availableDrivers().contains(DatabaseKind::Tdengine))
            QSKIP("需要官方 TDengine WebSocket C 客户端和独立测试实例");
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Tdengine;
        profile.host="127.0.0.1";
        profile.port=port;
        profile.user="root";
        profile.password=qEnvironmentVariable("NAVIDOG_TEST_TDENGINE_PASSWORD");
        profile.tdWsLibrary=library;
        profile.tls=false;
        const auto token=cancellation();
        try {
            const auto check=[&](Database &db,const QString &sql) {
                const auto result=db.execute(sql,{},token);
                if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
                return result;
            };
            const auto root=connectDatabase(profile);
            QCOMPARE(detectVersion(profile.driver,root->serverVersion()),DatabaseVersion::Tdengine3);
            check(*root,"CREATE DATABASE IF NOT EXISTS navidog_fixture PRECISION 'ns'");
            const auto databases=loadCatalog(*root,profile,{},token);
            QVERIFY2(databases.error.isEmpty(),qPrintable(databases.error));
            const auto owned=std::find_if(databases.nodes.cbegin(),databases.nodes.cend(),
                [](const auto &node) {return node.name=="navidog_fixture";});
            QVERIFY(owned!=databases.nodes.cend());
            profile.database=owned->name;
            const auto db=connectDatabase(profile);
            check(*db,"CREATE STABLE IF NOT EXISTS weather (ts TIMESTAMP, reading BIGINT UNSIGNED, label NCHAR(20)) TAGS (site VARCHAR(30))");
            check(*db,"CREATE TABLE IF NOT EXISTS weather_n USING weather TAGS ('north')");
            check(*db,"CREATE TABLE IF NOT EXISTS ordinary (ts TIMESTAMP, sample_value INT)");
            check(*db,"INSERT INTO weather_n VALUES (1767225600123456789,18446744073709551614,'气象')");
            const auto folders=loadCatalog(*db,profile,*owned,token);
            QCOMPARE(folders.nodes.size(),3);
            for (int i=0;i<3;++i) {
                const auto catalog=loadCatalog(*db,profile,folders.nodes.value(i),token);
                QVERIFY2(catalog.error.isEmpty(),qPrintable(catalog.error));
                QCOMPARE(catalog.nodes.size(),1);
                QCOMPARE(catalog.nodes.first().name,QStringList({"weather","weather_n","ordinary"}).value(i));
                if (i==0) {
                    auto node=catalog.nodes.first();
                    const auto preview=check(*db,previewSql(profile,node));
                    QCOMPARE(preview.rows.size(),1);
                    QVERIFY(preview.rows.first().value(0).toString().endsWith(".123456789Z"));
                    QCOMPARE(preview.rows.first().value(1).toULongLong(),18446744073709551614ULL);
                    QCOMPARE(preview.rows.first().value(2).toString(),QString("气象"));
                    auto describe=node;
                    describe.kind="columns";
                    const auto columns=loadCatalog(*db,profile,describe,token);
                    QVERIFY2(columns.error.isEmpty(),qPrintable(columns.error));
                    QVERIFY(std::any_of(columns.nodes.cbegin(),columns.nodes.cend(),[](const auto &column) {
                        return column.name=="site" && column.detail.contains("TAG");
                    }));
                    const auto ddl=check(*db,definitionSql(profile,node));
                    QVERIFY(ddl.rows.value(0).value(1).toString().contains("TAGS",Qt::CaseInsensitive));
                }
            }
            const auto window=check(*db,"SELECT _wstart, count(*) FROM weather_n WHERE ts>=1767225600000000000 AND ts<1767225660000000000 INTERVAL(1m)");
            QCOMPARE(window.rows.size(),1);
            QCOMPARE(window.rows.first().value(1).toLongLong(),1);
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void cnosDbStreamProtocol() {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost,0));
        bool tenantMatched = false;
        connect(&server,&QTcpServer::newConnection,&server,[&] {
            auto *socket = server.nextPendingConnection();
            connect(socket,&QTcpSocket::disconnected,socket,&QObject::deleteLater);
            auto request = std::make_shared<QByteArray>();
            connect(socket,&QTcpSocket::readyRead,socket,[socket,request,&tenantMatched] {
                *request += socket->readAll();
                const auto delimiter = request->indexOf("\r\n\r\n");
                if (delimiter<0) return;
                const auto head = request->left(delimiter);
                auto body = request->mid(delimiter+4);
                if (head.startsWith("POST ")) {
                    static const QRegularExpression length(R"(content-length: (\d+))",
                        QRegularExpression::CaseInsensitiveOption);
                    if (body.size() < length.match(QString::fromLatin1(head)).captured(1).toInt()) return;
                    tenantMatched = head.contains("db=public&tenant=owned");
                }
                QByteArray output;
                if (head.startsWith("GET /api/v1/ping ")) output=R"({"version":"2.4.3.4","status":"healthy"})";
                else if (body=="SELECT 1") output="one\n1\n";
                else if (body=="SELECT stream_error")
                    output="event\nfirst\n" R"({"error_code":"010001","error_message":"stream failed"})";
                else output="accurate,stamp,description\n18446744073709551615,2026-01-01T00:00:00.123456789,"
                            "\"a,b\n\"\"quoted\"\"\"\n2,2026-01-01T00:00:01,test\n";
                socket->write("HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: " +
                              QByteArray::number(output.size())+"\r\n\r\n"+output.left(86));
                QTimer::singleShot(15,socket,[socket,tail=output.mid(86)] {
                    socket->write(tail);
                    socket->disconnectFromHost();
                });
            });
        });
        ConnectionProfile profile;
        profile.driver = DatabaseKind::CnosDb;
        profile.host = "127.0.0.1";
        profile.port = server.serverPort();
        profile.user = "root";
        profile.cnosTenant = "owned";
        profile.tls = false;
        const auto token = cancellation();
        try {
            const auto db = connectDatabase(profile);
            QCOMPARE(detectVersion(profile.driver,db->serverVersion()),DatabaseVersion::CnosDb2);
            QVERIFY(tenantMatched);
            const auto result = db->execute("SELECT stream",{1,8192,128},token);
            QVERIFY2(result.error.isEmpty(),qPrintable(result.error));
            QCOMPARE(result.columns,QStringList({"accurate","stamp","description"}));
            QCOMPARE(result.rows.size(),1);
            QCOMPARE(result.rows[0][0].toString(),QString("18446744073709551615"));
            QCOMPARE(result.rows[0][1].toString(),QString("2026-01-01T00:00:00.123456789"));
            QCOMPARE(result.rows[0][2].toString(),QString("a,b\n\"quoted\""));
            QVERIFY(result.truncated);
            const auto error = db->execute("SELECT stream_error",{},token);
            QVERIFY(error.error.contains("stream failed"));
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void cnosDbOwnedFixture() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_CNOSDB_PORT");
        if (!port) QSKIP("需要自建 CnosDB HTTP 服务");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::CnosDb;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = "root";
        profile.database = "public";
        profile.ssl.caFile = qEnvironmentVariable("NAVIDOG_TEST_CNOSDB_CA");
        profile.tls = !profile.ssl.caFile.isEmpty();
        const auto token = cancellation();
        try {
            const auto check = [&](Database &db,const QString &sql) {
                const auto result = db.execute(sql,{},token);
                if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
                return result;
            };
            const auto root = connectDatabase(profile);
            QCOMPARE(detectVersion(profile.driver,root->serverVersion()),DatabaseVersion::CnosDb2);
            if (profile.tls) {
                auto mismatched=profile;
                mismatched.ssl.serverName="wrong.invalid";
                QVERIFY_THROWS_EXCEPTION(std::runtime_error,connectDatabase(mismatched));
            }
            check(*root,"CREATE DATABASE IF NOT EXISTS navidog_fixture");
            const auto databases=loadCatalog(*root,profile,{},token);
            QVERIFY2(databases.error.isEmpty(),qPrintable(databases.error));
            const auto owned=std::find_if(databases.nodes.cbegin(),databases.nodes.cend(),
                [](const auto &node) { return node.name=="navidog_fixture"; });
            QVERIFY(owned!=databases.nodes.cend());
            profile.database=owned->name;
            const auto db=connectDatabase(profile);
            check(*db,"CREATE TABLE IF NOT EXISTS observations (reading BIGINT, TAGS(location))");
            check(*db,"INSERT INTO observations (time, reading, location) VALUES ('2026-01-01 00:00:00.123456789',9223372036854775806,'north')");
            const auto tables=loadCatalog(*db,profile,{"tables","表",profile.database},token);
            QVERIFY2(tables.error.isEmpty(),qPrintable(tables.error));
            const auto table=std::find_if(tables.nodes.cbegin(),tables.nodes.cend(),
                [](const auto &node) { return node.name=="observations"; });
            QVERIFY(table!=tables.nodes.cend());
            const auto data=check(*db,previewSql(profile,*table));
            QCOMPARE(data.rows.size(),1);
            QVERIFY(data.rows.first().value(data.columns.indexOf("time")).toString().contains("123456789"));
            QCOMPARE(data.rows.first().value(data.columns.indexOf("reading")).toString(),QString("9223372036854775806"));
            auto columns=*table;
            columns.kind="columns";
            const auto fields=loadCatalog(*db,profile,columns,token);
            QVERIFY2(fields.error.isEmpty(),qPrintable(fields.error));
            QCOMPARE(fields.nodes.size(),3);
            QVERIFY(!db->execute("SELECT undefined_column FROM observations",{},token).error.isEmpty());
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void databendOwnedFixture() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_DATABEND_PORT");
        if (!port) QSKIP("需要项目自建 Databend HTTP 服务");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Databend;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = "root";
        profile.database = "default";
        profile.tls = false;
        profile.advanced.readTimeout = 20;
        const auto token = cancellation();
        try {
            const auto db = connectDatabase(profile);
            QCOMPARE(detectVersion(profile.driver,db->serverVersion()),DatabaseVersion::Databend1);
            const auto check = [&](const QString &sql) {
                const auto result = db->execute(sql,{},token);
                if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
                return result;
            };
            check("CREATE DATABASE IF NOT EXISTS navidog_fixture");
            check("USE navidog_fixture");
            QCOMPARE(check("SELECT current_database()").rows.value(0).value(0).toString(),QString("navidog_fixture"));
            check("CREATE TABLE IF NOT EXISTS owned (id INT, amount DECIMAL(22,2))");
            check("CREATE OR REPLACE VIEW owned_view AS SELECT * FROM owned");
            const auto version = check("SELECT CAST(12345678901234567890.12 AS DECIMAL(22,2)), NULL, '中文'");
            QCOMPARE(version.rows.value(0).value(0).toString(),QString("12345678901234567890.12"));
            QVERIFY(version.rows.value(0).value(1).isNull());
            QCOMPARE(version.rows.value(0).value(2).toString(),QString("中文"));
            const auto page = db->execute("SELECT number FROM numbers(3500) ORDER BY number",{2200},token);
            QVERIFY2(page.error.isEmpty(),qPrintable(page.error));
            QVERIFY(page.truncated);
            QCOMPARE(page.rows.size(),2200);
            QCOMPARE(page.rows.value(1000).value(0).toInt(),1000);
            const auto root = loadCatalog(*db,profile,{},token);
            QVERIFY2(root.error.isEmpty(),qPrintable(root.error));
            const auto contains = [](const auto &nodes,const QString &name) {
                return std::find_if(nodes.cbegin(),nodes.cend(),[&](const auto &node) { return node.name == name; });
            };
            const auto schema = contains(root.nodes,"navidog_fixture");
            QVERIFY(schema != root.nodes.cend());
            const auto folders = loadCatalog(*db,profile,*schema,token);
            QVERIFY2(folders.error.isEmpty(),qPrintable(folders.error));
            const auto tables = loadCatalog(*db,profile,folders.nodes.value(0),token);
            QVERIFY2(tables.error.isEmpty(),qPrintable(tables.error));
            const auto table = contains(tables.nodes,"owned");
            QVERIFY(table != tables.nodes.cend());
            auto columns=*table;
            columns.kind="columns";
            const auto fields = loadCatalog(*db,profile,columns,token);
            QVERIFY2(fields.error.isEmpty(),qPrintable(fields.error));
            QVERIFY(contains(fields.nodes,"amount") != fields.nodes.cend());
            const auto definition=check(definitionSql(profile,*table));
            QVERIFY(definition.rows.value(0).value(1).toString().contains("CREATE TABLE",Qt::CaseInsensitive));
            const auto stop = cancellation();
            auto requestCancel = std::async(std::launch::async,[stop] {
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
                stop->store(true);
            });
            const auto slow = db->execute("SELECT sleep(3)",{},stop);
            requestCancel.get();
            QVERIFY2(slow.cancelled,qPrintable(slow.error));
            QCOMPARE(check("SELECT 42").rows.value(0).value(0).toInt(),42);
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void zooKeeperOwnedFixture() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_ZOOKEEPER_PORT");
        const auto password = qEnvironmentVariable("NAVIDOG_TEST_ZOOKEEPER_PASSWORD");
        if (!port || password.isEmpty() || !availableDrivers().contains(DatabaseKind::ZooKeeper))
            QSKIP("需要 ZooKeeper C SDK 及独立服务和 Digest 测试凭据");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::ZooKeeper;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = "/navidog";
        profile.user = "navidog_fixture";
        profile.password = password;
        profile.tls = false;
        profile.advanced.readTimeout = 3;
        QueryService service;
        QSignalSpy probe(&service,&QueryService::connectionTestCompleted);
        QVERIFY(service.testConnection(profile,"owned-fixture"));
        QVERIFY(probe.wait(10000));
        const auto outcome = probe.first().at(1).value<QueryOutcome>();
        QVERIFY2(outcome.result.error.isEmpty(),qPrintable(outcome.result.error));
        const auto token = cancellation();
        try {
            const auto db = connectDatabase(profile);
            const auto root = loadCatalog(*db,profile,{},token);
            QCOMPARE(root.nodes.size(),2);
            QCOMPARE(root.nodes.last().kind,QString("zooStatus"));
            const auto children = loadCatalog(*db,profile,root.nodes.first(),token);
            QVERIFY2(children.error.isEmpty(),qPrintable(children.error));
            const auto binaryNode = std::find_if(children.nodes.cbegin(),children.nodes.cend(),
                [](const auto &node) { return node.name == "binary"; });
            QVERIFY(binaryNode != children.nodes.cend());
            const auto value = db->execute(previewSql(profile,*binaryNode),{},token);
            QVERIFY2(value.error.isEmpty(),qPrintable(value.error));
            QCOMPARE(value.rows.value(0).value(1).toByteArray(),QByteArray::fromHex("00ff41"));
            const auto limited = db->execute(previewSql(profile,*binaryNode),{1,4096,2},token);
            QVERIFY(limited.cellTruncated);
            QCOMPARE(limited.rows.value(0).value(1).toByteArray(),QByteArray::fromHex("00ff"));
            const auto acl = db->execute(R"({"operation":"acl","path":"/navidog/binary"})",{},token);
            QVERIFY2(acl.error.isEmpty(),qPrintable(acl.error));
            QCOMPARE(acl.rows.value(0).value(0).toString(),QString("digest"));
            auto denied = profile;
            denied.password = QUuid::createUuid().toString(QUuid::Id128);
            const auto other = connectDatabase(denied);
            QVERIFY(!other->execute(previewSql(profile,*binaryNode),{},token).error.isEmpty());

            const auto event = db->execute(R"({"operation":"watch","path":"/navidog/watched"})",{},token);
            QVERIFY2(event.error.isEmpty(),qPrintable(event.error));
            QCOMPARE(event.rows.value(0).value(1).toString(),QString("CHANGED"));
            const auto stop = cancellation();
            auto shutdown = std::async(std::launch::async,[stop] {
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                stop->store(true);
            });
            const auto stopped = db->execute(R"({"operation":"watch","path":"/navidog/binary"})",{},stop);
            shutdown.get();
            QVERIFY2(stopped.cancelled,qPrintable(stopped.error));
            QCOMPARE(db->execute(previewSql(profile,*binaryNode),{},token).rows.value(0).value(1).toByteArray(),
                     QByteArray::fromHex("00ff41"));
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void tableSpaceSqlUsesServerDialectAndCapabilities() {
        using Action = TablespaceAction;
        ConnectionProfile profile;
        CatalogNode folder;
        folder.kind = "tablespaces";
        CatalogNode space;
        space.kind = "tablespace";
        space.object = space.name = "qa_space";
        TablespaceRequest request;
        request.name = "will_create";
        request.location = "/test/dir with 'quotes'";
        request.owner = "test owner";
        profile.driver = DatabaseKind::PostgreSQL;
        QCOMPARE(tablespaceSql(profile, folder, request),
                 QString("CREATE TABLESPACE \"will_create\" OWNER \"test owner\" LOCATION E'/test/dir with ''quotes'''"));
        request.action = Action::SetComment;
        request.comment = "x'; DROP DATABASE bad; --";
        QCOMPARE(tablespaceSql(profile, space, request),
                 QString("COMMENT ON TABLESPACE \"qa_space\" IS E'x''; DROP DATABASE bad; --'"));
        auto protectedNode = space;
        protectedNode.object = "pg_default";
        QVERIFY(!tablespaceActions(profile, protectedNode).contains(Action::Drop));
        profile.readOnly = true;
        QVERIFY(tablespaceActions(profile, folder).isEmpty());
        profile.readOnly = false;

        profile.driver = DatabaseKind::Oracle;
        request.action = Action::Create;
        request.temporary = true;
        request.location.clear();
        request.sizeMiB = 32;
        QCOMPARE(tablespaceSql(profile, folder, request),
                 QString("CREATE SMALLFILE TEMPORARY TABLESPACE \"will_create\" TEMPFILE SIZE 32M"));
        space.detail = "TEMPORARY";
        space.tableProperties["bigfile"] = "NO";
        request.action = Action::AddFile;
        request.location = "/server/temporary.dbf";
        QCOMPARE(tablespaceSql(profile, space, request),
                 QString("ALTER TABLESPACE \"qa_space\" ADD TEMPFILE '/server/temporary.dbf' SIZE 32M"));
        QVERIFY(!tablespaceActions(profile, space).contains(Action::ReadOnly));

        profile.driver = DatabaseKind::MySQL;
        request.action = Action::Create;
        request.location = "will_create.ibd";
        QCOMPARE(tablespaceSql(profile, folder, request),
                 QString("CREATE TABLESPACE `will_create` ADD DATAFILE 'will_create.ibd' ENGINE=InnoDB"));
        QVERIFY(!tablespaceActions(profile, space).contains(Action::Rename));
        space.tableProperties["canRename"] = true;
        space.tableProperties["canEncrypt"] = true;
        request.action = Action::Encrypt;
        QCOMPARE(tablespaceSql(profile, space, request), QString("ALTER TABLESPACE `qa_space` ENCRYPTION='Y'"));
        profile.http.enabled = true;
        QVERIFY(tablespaceActions(profile, space).isEmpty());
    }

    void tidbOwnedTableGridEditing() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_TIDB_EDIT_PORT");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_TIDB_EDIT_OWNED") != 1 || port <= 0 ||
            !availableDrivers().contains(DatabaseKind::TiDB))
            QSKIP("需要单独创建的可写 TiDB 实例");
        ConnectionProfile p;
        p.id = "owned-tidb-grid";
        p.driver = DatabaseKind::TiDB;
        p.host = "127.0.0.1";
        p.port = port;
        p.user = "root";
        p.database = "navidog_owned";
        p.tls = false;
        const auto token = cancellation();
        auto db = connectDatabase(p);
        const auto name = "ndg_grid_" + QUuid::createUuid().toString(QUuid::Id128).left(10);
        const auto table = quoteIdentifier(p.database, p.driver) + "." + name;
        const auto execute = [&](const QString& sql) { return db->execute(sql, {}, token); };
        const auto cleanup = qScopeGuard([&] { execute("DROP TABLE IF EXISTS " + table); });
        auto result = execute("CREATE TABLE " + table +
            " (id BIGINT PRIMARY KEY AUTO_INCREMENT, note VARCHAR(32) UNIQUE DEFAULT 'new', n INTEGER NULL)");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        result = execute("INSERT INTO " + table + " (note,n) VALUES ('one',1),('two',2),('other',NULL)");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        CatalogNode node;
        node.kind = "table";
        node.name = node.object = name;
        node.database = p.database;
        DataPageRequest request;
        request.node = node;
        request.filters = {{"note", DataFilter::Contains, "o"}};
        request.order = {{"n", true}};
        request.pageSize = 1;
        auto page = readDataPage(p, request, token);
        QVERIFY2(page.error.isEmpty(), qPrintable(page.error));
        QVERIFY2(page.editable, qPrintable(page.readOnlyReason));
        QVERIFY(page.hasMore);
        QCOMPARE(page.result.rows[0][1].toString(), QString("two"));
        request.afterKey = {2, 2};
        page = readDataPage(p, request, token);
        QVERIFY2(page.error.isEmpty(), qPrintable(page.error));
        QCOMPARE(page.result.rows[0][1].toString(), QString("one"));
        request.pageSize = 100;
        request.order.clear();
        request.filters.clear();
        request.afterKey.clear();
        page = readDataPage(p, request, token);
        QVERIFY2(page.error.isEmpty(), qPrintable(page.error));
        QCOMPARE(page.result.rows.size(), 3);
        QVERIFY(queryDataSource(*db, p, "SELECT * FROM " + table + " WHERE id > 0", token));

        auto updated = page.result.rows.front();
        updated[1] = "edited";
        DataRowChange change{DataRowState::Modified, page.result.rows.front(), updated, {1}, {}};
        DataRowChange insert{DataRowState::Inserted, {}, QVector<QVariant>(3), {}, {}};
        DataRowChange remove{DataRowState::Deleted, page.result.rows.last(), page.result.rows.last(), {}, {}};
        const auto saved = commitDataChanges(p, page.schema, {change, insert, remove}, token);
        QVERIFY2(saved.error.isEmpty(), qPrintable(saved.error));
        QCOMPARE(saved.updated, 1);
        QCOMPARE(saved.inserted, 1);
        QCOMPARE(saved.deleted, 1);

        page = readDataPage(p, request, token);
        QVERIFY2(page.error.isEmpty(), qPrintable(page.error));
        QCOMPARE(page.result.rows.size(), 3);
        QCOMPARE(page.result.rows.front()[1].toString(), QString("edited"));
        QCOMPARE(page.result.rows.back()[1].toString(), QString("new"));
        change.original = change.values = page.result.rows.front();
        change.values[1] = "rollback";
        result = execute("UPDATE " + table + " SET n=100 WHERE id=1");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        const auto stale = commitDataChanges(p, page.schema, {change}, token);
        QVERIFY(stale.rolledBack);
        QVERIFY(stale.error.contains("其他会话"));
        page = readDataPage(p, request, token);
        QVERIFY2(page.error.isEmpty(), qPrintable(page.error));
        change.original = change.values = page.result.rows.front();
        change.values[1] = "rollback";
        const auto duplicate = commitDataChanges(p, page.schema, {change, insert}, token);
        QVERIFY(duplicate.rolledBack);
        QVERIFY(!duplicate.error.isEmpty());
        QCOMPARE(execute("SELECT note FROM " + table + " WHERE id=1").rows.value(0).value(0).toString(),
                 QString("edited"));

        auto shadow = p;
        shadow.advanced.initialSql = "CREATE TEMPORARY TABLE " + name +
            " (id BIGINT PRIMARY KEY AUTO_INCREMENT, note VARCHAR(32), n INTEGER)";
        const auto shadowed = readDataPage(shadow, request, token);
        QVERIFY(!shadowed.editable);
        const auto protectedWrite = commitDataChanges(shadow, page.schema, {change}, token);
        QVERIFY(protectedWrite.rolledBack);
        QVERIFY(!protectedWrite.error.isEmpty());
    }

    void ownedQuerySourceTables() {
        const auto kind = qEnvironmentVariable("NAVIDOG_TEST_TABLESPACE_KIND");
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_TABLESPACE_PORT");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_TABLESPACE_OWNED") != 1 ||
            port <= 0 || (kind != "postgres" && kind != "mysql" && kind != "mariadb"))
            QSKIP("需要专用 PostgreSQL、MySQL 或 MariaDB 测试服务");
        ConnectionProfile profile;
        profile.driver = kind == "postgres" ? DatabaseKind::PostgreSQL
            : kind == "mariadb" ? DatabaseKind::MariaDB : DatabaseKind::MySQL;
        profile.id = "owned-query-source";
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = qEnvironmentVariable("NAVIDOG_TEST_TABLESPACE_USER");
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_TABLESPACE_PASSWORD");
        profile.database = qEnvironmentVariable("NAVIDOG_TEST_TABLESPACE_DATABASE");
        profile.tls = kind == "mysql";
        profile.ssl.verification = SslVerification::Encryption;
        auto db = connectDatabase(profile);
        const auto token = cancellation();
        const auto name = "ndg_query_" + QUuid::createUuid().toString(QUuid::Id128).left(10);
        const auto view = name + "_view";
        const auto schema = kind == "postgres" ? QString("public") : profile.database;
        const auto table = quoteIdentifier(schema, profile.driver) + "." + name;
        const auto cleanup = qScopeGuard([&] {
            db->execute("DROP VIEW IF EXISTS " + view, {}, token);
            db->execute("DROP TABLE IF EXISTS " + table, {}, token);
        });
        const auto query = [&](const QString& sql) { return db->execute(sql, {}, token); };
        auto result = query("CREATE TABLE " + table + " (id INTEGER PRIMARY KEY)");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        result = query("CREATE VIEW " + view + " AS SELECT * FROM " + table);
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        const auto sql = "SELECT * FROM " + table + " WHERE id > 0";
        result = query(sql);
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        const auto source = queryDataSource(*db, profile, sql, token);
        QVERIFY(source);
        QCOMPARE(source->database, profile.database);
        QCOMPARE(source->schema, kind == "postgres" ? schema : QString());
        QCOMPARE(source->object, name);
        QCOMPARE(source->filter, QString("id > 0"));
        QVERIFY(!queryDataSource(*db, profile, "SELECT * FROM " + view, token));
        QVERIFY(!queryDataSource(*db, profile, "SELECT * FROM " + table + " LIMIT 1", token));

        result = query("CREATE TEMPORARY TABLE " + name + "(shadow_id INTEGER)");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        result = query("SELECT * FROM " + name);
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QCOMPARE(result.columns, QStringList({"shadow_id"}));
        QVERIFY(!queryDataSource(*db, profile, "SELECT * FROM " + name, token));
        if (kind == "postgres")
            QVERIFY(queryDataSource(*db, profile, "SELECT * FROM " + table, token));
        query(kind == "postgres" ? "DROP TABLE pg_temp." + name : "DROP TEMPORARY TABLE " + name);
    }

    void ownedCqlKeyspaceLifecycle() {
        const auto kind = qEnvironmentVariable("NAVIDOG_TEST_CQL_ACCOUNTS_KIND");
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_CQL_ACCOUNTS_PORT");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_CQL_ACCOUNTS_OWNED") != 1 ||
            port <= 0 || (kind != "cassandra" && kind != "scylla"))
            QSKIP("需要独立的 Cassandra 或 ScyllaDB 实例");
        ConnectionProfile profile;
        profile.driver = kind == "cassandra" ? DatabaseKind::Cassandra : DatabaseKind::ScyllaDb;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = "cassandra";
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_CQL_ACCOUNTS_PASSWORD");
        profile.tls = false;
        const auto db = connectDatabase(profile);
        const auto token = cancellation();
        const auto options = loadNamespaceOptions(profile, NamespaceKind::Schema, token);
        QVERIFY2(options.error.isEmpty(), qPrintable(options.error));
        QVERIFY(!options.keyspaceDatacenter.isEmpty());
        NamespaceDraft draft;
        draft.kind = NamespaceKind::Schema;
        draft.name = "ndgKs_" + QUuid::createUuid().toString(QUuid::Id128).left(10);
        draft.keyspaceReplication = options.keyspaceDatacenter + "=1";
        const auto cleanup = qScopeGuard([&] {
            try {
                db->execute("DROP KEYSPACE IF EXISTS " + quoteIdentifier(draft.name, profile.driver), {}, token);
            } catch (const std::exception&) {}
        });
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, dropNamespaceSql(profile, NamespaceKind::Schema, "system_schema"));
        QVERIFY(nodeActions("connection", true, profile.driver).contains(NodeAction::NewSchema));
        auto changed = createNamespace(profile, draft, token);
        QVERIFY2(changed.applied, qPrintable(changed.error));
        const auto root = loadCatalog(*db, profile, {}, token);
        QVERIFY2(root.error.isEmpty(), qPrintable(root.error));
        const auto node = std::find_if(root.nodes.cbegin(), root.nodes.cend(), [&](const auto& item) {
            return item.kind == "schema" && item.schema == draft.name;
        });
        QVERIFY(node != root.nodes.cend());
        QVERIFY(nodeActions(*node, true, profile.driver).contains(NodeAction::EditDatabase));
        QVERIFY(nodeActions(*node, true, profile.driver).contains(NodeAction::DropNamespace));
        auto system = *node;
        system.schema = "system_schema";
        QVERIFY(!nodeActions(system, true, profile.driver).contains(NodeAction::DropNamespace));
        const auto details = readCatalogObjectDetails(*db, profile, *node, token);
        QVERIFY2(details.error.isEmpty(), qPrintable(details.error));
        const auto configured = loadNamespaceOptions(profile, draft.kind, token, draft.name);
        QVERIFY2(configured.error.isEmpty(), qPrintable(configured.error));
        QVERIFY(configured.keyspace.has_value());
        QVERIFY(configured.keyspace->durableWrites);
        QCOMPARE(editableKeyspaceReplication(*configured.keyspace).value_or(QString{}), draft.keyspaceReplication);
        draft.keyspaceBaseline = configured.keyspace;
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, namespaceSql(profile, draft));
        draft.keyspaceDurableWrites = false;
        const auto alter = namespaceSql(profile, draft);
        QVERIFY(alter.endsWith(" WITH durable_writes = false;"));
        changed = createNamespace(profile, draft, token);
        QVERIFY2(changed.applied, qPrintable(changed.error));
        changed = createNamespace(profile, draft, token);
        QVERIFY(!changed.applied);
        QVERIFY(changed.error.contains("已变化"));
        QCOMPARE(readKeyspaceSettings(*db, draft.name, token).durableWrites, false);
        const auto removed = dropNamespace(profile, draft.kind, draft.name, token);
        QVERIFY2(removed.applied, qPrintable(removed.error));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, readKeyspaceSettings(*db, draft.name, token));
    }

    void ownedCqlIndexLifecycle() {
        const auto kind = qEnvironmentVariable("NAVIDOG_TEST_CQL_ACCOUNTS_KIND");
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_CQL_ACCOUNTS_PORT");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_CQL_ACCOUNTS_OWNED") != 1 ||
            port <= 0 || (kind != "cassandra" && kind != "scylla"))
            QSKIP("需要独立、已启用认证的 Cassandra 或 ScyllaDB 测试实例");
        ConnectionProfile profile;
        profile.driver = kind == "cassandra" ? DatabaseKind::Cassandra : DatabaseKind::ScyllaDb;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = "cassandra";
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_CQL_ACCOUNTS_PASSWORD");
        profile.tls = false;
        const auto db = connectDatabase(profile);
        const auto token = cancellation();
        CatalogNode table;
        table.kind = "table";
        table.schema = "ndg_index_" + QUuid::createUuid().toString(QUuid::Id128).left(10);
        table.object = table.name = "items";
        const auto target = table.schema + ".items";
        const auto cleanup = qScopeGuard([&] {
            try { db->execute("DROP KEYSPACE IF EXISTS " + table.schema, {}, token); } catch (const std::exception&) {}
        });
        const auto created = db->execute("CREATE KEYSPACE " + table.schema +
            " WITH replication={'class':'SimpleStrategy','replication_factor':1}", {}, token);
        QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
        const auto relation = db->execute("CREATE TABLE " + target + " (id int PRIMARY KEY, label text)", {}, token);
        QVERIFY2(relation.error.isEmpty(), qPrintable(relation.error));
        const auto row = db->execute("INSERT INTO " + target + " (id,label) VALUES (1,'owned')", {}, token);
        QVERIFY2(row.error.isEmpty(), qPrintable(row.error));
        const auto children = loadCatalog(*db, profile, table, token);
        QVERIFY2(children.error.isEmpty(), qPrintable(children.error));
        QVERIFY(std::any_of(children.nodes.cbegin(), children.nodes.cend(), [](const auto& node) {
            return node.kind == "indexes";
        }));
        QVERIFY(nodeActions(table, true, profile.driver).contains(NodeAction::NewCqlIndex));
        CqlIndexRequest request{.name="ndg_label_ix", .column="missing"};
        QVERIFY(!applyCqlIndex(profile, table, request, token).applied);
        request.column = "label";
        const auto indexed = applyCqlIndex(profile, table, request, token);
        QVERIFY2(indexed.applied, qPrintable(indexed.error));
        const auto indexes = loadCqlIndexes(*db, table, token);
        QVERIFY2(indexes.error.isEmpty(), qPrintable(indexes.error));
        QCOMPARE(indexes.nodes.size(), 1);
        const auto index = indexes.nodes.front();
        QCOMPARE(index.name, request.name);
        QVERIFY(nodeActions(index, true, profile.driver).contains(NodeAction::DropCqlIndex));
        const auto details = readCatalogObjectDetails(*db, profile, index, token);
        QVERIFY2(details.error.isEmpty(), qPrintable(details.error));
        QVERIFY(std::any_of(details.properties.cbegin(), details.properties.cend(), [](const auto& property) {
            return property.first == "索引目标" && property.second.contains("label");
        }));
        if (kind == "scylla") {
            auto views = table;
            views.kind = "views";
            const auto catalog = loadCatalog(*db, profile, views, token);
            QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
            const auto internal = std::find_if(catalog.nodes.cbegin(), catalog.nodes.cend(), [&](const auto& node) {
                return node.object == index.name + "_index";
            });
            QVERIFY(internal != catalog.nodes.cend());
            QVERIFY(!nodeActions(*internal, true, profile.driver).contains(NodeAction::DropSource));
            auto unclassified = *internal;
            unclassified.tableProperties.clear();
            const auto guarded = changeCatalogObject(profile, unclassified, CatalogObjectChange::Drop, token);
            QVERIFY(guarded.error.contains("索引内部视图"));
        }
        const auto queryable = [&] {
            try {
                const auto selected = db->execute("SELECT id FROM " + target + " WHERE label='owned'", {}, token);
                return selected.error.isEmpty() && selected.rows.size() == 1 && selected.rows[0][0].toInt() == 1;
            } catch (const std::exception&) {
                return false;
            }
        };
        QTRY_VERIFY_WITH_TIMEOUT(queryable(), 12000);
        auto stale = index;
        stale.detail = "STALE";
        request.drop = true;
        QVERIFY(!applyCqlIndex(profile, stale, request, token).applied);
        const auto removed = applyCqlIndex(profile, index, request, token);
        QVERIFY2(removed.applied, qPrintable(removed.error));
        QVERIFY(loadCqlIndexes(*db, table, token).nodes.isEmpty());
        const auto kept = db->execute("SELECT label FROM " + target + " WHERE id=1", {}, token);
        QVERIFY2(kept.error.isEmpty(), qPrintable(kept.error));
        QCOMPARE(kept.rows.front().value(0).toString(), QString("owned"));
    }

    void ownedCqlDataBrowsing() {
        const auto kind = qEnvironmentVariable("NAVIDOG_TEST_CQL_ACCOUNTS_KIND");
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_CQL_ACCOUNTS_PORT");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_CQL_ACCOUNTS_OWNED") != 1 ||
            port <= 0 || (kind != "cassandra" && kind != "scylla"))
            QSKIP("需要独立的 Cassandra 或 ScyllaDB 测试实例");
        ConnectionProfile profile;
        profile.id = "owned-cql-data-grid";
        profile.driver = kind == "cassandra" ? DatabaseKind::Cassandra : DatabaseKind::ScyllaDb;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = "cassandra";
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_CQL_ACCOUNTS_PASSWORD");
        profile.tls = false;
        const auto db = connectDatabase(profile);
        const auto cancel = cancellation();
        CatalogNode table;
        table.kind = "table";
        table.schema = "ndg_grid_" + QUuid::createUuid().toString(QUuid::Id128).left(10);
        table.object = table.name = "Items";
        const auto source = table.schema + ".\"Items\"";
        const auto cleanup = qScopeGuard([&] {
            try { db->execute("DROP KEYSPACE IF EXISTS " + table.schema, {}, cancel); } catch (const std::exception&) {}
        });
        db->execute("CREATE KEYSPACE " + table.schema +
            " WITH replication={'class':'SimpleStrategy','replication_factor':1}", {}, cancel);
        db->execute("CREATE TABLE " + source + "(tenant int, region text, item int, tie int, label text,"
            "PRIMARY KEY ((tenant,region),item,tie)) WITH CLUSTERING ORDER BY (item DESC,tie ASC)", {}, cancel);
        for (int item = 1; item <= 5; ++item)
            for (int tie : {1, 2})
                db->executeBound("INSERT INTO " + source + "(tenant,region,item,tie,label) VALUES(?,?,?,?,?)",
                    {7, "east", item, tie, QString("note-%1").arg(item)}, {}, cancel);
        db->execute("INSERT INTO " + source + "(tenant,region,item,tie,label) VALUES(8,'west',1,1,'outside')", {}, cancel);

        auto folder = table;
        folder.kind = "tables";
        const auto relations = loadCatalog(*db, profile, folder, cancel);
        QVERIFY2(relations.error.isEmpty(), qPrintable(relations.error));
        QCOMPARE(relations.nodes.size(), 1);
        table = relations.nodes.front();
        QVERIFY(!QUuid(table.key).isNull());
        DataPageReader reader;
        DataPageRequest request{.node = table, .pageSize = 3};
        const auto scanFirst = reader.read(profile, request, cancel);
        QVERIFY2(scanFirst.error.isEmpty(), qPrintable(scanFirst.error));
        QCOMPARE(scanFirst.result.rows.size(), 3);
        QVERIFY(scanFirst.hasMore);
        QVERIFY(!scanFirst.editable);
        auto scan = request;
        QSet<QPair<int, QPair<int, int>>> seen;
        for (int i = 0; i < 8; ++i) {
            const auto batch = reader.read(profile, scan, cancel);
            QVERIFY2(batch.error.isEmpty(), qPrintable(batch.error));
            for (const auto& row : batch.result.rows) {
                const auto key = qMakePair(row.value(0).toInt(), qMakePair(row.value(2).toInt(), row.value(3).toInt()));
                QVERIFY(!seen.contains(key));
                seen.insert(key);
            }
            if (!batch.hasMore) break;
            scan.offset += batch.result.rows.size();
            scan.cqlCursor = batch.nextCqlCursor;
        }
        QCOMPARE(seen.size(), 11);

        request.filters = {{"tenant", DataFilter::Equal, "7"}, {"region", DataFilter::Equal, "east"}};
        const auto first = reader.read(profile, request, cancel);
        QVERIFY2(first.error.isEmpty(), qPrintable(first.error));
        QCOMPARE(first.result.columns, (QStringList{"tenant", "region", "item", "tie", "label"}));
        QVERIFY(cqlDataFilterColumn(first.schema, "tenant"));
        QVERIFY(!cqlDataFilterColumn(first.schema, "label"));
        QVERIFY(cqlDataSortColumn(first.schema, "item"));
        QCOMPARE(first.result.rows.front().value(2).toInt(), 5);
        QCOMPARE(first.result.rows.front().value(3).toInt(), 1);
        QVERIFY(first.hasMore && !first.nextCqlCursor.isEmpty());
        auto next = request;
        next.offset = 3;
        next.cqlCursor = first.nextCqlCursor;
        const auto second = reader.read(profile, next, cancel);
        QVERIFY2(second.error.isEmpty(), qPrintable(second.error));
        QCOMPARE(second.result.rows.front().value(2).toInt(), 4);
        QCOMPARE(second.result.rows.front().value(3).toInt(), 2);
        const auto revisit = reader.read(profile, next, cancel);
        QCOMPARE(revisit.result.rows, second.result.rows);
        next.filters[1].value = "west";
        QVERIFY(!reader.read(profile, next, cancel).error.isEmpty());
        next = request;
        next.cqlCursor = "unknown";
        QVERIFY(!reader.read(profile, next, cancel).error.isEmpty());

        auto filtered = request;
        filtered.pageSize = 10;
        filtered.filters << DataFilterTerm{"item", DataFilter::AtLeast, 2} << DataFilterTerm{"item", DataFilter::AtMost, 3};
        filtered.order = {{"item", false}, {"tie", true}};
        const auto ascending = reader.read(profile, filtered, cancel);
        QVERIFY2(ascending.error.isEmpty(), qPrintable(ascending.error));
        QCOMPARE(ascending.result.rows.size(), 4);
        QCOMPARE(ascending.result.rows.front().value(2).toInt(), 2);
        QCOMPARE(ascending.result.rows.front().value(3).toInt(), 2);
        filtered.filters.removeFirst();
        QVERIFY(reader.read(profile, filtered, cancel).error.contains("每个分区字段"));
        filtered = request;
        filtered.order = {{"tie", false}};
        QVERIFY(reader.read(profile, filtered, cancel).error.contains("聚簇键顺序"));
        reader.invalidate(profile.id, profile.database, true);
        next = request;
        next.cqlCursor = first.nextCqlCursor;
        QVERIFY(reader.read(profile, next, cancel).error.contains("分页已失效"));
    }

    void ownedCqlGridInsert() {
        const auto kind = qEnvironmentVariable("NAVIDOG_TEST_CQL_ACCOUNTS_KIND");
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_CQL_ACCOUNTS_PORT");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_CQL_ACCOUNTS_OWNED") != 1 ||
            port <= 0 || (kind != "cassandra" && kind != "scylla"))
            QSKIP("需要独立的 Cassandra 或 ScyllaDB 测试实例");
        ConnectionProfile profile;
        profile.driver = kind == "cassandra" ? DatabaseKind::Cassandra : DatabaseKind::ScyllaDb;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = "cassandra";
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_CQL_ACCOUNTS_PASSWORD");
        profile.tls = false;
        const auto db = connectDatabase(profile);
        const auto token = cancellation();
        const auto schema = "ndg_insert_" + QUuid::createUuid().toString(QUuid::Id128).left(10);
        const auto tableName = schema + ".rows";
        const auto run = [&](const QString& sql) {
            const auto result = db->executeDefinition(sql, {}, token);
            if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
            return result;
        };
        const auto cleanup = qScopeGuard([&] {
            try { run("DROP KEYSPACE IF EXISTS " + schema); } catch (const std::exception&) {}
        });
        run("CREATE KEYSPACE " + schema + " WITH replication={'class':'SimpleStrategy','replication_factor':1}");
        run("CREATE TABLE " + tableName + "(tenant int, region text, item int, label text, enabled boolean, "
            "day date, instant timestamp, clock time, source inet, "
            "part_label text static, collection list<text>, PRIMARY KEY ((tenant,region),item))");
        run("INSERT INTO " + tableName + " (tenant,region,item,part_label) VALUES(4,'east',1,'keep partition')");
        const CatalogNode node{"table", "rows", {}, schema, "rows"};
        DataPageRequest request{.node = node, .pageSize = 25};
        const auto page = readDataPage(profile, request, token);
        QVERIFY2(page.error.isEmpty(), qPrintable(page.error));
        QVERIFY(page.canInsertSingleRow);
        QVERIFY(!page.editable);

        DataRowChange insert;
        insert.state = DataRowState::Inserted;
        insert.values.resize(page.schema.columns.size());
        const auto set = [&](DataRowChange& row, const QString& name, const QVariant& value) {
            for (int i = 0; i < page.schema.columns.size(); ++i)
                if (page.schema.columns[i].name == name) {
                    row.values[i] = value;
                    row.touched.insert(i);
                    return;
                }
            throw std::runtime_error("Fixture field not found");
        };
        set(insert, "tenant", "4");
        set(insert, "item", "2");
        auto result = commitDataChanges(profile, page.schema, {insert}, token);
        QVERIFY(!result.error.isEmpty());
        QVERIFY(!result.commitUnknown);
        set(insert, "region", "east");
        set(insert, "label", "inserted row");
        set(insert, "enabled", "true");
        set(insert, "day", "1969-07-20");
        set(insert, "instant", "2026-01-15T12:30:00.129+08:00");
        set(insert, "clock", "22:17:40.123456789");
        set(insert, "source", "2001:db8::123");
        auto protectedWrite = insert;
        set(protectedWrite, "part_label", "changed partition");
        QVERIFY(!commitDataChanges(profile, page.schema, {protectedWrite}, token).error.isEmpty());

        result = commitDataChanges(profile, page.schema, {insert}, token);
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QCOMPARE(result.inserted, 1);
        set(insert, "label", "duplicate should not overwrite");
        const auto duplicate = commitDataChanges(profile, page.schema, {insert}, token);
        QVERIFY(duplicate.error.contains("主键已存在"));
        QVERIFY(!duplicate.commitUnknown);
        const auto row = run("SELECT label,enabled,part_label,day,instant,clock,source FROM " + tableName +
                             " WHERE tenant=4 AND region='east' AND item=2").rows.value(0);
        QCOMPARE(row, (QVector<QVariant>{"inserted row", true, "keep partition", "1969-07-20",
            "2026-01-15T04:30:00.129Z", "22:17:40.123456789", "2001:db8::123"}));
        QVERIFY(!commitDataChanges(profile, page.schema, {insert, insert}, token).error.isEmpty());

        auto readonly = profile;
        readonly.readOnly = true;
        QVERIFY(!readDataPage(readonly, request, token).canInsertSingleRow);
        QVERIFY(!commitDataChanges(readonly, page.schema, {insert}, token).error.isEmpty());
        run("ALTER TABLE " + tableName + " ADD extra int");
        set(insert, "item", "3");
        QVERIFY(commitDataChanges(profile, page.schema, {insert}, token).error.contains("结构已变化"));
        QCOMPARE(run("SELECT COUNT(*) FROM " + tableName + " WHERE tenant=4 AND region='east'")
                     .rows.front().front().toInt(), 2);
    }

    void ownedCqlGridMutations() {
        const auto kind = qEnvironmentVariable("NAVIDOG_TEST_CQL_ACCOUNTS_KIND");
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_CQL_ACCOUNTS_PORT");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_CQL_ACCOUNTS_OWNED") != 1 ||
            port <= 0 || (kind != "cassandra" && kind != "scylla"))
            QSKIP("需要独立的 Cassandra 或 ScyllaDB 测试实例");
        ConnectionProfile profile;
        profile.driver = kind == "cassandra" ? DatabaseKind::Cassandra : DatabaseKind::ScyllaDb;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = "cassandra";
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_CQL_ACCOUNTS_PASSWORD");
        profile.tls = false;
        const auto db = connectDatabase(profile);
        const auto token = cancellation();
        const auto schema = "ndg_mutate_" + QUuid::createUuid().toString(QUuid::Id128).left(10);
        const auto relation = schema + ".rows";
        const auto run = [&](const QString& sql) {
            const auto result = db->executeDefinition(sql, {}, token);
            if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
            return result;
        };
        const auto cleanup = qScopeGuard([&] {
            try { run("DROP KEYSPACE IF EXISTS " + schema); } catch (const std::exception&) {}
        });
        run("CREATE KEYSPACE " + schema + " WITH replication={'class':'SimpleStrategy','replication_factor':1}");
        run("CREATE TABLE " + relation + "(tenant int, item int, label text, quantity int, "
            "day date, instant timestamp, clock time, source inet, "
            "part_label text static, PRIMARY KEY(tenant,item))");
        run("INSERT INTO " + relation + " (tenant,item,label,part_label,day,instant,clock,source) "
            "VALUES(4,1,'original','keep','2026-12-05',1000,'02:05:00.000000001','127.0.0.2')");
        run("INSERT INTO " + relation + " (tenant,item) VALUES(4,2)");
        run("INSERT INTO " + relation + " (tenant,item,label) VALUES(4,3,'expires') USING TTL 120");
        run("UPDATE " + relation + " SET part_label='static only' WHERE tenant=5");
        auto request = DataPageRequest{.node = {"table","rows",{},schema,"rows"}, .pageSize = 10};
        const auto page = readDataPage(profile, request, token);
        QVERIFY2(page.error.isEmpty(), qPrintable(page.error));
        QVERIFY(page.canModifyCqlRow);
        QVERIFY(!page.editable);
        QCOMPARE(page.result.rows.size(), 4);

        const auto indexOf = [&](const QString& name) { return page.result.columns.indexOf(name); };
        const auto item = indexOf("item");
        const auto label = indexOf("label");
        const auto quantity = indexOf("quantity");
        const auto partLabel = indexOf("part_label");
        QVERIFY(item >= 0 && label >= 0 && quantity >= 0 && partLabel >= 0);
        const auto rowWithItem = [&](int key) {
            for (const auto& row : page.result.rows)
                if (row[item].isValid() && row[item].toInt() == key) return row;
            return QVector<QVariant>{};
        };
        const auto original = rowWithItem(1);
        QVERIFY(canModifyCqlDataRow(page.schema, original));
        const auto staticOnly = std::find_if(page.result.rows.cbegin(),page.result.rows.cend(),
            [&](const auto& row) { return !row[item].isValid(); });
        QVERIFY(staticOnly != page.result.rows.cend());
        QVERIFY(!canModifyCqlDataRow(page.schema, *staticOnly));

        DataRowChange change{.state=DataRowState::Modified,.original=original,.values=original};
        change.touched.insert(quantity);
        change.values[quantity] = "7";
        auto invalid = change;
        invalid.touched.insert(item);
        invalid.values[item] = 4;
        QVERIFY(!commitDataChanges(profile,page.schema,{invalid},token).error.isEmpty());
        invalid = change;
        invalid.touched.insert(partLabel);
        invalid.values[partLabel] = "must remain unchanged";
        QVERIFY(!commitDataChanges(profile,page.schema,{invalid},token).error.isEmpty());
        QVERIFY(!commitDataChanges(profile,page.schema,{change,change},token).error.isEmpty());

        auto result = commitDataChanges(profile,page.schema,{change},token);
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QCOMPARE(result.updated, 1);
        auto remove = change;
        remove.state = DataRowState::Deleted;
        result = commitDataChanges(profile,page.schema,{remove},token);
        QVERIFY(result.error.contains("修改或删除"));
        QVERIFY(!result.commitUnknown);
        remove.original[quantity] = 7;
        QCOMPARE(run("SELECT instant, clock FROM " + relation + " WHERE tenant=4 AND item=1").rows.front(),
                 (QVector<QVariant>{"1970-01-01T00:00:01.000Z", "02:05:00.000000001"}));
        result = commitDataChanges(profile,page.schema,{remove},token);
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QCOMPARE(result.deleted, 1);
        QVERIFY(run("SELECT item FROM " + relation + " WHERE tenant=4 AND item=1").rows.isEmpty());

        auto nullRow = change;
        nullRow.original = nullRow.values = rowWithItem(2);
        QVERIFY(!nullRow.original.isEmpty());
        nullRow.values[quantity] = "23";
        if (profile.driver == DatabaseKind::ScyllaDb) {
            result = commitDataChanges(profile,page.schema,{nullRow},token);
            QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
            QCOMPARE(result.updated, 1);
            run("DELETE FROM " + relation + " WHERE tenant=4 AND item=2");
            result = commitDataChanges(profile,page.schema,{nullRow},token);
            QVERIFY(!result.error.isEmpty());
            QVERIFY(!result.commitUnknown);
            QVERIFY(run("SELECT item FROM " + relation + " WHERE tenant=4 AND item=2").rows.isEmpty());
        } else {
            QVERIFY(!canModifyCqlDataRow(page.schema,nullRow.original));
            result = commitDataChanges(profile,page.schema,{nullRow},token);
            QVERIFY(!result.error.isEmpty());
            QVERIFY(!result.commitUnknown);
        }

        auto ttl = change;
        ttl.touched = {int(label)};
        ttl.original = ttl.values = rowWithItem(3);
        ttl.values[label] = "must keep existing TTL";
        result = commitDataChanges(profile,page.schema,{ttl},token);
        QVERIFY2(result.error.contains("TTL"), qPrintable(result.error));
        QVERIFY(!result.commitUnknown);
        QCOMPARE(run("SELECT label, part_label FROM " + relation + " WHERE tenant=4 AND item=3")
                     .rows.front(), (QVector<QVariant>{"expires", "keep"}));
        const auto onlyKey = schema + ".keys";
        run("CREATE TABLE " + onlyKey + "(id int PRIMARY KEY)");
        run("INSERT INTO " + onlyKey + " (id) VALUES (4)");
        request.node = {"table","keys",{},schema,"keys"};
        const auto keys = readDataPage(profile, request, token);
        QVERIFY2(keys.error.isEmpty(), qPrintable(keys.error));
        QVERIFY(keys.canModifyCqlRow);
        remove.original = keys.result.rows.value(0);
        remove.touched.clear();
        result = commitDataChanges(profile, keys.schema, {remove}, token);
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QCOMPARE(result.deleted, 1);
        QVERIFY(run("SELECT id FROM " + onlyKey).rows.isEmpty());

        const auto bulk = schema + ".bulk";
        run("CREATE TABLE " + bulk + "(tenant int, region text, item int, label text, PRIMARY KEY((tenant,region),item))");
        run("INSERT INTO " + bulk + " (tenant,region,item,label) VALUES(4,'east',1,'original one')");
        run("INSERT INTO " + bulk + " (tenant,region,item,label) VALUES(4,'east',2,'original two')");
        run("INSERT INTO " + bulk + " (tenant,region,item,label) VALUES(4,'west',1,'other partition')");
        request.node = {"table","bulk",{},schema,"bulk"};
        const auto loadBulk = [&] {
            const auto view = readDataPage(profile,request,token);
            if (!view.error.isEmpty()) throw std::runtime_error(view.error.toStdString());
            return view;
        };
        const auto removeFrom = [](const DataPageResult& view, const QString& region, int id) -> DataRowChange {
            const auto regionIndex = view.result.columns.indexOf("region");
            const auto itemIndex = view.result.columns.indexOf("item");
            for (const auto& original : view.result.rows) {
                if (original.value(regionIndex).toString() == region && original.value(itemIndex).toInt() == id)
                    return {.state=DataRowState::Deleted,.original=original,.values=original};
            }
            throw std::runtime_error("Fixture bulk deletion record unavailable");
        };
        const auto bulkPage = loadBulk();
        const auto one = removeFrom(bulkPage,"east",1);
        const auto two = removeFrom(bulkPage,"east",2);
        const auto other = removeFrom(bulkPage,"west",1);
        result = commitDataChanges(profile,bulkPage.schema,{one,other},token);
        QVERIFY(result.error.contains("分区"));
        QVERIFY(!result.commitUnknown);
        result = commitDataChanges(profile,bulkPage.schema,{one,one},token);
        QVERIFY(result.error.contains("不同记录"));
        run("UPDATE " + bulk + " SET label='changed' WHERE tenant=4 AND region='east' AND item=2 IF EXISTS");
        result = commitDataChanges(profile,bulkPage.schema,{one,two},token);
        QVERIFY2(!result.error.isEmpty(), qPrintable(result.error));
        QVERIFY(!result.commitUnknown);
        QCOMPARE(run("SELECT COUNT(*) FROM " + bulk + " WHERE tenant=4 AND region='east'").rows.value(0).value(0).toInt(), 2);
        const auto latest = loadBulk();
        result = commitDataChanges(profile,latest.schema,
            {removeFrom(latest,"east",1),removeFrom(latest,"east",2)},token);
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QCOMPARE(result.deleted, 2);
        QVERIFY(run("SELECT * FROM " + bulk + " WHERE tenant=4 AND region='east'").rows.isEmpty());
        QCOMPARE(run("SELECT label FROM " + bulk + " WHERE tenant=4 AND region='west'").rows.value(0).value(0).toString(),
                 QString("other partition"));
    }

    void ownedCqlSchemaExport() {
        const auto kind = qEnvironmentVariable("NAVIDOG_TEST_CQL_ACCOUNTS_KIND");
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_CQL_ACCOUNTS_PORT");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_CQL_ACCOUNTS_OWNED") != 1 ||
            port <= 0 || (kind != "cassandra" && kind != "scylla"))
            QSKIP("需要独立的 Cassandra 或 ScyllaDB 测试实例");
        ConnectionProfile profile;
        profile.driver = kind == "cassandra" ? DatabaseKind::Cassandra : DatabaseKind::ScyllaDb;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = "cassandra";
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_CQL_ACCOUNTS_PASSWORD");
        profile.tls = false;
        const auto db = connectDatabase(profile);
        const auto token = cancellation();
        const auto suffix = QUuid::createUuid().toString(QUuid::Id128).left(8);
        const auto name = "NdgExport" + suffix;
        const auto keyspace = quoteIdentifier(name, profile.driver);
        const auto other = "ndg_other" + suffix;
        const auto readerRole = "ndg_export_role" + suffix;
        const auto readerSecret = "NavidogExport" + QUuid::createUuid().toString(QUuid::Id128);
        const auto relation = keyspace + ".records";
        const auto view = keyspace + ".by_label";
        const auto run = [&](const QString& sql) {
            const auto result = db->executeDefinition(sql, {}, token);
            if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
            return result;
        };
        const auto cleanup = qScopeGuard([&] {
            for (const auto& target : {keyspace,other})
                try { run("DROP KEYSPACE IF EXISTS " + target); } catch (const std::exception&) {}
            try { run("DROP ROLE IF EXISTS " + readerRole); } catch (const std::exception&) {}
        });
        const QString settings = " WITH replication={'class':'SimpleStrategy','replication_factor':1}";
        run("CREATE KEYSPACE " + keyspace + settings);
        run("CREATE KEYSPACE " + other + settings);
        run("CREATE ROLE " + readerRole + " WITH LOGIN=true AND PASSWORD='" + readerSecret + "'");
        run("GRANT SELECT ON KEYSPACE " + keyspace + " TO " + readerRole);
        run("CREATE TABLE " + other + ".must_stay_out (id int PRIMARY KEY)");
        run("CREATE TYPE " + keyspace + ".address (city text, road text)");
        run("CREATE TABLE " + relation + " (id int PRIMARY KEY, label text, address frozen<" + keyspace +
            ".address>, role_code int) WITH comment='a comment; quoted'");
        run("CREATE INDEX route_code ON " + relation + "(role_code)");
        run("CREATE MATERIALIZED VIEW " + view + " AS SELECT id,label FROM " + relation +
            " WHERE id IS NOT NULL AND label IS NOT NULL PRIMARY KEY(label,id)");
        run("INSERT INTO " + relation + " (id,label) VALUES(5,'source row')");

        const CatalogNode scope{"schema",name,{},name};
        QVERIFY(nodeActions(scope,true,profile.driver).contains(NodeAction::DumpDatabaseSql));
        QVERIFY(!nodeActions(CatalogNode{"schema","system",{},"system"},true,profile.driver)
                     .contains(NodeAction::DumpDatabaseSql));
        auto reader = profile;
        reader.user = readerRole;
        reader.password = readerSecret;
        reader.readOnly = true;
        QTemporaryDir files;
        QVERIFY(files.isValid());
        const auto path = files.filePath("cql-structure.cql");
        const auto error = exportCqlSchema(reader,scope,path,{token,{}});
        QVERIFY2(error.isEmpty(),qPrintable(error));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto script = file.readAll();
        QVERIFY(script.contains("CREATE TYPE"));
        QVERIFY(script.contains("CREATE MATERIALIZED VIEW"));
        QVERIFY(script.contains("CREATE INDEX"));
        QVERIFY(!script.contains("must_stay_out"));
        QVERIFY(!script.contains("source row"));
        QVERIFY(!script.contains(readerSecret.toUtf8()));
        QVERIFY(!script.contains("CREATE ROLE"));
        QVERIFY(!script.contains("PASSWORD"));
        QVERIFY(!exportCqlSchema(profile,scope,path,{token,{}}).isEmpty());
        const auto cancelled = cancellation();
        cancelled->store(true);
        const auto uncreated = files.filePath("cancelled.cql");
        QVERIFY(!exportCqlSchema(profile,scope,uncreated,{cancelled,{}}).isEmpty());
        QVERIFY(!QFileInfo::exists(uncreated));

        run("DROP KEYSPACE " + keyspace);
        const auto bytes = std::string_view(script.constData(), size_t(script.size()));
        for (const auto& span : sql::splitStatements(bytes,scriptDialect(profile.driver))) {
            const auto statement = bytes.substr(span.begin,span.end-span.begin);
            run(QString::fromUtf8(statement.data(),qsizetype(statement.size())));
        }
        QCOMPARE(run("SELECT count(*) FROM " + relation).rows.value(0).value(0).toInt(),0);
        QCOMPARE(run("SELECT count(*) FROM " + view).rows.value(0).value(0).toInt(),0);
        QCOMPARE(run("SELECT count(*) FROM " + other + ".must_stay_out").rows.value(0).value(0).toInt(),0);
    }

    void ownedCqlTableCsvTools() {
        const auto kind = qEnvironmentVariable("NAVIDOG_TEST_CQL_ACCOUNTS_KIND");
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_CQL_ACCOUNTS_PORT");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_CQL_ACCOUNTS_OWNED") != 1 || !port ||
            (kind != "cassandra" && kind != "scylla"))
            QSKIP("需要独立 Cassandra 或 ScyllaDB CSV 测试实例");
        ConnectionProfile profile;
        profile.driver = kind == "scylla" ? DatabaseKind::ScyllaDb : DatabaseKind::Cassandra;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = "cassandra";
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_CQL_ACCOUNTS_PASSWORD");
        profile.tls = false;
        auto db = connectDatabase(profile);
        const auto token = cancellation();
        const auto suffix = QUuid::createUuid().toString(QUuid::Id128).left(8);
        const auto name = "NdgCsv" + suffix;
        const auto keyspace = quoteIdentifier(name, profile.driver);
        const auto readerUser = "ndg_csv_ro_" + suffix;
        const auto relation = keyspace + ".records";
        const auto run = [&](const QString& sql) {
            const auto result = db->executeDefinition(sql, {}, token);
            if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
            return result;
        };
        const auto cleanup = qScopeGuard([&] {
            try { run("DROP KEYSPACE IF EXISTS " + keyspace); } catch (const std::exception&) {}
            try { run("DROP ROLE IF EXISTS " + readerUser); } catch (const std::exception&) {}
        });
        run("CREATE KEYSPACE " + keyspace + " WITH replication={'class':'SimpleStrategy','replication_factor':1}");
        run("CREATE TABLE " + relation + " (p int, id int, label text, payload blob, PRIMARY KEY(p,id))");
        auto reader = profile;
        reader.readOnly = true;
        reader.user = readerUser;
        reader.password = "Ndg" + QUuid::createUuid().toString(QUuid::Id128);
        QVERIFY(db->execute("CREATE ROLE " + readerUser + " WITH LOGIN=true AND PASSWORD='" + reader.password + "'",
                            {}, token).error.isEmpty());
        run("GRANT SELECT ON KEYSPACE " + keyspace + " TO " + readerUser);
        run("INSERT INTO " + relation + " (p,id,label,payload) VALUES (1,0,'contains,comma',0x00ff)");
        for (int id = 1; id < 620; ++id)
            run("INSERT INTO " + relation + " (p,id) VALUES (1," + QString::number(id) + ")");
        CatalogNode node;
        node.kind = "table";
        node.schema = name;
        node.object = node.name = "records";
        QVERIFY(nodeActions(node,true,profile.driver).contains(NodeAction::ExportTable));
        QVERIFY(nodeActions(node,true,profile.driver).contains(NodeAction::Dictionary));
        QVERIFY(supportsTableAction(profile.driver,TableAction::ImportCsv));
        QVERIFY(nodeActions(node,true,profile.driver).contains(NodeAction::ImportTable));

        QTemporaryDir files;
        QVERIFY(files.isValid());
        TableTask task;
        task.node = node;
        task.action = TableAction::ExportCsv;
        task.path = files.filePath("records.csv");
        QVector<qint64> progress;
        const auto exported = runTableTask(reader, task, token, {}, [&](const TaskProgress& state) {
            if (state.unit == TaskUnit::Rows && state.done > 0) progress << state.done;
        });
        QVERIFY2(exported.applied, qPrintable(exported.error));
        QCOMPARE(exported.rows,620);
        QVERIFY(progress.size() >= 3);
        QFile file(task.path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto csv = file.readAll();
        file.close();
        QVERIFY(csv.startsWith("\"p\",\"id\",\"label\",\"payload\"\r\n"));
        QVERIFY(csv.contains("\"contains,comma\",\"base64:AP8=\""));
        QVERIFY(csv.contains("\"1\",\"619\",\\N,\\N"));

        auto stop = cancellation();
        const auto interrupted = runTableTask(reader, task, stop, {}, [&](const TaskProgress& state) {
            if (state.unit == TaskUnit::Rows && state.done > 0) stop->store(true);
        });
        QVERIFY(interrupted.cancelled && !interrupted.applied);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(),csv);
        file.close();

        task.action = TableAction::Dictionary;
        task.path = files.filePath("fields.md");
        const auto dictionary = runTableTask(reader, task, token);
        QVERIFY2(dictionary.applied,qPrintable(dictionary.error));
        QFile markdown(task.path);
        QVERIFY(markdown.open(QIODevice::ReadOnly));
        const auto fields = markdown.readAll();
        QVERIFY(fields.contains("| p | int |"));
        QVERIFY(fields.contains("| payload | blob |"));
    }

    void ownedCqlTableDesign() {
        const auto kind = qEnvironmentVariable("NAVIDOG_TEST_CQL_ACCOUNTS_KIND");
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_CQL_ACCOUNTS_PORT");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_CQL_ACCOUNTS_OWNED") != 1 ||
            port <= 0 || (kind != "cassandra" && kind != "scylla"))
            QSKIP("需要独立 Cassandra 或 ScyllaDB 测试实例");
        ConnectionProfile profile;
        profile.driver = kind == "cassandra" ? DatabaseKind::Cassandra : DatabaseKind::ScyllaDb;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = "cassandra";
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_CQL_ACCOUNTS_PASSWORD");
        profile.tls = false;
        const auto db = connectDatabase(profile);
        const auto cancel = cancellation();
        using Role = CqlColumnRole;
        using Action = CqlTableAction;
        const auto schema = "ndg_design_" + QUuid::createUuid().toString(QUuid::Id128).left(10);
        const CatalogNode folder{"tables", "表", {}, schema};
        const auto run = [&](const QString& sql) {
            const auto result = db->executeDefinition(sql, {}, cancel);
            if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
            return result;
        };
        const auto cleanup = qScopeGuard([&] {
            try { run("DROP KEYSPACE IF EXISTS " + schema); } catch (const std::exception&) {}
        });
        run("CREATE KEYSPACE " + schema + " WITH replication={'class':'SimpleStrategy','replication_factor':1}");
        run("CREATE TYPE " + schema + " . \"ItemType\" (count int, value text)");
        CqlTableRequest create;
        create.name = "EventRows";
        create.options = CqlTableOptions{"fixture's events", 0, 864000};
        create.columns = {{"tenant", "int", Role::PartitionKey}, {"region", "text", Role::PartitionKey},
            {"event_id", "int", Role::ClusteringDesc}, {"workspace_tag", "text", Role::Static},
            {"metadata", "map<text,frozen<tuple<int,text>>>", Role::Regular},
            {"payload", "frozen<\"ItemType\">", Role::Regular}};
        auto unsafe = create;
        unsafe.columns.first().type = "int); DROP KEYSPACE " + schema;
        QVERIFY(!applyCqlTable(profile, folder, unsafe, cancel).applied);
        QVERIFY(nodeActions(folder, true, profile.driver).contains(NodeAction::NewCqlTable));
        auto result = applyCqlTable(profile, folder, create, cancel);
        QVERIFY2(result.applied, qPrintable(result.error));

        const auto tables = loadCatalog(*db, profile, folder, cancel);
        QVERIFY2(tables.error.isEmpty(), qPrintable(tables.error));
        QCOMPARE(tables.nodes.size(), 1);
        const auto table = tables.nodes.first();
        QVERIFY(nodeActions(table, true, profile.driver).contains(NodeAction::AddCqlColumn));
        const auto sqlName = schema + ".\"EventRows\"";
        run("INSERT INTO " + sqlName + " (tenant,region,event_id,workspace_tag) VALUES (4,'east',1,'kept')");
        run("INSERT INTO " + sqlName + " (tenant,region,event_id) VALUES (4,'east',2)");
        QCOMPARE(run("SELECT event_id,workspace_tag FROM " + sqlName + " WHERE tenant=4 AND region='east'")
                     .rows.first().first().toInt(), 2);
        const auto props = readCatalogObjectDetails(*db, profile, table, cancel);
        QVERIFY2(props.error.isEmpty(), qPrintable(props.error));
        QCOMPARE(props.settings.value("comment").toString(), create.options->comment);

        CqlTableRequest options{.action = Action::EditOptions,
                               .options = CqlTableOptions{"edited options", 120, 864000},
                               .previousOptions = create.options};
        result = applyCqlTable(profile, table, options, cancel);
        QVERIFY2(result.applied, qPrintable(result.error));
        QCOMPARE(readCatalogObjectDetails(*db, profile, table, cancel).settings.value("ttl").toInt(), 120);
        QVERIFY(!applyCqlTable(profile, table, options, cancel).applied);
        CqlTableRequest add{.action = Action::AddColumn, .columns = {{"extra", "list<text>"}}};
        result = applyCqlTable(profile, table, add, cancel);
        QVERIFY2(result.applied, qPrintable(result.error));
        auto columns = table;
        columns.kind = "columns";
        const auto find = [&](const QString& name) {
            const auto catalog = loadCatalog(*db, profile, columns, cancel);
            for (const auto& field : catalog.nodes)
                if (field.name == name) return field;
            return CatalogNode{};
        };
        CqlTableRequest rename{.action = Action::RenameKeyColumn, .name = "item", .selectedColumn = find("event_id")};
        result = applyCqlTable(profile, table, rename, cancel);
        QVERIFY2(result.applied, qPrintable(result.error));
        QCOMPARE(run("SELECT item,workspace_tag FROM " + sqlName + " WHERE tenant=4 AND region='east'").rows.first(),
                 (QVector<QVariant>{2, "kept"}));
        CqlTableRequest drop{.action = Action::DropColumn, .selectedColumn = find("extra")};
        QVERIFY(!applyCqlTable(profile, table, drop, cancel).applied);
        QCOMPARE(find("extra").name, QString("extra"));
        drop.confirmation = "extra";
        result = applyCqlTable(profile, table, drop, cancel);
        QVERIFY2(result.applied, qPrintable(result.error));
        QVERIFY(find("extra").name.isEmpty());
        drop.selectedColumn = find("item");
        drop.confirmation = "item";
        QVERIFY(!applyCqlTable(profile, table, drop, cancel).applied);
        auto stale = table;
        stale.key = QUuid::createUuid().toString(QUuid::WithoutBraces);
        QVERIFY(!applyCqlTable(profile, stale, add, cancel).applied);
        QCOMPARE(run("SELECT COUNT(*) FROM " + sqlName).rows.first().first().toInt(), 2);
    }

    void ownedCqlRelationDetails() {
        const auto kind = qEnvironmentVariable("NAVIDOG_TEST_CQL_ACCOUNTS_KIND");
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_CQL_ACCOUNTS_PORT");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_CQL_ACCOUNTS_OWNED") != 1 ||
            port <= 0 || (kind != "cassandra" && kind != "scylla"))
            QSKIP("需要独立、启用物化视图的 Cassandra 或 ScyllaDB 测试实例");
        ConnectionProfile profile;
        profile.driver = kind == "cassandra" ? DatabaseKind::Cassandra : DatabaseKind::ScyllaDb;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = "cassandra";
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_CQL_ACCOUNTS_PASSWORD");
        profile.tls = false;
        const auto db = connectDatabase(profile);
        const auto cancel = cancellation();
        CatalogNode table;
        table.kind = "table";
        table.schema = "ndg_relation_" + QUuid::createUuid().toString(QUuid::Id128).left(10);
        table.object = table.name = "Items";
        const auto source = table.schema + ".\"Items\"";
        const auto cleanup = qScopeGuard([&] {
            try { db->execute("DROP KEYSPACE IF EXISTS " + table.schema, {}, cancel); } catch (const std::exception&) {}
        });
        const auto create = db->execute("CREATE KEYSPACE " + table.schema +
            " WITH replication={'class':'SimpleStrategy','replication_factor':1}", {}, cancel);
        QVERIFY2(create.error.isEmpty(), qPrintable(create.error));
        const auto relation = db->execute("CREATE TABLE " + source +
            " (tenant int, id int, label text, note int static, PRIMARY KEY (tenant,id))"
            " WITH comment='owned source' AND default_time_to_live=600", {}, cancel);
        QVERIFY2(relation.error.isEmpty(), qPrintable(relation.error));
        const auto inserted = db->execute("INSERT INTO " + source + " (tenant,id,label) VALUES (7,11,'visible')", {}, cancel);
        QVERIFY2(inserted.error.isEmpty(), qPrintable(inserted.error));
        auto view = table;
        view.kind = "view";
        view.object = view.name = "owned_view";
        const auto catalogNode = [&](const QString& category, const QString& target) {
            auto parent = table;
            parent.kind = category;
            const auto catalog = loadCatalog(*db, profile, parent, cancel);
            for (const auto& candidate : catalog.nodes)
                if (candidate.object == target) return candidate;
            return CatalogNode{};
        };
        table = catalogNode("tables", table.object);
        QVERIFY(!QUuid(table.key).isNull());
        auto columns = table;
        columns.kind = "columns";
        const auto metadata = loadCatalog(*db, profile, columns, cancel);
        QVERIFY2(metadata.error.isEmpty(), qPrintable(metadata.error));
        auto folder = table;
        folder.kind = "views";
        folder.name = "物化视图";
        folder.object.clear();
        QVERIFY(nodeActions(folder, true, profile.driver).contains(NodeAction::NewCqlView));
        CqlViewRequest request;
        request.name = view.object;
        request.source = table;
        request.sourceColumns = metadata.nodes;
        request.projection = {"tenant", "id", "label"};
        request.keyColumns = {"label", "tenant", "id"};
        request.partitionColumns = 2;
        request.comment = "owned 'view' definition";
        const auto sql = cqlViewSql(profile, folder, request);
        QVERIFY(sql.contains("PRIMARY KEY ((\"label\", \"tenant\"), \"id\")"));
        auto invalid = request;
        invalid.projection << "note";
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, cqlViewSql(profile, folder, invalid));
        invalid = request;
        invalid.keyColumns.removeLast();
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, cqlViewSql(profile, folder, invalid));
        invalid = request;
        invalid.source.key = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto staleSource = applyCqlView(profile, folder, invalid, cancel);
        QVERIFY(staleSource.error.contains("对象已变化"));
        const auto createdView = applyCqlView(profile, folder, request, cancel);
        QVERIFY2(createdView.applied, qPrintable(createdView.error));
        QVERIFY(!applyCqlView(profile, folder, request, cancel).applied);
        view = catalogNode("views", view.object);
        QVERIFY(!QUuid(view.key).isNull());
        const auto queryable = [&] {
            try {
                const auto selected = db->execute("SELECT id FROM " + view.schema + "." + view.object +
                    " WHERE label='visible' AND tenant=7", {}, cancel);
                return selected.error.isEmpty() && selected.rows.size() == 1 && selected.rows[0][0].toInt() == 11;
            } catch (const std::exception&) {
                return false;
            }
        };
        QTRY_VERIFY_WITH_TIMEOUT(queryable(), 20000);

        auto original = readCatalogObjectDetails(*db, profile, view, cancel);
        QVERIFY2(original.error.isEmpty(), qPrintable(original.error));
        QVERIFY(nodeActions(view, true, profile.driver).contains(NodeAction::EditCqlView));
        CqlViewRequest changes;
        changes.previous = CqlViewOptions{original.settings.value("comment").toString(),
                                          original.settings.value("gcGraceSeconds").toInt()};
        changes.comment = "修改后的 '视图'\n注释";
        changes.gcGraceSeconds = 432000;
        const auto edited = applyCqlView(profile, view, changes, cancel);
        QVERIFY2(edited.applied, qPrintable(edited.error));
        const auto updated = readCatalogObjectDetails(*db, profile, view, cancel);
        QVERIFY2(updated.error.isEmpty(), qPrintable(updated.error));
        QCOMPARE(updated.settings.value("comment").toString(), changes.comment);
        QCOMPARE(updated.settings.value("gcGraceSeconds").toInt(), 432000);
        QCOMPARE(catalogNode("views", view.object).key, view.key);
        QVERIFY(queryable());
        const auto staleOptions = applyCqlView(profile, view, changes, cancel);
        QVERIFY(staleOptions.error.contains("设置已变化"));
        for (const auto& node : {table, view}) {
            const auto actions = nodeActions(node, true, profile.driver);
            QVERIFY(actions.contains(NodeAction::ObjectProperties));
            QVERIFY(actions.contains(NodeAction::DropSource));
            const auto details = readCatalogObjectDetails(*db, profile, node, cancel);
            QVERIFY2(details.error.isEmpty(), qPrintable(details.error));
            QVERIFY2(details.warning.isEmpty(), qPrintable(details.warning));
            QVERIFY(details.sql.contains(node.kind == "view" ? "CREATE MATERIALIZED VIEW" : "CREATE TABLE", Qt::CaseInsensitive));
            const auto expected = node.kind == "view" ? qMakePair(QString("源表"), table.name)
                                                       : qMakePair(QString("默认 TTL（秒）"), QString("600"));
            QVERIFY(details.properties.contains(expected));
        }
        auto missing = table;
        missing.object = missing.name = "missing";
        QVERIFY(!readCatalogObjectDetails(*db, profile, missing, cancel).error.isEmpty());
        auto protectedNode = table;
        protectedNode.schema = "system_schema";
        QVERIFY(!nodeActions(protectedNode, true, profile.driver).contains(NodeAction::DropSource));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, catalogObjectChangeSql(profile, protectedNode, CatalogObjectChange::Drop));
        auto stale = table;
        stale.key = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto rejected = changeCatalogObject(profile, stale, CatalogObjectChange::Drop, cancel);
        QVERIFY(rejected.error.contains("对象已变化"));
        const auto dependency = changeCatalogObject(profile, table, CatalogObjectChange::Drop, cancel);
        QVERIFY(!dependency.applied);
        QVERIFY(!dependency.error.isEmpty());
        const auto dropView = changeCatalogObject(profile, view, CatalogObjectChange::Drop, cancel);
        QVERIFY2(dropView.applied, qPrintable(dropView.error));
        QVERIFY(!catalogNode("tables", table.object).key.isEmpty());
        QVERIFY(catalogNode("views", view.object).key.isEmpty());
        const auto dropTable = changeCatalogObject(profile, table, CatalogObjectChange::Drop, cancel);
        QVERIFY2(dropTable.applied, qPrintable(dropTable.error));
        QVERIFY(catalogNode("tables", table.object).key.isEmpty());
    }

    void ownedCqlRoleLifecycle() {
        using Action = AccountAction;
        using Scope = AccountScope;
        const auto kind = qEnvironmentVariable("NAVIDOG_TEST_CQL_ACCOUNTS_KIND");
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_CQL_ACCOUNTS_PORT");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_CQL_ACCOUNTS_OWNED") != 1 ||
            port <= 0 || (kind != "cassandra" && kind != "scylla"))
            QSKIP("需要单独创建且启用账号认证的 Cassandra 或 ScyllaDB 实例");
        ConnectionProfile profile;
        profile.driver = kind == "cassandra" ? DatabaseKind::Cassandra : DatabaseKind::ScyllaDb;
        profile.id = "owned-cql-roles";
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = "cassandra";
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_CQL_ACCOUNTS_PASSWORD");
        profile.tls = false;
        auto db = connectDatabase(profile);
        const auto token = cancellation();
        const auto suffix = QUuid::createUuid().toString(QUuid::Id128).left(10);
        const auto keyspace = "ndg_acl_" + suffix, table = keyspace + ".example";
        const ServerPrincipal group{"ndg_group_" + suffix, {}, PrincipalKind::Role};
        const ServerPrincipal user{"ndg_user_" + suffix, {}, PrincipalKind::User};
        const auto run = [&](const QString& sql) { return db->execute(sql, {}, token); };
        const auto cleanup = qScopeGuard([&] {
            for (const auto& role : {user, group}) {
                try { run("DROP ROLE IF EXISTS " + role.name); } catch (const std::exception&) {}
            }
            try { run("DROP KEYSPACE IF EXISTS " + keyspace); } catch (const std::exception&) {}
        });
        auto result = run("CREATE KEYSPACE " + keyspace +
                          " WITH replication={'class':'SimpleStrategy','replication_factor':1}");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        result = run("CREATE TABLE " + table + " (id INT PRIMARY KEY, label TEXT)");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        result = run("INSERT INTO " + table + "(id,label) VALUES(1,'owned')");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QVERIFY(serverAccountSchemas(*db, profile, token).contains(keyspace));
        QVERIFY(serverAccountObjects(*db, profile, Scope::Relation, keyspace, token).contains("example"));
        QVERIFY(nodeActions("connection", true, profile.driver).contains(NodeAction::ServerAccounts));

        const auto apply = [&](ServerAccountChange request) {
            applyServerAccountChange(*db, profile, request, token);
        };
        ServerAccountChange request;
        request.principal = group;
        apply(request);
        request.principal = user;
        request.password = "Ndg_" + QUuid::createUuid().toString(QUuid::Id128);
        QVERIFY(!previewServerAccountChange(profile, request).contains(request.password));
        apply(request);
        const auto initialPassword = request.password;
        const auto accounts = readServerAccounts(*db, profile, token);
        QVERIFY(std::any_of(accounts.principals.cbegin(), accounts.principals.cend(), [&](const auto& entry) {
            return entry.name == user.name && entry.kind == PrincipalKind::User;
        }));
        QVERIFY(std::any_of(accounts.principals.cbegin(), accounts.principals.cend(), [&](const auto& entry) {
            return entry.name == group.name && entry.kind == PrincipalKind::Role;
        }));
        request = {};
        request.action = Action::Grant;
        request.scope = Scope::Relation;
        request.schema = keyspace;
        request.object = "example";
        request.privilege = "SELECT";
        request.principal = group;
        apply(request);
        const auto grant = request;
        request.scope = Scope::Membership;
        request.principal = user;
        request.object = group.name;
        const auto membership = request;
        apply(request);
        const auto groupGrants = readServerAccountDetails(*db, profile, group, token).permissions.join('\n');
        QVERIFY(groupGrants.contains(table));
        QVERIFY(groupGrants.contains("SELECT"));
        const auto userGrants = readServerAccountDetails(*db, profile, user, token).permissions.join('\n');
        QVERIFY(userGrants.contains(group.name));
        auto login = profile;
        login.user = user.name;
        login.password = initialPassword;
        auto session = connectDatabase(login);
        result = session->execute("SELECT label FROM " + table + " WHERE id=1", {}, token);
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QCOMPARE(result.rows.front().front().toString(), QString("owned"));
        session.reset();

        request = membership;
        request.action = Action::Revoke;
        apply(request);
        request = grant;
        request.action = Action::Revoke;
        apply(request);
        QVERIFY(!readServerAccountDetails(*db, profile, user, token).permissions.join('\n').contains(group.name));
        request = {};
        request.principal = user;
        request.action = Action::Password;
        request.password = "Next_" + QUuid::createUuid().toString(QUuid::Id128);
        apply(request);
        login.password = request.password;
        request.action = Action::Disable;
        apply(request);
        const auto canConnect = [&] {
            try { return bool(connectDatabase(login)); } catch (const std::exception&) { return false; }
        };
        QTRY_VERIFY_WITH_TIMEOUT(!canConnect(), 7500);
        request.action = Action::Enable;
        apply(request);
        QTRY_VERIFY_WITH_TIMEOUT(canConnect(), 7500);
        request.action = Action::Drop;
        apply(request);
        request.principal = group;
        apply(request);
        const auto remaining = readServerAccounts(*db, profile, token);
        QVERIFY(std::none_of(remaining.principals.cbegin(), remaining.principals.cend(), [&](const auto& entry) {
            return entry.name == user.name || entry.name == group.name;
        }));
    }

    void ownedClickHouseViewRenameAndTableProperties() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_ANALYTICAL_DATA_PORT");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_ANALYTICAL_DATA_OWNED") != 1 || port <= 0 ||
            qEnvironmentVariable("NAVIDOG_TEST_ANALYTICAL_DATA_KIND") != "clickhouse")
            QSKIP("需要专用 ClickHouse 测试实例");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::ClickHouse;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = "navidog_owned";
        profile.user = "navidog";
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_ANALYTICAL_DATA_PASSWORD");
        profile.tls = false;
        auto db = connectDatabase(profile);
        const auto token = cancellation();
        const auto suffix = QUuid::createUuid().toString(QUuid::Id128).left(8);
        const auto scope = profile.database + ".";
        const auto table = "ndg_rename_table_" + suffix;
        const auto original = "ndg_original_" + suffix;
        const auto consumer = "ndg_consumer_" + suffix;
        const auto renamed = "renamed display " + suffix;
        const auto renameTarget = scope + quoteIdentifier(renamed, profile.driver);
        const auto run = [&](const QString& sql) {
            const auto result = db->execute(sql, {}, token);
            if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
            return result;
        };
        const auto cleanup = qScopeGuard([&] {
            for (const auto& name : {scope + consumer, scope + original, renameTarget}) {
                try { run("DROP VIEW IF EXISTS " + name + " SYNC"); }
                catch (const std::exception&) {}
            }
            try { run("DROP TABLE IF EXISTS " + scope + table + " SYNC"); }
            catch (const std::exception&) {}
        });
        run("CREATE TABLE " + scope + table + " (id UInt64, note String) ENGINE=MergeTree "
            "PARTITION BY id%2 ORDER BY id COMMENT 'table property fixture'");
        run("INSERT INTO " + scope + table + " VALUES (1,'owned row')");
        run("CREATE VIEW " + scope + original + " AS SELECT id,note FROM " + scope + table);
        run("CREATE VIEW " + scope + consumer + " AS SELECT id FROM " + scope + original);
        CatalogNode folder;
        folder.kind = "views";
        folder.database = profile.database;
        const auto findView = [&](const QString& name) {
            const auto nodes = loadCatalog(*db, profile, folder, token);
            for (const auto& entry : nodes.nodes)
                if (entry.object == name) return entry;
            return CatalogNode{};
        };
        const auto old = findView(original);
        QVERIFY(!QUuid(old.key).isNull());
        QVERIFY(nodeActions(old,true,profile.driver).contains(NodeAction::RenameObject));
        auto unresolved = old;
        unresolved.key.clear();
        QVERIFY(!nodeActions(unresolved,true,profile.driver).contains(NodeAction::RenameObject));
        auto unsupported = old;
        unsupported.detail = "WindowView";
        QVERIFY(!nodeActions(unsupported,true,profile.driver).contains(NodeAction::RenameObject));
        using Change = CatalogObjectChange;
        const auto blocked = changeCatalogObject(profile,old,Change::Rename,token,renamed);
        QVERIFY(!blocked.applied);
        QVERIFY2(blocked.error.contains(consumer), qPrintable(blocked.error));
        QCOMPARE(run("SELECT id FROM " + scope + consumer).rows.value(0).value(0).toInt(),1);
        run("DROP VIEW " + scope + consumer + " SYNC");
        const auto applied = changeCatalogObject(profile,old,Change::Rename,token,renamed);
        QVERIFY2(applied.applied,qPrintable(applied.error));
        const auto current = findView(renamed);
        QCOMPARE(current.key,old.key);
        QCOMPARE(run("SELECT note FROM " + renameTarget).rows.value(0).value(0).toString(),QString("owned row"));
        run("CREATE VIEW " + scope + original + " AS SELECT id FROM " + scope + table);
        const auto stale = changeCatalogObject(profile,old,Change::Rename,token,"unexpected_" + suffix);
        QVERIFY(!stale.applied && stale.error.contains("已变化"));
        QVERIFY(findView(original).key != old.key);

        folder.kind = "tables";
        const auto catalog = loadCatalog(*db,profile,folder,token);
        const auto found = std::find_if(catalog.nodes.cbegin(),catalog.nodes.cend(),
            [&](const CatalogNode& node) { return node.object == table; });
        QVERIFY(found != catalog.nodes.cend());
        QVERIFY(nodeActions(*found,true,profile.driver).contains(NodeAction::ObjectProperties));
        const auto details = readCatalogObjectDetails(*db,profile,*found,token);
        QVERIFY2(details.error.isEmpty(),qPrintable(details.error));
        QVERIFY2(details.sql.contains("CREATE TABLE"),qPrintable(details.warning));
        const auto property = [&](const QString& name) {
            for (const auto& item : details.properties)
                if (item.first == name) return item.second;
            return QString{};
        };
        QCOMPARE(property("引擎"),QString("MergeTree"));
        QCOMPARE(property("注释"),QString("table property fixture"));
        QCOMPARE(property("主键"),QString("id"));
        QVERIFY(property("目录行数").toULongLong() >= 1);
        QVERIFY(!property("分区键").isEmpty());
    }

    void ownedClickHouseDatabaseStructureExport() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_ANALYTICAL_DATA_PORT");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_ANALYTICAL_DATA_OWNED") != 1 || port <= 0 ||
            qEnvironmentVariable("NAVIDOG_TEST_ANALYTICAL_DATA_KIND") != "clickhouse")
            QSKIP("需要专用 ClickHouse 测试实例");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::ClickHouse;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = "navidog_owned";
        profile.user = "navidog";
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_ANALYTICAL_DATA_PASSWORD");
        profile.tls = false;
        auto db = connectDatabase(profile);
        const auto token = cancellation();
        const auto suffix = QUuid::createUuid().toString(QUuid::Id128).left(8);
        CatalogNode database;
        database.kind = "database";
        database.database = "ndg export " + suffix;
        QCOMPARE(nodeActions(database, true, profile.driver).contains(NodeAction::DumpDatabaseSql), true);
        auto system = database;
        system.database = "system";
        QVERIFY(!nodeActions(system, true, profile.driver).contains(NodeAction::DumpDatabaseSql));
        const auto scope = quoteIdentifier(database.database, profile.driver);
        const auto run = [&](const QString& sql) {
            const auto result = db->execute(sql, {}, token);
            if (!result.error.isEmpty())
                throw std::runtime_error(result.error.toStdString());
            return result;
        };
        const auto cleanup = qScopeGuard([&] {
            try { run("DROP DATABASE IF EXISTS " + scope + " SYNC"); }
            catch (const std::exception&) {}
        });
        run("CREATE DATABASE " + scope + " COMMENT 'scope fixture'");
        const auto base = scope + ".orders";
        run("CREATE TABLE " + base + " (id UInt64 COMMENT 'order identifier') ENGINE=MergeTree ORDER BY id");
        auto ordinary = database;
        ordinary.kind = "view";
        ordinary.object = ordinary.name = "z ordinary " + suffix;
        const auto ordinaryName = viewQualifiedName(profile, ordinary);
        const auto createSql = "CREATE VIEW " + ordinaryName + " AS SELECT id FROM " + base;
        auto saved = applySourceChanges(profile, {}, ordinary, createSql, false, token);
        QVERIFY2(saved.applied && saved.definition.exists, qPrintable(saved.error + saved.refreshError));
        auto views = database;
        views.kind = "views";
        const auto catalog = loadCatalog(*db, profile, views, token);
        QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
        const auto listed = std::find_if(catalog.nodes.cbegin(), catalog.nodes.cend(),
            [&](const CatalogNode& node) { return node.object == ordinary.object; });
        QVERIFY(listed != catalog.nodes.cend());
        for (const auto action : {NodeAction::NewSource, NodeAction::EditSource, NodeAction::DropSource, NodeAction::Definition})
            QVERIFY(nodeActions(*listed, true, profile.driver).contains(action));
        saved = applySourceChanges(profile, saved.definition, *listed,
            "CREATE VIEW " + ordinaryName + " AS SELECT id + 1 AS id FROM " + base, false, token);
        QVERIFY2(saved.applied && saved.definition.exists, qPrintable(saved.error + saved.refreshError));
        auto dropProbe = ordinary;
        dropProbe.object = dropProbe.name = "drop probe";
        const auto dropName = viewQualifiedName(profile, dropProbe);
        const auto disposable = applySourceChanges(profile, {}, dropProbe,
            "CREATE VIEW " + dropName + " AS SELECT id FROM " + base, false, token);
        QVERIFY2(disposable.applied, qPrintable(disposable.error));
        const auto removed = changeCatalogObject(profile, disposable.definition.node, CatalogObjectChange::Drop, token);
        QVERIFY2(removed.applied, qPrintable(removed.error));
        QCOMPARE(run("EXISTS TABLE " + dropName).rows.value(0).value(0).toInt(),0);

        const auto nested = scope + ".a_nested";
        run("CREATE VIEW " + nested + " AS WITH scoped_rows AS (SELECT id FROM " + ordinaryName +
            ") SELECT id FROM scoped_rows");
        run("CREATE MATERIALIZED VIEW " + scope + ".b_incoming ENGINE=MergeTree ORDER BY id AS SELECT id FROM " + base);
        run("CREATE MATERIALIZED VIEW " + scope + ".scheduled REFRESH EVERY 1 DAY ENGINE=MergeTree ORDER BY id "
            "EMPTY AS SELECT id FROM " + nested);
        run("CREATE DICTIONARY " + scope + ".external_fixture (id UInt64, label String) PRIMARY KEY id "
            "SOURCE(CLICKHOUSE(HOST 'localhost' PORT 9000 USER 'fixture_source' PASSWORD "
            "'fake-only-for-redaction-test' DB 'somewhere' TABLE 'orders')) LIFETIME(0) LAYOUT(HASHED())");
        run("INSERT INTO " + base + " VALUES (7)");
        QCOMPARE(run("SELECT id FROM " + nested).rows.value(0).value(0).toULongLong(),8ULL);
        QTemporaryDir destination;
        const auto file = destination.filePath("database.sql");
        auto readOnly = profile;
        readOnly.readOnly = true;
        readOnly.user = "ndg_export_ro_" + suffix;
        readOnly.password = QUuid::createUuid().toString(QUuid::Id128);
        const auto removeUser = qScopeGuard([&] {
            try { run("DROP USER IF EXISTS " + readOnly.user); }
            catch (const std::exception&) {}
        });
        QVERIFY(db->execute("CREATE USER " + readOnly.user + " IDENTIFIED BY '" + readOnly.password +
                            "' SETTINGS readonly=1", {}, token).error.isEmpty());
        run("GRANT SHOW TABLES ON " + scope + ".* TO " + readOnly.user);
        run("GRANT SELECT ON system.tables TO " + readOnly.user);
        run("GRANT SELECT ON system.databases TO " + readOnly.user);
        const auto error = exportClickHouseDatabaseSql(readOnly,database,file,{token,{}});
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QFile exportFile(file);
        QVERIFY(exportFile.open(QIODevice::ReadOnly));
        const auto document = exportFile.readAll();
        exportFile.close();
        QVERIFY(document.contains("CREATE DATABASE"));
        QVERIFY(document.contains("scope fixture"));
        QVERIFY(document.contains("order identifier"));
        QVERIFY(document.contains("external_fixture"));
        QVERIFY(!document.contains("CREATE DICTIONARY"));
        QVERIFY(!document.contains("fake-only-for-redaction-test"));
        QVERIFY(!document.contains(".inner_id."));
        QVERIFY(document.contains("EMPTY DEFINER"));
        QVERIFY(!document.contains("INSERT INTO"));
        QVERIFY(!exportClickHouseDatabaseSql(profile, database, file, {token,{}}).isEmpty());
        const auto stopped = cancellation();
        stopped->store(true);
        const auto cancelledFile = destination.filePath("cancelled.sql");
        QVERIFY(!exportClickHouseDatabaseSql(profile, database, cancelledFile, {stopped,{}}).isEmpty());
        QVERIFY(!QFileInfo::exists(cancelledFile));
        QVERIFY(!exportClickHouseDatabaseSql(profile, system, destination.filePath("system.sql"), {token,{}}).isEmpty());

        run("DROP DATABASE " + scope + " SYNC");
        const std::string_view bytes(document.constData(), size_t(document.size()));
        for (const auto& span : sql::splitStatements(bytes, scriptDialect(profile.driver))) {
            const auto statement = bytes.substr(span.begin,span.end-span.begin);
            run(QString::fromUtf8(statement.data(), qsizetype(statement.size())));
        }
        QCOMPARE(run("SELECT count() FROM " + base).rows.value(0).value(0).toULongLong(),0ULL);
        QCOMPARE(run("SELECT count() FROM " + scope + ".b_incoming").rows.value(0).value(0).toULongLong(),0ULL);
        run("INSERT INTO " + base + " VALUES (11)");
        QCOMPARE(run("SELECT id FROM " + nested).rows.value(0).value(0).toULongLong(),12ULL);
        QCOMPARE(run("SELECT id FROM " + scope + ".b_incoming").rows.value(0).value(0).toULongLong(),11ULL);
    }

    void ownedClickHouseMaterializedViews() {
        using Change = CatalogObjectChange;
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_ANALYTICAL_DATA_PORT");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_ANALYTICAL_DATA_OWNED") != 1 || port <= 0 ||
            qEnvironmentVariable("NAVIDOG_TEST_ANALYTICAL_DATA_KIND") != "clickhouse")
            QSKIP("需要专用 ClickHouse 测试实例");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::ClickHouse;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = "navidog_owned";
        profile.user = "navidog";
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_ANALYTICAL_DATA_PASSWORD");
        profile.tls = false;
        profile.advanced.readTimeout = 10;
        auto db = connectDatabase(profile);
        const auto token = cancellation();
        const auto suffix = QUuid::createUuid().toString(QUuid::Id128).left(10);
        auto database = CatalogNode{};
        database.kind = "database";
        database.name = database.database = profile.database;
        const auto makeView = [&](const QString& prefix) {
            auto node = database;
            node.kind = "materializedView";
            node.name = node.object = prefix + suffix;
            return node;
        };
        const auto draft = makeView("ndg_mv_"), scheduled = makeView("ndg_mvs_");
        const auto rename = makeView("ndg renamed ");
        const auto table = profile.database + ".ndg_history_" + suffix;
        const auto target = profile.database + ".ndg_projection_" + suffix;
        const auto qualified = [&](const CatalogNode& node) { return viewQualifiedName(profile, node); };
        const auto run = [&](const QString& sql) { return db->execute(sql, {}, token); };
        const auto cleanup = qScopeGuard([&] {
            for (const auto& node : {draft, scheduled, rename})
                try { run("DROP VIEW IF EXISTS " + qualified(node) + " SYNC"); } catch (const std::exception&) {}
            for (const auto& relation : {target, table})
                try { run("DROP TABLE IF EXISTS " + relation + " SYNC"); } catch (const std::exception&) {}
        });
        for (const auto& relation : {target, table}) {
            const auto ready = run("CREATE TABLE " + relation + " (id UInt64) ENGINE=MergeTree ORDER BY id");
            QVERIFY2(ready.error.isEmpty(), qPrintable(ready.error));
        }
        const auto catalog = loadCatalog(*db, profile, database, token);
        QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
        CatalogNode folder, views;
        for (const auto& node : catalog.nodes) {
            if (node.kind == "materializedViews") folder = node;
            if (node.kind == "views") views = node;
        }
        QCOMPARE(folder.kind, QString("materializedViews"));
        QVERIFY(nodeActions(folder, true, profile.driver).contains(NodeAction::NewSource));
        const auto find = [&](const CatalogNode& parent, const QString& name) {
            const auto list = loadCatalog(*db, profile, parent, token);
            if (!list.error.isEmpty()) throw std::runtime_error(list.error.toStdString());
            for (const auto& node : list.nodes)
                if (node.object == name) return node;
            return CatalogNode{};
        };
        QVERIFY(sourceTemplate(profile, draft).contains("ENGINE = MergeTree"));
        const auto created = applySourceChanges(profile, {}, draft,
            "CREATE MATERIALIZED VIEW " + qualified(draft) + " TO " + target +
            " AS SELECT id FROM " + table + " AS events COMMENT 'keep me'", false, token);
        QVERIFY2(created.applied, qPrintable(created.error));
        QVERIFY2(created.refreshError.isEmpty(), qPrintable(created.refreshError));
        const auto incremental = find(folder, draft.object);
        QVERIFY(!incremental.key.isEmpty());
        QCOMPARE(incremental.key, created.definition.node.key);
        QVERIFY(find(views, draft.object).object.isEmpty());
        const auto menu = nodeActions(incremental, true, profile.driver);
        QVERIFY(menu.contains(NodeAction::EditSource));
        QVERIFY(menu.contains(NodeAction::RenameObject));
        QVERIFY(!menu.contains(NodeAction::RefreshMaterializedView));
        QVERIFY(!changeCatalogObject(profile, incremental, Change::RefreshMaterializedView, token).applied);
        auto result = run("INSERT INTO " + table + " VALUES (1)");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        auto sql = created.definition.sql;
        QVERIFY(sql.contains("SELECT id"));
        sql.replace("SELECT id", "SELECT id * 2 AS id");
        const auto changed = applySourceChanges(profile, created.definition, incremental, sql, false, token);
        QVERIFY2(changed.applied, qPrintable(changed.error));
        QVERIFY2(changed.refreshError.isEmpty(), qPrintable(changed.refreshError));
        QCOMPARE(changed.definition.node.key, incremental.key);
        QVERIFY(!applySourceChanges(profile, created.definition, incremental, sql, false, token).applied);
        result = run("INSERT INTO " + table + " VALUES (2)");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        result = run("SELECT id FROM " + target + " ORDER BY id");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QCOMPARE(result.rows.size(), 2);
        QCOMPARE(result.rows.last().front().toULongLong(), 4ULL);
        QCOMPARE(find(folder, draft.object).comment, QString("keep me"));
        const auto renamed = changeCatalogObject(profile, incremental, Change::Rename, token, rename.object);
        QVERIFY2(renamed.applied, qPrintable(renamed.error));
        const auto current = find(folder, rename.object);
        QCOMPARE(current.key, incremental.key);
        const auto deleted = changeCatalogObject(profile, current, Change::Drop, token);
        QVERIFY2(deleted.applied, qPrintable(deleted.error));
        result = run("SELECT count() FROM " + target);
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QCOMPARE(result.rows.front().front().toULongLong(), 2ULL);

        const auto refreshable = applySourceChanges(profile, {}, scheduled,
            "CREATE MATERIALIZED VIEW " + qualified(scheduled) +
            " REFRESH EVERY 1 DAY ENGINE=MergeTree ORDER BY id EMPTY AS SELECT id FROM " + table,
            false, token);
        QVERIFY2(refreshable.applied, qPrintable(refreshable.error));
        QVERIFY2(refreshable.refreshError.isEmpty(), qPrintable(refreshable.refreshError));
        const auto periodic = find(folder, scheduled.object);
        QVERIFY(periodic.tableProperties["scheduledRefresh"].toBool());
        QVERIFY(nodeActions(periodic, true, profile.driver).contains(NodeAction::RefreshMaterializedView));
        auto stale = periodic;
        stale.key = QUuid::createUuid().toString(QUuid::WithoutBraces);
        QVERIFY(!changeCatalogObject(profile, stale, Change::Drop, token).applied);
        const auto refreshed = changeCatalogObject(profile, periodic, Change::RefreshMaterializedView, token);
        QVERIFY2(refreshed.applied, qPrintable(refreshed.error));
        DataPageRequest request;
        request.node = periodic;
        request.order = {{"id", true}};
        const auto rows = readDataPage(profile, request, token);
        QVERIFY2(rows.error.isEmpty(), qPrintable(rows.error));
        QCOMPARE(rows.result.rows.size(), 2);
        QVERIFY(!rows.editable);
        const auto details = readCatalogObjectDetails(*db, profile, periodic, token);
        QVERIFY(details.sql.contains("REFRESH EVERY"));
        QVERIFY(std::any_of(details.properties.cbegin(), details.properties.cend(),
                           [](const auto& prop) { return prop.first == "刷新状态"; }));
        const auto removed = changeCatalogObject(profile, periodic, Change::Drop, token);
        QVERIFY2(removed.applied, qPrintable(removed.error));
    }

    void ownedAnalyticalDataBrowsing() {
        const auto kind = qEnvironmentVariable("NAVIDOG_TEST_ANALYTICAL_DATA_KIND");
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_ANALYTICAL_DATA_PORT");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_ANALYTICAL_DATA_OWNED") != 1 ||
            port <= 0 || (kind != "clickhouse" && kind != "trino"))
            QSKIP("需要单独创建的 ClickHouse 或 Trino 实例");
        const bool clickhouse = kind == "clickhouse";
        ConnectionProfile p;
        p.driver = clickhouse ? DatabaseKind::ClickHouse : DatabaseKind::Trino;
        p.host = "127.0.0.1";
        p.port = port;
        p.database = clickhouse ? "navidog_owned" : "memory";
        p.user = "navidog";
        p.password = qEnvironmentVariable("NAVIDOG_TEST_ANALYTICAL_DATA_PASSWORD");
        p.jdbcDriverJar = qEnvironmentVariable("NAVIDOG_TEST_ANALYTICAL_DATA_JAR");
        p.tls = false;
        p.advanced.readTimeout = 20;
        auto db = connectDatabase(p);
        const auto token = cancellation();
        const auto name = "ndg_data_" + QUuid::createUuid().toString(QUuid::Id128).left(10);
        const auto table = clickhouse ? p.database + "." + name : "memory.default." + name;
        const auto run = [&](const QString& sql) { return db->execute(sql, {}, token); };
        const auto cleanup = qScopeGuard([&] { run("DROP TABLE IF EXISTS " + table); });
        const auto ddl = run("CREATE TABLE " + table + (clickhouse
            ? " (id UInt64, label String, priority Nullable(Int32)) ENGINE=MergeTree ORDER BY id"
            : " (id BIGINT, label VARCHAR, priority INTEGER)"));
        QVERIFY2(ddl.error.isEmpty(), qPrintable(ddl.error));
        const auto inserted = run("INSERT INTO " + table +
                                  " VALUES (1,'apple',NULL),(2,'pear',2),(3,'apricot',2),(4,'x_%',1)");
        QVERIFY2(inserted.error.isEmpty(), qPrintable(inserted.error));

        DataPageRequest request;
        request.node.kind = "table";
        request.node.name = request.node.object = name;
        request.node.database = p.database;
        if (!clickhouse) request.node.schema = "default";
        request.pageSize = 2;
        request.order = {{"id", false}};
        DataPageReader reader;
        auto page = reader.read(p, request, token);
        QVERIFY2(page.error.isEmpty(), qPrintable(page.error));
        QVERIFY(!page.editable);
        QVERIFY(!page.keyset);
        QVERIFY(page.hasMore);
        QCOMPARE(page.result.columns, QStringList({"id", "label", "priority"}));
        QCOMPARE(page.result.rows.size(), 2);
        QCOMPARE(page.result.rows.front().front().toInt(), 1);
        QVERIFY(page.result.rows.front()[2].isNull());

        request.offset = 2;
        page = reader.read(p, request, token);
        QVERIFY2(page.error.isEmpty(), qPrintable(page.error));
        QCOMPARE(page.result.rows.front().front().toInt(), 3);
        QVERIFY(!page.hasMore);
        request.offset = 0;
        request.order = {{"priority", true}, {"id", true}};
        request.filters = {{"label", DataFilter::Contains, "ap"}, {"id", DataFilter::AtLeast, "2"}};
        page = reader.read(p, request, token);
        QVERIFY2(page.error.isEmpty(), qPrintable(page.error));
        QCOMPARE(page.result.rows.size(), 1);
        QCOMPARE(page.result.rows.front().front().toInt(), 3);
        request.filters = {{"label", DataFilter::StartsWith, "x_%"}};
        page = reader.read(p, request, token);
        QVERIFY2(page.error.isEmpty(), qPrintable(page.error));
        QCOMPARE(page.result.rows.size(), 1);
        QCOMPARE(page.result.rows.front().front().toInt(), 4);
        request.filters.clear();
        request.filterExpression = "priority IS NULL";
        page = reader.read(p, request, token);
        QVERIFY2(page.error.isEmpty(), qPrintable(page.error));
        QCOMPARE(page.result.rows.size(), 1);
        QCOMPARE(page.result.rows.front().front().toInt(), 1);
        DataRowChange change;
        change.state = DataRowState::Deleted;
        change.original = change.values = page.result.rows.front();
        QVERIFY(!commitDataChanges(p, page.schema, {change}, token).error.isEmpty());
    }

    void ownedMaterializedViewSettings() {
        using Change = CatalogObjectChange;
        const auto kind = qEnvironmentVariable("NAVIDOG_TEST_TABLESPACE_KIND");
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_TABLESPACE_PORT");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_TABLESPACE_OWNED") != 1 ||
            port <= 0 || (kind != "postgres" && kind != "oracle"))
            QSKIP("需要单独创建的 PostgreSQL 或 Oracle 实例");
        const bool oracle = kind == "oracle";
        ConnectionProfile admin;
        admin.driver = oracle ? DatabaseKind::Oracle : DatabaseKind::PostgreSQL;
        admin.host = "127.0.0.1";
        admin.port = port;
        admin.user = qEnvironmentVariable("NAVIDOG_TEST_TABLESPACE_USER");
        admin.password = qEnvironmentVariable("NAVIDOG_TEST_TABLESPACE_PASSWORD");
        admin.database = qEnvironmentVariable("NAVIDOG_TEST_TABLESPACE_DATABASE");
        admin.tls = false;
        auto instance = connectDatabase(admin);
        const auto token = cancellation();
        const auto suffix = QUuid::createUuid().toString(QUuid::Id128).left(10);
        const auto role = "NDG_MV_" + suffix.toUpper();
        const auto serverPath = qEnvironmentVariable("NAVIDOG_TEST_TABLESPACE_PATH");
        const auto space = "ndg_mat_" + suffix;
        const auto adminRun = [&](const QString& sql) { return instance->execute(sql, {}, token); };

        auto p = admin;
        const auto schema = oracle ? role : QString("public");
        const auto object = oracle ? "MV_" + suffix.toUpper() : "mv_" + suffix;
        const auto target = schema + "." + object;
        const auto table = schema + "." + (oracle ? "T_" + suffix.toUpper() : "t_" + suffix);
        const auto cleanup = qScopeGuard([&] {
            if (oracle) {
                try { adminRun("DROP USER " + role + " CASCADE"); } catch (const std::exception&) {}
            } else {
                for (const auto& statement : {"DROP MATERIALIZED VIEW IF EXISTS " + target,
                         "DROP TABLE IF EXISTS " + table, "DROP TABLESPACE IF EXISTS " + space,
                         "DROP ROLE IF EXISTS " + role}) {
                    try { adminRun(statement); } catch (const std::exception&) {}
                }
            }
        });
        if (oracle) {
            p.user = role;
            p.password = "Ndg_" + QUuid::createUuid().toString(QUuid::Id128);
            for (const auto& statement : QStringList{
                    "CREATE USER " + role + " IDENTIFIED BY \"" + p.password + "\"",
                    "GRANT CREATE SESSION, CREATE TABLE, CREATE MATERIALIZED VIEW, QUERY REWRITE TO " + role,
                    "ALTER USER " + role + " QUOTA 64M ON USERS"}) {
                const auto saved = adminRun(statement);
                QVERIFY2(saved.error.isEmpty(), qPrintable(saved.error));
            }
        } else {
            const auto roleResult = adminRun("CREATE ROLE " + role);
            QVERIFY2(roleResult.error.isEmpty(), qPrintable(roleResult.error));
            CatalogNode folder;
            folder.kind = "tablespaces";
            TablespaceRequest request;
            request.name = space;
            request.location = serverPath;
            const auto storage = applyTablespace(p, folder, request, token);
            QVERIFY2(storage.applied, qPrintable(storage.error));
        }
        auto db = connectDatabase(p);
        const auto run = [&](const QString& sql) { return db->execute(sql, {}, token); };
        auto result = run("CREATE TABLE " + table + " (id INTEGER PRIMARY KEY, amount INTEGER)");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        result = run("INSERT INTO " + table + " VALUES (1, 30)");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        result = run("CREATE MATERIALIZED VIEW " + target + (oracle ? " REFRESH COMPLETE ON DEMAND" : "") +
            " AS SELECT id, SUM(amount) AS total, COUNT(*) AS cnt FROM " + table + " GROUP BY id");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        auto node = CatalogNode{};
        node.kind = "materializedView";
        node.name = node.object = object;
        node.schema = schema;
        node.database = oracle ? QString{} : p.database;
        const auto settings = nodeActions(node, true, p.driver);
        QVERIFY(settings.contains(NodeAction::EditMaterializedViewSettings));
        const auto change = [&](Change setting, const QString& value) {
            return changeCatalogObject(p, node, setting, token, value);
        };
        if (oracle) {
            auto changed = change(Change::SetMaterializedViewRefreshMethod, "FORCE");
            QVERIFY2(changed.applied, qPrintable(changed.error));
            changed = change(Change::SetMaterializedViewRefreshMode, "DEMAND");
            QVERIFY2(changed.applied, qPrintable(changed.error));
            changed = change(Change::SetMaterializedViewRewrite, "Y");
            QVERIFY2(changed.applied, qPrintable(changed.error));
            const auto details = readCatalogObjectDetails(*db, p, node, token);
            QCOMPARE(details.settings.value("refreshMethod").toString(), QString("FORCE"));
            QCOMPARE(details.settings.value("refreshMode").toString(), QString("DEMAND"));
            QCOMPARE(details.settings.value("rewrite").toString(), QString("Y"));
            QVERIFY(!change(Change::SetMaterializedViewRefreshMethod, "force; SELECT 1").applied);
        } else {
            auto changed = change(Change::SetMaterializedViewTablespace, space);
            QVERIFY2(changed.applied, qPrintable(changed.error));
            changed = change(Change::SetMaterializedViewComment, "保留缓存 '\\ 摘要");
            QVERIFY2(changed.applied, qPrintable(changed.error));
            changed = change(Change::SetMaterializedViewOwner, role.toLower());
            QVERIFY2(changed.applied, qPrintable(changed.error));
            const auto details = readCatalogObjectDetails(*db, p, node, token);
            QCOMPARE(details.settings.value("owner").toString(), role.toLower());
            QCOMPARE(details.settings.value("tablespace").toString(), space);
            QCOMPARE(details.settings.value("comment").toString(), QString("保留缓存 '\\ 摘要"));
        }
        result = run("SELECT total FROM " + target);
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QCOMPARE(result.rows.front().front().toInt(), 30);
    }

    void ownedOpenGaussMaterializedViews() {
        using Change = CatalogObjectChange;
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_JDBC_GRID_PORT");
        const auto jar = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_JAR");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_JDBC_GRID_OWNED") != 1 || !port || jar.isEmpty() ||
            qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_KIND") != "opengauss")
            QSKIP("需要专用 openGauss 测试实例及官方 JDBC 驱动");
        ConnectionProfile p;
        p.driver = DatabaseKind::OpenGauss;
        p.host = "127.0.0.1";
        p.port = port;
        p.database = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_DATABASE");
        p.user = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_USER");
        p.password = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_PASSWORD");
        p.jdbcDriverJar = jar;
        p.tls = false;
        auto db = connectDatabase(p);
        const auto token = cancellation();
        const auto suffix = QUuid::createUuid().toString(QUuid::Id128).left(10);
        const auto table = "public.ndg_mv_base_" + suffix;
        const auto fullName = "ndg_mv_" + suffix, renamed = "ndg_mv_r_" + suffix;
        const auto incrementalName = "ndg_mvi_" + suffix;
        const auto run = [&](const QString& sql) { return db->execute(sql, {}, token); };
        const auto cleanup = qScopeGuard([&] {
            for (const auto& mv : {fullName, renamed, incrementalName}) {
                try { run("DROP MATERIALIZED VIEW IF EXISTS public." + mv); } catch (const std::exception&) {}
            }
            try { run("DROP TABLE IF EXISTS " + table); } catch (const std::exception&) {}
        });
        auto result = run("CREATE TABLE " + table + " (id INTEGER PRIMARY KEY)");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        result = run("INSERT INTO " + table + " VALUES (1)");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));

        CatalogNode schema;
        schema.kind = "schema";
        schema.database = p.database;
        schema.name = schema.schema = "public";
        const auto folder = [&] {
            const auto catalog = loadCatalog(*db, p, schema, token);
            for (const auto& node : catalog.nodes)
                if (node.kind == "materializedViews") return node;
            return CatalogNode{};
        }();
        QCOMPARE(folder.kind, QString("materializedViews"));
        const auto list = [&](const QString& name) {
            const auto catalog = loadCatalog(*db, p, folder, token);
            if (!catalog.error.isEmpty()) throw std::runtime_error(catalog.error.toStdString());
            for (const auto& node : catalog.nodes)
                if (node.object == name) return node;
            return CatalogNode{};
        };
        auto draft = schema;
        draft.kind = "materializedView";
        draft.name = draft.object = fullName;
        const auto created = applySourceChanges(p, {}, draft,
            "CREATE MATERIALIZED VIEW public." + fullName + " AS SELECT id FROM " + table, false, token);
        QVERIFY2(created.applied, qPrintable(created.error));
        QVERIFY2(created.refreshError.isEmpty(), qPrintable(created.refreshError));
        const auto full = list(fullName);
        QVERIFY(!full.key.isEmpty());
        QVERIFY(!full.tableProperties["incremental"].toBool());
        QVERIFY(nodeActions(full, true, p.driver).contains(NodeAction::RenameObject));
        const auto definition = readSourceDefinition(*db, p, full, token);
        QVERIFY(definition.sql.startsWith("CREATE MATERIALIZED VIEW "));
        QVERIFY(definition.sql.contains("ndg_mv_base_"));

        draft.name = draft.object = incrementalName;
        const auto incrementalCreated = applySourceChanges(p, {}, draft,
            "CREATE INCREMENTAL MATERIALIZED VIEW public." + incrementalName +
            " AS SELECT id FROM " + table, false, token);
        QVERIFY2(incrementalCreated.applied, qPrintable(incrementalCreated.error));
        QVERIFY2(incrementalCreated.refreshError.isEmpty(), qPrintable(incrementalCreated.refreshError));
        const auto incremental = list(incrementalName);
        QVERIFY(incremental.tableProperties["incremental"].toBool());
        const auto delta = readSourceDefinition(*db, p, incremental, token);
        QVERIFY(delta.sql.startsWith("CREATE INCREMENTAL MATERIALIZED VIEW "));

        result = run("INSERT INTO " + table + " VALUES (2)");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        for (const auto& mv : {full, incremental}) {
            const auto refreshed = changeCatalogObject(p, mv, Change::RefreshMaterializedView, token);
            QVERIFY2(refreshed.applied, qPrintable(refreshed.error));
            result = run("SELECT COUNT(*) FROM public." + mv.object);
            QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
            QCOMPARE(result.rows.front().front().toInt(), 2);
        }
        const auto renamedResult = changeCatalogObject(p, full, Change::Rename, token, renamed);
        QVERIFY2(renamedResult.applied, qPrintable(renamedResult.error));
        QVERIFY(!changeCatalogObject(p, full, Change::Drop, token).applied);
        const auto renamedNode = list(renamed);
        QCOMPARE(renamedNode.key, full.key);
        DataPageRequest request;
        request.node = renamedNode;
        request.order = {{"id", false}};
        const auto rows = readDataPage(p, request, token);
        QVERIFY2(rows.error.isEmpty(), qPrintable(rows.error));
        QCOMPARE(rows.result.rows.size(), 2);
        QVERIFY(!rows.editable);
        for (const auto& mv : {renamedNode, incremental}) {
            const auto dropped = changeCatalogObject(p, mv, Change::Drop, token);
            QVERIFY2(dropped.applied, qPrintable(dropped.error));
            QVERIFY(list(mv.object).object.isEmpty());
        }
    }

    void ownedOpenGaussTablespaces() {
        using Action = TablespaceAction;
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_JDBC_GRID_PORT");
        const auto jar = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_JAR");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_JDBC_GRID_OWNED") != 1 || !port || jar.isEmpty() ||
            qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_KIND") != "opengauss")
            QSKIP("需要单独创建的 openGauss 实例及官方 JDBC 驱动");
        ConnectionProfile p;
        p.driver = DatabaseKind::OpenGauss;
        p.host = "127.0.0.1";
        p.port = port;
        p.database = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_DATABASE");
        p.user = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_USER");
        p.password = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_PASSWORD");
        p.jdbcDriverJar = jar;
        p.tls = false;
        auto db = connectDatabase(p);
        const auto token = cancellation();
        const auto suffix = QUuid::createUuid().toString(QUuid::Id128).left(10);
        const auto name = "ndg_ts_" + suffix, renamed = "ndg_r_ts_" + suffix;
        const auto table = "public.ndg_t_" + suffix;
        const auto execute = [&](const QString& sql) { return db->execute(sql, {}, token); };
        const auto cleanup = qScopeGuard([&] {
            execute("DROP TABLE IF EXISTS " + table);
            execute("DROP TABLESPACE IF EXISTS " + renamed);
            execute("DROP TABLESPACE IF EXISTS " + name);
        });
        CatalogNode folder;
        folder.kind = "tablespaces";
        const auto root = loadCatalog(*db, p, {}, token);
        QVERIFY2(root.error.isEmpty(), qPrintable(root.error));
        QVERIFY(std::any_of(root.nodes.cbegin(), root.nodes.cend(), [](const auto& node) {
            return node.kind == "tablespaces";
        }));
        const auto find = [&](const QString& target) {
            const auto listing = loadTablespaces(*db, p, token);
            if (!listing.error.isEmpty()) throw std::runtime_error(listing.error.toStdString());
            for (const auto& node : listing.nodes)
                if (node.object == target) return node;
            return CatalogNode{};
        };
        const auto system = find("pg_default");
        QCOMPARE(system.kind, QString("tablespace"));
        QVERIFY(tablespaceActions(p, system).isEmpty());
        TablespaceRequest request;
        request.action = Action::Create;
        request.name = name;
        request.location = "navidog_owned/" + name;
        request.relative = true;
        const auto created = applyTablespace(p, folder, request, token);
        QVERIFY2(created.applied, qPrintable(created.error));
        const auto original = find(name);
        QCOMPARE(original.kind, QString("tablespace"));
        QVERIFY(original.tableProperties["location"].toString().endsWith(name));
        request.action = Action::Rename;
        request.name = renamed;
        auto changed = applyTablespace(p, original, request, token);
        QVERIFY2(changed.applied, qPrintable(changed.error));
        const auto node = find(renamed);
        QCOMPARE(node.key, original.key);
        request.action = Action::SetComment;
        request.comment = "独立 fixture ' 注释";
        changed = applyTablespace(p, node, request, token);
        QVERIFY2(changed.applied, qPrintable(changed.error));
        QCOMPARE(find(renamed).comment, request.comment);
        const auto properties = readTablespaceDetails(*db, p, node, token);
        QVERIFY2(properties.error.isEmpty(), qPrintable(properties.error));
        TableDefinition desired;
        desired.node.kind = "table";
        desired.node.database = p.database;
        desired.node.schema = "public";
        desired.node.name = desired.node.object = table.section('.', -1);
        desired.columns = {{.name="id", .type="INTEGER", .nullable=false, .primaryKey=1}};
        desired.tablespace = renamed;
        auto design = applyTableChanges(p, {}, desired, token);
        QVERIFY2(design.error.isEmpty(), qPrintable(design.error));
        QVERIFY2(design.refreshError.isEmpty(), qPrintable(design.refreshError));
        QCOMPARE(design.definition.tablespace, renamed);
        auto indexed = design.definition;
        TableObject index;
        index.name = "ndg_gauss_storage_ix";
        index.expression = "id";
        index.tablespace = renamed;
        indexed.objects << index;
        design = applyTableChanges(p, design.definition, indexed, token);
        QVERIFY2(design.error.isEmpty(), qPrintable(design.error));
        QVERIFY2(design.refreshError.isEmpty(), qPrintable(design.refreshError));
        QCOMPARE(design.definition.objects.last().tablespace, renamed);
        indexed = design.definition;
        indexed.objects.last().tablespace = "pg_default";
        design = applyTableChanges(p, design.definition, indexed, token);
        QVERIFY2(design.error.isEmpty(), qPrintable(design.error));
        QVERIFY2(design.refreshError.isEmpty(), qPrintable(design.refreshError));
        QCOMPARE(design.appliedStatements, 1);
        QVERIFY(design.definition.objects.last().tablespace != renamed);
        auto ddl = execute("INSERT INTO " + table + " VALUES (42)");
        QVERIFY2(ddl.error.isEmpty(), qPrintable(ddl.error));
        request.action = Action::Drop;
        QVERIFY(!applyTablespace(p, node, request, token).applied);
        auto previous = readTableDefinition(*db, p, desired.node, token);
        auto moved = previous;
        moved.tablespace = "pg_default";
        design = applyTableChanges(p, previous, moved, token);
        QVERIFY2(design.error.isEmpty(), qPrintable(design.error));
        QVERIFY2(design.refreshError.isEmpty(), qPrintable(design.refreshError));
        ddl = execute("SELECT id FROM " + table);
        QVERIFY2(ddl.error.isEmpty(), qPrintable(ddl.error));
        QCOMPARE(ddl.rows.front().front().toInt(), 42);
        ddl = execute("DROP TABLE " + table);
        QVERIFY2(ddl.error.isEmpty(), qPrintable(ddl.error));
        changed = applyTablespace(p, node, request, token);
        QVERIFY2(changed.applied, qPrintable(changed.error));
    }

    void ownedDb2SchemaExport() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_JDBC_GRID_PORT");
        const auto jar = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_JAR");
        const auto destinationDatabase = qEnvironmentVariable("NAVIDOG_TEST_DB2_SCHEMA_EXPORT_TARGET");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_JDBC_GRID_OWNED") != 1 || !port || jar.isEmpty() ||
            qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_KIND") != "db2" || destinationDatabase.isEmpty())
            QSKIP("需要专用 Db2 LUW 源数据库和空的恢复数据库");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Db2;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_DATABASE");
        profile.user = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_USER");
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_PASSWORD");
        profile.jdbcDriverJar = jar;
        profile.tls = false;
        QVERIFY(profile.database.compare(destinationDatabase, Qt::CaseInsensitive) != 0);
        auto target = profile;
        target.database = destinationDatabase;

        const auto db = connectDatabase(profile);
        const auto restored = connectDatabase(target);
        const auto token = cancellation();
        const auto run = [&](Database& database, const QString& sql) {
            const auto result = database.executeDefinition(sql, {}, token);
            if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
            return result;
        };
        const auto scalar = [&](Database& database, const QString& sql) {
            return run(database, sql).rows.value(0).value(0);
        };
        const auto suffix = QUuid::createUuid().toString(QUuid::Id128).left(10);
        const auto schema = "Ndg Export " + suffix;
        const auto source = quoteIdentifier(schema, profile.driver);
        const auto other = "NDG_OTHER_" + suffix;
        const auto parent = source + ".PARENT", child = source + ".CHILD", sourceView = source + ".SHOW_ITEMS";
        const auto routine = source + ".TRIPLE", trigger = source + ".CHECK_ID";
        const auto sequence = source + ".SEQ_OWNED";
        const auto cleanup = qScopeGuard([&] {
            for (auto* database : {db.get(), restored.get()}) {
                for (const auto& sql : {"DROP TRIGGER " + trigger, "DROP VIEW " + sourceView, "DROP FUNCTION " + routine,
                                        "DROP TABLE " + child, "DROP TABLE " + parent, "DROP SEQUENCE " + sequence,
                                        "DROP SCHEMA " + source + " RESTRICT"}) {
                    try { run(*database, sql); } catch (const std::exception&) {}
                }
            }
            try { run(*db, "DROP TABLE " + other + ".SHOULD_NOT_EXPORT"); } catch (const std::exception&) {}
            try { run(*db, "DROP SCHEMA " + other + " RESTRICT"); } catch (const std::exception&) {}
        });
        run(*db, "CREATE SCHEMA " + source);
        run(*db, "CREATE SCHEMA " + other);
        run(*db, "CREATE TABLE " + other + ".SHOULD_NOT_EXPORT (ID INT)");
        run(*db, "CREATE TABLE " + parent + " (ID INTEGER NOT NULL PRIMARY KEY, TITLE VARCHAR(40))");
        run(*db, "CREATE TABLE " + child + " (ID INTEGER NOT NULL PRIMARY KEY, PARENT_ID INTEGER REFERENCES " + parent + "(ID))");
        run(*db, "CREATE VIEW " + sourceView + " AS SELECT ID,TITLE FROM " + parent);
        run(*db, "CREATE SEQUENCE " + sequence + " START WITH 9");
        run(*db, "COMMENT ON TABLE " + parent + " IS 'Db2 export notes; support@example.invalid'");
        run(*db, "CREATE FUNCTION " + routine + "(N INT) RETURNS INT LANGUAGE SQL DETERMINISTIC"
                 " NO EXTERNAL ACTION RETURN N * 3");
        run(*db, "CREATE TRIGGER " + trigger + " NO CASCADE BEFORE INSERT ON " + parent +
                 " REFERENCING NEW AS N FOR EACH ROW BEGIN ATOMIC IF N.ID < 0 THEN SIGNAL SQLSTATE '75000'; END IF; END");
        run(*db, "INSERT INTO " + parent + " VALUES(1,'source row must stay in source')");

        const auto staged = [&] {
            if (!scalar(*db,"SELECT COUNT(*) FROM SYSCAT.TABLES WHERE TABSCHEMA='SYSTOOLS' AND TABNAME='DB2LOOK_INFO'").toInt())
                return 0;
            return scalar(*db,"SELECT COUNT(*) FROM SYSTOOLS.DB2LOOK_INFO").toInt();
        };
        const int countBefore = staged();
        const CatalogNode node{"schema", schema, profile.database, schema};
        QVERIFY(nodeActions(node, true, profile.driver).contains(NodeAction::DumpDatabaseSql));
        QTemporaryDir fixture;
        QVERIFY(fixture.isValid());
        const auto path = fixture.filePath("db2-structure.sql");
        const auto error = exportDb2SchemaSql(profile, node, path, {token, {}});
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QCOMPARE(staged(), countBefore);
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto script = file.readAll();
        QVERIFY(!script.contains("SHOULD_NOT_EXPORT"));
        QVERIFY(!script.contains("AUTHORIZATION"));
        QVERIFY(!script.contains("source row must stay in source"));
        QVERIFY(!script.contains(profile.password.toUtf8()));
        QCOMPARE(script.count("CREATE SCHEMA"), 1);
        QVERIFY(script.contains("support@example.invalid"));
        const auto cancelled = cancellation();
        cancelled->store(true);
        const auto unused = fixture.filePath("cancelled.sql");
        QVERIFY(!exportDb2SchemaSql(profile,node,unused,{cancelled,{}}).isEmpty());
        QVERIFY(!QFileInfo::exists(unused));
        QVERIFY(!exportDb2SchemaSql(profile,node,path,{token,{}}).isEmpty());

        const auto bytes = std::string_view(script.constData(), size_t(script.size()));
        const auto lexed = sql::lex(bytes, sql::Dialect::SQLite);
        QVERIFY(lexed.diagnostics.empty());
        size_t begin = 0;
        for (const auto& part : lexed.tokens) {
            if (part.kind != sql::TokenKind::Symbol || bytes[part.begin] != '@') continue;
            // Line comments, quoted identifiers, and literals may contain the CLP terminator.
            const auto fragment = QString::fromUtf8(bytes.data()+begin, qsizetype(part.begin-begin));
            run(*restored, fragment);
            begin = part.end;
        }
        QVERIFY(QString::fromUtf8(bytes.data()+begin, qsizetype(bytes.size()-begin)).trimmed().isEmpty());
        QCOMPARE(scalar(*restored,"SELECT COUNT(*) FROM " + sourceView).toInt(), 0);
        QCOMPARE(scalar(*restored,"VALUES " + routine + "(7)").toInt(), 21);
        QCOMPARE(scalar(*restored,"VALUES NEXT VALUE FOR " + sequence).toInt(), 9);
        run(*restored, "INSERT INTO " + parent + " VALUES(7,'restored')");
        run(*restored, "INSERT INTO " + child + " VALUES(3,7)");
        QCOMPARE(scalar(*restored,"SELECT ID FROM " + sourceView).toInt(), 7);
        QString triggerError;
        try {
            triggerError = restored->execute("INSERT INTO " + parent + " VALUES(-7,'trigger rejection')", {}, token).error;
        } catch (const std::exception& error) {
            triggerError = QString::fromUtf8(error.what());
        }
        QVERIFY2(triggerError.contains("75000"), qPrintable(triggerError));
        QCOMPARE(scalar(*db,"SELECT ID FROM " + sourceView).toInt(), 1);
    }

    void ownedDb2TableAndIndexRename() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_JDBC_GRID_PORT");
        const auto jar = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_JAR");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_JDBC_GRID_OWNED") != 1 || !port || jar.isEmpty() ||
            qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_KIND") != "db2")
            QSKIP("需要专用 Db2 LUW 测试实例及官方 JDBC 驱动");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Db2;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_DATABASE");
        profile.user = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_USER");
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_PASSWORD");
        profile.jdbcDriverJar = jar;
        profile.tls = false;
        const auto db = connectDatabase(profile);
        const auto token = cancellation();
        const auto run = [&](const QString& sql) {
            const auto result = db->executeDefinition(sql, {}, token);
            if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
            return result;
        };
        const auto schema = "NDG_REN_" + QUuid::createUuid().toString(QUuid::Id128).left(9).toUpper();
        const auto table = schema + ".ORIGINAL";
        const auto alias = schema + ".REF";
        const auto changedName = QString("改名后的表");
        const auto qualified = schema + "." + quoteIdentifier(changedName, profile.driver);
        const auto cleanup = qScopeGuard([&] {
            for (const auto& sql : {"DROP ALIAS " + alias, "DROP TABLE " + qualified, "DROP TABLE " + table,
                                    "DROP SCHEMA " + schema + " RESTRICT"}) {
                try { run(sql); } catch (const std::exception&) {}
            }
        });
        run("CREATE SCHEMA " + schema);
        run("CREATE TABLE " + table + "(ID INT NOT NULL PRIMARY KEY, TITLE VARCHAR(40))");
        run("CREATE INDEX " + schema + ".IX_TITLE ON " + table + "(TITLE)");
        run("INSERT INTO " + table + " VALUES (42,'existing row')");
        const CatalogNode tables{"tables", "表", profile.database, schema};
        const auto catalog = loadCatalog(*db, profile, tables, token);
        QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
        QCOMPARE(catalog.nodes.size(), 1);
        const auto old = catalog.nodes.front();
        QVERIFY(nodeActions(old,true,profile.driver).contains(NodeAction::RenameObject));
        auto indexes = old;
        indexes.kind = "indexes";
        const auto listed = loadCatalog(*db, profile, indexes, token);
        QVERIFY2(listed.error.isEmpty(), qPrintable(listed.error));
        auto index = std::find_if(listed.nodes.cbegin(), listed.nodes.cend(),
            [](const CatalogNode& node) { return node.kind == "index" && node.name == "IX_TITLE"; });
        QVERIFY(index != listed.nodes.cend());
        QVERIFY(nodeActions(*index,true,profile.driver).contains(NodeAction::RenameObject));
        using Change = CatalogObjectChange;
        auto result = changeCatalogObject(profile,*index,Change::Rename,token,"Label Index");
        QVERIFY2(result.applied, qPrintable(result.error));

        run("CREATE ALIAS " + alias + " FOR " + table);
        result = changeCatalogObject(profile,old,Change::Rename,token,changedName);
        QVERIFY2(!result.applied && result.error.contains("别名"), qPrintable(result.error));
        QCOMPARE(run("SELECT ID FROM " + alias).rows.front().front().toInt(),42);
        run("DROP ALIAS " + alias);
        result = changeCatalogObject(profile,old,Change::Rename,token,changedName);
        QVERIFY2(result.applied, qPrintable(result.error));
        QCOMPARE(run("SELECT ID FROM " + qualified).rows.front().front().toInt(),42);
        const auto renamedIndex = run("SELECT INDNAME FROM SYSCAT.INDEXES WHERE INDSCHEMA='" + schema +
            "' AND TABNAME='" + changedName + "' AND INDNAME='Label Index'");
        QCOMPARE(renamedIndex.rows.size(),1);

        run("CREATE TABLE " + table + "(ID INT)");
        result = changeCatalogObject(profile,old,Change::Rename,token,"STALE_TARGET");
        QVERIFY2(!result.applied && result.error.contains("已变化"), qPrintable(result.error));
        QCOMPARE(run("SELECT COUNT(*) FROM " + table).rows.front().front().toInt(),0);
    }

    void ownedDb2MaterializedQueryTables() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_JDBC_GRID_PORT");
        const auto jar = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_JAR");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_JDBC_GRID_OWNED") != 1 || !port || jar.isEmpty() ||
            qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_KIND") != "db2")
            QSKIP("需要专用 Db2 LUW 测试实例及官方 JDBC 驱动");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Db2;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_DATABASE");
        profile.user = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_USER");
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_PASSWORD");
        profile.jdbcDriverJar = jar;
        profile.tls = false;
        const auto db = connectDatabase(profile);
        const auto token = cancellation();
        const auto run = [&](const QString& sql) {
            const auto result = db->executeDefinition(sql, {}, token);
            if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
            return result;
        };
        const auto suffix = QUuid::createUuid().toString(QUuid::Id128).left(10).toUpper();
        const auto schemaName = run("VALUES CURRENT SCHEMA").rows.front().front().toString().trimmed();
        const auto qualified = [&](const QString& name) {
            return quoteIdentifier(schemaName, profile.driver) + '.' + quoteIdentifier(name, profile.driver);
        };
        const auto base = "NDG_MQT_BASE_" + suffix, delayed = "NDG_MQT_DELAYED_" + suffix;
        const auto immediate = "NDG_MQT_IMMEDIATE_" + suffix, user = "NDG_MQT_USER_" + suffix;
        const auto cleanup = qScopeGuard([&] {
            for (const auto& name : {immediate, delayed, user, base}) {
                try { run("DROP TABLE " + qualified(name)); } catch (const std::exception&) {}
            }
        });
        run("CREATE TABLE " + qualified(base) + "(ID INTEGER NOT NULL PRIMARY KEY, GROUP_ID INTEGER NOT NULL, SCORE INTEGER)");
        run("INSERT INTO " + qualified(base) + " VALUES (1,9,50),(2,9,60)");
        CatalogNode schema{"schema", schemaName, profile.database, schemaName};
        auto folder = schema;
        folder.kind = "materializedViews";
        const auto children = loadCatalog(*db, profile, schema, token);
        QVERIFY2(children.error.isEmpty(), qPrintable(children.error));
        QVERIFY(std::any_of(children.nodes.cbegin(), children.nodes.cend(), [](const auto& node) {
            return node.kind == "materializedViews";
        }));
        QVERIFY(nodeActions(folder, true, profile.driver).contains(NodeAction::NewDb2Mqt));

        const auto find = [&](const QString& wanted) {
            const auto listing = loadCatalog(*db, profile, folder, token);
            if (!listing.error.isEmpty()) throw std::runtime_error(listing.error.toStdString());
            for (const auto& item : listing.nodes) if (item.name == wanted) return item;
            return CatalogNode{};
        };
        Db2MqtRequest create;
        create.name = delayed;
        create.fullselect = "SELECT ID,GROUP_ID,SCORE FROM " + qualified(base) + "; -- trailing comment";
        create.comment = "owned 'snapshot'";
        auto unsafe = create;
        unsafe.fullselect = "SELECT ID FROM FINAL TABLE (DELETE FROM " + qualified(base) + ")";
        QVERIFY(!applyDb2Mqt(profile, folder, unsafe, token).applied);
        auto result = applyDb2Mqt(profile, folder, create, token);
        QVERIFY2(result.applied, qPrintable(result.error));
        auto snapshot = find(delayed);
        QVERIFY(!snapshot.key.isEmpty());
        QCOMPARE(snapshot.tableProperties.value("db2Refresh").toString(), QString("D"));
        QVERIFY(nodeActions(snapshot, true, profile.driver).contains(NodeAction::RefreshDb2Mqt));
        QVERIFY(nodeActions(snapshot, true, profile.driver).contains(NodeAction::DropDb2Mqt));
        auto ordinary = folder;
        ordinary.kind = "tables";
        const auto tables = loadCatalog(*db, profile, ordinary, token);
        QVERIFY2(tables.error.isEmpty(), qPrintable(tables.error));
        QVERIFY(std::none_of(tables.nodes.cbegin(), tables.nodes.cend(), [&](const auto& node) { return node.name == delayed; }));

        auto definition = readCatalogObjectDetails(*db, profile, snapshot, token);
        QVERIFY2(definition.error.isEmpty(), qPrintable(definition.error));
        QVERIFY(definition.sql.contains("CREATE TABLE"));
        QCOMPARE(definition.settings.value("comment").toString(), create.comment);
        DataPageRequest page{.node = snapshot, .pageSize = 25};
        const auto loaded = readDataPage(profile, page, token);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(loaded.result.rows.size(), 2);
        QVERIFY(!loaded.editable);
        run("INSERT INTO " + qualified(base) + " VALUES (3,9,70)");
        QCOMPARE(run("SELECT COUNT(*) FROM " + qualified(delayed)).rows[0][0].toInt(), 2);
        Db2MqtRequest refresh{.action = Db2MqtAction::Refresh};
        result = applyDb2Mqt(profile, snapshot, refresh, token);
        QVERIFY2(result.applied, qPrintable(result.error));
        QCOMPARE(run("SELECT COUNT(*) FROM " + qualified(delayed)).rows[0][0].toInt(), 3);

        definition = readCatalogObjectDetails(*db, profile, snapshot, token);
        QVERIFY2(definition.error.isEmpty(), qPrintable(definition.error));
        Db2MqtRequest edit{.action = Db2MqtAction::Edit, .comment = "edited 'snapshot'",
            .expectedAlterTime = definition.settings.value("alterTime").toString(),
            .expectedComment = create.comment};
        result = applyDb2Mqt(profile, snapshot, edit, token);
        QVERIFY2(result.applied, qPrintable(result.error));
        QCOMPARE(find(delayed).key, snapshot.key);
        QCOMPARE(find(delayed).comment, edit.comment);
        QVERIFY(!applyDb2Mqt(profile, snapshot, edit, token).applied);

        create.name = immediate;
        create.fullselect = "SELECT GROUP_ID,COUNT_BIG(*) AS ROW_COUNT FROM " + qualified(base) + " GROUP BY GROUP_ID";
        create.immediate = true;
        create.comment.clear();
        result = applyDb2Mqt(profile, folder, create, token);
        QVERIFY2(result.applied, qPrintable(result.error));
        run("INSERT INTO " + qualified(base) + " VALUES (4,9,80)");
        QCOMPARE(run("SELECT ROW_COUNT FROM " + qualified(immediate)).rows[0][0].toInt(), 4);

        run("CREATE TABLE " + qualified(user) + " AS (SELECT ID FROM " + qualified(base) +
            ") DATA INITIALLY DEFERRED REFRESH DEFERRED MAINTAINED BY USER DISABLE QUERY OPTIMIZATION ORGANIZE BY ROW");
        const auto managed = find(user);
        QVERIFY(!managed.key.isEmpty());
        QVERIFY(!nodeActions(managed, true, profile.driver).contains(NodeAction::RefreshDb2Mqt));
        QVERIFY(!applyDb2Mqt(profile, managed, refresh, token).applied);

        Db2MqtRequest drop{.action = Db2MqtAction::Drop};
        auto stale = snapshot;
        stale.key += "wrong";
        QVERIFY(!applyDb2Mqt(profile, stale, drop, token).applied);
        result = applyDb2Mqt(profile, snapshot, drop, token);
        QVERIFY2(result.applied, qPrintable(result.error));
        QVERIFY(find(delayed).key.isEmpty());
    }

    void ownedDb2SchemaCascade() {
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_JDBC_GRID_OWNED") != 1 ||
            qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_KIND") != "db2")
            QSKIP("需要专用 Db2 LUW 测试实例及官方 JDBC 驱动");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Db2;
        profile.host = "127.0.0.1";
        profile.port = qEnvironmentVariableIntValue("NAVIDOG_TEST_JDBC_GRID_PORT");
        profile.database = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_DATABASE");
        profile.user = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_USER");
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_PASSWORD");
        profile.jdbcDriverJar = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_JAR");
        profile.tls = false;
        auto db = connectDatabase(profile);
        const auto cancel = cancellation();
        const auto suffix = QUuid::createUuid().toString(QUuid::Id128).left(8).toUpper();
        const auto source = "NDG_DROP_" + suffix;
        const auto external = "NDG_EXT_" + suffix;
        const auto locked = "NDG_LOCK_" + suffix;
        const auto run = [&](const QString& sql) {
            const auto result = db->execute(sql,{},cancel);
            if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
            return result;
        };
        const auto cleanup = qScopeGuard([&] {
            for (const auto& ddl : QStringList{"DROP VIEW " + external + ".INSPECT", "DROP ALIAS " + external + ".MIRROR",
                "DROP TABLE " + external + ".CHILD", "DROP TABLE " + external + ".MARKER",
                "DROP VIEW " + source + ".ITEMS_VIEW", "DROP SEQUENCE " + source + ".ITEM_SEQ",
                "DROP TABLE " + source + ".ITEMS", "DROP TABLE " + locked + ".A_MARKER",
                "DROP TABLE " + locked + ".Z_LOCKED", "DROP SCHEMA " + source + " RESTRICT",
                "DROP SCHEMA " + external + " RESTRICT", "DROP SCHEMA " + locked + " RESTRICT"}) {
                try { run(ddl); } catch (const std::exception&) {}
            }
        });
        for (const auto& schema : {source, external, locked}) run("CREATE SCHEMA " + schema);
        run("CREATE TABLE " + source + ".ITEMS (ID INT NOT NULL PRIMARY KEY)");
        run("INSERT INTO " + source + ".ITEMS VALUES (1)");
        run("CREATE INDEX " + source + ".IDX ON " + source + ".ITEMS (ID DESC)");
        run("CREATE VIEW " + source + ".ITEMS_VIEW AS SELECT ID FROM " + source + ".ITEMS");
        run("CREATE SEQUENCE " + source + ".ITEM_SEQ");
        run("CREATE TABLE " + external + ".CHILD (ID INT, PARENT INT REFERENCES " + source + ".ITEMS(ID))");
        run("CREATE VIEW " + external + ".INSPECT AS SELECT ID FROM " + source + ".ITEMS");
        run("CREATE ALIAS " + external + ".MIRROR FOR " + source + ".ITEMS");
        run("CREATE TABLE " + external + ".MARKER (ID INT)");
        run("INSERT INTO " + external + ".MARKER VALUES (42)");
        const auto scopeExists = [&](const QString& schema) {
            return run("SELECT COUNT(*) FROM SYSCAT.SCHEMATA WHERE SCHEMANAME='" + schema + "'").rows.value(0).value(0).toInt();
        };
        CatalogNode node;
        node.kind = "schema";
        node.database = profile.database;
        node.schema = source;
        QVERIFY(nodeActions(node,true,profile.driver).contains(NodeAction::DropCascade));
        node.schema = "SYSIBM";
        QVERIFY(!nodeActions(node,true,profile.driver).contains(NodeAction::DropCascade));
        QVERIFY(!dropNamespace(profile,NamespaceKind::Schema,node.schema,cancel,true).applied);
        node.schema = "Mixed Name";
        QVERIFY(nodeActions(node,true,profile.driver).contains(NodeAction::DropCascade));
        QVERIFY(dropNamespaceSql(profile,NamespaceKind::Schema,source,true).contains("CALL SYSPROC.ADMIN_DROP_SCHEMA"));
        QVERIFY(!dropNamespace(profile,NamespaceKind::Schema,source,cancel,false).applied);
        auto readOnly = profile;
        readOnly.readOnly = true;
        QVERIFY(!dropNamespace(readOnly,NamespaceKind::Schema,source,cancel,true).applied);

        auto refused = dropNamespace(profile,NamespaceKind::Schema,source,cancel,true);
        QVERIFY2(!refused.applied && !refused.partial && refused.error.contains("其他 Schema"), qPrintable(refused.error));
        QCOMPARE(scopeExists(source),1);
        QCOMPARE(run("SELECT COUNT(*) FROM " + external + ".INSPECT").rows.value(0).value(0).toInt(),1);
        run("DROP VIEW " + external + ".INSPECT");
        refused = dropNamespace(profile,NamespaceKind::Schema,source,cancel,true);
        QVERIFY2(!refused.applied && refused.error.contains("其他 Schema"), qPrintable(refused.error));
        run("DROP TABLE " + external + ".CHILD");
        refused = dropNamespace(profile,NamespaceKind::Schema,source,cancel,true);
        QVERIFY2(!refused.applied && refused.error.contains("其他 Schema"), qPrintable(refused.error));
        run("DROP ALIAS " + external + ".MIRROR");

        const auto removed = dropNamespace(profile,NamespaceKind::Schema,source,cancel,true);
        QVERIFY2(removed.applied, qPrintable(removed.error));
        QCOMPARE(scopeExists(source),0);
        QCOMPARE(run("SELECT ID FROM " + external + ".MARKER").rows.value(0).value(0).toInt(),42);

        run("CREATE TABLE " + locked + ".A_MARKER (ID INT)");
        run("INSERT INTO " + locked + ".A_MARKER VALUES (7)");
        run("CREATE TABLE " + locked + ".Z_LOCKED (ID INT)");
        {
            auto blocker = connectDatabase(profile);
            blocker->setAutoCommit(false);
            const auto unlock = qScopeGuard([&] { blocker->transaction(TransactionAction::Rollback,cancel); });
            const auto lock = blocker->execute("LOCK TABLE " + locked + ".Z_LOCKED IN EXCLUSIVE MODE",{},cancel);
            QVERIFY2(lock.error.isEmpty(), qPrintable(lock.error));
            refused = dropNamespace(profile,NamespaceKind::Schema,locked,cancel,true);
        }
        QVERIFY2(!refused.applied && !refused.partial, qPrintable(refused.error));
        QCOMPARE(scopeExists(locked),1);
        QCOMPARE(run("SELECT ID FROM " + locked + ".A_MARKER").rows.value(0).value(0).toInt(),7);
        QCOMPARE(run("SELECT COUNT(*) FROM " + locked + ".Z_LOCKED").rows.value(0).value(0).toInt(),0);
        QCOMPARE(run("SELECT COUNT(*) FROM SYSCAT.TABLES WHERE TABNAME LIKE 'NAVIDOG_DROP_%'")
                     .rows.value(0).value(0).toInt(),0);

        const auto mixed = "Ndg Case " + suffix;
        const auto upper = mixed.toUpper();
        const auto original = quoteIdentifier(mixed, profile.driver);
        const auto sibling = quoteIdentifier(upper, profile.driver);
        const auto removeCases = qScopeGuard([&] {
            for (const auto& schema : {original,sibling}) {
                try { run("DROP TABLE " + schema + ".MARKER"); } catch (const std::exception&) {}
                try { run("DROP SCHEMA " + schema + " RESTRICT"); } catch (const std::exception&) {}
            }
        });
        for (const auto& schema : {original,sibling}) {
            run("CREATE SCHEMA " + schema);
            run("CREATE TABLE " + schema + ".MARKER (ID INT)");
        }
        const auto mixedResult = dropNamespace(profile, NamespaceKind::Schema, mixed, cancel, true);
        QVERIFY2(mixedResult.applied, qPrintable(mixedResult.error));
        QCOMPARE(scopeExists(mixed),0);
        QCOMPARE(scopeExists(upper),1);
    }

    void ownedDb2TableMove() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_JDBC_GRID_PORT");
        const auto jar = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_JAR");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_JDBC_GRID_OWNED") != 1 || !port || jar.isEmpty() ||
            qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_KIND") != "db2")
            QSKIP("需要专用 Db2 LUW 测试实例及官方 JDBC 驱动");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Db2;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_DATABASE");
        profile.user = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_USER");
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_PASSWORD");
        profile.jdbcDriverJar = jar;
        profile.tls = false;
        auto db = connectDatabase(profile);
        const auto token = cancellation();
        const auto run = [&](const QString& sql) {
            const auto result = db->execute(sql, {}, token);
            if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
            return result;
        };
        const auto suffix = QUuid::createUuid().toString(QUuid::Id128).left(8).toUpper();
        const QString dataSpace = "NDG_MOVE_D" + suffix, indexSpace = "NDG_MOVE_I" + suffix, lobSpace = "NDG_MOVE_L" + suffix;
        CatalogNode node;
        node.kind = "table";
        node.database = profile.database;
        node.schema = run("VALUES CURRENT SCHEMA").rows.front().front().toString().trimmed();
        node.object = node.name = "NDG_MOVE_T" + suffix;
        const auto qualify = [&](const QString& name) {
            return quoteIdentifier(node.schema, profile.driver) + '.' + quoteIdentifier(name, profile.driver);
        };
        const auto table = qualify(node.object);
        QString original;
        const auto cleanup = qScopeGuard([&] {
            for (const auto& name : {node.object, original}) {
                if (name.isEmpty()) continue;
                try { run("DROP TABLE " + qualify(name)); } catch (const std::exception&) {}
            }
            for (const auto& space : {dataSpace, indexSpace, lobSpace}) {
                try { run("DROP TABLESPACE " + space); } catch (const std::exception&) {}
            }
        });
        for (const auto& space : {dataSpace, indexSpace, lobSpace})
            run("CREATE LARGE TABLESPACE " + space + " MANAGED BY AUTOMATIC STORAGE");
        run("CREATE TABLE " + table + "(ID INTEGER NOT NULL PRIMARY KEY, SUMMARY VARCHAR(50), PAYLOAD CLOB(4K)) IN USERSPACE1");
        run("CREATE INDEX NDG_MOVE_X" + suffix + " ON " + table + "(SUMMARY)");
        run("INSERT INTO " + table + " VALUES (1,'retained',CLOB('retained lob'))");
        run("GRANT SELECT ON TABLE " + table + " TO PUBLIC");

        const auto before = readDb2TableMove(profile, node, token);
        QVERIFY2(before.error.isEmpty(), qPrintable(before.error));
        QVERIFY2(before.unavailable.isEmpty(), qPrintable(before.unavailable));
        QCOMPARE(before.placement.data, QString("USERSPACE1"));
        const auto find = [&](const QString& name) {
            for (const auto& entry : before.destinations)
                if (entry.object == name) return entry;
            return CatalogNode{};
        };
        const navidog::Db2TableMoveRequest request{before.placement, find(dataSpace), find(indexSpace), find(lobSpace), true};
        QVERIFY2(db2TableMoveSql(profile, node, request).contains("'KEEP', 'MOVE'"), "Expected a native move preview");
        auto stale = request;
        stale.data.key += "-stale";
        const auto refusedDestination = moveDb2Table(profile, node, stale, token);
        QVERIFY(!refusedDestination.applied);
        QVERIFY2(refusedDestination.error.contains("目标表空间已变化"), qPrintable(refusedDestination.error));
        stale = request;
        stale.expected.identity += "-stale";
        QVERIFY(!moveDb2Table(profile, node, stale, token).applied);
        auto readOnly = profile;
        readOnly.readOnly = true;
        QVERIFY(!moveDb2Table(readOnly, node, request, token).applied);

        const auto result = moveDb2Table(profile, node, request, token);
        QVERIFY2(result.applied, qPrintable(result.error));
        const auto after = readDb2TableMove(profile, node, token);
        QVERIFY2(after.error.isEmpty(), qPrintable(after.error));
        QVERIFY2(!after.original.isEmpty(), qPrintable(after.status));
        original = after.original;
        QCOMPARE(result.original, original);
        QVERIFY(original != node.object);
        QCOMPARE(after.placement.data, dataSpace);
        QCOMPARE(after.placement.indexes, indexSpace);
        QCOMPARE(after.placement.longData, lobSpace);
        QVERIFY(after.placement.identity != before.placement.identity);
        for (const auto& name : {node.object, original}) {
            const auto rows = run("SELECT ID,SUMMARY,CAST(PAYLOAD AS VARCHAR(64)) FROM " + qualify(name)).rows;
            QCOMPARE(rows.size(), 1);
            QCOMPARE(rows.front().value(0).toInt(), 1);
            QCOMPARE(rows.front().value(1).toString(), QString("retained"));
            QCOMPARE(rows.front().value(2).toString(), QString("retained lob"));
        }
        const auto indexes = db->executeBound("SELECT INDNAME FROM SYSCAT.INDEXES WHERE TABSCHEMA=? AND TABNAME=?",
            {node.schema, node.object}, {}, token);
        QVERIFY2(indexes.error.isEmpty(), qPrintable(indexes.error));
        QVERIFY(std::any_of(indexes.rows.cbegin(), indexes.rows.cend(), [&](const auto& row) {
            return row.value(0).toString() == "NDG_MOVE_X" + suffix;
        }));
        const auto grants = db->executeBound("SELECT SELECTAUTH FROM SYSCAT.TABAUTH WHERE TABSCHEMA=? AND TABNAME=? AND GRANTEE='PUBLIC'",
            {node.schema, node.object}, {}, token);
        QVERIFY2(grants.error.isEmpty(), qPrintable(grants.error));
        QVERIFY(!grants.rows.isEmpty());
        QCOMPARE(grants.rows.front().value(0).toString(), QString("Y"));

        const auto userSpace = find("USERSPACE1");
        const Db2TableMoveRequest moveBack{after.placement, userSpace, userSpace, userSpace, false};
        const auto keepConflict = moveDb2Table(profile, node, moveBack, token);
        QVERIFY(!keepConflict.applied && !keepConflict.submitted);
        QVERIFY2(keepConflict.error.contains("归档保留的原表及其索引"), qPrintable(keepConflict.error));
        // Only remove the copy in this disposable database after verifying its rows.
        run("DROP TABLE " + qualify(original));
        original.clear();
        const auto movedBack = moveDb2Table(profile, node, moveBack, token);
        QVERIFY2(movedBack.applied, qPrintable(movedBack.error));
        QVERIFY(movedBack.original.isEmpty());
        const auto finalState = readDb2TableMove(profile, node, token);
        QCOMPARE(finalState.placement.data, QString("USERSPACE1"));
        QCOMPARE(finalState.placement.indexes, QString("USERSPACE1"));
        QCOMPARE(finalState.placement.longData, QString("USERSPACE1"));
        QCOMPARE(run("SELECT COUNT(*) FROM " + table).rows.front().front().toInt(), 1);
    }

    void ownedDb2Tablespaces() {
        using Action = TablespaceAction;
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_JDBC_GRID_PORT");
        const auto jar = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_JAR");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_JDBC_GRID_OWNED") != 1 || !port || jar.isEmpty() ||
            qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_KIND") != "db2")
            QSKIP("需要专用 Db2 LUW 测试实例及官方 JDBC 驱动");
        ConnectionProfile p;
        p.driver = DatabaseKind::Db2;
        p.host = "127.0.0.1";
        p.port = port;
        p.database = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_DATABASE");
        p.user = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_USER");
        p.password = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_PASSWORD");
        p.jdbcDriverJar = jar;
        p.tls = false;
        auto db = connectDatabase(p);
        const auto token = cancellation();
        const auto suffix = QUuid::createUuid().toString(QUuid::Id128).left(10).toUpper();
        const auto name = "NDG_TS_" + suffix, renamed = "NDG_RTS_" + suffix;
        const auto table = "NDG_OWNED_" + suffix;
        const auto run = [&](const QString& sql) {
            return db->execute(sql, {}, token);
        };
        const auto cleanup = qScopeGuard([&] {
            try { run("DROP TABLE " + table); } catch (const std::exception&) {}
            for (const auto& space : {renamed, name}) {
                try { run("DROP TABLESPACE " + space); } catch (const std::exception&) {}
            }
        });
        CatalogNode folder;
        folder.kind = "tablespaces";
        const auto root = loadCatalog(*db, p, {}, token);
        QVERIFY2(root.error.isEmpty(), qPrintable(root.error));
        QVERIFY(std::any_of(root.nodes.cbegin(), root.nodes.cend(), [](const auto& node) {
            return node.kind == "tablespaces";
        }));
        const auto find = [&](const QString& target) {
            const auto listing = loadTablespaces(*db, p, token);
            if (!listing.error.isEmpty()) throw std::runtime_error(listing.error.toStdString());
            for (const auto& node : listing.nodes)
                if (node.object == target) return node;
            return CatalogNode{};
        };
        const auto builtin = find("SYSCATSPACE");
        QVERIFY(tablespaceActions(p, builtin).isEmpty());
        TablespaceRequest request;
        request.action = Action::Create;
        request.name = name;
        request.db2Type = Db2TablespaceType::Large;
        const auto created = applyTablespace(p, folder, request, token);
        QVERIFY2(created.applied, qPrintable(created.error));
        const auto original = find(name);
        QCOMPARE(original.kind, QString("tablespace"));
        QCOMPARE(original.detail, QString("大型"));
        request.action = Action::Rename;
        request.name = renamed;
        auto changed = applyTablespace(p, original, request, token);
        QVERIFY2(changed.applied, qPrintable(changed.error));
        const auto target = find(renamed);
        QCOMPARE(target.key, original.key);
        const auto props = readTablespaceDetails(*db, p, target, token);
        QVERIFY2(props.error.isEmpty(), qPrintable(props.error));

        TableDefinition desired;
        desired.node.kind = "table";
        desired.node.database = p.database;
        desired.node.schema = run("VALUES CURRENT SCHEMA").rows.front().front().toString().trimmed();
        desired.node.name = desired.node.object = table;
        desired.columns = {{.name="ID", .type="INTEGER", .nullable=false, .primaryKey=1}};
        desired.tablespace = renamed;
        const auto design = applyTableChanges(p, {}, desired, token);
        QVERIFY2(design.error.isEmpty(), qPrintable(design.error));
        QVERIFY2(design.refreshError.isEmpty(), qPrintable(design.refreshError));
        QCOMPARE(design.definition.tablespace, renamed);
        const auto properties = readCatalogObjectDetails(*db, p, desired.node, token);
        QVERIFY(std::any_of(properties.properties.cbegin(), properties.properties.cend(), [&](const auto& property) {
            return property.first == "表空间" && property.second == renamed;
        }));
        auto impossible = design.definition;
        impossible.tablespace = "USERSPACE1";
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, tableChangeSql(p, design.definition, impossible));
        auto result = run("INSERT INTO " + table + " VALUES (1)");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        request.action = Action::Drop;
        QVERIFY(!applyTablespace(p, target, request, token).applied);
        request.action = Action::DropWithContents;
        QVERIFY(!applyTablespace(p, original, request, token).applied);
        changed = applyTablespace(p, target, request, token);
        QVERIFY2(changed.applied, qPrintable(changed.error));
        QVERIFY(find(renamed).object.isEmpty());
        try {
            result = run("SELECT * FROM " + table);
            QVERIFY(!result.error.isEmpty());
        } catch (const std::runtime_error& failure) {
            QVERIFY(QString::fromUtf8(failure.what()).contains("42704"));
        }
    }

private:
    static void verifyTablespaceFileGrowth(Database& db, const ConnectionProfile& profile,
                                          const CatalogNode& node, const QString& fileName,
                                          const Cancellation& token) {
        const auto readFile = [&]() -> QVariantMap {
            const auto details = readTablespaceDetails(db, profile, node, token);
            if (!details.error.isEmpty() || !details.warning.isEmpty())
                throw std::runtime_error((details.error + details.warning).toStdString());
            for (const auto& candidate : details.settings.value("files").toList()) {
                const auto info = candidate.toMap();
                if (info.value("path").toString().endsWith("/" + fileName)) return info;
            }
            return {};
        };
        const auto initial = readFile();
        QVERIFY(!initial.isEmpty());
        TablespaceRequest growth;
        growth.action = TablespaceAction::ConfigureFileGrowth;
        growth.location = initial.value("path").toString();
        growth.fileIdentity = initial.value("identity").toString();
        growth.autoExtend = true;
        growth.growthStepKiB = 4096;
        growth.growthLimitMiB = 1;
        QVERIFY(!applyTablespace(profile, node, growth, token).applied);
        growth.growthLimitMiB = 200;
        auto result = applyTablespace(profile, node, growth, token);
        QVERIFY2(result.applied, qPrintable(result.error));
        const auto enabled = readFile();
        QVERIFY(enabled.value("autoExtend").toBool());
        QCOMPARE(enabled.value("stepKiB").toInt(), 4096);
        QCOMPARE(enabled.value("limitBytes").toLongLong(), qint64(200) * 1048576);
        growth.autoExtend = false;
        result = applyTablespace(profile, node, growth, token);
        QVERIFY(!result.applied);
        QVERIFY(result.error.contains("已变化"));
        growth.fileIdentity = enabled.value("identity").toString();
        result = applyTablespace(profile, node, growth, token);
        QVERIFY2(result.applied, qPrintable(result.error));
        const auto disabled = readFile();
        QVERIFY(!disabled.isEmpty());
        QVERIFY(!disabled.value("autoExtend").toBool());
    }

private slots:
    void ownedDamengTablespaces() {
        using Action = TablespaceAction;
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_JDBC_GRID_PORT");
        const auto jar = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_JAR");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_JDBC_GRID_OWNED") != 1 || !port || jar.isEmpty() ||
            qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_KIND") != "dameng")
            QSKIP("需要单独创建的达梦实例及官方 JDBC 驱动");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Dameng;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_DATABASE");
        profile.user = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_USER");
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_PASSWORD");
        profile.jdbcDriverJar = jar;
        profile.tls = false;
        const auto db = connectDatabase(profile);
        const auto token = cancellation();
        const auto suffix = QUuid::createUuid().toString(QUuid::Id128).left(10).toUpper();
        const auto initial = "NDG_TS_" + suffix, renamed = "NDG_TSR_" + suffix;
        const auto table = "NDG_T_" + suffix;
        const auto execute = [&](const QString& sql) { return db->execute(sql, {}, token); };
        const auto cleanup = qScopeGuard([&] {
            try { execute("DROP TABLE " + table); } catch (const std::exception&) {}
            for (const auto& name : {renamed, initial}) {
                try { execute("DROP TABLESPACE " + name); } catch (const std::exception&) {}
            }
        });
        CatalogNode folder;
        folder.kind = "tablespaces";
        const auto root = loadCatalog(*db, profile, {}, token);
        QVERIFY2(root.error.isEmpty(), qPrintable(root.error));
        QVERIFY(std::any_of(root.nodes.cbegin(), root.nodes.cend(), [](const auto& node) {
            return node.kind == "tablespaces";
        }));
        const auto find = [&](const QString& name) {
            const auto listed = loadCatalog(*db, profile, folder, token);
            if (!listed.error.isEmpty()) throw std::runtime_error(listed.error.toStdString());
            for (const auto& node : listed.nodes)
                if (node.object == name) return node;
            return CatalogNode{};
        };
        const auto apply = [&](const CatalogNode& baseline, Action action, const QString& name = {},
                               const QString& location = {}) {
            TablespaceRequest request;
            request.action = action;
            request.name = name;
            request.location = location;
            return applyTablespace(profile, baseline, request, token);
        };
        const auto system = find("SYSTEM");
        QCOMPARE(system.kind, QString("tablespace"));
        QVERIFY(tablespaceActions(profile, system).isEmpty());

        auto changed = apply(folder, Action::Create, initial, initial + ".DBF");
        QVERIFY2(changed.applied, qPrintable(changed.error));
        const auto original = find(initial);
        QCOMPARE(original.kind, QString("tablespace"));
        QCOMPARE(original.tableProperties["status"].toString(), QString("ONLINE"));
        changed = apply(original, Action::Rename, renamed);
        QVERIFY2(changed.applied, qPrintable(changed.error));
        QVERIFY(!apply(original, Action::Drop).applied);
        auto node = find(renamed);
        changed = apply(node, Action::AddFile, {}, renamed + ".DBF");
        QVERIFY2(changed.applied, qPrintable(changed.error));
        node = find(renamed);
        QCOMPARE(node.tableProperties["files"].toInt(), 2);
        const auto details = readTablespaceDetails(*db, profile, node, token);
        QVERIFY2(details.error.isEmpty(), qPrintable(details.error));
        QVERIFY2(details.warning.isEmpty(), qPrintable(details.warning));
        QVERIFY(std::any_of(details.properties.cbegin(), details.properties.cend(), [&](const auto& prop) {
            return prop.first.startsWith("数据文件 ") && prop.second.endsWith(renamed + ".DBF");
        }));
        changed = apply(node, Action::Offline);
        QVERIFY2(changed.applied, qPrintable(changed.error));
        node = find(renamed);
        QCOMPARE(node.tableProperties["status"].toString(), QString("OFFLINE"));
        QVERIFY(!tablespaceActions(profile, node).contains(Action::AddFile));
        changed = apply(node, Action::Online);
        QVERIFY2(changed.applied, qPrintable(changed.error));
        verifyTablespaceFileGrowth(*db, profile, find(renamed), renamed + ".DBF", token);
        TableDefinition desired;
        desired.node.kind = "table";
        desired.node.database = profile.database;
        desired.node.schema = profile.user;
        desired.node.name = desired.node.object = table;
        desired.columns = {{.name="ID", .type="INTEGER", .nullable=false, .primaryKey=1}};
        desired.tablespace = renamed;
        auto designed = applyTableChanges(profile, {}, desired, token);
        QVERIFY2(designed.error.isEmpty(), qPrintable(designed.error));
        QVERIFY2(designed.refreshError.isEmpty(), qPrintable(designed.refreshError));
        QCOMPARE(designed.definition.tablespace, renamed);
        QVERIFY(!apply(find(renamed), Action::Drop).applied);
        const auto written = execute("INSERT INTO " + table + " VALUES (42)");
        QVERIFY2(written.error.isEmpty(), qPrintable(written.error));
        const auto previous = readTableDefinition(*db, profile, desired.node, token);
        auto moved = previous;
        moved.tablespace = "MAIN";
        designed = applyTableChanges(profile, previous, moved, token);
        QVERIFY2(designed.error.isEmpty(), qPrintable(designed.error));
        QVERIFY2(designed.refreshError.isEmpty(), qPrintable(designed.refreshError));
        QCOMPARE(designed.definition.tablespace, QString("MAIN"));
        const auto data = execute("SELECT ID FROM " + table);
        QVERIFY2(data.error.isEmpty(), qPrintable(data.error));
        QCOMPARE(data.rows.front().front().toInt(), 42);
        const auto dropped = execute("DROP TABLE " + table);
        QVERIFY2(dropped.error.isEmpty(), qPrintable(dropped.error));
        changed = apply(find(renamed), Action::Drop);
        QVERIFY2(changed.applied, qPrintable(changed.error));
        QVERIFY(find(renamed).object.isEmpty());
    }

    void ownedServerTablespaces() {
        using Action = TablespaceAction;
        const auto kind = qEnvironmentVariable("NAVIDOG_TEST_TABLESPACE_KIND");
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_TABLESPACE_PORT");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_TABLESPACE_OWNED") != 1 || kind.isEmpty() || port <= 0)
            QSKIP("需要单独创建、有表空间管理权限的测试服务");
        const bool timescale = kind == "postgres" && qEnvironmentVariableIntValue("NAVIDOG_TEST_TABLESPACE_TIMESCALE") == 1;
        ConnectionProfile profile;
        profile.driver = kind == "oracle" ? DatabaseKind::Oracle : kind == "mysql" ? DatabaseKind::MySQL
            : timescale ? DatabaseKind::TimescaleDb : DatabaseKind::PostgreSQL;
        profile.id = "owned-tablespace-test";
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = qEnvironmentVariable("NAVIDOG_TEST_TABLESPACE_USER");
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_TABLESPACE_PASSWORD");
        profile.database = qEnvironmentVariable("NAVIDOG_TEST_TABLESPACE_DATABASE");
        profile.tls = kind == "mysql";
        profile.ssl.verification = SslVerification::Encryption;
        auto db = connectDatabase(profile);
        const auto token = cancellation();
        const auto suffix = QUuid::createUuid().toString(QUuid::Id128).left(10);
        QString name = "ndg_" + suffix, newName = "ndg_r_" + suffix;
        auto object = "owned_table_" + suffix;
        CatalogNode folder;
        folder.kind = "tablespaces";
        auto root = loadCatalog(*db, profile, {}, token);
        QVERIFY2(root.error.isEmpty(), qPrintable(root.error));
        QVERIFY(std::any_of(root.nodes.cbegin(), root.nodes.cend(), [](const auto& node) {
            return node.kind == "tablespaces";
        }));
        auto find = [&](const QString& target) {
            const auto result = loadCatalog(*db, profile, folder, token);
            if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
            for (const auto& node : result.nodes)
                if (node.name == target) return node;
            return CatalogNode{};
        };
        const auto cleanup = qScopeGuard([&] {
            try {
                if (!db) db = connectDatabase(profile);
                auto quotedTable = quoteIdentifier(object, profile.driver);
                db->execute((kind == "oracle" ? "DROP TABLE " : "DROP TABLE IF EXISTS ") + quotedTable +
                    (kind == "oracle" ? " PURGE" : ""), {}, token);
                for (const auto& target : {name, newName, name + "_big"}) {
                    auto node = find(target);
                    if (node.kind == "tablespace") {
                        TablespaceRequest remove;
                        remove.action = Action::Drop;
                        applyTablespace(profile, node, remove, token);
                    }
                }
            } catch (...) {}
        });
        TablespaceRequest create;
        create.name = name;
        create.location = qEnvironmentVariable("NAVIDOG_TEST_TABLESPACE_PATH");
        create.sizeMiB = 16;
        if (kind == "mysql") create.location = name + ".ibd";
        if (kind == "oracle") create.location += "/" + name + ".dbf";
        auto result = applyTablespace(profile, folder, create, token);
        QVERIFY2(result.applied, qPrintable(result.error));
        const auto initial = find(name);
        QCOMPARE(initial.kind, QString("tablespace"));
        const auto details = readCatalogObjectDetails(*db, profile, initial, token);
        QVERIFY2(details.error.isEmpty(), qPrintable(details.error));
        QVERIFY2(details.warning.isEmpty(), qPrintable(details.warning));
        const auto expected = kind == "postgres" ? create.location : create.location.section('/', -1);
        QVERIFY(std::any_of(details.properties.cbegin(), details.properties.cend(), [&](const auto& property) {
            return property.second.contains(expected);
        }));

        TablespaceRequest rename;
        rename.action = Action::Rename;
        rename.name = newName;
        result = applyTablespace(profile, initial, rename, token);
        QVERIFY2(result.applied, qPrintable(result.error));
        QCOMPARE(find(name).kind, QString("connection"));
        const auto node = find(newName);
        QCOMPARE(node.kind, QString("tablespace"));
        result = applyTablespace(profile, initial, rename, token);
        QVERIFY(!result.applied);
        QVERIFY(result.error.contains("已变化"));

        if (kind == "postgres") {
            TablespaceRequest comment;
            comment.action = Action::SetComment;
            comment.comment = "项目的 'tablespace' \\ owner";
            result = applyTablespace(profile, node, comment, token);
            QVERIFY2(result.applied, qPrintable(result.error));
            QCOMPARE(find(newName).comment, comment.comment);
        } else if (kind == "oracle") {
            TablespaceRequest file;
            file.action = Action::AddFile;
            file.location = qEnvironmentVariable("NAVIDOG_TEST_TABLESPACE_PATH") + "/" + name + "_second.dbf";
            file.sizeMiB = 12;
            result = applyTablespace(profile, node, file, token);
            QVERIFY2(result.applied, qPrintable(result.error));
            const auto files = readCatalogObjectDetails(*db, profile, node, token);
            QVERIFY(std::any_of(files.properties.cbegin(), files.properties.cend(), [&](const auto& property) {
                return property.second == file.location;
            }));
            verifyTablespaceFileGrowth(*db, profile, node, file.location.section('/', -1), token);
            auto bigfile = create;
            bigfile.name += "_big";
            bigfile.location = qEnvironmentVariable("NAVIDOG_TEST_TABLESPACE_PATH") + "/" + bigfile.name + ".dbf";
            bigfile.bigfile = true;
            result = applyTablespace(profile, folder, bigfile, token);
            QVERIFY2(result.applied, qPrintable(result.error));
            const auto big = find(bigfile.name);
            QCOMPARE(big.tableProperties.value("bigfile").toString(), QString("YES"));
            verifyTablespaceFileGrowth(*db, profile, big, bigfile.location.section('/', -1), token);
            const auto originalDefault = files.settings.value("databaseDefault").toString();
            QVERIFY(!originalDefault.isEmpty());
            QVERIFY(tablespaceActions(profile, node).contains(Action::SetDatabaseDefault));
            TablespaceRequest setDefault;
            setDefault.action = Action::SetDatabaseDefault;
            setDefault.expectedDefault = originalDefault;
            result = applyTablespace(profile, node, setDefault, token);
            QVERIFY2(result.applied, qPrintable(result.error));
            const auto current = readTablespaceDetails(*db, profile, node, token);
            QCOMPARE(current.settings.value("databaseDefault").toString(), newName);
            result = applyTablespace(profile, node, setDefault, token);
            QVERIFY(!result.applied);
            QVERIFY(result.error.contains("已变化"));
            setDefault.expectedDefault = newName;
            result = applyTablespace(profile, find(originalDefault), setDefault, token);
            QVERIFY2(result.applied, qPrintable(result.error));
            const auto restored = readTablespaceDetails(*db, profile, node, token);
            QCOMPARE(restored.settings.value("databaseDefault").toString(), originalDefault);
        }
        const auto table = quoteIdentifier(object, profile.driver);
        const auto space = quoteIdentifier(newName, profile.driver);
        TableDefinition desired;
        if (kind == "mysql") {
            desired.node.kind = "table";
            desired.node.database = profile.database;
            desired.node.name = desired.node.object = object;
            desired.columns = {{.name="id", .type="INTEGER", .nullable=false, .primaryKey=1}};
            desired.tablespace = newName;
            const auto createdTable = applyTableChanges(profile, {}, desired, token);
            QVERIFY2(createdTable.error.isEmpty(), qPrintable(createdTable.error));
            QVERIFY2(createdTable.refreshError.isEmpty(), qPrintable(createdTable.refreshError));
            QCOMPARE(createdTable.definition.engine, QString("InnoDB"));
            QCOMPARE(createdTable.definition.tablespace, newName);
            const auto properties = readCatalogObjectDetails(*db, profile, desired.node, token);
            QVERIFY(std::any_of(properties.properties.cbegin(), properties.properties.cend(), [&](const auto& prop) {
                return prop.first == "表空间" && prop.second == newName;
            }));
        } else {
            const auto dependent = db->execute("CREATE TABLE " + table + " (id INTEGER) TABLESPACE " + space, {}, token);
            QVERIFY2(dependent.error.isEmpty(), qPrintable(dependent.error));
        }
        const auto used = db->execute("INSERT INTO " + table + " VALUES (1)", {}, token);
        QVERIFY2(used.error.isEmpty(), qPrintable(used.error));
        if (kind == "mysql" && qEnvironmentVariableIntValue("NAVIDOG_TEST_TABLESPACE_KEYRING") == 1) {
            const auto status = db->execute("SELECT STATUS_VALUE FROM performance_schema.keyring_component_status "
                "WHERE STATUS_KEY='Component_status'", {}, token);
            QVERIFY2(status.error.isEmpty(), qPrintable(status.error));
            QCOMPARE(status.rows.size(), 1);
            QCOMPARE(status.rows.front().value(0).toString(), QString("Active"));
            TablespaceRequest encryption;
            encryption.action = Action::Encrypt;
            QVERIFY(tablespaceActions(profile, find(newName)).contains(encryption.action));
            auto encrypted = applyTablespace(profile, find(newName), encryption, token);
            QVERIFY2(encrypted.applied, qPrintable(encrypted.error));
            QCOMPARE(find(newName).tableProperties.value("encryption").toString(), QString("Y"));
            const auto encryptedData = db->execute("SELECT id FROM " + table, {}, token);
            QVERIFY2(encryptedData.error.isEmpty(), qPrintable(encryptedData.error));
            QCOMPARE(encryptedData.rows.front().front().toInt(), 1);
            encryption.action = Action::Decrypt;
            encrypted = applyTablespace(profile, find(newName), encryption, token);
            QVERIFY2(encrypted.applied, qPrintable(encrypted.error));
            QCOMPARE(find(newName).tableProperties.value("encryption").toString(), QString("N"));
        }
        if (kind == "oracle") {
            const auto source = queryDataSource(*db, profile, "SELECT * FROM SYSTEM." + table + " WHERE id = 1", token);
            QVERIFY(source);
            QCOMPARE(source->database, profile.database);
            QCOMPARE(source->schema, QString("SYSTEM"));
            QCOMPARE(source->object, object);
            QVERIFY(!queryDataSource(*db, profile, "SELECT * FROM SYSTEM." + table + " FETCH FIRST 1 ROWS ONLY", token));
            QVERIFY(!queryDataSource(*db, profile, "SELECT * FROM SYS.DUAL", token));
        }
        if (kind == "postgres" || kind == "oracle") {
            if (kind == "oracle") {
                const auto committed = db->execute("COMMIT", {}, token);
                QVERIFY2(committed.error.isEmpty(), qPrintable(committed.error));
            }
            CatalogNode relation;
            relation.kind = "table";
            relation.database = kind == "oracle" ? QString{} : profile.database;
            relation.schema = kind == "postgres" ? QString("public") : QString("SYSTEM");
            relation.object = relation.name = object;
            const auto beforeIndex = readTableDefinition(*db, profile, relation, token);
            auto requested = beforeIndex;
            TableObject index;
            index.name = "ndg_ix_" + suffix;
            index.expression = quoteIdentifier(kind == "oracle" ? "ID" : "id", profile.driver);
            index.tablespace = newName;
            requested.objects << index;
            const auto indexed = applyTableChanges(profile, beforeIndex, requested, token);
            QVERIFY2(indexed.error.isEmpty(), qPrintable(indexed.error));
            QVERIFY2(indexed.refreshError.isEmpty(), qPrintable(indexed.refreshError));
            QVERIFY(!indexed.definition.objects.isEmpty());
            QVERIFY(indexed.definition.objects.last().kind == TableObjectKind::Index);
            QCOMPARE(indexed.definition.objects.last().tablespace, newName);

            auto next = indexed.definition;
            next.objects.last().tablespace = kind == "oracle" ? "USERS" : "pg_default";
            const auto moveSql = tableChangeSql(profile, indexed.definition, next);
            QCOMPARE(moveSql.size(), 1);
            QVERIFY(moveSql.front().startsWith("ALTER INDEX "));
            QVERIFY(moveSql.front().contains(kind == "oracle" ? " REBUILD TABLESPACE " : " SET TABLESPACE "));
            auto incompatible = next;
            incompatible.objects.last().name += "_rename";
            QVERIFY_THROWS_EXCEPTION(std::runtime_error, tableChangeSql(profile, indexed.definition, incompatible));
            const auto moved = applyTableChanges(profile, indexed.definition, next, token);
            QVERIFY2(moved.error.isEmpty(), qPrintable(moved.error));
            QVERIFY2(moved.refreshError.isEmpty(), qPrintable(moved.refreshError));
            QCOMPARE(moved.appliedStatements, 1);
            QCOMPARE(moved.definition.objects.last().tablespace, kind == "oracle" ? QString("USERS") : QString{});
            const auto kept = db->execute("SELECT id FROM " + table, {}, token);
            QVERIFY2(kept.error.isEmpty(), qPrintable(kept.error));
            QCOMPARE(kept.rows.front().front().toInt(), 1);
        }
        TablespaceRequest drop;
        drop.action = Action::Drop;
        result = applyTablespace(profile, node, drop, token);
        QVERIFY(!result.applied);
        QVERIFY(!result.error.isEmpty());
        if (kind == "mysql") {
            const auto previous = readTableDefinition(*db, profile, desired.node, token);
            auto moved = previous;
            moved.tablespace = "innodb_file_per_table";
            const auto relocated = applyTableChanges(profile, previous, moved, token);
            QVERIFY2(relocated.error.isEmpty(), qPrintable(relocated.error));
            QVERIFY2(relocated.refreshError.isEmpty(), qPrintable(relocated.refreshError));
            QCOMPARE(relocated.definition.tablespace, moved.tablespace);
            const auto data = db->execute("SELECT id FROM " + table, {}, token);
            QVERIFY2(data.error.isEmpty(), qPrintable(data.error));
            QCOMPARE(data.rows.front().front().toInt(), 1);
        }
        const auto removed = db->execute("DROP TABLE " + table + (kind == "oracle" ? " PURGE" : ""), {}, token);
        QVERIFY2(removed.error.isEmpty(), qPrintable(removed.error));
        if (kind == "postgres") {
            const auto marker = db->execute("CREATE TABLE " + table +
                (timescale ? " (id INT, measured_at TIMESTAMPTZ NOT NULL)" : " (id INTEGER PRIMARY KEY)"), {}, token);
            QVERIFY2(marker.error.isEmpty(), qPrintable(marker.error));
            if (timescale) {
                const auto extension = db->execute("CREATE EXTENSION IF NOT EXISTS timescaledb", {}, token);
                QVERIFY2(extension.error.isEmpty(), qPrintable(extension.error));
                const auto hypertable = db->executeBound("SELECT create_hypertable($1::regclass, 'measured_at')",
                    {"public." + table}, {}, token);
                QVERIFY2(hypertable.error.isEmpty(), qPrintable(hypertable.error));
            }
            const auto inserted = db->execute("INSERT INTO " + table +
                (timescale ? " VALUES (27, TIMESTAMPTZ '2026-01-01 00:00:00+00')" : " VALUES (27)"), {}, token);
            QVERIFY2(inserted.error.isEmpty(), qPrintable(inserted.error));
            CatalogNode database;
            database.kind = "database";
            database.database = database.name = profile.database;
            QVERIFY(nodeActions(database, true, profile.driver).contains(NodeAction::SetDatabaseTablespace));
            const auto admin = databaseTablespaceAdmin(profile, database);
            const auto maintenance = connectDatabase(admin);
            const auto initialStorage = readDatabaseTablespaceSettings(*maintenance, admin, database, token);
            QVERIFY2(initialStorage.error.isEmpty(), qPrintable(initialStorage.error));
            const auto originalSpace = initialStorage.settings.value("databaseDefault").toString();
            QVERIFY(initialStorage.settings.value("databaseTablespaces").toStringList().contains(newName));
            TablespaceRequest move;
            move.action = Action::SetDatabaseDefault;
            move.name = newName;
            move.expectedDatabase = initialStorage.settings.value("databaseIdentity").toString();
            move.expectedDefault = originalSpace;
            result = applyTablespace(profile, database, move, token);
            QVERIFY(!result.applied);
            QVERIFY(!result.error.isEmpty());
            db.reset();
            result = applyTablespace(profile, database, move, token);
            QVERIFY2(result.applied, qPrintable(result.error));
            const auto changed = readDatabaseTablespaceSettings(*maintenance, admin, database, token);
            QCOMPARE(changed.settings.value("databaseDefault").toString(), newName);
            db = connectDatabase(profile);
            const auto saved = db->execute("SELECT id FROM " + table, {}, token);
            QVERIFY2(saved.error.isEmpty(), qPrintable(saved.error));
            QCOMPARE(saved.rows.front().front().toInt(), 27);
            db.reset();
            move.expectedDefault = newName;
            move.name = originalSpace;
            result = applyTablespace(profile, database, move, token);
            QVERIFY2(result.applied, qPrintable(result.error));
            db = connectDatabase(profile);
            const auto clean = db->execute("DROP TABLE " + table, {}, token);
            QVERIFY2(clean.error.isEmpty(), qPrintable(clean.error));
        }
        result = applyTablespace(profile, node, drop, token);
        QVERIFY2(result.applied, qPrintable(result.error));
        QCOMPARE(find(newName).kind, QString("connection"));
    }

    void sqlServerOwnedOdbcSelections_data() {
        QTest::addColumn<bool>("driver17");
        QTest::newRow("ODBC17") << true;
        QTest::newRow("ODBC18") << false;
    }

    void sqlServerOwnedOdbcSelections() {
        QFETCH(bool,driver17);
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_SQLSERVER_ODBC_PORT");
        const auto password = qEnvironmentVariable("NAVIDOG_TEST_SQLSERVER_ODBC_PASSWORD");
        if (!port || password.isEmpty() || !availableDrivers().contains(DatabaseKind::SQLServer))
            QSKIP("需要自建 SQL Server 服务和本机两个 Microsoft ODBC 驱动");
        ConnectionProfile p;
        p.driver = DatabaseKind::SQLServer;
        p.id = "sqlserver-odbc-owned";
        p.host = "127.0.0.1";
        p.port = port;
        p.database = "master";
        p.user = "sa";
        p.password = password;
        p.tls = true;
        p.advanced.connectTimeout = 10;
        p.advanced.sqlServerOdbcDriver = driver17 ? SqlServerOdbcDriver::Driver17 : SqlServerOdbcDriver::Driver18;
        p.ssl.verification = SslVerification::Identity;
        QVERIFY_EXCEPTION_THROWN(connectDatabase(p),std::runtime_error);
        p.ssl.verification = SslVerification::Encryption;
        try {
            const auto db = connectDatabase(p);
            QCOMPARE(detectVersion(p.driver,db->serverVersion()),DatabaseVersion::SQLServer2022);
            const auto encrypted = db->execute("SELECT encrypt_option FROM sys.dm_exec_connections WHERE session_id=@@SPID",{},cancellation());
            QVERIFY2(encrypted.error.isEmpty(),qPrintable(encrypted.error));
            QCOMPARE(encrypted.rows.value(0).value(0).toString().trimmed(),QString("TRUE"));
            const auto batch = db->executeDefinition("SET NOCOUNT ON; DECLARE @n int = 2; "
                "WHILE @n > 0 BEGIN SET @n -= 1; IF @n = 0 BREAK; END; "
                "SELECT @n AS remaining;", {}, cancellation());
            QVERIFY2(batch.error.isEmpty(), qPrintable(batch.error));
            QCOMPARE(batch.columns.value(0), QString("remaining"));
            QCOMPARE(batch.rows.value(0).value(0).toInt(), 0);
            auto roundTrip = p;
            roundTrip.advanced.sqlServerOdbcDriver = SqlServerOdbcDriver::Automatic;
            readConnectionOptions(roundTrip,connectionOptionsJson(p));
            QCOMPARE(roundTrip.advanced.sqlServerOdbcDriver,p.advanced.sqlServerOdbcDriver);
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void sqlServerOwnedSchemaExport() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_SQLSERVER_ODBC_PORT");
        const auto password = qEnvironmentVariable("NAVIDOG_TEST_SQLSERVER_ODBC_PASSWORD");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_SQLSERVER_EDIT_OWNED") != 1 ||
            !port || password.isEmpty() || !availableDrivers().contains(DatabaseKind::SQLServer))
            QSKIP("需要专用 SQL Server 实例和 Microsoft ODBC 18");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLServer;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = "master";
        profile.user = "sa";
        profile.password = password;
        profile.tls = true;
        profile.ssl.verification = SslVerification::Encryption;
        profile.advanced.sqlServerOdbcDriver = SqlServerOdbcDriver::Driver18;
        const auto token = cancellation();
        const auto admin = connectDatabase(profile);
        const auto run = [&](Database& db, const QString& sql) {
            const auto outcome = db.executeDefinition(sql, {}, token);
            if (!outcome.error.isEmpty()) throw std::runtime_error(outcome.error.toStdString());
            return outcome;
        };
        const auto suffix = QUuid::createUuid().toString(QUuid::Id128).left(12);
        const auto sourceName = "ndg_src_" + suffix, targetName = "ndg_dst_" + suffix;
        run(*admin, "CREATE DATABASE " + sourceName);
        const auto cleanup = qScopeGuard([&] {
            for (const auto& name : {sourceName, targetName}) {
                try { run(*admin, "DROP DATABASE IF EXISTS " + name); } catch (const std::exception&) {}
            }
        });
        run(*admin, "CREATE DATABASE " + targetName);
        profile.database = sourceName;
        const auto source = connectDatabase(profile);
        const QString schema = "Demo] export", scope = "[Demo]] export].";
        run(*source, "CREATE SCHEMA [Demo]] export] AUTHORIZATION dbo");
        run(*source, "CREATE TABLE dbo.Outside (id int PRIMARY KEY)");
        run(*source, "CREATE SEQUENCE " + scope + "Numbers AS bigint START WITH 17 INCREMENT BY 3");
        run(*source, "CREATE TABLE " + scope + "Parent (id int IDENTITY(7,3) NOT NULL CONSTRAINT PK_Parent PRIMARY KEY,"
            " [标签] nvarchar(40) COLLATE Latin1_General_100_BIN2 CONSTRAINT DF_Parent DEFAULT N'未填写',"
            " score int NOT NULL, total AS ([score]+1) PERSISTED)");
        run(*source, "CREATE NONCLUSTERED INDEX IX_Score ON " + scope + "Parent(score DESC) INCLUDE ([标签]) WHERE score>0");
        run(*source, "CREATE TABLE " + scope + "Child (id int NOT NULL PRIMARY KEY,parent_id int NOT NULL)");
        run(*source, "ALTER TABLE " + scope + "Child WITH NOCHECK ADD CONSTRAINT CK_Child CHECK (parent_id>0)");
        run(*source, "ALTER TABLE " + scope + "Child ADD CONSTRAINT FK_Parent FOREIGN KEY (parent_id) REFERENCES " +
            scope + "Parent(id) ON DELETE CASCADE");
        run(*source, "CREATE VIEW " + scope + "z_existing AS SELECT id,score FROM " + scope + "Parent");
        run(*source, "CREATE VIEW " + scope + "a_dependent AS SELECT id FROM " + scope + "z_existing");
        run(*source, "ALTER VIEW " + scope + "a_dependent AS SELECT score FROM " + scope + "z_existing");
        const CatalogNode indexed{"view", "IndexedParent", sourceName, schema, "IndexedParent"};
        const SqlServerIndexedViewDraft view{"SELECT id,score FROM " + scope + "Parent", "IX_Materialized", {"id"}, {}};
        const auto built = createSqlServerIndexedView(profile, indexed, view, token);
        QVERIFY2(built.applied, qPrintable(built.error));
        run(*source, "CREATE SYNONYM " + scope + "ParentAlias FOR " + scope + "Parent");
        run(*source, "CREATE TRIGGER " + scope + "tr_child ON " + scope + "Child AFTER UPDATE AS BEGIN SET NOCOUNT ON; END");
        run(*source, "DISABLE TRIGGER " + scope + "tr_child ON " + scope + "Child");
        run(*source, "INSERT INTO " + scope + "Parent(score) VALUES (41)");
        CatalogNode scopeNode{"schema", schema, sourceName, schema};
        QVERIFY(nodeActions(scopeNode, true, profile.driver).contains(NodeAction::DumpDatabaseSql));

        QTemporaryDir local;
        QVERIFY(local.isValid());
        const auto output = local.filePath("schema.sql");
        const auto exportError = exportSqlServerSchemaSql(profile, scopeNode, output, {token, {}});
        QVERIFY2(exportError.isEmpty(), qPrintable(exportError));
        QFile file(output);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray script = file.readAll();
        file.close();
        QVERIFY(!script.contains("Outside"));
        QVERIFY(script.contains("IDENTITY(7,3)"));
        QVERIFY(script.contains("CREATE VIEW") && !script.contains("ALTER VIEW"));
        QVERIFY(script.indexOf("[z_existing]") < script.indexOf("[a_dependent]"));
        const auto second = exportSqlServerSchemaSql(profile, scopeNode, output, {token, {}});
        QVERIFY(!second.isEmpty());
        auto stopped = cancellation();
        stopped->store(true);
        const auto cancelled = local.filePath("cancelled.sql");
        QVERIFY(!exportSqlServerSchemaSql(profile, scopeNode, cancelled, {stopped, {}}).isEmpty());
        QVERIFY(!QFileInfo::exists(cancelled));

        auto destinationProfile = profile;
        destinationProfile.database = targetName;
        const auto destination = connectDatabase(destinationProfile);
        const std::string_view scriptView(script.constData(), script.size());
        for (const auto& batch : sql::splitStatements(scriptView, sql::Dialect::SQLServer)) {
            const auto statement = sql::statementSource(scriptView, batch, sql::Dialect::SQLServer);
            try {
                run(*destination, QString::fromUtf8(statement.data(), qsizetype(statement.size())));
            } catch (const std::exception& error) {
                QFAIL(qPrintable(QString::fromUtf8(error.what()) + "\n" +
                    QString::fromUtf8(statement.data(), qsizetype(statement.size()))));
            }
        }
        QCOMPARE(run(*destination, "SELECT count(*) FROM " + scope + "Parent").rows[0][0].toInt(), 0);
        run(*destination, "INSERT INTO " + scope + "Parent (score) VALUES (41)");
        const auto rows = run(*destination, "SELECT id,[标签],total FROM " + scope + "ParentAlias").rows;
        QCOMPARE(rows[0][0].toInt(), 7);
        QCOMPARE(rows[0][1].toString(), QString("未填写"));
        QCOMPARE(rows[0][2].toInt(), 42);
        QCOMPARE(run(*destination, "SELECT score FROM " + scope + "a_dependent").rows[0][0].toInt(), 41);
        QCOMPARE(run(*destination, "SELECT score FROM " + scope + "IndexedParent WITH (NOEXPAND)").rows[0][0].toInt(), 41);
        QCOMPARE(run(*destination, "SELECT NEXT VALUE FOR " + scope + "Numbers").rows[0][0].toInt(), 17);
        QCOMPARE(run(*destination, "SELECT is_disabled FROM sys.triggers WHERE name=N'tr_child'").rows[0][0].toInt(), 1);
        QCOMPARE(run(*destination, "SELECT is_not_trusted FROM sys.check_constraints WHERE name=N'CK_Child'").rows[0][0].toInt(), 1);
        QCOMPARE(run(*destination, "SELECT delete_referential_action FROM sys.foreign_keys WHERE name=N'FK_Parent'").rows[0][0].toInt(), 1);
        CatalogNode databaseNode{"database", sourceName, sourceName};
        const auto all = local.filePath("database.sql");
        const auto allError = exportSqlServerSchemaSql(profile, databaseNode, all, {token, {}});
        QVERIFY2(allError.isEmpty(), qPrintable(allError));
        QFile full(all);
        QVERIFY(full.open(QIODevice::ReadOnly));
        QVERIFY(full.readAll().contains("CREATE TABLE [dbo].[Outside]"));
    }

    void sqlServerOwnedIndexedViews() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_SQLSERVER_ODBC_PORT");
        const auto password = qEnvironmentVariable("NAVIDOG_TEST_SQLSERVER_ODBC_PASSWORD");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_SQLSERVER_EDIT_OWNED") != 1 ||
            !port || password.isEmpty() || !availableDrivers().contains(DatabaseKind::SQLServer))
            QSKIP("需要专用 SQL Server 实例和 Microsoft ODBC 18");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLServer;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = "master";
        profile.user = "sa";
        profile.password = password;
        profile.tls = true;
        profile.ssl.verification = SslVerification::Encryption;
        profile.advanced.sqlServerOdbcDriver = SqlServerOdbcDriver::Driver18;
        const auto token = cancellation();
        const auto admin = connectDatabase(profile);
        const auto execute = [&](Database& db, const QString& sql) {
            const auto outcome = db.execute(sql, {}, token);
            if (!outcome.error.isEmpty()) throw std::runtime_error(outcome.error.toStdString());
            return outcome;
        };
        profile.database = "ndg_indexed_views_" + QUuid::createUuid().toString(QUuid::Id128).left(12);
        const auto database = quoteIdentifier(profile.database, profile.driver);
        execute(*admin, "CREATE DATABASE " + database);
        const auto cleanup = qScopeGuard([&] {
            try { execute(*admin, "DROP DATABASE " + database); } catch (const std::exception&) {}
        });
        auto db = connectDatabase(profile);
        execute(*db, "CREATE TABLE dbo.Inventory(id int NOT NULL PRIMARY KEY, bucket int NOT NULL)");
        execute(*db, "INSERT INTO dbo.Inventory VALUES (1,9), (2,9)");
        CatalogNode folder{"views", "视图", profile.database, "dbo"};
        const QString select = "SELECT id AS [编号], bucket FROM dbo.Inventory";
        auto inspected = inspectSqlServerIndexedView(profile, folder, select, token);
        QVERIFY2(inspected.error.isEmpty(), qPrintable(inspected.error));
        QCOMPARE(inspected.columns, (QStringList{"编号", "bucket"}));
        QVERIFY(!inspectSqlServerIndexedView(profile, folder,
            "SELECT id INTO dbo.Wrong FROM dbo.Inventory", token).error.isEmpty());
        QVERIFY(!inspectSqlServerIndexedView(profile, folder,
            "SELECT id FROM dbo.Inventory; SELECT bucket FROM dbo.Inventory", token).error.isEmpty());
        QVERIFY(nodeActions(folder, true, profile.driver).contains(NodeAction::NewSqlServerIndexedView));

        CatalogNode created{"view", "Inventory indexed", profile.database, "dbo", "Inventory indexed"};
        SqlServerIndexedViewDraft draft{select, "IX Inventory", {"bucket", "编号"}, {}};
        auto wrong = draft;
        wrong.keys = QStringList{"bucket"};
        const auto invalid = createSqlServerIndexedView(profile, created, wrong, token);
        QVERIFY(!invalid.applied);
        const auto leftover = execute(*db, "SELECT name FROM sys.views WHERE name=N'Inventory indexed'");
        QVERIFY(leftover.rows.isEmpty());
        const auto applied = createSqlServerIndexedView(profile, created, draft, token);
        QVERIFY2(applied.applied, qPrintable(applied.error));
        const auto state = readSqlServerIndexedView(*db, created, token);
        QVERIFY(state.indexed);
        QVERIFY(state.schemaBound);
        QCOMPARE(state.indexes.value(0).first, draft.indexName);
        const auto selected = execute(*db, "SELECT [编号],bucket FROM dbo.[Inventory indexed] ORDER BY [编号]");
        QCOMPARE(selected.rows.size(), 2);

        execute(*db, "SET ANSI_NULLS, ANSI_PADDING, ANSI_WARNINGS, ARITHABORT, CONCAT_NULL_YIELDS_NULL, QUOTED_IDENTIFIER ON");
        execute(*db, "SET NUMERIC_ROUNDABORT OFF");
        execute(*db, "INSERT INTO dbo.Inventory VALUES (3,8)");
        const auto keys = execute(*db,
            "SELECT c.name FROM sys.index_columns i JOIN sys.columns c ON c.object_id=i.object_id AND c.column_id=i.column_id "
            "WHERE i.object_id=OBJECT_ID(N'dbo.[Inventory indexed]') AND i.index_id=1 ORDER BY i.key_ordinal");
        QCOMPARE(keys.rows, (QVector<QVector<QVariant>>{{"bucket"}, {"编号"}}));
        QCOMPARE(execute(*db, "SELECT COUNT(*) FROM dbo.[Inventory indexed] WITH (NOEXPAND)").rows[0][0].toInt(), 3);
        const auto props = readCatalogObjectDetails(*db, profile, created, token);
        QVERIFY2(props.error.isEmpty(), qPrintable(props.error));
        QVERIFY(props.properties.contains(qMakePair(QString("索引视图"), QString("是"))));
        const auto definition = readSourceDefinition(*db, profile, created, token);
        QVERIFY(definition.creationContext.value("readOnlyDefinition").toBool());
        const auto altered = applySourceChanges(profile, definition, created,
            "CREATE VIEW dbo.[Inventory indexed] AS SELECT id FROM dbo.Inventory", false, token);
        QVERIFY(!altered.applied);
        QVERIFY2(altered.error.contains("ALTER VIEW"), qPrintable(altered.error));
        QCOMPARE(readSqlServerIndexedView(*db, created, token).indexes.size(), 1);

        CatalogNode existing{"view", "Existing bound", profile.database, "dbo", "Existing bound"};
        execute(*db, "CREATE VIEW dbo.[Existing bound] WITH SCHEMABINDING AS SELECT id FROM dbo.Inventory");
        const auto old = inspectSqlServerIndexedView(profile, existing, {}, token);
        QVERIFY2(old.error.isEmpty(), qPrintable(old.error));
        QVERIFY(old.schemaBound);
        QVERIFY(!old.indexed);
        SqlServerIndexedViewDraft attach{{}, "IX Existing", {"id"}, old.identity};
        auto stale = attach;
        stale.expectedIdentity += "/stale";
        QVERIFY(!createSqlServerIndexedView(profile, existing, stale, token).applied);
        const auto attached = createSqlServerIndexedView(profile, existing, attach, token);
        QVERIFY2(attached.applied, qPrintable(attached.error));
        QCOMPARE(readSqlServerIndexedView(*db, existing, token).objectId, old.objectId);

        const auto catalog = loadCatalog(*db, profile, folder, token);
        QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
        for (const auto& view : catalog.nodes) {
            if (view.object != created.object && view.object != existing.object) continue;
            QVERIFY(view.tableProperties.value("sqlServerIndexed").toBool());
            QVERIFY(!nodeActions(view, true, profile.driver).contains(NodeAction::EditSource));
        }
    }

    void sqlServerOwnedViewRename() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_SQLSERVER_ODBC_PORT");
        const auto password = qEnvironmentVariable("NAVIDOG_TEST_SQLSERVER_ODBC_PASSWORD");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_SQLSERVER_EDIT_OWNED") != 1 ||
            !port || password.isEmpty() || !availableDrivers().contains(DatabaseKind::SQLServer))
            QSKIP("需要专用 SQL Server 测试实例和 Microsoft ODBC 18");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLServer;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = "sa";
        profile.password = password;
        profile.tls = true;
        profile.ssl.verification = SslVerification::Encryption;
        profile.advanced.connectTimeout = 10;
        profile.advanced.sqlServerOdbcDriver = SqlServerOdbcDriver::Driver18;
        profile.database = "tempdb";
        const auto db = connectDatabase(profile);
        const auto token = cancellation();
        const auto run = [&](const QString& sql) {
            const auto result = db->executeDefinition(sql, {}, token);
            if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
            return result;
        };
        const auto schema = "rename_" + QUuid::createUuid().toString(QUuid::Id128).left(12);
        const auto base = schema + ".source_table";
        const auto oldName = "Old View";
        const auto newName = "新视图";
        const auto old = schema + ".[Old View]", renamed = schema + ".[新视图]";
        const auto consumer = schema + ".consumer";
        const auto synonym = schema + ".alias_view";
        const auto reader = schema + "_reader";
        const auto cleanup = qScopeGuard([&] {
            for (const auto& statement : QStringList{"DROP SYNONYM IF EXISTS " + synonym,
                 "DROP VIEW IF EXISTS " + consumer, "DROP VIEW IF EXISTS " + old,
                 "DROP VIEW IF EXISTS " + renamed, "DROP VIEW IF EXISTS " + schema + ".stale_view",
                 "DROP VIEW IF EXISTS " + schema + ".stale_target", "DROP VIEW IF EXISTS " + schema + ".indexed",
                 "DROP TABLE IF EXISTS " + base, "DROP USER IF EXISTS " + reader, "DROP SCHEMA IF EXISTS " + schema}) {
                try { run(statement); } catch (const std::exception&) {}
            }
        });
        run("CREATE SCHEMA " + schema);
        run("CREATE USER " + reader + " WITHOUT LOGIN");
        run("CREATE TABLE " + base + " (a int NOT NULL PRIMARY KEY, label nvarchar(80))");
        run("INSERT INTO " + base + " VALUES (11,N'fixture')");
        run("SET QUOTED_IDENTIFIER OFF");
        run("CREATE OR ALTER VIEW " + old + " (view_key, display_label) AS "
            "SELECT a,label FROM " + base + " WHERE a > 0 WITH CHECK OPTION");
        run("GRANT SELECT ON " + old + " (view_key) TO " + reader);
        run("EXEC sys.sp_addextendedproperty @name=N'MS_Description', @value=N'保留注释', "
            "@level0type=N'SCHEMA',@level0name=N'" + schema + "',@level1type=N'VIEW',@level1name=N'Old View'");

        const CatalogNode folder{"views", "views", profile.database, schema};
        const auto get = [&](const QString& name) {
            const auto list = loadCatalog(*db, profile, folder, token);
            if (!list.error.isEmpty()) throw std::runtime_error(list.error.toStdString());
            for (const auto& node : list.nodes)
                if (node.object == name) return node;
            return CatalogNode{};
        };
        auto node = get(oldName);
        QVERIFY(nodeActions(node, true, profile.driver).contains(NodeAction::RenameObject));
        run("CREATE VIEW " + consumer + " AS SELECT view_key FROM " + old);
        auto result = changeCatalogObject(profile, node, CatalogObjectChange::Rename, token, newName);
        QVERIFY2(!result.applied && result.error.contains("consumer"), qPrintable(result.error));
        run("DROP VIEW " + consumer);
        run("CREATE SYNONYM " + synonym + " FOR " + old);
        result = changeCatalogObject(profile, node, CatalogObjectChange::Rename, token, newName);
        QVERIFY2(!result.applied && result.error.contains("alias_view"), qPrintable(result.error));
        run("DROP SYNONYM " + synonym);
        auto stale = node;
        stale.key = "-1";
        QVERIFY(!changeCatalogObject(profile, stale, CatalogObjectChange::Rename, token, newName).applied);

        result = changeCatalogObject(profile, node, CatalogObjectChange::Rename, token, newName);
        QVERIFY2(result.applied, qPrintable(result.error));
        QVERIFY(get(oldName).key.isEmpty());
        const auto after = get(newName);
        QCOMPARE(after.key, node.key);
        QCOMPARE(after.comment, QString("保留注释"));
        QCOMPARE(run("SELECT view_key,display_label FROM " + renamed).rows.front().value(0).toInt(), 11);
        const auto module = run("SELECT definition,uses_quoted_identifier FROM sys.sql_modules "
                                "WHERE object_id=OBJECT_ID(N'" + renamed + "')").rows.front();
        QVERIFY(module[0].toString().contains(QRegularExpression(
            R"((CREATE|ALTER)\s+VIEW)", QRegularExpression::CaseInsensitiveOption)));
        QVERIFY(module[0].toString().contains("[新视图]"));
        QVERIFY(module[0].toString().contains("WITH CHECK OPTION"));
        QVERIFY(!module[1].toBool());
        QCOMPARE(run("SELECT COUNT(*) FROM sys.database_permissions p JOIN sys.database_principals r "
                     "ON p.grantee_principal_id=r.principal_id WHERE p.major_id=OBJECT_ID(N'" + renamed +
                     "') AND p.minor_id=1 AND r.name=N'" + reader + "' AND p.permission_name='SELECT'")
                     .rows.front().front().toInt(), 1);

        run("CREATE VIEW " + schema + ".stale_view AS SELECT * FROM " + base);
        run("ALTER TABLE " + base + " ADD optionally_new int NULL");
        result = changeCatalogObject(profile, get("stale_view"), CatalogObjectChange::Rename, token, "stale_target");
        QVERIFY2(!result.applied && result.error.contains("字段"), qPrintable(result.error));
        QVERIFY(get("stale_target").key.isEmpty());
        QVERIFY(!get("stale_view").key.isEmpty());

        run("SET ANSI_NULLS, ANSI_PADDING, ANSI_WARNINGS, ARITHABORT, CONCAT_NULL_YIELDS_NULL, QUOTED_IDENTIFIER ON");
        run("SET NUMERIC_ROUNDABORT OFF");
        run("CREATE VIEW " + schema + ".indexed WITH SCHEMABINDING AS SELECT a FROM " + base);
        run("CREATE UNIQUE CLUSTERED INDEX ix_owned_view_rename ON " + schema + ".indexed(a)");
        auto indexed = get("indexed");
        QVERIFY(!nodeActions(indexed, true, profile.driver).contains(NodeAction::RenameObject));
        indexed.tableProperties.clear();
        QVERIFY(!changeCatalogObject(profile, indexed, CatalogObjectChange::Rename, token, "guarded").applied);
        QCOMPARE(run("SELECT COUNT(*) FROM sys.indexes WHERE name='ix_owned_view_rename'").rows.front().front().toInt(), 1);
    }

    void sqlServerOwnedTableGridEditing() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_SQLSERVER_ODBC_PORT");
        const auto password = qEnvironmentVariable("NAVIDOG_TEST_SQLSERVER_ODBC_PASSWORD");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_SQLSERVER_EDIT_OWNED") != 1 ||
            !port || password.isEmpty() || !availableDrivers().contains(DatabaseKind::SQLServer))
            QSKIP("需要专用的、可写入的 SQL Server 测试实例和 Microsoft ODBC 18");
        ConnectionProfile p;
        p.driver = DatabaseKind::SQLServer;
        p.id = "sqlserver-grid-owned";
        p.host = "127.0.0.1";
        p.port = port;
        p.database = "tempdb";
        p.user = "sa";
        p.password = password;
        p.tls = true;
        p.advanced.connectTimeout = 10;
        p.advanced.sqlServerOdbcDriver = SqlServerOdbcDriver::Driver18;
        p.ssl.verification = SslVerification::Encryption;
        const auto token = cancellation();
        const auto db = connectDatabase(p);
        const auto suffix = QUuid::createUuid().toString(QUuid::Id128);
        const auto tableName = "grid_" + suffix;
        const auto table = "dbo." + tableName;
        const auto trigger = "dbo.after_" + suffix;
        const auto blocker = "dbo.instead_" + suffix;
        const auto audit = "dbo.audit_" + suffix;
        const auto execute = [&](const QString& sql) { return db->executeDefinition(sql, {}, token); };
        const auto cleanup = qScopeGuard([&] {
            execute("DROP TABLE IF EXISTS " + table);
            execute("DROP TABLE IF EXISTS " + audit);
        });
        auto result = execute("CREATE TABLE " + table + " (id BIGINT IDENTITY PRIMARY KEY, "
            "note NVARCHAR(80) NOT NULL UNIQUE DEFAULT N'未填写', payload VARBINARY(8) NULL, "
            "rv ROWVERSION, [__navidog_page_row] INT NULL)");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        result = execute("INSERT INTO " + table + " (note,payload) "
            "VALUES (N'第一[行]',0x00FF), (N'第二行',0xCAFE), (N'第三行',NULL)");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        const auto source = queryDataSource(*db, p, "SELECT * FROM " + table + " WHERE id = 1", token);
        QVERIFY(source);
        QCOMPARE(source->database, QString("tempdb"));
        QCOMPARE(source->schema, QString("dbo"));
        QCOMPARE(source->object, tableName);
        QCOMPARE(source->filter, QString("id = 1"));

        result = execute("CREATE TABLE " + audit + " (id INT PRIMARY KEY, counter INT NOT NULL)");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        result = execute("INSERT INTO " + audit + " VALUES (1,0)");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        result = execute("CREATE TRIGGER " + trigger + " ON " + table + " AFTER UPDATE AS "
            "BEGIN SET NOCOUNT ON; UPDATE " + audit + " SET counter=counter+1 WHERE id=1; END");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));

        DataPageRequest request;
        request.node.kind = "table";
        request.node.database = p.database;
        request.node.schema = "dbo";
        request.node.name = request.node.object = tableName;
        request.pageSize = 2;
        const auto first = readDataPage(p, request, token);
        QVERIFY2(first.error.isEmpty(), qPrintable(first.error));
        QVERIFY(first.editable);
        QVERIFY(first.hasMore);
        QCOMPARE(first.result.rows.size(), 2);
        QCOMPARE(first.result.rows[0][2].toByteArray(), QByteArray::fromHex("00FF"));
        QVERIFY(!first.schema.columns[0].protectedReason.isEmpty());
        QVERIFY(!first.schema.columns[3].protectedReason.isEmpty());

        request.offset = 2;
        request.afterKey = {first.result.rows[1][0]};
        const auto second = readDataPage(p, request, token);
        QVERIFY2(second.error.isEmpty(), qPrintable(second.error));
        QCOMPARE(second.result.rows.size(), 1);
        QCOMPARE(second.result.rows[0][0].toInt(), 3);
        QVERIFY(second.keyset);
        request.afterKey.clear();
        const auto offset = readDataPage(p, request, token);
        QVERIFY2(offset.error.isEmpty(), qPrintable(offset.error));
        QCOMPARE(offset.result.rows, second.result.rows);
        request.offset = 0;
        request.filterColumn = 1;
        request.filter = DataFilter::Contains;
        request.filterValue = "[";
        const auto filtered = readDataPage(p, request, token);
        QVERIFY2(filtered.error.isEmpty(), qPrintable(filtered.error));
        QCOMPARE(filtered.result.rows, QVector<QVector<QVariant>>{first.result.rows[0]});

        DataRowChange edit, remove, insert;
        edit.state = DataRowState::Modified;
        edit.original = edit.values = first.result.rows[0];
        edit.values[1] = QString("修改[成功]");
        edit.values[2] = QByteArray::fromHex("123456");
        edit.touched = {1, 2};
        remove.state = DataRowState::Deleted;
        remove.original = remove.values = first.result.rows[1];
        insert.state = DataRowState::Inserted;
        insert.values.resize(first.schema.columns.size());
        const auto change = commitDataChanges(p, first.schema, {edit, remove, insert}, token);
        QVERIFY2(change.error.isEmpty(), qPrintable(change.error));
        QCOMPARE(change.inserted, 1);
        QCOMPARE(change.updated, 1);
        QCOMPARE(change.deleted, 1);
        result = db->execute("SELECT id,note,payload FROM " + table + " ORDER BY id", {}, token);
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QCOMPARE(result.rows.size(), 3);
        QCOMPARE(result.rows[0][1].toString(), QString("修改[成功]"));
        QCOMPARE(result.rows[0][2].toByteArray(), QByteArray::fromHex("123456"));
        QCOMPARE(result.rows[1][0].toInt(), 3);
        QCOMPARE(result.rows[2][1].toString(), QString("未填写"));
        QCOMPARE(db->execute("SELECT counter FROM " + audit, {}, token).rows.value(0).value(0).toInt(), 1);

        const auto stale = commitDataChanges(p, first.schema, {edit}, token);
        QVERIFY(stale.rolledBack);
        QVERIFY2(stale.error.contains("其他会话"), qPrintable(stale.error));

        auto duplicate = insert;
        duplicate.values[1] = QString("未填写");
        duplicate.touched = {1};
        request.filter = DataFilter::None;
        const auto fresh = readDataPage(p, request, token);
        QVERIFY2(fresh.error.isEmpty(), qPrintable(fresh.error));
        edit.original = edit.values = fresh.result.rows[0];
        edit.values[1] = QString("必须回滚");
        edit.touched = {1};
        const auto rolledBack = commitDataChanges(p, fresh.schema, {edit, duplicate}, token);
        QVERIFY(rolledBack.rolledBack);
        QVERIFY(!rolledBack.error.isEmpty());
        QCOMPARE(db->execute("SELECT note FROM " + table + " WHERE id=1", {}, token)
                     .rows.value(0).value(0).toString(), QString("修改[成功]"));
        QCOMPARE(db->execute("SELECT counter FROM " + audit, {}, token).rows.value(0).value(0).toInt(), 1);

        result = execute("CREATE TRIGGER " + blocker + " ON " + table +
            " INSTEAD OF DELETE AS BEGIN SET NOCOUNT ON; END");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        const auto restricted = readDataPage(p, request, token);
        QVERIFY2(restricted.error.isEmpty(), qPrintable(restricted.error));
        QVERIFY(!restricted.editable);
        QVERIFY(restricted.readOnlyReason.contains("INSTEAD OF"));
        const auto rejected = commitDataChanges(p, fresh.schema, {edit}, token);
        QVERIFY(rejected.error.contains("INSTEAD OF"));
    }

    void bigQueryRestProtocol() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_BIGQUERY_PROTOCOL_PORT");
        if (!port) QSKIP("需要自建 BigQuery Jobs REST 协议夹具");
        ConnectionProfile p;
        p.driver = DatabaseKind::BigQuery;
        p.id = "bigquery-owned";
        p.host = "127.0.0.1";
        p.port = port;
        p.database = "navidog-owned.owned";
        p.bigQueryLocation = "US";
        p.bigQueryMaxBilled = "549755813888";
        p.credentialSource = CredentialSource::Passwordless;
        p.tls = false;
        p.advanced.connectTimeout = 3;
        p.advanced.readTimeout = 5;
        const auto token = cancellation();
        try {
            const auto db = connectDatabase(p);
            const auto datasets = loadCatalog(*db,p,{},token);
            QVERIFY2(datasets.error.isEmpty(),qPrintable(datasets.error));
            QCOMPARE(datasets.nodes.size(),1);
            QCOMPARE(datasets.nodes[0].schema,QString("owned"));
            const auto folders = loadCatalog(*db,p,datasets.nodes[0],token);
            QCOMPARE(folders.nodes.size(),5);
            QVERIFY(std::any_of(folders.nodes.cbegin(),folders.nodes.cend(),[](const auto& n){return n.kind=="materializedViews";}));
            QVERIFY(std::any_of(folders.nodes.cbegin(),folders.nodes.cend(),[](const auto& n){return n.kind=="functions";}));
            QVERIFY(std::any_of(folders.nodes.cbegin(),folders.nodes.cend(),[](const auto& n){return n.kind=="procedures";}));
            const auto tables = loadCatalog(*db,p,folders.nodes[0],token);
            const auto views = loadCatalog(*db,p,folders.nodes[1],token);
            QCOMPARE(tables.nodes.size(),1);
            QCOMPARE(views.nodes.size(),1);
            QCOMPARE(tables.nodes[0].object,QString("events"));
            QCOMPARE(views.nodes[0].object,QString("event_view"));
            const auto branches = loadCatalog(*db,p,tables.nodes[0],token);
            const auto columns = loadCatalog(*db,p,branches.nodes.value(0),token);
            QCOMPARE(columns.nodes.size(),4);
            QCOMPARE(columns.nodes[1].detail,QString("NUMERIC"));
            const auto reply = db->execute(previewSql(p,tables.nodes[0]),{10,4096,256},token);
            QVERIFY2(reply.error.isEmpty(),qPrintable(reply.error));
            QCOMPARE(reply.rows.size(),2);
            QCOMPARE(reply.rows[0][0].toString(),QString("9007199254740993"));
            QCOMPARE(reply.rows[1][0].toString(),QString("9007199254740994"));
            QCOMPARE(reply.rows[0][1].toString(),QString("123456789012345.123456789"));
            QCOMPARE(reply.rows[0][2].toByteArray(),QByteArray::fromHex("00ff80"));
            const auto limited = db->executeBound("SELECT ?",{7},{1,4096,8},token);
            QVERIFY2(limited.error.isEmpty(),qPrintable(limited.error));
            QCOMPARE(limited.rows.size(),1);
            QVERIFY(limited.truncated);
            QVERIFY(limited.cellTruncated);

            const auto stop = cancellation();
            auto interrupt = std::async(std::launch::async,[stop] {
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
                stop->store(true);
            });
            const auto interrupted = db->execute("SELECT 1 AS NavidogSlowQuery",{},stop);
            interrupt.get();
            QVERIFY(interrupted.cancelled);
            QVERIFY(db->execute("SELECT 1",{},token).error.isEmpty());
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void bigQueryOwnedEmulator() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_BIGQUERY_EMULATOR_PORT");
        if (!port) QSKIP("需要自建 BigQuery 模拟器和 batches 测试表");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::BigQuery;
        profile.id = "bigquery-owned-emulator";
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = "navidog-owned.owned";
        profile.bigQueryLocation = "US";
        profile.credentialSource = CredentialSource::Passwordless;
        profile.tls = false;
        profile.advanced.readTimeout = 10;
        const auto token = cancellation();
        try {
            const auto db = connectDatabase(profile);
            const auto datasets = loadCatalog(*db,profile,{},token);
            QVERIFY2(datasets.error.isEmpty(),qPrintable(datasets.error));
            const auto found = std::find_if(datasets.nodes.cbegin(),datasets.nodes.cend(),[](const auto &node) {
                return node.schema == "owned";
            });
            QVERIFY(found != datasets.nodes.cend());
            const auto folders = loadCatalog(*db,profile,*found,token);
            const auto tables = loadCatalog(*db,profile,folders.nodes.value(0),token);
            QVERIFY2(tables.error.isEmpty(),qPrintable(tables.error));
            const auto batches = std::find_if(tables.nodes.cbegin(),tables.nodes.cend(),[](const auto &node) {
                return node.object == "batches";
            });
            QVERIFY(batches != tables.nodes.cend());
            const auto branches = loadCatalog(*db,profile,*batches,token);
            const auto columns = loadCatalog(*db,profile,branches.nodes.value(0),token);
            QVERIFY2(columns.error.isEmpty(),qPrintable(columns.error));
            QCOMPARE(columns.nodes.size(),4);
            QCOMPARE(columns.nodes[1].detail,QString("NUMERIC"));
            const auto result = db->execute("SELECT * FROM `navidog-owned.owned.batches` ORDER BY id",{3,4096,128},token);
            QVERIFY2(result.error.isEmpty(),qPrintable(result.error));
            QCOMPARE(result.rows.size(),2);
            QCOMPARE(result.rows[0][1].toString(),QString("123.456"));
            QCOMPARE(result.rows[0][2].toByteArray(),QByteArray("abc"));
            QCOMPARE(result.rows[1][3].toString(),QString("夹具"));
            const auto capped = db->execute(previewSql(profile,*batches),{1,4096,128},token);
            QVERIFY2(capped.error.isEmpty(),qPrintable(capped.error));
            QCOMPARE(capped.rows.size(),1);
            QVERIFY(capped.truncated);
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void ownedNativeWireProfiles_data() {
        QTest::addColumn<DatabaseKind>("driver");
        QTest::addColumn<QByteArray>("fixture");
        QTest::newRow("mysql") << DatabaseKind::CustomMySql << QByteArray("MYSQL");
        QTest::newRow("postgres") << DatabaseKind::CustomPostgres << QByteArray("POSTGRES");
        QTest::newRow("questdb") << DatabaseKind::QuestDb << QByteArray("QUESTDB");
        QTest::newRow("dolt") << DatabaseKind::Dolt << QByteArray("DOLT");
        QTest::newRow("manticore") << DatabaseKind::ManticoreSearch << QByteArray("MANTICORE");
    }

    void ownedNativeWireProfiles() {
        QFETCH(DatabaseKind,driver);
        QFETCH(QByteArray,fixture);
        const auto key = QByteArray("NAVIDOG_TEST_WIRE_") + fixture;
        const int port = qEnvironmentVariableIntValue(key+"_PORT");
        if (!port || !availableDrivers().contains(driver)) QSKIP("需要对应客户端库及自建实例");
        ConnectionProfile profile;
        profile.driver = driver;
        profile.id = "owned-wire-" + databaseKindKey(driver);
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = qEnvironmentVariable(key+"_USER");
        profile.password = qEnvironmentVariable(key+"_PASSWORD");
        profile.database = qEnvironmentVariable(key+"_DATABASE");
        profile.ssl.caFile = qEnvironmentVariable(key+"_CA");
        profile.tls = !profile.ssl.caFile.isEmpty();
        if (profile.tls) profile.ssl.verification = SslVerification::CertificateAuthority;
        const auto cancel = cancellation();
        try {
            const auto db = connectDatabase(profile);
            const auto catalog = loadCatalog(*db,profile,{},cancel);
            QCOMPARE(catalog.nodes.size(),1);
            const auto result = db->execute(previewSql(profile,catalog.nodes.front()),{},cancel);
            QVERIFY2(result.error.isEmpty(),qPrintable(result.error));
            QVERIFY(!result.rows.isEmpty());
            if (driver==DatabaseKind::QuestDb)
                QVERIFY2(result.rows[0][0].toString().contains("QuestDB 9.1.0"),qPrintable(result.rows[0][0].toString()));
            QCOMPARE(databaseKindFromKey(databaseKindKey(driver)),driver);
            QueryService service;
            QSignalSpy finished(&service,&QueryService::connectionTestCompleted);
            QVERIFY(service.testConnection(profile,"owned-native-wire"));
            QTRY_COMPARE_WITH_TIMEOUT(finished.size(),1,10000);
            const auto outcome = finished.front().at(1).value<QueryOutcome>();
            QVERIFY2(outcome.result.error.isEmpty(),qPrintable(outcome.result.error));
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void ownedHttpServiceConnections_data() {
        QTest::addColumn<DatabaseKind>("driver");
        QTest::addColumn<QString>("fixture");
        QTest::newRow("rqlite") << DatabaseKind::Rqlite << QString("RQLITE");
        QTest::newRow("qdrant") << DatabaseKind::Qdrant << QString("QDRANT");
        QTest::newRow("weaviate") << DatabaseKind::Weaviate << QString("WEAVIATE");
        QTest::newRow("chroma") << DatabaseKind::ChromaDb << QString("CHROMA");
        QTest::newRow("couchdb") << DatabaseKind::CouchDb << QString("COUCHDB");
        QTest::newRow("meilisearch") << DatabaseKind::Meilisearch << QString("MEILI");
        QTest::newRow("elasticsearch") << DatabaseKind::Elasticsearch << QString("ELASTIC");
        QTest::newRow("opensearch") << DatabaseKind::OpenSearch << QString("OPENSEARCH");
        QTest::newRow("easysearch") << DatabaseKind::Easysearch << QString("EASYSEARCH");
        QTest::newRow("solr") << DatabaseKind::Solr << QString("SOLR");
        QTest::newRow("hbase") << DatabaseKind::HBase << QString("HBASE");
        QTest::newRow("milvus") << DatabaseKind::Milvus << QString("MILVUS");
        QTest::newRow("pulsar") << DatabaseKind::Pulsar << QString("PULSAR");
        QTest::newRow("consul") << DatabaseKind::Consul << QString("CONSUL");
        QTest::newRow("victoriametrics") << DatabaseKind::VictoriaMetrics << QString("VICTORIA");
        QTest::newRow("nacos") << DatabaseKind::Nacos << QString("NACOS");
        QTest::newRow("influxdb") << DatabaseKind::InfluxDb << QString("INFLUX2");
        QTest::newRow("influxdb3") << DatabaseKind::InfluxDb3 << QString("INFLUX3");
        QTest::newRow("turso") << DatabaseKind::Turso << QString("TURSO");
        QTest::newRow("cloudflare-d1") << DatabaseKind::CloudflareD1 << QString("D1");
        QTest::newRow("dynamodb") << DatabaseKind::DynamoDb << QString("DYNAMO");
        QTest::newRow("salesforce") << DatabaseKind::Salesforce << QString("SALESFORCE");
    }

    void ownedHttpServiceConnections() {
        QFETCH(DatabaseKind,driver);
        QFETCH(QString,fixture);
        const auto key = "NAVIDOG_TEST_HTTP_" + fixture.toLatin1();
        const auto port = qEnvironmentVariableIntValue(key+"_PORT");
        if (!port) QSKIP("需要本项目自建的 HTTP 服务");
        ConnectionProfile profile;
        profile.driver = driver;
        profile.id = "owned-http-" + databaseKindKey(driver);
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = qEnvironmentVariable(key+"_USER");
        profile.password = qEnvironmentVariable(key+"_PASSWORD");
        profile.database = qEnvironmentVariable(key+"_DATABASE");
        profile.tls = false;
        const auto token = cancellation();
        try {
            auto db = connectDatabase(profile);
            QVERIFY(!db->serverVersion().isEmpty());
            const auto catalog = loadCatalog(*db,profile,{},token);
            const auto serviceNode = std::find_if(catalog.nodes.cbegin(),catalog.nodes.cend(),[](const auto& node) {
                return node.kind=="httpServiceInfo";
            });
            QVERIFY(serviceNode!=catalog.nodes.cend());
            const auto command = previewSql(profile,*serviceNode);
            const auto info = db->execute(command,{},token);
            QVERIFY2(info.error.isEmpty(),qPrintable(info.error));
            QCOMPARE(info.rows.value(0).value(0).toString(),databaseKindName(driver));
            QCOMPARE(info.rows.value(0).value(1).toString(),db->serverVersion());
            QCOMPARE(databaseKindFromKey(databaseKindKey(driver)),driver);
            if (!profile.password.isEmpty() && driver!=DatabaseKind::DynamoDb) {
                auto rejected = profile;
                rejected.password = QUuid::createUuid().toString(QUuid::Id128);
                QVERIFY_EXCEPTION_THROWN(connectDatabase(rejected),std::runtime_error);
            }
            QueryService service;
            QSignalSpy finished(&service,&QueryService::connectionTestCompleted);
            QVERIFY(service.testConnection(profile,"owned-http"));
            QTRY_COMPARE_WITH_TIMEOUT(finished.size(),1,10000);
            const auto outcome = finished.front().at(1).value<QueryOutcome>();
            QVERIFY2(outcome.result.error.isEmpty(),qPrintable(outcome.result.error));
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void mqttOwnedBroker() {
        const int port = qEnvironmentVariableIntValue("NAVIDOG_TEST_MQTT_PORT");
        if (!port) QSKIP("需要自建 MQTT Broker");
        ConnectionProfile profile;
        profile.id = "owned-mqtt";
        profile.driver = DatabaseKind::Mqtt;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.tls = false;
        profile.user = qEnvironmentVariable("NAVIDOG_TEST_MQTT_USER");
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_MQTT_PASSWORD");
        const auto token = cancellation();
        try {
            const auto db = connectDatabase(profile);
            QCOMPARE(db->serverVersion(),QString("MQTT 3.1.1"));
            const auto catalog = loadCatalog(*db,profile,{},token);
            QCOMPARE(catalog.nodes.size(),2);
            const auto result = db->execute(previewSql(profile,catalog.nodes.front()),{},token);
            QVERIFY2(result.error.isEmpty(),qPrintable(result.error));
            QCOMPARE(result.rows.value(0).value(1).toString(),QString("已连接"));
            QueryService service;
            QSignalSpy finished(&service,&QueryService::connectionTestCompleted);
            QVERIFY(service.testConnection(profile,"owned-mqtt"));
            QTRY_COMPARE_WITH_TIMEOUT(finished.size(),1,10000);
            const auto outcome = finished.front().at(1).value<QueryOutcome>();
            QVERIFY2(outcome.result.error.isEmpty(),qPrintable(outcome.result.error));
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void mqttOwnedTls() {
        const int port = qEnvironmentVariableIntValue("NAVIDOG_TEST_MQTT_TLS_PORT");
        const auto ca = qEnvironmentVariable("NAVIDOG_TEST_MQTT_CA");
        if (!port || ca.isEmpty()) QSKIP("需要带自建 CA 的 MQTT Broker");
        ConnectionProfile profile;
        profile.id = "owned-mqtt-tls";
        profile.driver = DatabaseKind::Mqtt;
        profile.host = "127.0.0.1";
        profile.ssl.serverName = "localhost";
        profile.port = port;
        profile.tls = true;
        QVERIFY_EXCEPTION_THROWN(connectDatabase(profile),std::runtime_error);
        profile.ssl.caFile = ca;
        try {
            const auto db = connectDatabase(profile);
            const auto result = db->execute(previewSql(profile,{}),{},cancellation());
            QVERIFY2(result.error.isEmpty(),qPrintable(result.error));
            profile.ssl.serverName.clear();
            QVERIFY_EXCEPTION_THROWN(connectDatabase(profile),std::runtime_error);
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void nebulaOwnedGraph() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_NEBULA_PORT");
        const auto password = qEnvironmentVariable("NAVIDOG_TEST_NEBULA_PASSWORD");
        if (!port || password.isEmpty() || !availableDrivers().contains(DatabaseKind::NebulaGraph))
            QSKIP("需要自建 NebulaGraph 3.8 集群及图测试数据");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::NebulaGraph;
        profile.id = "nebula-owned";
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = "root";
        profile.password = password;
        profile.database = "navowned";
        profile.tls = false;
        profile.advanced.connectTimeout = 5;
        const auto token = cancellation();
        try {
            auto rejected = profile;
            rejected.password = QUuid::createUuid().toString(QUuid::Id128);
            QVERIFY_EXCEPTION_THROWN(connectDatabase(rejected),std::runtime_error);
            const auto db = connectDatabase(profile);
            QCOMPARE(detectVersion(profile.driver,db->serverVersion()),DatabaseVersion::NebulaGraph3_8);
            const auto spaces = loadCatalog(*db,profile,{},token);
            QVERIFY2(spaces.error.isEmpty(),qPrintable(spaces.error));
            const auto space = std::find_if(spaces.nodes.cbegin(),spaces.nodes.cend(),[](const auto &node) {
                return node.kind == "nebulaSpace" && node.database == "navowned";
            });
            QVERIFY(space != spaces.nodes.cend());
            const auto groups = loadCatalog(*db,profile,*space,token);
            QCOMPARE(groups.nodes.size(),2);
            const auto tags = loadCatalog(*db,profile,groups.nodes[0],token);
            QVERIFY2(tags.error.isEmpty(),qPrintable(tags.error));
            QCOMPARE(tags.nodes.value(0).object,QString("person"));
            const auto edges = loadCatalog(*db,profile,groups.nodes[1],token);
            QVERIFY2(edges.error.isEmpty(),qPrintable(edges.error));
            QCOMPARE(edges.nodes.value(0).object,QString("knows"));
            const auto properties = loadCatalog(*db,profile,tags.nodes[0],token);
            QVERIFY2(properties.error.isEmpty(),qPrintable(properties.error));
            QCOMPARE(properties.nodes.size(),2);
            QCOMPARE(properties.nodes[1].detail,QString("int64"));
            const auto preview = db->execute(previewSql(profile,tags.nodes[0]),{},token);
            QVERIFY2(preview.error.isEmpty(),qPrintable(preview.error));
            QCOMPARE(preview.rows.size(),2);
            const auto bounded = db->execute(previewSql(profile,tags.nodes[0]),{1,4096,16},token);
            QVERIFY2(bounded.error.isEmpty(),qPrintable(bounded.error));
            QCOMPARE(bounded.rows.size(),1);
            QVERIFY(bounded.truncated);
            QVERIFY(bounded.cellTruncated);
            const auto result = db->execute(R"(MATCH p=(a:person)-[r:knows]->(b:person)
                                               WHERE id(a)=="alice" RETURN a,r,p,a.person.score LIMIT 10)",{},token);
            QVERIFY2(result.error.isEmpty(),qPrintable(result.error));
            QCOMPARE(result.rows.size(),1);
            QCOMPARE(result.columnTypes,QStringList({"NODE","RELATIONSHIP","PATH","INT64"}));
            const auto row = result.rows[0];
            const auto node = QJsonDocument::fromJson(row[0].toString().toUtf8()).object();
            const auto path = QJsonDocument::fromJson(row[2].toString().toUtf8()).object();
            QCOMPARE(node.value("properties").toObject().value("person").toObject().value("name").toString(),
                     QString("Navidog 中文"));
            QCOMPARE(path.value("nodes").toArray().size(),2);
            QCOMPARE(path.value("relationships").toArray().size(),1);
            QCOMPARE(row[3].toLongLong(),9007199254740993LL);
            const auto cancelled = cancellation();
            cancelled->store(true);
            QVERIFY(db->execute("YIELD 1",{},cancelled).cancelled);
            QVERIFY(db->execute("YIELD 1",{},token).error.isEmpty());

            const auto guestPassword = qEnvironmentVariable("NAVIDOG_TEST_NEBULA_GUEST_PASSWORD");
            if (!guestPassword.isEmpty()) {
                auto guest = profile;
                guest.user = "navidog_guest";
                guest.password = guestPassword;
                const auto readOnly = connectDatabase(guest);
                QVERIFY(readOnly->execute(previewSql(guest,tags.nodes[0]),{},token).error.isEmpty());
                const auto denied = readOnly->execute(
                    R"(INSERT VERTEX person(name,score) VALUES "guest-attempt":("denied",0))",{},token);
                QVERIFY(!denied.error.isEmpty());
            }

            QueryService service;
            QSignalSpy finished(&service,&QueryService::connectionTestCompleted);
            QVERIFY(service.testConnection(profile,"nebula-owned"));
            QTRY_COMPARE_WITH_TIMEOUT(finished.size(),1,10000);
            const auto outcome = finished.front().at(1).value<QueryOutcome>();
            QVERIFY2(outcome.result.error.isEmpty(),qPrintable(outcome.result.error));
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void nebulaOwnedTlsAndCancellation() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_NEBULA_TLS_PORT");
        const auto blockedPort = qEnvironmentVariableIntValue("NAVIDOG_TEST_NEBULA_BLOCKED_PORT");
        const auto ca = qEnvironmentVariable("NAVIDOG_TEST_NEBULA_CA");
        const auto password = qEnvironmentVariable("NAVIDOG_TEST_NEBULA_PASSWORD");
        if (!port || !blockedPort || ca.isEmpty() || password.isEmpty() ||
            !availableDrivers().contains(DatabaseKind::NebulaGraph))
            QSKIP("需要自建 NebulaGraph TLS 服务和延迟响应夹具");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::NebulaGraph;
        profile.id = "nebula-owned-tls";
        profile.host = "localhost";
        profile.port = port;
        profile.user = "root";
        profile.password = password;
        profile.database = "navowned";
        profile.advanced.connectTimeout = 5;
        profile.tls = true;
        try {
            QVERIFY_EXCEPTION_THROWN(connectDatabase(profile),std::runtime_error);
            profile.ssl.caFile = ca;
            const auto verified = connectDatabase(profile);
            const auto result = verified->execute("YIELD 7 AS sample",{},cancellation());
            QVERIFY2(result.error.isEmpty(),qPrintable(result.error));
            QCOMPARE(result.rows.value(0).value(0).toLongLong(),7LL);
            profile.host = "127.0.0.1";
            QVERIFY_EXCEPTION_THROWN(connectDatabase(profile),std::runtime_error);
            profile.tls = false;
            profile.ssl.caFile.clear();
            profile.port = blockedPort;
            const auto blocked = connectDatabase(profile);
            const auto stop = cancellation();
            auto interrupt = std::async(std::launch::async,[stop] {
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
                stop->store(true);
            });
            const auto cancelled = blocked->execute("YIELD 1",{},stop);
            interrupt.get();
            QVERIFY2(cancelled.cancelled,qPrintable(cancelled.error));
            QVERIFY(!blocked->healthy());
            QVERIFY(verified->execute("YIELD 1",{},cancellation()).error.isEmpty());
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void rocketMqOwnedRemoting() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_ROCKETMQ_PORT");
        if (!port || !availableDrivers().contains(DatabaseKind::RocketMq))
            QSKIP("需要自建 RocketMQ 5.3.2 NameServer 与 Broker");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::RocketMq;
        profile.id = "rocketmq-owned";
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.tls = false;
        profile.readOnly = true;
        profile.credentialSource = CredentialSource::Passwordless;
        profile.advanced.connectTimeout = 5;
        const auto token = cancellation();
        try {
            const auto db = connectDatabase(profile);
            QCOMPARE(detectVersion(profile.driver,db->serverVersion()),DatabaseVersion::RocketMq5);
            const auto checked = [&](const QString &command, QueryLimits limits = {}) {
                const auto result = db->execute(command,limits,token);
                if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
                return result;
            };
            const auto root = loadCatalog(*db,profile,{},token);
            QCOMPARE(root.nodes.size(),3);
            QVERIFY(!checked(previewSql(profile,root.nodes[0])).rows.isEmpty());
            const auto topics = loadCatalog(*db,profile,root.nodes[1],token);
            QVERIFY2(topics.error.isEmpty(),qPrintable(topics.error));
            const auto topic = std::find_if(topics.nodes.cbegin(),topics.nodes.cend(),[](const auto &n) {
                return n.object == "NavidogOwnedEvents";
            });
            QVERIFY(topic != topics.nodes.cend());
            const auto queues = loadCatalog(*db,profile,*topic,token);
            QCOMPARE(queues.nodes.size(),2);
            QCOMPARE(checked(previewSql(profile,queues.nodes[0])).rows.value(0).value(1).toInt(),3);
            auto offsets = checked(previewSql(profile,queues.nodes[1]));
            QCOMPARE(offsets.rows.size(),3);
            QVERIFY(std::any_of(offsets.rows.cbegin(),offsets.rows.cend(),[](const auto &row) {
                return row.value(4).toLongLong() > 0;
            }));
            const auto groups = loadCatalog(*db,profile,root.nodes[2],token);
            QVERIFY2(groups.error.isEmpty(),qPrintable(groups.error));
            QVERIFY(std::any_of(groups.nodes.cbegin(),groups.nodes.cend(),[](const auto &n) {
                return n.object=="NavidogOwnedReaders";
            }));
            const auto lag = R"({"op":"offsets","topic":"NavidogOwnedEvents","group":"NavidogOwnedReaders"})";
            const auto before = checked(lag);
            QCOMPARE(before.rows.size(),3);
            QVERIFY(std::any_of(before.rows.cbegin(),before.rows.cend(),[](const auto &row) {
                return row.value(5).toLongLong() > 0;
            }));
            const auto find = R"({"op":"messages","topic":"NavidogOwnedEvents","key":"NavidogOwnedKey"})";
            const auto messages = checked(find);
            QVERIFY(!messages.rows.isEmpty());
            QCOMPARE(messages.rows.first().value(7).toByteArray(),QString("Navidog 自建消息").toUtf8());
            QCOMPARE(messages.rows.first().value(5).toString(),QString("navidog"));
            const auto clipped = checked(find,{1,4096,7});
            QVERIFY(clipped.cellTruncated);
            QCOMPARE(clipped.rows.first().value(7).toByteArray().size(),7);
            QCOMPARE(checked(lag).rows,before.rows);
            QVERIFY(checked(R"({"op":"messages","topic":"NavidogOwnedEvents","key":"NavidogMissingMessage"})").rows.isEmpty());
            QVERIFY(!db->execute(R"({"op":"publish","topic":"NavidogOwnedEvents"})",{},token).error.isEmpty());
            const auto stopped = cancellation();
            stopped->store(true);
            QVERIFY(db->execute(R"({"op":"topics"})",{},stopped).cancelled);
            QueryService service;
            QSignalSpy probe(&service,&QueryService::connectionTestCompleted);
            QVERIFY(service.testConnection(profile,"rocketmq-owned"));
            QVERIFY(probe.wait(10000));
            const auto outcome = probe.first().at(1).value<QueryOutcome>();
            QVERIFY2(outcome.result.error.isEmpty(),qPrintable(outcome.result.error));
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void kafkaOwnedFixture() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_KAFKA_PORT");
        if (!port || !availableDrivers().contains(DatabaseKind::Kafka)) QSKIP("需要 Kafka C SDK 和自建 Broker");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Kafka;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.tls = false;
        profile.advanced.readTimeout = 5;
        QueryService service;
        QSignalSpy probe(&service,&QueryService::connectionTestCompleted);
        QVERIFY(service.testConnection(profile,"owned-fixture"));
        QVERIFY(probe.wait(10000));
        const auto outcome = probe.first().at(1).value<QueryOutcome>();
        QVERIFY2(outcome.result.error.isEmpty(),qPrintable(outcome.result.error));
        const auto token = cancellation();
        try {
            const auto db = connectDatabase(profile);
            const auto root = loadCatalog(*db,profile,{},token);
            QCOMPARE(root.nodes.size(),3);
            const auto brokers = db->execute(previewSql(profile,root.nodes[0]),{},token);
            QVERIFY2(brokers.error.isEmpty(),qPrintable(brokers.error));
            QCOMPARE(brokers.rows.size(),1);
            const auto topics = loadCatalog(*db,profile,root.nodes[1],token);
            QVERIFY2(topics.error.isEmpty(),qPrintable(topics.error));
            const auto topic = std::find_if(topics.nodes.cbegin(), topics.nodes.cend(),
                [](const auto &node) { return node.name=="navidog-fixture"; });
            QVERIFY(topic != topics.nodes.cend());
            const auto partitions = loadCatalog(*db,profile,*topic,token);
            QVERIFY2(partitions.error.isEmpty(),qPrintable(partitions.error));
            QCOMPARE(partitions.nodes.size(),1);
            QCOMPARE(partitions.nodes[0].name,QString("0"));
            const auto groups = loadCatalog(*db,profile,root.nodes[2],token);
            QVERIFY2(groups.error.isEmpty(),qPrintable(groups.error));
            const auto group = std::find_if(groups.nodes.cbegin(), groups.nodes.cend(),
                [](const auto &node) { return node.name=="navidog-fixture-group"; });
            QVERIFY(group != groups.nodes.cend());
            const auto lag = db->execute(previewSql(profile,*group),{},token);
            QVERIFY2(lag.error.isEmpty(),qPrintable(lag.error));
            QCOMPARE(lag.rows.size(),1);
            QCOMPARE(lag.rows[0][2].toLongLong(),1);
            QCOMPARE(lag.rows[0][3].toLongLong(),3);
            QCOMPARE(lag.rows[0][4].toLongLong(),2);
            const auto preview = db->execute(R"({"operation":"preview","topic":"navidog-fixture","partition":0,"offset":"0"})",{2},token);
            QVERIFY2(preview.error.isEmpty(),qPrintable(preview.error));
            QCOMPARE(preview.rows.size(),2);
            QCOMPARE(preview.rows[0][1].toLongLong(),0);
            QCOMPARE(preview.rows[0][4].toByteArray(),QByteArray("owned-first"));
            QCOMPARE(preview.rows[1][4].toByteArray(),QByteArray("owned-second"));
            QVERIFY(preview.truncated);
            const auto after = db->execute(previewSql(profile,*group),{},token);
            QVERIFY2(after.error.isEmpty(),qPrintable(after.error));
            QCOMPARE(after.rows,lag.rows);
            const auto updatedGroups = loadCatalog(*db,profile,root.nodes[2],token);
            QVERIFY2(updatedGroups.error.isEmpty(),qPrintable(updatedGroups.error));
            QCOMPARE(updatedGroups.nodes.size(),groups.nodes.size());
            QVERIFY(!db->execute(R"({"operation":"preview","topic":"navidog-fixture","partition":0,"offset":"999999"})",{},token).error.isEmpty());
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void etcdOwnedFixtures() {
        const auto v3Port = qEnvironmentVariableIntValue("NAVIDOG_TEST_ETCD_PORT");
        const auto v2Port = qEnvironmentVariableIntValue("NAVIDOG_TEST_ETCD_V2_PORT");
        if (!v3Port || !v2Port) QSKIP("需要独立 etcd 3.x 和 2.x 测试实例");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Etcd;
        profile.host = "127.0.0.1";
        profile.port = v3Port;
        profile.tls = true;
        profile.ssl.caFile = qEnvironmentVariable("NAVIDOG_TEST_ETCD_CA");
        profile.user = "navidog";
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_ETCD_PASSWORD");
        profile.database = "/navidog/";
        const auto token = cancellation();
        const auto db = connectDatabase(profile);
        QVERIFY(db->serverVersion().startsWith("3.6."));
        const auto all = db->execute(R"({"operation":"prefix"})", {}, token);
        QVERIFY2(all.error.isEmpty(), qPrintable(all.error));
        QCOMPARE(all.rows.size(), 3);
        const auto binary = std::find_if(all.rows.cbegin(), all.rows.cend(),
            [](const auto &row) { return row.value(0).toByteArray().endsWith(char(255)); });
        QVERIFY(binary != all.rows.cend());
        QCOMPARE(binary->value(1).toByteArray(), QByteArray::fromHex("00ff41"));
        const auto limited = db->execute(R"({"operation":"prefix"})", {1}, token);
        QCOMPARE(limited.rows.size(), 1);
        QVERIFY(limited.truncated);
        const auto earlier = db->execute(R"({"operation":"get","key":"/navidog/alpha","revision":"2"})", {}, token);
        QVERIFY2(earlier.error.isEmpty(), qPrintable(earlier.error));
        QCOMPARE(earlier.rows.value(0).value(1).toString(), QString("before"));
        const auto root = loadCatalog(*db, profile, {}, token);
        QVERIFY2(root.error.isEmpty(), qPrintable(root.error));
        const auto keys = loadCatalog(*db,profile,root.nodes.value(1),token);
        QVERIFY2(keys.error.isEmpty(),qPrintable(keys.error));
        QCOMPARE(keys.nodes.size(), 3);
        const auto binaryNode = std::find_if(keys.nodes.cbegin(),keys.nodes.cend(),[](const auto &node) { return !node.key.isEmpty(); });
        QVERIFY(binaryNode != keys.nodes.cend());
        const auto loaded = db->execute(previewSql(profile,*binaryNode),{},token);
        QVERIFY2(loaded.error.isEmpty(),qPrintable(loaded.error));
        QCOMPARE(loaded.rows.value(0).value(1).toByteArray(),QByteArray::fromHex("00ff41"));
        QVERIFY(!db->execute(R"({"operation":"prefix","prefix":"/private/"})",{},token).error.isEmpty());
        auto untrusted = profile;
        untrusted.ssl.caFile.clear();
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,connectDatabase(untrusted));
        auto rejected = profile;
        rejected.password = "wrong-" + QUuid::createUuid().toString(QUuid::Id128);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,connectDatabase(rejected));

        const auto watched = db->execute(R"({"operation":"watch","prefix":"/navidog/","revision":"2"})",{2},token);
        QVERIFY2(watched.error.isEmpty(),qPrintable(watched.error));
        QCOMPARE(watched.rows.size(),2);
        QCOMPARE(watched.rows.value(0).value(0).toString(),QString("PUT"));
        QVERIFY(watched.truncated);
        const auto shouldStop = cancellation();
        auto cancelWatch = std::async(std::launch::async,[shouldStop] {
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            shouldStop->store(true);
        });
        const auto stopped = db->execute(R"({"operation":"watch","prefix":"/navidog/"})",{},shouldStop);
        cancelWatch.get();
        QVERIFY(stopped.cancelled);
        QVERIFY(stopped.error.isEmpty());

        profile.driver = DatabaseKind::EtcdV2;
        profile.port = v2Port;
        profile.database.clear();
        profile.user.clear();
        profile.password.clear();
        profile.tls = false;
        const auto old = connectDatabase(profile);
        QVERIFY(old->serverVersion().startsWith("2.3."));
        const auto oldRoot = loadCatalog(*old,profile,{},token);
        const auto directories = loadCatalog(*old,profile,oldRoot.nodes.value(1),token);
        QVERIFY2(directories.error.isEmpty(),qPrintable(directories.error));
        const auto folder = std::find_if(directories.nodes.cbegin(),directories.nodes.cend(),[](const auto &node) {
            return node.kind == "etcdDirectory" && node.name == "/navidog";
        });
        QVERIFY(folder != directories.nodes.cend());
        const auto leaves = loadCatalog(*old,profile,*folder,token);
        QCOMPARE(leaves.nodes.size(),1);
        const auto row = old->execute(previewSql(profile,leaves.nodes.first()),{},token);
        QVERIFY2(row.error.isEmpty(),qPrintable(row.error));
        QCOMPARE(row.rows.value(0).value(1).toString(),QString("owned"));
        const auto stopV2 = cancellation();
        auto cancelV2 = std::async(std::launch::async,[stopV2] {
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            stopV2->store(true);
        });
        const auto stoppedV2 = old->execute(R"({"operation":"watch","prefix":"/navidog/"})",{},stopV2);
        cancelV2.get();
        QVERIFY(stoppedV2.cancelled);
        QVERIFY(stoppedV2.error.isEmpty());
    }

    void rabbitMqManagementFixture() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_RABBITMQ_PORT");
        const auto tlsPort = qEnvironmentVariableIntValue("NAVIDOG_TEST_RABBITMQ_TLS_PORT");
        if (!port || !tlsPort) QSKIP("需要独立 RabbitMQ Management HTTP/HTTPS 测试实例");
        ConnectionProfile profile;
        profile.id = "owned-rabbitmq";
        profile.driver = DatabaseKind::RabbitMq;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = "navidog_monitor";
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_RABBITMQ_PASSWORD");
        QVERIFY(!profile.password.isEmpty());
        profile.tls = false;
        profile.advanced.connectTimeout = 5;
        auto db = connectDatabase(profile);
        QVERIFY(db->serverVersion().startsWith("4.2."));
        QCOMPARE(detectVersion(profile.driver, db->serverVersion()), DatabaseVersion::RabbitMq4);
        const auto token = cancellation();
        QCOMPARE(db->transactionState(), TransactionState::Unavailable);
        const auto root = loadCatalog(*db, profile, {}, token);
        QCOMPARE(root.nodes.size(), 2);
        const auto overview = db->execute(previewSql(profile, root.nodes.at(0)), {}, token);
        QVERIFY2(overview.error.isEmpty(), qPrintable(overview.error));
        QCOMPARE(overview.rows.value(0).value(0).toString(), db->serverVersion());
        const auto vhosts = loadCatalog(*db, profile, root.nodes.at(1), token);
        QVERIFY2(vhosts.error.isEmpty(), qPrintable(vhosts.error));
        const auto vhost = std::find_if(vhosts.nodes.cbegin(), vhosts.nodes.cend(), [](const auto &node) {
            return node.name == "team/数据";
        });
        QVERIFY(vhost != vhosts.nodes.cend());
        const auto folders = loadCatalog(*db, profile, *vhost, token);
        QCOMPARE(folders.nodes.size(), 4);
        QVERIFY(nodeActions(vhost->kind, true, profile.driver).contains(NodeAction::Preview));
        const auto consumers=db->execute(previewSql(profile,folders.nodes.at(3)),{},token);
        QVERIFY2(consumers.error.isEmpty(),qPrintable(consumers.error));
        QCOMPARE(consumers.columns.value(0),"消费者标签");
        QVERIFY(!nodeActions(vhost->kind, true, profile.driver).contains(NodeAction::ServerAccounts));
        const auto firstPage = db->execute(previewSql(profile, folders.nodes.at(0)), {2}, token);
        QVERIFY2(firstPage.error.isEmpty(), qPrintable(firstPage.error));
        QCOMPARE(firstPage.rows.size(), 2);
        QVERIFY(firstPage.truncated);

        const auto queues = loadCatalog(*db, profile, folders.nodes.at(0), token);
        QVERIFY2(queues.error.isEmpty(), qPrintable(queues.error));
        QCOMPARE(queues.nodes.size(), 106);
        const auto queue = std::find_if(queues.nodes.cbegin(), queues.nodes.cend(), [](const auto &node) {
            return node.name == "消息/a%2F";
        });
        QVERIFY(queue != queues.nodes.cend());
        const auto detail = db->execute(previewSql(profile, *queue), {}, token);
        QVERIFY2(detail.error.isEmpty(), qPrintable(detail.error));
        QCOMPARE(detail.rows.value(0).value(0).toString(), queue->name);
        QCOMPARE(detail.rows.value(0).value(3).toInt(), 1);

        const auto exchanges = loadCatalog(*db, profile, folders.nodes.at(1), token);
        QVERIFY2(exchanges.error.isEmpty(), qPrintable(exchanges.error));
        const auto exchange = std::find_if(exchanges.nodes.cbegin(), exchanges.nodes.cend(),
            [](const auto &node) { return node.name == "navidog.events"; });
        QVERIFY(exchange != exchanges.nodes.cend());
        const auto bindings = db->execute(previewSql(profile, folders.nodes.at(2)), {}, token);
        QVERIFY2(bindings.error.isEmpty(), qPrintable(bindings.error));
        QVERIFY(std::any_of(bindings.rows.cbegin(), bindings.rows.cend(), [](const auto &row) {
            return row.value(0).toString() == "navidog.events" && row.value(1).toString() == "消息/a%2F";
        }));
        QVERIFY(!db->execute(R"({"resource":"queues","vhost":"/","method":"POST"})", {}, token).error.isEmpty());
        QVERIFY(!db->execute(R"({"resource":"rebalance"})", {}, token).error.isEmpty());

        auto invalid = profile;
        invalid.password = QUuid::createUuid().toString(QUuid::Id128);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, connectDatabase(invalid));
        auto secure = profile;
        secure.port = tlsPort;
        secure.tls = true;
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, connectDatabase(secure));
        secure.ssl.caFile = qEnvironmentVariable("NAVIDOG_TEST_RABBITMQ_CA");
        QVERIFY(!secure.ssl.caFile.isEmpty());
        auto secured = connectDatabase(secure);
        QCOMPARE(secured->serverVersion(), db->serverVersion());
        secure.ssl.serverName = "unexpected.example";
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, connectDatabase(secure));

        QueryService service;
        QSignalSpy connected(&service, &QueryService::connectionTestCompleted);
        QVERIFY(service.testConnection(profile, "rabbit-probe"));
        QTRY_COMPARE_WITH_TIMEOUT(connected.size(), 1, 6000);
        const auto tested = qvariant_cast<QueryOutcome>(connected.first().last());
        QVERIFY2(tested.result.error.isEmpty(), qPrintable(tested.result.error));
        QSignalSpy completed(&service, &QueryService::completed);
        QVERIFY(service.run(profile, previewSql(profile, *queue)));
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 1, 6000);
        const auto queried = qvariant_cast<QueryOutcome>(completed.first().first());
        QVERIFY2(queried.result.error.isEmpty(), qPrintable(queried.result.error));
        QCOMPARE(queried.result.rows.value(0).value(3).toInt(), 1);
    }

    void rabbitMqCancelsSlowRequests() {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        connect(&server, &QTcpServer::newConnection, &server, [&] {
            auto *client = server.nextPendingConnection();
            connect(client, &QTcpSocket::readyRead, client, [client] {
                if (!client->canReadLine()) return;
                const auto line = client->readLine();
                if (!line.startsWith("GET /api/overview ")) return;
                const QByteArray body = R"({"rabbitmq_version":"4.2.0"})";
                client->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: " +
                              QByteArray::number(body.size()) + "\r\n\r\n" + body);
                client->disconnectFromHost();
            });
            connect(client, &QTcpSocket::disconnected, client, &QObject::deleteLater);
        });
        ConnectionProfile profile;
        profile.driver = DatabaseKind::RabbitMq;
        profile.host = "127.0.0.1";
        profile.port = server.serverPort();
        profile.user = "fixture";
        profile.tls = false;
        auto db = connectDatabase(profile);
        const auto stop = cancellation();
        auto interrupt = std::async(std::launch::async, [stop] {
            std::this_thread::sleep_for(std::chrono::milliseconds(110));
            stop->store(true);
        });
        const auto stopped = db->execute(R"({"resource":"queues","vhost":"/"})", {}, stop);
        interrupt.get();
        QVERIFY(stopped.cancelled);
        QVERIFY(stopped.error.isEmpty());
        const auto again = db->execute(R"({"resource":"overview"})", {}, cancellation());
        QVERIFY2(again.error.isEmpty(), qPrintable(again.error));
    }

private:
    static void verifySchemaLifecycle(Database& db, const ConnectionProfile& profile, const Cancellation& token) {
        const auto engine = profile.driver;
        NamespaceDraft draft;
        draft.kind = NamespaceKind::Schema;
        draft.name = "NDG_SCHEMA_" + QUuid::createUuid().toString(QUuid::Id128).left(10).toUpper();
        draft.owner = profile.user.toUpper();
        const auto quoted = quoteIdentifier(draft.name, engine);
        const auto table = quoted + ".NDG_ITEM";
        const auto cleanup = qScopeGuard([&] {
            try { db.execute("DROP TABLE " + table, {}, token); } catch (const std::exception&) {}
            dropNamespace(profile, draft.kind, draft.name, token);
        });
        const auto options = loadNamespaceOptions(profile, draft.kind, token);
        QVERIFY2(options.error.isEmpty(), qPrintable(options.error));
        QVERIFY(options.owners.contains(draft.owner));
        QVERIFY(nodeActions("connection", true, engine).contains(NodeAction::NewSchema));
        const auto systemName = engine == DatabaseKind::H2 ? "PUBLIC" : engine == DatabaseKind::Db2 ? "SYSIBM" : "SYSDBA";
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, dropNamespaceSql(profile, draft.kind, systemName));
        const auto created = createNamespace(profile, draft, token);
        QVERIFY2(created.applied, qPrintable(created.error));
        const auto loaded = loadCatalog(db, profile, {}, token);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        const auto schema = std::find_if(loaded.nodes.cbegin(), loaded.nodes.cend(), [&](const auto& node) {
            return node.kind == "schema" && node.schema == draft.name;
        });
        QVERIFY(schema != loaded.nodes.cend());
        QVERIFY(nodeActions(*schema, true, engine).contains(NodeAction::DropNamespace));
        auto protectedNode = *schema;
        protectedNode.schema = systemName;
        QVERIFY(!nodeActions(protectedNode, true, engine).contains(NodeAction::DropNamespace));
        const auto details = readCatalogObjectDetails(db, profile, *schema, token);
        QVERIFY2(details.error.isEmpty(), qPrintable(details.error));
        QVERIFY(std::any_of(details.properties.cbegin(), details.properties.cend(), [&](const auto& entry) {
            return entry.second.trimmed() == draft.owner;
        }));
        const auto dependency = db.execute("CREATE TABLE " + table + " (id INTEGER)", {}, token);
        QVERIFY2(dependency.error.isEmpty(), qPrintable(dependency.error));
        const auto guarded = dropNamespace(profile, draft.kind, draft.name, token);
        QVERIFY(!guarded.applied);
        QVERIFY(!guarded.error.isEmpty());
        const bool cascade = engine != DatabaseKind::Db2;
        if (!cascade) {
            QVERIFY_THROWS_EXCEPTION(std::runtime_error, dropNamespaceSql(profile, draft.kind, draft.name, true));
            const auto dropped = db.execute("DROP TABLE " + table, {}, token);
            QVERIFY2(dropped.error.isEmpty(), qPrintable(dropped.error));
        }
        const auto removed = dropNamespace(profile, draft.kind, draft.name, token, cascade);
        QVERIFY2(removed.applied, qPrintable(removed.error));
        const auto after = loadCatalog(db, profile, {}, token);
        QVERIFY2(after.error.isEmpty(), qPrintable(after.error));
        QVERIFY(std::none_of(after.nodes.cbegin(), after.nodes.cend(), [&](const auto& node) {
            return node.kind == "schema" && node.schema == draft.name;
        }));
    }

private slots:
    void ownedJdbcTableGridEditing() {
        const auto kind = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_KIND");
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_JDBC_GRID_PORT");
        const auto jar = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_JAR");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_JDBC_GRID_OWNED") != 1 ||
            !port || jar.isEmpty() || (kind != "db2" && kind != "dameng" && kind != "opengauss"))
            QSKIP("需要独立的达梦、Db2 或 openGauss 测试实例及官方 JDBC 驱动");
        ConnectionProfile profile;
        const bool openGauss = kind == "opengauss";
        profile.driver = openGauss ? DatabaseKind::OpenGauss
            : kind == "db2" ? DatabaseKind::Db2 : DatabaseKind::Dameng;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_DATABASE");
        profile.user = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_USER");
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_JDBC_GRID_PASSWORD");
        profile.jdbcDriverJar = jar;
        profile.tls = false;
        const auto db = connectDatabase(profile);
        const auto token = cancellation();
        if (!openGauss) verifySchemaLifecycle(*db, profile, token);
        const auto suffix = QUuid::createUuid().toString(QUuid::Id128).left(10);
        const auto name = openGauss ? "ndg_grid_" + suffix : "NDG_GRID_" + suffix.toUpper();
        const auto view = name + (openGauss ? "_v" : "_V");
        const auto ddl = [&](const QString& sql) { return db->execute(sql, {}, token); };
        const auto cleanup = qScopeGuard([&] {
            try {
                ddl("DROP VIEW " + view);
                ddl("DROP TABLE " + name);
            } catch (...) {}
        });
        for (const auto& sql : QStringList{
                 "CREATE TABLE " + name + " (ID INT NOT NULL PRIMARY KEY, LABEL VARCHAR(80) NOT NULL UNIQUE, BIN " +
                    (openGauss ? "BYTEA)" : "BLOB)"),
                 "INSERT INTO " + name + " (ID,LABEL) VALUES (1,'first')",
                 "INSERT INTO " + name + " (ID,LABEL) VALUES (2,'second')",
                 "INSERT INTO " + name + " (ID,LABEL) VALUES (3,'third')",
                 "CREATE VIEW " + view + " AS SELECT ID,LABEL FROM " + name}) {
            const auto result = ddl(sql);
            QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        }
        DataPageReader reader;
        DataPageRequest request;
        request.node.kind = "table";
        request.node.object = request.node.name = name;
        if (kind == "db2") {
            const auto source = queryDataSource(*db, profile, "SELECT * FROM " + name.toLower() + " WHERE id=1", token);
            QVERIFY(source);
            QCOMPARE(source->schema, profile.user.toUpper());
            QCOMPARE(source->object, name);
            QCOMPARE(source->filter, QString("id=1"));
            QVERIFY(!queryDataSource(*db, profile, "SELECT * FROM " + view, token));
        }
        if (openGauss) {
            request.node.database = profile.database;
            request.node.schema = "public";
            const auto source = queryDataSource(*db, profile, "SELECT * FROM public." + name, token);
            QVERIFY(source);
            QCOMPARE(source->object, name);
            QCOMPARE(source->schema, QString("public"));
        }
        request.pageSize = 2;
        const auto first = reader.read(profile, request, token);
        QVERIFY2(first.error.isEmpty(), qPrintable(first.error));
        QVERIFY2(first.editable, qPrintable(first.readOnlyReason));
        QVERIFY(first.hasMore);
        QCOMPARE(first.result.rows[0][0].toInt(), 1);
        QCOMPARE(first.result.rows[1][0].toInt(), 2);
        request.offset = 2;
        request.afterKey = {first.result.rows[1][0]};
        const auto cursor = reader.read(profile, request, token);
        QVERIFY2(cursor.error.isEmpty(), qPrintable(cursor.error));
        QCOMPARE(cursor.result.rows.size(), 1);
        QCOMPARE(cursor.result.rows[0][0].toInt(), 3);
        QVERIFY(cursor.keyset);
        request.afterKey.clear();
        const auto offset = reader.read(profile, request, token);
        QVERIFY2(offset.error.isEmpty(), qPrintable(offset.error));
        QCOMPARE(offset.result.rows, cursor.result.rows);
        request.offset = 0;
        request.filterColumn = 1;
        request.filter = DataFilter::Contains;
        request.filterValue = "ec";
        const auto filtered = reader.read(profile, request, token);
        QVERIFY2(filtered.error.isEmpty(), qPrintable(filtered.error));
        QCOMPARE(filtered.result.rows, QVector<QVector<QVariant>>{first.result.rows[1]});
        request.filter = DataFilter::None;

        DataRowChange edit, erase, insert;
        edit.state = DataRowState::Modified;
        edit.values = edit.original = first.result.rows[0];
        edit.values[1] = QString("更改");
        edit.values[2] = QByteArray::fromHex("00FFAA");
        edit.touched = {1, 2};
        erase.state = DataRowState::Deleted;
        erase.values = erase.original = first.result.rows[1];
        insert.state = DataRowState::Inserted;
        insert.values = {4, QString("inserted"), {}};
        insert.touched = {0, 1};
        const auto saved = commitDataChanges(profile, first.schema, {edit, erase, insert}, token);
        QVERIFY2(saved.error.isEmpty(), qPrintable(saved.error));
        QCOMPARE(saved.inserted, 1);
        QCOMPARE(saved.updated, 1);
        QCOMPARE(saved.deleted, 1);
        const auto actual = ddl("SELECT ID,LABEL,BIN FROM " + name + " ORDER BY ID");
        QVERIFY2(actual.error.isEmpty(), qPrintable(actual.error));
        QCOMPARE(actual.rows.size(), 3);
        QCOMPARE(actual.rows[0][1].toString(), QString("更改"));
        QCOMPARE(actual.rows[0][2].toByteArray(), QByteArray::fromHex("00FFAA"));
        QCOMPARE(actual.rows[1][0].toInt(), 3);
        QCOMPARE(actual.rows[2][0].toInt(), 4);

        const auto stale = commitDataChanges(profile, first.schema, {edit}, token);
        QVERIFY(stale.rolledBack);
        QVERIFY2(stale.error.contains("其他会话"), qPrintable(stale.error));
        edit.values = edit.original = actual.rows[0];
        edit.values[1] = QString("待回滚");
        edit.touched = {1};
        const auto failed = commitDataChanges(profile, first.schema, {edit, insert}, token);
        QVERIFY(failed.rolledBack);
        QVERIFY(!failed.error.isEmpty());
        QCOMPARE(ddl("SELECT LABEL FROM " + name + " WHERE ID=1").rows.value(0).value(0).toString(), QString("更改"));
        request.node.kind = "view";
        request.node.name = request.node.object = view;
        const auto projection = reader.read(profile, request, token);
        QVERIFY2(projection.error.isEmpty(), qPrintable(projection.error));
        QVERIFY(!projection.editable);
    }

    void h2FileTableGridEditing() {
        const auto jar = qEnvironmentVariable("NAVIDOG_JDBC_TEST_H2_JAR");
        const auto java = QStandardPaths::findExecutable("java");
        if (jar.isEmpty() || java.isEmpty())
            QSKIP("需要官方 H2 JAR 和 Java，用于临时 H2 文件库");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto base = directory.filePath("owned_grid");
        QProcess initializer;
        initializer.start(java, {"-cp", jar, "org.h2.tools.Shell", "-url", "jdbc:h2:file:" + base,
            "-user", "sa", "-sql",
            "CREATE SCHEMA OWNED; CREATE TABLE OWNED.ITEMS(id BIGINT GENERATED BY DEFAULT AS IDENTITY PRIMARY KEY, "
            "note VARCHAR(80) DEFAULT 'default note' UNIQUE, payload VARBINARY(1024)); "
            "INSERT INTO OWNED.ITEMS (note,payload) VALUES ('first', X'00FF'), ('two', NULL), (NULL, NULL); "
            "CREATE VIEW OWNED.ITEM_VIEW AS SELECT ID,NOTE FROM OWNED.ITEMS;"});
        QVERIFY(initializer.waitForFinished(15000));
        QCOMPARE(initializer.exitCode(), 0);
        const auto startup = initializer.readAllStandardOutput() + initializer.readAllStandardError();
        QVERIFY2(!startup.contains("Error:"), startup.constData());

        ConnectionProfile profile;
        profile.driver = DatabaseKind::H2;
        profile.h2File = true;
        profile.database = base + ".mv.db";
        profile.jdbcDriverJar = jar;
        profile.user = "sa";
        profile.tls = false;
        auto db = connectDatabase(profile);
        const auto token = cancellation();
        verifySchemaLifecycle(*db, profile, token);
        DataPageRequest request;
        request.node.kind = "table";
        request.node.name = request.node.object = "ITEMS";
        request.node.schema = "OWNED";
        const auto source = queryDataSource(*db, profile, "SELECT * FROM owned.items WHERE id=1", token);
        QVERIFY(source);
        QCOMPARE(source->database, profile.database);
        QCOMPARE(source->schema, QString("OWNED"));
        QCOMPARE(source->object, QString("ITEMS"));
        QVERIFY(!queryDataSource(*db, profile, "SELECT * FROM owned.item_view", token));
        const auto localTableCreated = db->execute("CREATE LOCAL TEMPORARY TABLE LOCAL_SOURCE_ITEMS (id INTEGER)", {}, token);
        QVERIFY2(localTableCreated.error.isEmpty(), qPrintable(localTableCreated.error));
        QVERIFY(!queryDataSource(*db, profile, "SELECT * FROM local_source_items", token));
        request.node.database = profile.database;
        request.pageSize = 2;
        request.sortColumn = 1;
        request.descending = true;
        DataPageReader reader;
        const auto first = reader.read(profile, request, token);
        QVERIFY2(first.error.isEmpty(), qPrintable(first.error));
        QVERIFY(first.editable);
        QVERIFY(first.hasMore);
        QCOMPARE(first.result.rows[0][0].toInt(), 2);
        QCOMPARE(first.result.rows[1][2].toByteArray(), QByteArray::fromHex("00FF"));
        QVERIFY(!first.schema.columns[0].protectedReason.isEmpty());
        request.afterKey = {first.result.rows[1][1], first.result.rows[1][0]};
        request.offset = 2;
        const auto last = reader.read(profile, request, token);
        QVERIFY2(last.error.isEmpty(), qPrintable(last.error));
        QVERIFY(last.keyset);
        QCOMPARE(last.result.rows.size(), 1);
        QCOMPARE(last.result.rows[0][0].toInt(), 3);
        request.afterKey.clear();
        const auto offset = reader.read(profile, request, token);
        QVERIFY2(offset.error.isEmpty(), qPrintable(offset.error));
        QCOMPARE(offset.result.rows, last.result.rows);
        request.offset = 0;
        request.filterColumn = 1;
        request.filter = DataFilter::Contains;
        request.filterValue = "first";
        const auto filtered = reader.read(profile, request, token);
        QVERIFY2(filtered.error.isEmpty(), qPrintable(filtered.error));
        QCOMPARE(filtered.result.rows, QVector<QVector<QVariant>>{first.result.rows[1]});
        request.filter = DataFilter::None;

        DataRowChange edit, remove, insert;
        edit.state = DataRowState::Modified;
        edit.original = edit.values = first.result.rows[1];
        edit.values[1] = QString("更新");
        edit.values[2] = QByteArray::fromHex("2345");
        edit.touched = {1, 2};
        remove.state = DataRowState::Deleted;
        remove.original = remove.values = first.result.rows[0];
        insert.state = DataRowState::Inserted;
        insert.values.resize(3);
        const auto commit = commitDataChanges(profile, first.schema, {edit, remove, insert}, token);
        QVERIFY2(commit.error.isEmpty(), qPrintable(commit.error));
        QCOMPARE(commit.inserted, 1);
        QCOMPARE(commit.updated, 1);
        QCOMPARE(commit.deleted, 1);
        const auto actual = db->execute("SELECT ID,NOTE,PAYLOAD FROM OWNED.ITEMS ORDER BY ID", {}, token);
        QVERIFY2(actual.error.isEmpty(), qPrintable(actual.error));
        QCOMPARE(actual.rows.size(), 3);
        QCOMPARE(actual.rows[0][1].toString(), QString("更新"));
        QCOMPARE(actual.rows[0][2].toByteArray(), QByteArray::fromHex("2345"));
        QCOMPARE(actual.rows[1][0].toInt(), 3);
        QCOMPARE(actual.rows[2][1].toString(), QString("default note"));

        const auto stale = commitDataChanges(profile, first.schema, {edit}, token);
        QVERIFY(stale.rolledBack);
        QVERIFY2(stale.error.contains("其他会话"), qPrintable(stale.error));
        const auto duplicate = commitDataChanges(profile, first.schema, {insert}, token);
        QVERIFY(duplicate.rolledBack);
        QVERIFY(!duplicate.error.isEmpty());
        const auto created = db->execute("CREATE GLOBAL TEMPORARY TABLE OWNED.TEMP_ITEMS(id INT PRIMARY KEY)", {}, token);
        QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
        request.node.name = request.node.object = "TEMP_ITEMS";
        request.sortColumn = -1;
        const auto temporary = reader.read(profile, request, token);
        QVERIFY2(temporary.error.isEmpty(), qPrintable(temporary.error));
        QVERIFY(!temporary.editable);
        request.node.kind = "view";
        request.node.name = request.node.object = "ITEM_VIEW";
        const auto view = reader.read(profile, request, token);
        QVERIFY2(view.error.isEmpty(), qPrintable(view.error));
        QVERIFY(!view.editable);
    }

    void ownedFirebirdSchemaExport() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_FIREBIRD_PORT");
        const auto password = qEnvironmentVariable("NAVIDOG_TEST_FIREBIRD_PASSWORD");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_FIREBIRD_EDIT_OWNED") != 1 ||
            !port || password.isEmpty() || !availableDrivers().contains(DatabaseKind::Firebird))
            QSKIP("需要专用的 Firebird 测试实例");
        const QDir runtime(QCoreApplication::applicationDirPath() + "/firebird");
        const auto isql = runtime.filePath("bin/isql");
        if (!QFileInfo(isql).isExecutable()) QSKIP("需要同一 SDK 提供的 Firebird isql");
        ConnectionProfile source;
        source.driver = DatabaseKind::Firebird;
        source.host = "127.0.0.1";
        source.port = port;
        source.tls = false;
        source.user = qEnvironmentVariable("NAVIDOG_TEST_FIREBIRD_USER");
        source.password = password;
        source.database = qEnvironmentVariable("NAVIDOG_TEST_FIREBIRD_DATABASE");
        const auto db = connectDatabase(source);
        const auto token = cancellation();
        const auto run = [&](Database& database, const QString& statement) {
            const auto result = database.executeDefinition(statement, {}, token);
            if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
            return result;
        };
        run(*db, "CREATE TABLE NDG_EXPORT_PARENT (ID INTEGER NOT NULL PRIMARY KEY, LABEL VARCHAR(40))");
        run(*db, "CREATE TABLE NDG_EXPORT_CHILD (ID INTEGER PRIMARY KEY, PID INTEGER REFERENCES NDG_EXPORT_PARENT(ID))");
        run(*db, "CREATE INDEX NDG_EXPORT_IX ON NDG_EXPORT_PARENT(LABEL)");
        run(*db, "CREATE VIEW NDG_EXPORT_VIEW AS SELECT ID,LABEL FROM NDG_EXPORT_PARENT");
        run(*db, "CREATE PROCEDURE NDG_EXPORT_PLUS (I INTEGER) RETURNS (J INTEGER) AS BEGIN J=I+1; SUSPEND; END");
        run(*db, "COMMENT ON TABLE NDG_EXPORT_PARENT IS 'export''s comment'");
        run(*db, "INSERT INTO NDG_EXPORT_PARENT VALUES (41, 'source row must be absent')");

        const auto firebird = [&](const QStringList& args, const QByteArray& input) {
            QProcess process;
            auto env = QProcessEnvironment::systemEnvironment();
            env.insert("ISC_USER", source.user);
            env.insert("ISC_PASSWORD", source.password);
            env.insert("FIREBIRD", runtime.absolutePath());
            env.insert("FIREBIRD_MSG", runtime.absolutePath());
            process.setProcessEnvironment(env);
            process.start(isql, QStringList{"-b", "-ch", "UTF8"} + args);
            if (!process.waitForStarted(5000)) throw std::runtime_error("Unable to start the fixture isql");
            if (!input.isEmpty()) process.write(input);
            process.closeWriteChannel();
            if (!process.waitForFinished(30000)) {
                process.kill();
                process.waitForFinished(3000);
                throw std::runtime_error("Fixture isql timed out");
            }
            if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
                auto output = QString::fromUtf8(process.readAllStandardError() + process.readAllStandardOutput());
                output.replace(password, "[redacted]");
                throw std::runtime_error(output.toStdString());
            }
        };
        const CatalogNode scope{"database", source.database, source.database};
        QVERIFY(nodeActions(scope, true, source.driver).contains(NodeAction::DumpDatabaseSql));
        QTemporaryDir files;
        QVERIFY(files.isValid());
        const auto output = files.filePath("firebird-structure.sql");
        const auto error = exportFirebirdSchemaSql(source, scope, output, {token, {}});
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QFile script(output);
        QVERIFY(script.open(QIODevice::ReadOnly));
        const auto content = script.readAll();
        QVERIFY(content.contains("NDG_EXPORT_VIEW"));
        QVERIFY(content.contains("SET TERM"));
        QVERIFY(!content.contains("CREATE DATABASE"));
        QVERIFY(!content.contains("source row must be absent"));
        QVERIFY(!content.contains(password.toUtf8()));
        QVERIFY(!exportFirebirdSchemaSql(source, scope, output, {token, {}}).isEmpty());
        const auto cancelled = cancellation();
        cancelled->store(true);
        const auto unused = files.filePath("unused.sql");
        QVERIFY(!exportFirebirdSchemaSql(source, scope, unused, {cancelled, {}}).isEmpty());
        QVERIFY(!QFileInfo::exists(unused));

        auto target = source;
        target.database = QFileInfo(source.database).path() + "/restore_" +
                          QUuid::createUuid().toString(QUuid::Id128).left(12) + ".fdb";
        const auto address = "inet://127.0.0.1:" + QString::number(port) + '/' + target.database;
        firebird({}, ("CREATE DATABASE '" + address + "' DEFAULT CHARACTER SET UTF8;\n").toUtf8());
        firebird({"-i", output, address}, {});
        const auto restored = connectDatabase(target);
        QCOMPARE(run(*restored, "SELECT COUNT(*) FROM NDG_EXPORT_VIEW").rows.front().front().toInt(), 0);
        QCOMPARE(run(*restored, "SELECT J FROM NDG_EXPORT_PLUS(41)").rows.front().front().toInt(), 42);
        run(*restored, "INSERT INTO NDG_EXPORT_PARENT VALUES(7,'restored')");
        run(*restored, "INSERT INTO NDG_EXPORT_CHILD VALUES(1,7)");
        QCOMPARE(run(*restored, "SELECT ID FROM NDG_EXPORT_VIEW").rows.front().front().toInt(), 7);
    }

    void ownedMariaDbTablespaceDirectory() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_MARIA_DIRECTORY_PORT");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_MARIA_DIRECTORY_OWNED") != 1 || !port)
            QSKIP("需要独立 MariaDB 表空间测试实例");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::MariaDB;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = "root";
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_MARIA_DIRECTORY_PASSWORD");
        profile.database = "ndg_storage";
        profile.tls = false;
        const auto cancel = cancellation();
        auto db = connectDatabase(profile);
        CatalogNode connection;
        connection.kind = "connection";
        const auto base = loadCatalog(*db, profile, connection, cancel);
        QVERIFY2(base.error.isEmpty(),qPrintable(base.error));
        const auto folder = std::find_if(base.nodes.cbegin(),base.nodes.cend(),
            [](const CatalogNode& node) { return node.kind=="tablespaces"; });
        QVERIFY(folder != base.nodes.cend());
        QVERIFY(!nodeActions(*folder,true,profile.driver).contains(NodeAction::NewTablespace));
        const auto spaces = loadCatalog(*db, profile, *folder, cancel);
        QVERIFY2(spaces.error.isEmpty(),qPrintable(spaces.error));
        const auto weird = std::find_if(spaces.nodes.cbegin(),spaces.nodes.cend(),
            [](const CatalogNode& node) { return node.name == "ndg_storage.weird name"; });
        QVERIFY(weird != spaces.nodes.cend());
        QCOMPARE(weird->database,QString("ndg_storage"));
        QVERIFY(weird->key.toUInt() > 0);
        QVERIFY(nodeActions(*weird,true,profile.driver).contains(NodeAction::ObjectProperties));
        QVERIFY(!nodeActions(*weird,true,profile.driver).contains(NodeAction::ManageTablespace));
        QVERIFY(tablespaceActions(profile,*weird).isEmpty());
        const auto details = readTablespaceDetails(*db,profile,*weird,cancel);
        QVERIFY2(details.error.isEmpty(),qPrintable(details.error));
        const auto value = [](const CatalogObjectDetails& details, const QString& label) {
            for (const auto& row : details.properties) if (row.first==label) return row.second;
            return QString{};
        };
        QCOMPARE(value(details,"名称"),QString("ndg_storage.weird name"));
        QVERIFY(value(details,"数据文件").endsWith("weird@0020name.ibd"));
        QVERIFY(value(details,"页大小（字节）").toUInt() > 0);
        auto stale = *weird;
        stale.key += "0";
        QVERIFY(!readTablespaceDetails(*db,profile,stale,cancel).error.isEmpty());

        CatalogNode relation;
        relation.kind = "table";
        relation.database = "ndg_storage";
        relation.object = relation.name = "weird name";
        QCOMPARE(readMariaDbTableTablespace(*db,relation,cancel),QString("ndg_storage.weird name"));
        const auto tableDetails = readCatalogObjectDetails(*db,profile,relation,cancel);
        QVERIFY2(tableDetails.error.isEmpty(),qPrintable(tableDetails.error));
        QCOMPARE(value(tableDetails,"表空间"),QString("ndg_storage.weird name"));

        const auto removed = db->execute("ALTER TABLE `ndg_storage`.`weird name` DISCARD TABLESPACE", {}, cancel);
        QVERIFY2(removed.error.isEmpty(),qPrintable(removed.error));
        QVERIFY(readMariaDbTableTablespace(*db,relation,cancel).isEmpty());
        QVERIFY(!readTablespaceDetails(*db,profile,*weird,cancel).error.isEmpty());
    }

    void ownedInnoDbTablespaceTransport() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_TRANSPORT_PORT");
        const auto kind = qEnvironmentVariable("NAVIDOG_TEST_TRANSPORT_KIND");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_TRANSPORT_OWNED") != 1 || !port ||
            (kind != "mysql" && kind != "mariadb"))
            QSKIP("需要独立 MySQL 或 MariaDB 文件导入测试实例");
        ConnectionProfile profile;
        profile.driver = kind == "mysql" ? DatabaseKind::MySQL : DatabaseKind::MariaDB;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = "root";
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_TRANSPORT_PASSWORD");
        profile.database = "ndg_target";
        profile.tls = false;
        const auto token = cancellation();
        CatalogNode table;
        table.kind = "table";
        table.database = "ndg_target";
        table.object = "orders";
        using Action = InnoDbTransportAction;
        QVERIFY(nodeActions(table, true, profile.driver).contains(NodeAction::InnoDbTablespaceTransport));
        QCOMPARE(innoDbTransportSql(profile, table, Action::Import),
                 QString("ALTER TABLE `ndg_target`.`orders` IMPORT TABLESPACE"));

        auto other = table;
        other.object = "weird name";
        const auto referenced = readInnoDbTransportState(profile, other, token);
        QVERIFY2(referenced.error.isEmpty(), qPrintable(referenced.error));
        QVERIFY2(referenced.unavailable.contains("外键"), qPrintable(referenced.unavailable));
        other.object = "partitioned_orders";
        const auto partitioned = readInnoDbTransportState(profile, other, token);
        QVERIFY2(partitioned.unavailable.contains("分区"), qPrintable(partitioned.error + partitioned.unavailable));
        other.database = "mysql";
        QVERIFY(!nodeActions(other, true, profile.driver).contains(NodeAction::InnoDbTablespaceTransport));
        QVERIFY(!readInnoDbTransportState(profile, other, token).error.isEmpty());

        auto connected = connectDatabase(profile);
        const auto sourceSql = "SELECT value FROM ndg_source.orders WHERE id=1";
        QCOMPARE(connected->execute(sourceSql, {4,4096,4096}, token).rows.value(0).value(0).toString(),
                 QString("transported row"));
        const auto before = readInnoDbTransportState(profile, table, token);
        QVERIFY2(before.discarded && !before.tableId.isEmpty(), qPrintable(before.error + before.unavailable));
        auto stale = before;
        stale.tableId += "0";
        QVERIFY(!applyInnoDbTransport(profile, table, Action::Import, stale, token).submitted);
        auto readOnly = profile;
        readOnly.readOnly = true;
        QVERIFY(!applyInnoDbTransport(readOnly, table, Action::Import, before, token).submitted);

        const auto imported = applyInnoDbTransport(profile, table, Action::Import, before, token);
        QVERIFY2(imported.applied, qPrintable(imported.error));
        QCOMPARE(connected->execute("SELECT id,value FROM ndg_target.orders", {4,4096,4096}, token).rows,
                 (QVector<QVector<QVariant>>{{QVariant(1), QVariant("transported row")}}));
        const auto online = readInnoDbTransportState(profile, table, token);
        QVERIFY2(!online.discarded && !online.file.isEmpty(), qPrintable(online.error + online.unavailable));
        QVERIFY(!applyInnoDbTransport(profile, table, Action::Import, online, token).submitted);
        const auto discarded = applyInnoDbTransport(profile, table, Action::Discard, online, token);
        QVERIFY2(discarded.applied, qPrintable(discarded.error));
        const auto after = readInnoDbTransportState(profile, table, token);
        QVERIFY2(after.discarded && after.tableId != online.tableId, qPrintable(after.error + after.unavailable));
        QCOMPARE(after.spaceId, online.spaceId);
        QVERIFY(!applyInnoDbTransport(profile, table, Action::Discard, online, token).submitted);
        QCOMPARE(connected->execute(sourceSql, {4,4096,4096}, token).rows.value(0).value(0).toString(),
                 QString("transported row"));
    }

    void nativeFileTableCsvTools_data() {
        QTest::addColumn<bool>("firebird");
        QTest::newRow("duckdb") << false;
        QTest::newRow("firebird") << true;
    }

    void nativeFileTableCsvTools() {
        QFETCH(bool, firebird);
        QTemporaryDir files;
        QVERIFY(files.isValid());
        ConnectionProfile profile;
        profile.driver = firebird ? DatabaseKind::Firebird : DatabaseKind::DuckDb;
        if (firebird) {
            const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_FIREBIRD_PORT");
            if (qEnvironmentVariableIntValue("NAVIDOG_TEST_FIREBIRD_EDIT_OWNED") != 1 || !port)
                QSKIP("需要独立 Firebird 导入导出测试实例");
            profile.host = "127.0.0.1";
            profile.port = port;
            profile.user = qEnvironmentVariable("NAVIDOG_TEST_FIREBIRD_USER");
            profile.password = qEnvironmentVariable("NAVIDOG_TEST_FIREBIRD_PASSWORD");
            profile.database = qEnvironmentVariable("NAVIDOG_TEST_FIREBIRD_DATABASE");
        } else {
#ifndef NAVIDOG_TEST_HAS_DUCKDB
            QSKIP("此构建未包含 DuckDB");
#else
            profile.database = files.filePath("owned_import.duckdb");
            duckdb_database fixture = nullptr;
            QCOMPARE(duckdb_open(profile.database.toUtf8().constData(), &fixture), DuckDBSuccess);
            duckdb_close(&fixture);
#endif
        }
        profile.tls = false;
        auto db = connectDatabase(profile);
        const auto cancel = cancellation();
        const auto run = [&](const QString& statement) {
            const auto result = db->execute(statement, {}, cancel);
            if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
            return result;
        };
        CatalogNode node;
        node.kind = "table";
        node.object = node.name = "csv_" + QUuid::createUuid().toString(QUuid::Id128).left(10);
        node.schema = firebird ? QString{} : QString("main");
        node.database = firebird ? profile.database : run("SELECT current_database()").rows.value(0).value(0).toString();
        auto copy = node;
        copy.object = copy.name = node.object + "_copy";
        const auto table = tableQualifiedName(profile, node);
        const auto destination = tableQualifiedName(profile, copy);
        const auto cleanup = qScopeGuard([&] {
            for (const auto& name : {table, destination}) {
                try { run("DROP TABLE " + name); } catch (const std::exception&) {}
            }
        });
        const QString binary = firebird ? "BLOB SUB_TYPE 0" : "BLOB";
        const QString contents = firebird ? "BLOB SUB_TYPE TEXT" : "VARCHAR";
        for (const auto& name : {table, destination})
            run("CREATE TABLE " + name + " (\"id\" INTEGER PRIMARY KEY, \"label\" VARCHAR(120), \"payload\" " +
                binary + ", \"note\" " + contents + ")");
        const auto menu = nodeActions(node, true, profile.driver);
        for (const auto action : {NodeAction::AlterTable, NodeAction::ObjectProperties, NodeAction::ImportTable,
                                  NodeAction::ExportTable, NodeAction::Dictionary})
            QVERIFY(menu.contains(action));
        const auto details = readCatalogObjectDetails(*db, profile, node, cancel);
        QVERIFY2(details.error.isEmpty(), qPrintable(details.error));
        QVERIFY(std::any_of(details.properties.cbegin(), details.properties.cend(),
            [](const auto& property) { return property.first == "字段数" && property.second == "4"; }));

        const auto writeFixture = [](const QString& path, const QByteArray& payload) {
            QFile out(path);
            return out.open(QIODevice::WriteOnly) && out.write(payload) == payload.size() && out.flush();
        };
        const auto input = files.filePath("source.csv");
        QByteArray csv = "\"id\",\"label\",\"payload\",\"note\"\r\n"
                         "1,\"hello,\"\"world\"\"\",\"base64:AP8=\",\"line 1\nline 2\"\r\n"
                         "2,\"\\N\",\\N,\\N\r\n";
        for (int i=3; i<=280; ++i)
            csv += QByteArray::number(i) + ",\"row\",\\N,\\N\r\n";
        QVERIFY(writeFixture(input,csv));

        TableTask task;
        task.node = node;
        task.action = TableAction::ImportCsv;
        task.path = input;
        auto imported = runTableTask(profile,task,cancel);
        QVERIFY2(imported.applied, qPrintable(imported.error));
        QCOMPARE(imported.rows,280);
        const auto first = run("SELECT \"label\",\"payload\",\"note\" FROM " + table + " WHERE \"id\"=1").rows.value(0);
        QCOMPARE(first.value(0).toString(),QString("hello,\"world\""));
        QCOMPARE(first.value(1).toByteArray(),QByteArray::fromHex("00ff"));
        QCOMPARE(first.value(2).toString(),QString("line 1\nline 2"));
        const auto second = run("SELECT \"label\",\"payload\",\"note\" FROM " + table + " WHERE \"id\"=2").rows.value(0);
        QCOMPARE(second.value(0).toString(),QString("\\N"));
        QVERIFY(second.value(1).isNull() && second.value(2).isNull());

        const auto duplicates = files.filePath("duplicates.csv");
        QVERIFY(writeFixture(duplicates,"\"id\"\n281\n1\n"));
        task.path = duplicates;
        const auto refused = runTableTask(profile,task,cancel);
        QVERIFY2(!refused.applied && refused.rolledBack, qPrintable(refused.error));
        QCOMPARE(run("SELECT count(*) FROM " + table).rows.value(0).value(0).toInt(),280);
        auto readOnly = profile;
        readOnly.readOnly = true;
        QVERIFY(!runTableTask(readOnly,task,cancel).applied);
        if (firebird) {
            auto temporary = node;
            temporary.object += "_tmp";
            const auto temporaryName = tableQualifiedName(profile, temporary);
            run("CREATE GLOBAL TEMPORARY TABLE " + temporaryName + " (\"id\" INTEGER) ON COMMIT PRESERVE ROWS");
            const auto remove = qScopeGuard([&] {
                try { run("DROP TABLE " + temporaryName); } catch (const std::exception&) {}
            });
            auto invalidScope = task;
            invalidScope.node = temporary;
            const auto blocked = runTableTask(profile,invalidScope,cancel);
            QVERIFY2(!blocked.applied && blocked.error.contains("普通持久表"), qPrintable(blocked.error));
        }

        task.action = TableAction::ExportCsv;
        if (!firebird) {
            for (const auto& reserved : {profile.database, profile.database + ".wal"}) {
                task.path = reserved;
                const auto overwrite = runTableTask(profile,task,cancel);
                QVERIFY2(!overwrite.applied && overwrite.error.contains("覆盖源数据库"), qPrintable(overwrite.error));
            }
        }
        task.path = files.filePath("exported.csv");
        const auto exported = runTableTask(profile,task,cancel);
        QVERIFY2(exported.applied, qPrintable(exported.error));
        QCOMPARE(exported.rows,280);
        auto exportedFile = QFile(task.path);
        QVERIFY(exportedFile.open(QIODevice::ReadOnly));
        const auto output = exportedFile.readAll();
        exportedFile.close();
        QVERIFY(output.startsWith("\"id\",\"label\",\"payload\",\"note\"\r\n"));
        QVERIFY(output.contains("\"base64:AP8=\""));
        task.action = TableAction::ImportCsv;
        task.node = copy;
        const auto roundTrip = runTableTask(profile,task,cancel);
        QVERIFY2(roundTrip.applied, qPrintable(roundTrip.error));
        QCOMPARE(run("SELECT count(*) FROM " + destination).rows.value(0).value(0).toInt(),280);
        QCOMPARE(run("SELECT \"payload\" FROM " + destination + " WHERE \"id\"=1").rows.value(0).value(0).toByteArray(),
                 QByteArray::fromHex("00ff"));

        task.node = node;
        task.action = TableAction::Dictionary;
        task.path = files.filePath("fields.md");
        const auto dictionary = runTableTask(profile,task,cancel);
        QVERIFY2(dictionary.applied, qPrintable(dictionary.error));
        QFile fields(task.path);
        QVERIFY(fields.open(QIODevice::ReadOnly));
        const auto markdown = fields.readAll();
        QVERIFY(markdown.contains("| id |"));
        QVERIFY(markdown.contains("| payload |"));
    }

    void ownedFirebirdDatabaseLifecycle() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_FIREBIRD_PORT");
        const auto database = qEnvironmentVariable("NAVIDOG_TEST_FIREBIRD_DATABASE");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_FIREBIRD_EDIT_OWNED") != 1 || !port || database.isEmpty())
            QSKIP("需要独立 Firebird 测试实例");
        ConnectionProfile source;
        source.driver = DatabaseKind::Firebird;
        source.host = "127.0.0.1";
        source.port = port;
        source.tls = false;
        source.user = qEnvironmentVariable("NAVIDOG_TEST_FIREBIRD_USER");
        source.password = qEnvironmentVariable("NAVIDOG_TEST_FIREBIRD_PASSWORD");
        source.database = database;
        const auto token = cancellation();
        const auto origin = connectDatabase(source);
        const auto fixture = QFileInfo(source.database).path() + "/navidog_new_" +
                             QUuid::createUuid().toString(QUuid::Id128).left(10) + ".fdb";
        NamespaceDraft draft;
        draft.name = fixture;
        draft.charset = "WIN1252";
        QVERIFY(nodeActions("connection",true,source.driver).contains(NodeAction::NewDatabase));
        QVERIFY(nodeActions(CatalogNode{"database",fixture,fixture},true,source.driver).contains(NodeAction::DropNamespace));
        QVERIFY(namespaceSql(source,draft).contains("DEFAULT CHARACTER SET WIN1252"));
        QVERIFY(!namespaceSql(source,draft).contains(source.password));
        auto result = createNamespace(source,draft,token);
        QVERIFY2(result.applied, qPrintable(result.error));
        auto target = source;
        target.database = fixture;
        const auto cleanup = qScopeGuard([&] {
            dropNamespace(target,NamespaceKind::Database,fixture,token);
        });
        auto db = connectDatabase(target);
        const auto run = [&](const QString& sql) {
            const auto execution = db->executeDefinition(sql,{},token);
            if (!execution.error.isEmpty()) throw std::runtime_error(execution.error.toStdString());
            return execution;
        };
        QCOMPARE(run("SELECT RDB$CHARACTER_SET_NAME FROM RDB$DATABASE").rows.front().front().toString().trimmed(),
                 QString("WIN1252"));
        run("CREATE TABLE PRESERVE_DATA (ID INT PRIMARY KEY)");
        run("INSERT INTO PRESERVE_DATA VALUES (19)");
        result = createNamespace(source,draft,token);
        QVERIFY2(!result.applied && !result.error.isEmpty(),qPrintable(result.error));
        QCOMPARE(run("SELECT ID FROM PRESERVE_DATA").rows.front().front().toInt(),19);
        result = dropNamespace(source,NamespaceKind::Database,fixture,token);
        QVERIFY(!result.applied);
        result = dropNamespace(target,NamespaceKind::Database,fixture,token);
        QVERIFY2(!result.applied && !result.error.isEmpty(),qPrintable(result.error));
        db.reset();

        auto readonly = target;
        readonly.readOnly = true;
        QVERIFY(!dropNamespace(readonly,NamespaceKind::Database,fixture,token).applied);
        const auto cancelled = cancellation();
        cancelled->store(true);
        QVERIFY(dropNamespace(target,NamespaceKind::Database,fixture,cancelled).cancelled);
        result = dropNamespace(target,NamespaceKind::Database,fixture,token);
        QVERIFY2(result.applied, qPrintable(result.error));
        bool available = false;
        try { available = bool(connectDatabase(target)); } catch (const std::exception&) {}
        QVERIFY(!available);
        QVERIFY(origin->healthy());
    }

    void duckDbSchemaOperations() {
#ifndef NAVIDOG_TEST_HAS_DUCKDB
        QSKIP("需要 DuckDB SDK");
#else
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        ConnectionProfile source, target;
        source.driver = target.driver = DatabaseKind::DuckDb;
        source.tls = target.tls = false;
        source.database = folder.filePath("owned-source.duckdb");
        target.database = folder.filePath("owned-target.duckdb");
        for (const auto& file : {source.database, target.database}) {
            duckdb_database created = nullptr;
            QCOMPARE(duckdb_open(file.toUtf8().constData(), &created), DuckDBSuccess);
            duckdb_close(&created);
        }
        const auto token = cancellation();
        const auto sourceDb = connectDatabase(source);
        const auto targetDb = connectDatabase(target);
        const auto run = [&](Database& db, const QString& statement) {
            const auto result = db.executeDefinition(statement, {}, token);
            if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
            return result;
        };
        for (const auto& statement : QStringList{
             "CREATE SCHEMA audit_schema", "CREATE SCHEMA unaffected",
             "CREATE TABLE unaffected.keep(id INTEGER)", "INSERT INTO unaffected.keep VALUES (7)",
             "CREATE TYPE audit_schema.status AS ENUM ('new','done')",
             "CREATE SEQUENCE audit_schema.source_seq START 10",
             "CREATE TABLE audit_schema.parent(id INTEGER PRIMARY KEY DEFAULT nextval('audit_schema.source_seq'),"
             " label audit_schema.status NOT NULL DEFAULT 'new')",
             "CREATE TABLE audit_schema.child(id INT PRIMARY KEY, parent_id INT REFERENCES audit_schema.parent(id))",
             "CREATE INDEX label_idx ON audit_schema.parent(label)",
             "CREATE VIEW audit_schema.a_summary AS SELECT id FROM audit_schema.parent",
             "CREATE VIEW audit_schema.z_details AS SELECT id,label FROM audit_schema.parent",
             "CREATE OR REPLACE VIEW audit_schema.a_summary AS WITH c AS (SELECT * FROM audit_schema.z_details) SELECT id FROM c",
             "COMMENT ON TABLE audit_schema.parent IS 'a table''s comment'",
             "COMMENT ON COLUMN audit_schema.child.parent_id IS 'parent link'",
             "COMMENT ON VIEW audit_schema.a_summary IS 'ordered view'",
             "INSERT INTO audit_schema.parent VALUES (99,'done')"})
            run(*sourceDb, statement);

        const auto current = run(*sourceDb, "SELECT current_database()").rows.front().front().toString();
        const CatalogNode scope{"schema", "audit_schema", current, "audit_schema"};
        QVERIFY(nodeActions(scope, true, source.driver).contains(NodeAction::DropCascade));
        QVERIFY(nodeActions(scope, true, source.driver).contains(NodeAction::DumpDatabaseSql));
        const auto output = folder.filePath("audit-schema.sql");
        const auto error = exportDuckDbSchemaSql(source, scope, output, {token, {}});
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QFile script(output);
        QVERIFY(script.open(QIODevice::ReadOnly));
        const auto content = script.readAll();
        QVERIFY(!content.contains("unaffected"));
        QVERIFY(!content.contains("VALUES (99"));
        QVERIFY(!exportDuckDbSchemaSql(source, scope, output, {token, {}}).isEmpty());
        auto wrong = scope;
        wrong.database = "unrelated";
        const auto unused = folder.filePath("refused.sql");
        QVERIFY(!exportDuckDbSchemaSql(source, wrong, unused, {token, {}}).isEmpty());
        QVERIFY(!QFileInfo::exists(unused));

        const auto replay = executeSqlFileTask(target, SqlFileTask{{output}}, {token, {}});
        QVERIFY2(replay.error.isEmpty(), qPrintable(replay.error));
        QCOMPARE(run(*targetDb, "SELECT COUNT(*) FROM audit_schema.a_summary").rows.front().front().toInt(), 0);
        run(*targetDb, "INSERT INTO audit_schema.parent DEFAULT VALUES");
        run(*targetDb, "INSERT INTO audit_schema.child VALUES (1,10)");
        QCOMPARE(run(*targetDb, "SELECT id FROM audit_schema.a_summary").rows.front().front().toInt(), 10);
        QCOMPARE(run(*targetDb, "SELECT comment FROM duckdb_tables() WHERE schema_name='audit_schema' AND table_name='parent'")
                     .rows.front().front().toString(), QString("a table's comment"));
        QCOMPARE(run(*targetDb, "SELECT comment FROM duckdb_columns() WHERE schema_name='audit_schema' "
                                "AND table_name='child' AND column_name='parent_id'").rows.front().front().toString(),
                 QString("parent link"));
        QVERIFY(!dropNamespace(source, NamespaceKind::Schema, "main", token, true).applied);
        QVERIFY(!dropNamespace(source, NamespaceKind::Schema, "audit_schema", token, false).applied);
        const auto drop = dropNamespace(source, NamespaceKind::Schema, "audit_schema", token, true);
        QVERIFY2(drop.applied, qPrintable(drop.error));
        QCOMPARE(run(*sourceDb, "SELECT COUNT(*) FROM duckdb_schemas() WHERE schema_name='audit_schema'")
                     .rows.front().front().toInt(), 0);
        QCOMPARE(run(*sourceDb, "SELECT id FROM unaffected.keep").rows.front().front().toInt(), 7);
#endif
    }

    void duckDbCatalogReturnsCommentsOnTheirOwnObjects() {
#ifndef NAVIDOG_TEST_HAS_DUCKDB
        QSKIP("需要 DuckDB SDK");
#else
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ConnectionProfile profile;
        profile.driver = DatabaseKind::DuckDb;
        profile.database = directory.filePath("navigation.duckdb");
        profile.tls = false;
        duckdb_database fixture = nullptr;
        QCOMPARE(duckdb_open(profile.database.toUtf8().constData(), &fixture), DuckDBSuccess);
        duckdb_close(&fixture);

        auto db = connectDatabase(profile);
        const auto token = cancellation();
        for (const auto &sql : QStringList{"CREATE TABLE items(id INT)",
                 "COMMENT ON TABLE items IS 'Item records'",
                 "COMMENT ON COLUMN items.id IS 'Item identifier'",
                 "CREATE VIEW item_view AS SELECT id FROM items",
                 "COMMENT ON VIEW item_view IS 'Item projection'"}) {
            const auto result = db->execute(sql, {}, token);
            QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        }

        CatalogNode folder;
        folder.kind = "tables";
        folder.schema = "main";
        const auto tables = loadCatalog(*db, profile, folder, token);
        QCOMPARE(tables.nodes.size(), 1);
        QCOMPARE(tables.nodes.first().name, QString("items"));
        QCOMPARE(tables.nodes.first().comment, QString("Item records"));
        const auto children = loadCatalog(*db, profile, tables.nodes.first(), token);
        const auto columns = std::find_if(children.nodes.cbegin(), children.nodes.cend(),
            [](const CatalogNode &node) { return node.kind == "columns"; });
        QVERIFY(columns != children.nodes.cend());
        QVERIFY(columns->comment.isEmpty());
        const auto fields = loadCatalog(*db, profile, *columns, token);
        QCOMPARE(fields.nodes.size(), 1);
        QCOMPARE(fields.nodes.first().name, QString("id"));
        QCOMPARE(fields.nodes.first().comment, QString("Item identifier"));

        folder.kind = "views";
        const auto views = loadCatalog(*db, profile, folder, token);
        QCOMPARE(views.nodes.size(), 1);
        QCOMPARE(views.nodes.first().comment, QString("Item projection"));
#endif
    }

    void duckDbTableGridEditing() {
#ifndef NAVIDOG_TEST_HAS_DUCKDB
        QSKIP("需要 DuckDB SDK");
#else
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ConnectionProfile profile;
        profile.driver = DatabaseKind::DuckDb;
        profile.database = directory.filePath("table-grid.duckdb");
        profile.tls = false;
        duckdb_database fixture = nullptr;
        QCOMPARE(duckdb_open(profile.database.toUtf8().constData(), &fixture), DuckDBSuccess);
        duckdb_close(&fixture);
        auto db = connectDatabase(profile);
        const auto token = cancellation();
        for (const auto& sql : QStringList{
                 "CREATE SCHEMA owned",
                 "CREATE TABLE owned.items(id INTEGER PRIMARY KEY, note VARCHAR UNIQUE, "
                     "payload BLOB, computed INTEGER GENERATED ALWAYS AS (id + 1))",
                 "INSERT INTO owned.items VALUES (1, 'one', from_hex('FF00')), (2, 'two', NULL), (3, NULL, NULL)",
                 "CREATE VIEW owned.item_projection AS SELECT id, note FROM owned.items"}) {
            const auto result = db->execute(sql, {}, token);
            QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        }
        DataPageReader reader;
        DataPageRequest request;
        request.node.kind = "table";
        request.node.database = "table-grid";
        request.node.schema = "owned";
        request.node.name = request.node.object = "items";
        request.sortColumn = 1;
        request.descending = true;
        request.pageSize = 2;
        const auto first = reader.read(profile, request, token);
        QVERIFY2(first.error.isEmpty(), qPrintable(first.error));
        QVERIFY(first.editable);
        QVERIFY(first.hasMore);
        QCOMPARE(first.result.rows[0][0].toInt(), 2);
        QCOMPARE(first.result.rows[1][2].toByteArray(), QByteArray::fromHex("FF00"));
        QVERIFY(!first.schema.columns[3].protectedReason.isEmpty());
        auto invalid = request;
        invalid.node.database = "different-catalog";
        QVERIFY(!reader.read(profile, invalid, token).error.isEmpty());

        request.offset = 2;
        request.afterKey = {first.result.rows[1][1], first.result.rows[1][0]};
        const auto second = reader.read(profile, request, token);
        QVERIFY2(second.error.isEmpty(), qPrintable(second.error));
        QVERIFY(second.keyset);
        QCOMPARE(second.result.rows.size(), 1);
        QCOMPARE(second.result.rows[0][0].toInt(), 3);
        request.offset = 0;
        request.afterKey.clear();
        request.filterColumn = 1;
        request.filter = DataFilter::Contains;
        request.filterValue = "two";
        const auto filtered = reader.read(profile, request, token);
        QVERIFY2(filtered.error.isEmpty(), qPrintable(filtered.error));
        QCOMPARE(filtered.result.rows.size(), 1);
        QCOMPARE(filtered.result.rows[0][0].toInt(), 2);
        request.filter = DataFilter::None;

        DataRowChange edit, remove, insert;
        edit.state = DataRowState::Modified;
        edit.original = edit.values = first.result.rows[1];
        edit.values[1] = QString("edited");
        edit.values[2] = QByteArray::fromHex("1234");
        edit.touched = {1, 2};
        remove.state = DataRowState::Deleted;
        remove.original = remove.values = first.result.rows[0];
        insert.state = DataRowState::Inserted;
        insert.values = {4, QString("new"), {}, {}};
        insert.touched = {0, 1};
        const auto committed = commitDataChanges(profile, first.schema, {edit, remove, insert}, token);
        QVERIFY2(committed.error.isEmpty(), qPrintable(committed.error));
        QCOMPARE(committed.inserted, 1);
        QCOMPARE(committed.updated, 1);
        QCOMPARE(committed.deleted, 1);
        const auto actual = db->execute("SELECT id,note,payload,computed FROM owned.items ORDER BY id", {}, token);
        QCOMPARE(actual.rows.size(), 3);
        QCOMPARE(actual.rows[0][1].toString(), QString("edited"));
        QCOMPARE(actual.rows[0][2].toByteArray(), QByteArray::fromHex("1234"));
        QCOMPARE(actual.rows[1][0].toInt(), 3);
        QCOMPARE(actual.rows[2][3].toInt(), 5);

        const auto stale = commitDataChanges(profile, first.schema, {edit}, token);
        QVERIFY(stale.rolledBack);
        QVERIFY2(stale.error.contains("其他会话"), qPrintable(stale.error));
        insert.values[0] = 5;
        const auto rolledBack = commitDataChanges(profile, first.schema, {insert}, token);
        QVERIFY(rolledBack.rolledBack);
        QVERIFY(!rolledBack.error.isEmpty());
        request.node.kind = "view";
        request.node.name = request.node.object = "item_projection";
        const auto view = reader.read(profile, request, token);
        QVERIFY2(view.error.isEmpty(), qPrintable(view.error));
        QVERIFY(!view.editable);
        QVERIFY(!view.result.rows.isEmpty());
#endif
    }

    void duckDbFileLimitsAndCancellation() {
#ifndef NAVIDOG_TEST_HAS_DUCKDB
        QSKIP("需要 DuckDB SDK");
#else
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ConnectionProfile profile;
        profile.driver = DatabaseKind::DuckDb;
        profile.database = directory.filePath("fixture.duckdb");
        profile.readOnly = true;
        profile.tls = false;
        duckdb_database fixture = nullptr;
        QCOMPARE(duckdb_open(profile.database.toUtf8().constData(), &fixture), DuckDBSuccess);
        duckdb_close(&fixture);
        auto db = connectDatabase(profile);
        QCOMPARE(db->serverVersion(), QString::fromUtf8(duckdb_library_version()));
        const auto token = cancellation();
        const auto result = db->execute("SELECT i, repeat('a', 10000) AS text_value, repeat('b', 10000)::BLOB AS payload FROM range(100000000) t(i)", {2, 4096, 32}, token);
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QCOMPARE(result.rows.size(), 2);
        QVERIFY(result.truncated && result.cellTruncated);
        QCOMPARE(result.rows.at(1).at(0).toInt(), 1);
        QCOMPARE(result.rows.at(0).at(2).toByteArray().size(), 32);
        const auto types = db->execute("SELECT 12345678901234567890.12::DECIMAL(22,2), NULL::VARCHAR, DATE '2026-01-01'", {}, token);
        QVERIFY2(types.error.isEmpty(), qPrintable(types.error));
        QCOMPARE(types.rows.at(0).at(0).toString(), QString("12345678901234567890.12"));
        QVERIFY(types.rows.at(0).at(1).isNull());
        QVERIFY(types.rows.at(0).at(2).toString().contains("2026-01-01"));
        QVERIFY(!db->execute("CREATE TABLE forbidden (id INT)", {}, token).error.isEmpty());
        const auto extensions = db->execute("SELECT current_setting('autoinstall_known_extensions'), current_setting('autoload_known_extensions')", {}, token);
        QVERIFY2(extensions.error.isEmpty(), qPrintable(extensions.error));
        QCOMPARE(extensions.rows.at(0).at(0).toString(), QString("false"));
        QCOMPARE(extensions.rows.at(0).at(1).toString(), QString("false"));
        const auto stop = cancellation();
        auto interrupt = std::async(std::launch::async, [stop] {
            std::this_thread::sleep_for(std::chrono::milliseconds(80));
            stop->store(true);
        });
        const auto big = db->execute("SELECT sum(sin(i::DOUBLE)) FROM range(10000000000) t(i)", {}, stop);
        interrupt.get();
        QVERIFY(big.cancelled);
        const auto again = db->execute("SELECT 42", {}, token);
        QVERIFY2(again.error.isEmpty(), qPrintable(again.error));
        QCOMPARE(again.rows.at(0).at(0).toInt(), 42);
#endif
    }
    void ownedMongoNamespaceLifecycle() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_MONGO_NAMESPACE_PORT");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_MONGO_NAMESPACE_OWNED") != 1 || port <= 0 ||
            !availableDrivers().contains(DatabaseKind::MongoDb))
            QSKIP("需要独立、已启用认证的 MongoDB 测试实例");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::MongoDb;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = "navidog_fixture";
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_MONGO_NAMESPACE_PASSWORD");
        profile.mongoAuthDatabase = "admin";
        profile.tls = false;
        const auto token = cancellation();
        const auto suffix = QUuid::createUuid().toString(QUuid::Id128).left(10);
        NamespaceDraft draft;
        draft.name = "ndg_mongo_" + suffix;
        draft.firstCollection = "notes \"quoted\"";
        auto sentinel = draft;
        sentinel.name += "_other";
        sentinel.firstCollection = "keep";
        profile.database = sentinel.name;
        const auto cleanup = qScopeGuard([&] {
            dropNamespace(profile, draft.kind, draft.name, token);
            dropNamespace(profile, sentinel.kind, sentinel.name, token);
        });
        QVERIFY(nodeActions("connection", true, profile.driver).contains(NodeAction::NewDatabase));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, dropNamespaceSql(profile, draft.kind, "admin"));
        auto created = createNamespace(profile, sentinel, token);
        QVERIFY2(created.applied, qPrintable(created.error));
        created = createNamespace(profile, draft, token);
        QVERIFY2(created.applied, qPrintable(created.error));
        auto duplicate = draft;
        duplicate.firstCollection = "should_not_create";
        QVERIFY(!createNamespace(profile, duplicate, token).applied);
        const auto db = connectDatabase(profile);
        const auto root = loadCatalog(*db, profile, {}, token);
        QVERIFY2(root.error.isEmpty(), qPrintable(root.error));
        const auto item = std::find_if(root.nodes.cbegin(), root.nodes.cend(), [&](const auto& node) {
            return node.kind == "database" && node.database == draft.name;
        });
        QVERIFY(item != root.nodes.cend());
        QVERIFY(nodeActions(*item, true, profile.driver).contains(NodeAction::DropNamespace));
        auto target = profile;
        target.database = draft.name;
        const auto targetDb = connectDatabase(target);
        const auto collections = loadCatalog(*targetDb, target, *item, token);
        QVERIFY2(collections.error.isEmpty(), qPrintable(collections.error));
        QCOMPARE(collections.nodes.size(), 1);
        QCOMPARE(collections.nodes.front().object, draft.firstCollection);
        const auto details = readCatalogObjectDetails(*targetDb, target, *item, token);
        QVERIFY2(details.error.isEmpty(), qPrintable(details.error));
        QVERIFY(details.properties.contains(qMakePair(QString("集合"), QString("1"))));
        const auto original = collections.nodes.front();
        QVERIFY(nodeActions(original, true, target.driver).contains(NodeAction::ObjectProperties));
        const auto attributes = readCatalogObjectDetails(*targetDb, target, original, token);
        QVERIFY2(attributes.warning.isEmpty(), qPrintable(attributes.warning));
        QCOMPARE(QJsonDocument::fromJson(attributes.sql.toUtf8()).object().value("name").toString(), original.object);
        const auto names = QJsonDocument(QJsonArray{draft.firstCollection}).toJson(QJsonDocument::Compact).trimmed();
        const auto quotedCollection = QString::fromUtf8(names.mid(1, names.size()-2));
        const auto createdIndex = targetDb->execute("{\"createIndexes\":" + quotedCollection +
            R"(,"indexes":[{"key":{"z":1,"a":-1},"name":"pair_index","unique":true}]})", {}, token);
        QVERIFY2(createdIndex.error.isEmpty(), qPrintable(createdIndex.error));
        const auto indexes = loadCatalog(*targetDb, target, original, token);
        QVERIFY2(indexes.error.isEmpty(), qPrintable(indexes.error));
        const auto index = std::find_if(indexes.nodes.cbegin(), indexes.nodes.cend(), [](const auto& node) {
            return node.name == "pair_index";
        });
        QVERIFY(index != indexes.nodes.cend());
        QVERIFY(nodeActions(*index, true, target.driver).contains(NodeAction::ObjectProperties));
        const auto indexDetails = readCatalogObjectDetails(*targetDb, target, *index, token);
        QVERIFY2(indexDetails.warning.isEmpty(), qPrintable(indexDetails.warning));
        QVERIFY(indexDetails.properties.contains(qMakePair(QString("唯一"), QString("是"))));
        const auto indexJson = QJsonDocument::fromJson(indexDetails.sql.toUtf8()).object();
        QCOMPARE(indexJson.value("name").toString(), QString("pair_index"));
        QVERIFY(indexDetails.sql.indexOf("\"z\"") < indexDetails.sql.indexOf("\"a\""));
        const auto createdView = targetDb->execute(R"({"create":"owned_view","viewOn":)" + quotedCollection +
            R"(,"pipeline":[{"$match":{"active":true}}]})", {}, token);
        QVERIFY2(createdView.error.isEmpty(), qPrintable(createdView.error));
        auto view = original;
        view.object = view.name = "owned_view";
        auto readOnly = target;
        readOnly.readOnly = true;
        const auto viewDetails = readCatalogObjectDetails(*targetDb, readOnly, view, token);
        QVERIFY2(viewDetails.warning.isEmpty(), qPrintable(viewDetails.warning));
        QVERIFY(viewDetails.properties.contains(qMakePair(QString("源集合"), original.object)));
        QVERIFY(viewDetails.properties.contains(qMakePair(QString("管道阶段数"), QString("1"))));
        view.database = sentinel.name;
        QVERIFY(readCatalogObjectDetails(*targetDb, readOnly, view, token).sql.isEmpty());
        const auto removed = dropNamespace(profile, draft.kind, draft.name, token);
        QVERIFY2(removed.applied, qPrintable(removed.error));
        QVERIFY(!dropNamespace(profile, draft.kind, draft.name, token).applied);
        const auto after = loadCatalog(*db, profile, {}, token);
        QVERIFY2(after.error.isEmpty(), qPrintable(after.error));
        QVERIFY(std::none_of(after.nodes.cbegin(), after.nodes.cend(), [&](const auto& node) {
            return node.database == draft.name;
        }));
        QVERIFY(std::any_of(after.nodes.cbegin(), after.nodes.cend(), [&](const auto& node) {
            return node.database == sentinel.name;
        }));
    }

    void mongoLegacyAuthenticatedFixture() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_MONGO_LEGACY_PORT");
        if (port == 0 || !availableDrivers().contains(DatabaseKind::MongoDb))
            QSKIP("需要带 libmongoc 的构建和独立旧版 MongoDB 测试实例");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::MongoDb;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = "navidog_fixture";
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_MONGO_LEGACY_PASSWORD");
        QVERIFY(!profile.password.isEmpty());
        profile.mongoAuthDatabase = "admin";
        profile.database = "navidog_fixture";
        profile.tls = false;
        profile.advanced.connectTimeout = 3;
        auto db = connectDatabase(profile);
        QVERIFY(db->serverVersion().startsWith("4.2."));
        const auto token = cancellation();
        const auto wire = db->execute(R"({"isMaster":1})", {}, token);
        QVERIFY2(wire.error.isEmpty(), qPrintable(wire.error));
        const auto hello = QJsonDocument::fromJson(wire.rows.value(0).value(0).toString().toUtf8()).object();
        QCOMPARE(hello.value("maxWireVersion").toInt(), 8);
        const auto authentication = db->execute(R"({"connectionStatus":1})", {}, token);
        QVERIFY2(authentication.error.isEmpty(), qPrintable(authentication.error));
        QVERIFY(authentication.rows.value(0).value(0).toString().contains(profile.user));
        const auto unique = QUuid::createUuid().toString(QUuid::Id128);
        // MongoDB treats the first member as the command name.
        const auto inserted = db->execute(QString(R"({"insert":"items","documents":[{"_id":"%1","value":"兼容测试"}]})").arg(unique),{},token);
        QVERIFY2(inserted.error.isEmpty(),qPrintable(inserted.error));
        const auto found = db->execute(QString(R"({"find":"items","filter":{"_id":"%1"}})").arg(unique),{},token);
        QVERIFY2(found.error.isEmpty(),qPrintable(found.error));
        QCOMPARE(found.rows.size(),1);
        const auto deleted = db->execute(QString(R"({"delete":"items","deletes":[{"q":{"_id":"%1"},"limit":1}]})").arg(unique),{},token);
        QVERIFY2(deleted.error.isEmpty(),qPrintable(deleted.error));
        auto invalid = profile;
        invalid.password = QUuid::createUuid().toString(QUuid::Id128);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, connectDatabase(invalid));
    }

    void firebirdArraysRespectResultLimits() {
#ifndef NAVIDOG_TEST_HAS_FIREBIRD
        QSKIP("Firebird C client required");
#else
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_FIREBIRD_PORT");
        const auto database = qEnvironmentVariable("NAVIDOG_TEST_FIREBIRD_DATABASE");
        if (!port || database.isEmpty()) QSKIP("Set a disposable Firebird localhost fixture");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Firebird;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = port;
        profile.database = database;
        profile.user = qEnvironmentVariable("NAVIDOG_TEST_FIREBIRD_USER", "SYSDBA");
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_FIREBIRD_PASSWORD");
        profile.tls = false;
        const auto table = "NDG_ARY_" + QUuid::createUuid().toString(QUuid::Id128).left(12).toUpper();
        const auto token = cancellation();
        const auto db = connectDatabase(profile);
        const auto created = db->execute("CREATE TABLE " + table +
            " (id INT, items INT[-2:0,3:5], prices DECIMAL(18,3)[4], flags BOOLEAN[3])", {}, token);
        QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
        const auto drop = qScopeGuard([&] { db->execute("DROP TABLE " + table, {}, token); });
        try {
            writeFirebirdArrayFixture(profile, table.toUtf8());
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
        const auto inserted = db->execute("INSERT INTO " + table + " (id) VALUES (2)", {}, token);
        QVERIFY2(inserted.error.isEmpty(), qPrintable(inserted.error));
        const auto rows = db->execute("SELECT id, items AS sample, prices, flags FROM " + table + " ORDER BY id", {}, token);
        QVERIFY2(rows.error.isEmpty(), qPrintable(rows.error));
        QCOMPARE(rows.rows.size(), 2);
        QCOMPARE(rows.columnTypes.value(1), QStringLiteral("ARRAY"));
        QCOMPARE(rows.rows[0][1].toString(), QStringLiteral("[[1,2,3],[4,5,6],[7,8,9]]"));
        QCOMPARE(rows.rows[0][2].toString(), QStringLiteral("[123456789012345.678,-0.125,0.000,-123456789012345.678]"));
        QCOMPARE(rows.rows[0][3].toString(), QStringLiteral("[true,false,true]"));
        QVERIFY(rows.rows[1][1].isNull());
        QVERIFY(!rows.cellTruncated);
        const auto partial = db->execute("SELECT items FROM " + table + " WHERE id=1", {1, 4096, 12}, token);
        QVERIFY2(partial.error.isEmpty(), qPrintable(partial.error));
        QCOMPARE(partial.rows.value(0).value(0).toString(), QStringLiteral("[[1,2,3]]"));
        QVERIFY(partial.cellTruncated);
#endif
    }
    void firebirdOwnedAccountLifecycle() {
        using Action = AccountAction;
        using Scope = AccountScope;
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_FIREBIRD_PORT");
        const auto database = qEnvironmentVariable("NAVIDOG_TEST_FIREBIRD_DATABASE");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_FIREBIRD_EDIT_OWNED") != 1 ||
            !port || database.isEmpty() || !availableDrivers().contains(DatabaseKind::Firebird))
            QSKIP("需要独立的 Firebird 安全数据库，用于权限生命周期验证");
        ConnectionProfile p;
        p.driver = DatabaseKind::Firebird;
        p.host = "127.0.0.1";
        p.port = port;
        p.user = "SYSDBA";
        p.password = qEnvironmentVariable("NAVIDOG_TEST_FIREBIRD_PASSWORD");
        p.database = database;
        p.tls = false;
        const auto token = cancellation();
        const auto db = connectDatabase(p);
        const auto suffix = QUuid::createUuid().toString(QUuid::Id128).left(10).toUpper();
        const auto name = "NDG_U_" + suffix, role = "NDG_R_" + suffix;
        const auto table = "NDG_T_" + suffix, sequence = "NDG_S_" + suffix;
        const auto procedure = "NDG_P_" + suffix;
        const auto run = [&](const QString& sql) { return db->executeDefinition(sql, {}, token); };
        bool userCreated = false, roleCreated = false, tableCreated = false;
        bool sequenceCreated = false, procedureCreated = false;
        auto userPrincipal = ServerPrincipal{name, {}, PrincipalKind::User, {}, false};
        auto rolePrincipal = ServerPrincipal{role, {}, PrincipalKind::Role, {}, false};
        const auto update = [&](ServerAccountChange request) {
            applyServerAccountChange(*db, p, request, token);
        };
        const auto dropPrincipal = [&](const ServerPrincipal& principal) {
            ServerAccountChange request;
            request.action = Action::Drop;
            request.principal = principal;
            update(request);
        };
        const auto cleanup = qScopeGuard([&] {
            try { if (userCreated) dropPrincipal(userPrincipal); } catch (...) {}
            try { if (roleCreated) dropPrincipal(rolePrincipal); } catch (...) {}
            try { if (procedureCreated) run("DROP PROCEDURE " + procedure); } catch (...) {}
            try { if (sequenceCreated) run("DROP SEQUENCE " + sequence); } catch (...) {}
            try { if (tableCreated) run("DROP TABLE " + table); } catch (...) {}
        });
        const auto root = readServerAccounts(*db, p, token);
        QVERIFY2(root.notice.isEmpty(), qPrintable(root.notice));
        QVERIFY(!root.database.isEmpty());
        QVERIFY(std::any_of(root.principals.cbegin(), root.principals.cend(), [](const auto& principal) {
            return principal.name == "SYSDBA" && principal.fixed;
        }));
        QVERIFY2(run("CREATE TABLE " + table + " (id INT)").error.isEmpty(), "创建测试表失败");
        tableCreated = true;
        QVERIFY2(run("CREATE SEQUENCE " + sequence).error.isEmpty(), "创建测试序列失败");
        sequenceCreated = true;
        const auto routine = run("CREATE PROCEDURE " + procedure + " AS BEGIN EXIT; END");
        QVERIFY2(routine.error.isEmpty(), qPrintable(routine.error));
        procedureCreated = true;
        QVERIFY(serverAccountObjects(*db, p, Scope::Relation, {}, token).contains(table));
        QVERIFY(serverAccountObjects(*db, p, Scope::Sequence, {}, token).contains(sequence));
        QVERIFY(serverAccountObjects(*db, p, Scope::Routine, {}, token).contains(procedure));

        ServerAccountChange create;
        create.expectedDatabase = root.database;
        create.action = Action::Create;
        create.principal = userPrincipal;
        create.password = "Ndg9" + suffix;
        QVERIFY(!previewServerAccountChange(p, create).contains(create.password));
        update(create);
        userCreated = true;
        create.principal = rolePrincipal;
        create.password.clear();
        update(create);
        roleCreated = true;
        const auto lookup = [&] {
            const auto catalog = readServerAccounts(*db, p, token);
            const auto it = std::find_if(catalog.principals.cbegin(), catalog.principals.cend(),
                                         [&](const auto& principal) { return principal.name == name; });
            return it == catalog.principals.cend() ? ServerPrincipal{} : *it;
        };
        userPrincipal = lookup();
        QCOMPARE(userPrincipal.name, name);
        QVERIFY(!userPrincipal.host.isEmpty());
        const auto login = [&](const QString& password) {
            auto asUser = p;
            asUser.user = name;
            asUser.password = password;
            auto session = connectDatabase(asUser);
            const auto who = session->execute("SELECT CURRENT_USER FROM RDB$DATABASE", {}, token);
            if (!who.error.isEmpty()) throw std::runtime_error(who.error.toStdString());
            return who.rows.value(0).value(0).toString();
        };
        QCOMPARE(login("Ndg9" + suffix), name);
        auto account = create;
        account.action = Action::Password;
        account.principal = userPrincipal;
        account.password = "Changed9" + suffix;
        update(account);
        QCOMPARE(login(account.password), name);
        account.action = Action::Disable;
        update(account);
        QVERIFY(lookup().status.contains("已停用"));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, login(account.password));
        account.action = Action::Enable;
        update(account);
        QCOMPARE(login(account.password), name);

        ServerAccountChange membership;
        membership.action = Action::Grant;
        membership.scope = Scope::Membership;
        membership.principal = userPrincipal;
        membership.object = role;
        membership.option = true;
        update(membership);
        ServerAccountChange grant;
        grant.action = Action::Grant;
        grant.principal = rolePrincipal;
        for (const auto& option : QVector<QPair<Scope,QPair<QString,QString>>>{
                 {Scope::Relation, {table, "SELECT"}},
                 {Scope::Sequence, {sequence, "USAGE"}},
                 {Scope::Routine, {procedure, "EXECUTE"}}}) {
            grant.scope = option.first;
            grant.object = option.second.first;
            grant.privilege = option.second.second;
            update(grant);
        }
        const auto roles = readServerAccountDetails(*db, p, userPrincipal, token).permissions.join('\n');
        QVERIFY(roles.contains(role));
        const auto permissions = readServerAccountDetails(*db, p, rolePrincipal, token).permissions.join('\n');
        QVERIFY(permissions.contains("SELECT · " + table));
        QVERIFY(permissions.contains("USAGE · " + sequence));
        QVERIFY(permissions.contains("EXECUTE · " + procedure));
        grant.action = Action::Revoke;
        update(grant);
        membership.action = Action::Revoke;
        membership.option = false;
        update(membership);
        QVERIFY(!readServerAccountDetails(*db, p, userPrincipal, token).permissions.join('\n').contains(role));
        dropPrincipal(userPrincipal);
        userCreated = false;
        QVERIFY(lookup().name.isEmpty());
        dropPrincipal(rolePrincipal);
        roleCreated = false;
    }

    void firebirdOwnedViewLifecycle() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_FIREBIRD_PORT");
        const auto database = qEnvironmentVariable("NAVIDOG_TEST_FIREBIRD_DATABASE");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_FIREBIRD_EDIT_OWNED") != 1 ||
            !port || database.isEmpty() || !availableDrivers().contains(DatabaseKind::Firebird))
            QSKIP("需要独立、可写入的 Firebird 测试数据库");
        ConnectionProfile p;
        p.driver = DatabaseKind::Firebird;
        p.host = "127.0.0.1";
        p.port = port;
        p.user = qEnvironmentVariable("NAVIDOG_TEST_FIREBIRD_USER", "SYSDBA");
        p.password = qEnvironmentVariable("NAVIDOG_TEST_FIREBIRD_PASSWORD");
        p.database = database;
        p.tls = false;
        auto db = connectDatabase(p);
        const auto token = cancellation();
        const auto suffix = QUuid::createUuid().toString(QUuid::Id128).left(10).toUpper();
        const auto table = "NDG_VT_" + suffix, view = "NDG_V_" + suffix, dependent = "NDG_VD_" + suffix;
        const auto run = [&](const QString& sql) { return db->execute(sql, {}, token); };
        const auto cleanup = qScopeGuard([&] {
            if (!db) {
                try { db = connectDatabase(p); } catch (const std::exception&) { return; }
            }
            for (const auto& name : {dependent, view}) {
                try { run("DROP VIEW " + name); } catch (const std::exception&) {}
            }
            try { run("DROP TABLE " + table); } catch (const std::exception&) {}
        });
        const auto seed = run("CREATE TABLE " + table + " (id INTEGER PRIMARY KEY)");
        QVERIFY2(seed.error.isEmpty(), qPrintable(seed.error));
        auto written = run("INSERT INTO " + table + " VALUES (1)");
        QVERIFY2(written.error.isEmpty(), qPrintable(written.error));
        written = run("INSERT INTO " + table + " VALUES (2)");
        QVERIFY2(written.error.isEmpty(), qPrintable(written.error));
        CatalogNode node;
        node.kind = "view";
        node.database = database;
        node.name = node.object = view;
        QVERIFY(nodeActions("views", true, p.driver).contains(NodeAction::NewSource));
        QVERIFY(nodeActions(node, true, p.driver).contains(NodeAction::EditSource));
        QVERIFY(nodeActions(node, true, p.driver).contains(NodeAction::DropSource));
        QVERIFY(sourceTemplate(p, node).contains("FROM RDB$DATABASE"));
        const auto created = applySourceChanges(p, {}, node, "CREATE VIEW " + view + " (\"item id\") AS SELECT id FROM " +
            table + " WHERE id > 0 WITH CHECK OPTION", false, token);
        QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
        QVERIFY2(created.refreshError.isEmpty(), qPrintable(created.refreshError));
        QVERIFY(created.applied);
        const auto& before = created.definition;
        QVERIFY(before.sql.contains("\"item id\""));
        QVERIFY(before.sql.contains("WITH CHECK OPTION", Qt::CaseInsensitive));
        QVERIFY(!before.creationContext.value("relationId").toString().isEmpty());
        auto action = run("GRANT SELECT ON " + view + " TO PUBLIC");
        QVERIFY2(action.error.isEmpty(), qPrintable(action.error));
        action = run("CREATE VIEW " + dependent + " AS SELECT \"item id\" FROM " + view);
        QVERIFY2(action.error.isEmpty(), qPrintable(action.error));
        auto definition = before.sql;
        definition.replace("id > 0", "id > 1", Qt::CaseInsensitive);
        QVERIFY(definition != before.sql);
        const auto saved = applySourceChanges(p, before, before.node, definition, false, token);
        QVERIFY2(saved.error.isEmpty(), qPrintable(saved.error));
        QVERIFY2(saved.refreshError.isEmpty(), qPrintable(saved.refreshError));
        QCOMPARE(saved.definition.creationContext, before.creationContext);
        QVERIFY(saved.definition.sql.contains("id > 1", Qt::CaseInsensitive));
        // Reopen the attachment, as the desktop does before DDL, so the engine
        // does not reuse this session's cached view metadata.
        db = connectDatabase(p);
        const auto current = run("SELECT * FROM " + view);
        QVERIFY2(current.error.isEmpty(), qPrintable(current.error));
        QCOMPARE(current.rows.size(), 1);
        const auto rows = run("SELECT * FROM " + dependent);
        QVERIFY2(rows.error.isEmpty(), qPrintable(rows.error));
        QCOMPARE(rows.columns, QStringList{"item id"});
        QCOMPARE(rows.rows.size(), 1);
        QCOMPARE(rows.rows.front().value(0).toInt(), 2);
        const auto grants = db->executeBound("SELECT COUNT(*) FROM RDB$USER_PRIVILEGES "
            "WHERE RDB$RELATION_NAME=? AND RDB$USER='PUBLIC' AND RDB$PRIVILEGE='S'", {view}, {}, token);
        QVERIFY2(grants.error.isEmpty(), qPrintable(grants.error));
        QCOMPARE(grants.rows.front().value(0).toInt(), 1);
        const auto stale = applySourceChanges(p, before, before.node, before.sql, false, token);
        QVERIFY(!stale.applied);
        QVERIFY(stale.error.contains("其他会话"));
        const auto guarded = applySourceChanges(p, saved.definition, saved.definition.node, {}, true, token);
        QVERIFY(!guarded.applied);
        action = run("DROP VIEW " + dependent);
        QVERIFY2(action.error.isEmpty(), qPrintable(action.error));
        db.reset();
        const auto dropped = applySourceChanges(p, saved.definition, saved.definition.node, {}, true, token);
        QVERIFY2(dropped.error.isEmpty(), qPrintable(dropped.error));
        QVERIFY(dropped.applied && dropped.deleted);
    }

    void firebirdOwnedTableGridEditing() {
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_FIREBIRD_PORT");
        const auto database = qEnvironmentVariable("NAVIDOG_TEST_FIREBIRD_DATABASE");
        if (qEnvironmentVariableIntValue("NAVIDOG_TEST_FIREBIRD_EDIT_OWNED") != 1 ||
            !port || database.isEmpty() || !availableDrivers().contains(DatabaseKind::Firebird))
            QSKIP("需要独立、可写入的 Firebird 测试数据库");
        ConnectionProfile p;
        p.driver = DatabaseKind::Firebird;
        p.host = "127.0.0.1";
        p.port = port;
        p.user = qEnvironmentVariable("NAVIDOG_TEST_FIREBIRD_USER", "SYSDBA");
        p.password = qEnvironmentVariable("NAVIDOG_TEST_FIREBIRD_PASSWORD");
        p.database = database;
        p.tls = false;
        const auto token = cancellation();
        auto db = connectDatabase(p);
        const auto table = "NDG_GRID_" + QUuid::createUuid().toString(QUuid::Id128).left(10).toUpper();
        const auto temporary = table + "_TMP";
        const auto run = [&](const QString& sql) { return db->execute(sql, {}, token); };
        bool createdTable = false, createdTemp = false;
        const auto cleanup = qScopeGuard([&] {
            try {
                if (createdTemp) run("DROP TABLE " + temporary);
                if (createdTable) run("DROP TABLE " + table);
            } catch (...) {}
        });
        auto result = run("CREATE TABLE " + table + " (id INT PRIMARY KEY, note VARCHAR(80) UNIQUE, "
            "payload BLOB SUB_TYPE 0, doc BLOB SUB_TYPE TEXT, derived COMPUTED BY (id+1))");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        createdTable = true;
        result = db->executeBound("INSERT INTO " + table + " (id,note,payload,doc) VALUES (?,?,?,?)",
            {1, QString("第一行"), QByteArray::fromHex("00FF0102"), QString("详细说明")}, {}, token);
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        for (const auto& sql : QStringList{
                 "INSERT INTO " + table + " (id,note) VALUES (2, 'second')",
                 "INSERT INTO " + table + " (id,note) VALUES (3, NULL)",
                 "CREATE GLOBAL TEMPORARY TABLE " + temporary + " (id INTEGER PRIMARY KEY) ON COMMIT PRESERVE ROWS"}) {
            result = run(sql);
            QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        }
        createdTemp = true;
        const auto source = queryDataSource(*db, p, "SELECT * FROM " + table.toLower() + " WHERE id>0", token);
        QVERIFY(source);
        QCOMPARE(source->database, p.database);
        QCOMPARE(source->object, table);
        QVERIFY(source->schema.isEmpty());
        QVERIFY(!queryDataSource(*db, p, "SELECT * FROM " + temporary, token));
        QVERIFY(!queryDataSource(*db, p, "SELECT * FROM RDB$RELATIONS", token));

        DataPageRequest request;
        request.node.kind = "table";
        request.node.database = database;
        request.node.name = request.node.object = table;
        request.pageSize = 2;
        DataPageReader reader;
        const auto first = reader.read(p, request, token);
        QVERIFY2(first.error.isEmpty(), qPrintable(first.error));
        QVERIFY(first.editable);
        QVERIFY(first.hasMore);
        QCOMPARE(first.result.rows[0][2].toByteArray(), QByteArray::fromHex("00FF0102"));
        QCOMPARE(first.result.rows[0][3].toString(), QString("详细说明"));
        QVERIFY(!first.schema.columns[4].protectedReason.isEmpty());
        request.offset = 2;
        request.afterKey = {first.result.rows[1][0]};
        const auto second = reader.read(p, request, token);
        QVERIFY2(second.error.isEmpty(), qPrintable(second.error));
        QVERIFY(second.keyset);
        QCOMPARE(second.result.rows.size(), 1);
        QCOMPARE(second.result.rows[0][0].toInt(), 3);
        request.afterKey.clear();
        const auto offsetPage = reader.read(p, request, token);
        QVERIFY2(offsetPage.error.isEmpty(), qPrintable(offsetPage.error));
        QCOMPARE(offsetPage.result.rows, second.result.rows);

        request.offset = 0;
        request.filterColumn = 3;
        request.filter = DataFilter::Contains;
        request.filterValue = "说明";
        const auto filtered = reader.read(p, request, token);
        QVERIFY2(filtered.error.isEmpty(), qPrintable(filtered.error));
        QCOMPARE(filtered.result.rows, QVector<QVector<QVariant>>{first.result.rows[0]});
        request.filter = DataFilter::None;
        DataRowChange edit, remove, insert;
        edit.state = DataRowState::Modified;
        edit.original = edit.values = first.result.rows[0];
        edit.values[2] = QByteArray(20000, '\x4A');
        edit.values[3] = QString("更新中文字段");
        edit.touched = {2, 3};
        remove.state = DataRowState::Deleted;
        remove.original = remove.values = first.result.rows[1];
        insert.state = DataRowState::Inserted;
        insert.values = {4, QString("new"), {}, {}, {}};
        insert.touched = {0, 1};
        const auto committed = commitDataChanges(p, first.schema, {edit, remove, insert}, token);
        QVERIFY2(committed.error.isEmpty(), qPrintable(committed.error));
        QCOMPARE(committed.inserted, 1);
        QCOMPARE(committed.updated, 1);
        QCOMPARE(committed.deleted, 1);
        result = run("SELECT id,note,payload,doc FROM " + table + " ORDER BY id");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QCOMPARE(result.rows.size(), 3);
        QCOMPARE(result.rows[0][2].toByteArray(), QByteArray(20000, '\x4A'));
        QCOMPARE(result.rows[0][3].toString(), QString("更新中文字段"));
        QCOMPARE(result.rows[1][0].toInt(), 3);
        QCOMPARE(result.rows[2][0].toInt(), 4);
        const auto stale = commitDataChanges(p, first.schema, {edit}, token);
        QVERIFY(stale.rolledBack);
        QVERIFY2(stale.error.contains("其他会话"), qPrintable(stale.error));

        insert.values[0] = 5;
        const auto rolledBack = commitDataChanges(p, first.schema, {insert}, token);
        QVERIFY(rolledBack.rolledBack);
        QVERIFY(!rolledBack.error.isEmpty());
        QCOMPARE(run("SELECT COUNT(*) FROM " + table).rows.value(0).value(0).toInt(), 3);
        request.node.name = request.node.object = temporary;
        const auto readOnly = reader.read(p, request, token);
        QVERIFY2(readOnly.error.isEmpty(), qPrintable(readOnly.error));
        QVERIFY(!readOnly.editable);
        QVERIFY(readOnly.readOnlyReason.contains("持久表"));
    }

    void firebirdRemoteCatalogAndTransactions() {
        bool set = false;
        const auto port = qEnvironmentVariableIntValue("NAVIDOG_TEST_FIREBIRD_PORT", &set);
        if (!set || !availableDrivers().contains(DatabaseKind::Firebird))
            QSKIP("需要带原生客户端的构建和单独启动的 Firebird 测试实例");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Firebird;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = qEnvironmentVariable("NAVIDOG_TEST_FIREBIRD_USER", "SYSDBA");
        profile.password = qEnvironmentVariable("NAVIDOG_TEST_FIREBIRD_PASSWORD");
        profile.database = qEnvironmentVariable("NAVIDOG_TEST_FIREBIRD_DATABASE", "navidog_owned.fdb");
        profile.tls = false;
        auto db = connectDatabase(profile);
        QCOMPARE(detectVersion(profile.driver, db->serverVersion()), DatabaseVersion::Firebird5);
        auto token = cancellation();
        auto execute = [&](const QString &sql) {
            const auto result = db->execute(sql, {}, token);
            if (!result.error.isEmpty()) throw std::runtime_error((sql + "\n" + result.error).toStdString());
            return result;
        };
        const auto name = "NDG_" + QUuid::createUuid().toString(QUuid::Id128).left(12).toUpper();
        execute("CREATE TABLE " + name + " (ID INT PRIMARY KEY, AMOUNT DECIMAL(18,2), PAYLOAD BLOB SUB_TYPE TEXT)");
        execute("CREATE SEQUENCE " + name + "_SEQ");
        execute("CREATE VIEW " + name + "_V AS SELECT ID FROM " + name);
        execute("COMMENT ON COLUMN " + name + ".AMOUNT IS '金额'");
        QCOMPARE(execute("INSERT INTO " + name + " VALUES (1, 1234567890123456.78, 'abcde')").affectedRows, 1);
        const auto bound = db->executeBound("SELECT AMOUNT, PAYLOAD FROM " + name + " WHERE ID = ?", {1}, {1, 4096, 64}, token);
        QVERIFY2(bound.error.isEmpty(), qPrintable(bound.error));
        QCOMPARE(bound.rows.at(0).at(0).toString(), QString("1234567890123456.78"));
        QCOMPARE(bound.rows.at(0).at(1).toString(), QString("abcde"));
        const auto preview = db->execute("SELECT PAYLOAD FROM " + name, {1, 4096, 4}, token);
        QVERIFY2(preview.error.isEmpty(), qPrintable(preview.error));
        QVERIFY(preview.cellTruncated);
        QCOMPARE(preview.rows.value(0).value(0).toString(), QString("abcd"));
        const auto unicode = db->executeBound("SELECT CAST(? AS VARCHAR(28)) FROM RDB$DATABASE", {QString("测试")}, {}, token);
        QVERIFY2(unicode.error.isEmpty(), qPrintable(unicode.error));
        QCOMPARE(unicode.rows.value(0).value(0).toString(), QString("测试"));
        const std::string script = "SET TERM ^;\nEXECUTE BLOCK RETURNS (V VARCHAR(80)) AS "
            "BEGIN V=q'{It's a ^ quoted ; value}'; SUSPEND; END^\n"
            "SET TERM ;^\nSELECT 17 /* comment with /* and ; */ FROM RDB$DATABASE;";
        const auto dialect = scriptDialect(profile.driver);
        const auto spans = sql::splitStatements(script, dialect);
        QCOMPARE(spans.size(), std::size_t(2));
        QVERIFY(spans.front().compound);
        const auto block = sql::statementSource(script, spans.front(), dialect);
        const auto executedBlock = db->executeDefinition(QString::fromUtf8(block.data(), int(block.size())), {}, token);
        QVERIFY2(executedBlock.error.isEmpty(), qPrintable(executedBlock.error));
        QCOMPARE(executedBlock.rows.value(0).value(0).toString(), QString("It's a ^ quoted ; value"));
        const auto next = sql::statementSource(script, spans.back(), dialect);
        QCOMPARE(execute(QString::fromUtf8(next.data(), int(next.size()))).rows.value(0).value(0).toInt(), 17);
        {
            const auto boundBlock = QStringLiteral("EXECUTE BLOCK (v INTEGER = ?) RETURNS (out_value INTEGER) AS "
                "DECLARE VARIABLE local_value INTEGER = 1; BEGIN "
                "IF (v > 0) THEN BEGIN out_value = :v + local_value; END ELSE out_value = 0; SUSPEND; END;");
            const auto parameterPlan = inspectQueryParameters(profile.driver, boundBlock, profile.database, {});
            QCOMPARE(parameterPlan.parameters.size(), 1);
            QCOMPARE(parameterPlan.parameters.front().type, QueryParameterType::Integer);
            QueryExecutionOptions options;
            options.bindings = bindQueryParameters(parameterPlan, {41});
            QueryService service;
            QSignalSpy finished(&service, &QueryService::completed);
            QVERIFY(service.run(profile, boundBlock, {}, options));
            QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 10000);
            const auto outcome = qvariant_cast<QueryOutcome>(finished.first().first());
            QVERIFY2(outcome.result.error.isEmpty(), qPrintable(outcome.result.error));
            QCOMPARE(outcome.result.rows.value(0).value(0).toInt(), 42);
            const auto nativeDialect = sql::compiler::Dialect::Firebird;
            const auto generated = sql::compiler::convertSql(nativeDialect, nativeDialect, boundBlock.toStdString());
            QVERIFY2(generated.ok(), generated.diagnostics.empty() ? "Firebird block conversion failed" :
                generated.diagnostics.front().message.c_str());
            const auto replay = QString::fromStdString(generated.sql);
            options.bindings = bindQueryParameters(inspectQueryParameters(profile.driver, replay, profile.database, {}), {41});
            finished.clear();
            QVERIFY(service.run(profile, replay, {}, options));
            QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 10000);
            const auto emittedOutcome = qvariant_cast<QueryOutcome>(finished.front().front());
            QVERIFY2(emittedOutcome.result.error.isEmpty(), qPrintable(emittedOutcome.result.error));
            QCOMPARE(emittedOutcome.result.rows, outcome.result.rows);
            QCOMPARE(outcome.analysis.statements.value(0).state, SqlAnalysisState::Parsed);
        }
        const auto cursorBlock = QStringLiteral("EXECUTE BLOCK RETURNS (v INTEGER) AS "
            "DECLARE result_rows SCROLL CURSOR FOR (SELECT 4 AS item FROM RDB$DATABASE "
            "UNION ALL SELECT 8 FROM RDB$DATABASE ORDER BY 1); "
            "BEGIN OPEN result_rows; FETCH LAST FROM result_rows; v = result_rows.item; SUSPEND; "
            "FETCH PRIOR FROM result_rows INTO :v; SUSPEND; CLOSE result_rows; END");
        const auto language = sql::compiler::Dialect::Firebird;
        const auto executeRoutine = [&](const QString &routine) {
            const auto compiled = sql::compiler::convertSql(language, language, routine.toStdString());
            if (!compiled.ok()) throw std::runtime_error(compiled.diagnostics.empty() ?
                "Firebird routine conversion failed" : compiled.diagnostics.front().message);
            const auto source = std::string_view(compiled.sql);
            const auto spans = sql::splitStatements(source, dialect);
            if (spans.size() != 1) throw std::runtime_error("expected one Firebird routine statement");
            const auto sql = sql::statementSource(source, spans.front(), dialect);
            return db->executeDefinition(QString::fromUtf8(sql.data(), int(sql.size())), {}, token);
        };
        const auto cursorResult = executeRoutine(cursorBlock);
        QVERIFY2(cursorResult.error.isEmpty(), qPrintable(cursorResult.error));
        QCOMPARE(cursorResult.rows.size(), 2);
        QCOMPARE(cursorResult.rows[0][0].toInt(), 8);
        QCOMPARE(cursorResult.rows[1][0].toInt(), 4);
        {
            QVERIFY(db->transaction(TransactionAction::Begin, token).error.isEmpty());
            const auto rollback = qScopeGuard([&] { db->transaction(TransactionAction::Rollback, token); });
            const auto positionedBlock = QStringLiteral("EXECUTE BLOCK RETURNS (v INTEGER) AS "
                "DECLARE rows_by_id CURSOR FOR (SELECT ID FROM %1 WHERE ID = 1); "
                "BEGIN OPEN rows_by_id; FETCH rows_by_id; UPDATE %1 SET PAYLOAD = 'changed' "
                "WHERE CURRENT OF rows_by_id RETURNING OLD.ID INTO :v; SUSPEND; CLOSE rows_by_id; END").arg(name);
            const auto result = executeRoutine(positionedBlock);
            QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
            QCOMPARE(result.rows.value(0).value(0).toInt(), 1);
            QCOMPARE(execute("SELECT PAYLOAD FROM " + name + " WHERE ID = 1").rows.value(0).value(0).toString(),
                     QStringLiteral("changed"));
        }
        const auto forResult = executeRoutine(QStringLiteral("EXECUTE BLOCK RETURNS (v INTEGER) AS BEGIN "
            "FOR WITH numbers AS (SELECT 9 AS item FROM RDB$DATABASE) SELECT item FROM numbers INTO v DO SUSPEND; "
            "FOR SELECT 11 AS item FROM RDB$DATABASE AS CURSOR result_rows DO "
            "BEGIN v = result_rows.item; SUSPEND; END END"));
        QVERIFY2(forResult.error.isEmpty(), qPrintable(forResult.error));
        QCOMPARE(forResult.rows.size(), 2);
        QCOMPARE(forResult.rows[0][0].toInt(), 9);
        QCOMPARE(forResult.rows[1][0].toInt(), 11);
        const auto triggerName = name + "_BEFORE";
        const auto trigger = executeRoutine(QStringLiteral("CREATE OR ALTER TRIGGER %1 ACTIVE BEFORE INSERT ON %2 "
            "POSITION 5 SQL SECURITY INVOKER AS BEGIN IF (INSERTING AND NEW.ID = 7) THEN "
            "SELECT 57 FROM RDB$DATABASE INTO :NEW.AMOUNT; END").arg(triggerName, name));
        QVERIFY2(trigger.error.isEmpty(), qPrintable(trigger.error));
        {
            QVERIFY(db->transaction(TransactionAction::Begin, token).error.isEmpty());
            const auto rollback = qScopeGuard([&] { db->transaction(TransactionAction::Rollback, token); });
            execute("INSERT INTO " + name + " (ID, AMOUNT) VALUES (7, 1)");
            QCOMPARE(execute("SELECT AMOUNT FROM " + name + " WHERE ID = 7").rows.value(0).value(0).toString(),
                     QStringLiteral("57.00"));
        }
        const auto disabledTrigger = executeRoutine(QStringLiteral("ALTER TRIGGER %1 INACTIVE").arg(triggerName));
        QVERIFY2(disabledTrigger.error.isEmpty(), qPrintable(disabledTrigger.error));
        execute("DROP TRIGGER " + triggerName);
        const auto exceptionName = name + "_PROBLEM";
        execute("CREATE EXCEPTION " + exceptionName + " 'failed @1 with amount @2'");
        const auto dropException = qScopeGuard([&] {
            db->execute("DROP EXCEPTION " + exceptionName, {}, token);
        });
        const auto handled = executeRoutine(QStringLiteral("EXECUTE BLOCK RETURNS (msg VARCHAR(1024), code INTEGER) AS "
            "BEGIN EXCEPTION %1 USING ('test', 42); WHEN EXCEPTION %1, GDSCODE arith_except DO "
            "BEGIN msg = RDB$ERROR(MESSAGE); code = RDB$ERROR(GDSCODE); SUSPEND; END END").arg(exceptionName));
        QVERIFY2(handled.error.isEmpty(), qPrintable(handled.error));
        QVERIFY(handled.rows.value(0).value(0).toString().contains("failed test with amount 42"));
        QVERIFY(handled.rows.value(0).value(1).toInt() != 0);
        const auto labelled = executeRoutine("EXECUTE BLOCK RETURNS (n INTEGER) AS DECLARE i INTEGER = 0; "
            "BEGIN loop_pass: WHILE (i < 5) DO BEGIN i = i + 1; WHILE (TRUE) DO BEGIN "
            "IF (i = 2) THEN CONTINUE loop_pass; IF (i = 4) THEN LEAVE loop_pass; n = i; SUSPEND; BREAK; END END END");
        QVERIFY2(labelled.error.isEmpty(), qPrintable(labelled.error));
        QCOMPARE(labelled.rows.size(), 2);
        QCOMPARE(labelled.rows[0][0].toInt(), 1);
        QCOMPARE(labelled.rows[1][0].toInt(), 3);
        const auto logTable = name + "_LOG";
        execute("CREATE TABLE " + logTable + " (marker INTEGER)");
        const auto dropLog = qScopeGuard([&] { db->execute("DROP TABLE " + logTable, {}, token); });
        const auto autonomous = executeRoutine(QStringLiteral("EXECUTE BLOCK AS BEGIN "
            "IN AUTONOMOUS TRANSACTION DO INSERT INTO %1 VALUES (11); "
            "INSERT INTO %1 VALUES (22); EXCEPTION %2; END").arg(logTable, exceptionName));
        QVERIFY(!autonomous.error.isEmpty());
        QVERIFY2(autonomous.error.contains(exceptionName), qPrintable(autonomous.error));
        const auto logRows = execute("SELECT marker FROM " + logTable + " ORDER BY marker");
        QCOMPARE(logRows.rows.size(), 1);
        QCOMPARE(logRows.rows[0][0].toInt(), 11);

        const auto dynamicRows = executeRoutine(
            "EXECUTE BLOCK RETURNS (result_id INTEGER) AS DECLARE input_id INTEGER = 9; BEGIN "
            "EXECUTE STATEMENT ('SELECT CAST(? AS INTEGER) FROM RDB$DATABASE') (:input_id) "
            "WITH COMMON TRANSACTION INTO :result_id; SUSPEND; "
            "item_rows: FOR EXECUTE STATEMENT "
            "('SELECT CAST(:min_id AS INTEGER) FROM RDB$DATABASE UNION ALL SELECT 19 FROM RDB$DATABASE') "
            "(min_id := :input_id, EXCESS optional_id := :input_id + 1) INTO :result_id DO "
            "BEGIN SUSPEND; IF (result_id = 19) THEN LEAVE item_rows; END END");
        QVERIFY2(dynamicRows.error.isEmpty(), qPrintable(dynamicRows.error));
        QCOMPARE(dynamicRows.rows.size(), 3);
        QCOMPARE(dynamicRows.rows[0][0].toInt(), 9);
        QCOMPARE(dynamicRows.rows[1][0].toInt(), 9);
        QCOMPARE(dynamicRows.rows[2][0].toInt(), 19);

        const auto procedureName = name + "_ANSWER";
        const auto procedure = executeRoutine(QStringLiteral(
            "CREATE OR ALTER PROCEDURE %1 (seed_no INTEGER DEFAULT 41) "
            "RETURNS (answer INTEGER, note_text VARCHAR(40)) AS "
            "BEGIN answer = seed_no + 1; note_text = NULL; END").arg(procedureName));
        QVERIFY2(procedure.error.isEmpty(), qPrintable(procedure.error));
        const auto dropProcedure = qScopeGuard([&] {
            db->execute("DROP PROCEDURE " + procedureName, {}, token);
        });
        const auto output = execute("EXECUTE PROCEDURE " + procedureName);
        QCOMPARE(output.rows.size(), 1);
        QCOMPARE(output.rows[0][0].toInt(), 42);
        QVERIFY(output.rows[0][1].isNull());
        const auto outputBound = db->executeBound("execute /* note */ procedure " + procedureName + " (?)",
                                                  {59}, {}, token);
        QVERIFY2(outputBound.error.isEmpty(), qPrintable(outputBound.error));
        QCOMPARE(outputBound.rows.value(0).value(0).toInt(), 60);
        const auto outputInBlock = executeRoutine(QStringLiteral(
            "EXECUTE BLOCK RETURNS (n INTEGER, msg VARCHAR(40)) AS BEGIN "
            "EXECUTE PROCEDURE %1(14) RETURNING_VALUES (:n, :msg); SUSPEND; END").arg(procedureName));
        QVERIFY2(outputInBlock.error.isEmpty(), qPrintable(outputInBlock.error));
        QCOMPARE(outputInBlock.rows.value(0).value(0).toInt(), 15);

        CatalogNode scope;
        scope.kind = "tables";
        scope.database = profile.database;
        const auto tables = loadCatalog(*db, profile, scope, token);
        QVERIFY(std::any_of(tables.nodes.cbegin(), tables.nodes.cend(), [&](const auto &n) { return n.name == name; }));
        scope.kind = "sequences";
        const auto sequences = loadCatalog(*db, profile, scope, token);
        QVERIFY(std::any_of(sequences.nodes.cbegin(), sequences.nodes.cend(), [&](const auto &n) { return n.name == name + "_SEQ"; }));
        scope.kind = "constraints";
        scope.object = name;
        const auto constraints = loadCatalog(*db, profile, scope, token);
        QVERIFY(std::any_of(constraints.nodes.cbegin(), constraints.nodes.cend(), [](const auto &n) { return n.detail == "PRIMARY KEY"; }));
        scope.kind = "procedures";
        scope.object.clear();
        const auto procedures = loadCatalog(*db, profile, scope, token);
        const auto listed = std::find_if(procedures.nodes.cbegin(), procedures.nodes.cend(), [&](const auto &node) {
            return node.name == procedureName;
        });
        QVERIFY(listed != procedures.nodes.cend());
        const auto children = loadCatalog(*db, profile, *listed, token);
        QCOMPARE(children.nodes.size(), 1);
        const auto parameters = loadCatalog(*db, profile, children.nodes[0], token);
        QCOMPARE(parameters.nodes.size(), 3);
        QCOMPARE(parameters.nodes[0].name, QStringLiteral("SEED_NO"));
        QVERIFY(parameters.nodes[0].detail.startsWith("IN "));
        QVERIFY(parameters.nodes[1].detail.startsWith("OUT "));
        const auto snapshot = std::make_shared<const MetadataSnapshot>(collectMetadata(*db, profile, {}, token));
        QVERIFY(snapshot->usable());
        QVERIFY2(snapshot->routinesComplete, qPrintable(snapshot->objectWarning));
        const MetadataCatalog catalog(snapshot);
        const auto frontend = compilerProfileFor(profile.driver);
        QVERIFY(frontend);
        const sql::compiler::NameResolutionContext names{profile.database.toStdString(), {}, frontend->dialect};
        const auto compile = [&](const QString &source) {
            return sql::compiler::compile(frontend->dialect, source.toStdString(), {}, &catalog, names);
        };
        const auto signature = catalog.findRoutines(names, {procedureName.toStdString()}, true);
        QCOMPARE(signature.size(), 1);
        QCOMPARE(signature[0].minArguments, 0);
        QCOMPARE(signature[0].maxArguments, 1);
        QVERIFY(signature[0].tableResult && signature[0].tableResult->columns.size() == 2);
        QVERIFY(compile("EXECUTE PROCEDURE " + procedureName)->ok());
        QVERIFY(!compile("EXECUTE PROCEDURE " + procedureName + "(1, 2)")->ok());
        QVERIFY(!compile("EXECUTE PROCEDURE " + procedureName + "_MISSING")->ok());
        const auto wrongOutputWidth = sql::compiler::compileRoutine(language, QStringLiteral(
            "EXECUTE BLOCK AS DECLARE n INTEGER; BEGIN "
            "EXECUTE PROCEDURE %1 RETURNING_VALUES (:n); END").arg(procedureName).toStdString(), {}, &catalog, names);
        QVERIFY(!wrongOutputWidth.ok());
        const auto selectableName = name + "_REPORT";
        const auto selectable = executeRoutine(QStringLiteral(
            "CREATE OR ALTER PROCEDURE %1 (start_no INTEGER DEFAULT 5) RETURNS (n INTEGER) AS "
            "BEGIN n = start_no; SUSPEND; n = start_no + 2; SUSPEND; END").arg(selectableName));
        QVERIFY2(selectable.error.isEmpty(), qPrintable(selectable.error));
        const auto dropSelectable = qScopeGuard([&] {
            db->execute("DROP PROCEDURE " + selectableName, {}, token);
        });
        const auto selectableSnapshot = std::make_shared<const MetadataSnapshot>(collectMetadata(*db, profile, {}, token));
        const MetadataCatalog selectableCatalog(selectableSnapshot);
        const auto compileSelect = [&](const QString &text) {
            return sql::compiler::compile(language, text.toStdString(), {}, &selectableCatalog, names);
        };
        const auto defaultInputs = compileSelect("SELECT r.n FROM " + selectableName + " r ORDER BY r.n");
        QVERIFY(defaultInputs->ok());
        const auto defaultQuery = sql::compiler::generateSql(defaultInputs->model, language);
        QVERIFY(defaultQuery.ok());
        const auto reports = execute(QString::fromStdString(defaultQuery.sql));
        QCOMPARE(reports.rows.size(), 2);
        QCOMPARE(reports.rows[0][0].toInt(), 5);
        QCOMPARE(reports.rows[1][0].toInt(), 7);
        const auto correlated = compileSelect("SELECT r.n FROM " + name + " t CROSS JOIN " + selectableName +
                                              "(t.id) r WHERE t.id = 1 ORDER BY r.n");
        QVERIFY(correlated->ok());
        const auto correlatedQuery = sql::compiler::generateSql(correlated->model, language);
        QVERIFY(correlatedQuery.ok());
        const auto correlatedRows = execute(QString::fromStdString(correlatedQuery.sql));
        QCOMPARE(correlatedRows.rows.size(), 2);
        QCOMPARE(correlatedRows.rows[0][0].toInt(), 1);
        QCOMPARE(correlatedRows.rows[1][0].toInt(), 3);
        QVERIFY(!compileSelect("SELECT missing_column FROM " + selectableName + "(7)")->ok());
        QVERIFY(!compileSelect("SELECT n FROM " + selectableName + "(1, 2)")->ok());
        QVERIFY(!compileSelect("SELECT answer FROM " + procedureName)->ok());
        QVERIFY(!sql::compiler::generateSql(defaultInputs->model, sql::compiler::Dialect::PostgreSQL).ok());
        const auto suggestionText = "SELECT * FROM " + selectableName.left(selectableName.size() - 2).toStdString();
        const auto suggestions = sql::compiler::completeSql(language, suggestionText, suggestionText.size(), &selectableCatalog, names);
        QVERIFY(std::any_of(suggestions.items.cbegin(), suggestions.items.cend(), [&](const auto &item) {
            return item.label == selectableName.toStdString() && item.insertText.find('(') == std::string::npos;
        }));
        const auto paged = "SELECT FIRST 1 DISTINCT ID, AMOUNT FROM " + name + " ORDER BY ID";
        const auto compiled = compile(paged);
        QVERIFY(compiled->ok());
        const auto rendered = sql::compiler::generateSql(compiled->model, frontend->dialect);
        QVERIFY(rendered.ok());
        QCOMPARE(execute(QString::fromStdString(rendered.sql)).rows, execute(paged).rows);
        const auto missing = compile("SELECT missing_column FROM " + name);
        QVERIFY(missing->syntaxValid);
        QVERIFY(!missing->ok());
        const auto range = compile("SELECT ID FROM " + name + " ORDER BY ID ROWS 1 TO 2");
        QVERIFY(range->ok());
        const auto rangeSql = sql::compiler::generateSql(range->model, frontend->dialect);
        QVERIFY(rangeSql.ok());
        QCOMPARE(execute(QString::fromStdString(rangeSql.sql)).rows,
                 execute("SELECT ID FROM " + name + " ORDER BY ID ROWS 1 TO 2").rows);
        const auto type = catalog.findTable(names, {name.toStdString()});
        QVERIFY(type && type->columns.size() == 3);
        QVERIFY(type->primaryKeyKnown);
        QVERIFY(type->primaryKey == std::vector<std::string>{"ID"});
        QVERIFY(type->columns[1].sqlType && type->columns[1].sqlType->precision == 18 &&
                type->columns[1].sqlType->scale == 2);
        PlanRequestTrace trace;
        const auto planInput = "UPDATE " + name + " SET PAYLOAD='never-executed' WHERE ID=1";
        const auto plan = decodeEstimatedPlan(profile.driver, readQueryPlan(profile, planInput, {}, token, {}, {}, &trace));
        QVERIFY2(plan.complete, qPrintable(plan.warning));
        QCOMPARE(plan.format, QStringLiteral("firebird-native-tree"));
        QVERIFY(trace.issued && trace.received);
        QVERIFY(std::any_of(plan.nodes.cbegin(), plan.nodes.cend(), [&](const auto &node) { return node.object == name; }));
        QCOMPARE(execute("SELECT PAYLOAD FROM " + name).rows.value(0).value(0).toString(), QStringLiteral("abcde"));
        execute("INSERT INTO " + name + " VALUES (2, NULL, 'left')");
        execute("INSERT INTO " + name + " VALUES (3, NULL, 'right')");
        {
            QVERIFY(db->transaction(TransactionAction::Begin, token).error.isEmpty());
            const auto rollback = qScopeGuard([&] { db->transaction(TransactionAction::Rollback, token); });
            const auto upsert = compile("UPDATE OR INSERT INTO " + name +
                " (AMOUNT, PAYLOAD) VALUES (NULL, 'matched') MATCHING (AMOUNT) ORDER BY ID "
                "RETURNING OLD.ID, OLD.PAYLOAD, NEW.PAYLOAD");
            QVERIFY(upsert->ok());
            const auto generated = sql::compiler::generateSql(upsert->model, frontend->dialect);
            QVERIFY(generated.ok());
            const auto changed = execute(QString::fromStdString(generated.sql));
            QCOMPARE(changed.rows.size(), 2);
            QCOMPARE(changed.rows[0][0].toInt(), 2);
            QCOMPARE(changed.rows[1][0].toInt(), 3);
            QCOMPARE(changed.rows[0][1].toString(), QString("left"));
            QCOMPARE(changed.rows[1][2].toString(), QString("matched"));
        }
        execute("DELETE FROM " + name + " WHERE ID IN (2,3)");
        const auto stop = cancellation();
        auto interrupt = std::async(std::launch::async, [stop] {
            std::this_thread::sleep_for(std::chrono::milliseconds(90));
            stop->store(true);
        });
        const auto longQuery = db->execute(
            "WITH RECURSIVE n(x) AS (SELECT 1 FROM RDB$DATABASE UNION ALL SELECT x+1 FROM n WHERE x<500) "
            "SELECT SUM(SIN(a.x+b.x+c.x)) FROM n a CROSS JOIN n b CROSS JOIN n c", {}, stop);
        interrupt.get();
        QVERIFY2(longQuery.cancelled, qPrintable(longQuery.error));
        QCOMPARE(execute("SELECT 42 FROM RDB$DATABASE").rows.value(0).value(0).toInt(), 42);
        QVERIFY(db->transaction(TransactionAction::Begin, token).error.isEmpty());
        execute("DELETE FROM " + name);
        QVERIFY(db->transaction(TransactionAction::Rollback, token).error.isEmpty());
        QCOMPARE(execute("SELECT COUNT(*) FROM " + name).rows.at(0).at(0).toInt(), 1);
        profile.readOnly = true;
        auto readOnly = connectDatabase(profile);
        QVERIFY(!readOnly->execute("DELETE FROM " + name, {}, token).error.isEmpty());
        readOnly.reset();
        db.reset();
        profile.readOnly = false;
        db = connectDatabase(profile);
        execute("DROP VIEW " + name + "_V");
        execute("DROP TABLE " + name);
        execute("DROP SEQUENCE " + name + "_SEQ");
    }
};
void NativeDriverTest::additionalHttpBrowsersUseBoundedReadPaths() {
    struct Fixture {
        DatabaseKind driver;
        const char *database;
        const char *operation;
        const char *path;
        const char *response;
        const char *name;
    };
    const Fixture fixtures[] = {
        {DatabaseKind::Firestore,"navidog-owned","collections",":listCollectionIds ",
            R"({"collectionIds":["owned"]})","owned"},
        {DatabaseKind::CosmosDb,"","databases","GET /dbs ",
            R"({"Databases":[{"id":"owned"}]})","owned"},
        {DatabaseKind::RavenDb,"owned","collections","GET /databases/owned/collections/stats ",
            R"({"Collections":{"owned":1}})","owned"},
        {DatabaseKind::Artemis,"owned","queues","POST /console/jolokia ",
            R"({"status":200,"value":"{\"data\":[{\"name\":\"owned\"}],\"count\":1}"})","owned"},
        {DatabaseKind::Sqs,"us-east-1","queues","POST / ",
            R"({"QueueUrls":["http://localhost/123/owned"]})","http://localhost/123/owned"},
        {DatabaseKind::ServiceBus,"sub-id/group/owned","queues","/queues?api-version=2024-01-01",
            R"({"value":[{"name":"owned"}]})","owned"},
        {DatabaseKind::PubSub,"navidog-owned","topics","GET /v1/projects/navidog-owned/topics?pageSize=",
            R"({"topics":[{"name":"projects/navidog-owned/topics/owned"}]})","projects/navidog-owned/topics/owned"}
    };
    for (const auto &fixture : fixtures) {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        int expectedCalls = 0;
        connect(&server, &QTcpServer::newConnection, &server, [&] {
            auto *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            const auto raw = std::make_shared<QByteArray>();
            connect(socket, &QTcpSocket::readyRead, socket, [&, socket, raw] {
                *raw += socket->readAll();
                const auto end = raw->indexOf("\r\n\r\n");
                if (end < 0) return;
                const auto header = raw->left(end);
                const auto firstLine = header.split('\n').value(0).trimmed();
                static const QRegularExpression length(R"(content-length:\s*(\d+))", QRegularExpression::CaseInsensitiveOption);
                const auto content = raw->mid(end + 4);
                if (content.size() < length.match(QString::fromLatin1(header)).captured(1).toInt()) return;
                const auto lower = header.toLower();
                bool expected = firstLine.contains(fixture.path);
                QByteArray reply = fixture.response;
                if (fixture.driver == DatabaseKind::Sqs) {
                    expected &= lower.contains("x-amz-target: amazonsqs.listqueues") &&
                                lower.contains("/sqs/aws4_request") &&
                                QJsonDocument::fromJson(content).object().value("MaxResults").toInt() <= 100;
                } else if (fixture.driver == DatabaseKind::Firestore) {
                    expected &= firstLine.startsWith("POST ") &&
                                QJsonDocument::fromJson(content).object().value("pageSize").toInt() <= 200;
                } else if (fixture.driver == DatabaseKind::CosmosDb) {
                    expected &= lower.contains("authorization: type%3daad") && lower.contains("x-ms-max-item-count:");
                } else if (fixture.driver == DatabaseKind::Artemis) {
                    const auto request = QJsonDocument::fromJson(content).object();
                    const auto arguments = request.value("arguments").toArray();
                    expected &= request.value("mbean").toString() == R"(org.apache.activemq.artemis:broker="owned")";
                    if (request.value("type") == "read") {
                        expected &= request.value("attribute") == "Version";
                        reply = R"({"status":200,"value":"2.42.0"})";
                    } else {
                        expected &= request.value("type") == "exec" &&
                            request.value("operation") == "listQueues(java.lang.String,int,int)" &&
                            arguments.size() == 3 && arguments.at(0).isString() &&
                            arguments.at(0).toString().isEmpty() && arguments.at(1).toInt() == 1 &&
                            arguments.at(2).toInt() > 0 && arguments.at(2).toInt() <= 100;
                    }
                } else if (fixture.driver == DatabaseKind::ServiceBus) {
                    expected &= lower.contains("authorization: bearer fixture") && firstLine.contains("$top=");
                }
                if (expected) ++expectedCalls;
                const QByteArray body = expected ? reply : QByteArray("{}");
                socket->write(QByteArray(expected ? "HTTP/1.1 200 OK" : "HTTP/1.1 404 Not Found") +
                              "\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: " +
                              QByteArray::number(body.size()) + "\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
        ConnectionProfile profile;
        profile.driver = fixture.driver;
        profile.host = "127.0.0.1";
        profile.port = server.serverPort();
        profile.database = QString::fromLatin1(fixture.database);
        profile.tls = false;
        if (fixture.driver == DatabaseKind::Sqs) profile.user = "OWNEDKEY";
        if (fixture.driver == DatabaseKind::Sqs || fixture.driver == DatabaseKind::ServiceBus ||
            fixture.driver == DatabaseKind::CosmosDb)
            profile.password = "fixture";
        const auto cancel = cancellation();
        auto db = connectDatabase(profile);
        CatalogNode root;
        root.kind = "connection";
        const auto folders = loadCatalog(*db, profile, root, cancel);
        QVERIFY2(folders.nodes.size() >= 2, qPrintable(databaseKindName(profile.driver)));
        const auto list = loadCatalog(*db, profile, folders.nodes.at(1), cancel);
        QVERIFY2(list.error.isEmpty() && list.nodes.size() == 1, qPrintable(list.error));
        const auto command = QJsonDocument(QJsonObject{{"operation",QString::fromLatin1(fixture.operation)}}).toJson();
        QueryLimits limits;
        limits.maxRows = 2;
        const auto result = db->execute(QString::fromUtf8(command), limits, cancel);
        QVERIFY2(result.error.isEmpty() && result.rows.size() == 1, qPrintable(result.error));
        QCOMPARE(result.rows.first().first().toString(), QString::fromLatin1(fixture.name));
        QCOMPARE(expectedCalls, 3);
        QVERIFY(!db->execute(R"({"operation":"delete"})", {}, cancel).error.isEmpty());
        QCOMPARE(expectedCalls, 3);
    }
}

QTEST_GUILESS_MAIN(NativeDriverTest)
#include "native_driver_test.moc"
