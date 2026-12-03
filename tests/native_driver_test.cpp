#include "navidog/catalog.hpp"
#include "navidog/database.hpp"
#include "navidog/query_parameters.hpp"
#include "navidog/query_service.hpp"
#include "navidog/node_actions.hpp"
#include <QtTest>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTcpServer>
#include <QTcpSocket>
#include <future>
#ifdef NAVIDOG_TEST_HAS_DUCKDB
#include <duckdb.h>
#endif

using namespace navidog;
class NativeDriverTest final : public QObject {
    Q_OBJECT
private slots:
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
        QCOMPARE(folders.nodes.size(), 3);
        QVERIFY(nodeActions(vhost->kind, true, profile.driver).contains(NodeAction::Preview));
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
        const auto inserted = db->execute(R"({"insert":"items","documents":[{"value":"兼容测试"}]})", {}, token);
        QVERIFY2(inserted.error.isEmpty(), qPrintable(inserted.error));
        const auto found = db->execute(R"({"find":"items","filter":{"value":"兼容测试"}})", {}, token);
        QVERIFY2(found.error.isEmpty(), qPrintable(found.error));
        QCOMPARE(found.rows.size(), 1);
        auto invalid = profile;
        invalid.password = QUuid::createUuid().toString(QUuid::Id128);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, connectDatabase(invalid));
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
QTEST_GUILESS_MAIN(NativeDriverTest)
#include "native_driver_test.moc"
