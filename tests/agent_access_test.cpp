#include "sqlite_fixture.hpp"
#include "../src/core/ai_protocol.hpp"
#include "quesail/agent_access.hpp"
#include "quesail/agent_desktop.hpp"
#include "quesail/agent_management.hpp"
#include "quesail/agent_review.hpp"
#include "quesail/ai_agent.hpp"
#include "quesail/ai_profiles.hpp"
#include "quesail/ai_skills.hpp"
#include "quesail/ai_completion.hpp"
#include "quesail/database.hpp"
#include "quesail/catalog.hpp"
#include "quesail/package_design.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/postgres_materialized_view.hpp"
#include "quesail/object_management.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/local_store.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/query_service.hpp"
#include <QDir>
#include <QJsonDocument>
#include <QProcess>
#include <QSettings>
#include <QScopeGuard>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QUuid>
#include <QtTest>

using namespace quesail;

namespace {
class Fixture {
public:
    QTemporaryDir root;
    QString directory, workspace;
    ConnectionProfile profile;

    void create() {
        directory = QDir(root.path()).filePath("workspace");
        QDir().mkpath(directory);
        workspace = localStorePath(directory);
        profile.id = "fixture-id";
        profile.name = "Fixture connection";
        profile.driver = DatabaseKind::SQLite;
        profile.database = quesail::test::sqliteFixture(root.path());
        auto db = connectDatabase(profile);
        const auto cancel = std::make_shared<std::atomic_bool>(false);
        db->execute("CREATE TABLE agent_values (id INTEGER PRIMARY KEY, note TEXT, private BLOB)", {}, cancel);
        db->execute("INSERT INTO agent_values VALUES(9223372036854775807, 'summary', X'FF00'), (1, NULL, NULL)", {}, cancel);
        ProfileStore(workspace).save({profile});
    }

    void grant(AgentPermission permission) {
        QJsonObject policy;
        setAgentPermission(policy, profile, permission);
        saveAgentPolicy(workspace, policy);
    }
};

bool send(QProcess &child, QJsonObject message) {
    return child.write(QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n') > 0 &&
           child.waitForBytesWritten(3000);
}

QJsonObject receive(QProcess &child) {
    QElapsedTimer time;
    time.start();
    while (!child.canReadLine() && time.elapsed() < 3000)
        child.waitForReadyRead(200);
    return QJsonDocument::fromJson(child.readLine()).object();
}
QJsonObject rpcCall(QProcess &child, const QString &name, const QJsonObject &args, int id) {
    if (!send(child, {{"jsonrpc", "2.0"}, {"id", id}, {"method", "tools/call"},
                      {"params", QJsonObject{{"name", name}, {"arguments", args}}}}))
        return {};
    return receive(child).value("result").toObject().value("structuredContent").toObject();
}

QByteArray httpRequest(int port, const QByteArray &token, const QJsonObject &request,
                       const QByteArray &customHeaders = {}) {
    QTcpSocket client;
    client.connectToHost(QHostAddress::LocalHost, quint16(port));
    if (!client.waitForConnected(3000))
        return {};
    const auto body = QJsonDocument(request).toJson(QJsonDocument::Compact);
    client.write("POST /mcp HTTP/1.1\r\nHost: 127.0.0.1:" + QByteArray::number(port) +
                 "\r\nAuthorization: Bearer " + token + "\r\nContent-Type: application/json\r\nContent-Length: " +
                 QByteArray::number(body.size()) + "\r\n" + customHeaders + "\r\n" + body);
    client.flush();
    QByteArray response;
    QElapsedTimer time;
    time.start();
    while (client.state() == QTcpSocket::ConnectedState && time.elapsed() < 4000) {
        client.waitForReadyRead(100);
        response += client.readAll();
    }
    return response + client.readAll();
}

QByteArray httpHeader(const QByteArray &response, const QByteArray &name) {
    for (const auto &line : response.left(response.indexOf("\r\n\r\n")).split('\n')) {
        const auto divider = line.indexOf(':');
        if (divider > 0 && line.left(divider).toLower() == name.toLower())
            return line.mid(divider + 1).trimmed();
    }
    return {};
}

QJsonObject httpBody(const QByteArray &response) {
    return QJsonDocument::fromJson(response.mid(response.indexOf("\r\n\r\n") + 4)).object();
}

void installModelFixture(QTcpServer &server, const std::function<QJsonObject(const QByteArray &, const QJsonObject &)> &response) {
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&server, response] {
        auto *socket = server.nextPendingConnection();
        const auto bytes = std::make_shared<QByteArray>();
        QObject::connect(socket, &QTcpSocket::readyRead, socket, [socket, bytes, response] {
            *bytes += socket->readAll();
            const auto start = bytes->indexOf("\r\n\r\n");
            if (start < 0)
                return;
            const auto length = httpHeader(*bytes, "content-length").toInt();
            if (bytes->size() < start + 4 + length)
                return;
            const auto request = QJsonDocument::fromJson(bytes->mid(start + 4, length)).object();
            const auto result = QJsonDocument(response(bytes->left(start), request)).toJson(QJsonDocument::Compact);
            socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                          QByteArray::number(result.size()) + "\r\nConnection: close\r\n\r\n" + result);
            socket->disconnectFromHost();
        });
    });
}

}

class AgentAccessTest : public QObject {
    Q_OBJECT
private slots:
    void authorizedLocalTools() {
        Fixture f;
        QVERIFY(f.root.isValid());
        f.create();
        const QJsonObject connection{{"connection", f.profile.id}};
        const QJsonObject query{{"connection", f.profile.id},
                                {"sql", "SELECT id, private FROM agent_values ORDER BY id DESC"}};
        QCOMPARE(runAgentTool(f.workspace, "quesail_connections", {}).data.value("connections").toArray().size(), 0);
        QCOMPARE(runAgentTool(f.workspace, "quesail_objects", connection).code, QString("ACCESS_DENIED"));
        f.grant(AgentPermission::Schema);
        const auto list = runAgentTool(f.workspace, "quesail_connections", {}).data.value("connections").toArray();
        QCOMPARE(list.size(), 1);
        QCOMPARE(list.first().toObject().value("permission").toString(), QString("schema"));
        QVERIFY(!QJsonDocument(list).toJson().contains(f.profile.database.toUtf8()));
        auto filtered = connection;
        filtered.insert("filter", "agent_val");
        const auto objects = runAgentTool(f.workspace, "quesail_objects", filtered);
        QVERIFY2(objects, qPrintable(objects.message));
        QCOMPARE(objects.data.value("objects").toArray().size(), 1);
        auto target = connection;
        target.insert("object", "agent_values");
        target.insert("schema", "main");
        const auto described = runAgentTool(f.workspace, "quesail_describe", target);
        QVERIFY2(described, qPrintable(described.message));
        QCOMPARE(described.data.value("columns").toArray().size(), 3);
        QCOMPARE(runAgentTool(f.workspace, "quesail_query", query).code, QString("QUERY_NOT_ALLOWED"));

        f.grant(AgentPermission::ReadOnly);
        auto limited = query;
        limited.insert("limit", 1);
        const auto result = runAgentTool(f.workspace, "quesail_query", limited);
        QVERIFY2(result, qPrintable(result.message));
        const auto rows = result.data.value("rows").toArray();
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.first().toArray().at(0).toString(), QString("9223372036854775807"));
        QCOMPARE(rows.first().toArray().at(1).toObject().value("base64").toString(), QString("/wA="));
        QCOMPARE(result.data.value("truncated").toBool(), true);
        target.insert("columns", QJsonArray{"note"});
        const auto sample = runAgentTool(f.workspace, "quesail_sample", target);
        QVERIFY2(sample, qPrintable(sample.message));
        QCOMPARE(sample.data.value("columns").toArray(), QJsonArray{"note"});
        QVERIFY(!sample.data.contains("private"));

        for (const auto sql : {"SELECT * FROM pragma_table_info('agent_values')",
                               "SELECT load_extension('invalid')",
                               "WITH c AS (SELECT 1) DELETE FROM agent_values",
                               "SELECT 1; DELETE FROM agent_values",
                               "PRAGMA writable_schema=ON",
                               "ATTACH DATABASE ':memory:' AS other",
                               "SELECT * FROM temp.agent_values"}) {
            auto attempt = connection;
            attempt.insert("sql", sql);
            const auto blocked = runAgentTool(f.workspace, "quesail_query", attempt);
            QVERIFY2(!blocked, sql);
        }
        const auto after = runAgentTool(f.workspace, "quesail_query", query);
        QCOMPARE(after.data.value("rows").toArray().size(), 2);
        const auto policy = loadAgentPolicy(f.workspace);
        auto changed = f.profile;
        changed.database = f.workspace;
        QCOMPARE(agentPermission(policy, changed), AgentPermission::Disabled);
        f.grant(AgentPermission::Disabled);
        QCOMPARE(runAgentTool(f.workspace, "quesail_query", query).code, QString("ACCESS_DENIED"));
    }

    void configurableSqlExecutionLimits() {
        Fixture f;
        f.create();
        f.grant(AgentPermission::FullAccess);
        const AgentScope scope{f.profile.id, f.profile.database, "main"};
        auto assistant = loadAiAssistantPreferences(f.workspace);
        QCOMPARE(assistant.sqlStatementLimit, 12);
        QCOMPARE(assistant.sqlByteLimit, 12000);
        assistant.sqlStatementLimit = 1;
        assistant.sqlByteLimit = 100;
        saveAiAssistantPreferences(f.workspace, assistant);
        auto restored = loadAiAssistantPreferences(f.workspace);
        QVERIFY(restored == assistant);
        const QString ddl = "CREATE TABLE limit_test (note TEXT);";
        const auto check = [&](const QString &sql) {
            return agentDirectSqlError(f.workspace, sql, f.profile, f.profile.database, "main");
        };
        const auto review = [&](const QString &sql) {
            return submitScopedAgentReview(f.workspace, scope, {{"sql", sql}});
        };
        QVERIFY(check(ddl + ddl).contains("1 条 SQL"));
        QVERIFY(review(ddl + ddl).message.contains("1 条 SQL"));
        const auto utf8 = QStringLiteral("INSERT INTO agent_values(note) VALUES ('%1');")
            .arg(QString(25, QChar(0x6d4b)));
        QVERIFY(utf8.size() < assistant.sqlByteLimit);
        QVERIFY(check(utf8).contains("100 字节"));
        QVERIFY(review(utf8).message.contains("100 字节"));
        assistant.sqlStatementLimit = 2;
        assistant.sqlByteLimit = 1024;
        saveAiAssistantPreferences(f.workspace, assistant);
        const auto batch = ddl + "CREATE TABLE limit_second (id INTEGER);";
        QVERIFY(check(batch).isEmpty());
        QVERIFY(review(batch));
        assistant.sqlByteLimit = maxAiSqlBytes;
        saveAiAssistantPreferences(f.workspace, assistant);
        const auto longSql = QStringLiteral("INSERT INTO agent_values(note) VALUES ('%1');")
            .arg(QString(70000, 'a'));
        const auto longReview = review(longSql);
        QVERIFY2(longReview, qPrintable(longReview.message));
        const auto reviewId = longReview.data.value("id").toString();
        QVERIFY(!authorizeAgentReview(f.workspace, reviewId, longSql, true).isEmpty());
        QVERIFY(canExecuteAgentReview(f.workspace, reviewId, longSql, f.profile, f.profile.database, "main"));

        const auto reads = [&](const QString &sql) {
            return runScopedAgentTool(f.workspace, scope, "quesail_query", {{"sql", sql}});
        };
        auto settings = loadAgentPreferences(f.workspace);
        QCOMPARE(settings.queryStatementLimit, 1);
        QVERIFY(!reads("SELECT 1; SELECT 2"));
        settings.queryStatementLimit = 2;
        saveAgentPreferences(f.workspace, settings);
        QCOMPARE(loadAgentPreferences(f.workspace).queryStatementLimit, 2);
        const auto result = reads("SELECT 'a;b'; SELECT 2");
        QVERIFY2(result, qPrintable(result.message));
        const auto sets = result.data.value("results").toArray();
        QCOMPARE(sets.size(), 2);
        QCOMPARE(sets.at(0).toObject().value("rows").toArray().at(0).toArray().at(0).toString(), QString("a;b"));
        QCOMPARE(sets.at(1).toObject().value("rows").toArray().at(0).toArray().at(0).toVariant().toInt(), 2);
        QVERIFY(!reads("SELECT 1; SELECT 2; SELECT 3"));
        QVERIFY(!reads("SELECT 1; DELETE FROM agent_values"));
        const auto single = reads("SELECT count(*) FROM agent_values");
        QVERIFY(single);
        QCOMPARE(single.data.value("rows").toArray().at(0).toArray().at(0).toVariant().toInt(), 2);

        QueryService service;
        QSignalSpy finished(&service, &QueryService::completed);
        QueryExecutionOptions options;
        options.statementLimit = 1;
        QVERIFY(service.run(f.profile, batch, {}, options));
        QTRY_COMPARE(finished.size(), 1);
        const auto rejected = finished.takeFirst().first().value<QueryOutcome>();
        QCOMPARE(rejected.executedStatements, 0);
        QVERIFY(rejected.result.error.contains("1 条 SQL"));
        options.statementLimit = 2;
        QVERIFY(service.run(f.profile, batch, {}, options));
        QTRY_COMPARE(finished.size(), 1);
        QCOMPARE(finished.takeFirst().first().value<QueryOutcome>().executedStatements, 2);
    }

    void mcpLifecycleAndLiveAuthorization() {
        Fixture f;
        f.create();
        QProcess child;
        child.start(QStringLiteral(QUESAIL_TEST_AGENT_CLI), {"--data-dir", f.directory, "mcp"});
        QVERIFY(child.waitForStarted(3000));
        QVERIFY(send(child, {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/list"}}));
        QCOMPARE(receive(child).value("error").toObject().value("code").toInt(), -32002);
        QVERIFY(send(child, {{"jsonrpc", "2.0"}, {"id", "init"}, {"method", "initialize"},
            {"params", QJsonObject{{"protocolVersion", "2025-06-18"}, {"capabilities", QJsonObject{}},
                                  {"clientInfo", QJsonObject{{"name", "test"}, {"version", "1"}}}}}}));
        const auto init = receive(child);
        QCOMPARE(init.value("id").toString(), QString("init"));
        QCOMPARE(init.value("result").toObject().value("protocolVersion").toString(), QString("2025-06-18"));
        QVERIFY(send(child, {{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}));
        QVERIFY(send(child, {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/list"}}));
        const auto tools = receive(child).value("result").toObject().value("tools").toArray();
        QStringList names;
        for (const auto &entry : tools) names.append(entry.toObject().value("name").toString());
        QVERIFY(names.contains("quesail_connections"));
        QVERIFY(names.contains("quesail_redis_write"));
        QVERIFY(names.contains("quesail_mongo_write"));
        QVERIFY(!names.contains("quesail_delete_connection"));
        const QJsonObject list{{"jsonrpc", "2.0"}, {"id", 3}, {"method", "tools/call"},
            {"params", QJsonObject{{"name", "quesail_connections"}}}};
        QVERIFY(send(child, list));
        QCOMPARE(receive(child).value("result").toObject().value("structuredContent")
                     .toObject().value("connections").toArray().size(), 0);
        f.grant(AgentPermission::Schema);
        QVERIFY(send(child, list));
        QCOMPARE(receive(child).value("result").toObject().value("structuredContent")
                     .toObject().value("connections").toArray().size(), 1);
        f.grant(AgentPermission::Disabled);
        QVERIFY(send(child, list));
        QCOMPARE(receive(child).value("result").toObject().value("structuredContent")
                     .toObject().value("connections").toArray().size(), 0);
        child.closeWriteChannel();
        QVERIFY(child.waitForFinished(3000));
        QCOMPARE(child.exitCode(), 0);
        const auto diagnostics = child.readAllStandardError();
        QVERIFY2(diagnostics.isEmpty(), diagnostics.constData());
    }

    void scopedCliQueuesOneAuthorizedReview() {
        Fixture f;
        f.create();
        f.grant(AgentPermission::ReadOnly);
        auto policy = loadAgentPolicy(f.workspace);
        setAgentWriteReview(policy, f.profile, true);
        saveAgentPolicy(f.workspace, policy);
        const QStringList args{"--data-dir", f.directory, "--connection", f.profile.id,
                               "--database", f.profile.database, "--schema", "main", "--read-only"};
        const QJsonObject proposal{{"sql", "UPDATE agent_values SET note = 'reviewed' WHERE id = 1"}};
        for (const bool allowReview : {false, true}) {
            auto command = args;
            if (allowReview)
                command.append("--allow-review-request");
            command.append("mcp");
            QProcess child;
            child.start(QStringLiteral(QUESAIL_TEST_AGENT_CLI), command);
            QVERIFY(child.waitForStarted(3000));
            const auto stopChild = qScopeGuard([&] {
                if (child.state() != QProcess::NotRunning) {
                    child.kill();
                    child.waitForFinished(3000);
                }
            });
            QVERIFY(send(child, {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"},
                                {"params", QJsonObject{{"protocolVersion", "2025-11-25"}}}}));
            QVERIFY(receive(child).contains("result"));
            QVERIFY(send(child, {{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}));
            QVERIFY(send(child, {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/list"}}));
            const auto tools = receive(child).value("result").toObject().value("tools").toArray();
            QVERIFY(!tools.isEmpty());
            QJsonObject reviewTool;
            for (const auto &entry : tools) {
                const auto tool = entry.toObject();
                QVERIFY(tool.value("name") != "quesail_review_status");
                QVERIFY(tool.value("name") != "quesail_open_sql_draft");
                if (tool.value("name") == "quesail_propose_sql")
                    reviewTool = tool;
            }
            QCOMPARE(!reviewTool.isEmpty(), allowReview);
            const auto current = rpcCall(child, "quesail_connections", {}, 6).value("connections").toArray();
            QCOMPARE(current.size(), 1);
            QCOMPARE(current.first().toObject().value("schema").toString(), QString("main"));
            QCOMPARE(current.first().toObject().value("id").toString(), f.profile.id);
            if (allowReview) {
                const auto properties = reviewTool.value("inputSchema").toObject().value("properties").toObject();
                QCOMPARE(properties.keys(), QStringList({"reason", "sql"}));
                auto outsideScope = proposal;
                outsideScope.insert("schema", "other");
                const auto denied = rpcCall(child, "quesail_propose_sql", outsideScope, 3);
                QCOMPARE(denied.value("error").toObject().value("code").toString(), QString("SCOPE_DENIED"));
                const auto queued = rpcCall(child, "quesail_propose_sql", proposal, 4);
                QCOMPARE(queued.value("state").toString(), QString("pending"));
                const auto duplicate = rpcCall(child, "quesail_propose_sql", proposal, 5);
                QCOMPARE(duplicate.value("error").toObject().value("code").toString(), QString("REVIEW_ALREADY_SUBMITTED"));
            } else {
                const auto denied = rpcCall(child, "quesail_propose_sql", proposal, 3);
                QCOMPARE(denied.value("error").toObject().value("code").toString(), QString("ACCESS_DENIED"));
            }
            child.closeWriteChannel();
            QVERIFY(child.waitForFinished(3000));
            QCOMPARE(child.exitCode(), 0);
        }
        const auto reviews = agentReviews(f.workspace);
        QCOMPARE(reviews.size(), 1);
        const auto pending = reviews.first().toObject();
        QCOMPARE(pending.value("connection").toString(), f.profile.id);
        QCOMPARE(pending.value("database").toString(), f.profile.database);
        QCOMPARE(pending.value("schema").toString(), QString("main"));
        QCOMPARE(pending.value("sql"), proposal.value("sql"));
        const auto unchanged = runAgentTool(f.workspace, "quesail_query",
            {{"connection", f.profile.id}, {"sql", "SELECT COUNT(*) FROM agent_values WHERE note = 'reviewed'"}});
        QVERIFY(unchanged);
        QCOMPARE(unchanged.data.value("rows").toArray().first().toArray().first().toString(), QString("0"));
    }

    void snapshotAndRevocation() {
        Fixture f;
        f.create();
        f.grant(AgentPermission::ReadOnly);
        auto own = connectDatabase(f.profile);
        const auto token = std::make_shared<std::atomic_bool>(false);
        const auto journal = own->execute("PRAGMA journal_mode=WAL", {}, token);
        QCOMPARE(journal.rows.value(0).value(0).toString(), QString("wal"));
        QVERIFY(own->execute("UPDATE agent_values SET note=note WHERE id=1", {}, token).error.isEmpty());
        QVERIFY(QFileInfo::exists(f.profile.database + "-wal"));
        QProcess child;
        child.start(QStringLiteral(QUESAIL_TEST_AGENT_CLI), {"--data-dir", f.directory, "mcp"});
        QVERIFY(child.waitForStarted(3000));
        const auto stopChild = qScopeGuard([&] {
            if (child.state() != QProcess::NotRunning) {
                child.kill();
                child.waitForFinished(3000);
            }
        });
        QVERIFY(send(child, {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"},
                            {"params", QJsonObject{{"protocolVersion", "2025-11-25"}}}}));
        QVERIFY(receive(child).contains("result"));
        QVERIFY(send(child, {{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}));
        const auto opened = rpcCall(child, "quesail_open_session", {{"connection", f.profile.id}}, 2);
        const auto session = opened.value("session").toString();
        QVERIFY2(!session.isEmpty(), QJsonDocument(opened).toJson().constData());
        QVERIFY(own->execute("INSERT INTO agent_values VALUES (4, 'later', NULL)", {}, token).error.isEmpty());
        const auto pinned = rpcCall(child, "quesail_query", {{"session", session}, {"sql", "SELECT count(*) FROM agent_values"}}, 3);
        QVERIFY2(pinned.value("rows").toArray().size() == 1, QJsonDocument(pinned).toJson().constData());
        QCOMPARE(pinned.value("rows").toArray().at(0).toArray().at(0).toString(), QString("2"));
        const auto latest = rpcCall(child, "quesail_query", {{"connection", f.profile.id}, {"sql", "SELECT count(*) FROM agent_values"}}, 4);
        QCOMPARE(latest.value("rows").toArray().at(0).toArray().at(0).toString(), QString("3"));
        f.grant(AgentPermission::Disabled);
        const auto denied = rpcCall(child, "quesail_query", {{"session", session}, {"sql", "SELECT 1"}}, 5);
        QCOMPARE(denied.value("error").toObject().value("code").toString(), QString("ACCESS_DENIED"));
        const auto closed = rpcCall(child, "quesail_query", {{"session", session}, {"sql", "SELECT 1"}}, 6);
        QCOMPARE(closed.value("error").toObject().value("code").toString(), QString("SESSION_NOT_FOUND"));
        child.closeWriteChannel();
        QVERIFY(child.waitForFinished(3000));
    }

    void modernHttpAndTokenRotation() {
        Fixture f;
        f.create();
        f.grant(AgentPermission::Schema);
        AgentPreferences preferences;
        preferences.audit = true;
        saveAgentPreferences(f.workspace, preferences);
        const auto token = rotateAgentHttpToken(f.workspace);
        QVERIFY(validAgentHttpToken(token));
        QProcess child;
        child.start(QStringLiteral(QUESAIL_TEST_AGENT_CLI), {"--data-dir", f.directory, "--port", "0", "serve"});
        QVERIFY(child.waitForStarted(3000));
        const auto stop = qScopeGuard([&] { child.kill(); child.waitForFinished(3000); });
        const auto port = receive(child).value("port").toInt();
        QVERIFY(port > 0);
        const QJsonObject metadata{{"io.modelcontextprotocol/protocolVersion", "2026-07-28"},
                                   {"io.modelcontextprotocol/clientInfo", QJsonObject{{"name", "HTTP fixture"}}}};
        const QJsonObject discover{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "server/discover"},
                                   {"params", QJsonObject{{"_meta", metadata}}}};
        const QByteArray headers = "MCP-Protocol-Version: 2026-07-28\r\n";
        const auto discovery = httpRequest(port, token, discover, headers + "Mcp-Method: server/discover\r\n");
        QVERIFY2(discovery.startsWith("HTTP/1.1 200"), discovery.constData());
        QVERIFY(httpHeader(discovery, "mcp-session-id").isEmpty());
        QCOMPARE(httpBody(discovery).value("result").toObject().value("resultType").toString(), QString("complete"));
        const auto mismatch = httpRequest(port, token, discover, headers + "Mcp-Method: ping\r\n");
        QCOMPARE(httpBody(mismatch).value("error").toObject().value("code").toInt(), -32020);
        const auto forbidden = httpRequest(port, token, discover,
            headers + "Mcp-Method: server/discover\r\nOrigin: https://untrusted.example\r\n");
        QVERIFY(forbidden.startsWith("HTTP/1.1 403"));
        const auto key = rotateAgentHttpToken(f.workspace);
        QVERIFY(token != key);
        QVERIFY(httpRequest(port, token, discover, headers + "Mcp-Method: server/discover\r\n").startsWith("HTTP/1.1 401"));
        const QJsonObject tool{{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/call"},
            {"params", QJsonObject{{"_meta", metadata}, {"name", "quesail_connections"}}}};
        const auto called = httpRequest(port, key, tool, headers + "Mcp-Method: tools/call\r\nMcp-Name: quesail_connections\r\n");
        const auto result = httpBody(called).value("result").toObject();
        QCOMPARE(result.value("structuredContent").toObject().value("connections").toArray().size(), 1);
        QTRY_COMPARE(agentAuditHistory(f.workspace).size(), 1);
        QCOMPARE(agentAuditHistory(f.workspace).first().toObject().value("transport").toString(), QString("http"));

        const QJsonObject legacy{{"jsonrpc", "2.0"}, {"id", 3}, {"method", "initialize"},
                                 {"params", QJsonObject{{"protocolVersion", "2025-11-25"}}}};
        const auto boot = httpRequest(port, key, legacy);
        const auto session = httpHeader(boot, "Mcp-Session-Id");
        QVERIFY(!session.isEmpty());
        QVERIFY(httpRequest(port, key, {{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}},
            "Mcp-Session-Id: " + session + "\r\n").startsWith("HTTP/1.1 202"));
    }

    void sqlReviewDoesNotExecuteAndApprovesExactText() {
        Fixture f;
        f.create();
        auto policy = loadAgentPolicy(f.workspace);
        setAgentPermission(policy, f.profile, AgentPermission::ReadOnly);
        setAgentWriteReview(policy, f.profile, true);
        saveAgentPolicy(f.workspace, policy);
        const QString sql = "UPDATE agent_values SET note = 'approved' WHERE id = 1";
        QVERIFY(!runAgentReviewTool(f.workspace, "quesail_propose_sql", {{"connection", f.profile.id},
            {"sql", "UPDATE temp.agent_values SET note = 'outside the scope' WHERE id = 1"}}));
        const auto request = runAgentReviewTool(f.workspace, "quesail_propose_sql", {{"connection", f.profile.id}, {"sql", sql}});
        QVERIFY2(request, qPrintable(request.code + request.message));
        const auto id = request.data.value("id").toString();
        auto existing = runAgentTool(f.workspace, "quesail_query", {{"connection", f.profile.id},
            {"sql", "SELECT note FROM agent_values WHERE id=1"}});
        QVERIFY(existing.data.value("rows").toArray().first().toArray().first().isNull());
        QVERIFY(authorizeAgentReview(f.workspace, id, sql + " ", true).isEmpty());
        QCOMPARE(authorizeAgentReview(f.workspace, id, sql, true).value("state").toString(), QString("approved"));
        QVERIFY(canExecuteAgentReview(f.workspace, id, sql, f.profile, f.profile.database, {}));
        QVERIFY(!canExecuteAgentReview(f.workspace, id, sql + ";", f.profile, f.profile.database, {}));
        f.grant(AgentPermission::Disabled);
        QVERIFY(!canExecuteAgentReview(f.workspace, id, sql, f.profile, f.profile.database, {}));
        updateAgentReviewResult(f.workspace, id, "cancelled");
        QCOMPARE(runAgentReviewTool(f.workspace, "quesail_review_status", {{"id", id}}).data.value("state").toString(),
                 QString("cancelled"));
    }

    void documentWritesEnforceScopeAndTransport() {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto store = localStorePath(root.path());
        ConnectionProfile profile;
        profile.id = "redis-fixture";
        profile.name = "Redis permission fixture";
        profile.driver = DatabaseKind::Redis;
        profile.database = "2";
        profile.credentialSource = CredentialSource::Passwordless;
        ProfileStore(store).save({profile});
        QJsonObject policy;
        const QJsonObject set{{"connection", profile.id}, {"operation", "set"}, {"key", "a"}, {"value", "b"}};
        setAgentDefaultPermission(policy, AgentPermission::ReadOnly);
        saveAgentPolicy(store, policy);
        QCOMPARE(runAgentTool(store, "quesail_redis_write", set).code, QString("WRITE_NOT_ALLOWED"));
        setAgentDefaultPermission(policy, AgentPermission::DataWrite);
        saveAgentPolicy(store, policy);
        QCOMPARE(runAgentTool(store, "quesail_redis_write",
            {{"connection", profile.id}, {"operation", "clear_database"}}).code, QString("WRITE_NOT_ALLOWED"));
        auto outside = set;
        outside.insert("database", "3");
        QCOMPARE(runAgentTool(store, "quesail_redis_write", outside).code, QString("DATABASE_OUT_OF_SCOPE"));
        QCOMPARE(runScopedAgentTool(store, {profile.id, profile.database, {}}, "quesail_redis_write", set).code,
                 QString("SCOPE_DENIED"));

        QProcess child;
        child.start(QStringLiteral(QUESAIL_TEST_AGENT_CLI), {"--data-dir", root.path(), "--read-only", "mcp"});
        QVERIFY(child.waitForStarted(3000));
        const auto stopChild = qScopeGuard([&] {
            if (child.state() != QProcess::NotRunning) {
                child.kill();
                child.waitForFinished(1000);
            }
        });
        QVERIFY(send(child, {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"},
            {"params", QJsonObject{{"protocolVersion", "2025-11-25"}}}}));
        QVERIFY(receive(child).contains("result"));
        QVERIFY(send(child, {{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}));
        QVERIFY(send(child, {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/list"}}));
        const auto list = receive(child).value("result").toObject().value("tools").toArray();
        QVERIFY(!list.isEmpty());
        for (const auto &entry : list)
            QVERIFY(entry.toObject().value("name") != "quesail_redis_write");
        const auto denied = rpcCall(child, "quesail_redis_write", set, 3);
        QCOMPARE(denied.value("error").toObject().value("code").toString(), QString("ACCESS_DENIED"));
    }

    void aiModelBudgetsKeepProviderDefaultsAndThinkingFloor() {
        AiModelRequest request;
        QCOMPARE(aiEffectiveOutputTokens(request), 0);
        request.reasoning = "high";
        QCOMPARE(aiEffectiveOutputTokens(request), 8192);
        request.outputTokens = 256;
        QCOMPARE(aiEffectiveOutputTokens(request), 8192);
        request.outputTokens = 32768;
        QCOMPARE(aiEffectiveOutputTokens(request), 32768);
        request.reasoning = "none";
        request.outputTokens = 256;
        QCOMPARE(aiEffectiveOutputTokens(request), 256);
        request.api = AiApi::AnthropicMessages;
        request.outputTokens = 0;
        QCOMPARE(aiEffectiveOutputTokens(request), 4096);

        QTemporaryDir workspace;
        QVERIFY(workspace.isValid());
        const auto store = localStorePath(workspace.path());
        AiProfile model;
        model.id = "budget";
        model.name = "Budget fixture";
        model.rounds = 500;
        model.maxRetries = 20;
        model.outputTokens = 1000000;
        model.discoveredContextTokens = 65536;
        saveAiProfiles(store, {{model}, model.id});
        const auto loaded = loadAiProfiles(store).entries.first();
        QCOMPARE(loaded.rounds, 500);
        QCOMPARE(loaded.maxRetries, 20);
        QCOMPARE(loaded.outputTokens, 1000000);
        QCOMPARE(aiContextBudget(loaded), 65536);
    }

    void documentMutationFixture_data() {
        QTest::addColumn<QString>("portVariable");
        QTest::addColumn<int>("driver");
        QTest::newRow("redis") << QString("QUESAIL_TEST_MCP_REDIS_PORT") << int(DatabaseKind::Redis);
        QTest::newRow("mongo") << QString("QUESAIL_TEST_MCP_MONGO_PORT") << int(DatabaseKind::MongoDb);
    }

    void documentMutationFixture() {
        QFETCH(QString, portVariable);
        QFETCH(int, driver);
        bool configured = false;
        const auto port = qEnvironmentVariableIntValue(portVariable.toLatin1().constData(), &configured);
        if (!configured) QSKIP("Requires a disposable Redis or MongoDB fixture");
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto store = localStorePath(root.path());
        ConnectionProfile profile;
        profile.id = "document-test";
        profile.name = "Disposable document fixture";
        profile.driver = DatabaseKind(driver);
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.tls = false;
        profile.credentialSource = CredentialSource::Passwordless;
        const bool redis = isRedisFamily(profile.driver);
        profile.database = redis ? "8" : "quesail_mcp_" + QUuid::createUuid().toString(QUuid::Id128);
        ProfileStore(store).save({profile});
        auto db = connectDatabase(profile);
        const auto cleanup = qScopeGuard([&] {
            if (redis) {
                RedisOperationRequest flush;
                flush.operation = RedisOperation::FlushDatabase;
                flush.value = "SYNC";
                db->redisOperation(flush, {}, cancellation(), {});
            } else {
                db->execute(QStringLiteral("{\"dropDatabase\":1}"), {}, cancellation());
            }
        });
        QJsonObject policy;
        const auto grant = [&](AgentPermission mode) {
            setAgentDefaultPermission(policy, mode);
            saveAgentPolicy(store, policy);
        };
        const auto run = [&](const QString &tool, QJsonObject args) {
            args.insert("connection", profile.id);
            return runAgentTool(store, tool, args);
        };
        const auto write = [&](QJsonObject args) {
            return run(redis ? "quesail_redis_write" : "quesail_mongo_write", args);
        };
        grant(AgentPermission::DataWrite);
        if (redis) {
            const QString key = R"(id with spaces & literal "quotes")";
            const auto set = write({{"operation", "set"}, {"key", key}, {"value", "first-value"}});
            QVERIFY2(set, qPrintable(set.code + " " + set.message));
            const auto preview = run("quesail_redis_read", {{"key", key}});
            QVERIFY2(preview, qPrintable(preview.code + " " + preview.message));
            QVERIFY(QJsonDocument(preview.data).toJson().contains("first-value"));
            QVERIFY(write({{"operation", "delete"}, {"key", key}}));
            QCOMPARE(db->execute("DBSIZE", {}, cancellation()).rows.value(0).value(1).toInt(), 0);
            QVERIFY(write({{"operation", "set"}, {"key", key}, {"value", "keep"}}));
            QCOMPARE(db->execute("DBSIZE", {}, cancellation()).rows.value(0).value(1).toInt(), 1);
            QCOMPARE(write({{"operation", "clear_database"}}).code, QString("WRITE_NOT_ALLOWED"));
            auto neighbor = profile;
            neighbor.database = "9";
            auto other = connectDatabase(neighbor);
            QVERIFY(other->execute("SET neighboring-key preserved", {}, cancellation()).error.isEmpty());
            QCOMPARE(run("quesail_redis_read", {{"database", "9"}, {"key", "neighboring-key"}}).code,
                     QString("DATABASE_OUT_OF_SCOPE"));
            setAgentDefaultAllDatabases(policy, true);
            saveAgentPolicy(store, policy);
            const auto inherited = run("quesail_redis_read", {{"database", "9"}, {"key", "neighboring-key"}});
            QVERIFY2(inherited, qPrintable(inherited.code + " " + inherited.message));
            QVERIFY(QJsonDocument(inherited.data).toJson().contains("preserved"));
            setAgentPermission(policy, profile, AgentPermission::Inherit);
            setAgentDatabaseScopes(policy, profile, {{"8", "inherit"}, {"9", "read-only"}});
            saveAgentPolicy(store, policy);
            const AgentScope scope{profile.id, "9", {}};
            const auto allowed = runScopedAgentTool(store, scope, "quesail_redis_read", {{"key", "neighboring-key"}});
            QVERIFY2(allowed, qPrintable(allowed.code + " " + allowed.message));
            QVERIFY(QJsonDocument(allowed.data).toJson().contains("preserved"));
            const auto tools = visibleAgentTools(store, scope);
            QVERIFY(QJsonDocument(tools).toJson().contains("quesail_redis_read"));
            QVERIFY(!QJsonDocument(tools).toJson().contains("quesail_query"));
            QCOMPARE(write({{"database", "9"}, {"operation", "set"}, {"key", "neighboring-key"}, {"value", "mutated"}}).code,
                     QString("WRITE_NOT_ALLOWED"));
            grant(AgentPermission::FullAccess);
            QVERIFY(write({{"operation", "clear_database"}}));
            QCOMPARE(db->execute("DBSIZE", {}, cancellation()).rows.value(0).value(1).toInt(), 0);
            QCOMPARE(other->execute("GET neighboring-key", {}, cancellation()).rows.value(0).value(1).toString(), QString("preserved"));
            return;
        }

        const auto setup = db->execute("{\"create\":\"items\"}", {}, cancellation());
        QVERIFY2(setup.error.isEmpty(), qPrintable(setup.error));
        const auto id = QJsonObject{{"operation", "insert"}, {"object", "items"}, {"id", "a"},
                                    {"fields", QJsonObject{{"value", "first"}}}};
        const auto inserted = write(id);
        QVERIFY2(inserted, qPrintable(inserted.code + " " + inserted.message));
        QCOMPARE(write(id).code, QString("MONGO_WRITE_FAILED"));
        const auto updated = write({{"operation", "update"}, {"object", "items"}, {"id", "a"},
                                    {"fields", QJsonObject{{"value", "updated"}}}});
        QVERIFY2(updated, qPrintable(updated.code + " " + updated.message));
        QCOMPARE(updated.data.value("affectedRows").toInt(), 1);
        const auto read = run("quesail_mongo_find", {{"object", "items"}, {"fields", QJsonArray{"value"}}});
        QVERIFY2(read, qPrintable(read.code + " " + read.message));
        QVERIFY(QJsonDocument(read.data).toJson().contains("updated"));
        QCOMPARE(write({{"operation", "delete"}, {"object", "items"}, {"id", QJsonObject{{"$ne", ""}}}}).code,
                 QString("INVALID_ARGUMENTS"));
        const auto deleted = write({{"operation", "delete"}, {"object", "items"}, {"id", "a"}});
        QVERIFY(deleted);
        QCOMPARE(deleted.data.value("affectedRows").toInt(), 1);
        QVERIFY(write(id));
        QCOMPARE(write({{"operation", "clear_collection"}, {"object", "items"}}).code, QString("WRITE_NOT_ALLOWED"));
        grant(AgentPermission::FullAccess);
        QVERIFY(write({{"operation", "create_collection"}, {"object", "another"}}));
        QVERIFY(write({{"operation", "clear_collection"}, {"object", "items"}}));
        const auto empty = run("quesail_mongo_find", {{"object", "items"}, {"fields", QJsonArray{"value"}}});
        QVERIFY(empty);
        QVERIFY(empty.data.value("rows").toArray().isEmpty());
        QVERIFY(write({{"operation", "drop_collection"}, {"object", "items"}}));
        QCOMPARE(run("quesail_mongo_find", {{"object", "items"}, {"fields", QJsonArray{"value"}}}).code,
                 QString("INVALID_COLLECTION"));
    }

    void oceanBaseAccessInheritsWithinConnectionLimits() {
        ConnectionProfile profile;
        profile.id = "oceanbase-mysql";
        profile.driver = DatabaseKind::OceanBase;
        QJsonObject policy;
        setAgentDefaultPermission(policy, AgentPermission::FullAccess);

        const auto full = agentConnectionAccess(policy, profile);
        QCOMPARE(full.selection, AgentPermission::Inherit);
        QCOMPARE(full.requested, AgentPermission::FullAccess);
        QCOMPARE(full.effective, AgentPermission::FullAccess);
        QCOMPARE(full.limit, AgentAccessLimit::None);

        profile.readOnly = true;
        const auto readOnly = agentConnectionAccess(policy, profile);
        QCOMPARE(readOnly.effective, AgentPermission::ReadOnly);
        QCOMPARE(readOnly.limit, AgentAccessLimit::ReadOnlyConnection);
        QVERIFY(!agentSupportsWriteReview(profile));

        profile.readOnly = false;
        profile.ssh.environment = SshEnvironment::Production;
        const auto production = agentConnectionAccess(policy, profile);
        QCOMPARE(production.effective, AgentPermission::ReadOnly);
        QCOMPARE(production.limit, AgentAccessLimit::Production);

        profile.ssh.environment = ConnectionProfile{}.ssh.environment;
        profile.driver = DatabaseKind::OceanBaseOracle;
        const auto schemaOnly = agentConnectionAccess(policy, profile);
        QCOMPARE(schemaOnly.requested, AgentPermission::FullAccess);
        QCOMPARE(schemaOnly.effective, AgentPermission::Schema);
        QCOMPARE(schemaOnly.limit, AgentAccessLimit::SchemaOnly);

        setAgentDefaultPermission(policy, AgentPermission::Disabled);
        QCOMPARE(agentPermission(policy, profile), AgentPermission::Disabled);
    }

    void oceanBaseMysqlMcpReadsAndAuthorizesWrites() {
        bool configured = false;
        const int port = qEnvironmentVariableIntValue("QUESAIL_TEST_OCEANBASE_MYSQL_PORT", &configured);
        if (!configured) QSKIP("Requires a disposable OceanBase MySQL fixture");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto workspace = localStorePath(directory.path());
        ConnectionProfile profile;
        profile.id = "agent-oceanbase";
        profile.name = "Disposable OceanBase fixture";
        profile.driver = DatabaseKind::OceanBase;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = qEnvironmentVariable("QUESAIL_TEST_OCEANBASE_MYSQL_USER", "root@test");
        profile.credentialSource = CredentialSource::Passwordless;
        profile.tls = false;
        profile.database = "test";

        auto admin = connectDatabase(profile);
        const auto execute = [](Database &database, const QString &sql) {
            return database.execute(sql, {}, cancellation()).error;
        };
        profile.database = "quesail_agent_" + QUuid::createUuid().toString(QUuid::Id128);
        const auto quoted = quoteIdentifier(profile.database, profile.driver);
        const auto created = execute(*admin, "CREATE DATABASE " + quoted);
        QVERIFY2(created.isEmpty(), qPrintable(created));
        const auto cleanup = qScopeGuard([&] { execute(*admin, "DROP DATABASE " + quoted); });
        auto writer = connectDatabase(profile);
        const auto create = execute(*writer, "CREATE TABLE items(id INT PRIMARY KEY, note VARCHAR(40))");
        QVERIFY2(create.isEmpty(), qPrintable(create));
        const auto seeded = execute(*writer, "INSERT INTO items VALUES (1,'before')");
        QVERIFY2(seeded.isEmpty(), qPrintable(seeded));
        const auto view = execute(*writer, "CREATE VIEW items_view AS SELECT * FROM items");
        QVERIFY2(view.isEmpty(), qPrintable(view));

        ProfileStore(workspace).save({profile});
        QJsonObject policy;
        setAgentDefaultPermission(policy, AgentPermission::DataWrite);
        saveAgentPolicy(workspace, policy);
        const AgentScope scope{profile.id, profile.database, {}};
        const auto run = [&](const QString &name, const QJsonObject &arguments) {
            return runScopedAgentTool(workspace, scope, name, arguments);
        };
        const auto select = run("quesail_select", {{"object", "items"}, {"columns", QJsonArray{"note"}},
            {"where", QJsonArray{QJsonObject{{"column","id"},{"op","eq"},{"value",1}}}}});
        QVERIFY2(select, qPrintable(select.code + " " + select.message));
        QCOMPARE(select.data.value("rows").toArray().first().toArray().first().toString(), QString("before"));
        const auto deniedView = run("quesail_query", {{"sql", "SELECT id FROM items_view"}});
        QCOMPARE(deniedView.code, QString("TABLE_NOT_SAMPLEABLE"));
        const auto deniedOutside = run("quesail_query", {{"sql", "SELECT id FROM test.items"}});
        QCOMPARE(deniedOutside.code, QString("UNSAFE_SELECT"));
        const auto count = run("quesail_query", {{"sql", "SELECT count(*) FROM items"}});
        QVERIFY2(count, qPrintable(count.code + " " + count.message));
        QCOMPARE(count.data.value("rows").toArray().first().toArray().first().toVariant().toInt(), 1);

        QProcess child;
        child.start(QStringLiteral(QUESAIL_TEST_AGENT_CLI), {"--data-dir", directory.path(), "mcp"});
        QVERIFY(child.waitForStarted(3000));
        const auto stopChild = qScopeGuard([&] {
            if (child.state() != QProcess::NotRunning) {
                child.closeWriteChannel();
                if (!child.waitForFinished(1000)) {
                    child.terminate();
                    child.waitForFinished(1000);
                }
            }
        });
        QVERIFY(send(child, {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"},
                            {"params", QJsonObject{{"protocolVersion", "2025-11-25"}}}}));
        QVERIFY(receive(child).contains("result"));
        QVERIFY(send(child, {{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}));
        const auto opened = rpcCall(child, "quesail_open_session", {{"connection", profile.id}}, 2);
        const auto session = opened.value("session").toString();
        QVERIFY2(!session.isEmpty(), qPrintable(QString::fromUtf8(QJsonDocument(opened).toJson())));
        const QJsonObject countSql{{"session", session}, {"sql", "SELECT count(*) FROM items"}};
        const auto initial = rpcCall(child, "quesail_query", countSql, 3);
        const auto initialRows = initial.value("rows").toArray();
        QVERIFY(!initialRows.isEmpty() && !initialRows.first().toArray().isEmpty());
        QCOMPARE(initialRows.first().toArray().first().toVariant().toInt(), 1);
        const auto inserted = execute(*writer, "INSERT INTO items VALUES (2,'new')");
        QVERIFY2(inserted.isEmpty(), qPrintable(inserted));
        const auto unchanged = rpcCall(child, "quesail_query", countSql, 4);
        QCOMPARE(unchanged.value("rows"), initial.value("rows"));
        const auto latest = run("quesail_query", {{"sql", "SELECT count(*) FROM items"}});
        QVERIFY2(latest, qPrintable(latest.code + " " + latest.message));
        QCOMPARE(latest.data.value("rows").toArray().first().toArray().first().toVariant().toInt(), 2);
        const auto closed = rpcCall(child, "quesail_close_session", {{"session", session}}, 5);
        QCOMPARE(closed.value("state").toString(), QString("closed"));

        const QString update = "UPDATE items SET note='after' WHERE id=1";
        QVERIFY(canExecuteAgentDirectSql(workspace, update, profile, profile.database, {}));
        QVERIFY(!canExecuteAgentDirectSql(workspace, "UPDATE items SET note='all'", profile, profile.database, {}));
        const QString ddl = "CREATE TABLE extra(id INT PRIMARY KEY)";
        QVERIFY(!canExecuteAgentDirectSql(workspace, ddl, profile, profile.database, {}));
        const auto written = execute(*writer, update);
        QVERIFY2(written.isEmpty(), qPrintable(written));

        setAgentDefaultPermission(policy, AgentPermission::FullAccess);
        saveAgentPolicy(workspace, policy);
        QVERIFY(canExecuteAgentDirectSql(workspace, ddl, profile, profile.database, {}));
        QVERIFY(!canExecuteAgentDirectSql(workspace, "CREATE TABLE test.outside(id INT)", profile, profile.database, {}));
        const auto reviewed = submitScopedAgentReview(workspace, scope, {{"sql", ddl}});
        QVERIFY2(reviewed, qPrintable(reviewed.code + " " + reviewed.message));
        const auto id = reviewed.data.value("id").toString();
        QVERIFY(!authorizeAgentReview(workspace, id, ddl, true).isEmpty());
        QVERIFY(canExecuteAgentReview(workspace, id, ddl, profile, profile.database, {}));
        const auto ranDdl = execute(*writer, ddl);
        QVERIFY2(ranDdl.isEmpty(), qPrintable(ranDdl));
        setAgentDatabaseScopes(policy, profile, {{profile.database, "schema"}});
        saveAgentPolicy(workspace, policy);
        QCOMPARE(run("quesail_query", {{"sql", "SELECT id FROM items"}}).code, QString("QUERY_NOT_ALLOWED"));
        QVERIFY(!canExecuteAgentDirectSql(workspace, update, profile, profile.database, {}));
    }

    void highGoUsesPostgresMcpPermissionsAndSchema() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto workspace = localStorePath(directory.path());
        ConnectionProfile profile;
        profile.driver = DatabaseKind::HighGo;
        profile.id = "highgo-mcp-permissions";
        profile.name = "HighGo fixture";
        profile.database = "highgo";
        ProfileStore(workspace).save({profile});

        QJsonObject policy;
        setAgentDefaultPermission(policy, AgentPermission::FullAccess);
        QCOMPARE(agentConnectionAccess(policy, profile).effective, AgentPermission::FullAccess);
        QCOMPARE(agentDatabasePermission(policy, profile, "reporting"), AgentPermission::Disabled);
        setAgentDefaultAllDatabases(policy, true);
        saveAgentPolicy(workspace, policy);

        const AgentScope scope{profile.id, "reporting", "app"};
        const auto discovered = runScopedAgentTool(workspace, scope, "quesail_connections", {});
        QVERIFY(discovered);
        const auto target = discovered.data.value("connections").toArray().first().toObject();
        QCOMPARE(target.value("driver").toString(), QString("highgo"));
        QCOMPARE(target.value("database").toString(), scope.database);
        QCOMPARE(target.value("reviewPermission").toString(), QString("full-access"));
        const auto tools = QJsonDocument(visibleAgentTools(workspace, scope)).toJson();
        QVERIFY(tools.contains("quesail_objects") && tools.contains("quesail_select") && tools.contains("quesail_query"));
        QVERIFY(tools.contains("quesail_schemas"));

        const QString ddl = "CREATE TABLE app.agent_items (id INTEGER PRIMARY KEY)";
        const QString sequence = "CREATE SEQUENCE app.agent_id_seq AS bigint START WITH 1000";
        const QString script = sequence + ";\nCREATE TABLE app.agent_team (team_id integer GENERATED BY DEFAULT AS IDENTITY, name varchar(100));";
        const auto validationError = [&](const QString &sql) {
            return agentDirectSqlError(workspace, sql, profile, scope.database, scope.schema);
        };
        const QString block = "-- fixture\nDo $demo$ BEGIN EXECUTE 'CREATE TABLE app.do_fixture (id integer)'; END; $demo$;";
        QVERIFY(validationError(block).startsWith("第 1 条 SQL · DO 匿名块"));
        QVERIFY(validationError(ddl + ";\n" + block).startsWith("第 2 条 SQL · DO 匿名块"));
        const auto approved = validationError(script);
        QVERIFY2(approved.isEmpty(), qPrintable(approved));
        const QString generatedObjects = QString::fromUtf8(R"SQL(
CREATE SEQUENCE app.demo_obj_seq START WITH 1 INCREMENT BY 1;
CREATE TABLE app.demo_obj_main (
    id bigint PRIMARY KEY DEFAULT nextval('app.demo_obj_seq'),
    code varchar(32) NOT NULL UNIQUE,
    status char(1) NOT NULL DEFAULT 'A',
    created_at timestamp NOT NULL DEFAULT current_timestamp
);
CREATE TABLE app.demo_obj_detail (
    id bigint PRIMARY KEY,
    main_id bigint NOT NULL REFERENCES app.demo_obj_main(id),
    qty integer NOT NULL DEFAULT 1
);
CREATE INDEX ix_demo_obj_detail_main_id ON app.demo_obj_detail (main_id);
COMMENT ON TABLE app.demo_obj_main IS '示例主表';
COMMENT ON COLUMN app.demo_obj_main.code IS '业务编码';
CREATE VIEW app.v_demo_obj_main AS SELECT id, code FROM app.demo_obj_main WHERE status = 'A';
CREATE FUNCTION app.fn_demo_obj_total(p_main_id bigint) RETURNS numeric
LANGUAGE sql AS $$
    SELECT coalesce(sum(d.qty), 0) FROM app.demo_obj_detail d
    WHERE d.main_id = p_main_id;
$$;
CREATE FUNCTION app.trg_demo_obj_main_bi() RETURNS trigger LANGUAGE plpgsql AS $$
BEGIN
    NEW.created_at := coalesce(NEW.created_at, current_timestamp);
    RETURN NEW;
END;
$$;
CREATE TRIGGER trg_demo_obj_main_bi BEFORE INSERT ON app.demo_obj_main
FOR EACH ROW EXECUTE FUNCTION app.trg_demo_obj_main_bi();
)SQL");
        const auto generatedError = validationError(generatedObjects);
        QVERIFY2(generatedError.isEmpty(), qPrintable(generatedError));
        auto badColumn = generatedObjects;
        badColumn.replace("sum(d.qty)", "sum(d.missing_qty)");
        const auto columnError = validationError(badColumn);
        QVERIFY2(columnError.contains("第 8 条 SQL") && columnError.contains("missing_qty"), qPrintable(columnError));
        const QString comment = "COMMENT ON TABLE app.agent_items IS 'A demo; with punctuation'";
        const QString commentedTable = ddl + ";\n" + comment;
        const QString alterSequence = "ALTER SEQUENCE app.agent_id_seq INCREMENT BY -2 CACHE 5";
        const QString materializedView = "CREATE MATERIALIZED VIEW app.agent_view AS SELECT id FROM app.agent_items";
        for (const auto &scopedSql : QStringList{commentedTable, alterSequence, materializedView,
                 "COMMENT ON COLUMN app.agent_items.id IS NULL", "COMMENT ON VIEW app.agent_view IS 'View'",
                 "COMMENT ON MATERIALIZED VIEW app.agent_view IS 'Snapshot'",
                 "COMMENT ON INDEX app.agent_index IS 'Index'", "COMMENT ON SEQUENCE app.agent_id_seq IS 'Sequence'"}) {
            const auto error = validationError(scopedSql);
            QVERIFY2(error.isEmpty(), qPrintable(scopedSql + " · " + error));
        }
        QVERIFY(validationError(ddl + "; COMMENT ON TABLE other.agent_items IS 'Outside'").contains("第 2 条 SQL · 对象超出"));
        QVERIFY(validationError("COMMENT ON COLUMN other.agent_items.id IS NULL").contains("对象超出"));
        QVERIFY(validationError("COMMENT ON TABLE agent_items IS 'Unqualified'").contains("使用当前模式限定"));
        QVERIFY(validationError("COMMENT ON SCHEMA app IS 'Schema'").contains("语句类型暂不支持"));
        QVERIFY(validationError("CREATE MATERIALIZED VIEW app.agent_view AS SELECT id FROM other.agent_items").contains("对象超出"));
        QVERIFY(validationError("ALTER SEQUENCE other.agent_id_seq INCREMENT BY 2").contains("对象超出"));
        QVERIFY(validationError("ALTER SEQUENCE app.agent_id_seq CACHE (1 + 2)").contains("必须使用数字常量"));
        QVERIFY(validationError(ddl + "; CREATE SEQUENCE other.agent_id_seq AS bigint").contains("第 2 条 SQL · 对象超出"));
        QVERIFY(validationError("CREATE SEQUENCE app.agent_id_seq AS text").contains("第 1 条 SQL · 语法校验未通过"));
        const auto malformedIndex = ddl + ";\nCREATE INDEX agent_index (id)";
        const auto malformedIndexError = validationError(malformedIndex);
        QVERIFY(malformedIndexError.contains("第 2 条 SQL"));
        QVERIFY(malformedIndexError.contains("expected 'ON'"));
        QVERIFY(malformedIndexError.contains("第 26 列"));
        QVERIFY(malformedIndexError.contains("CREATE INDEX agent_index (id)"));
        QVERIFY(validationError(ddl + ";\nCREATE INDEX agent_index ON app.agent_items (id)").isEmpty());
        const QString function = "CREATE OR REPLACE FUNCTION app.agent_total() RETURNS integer "
                                 "LANGUAGE SQL AS $$ SELECT count(*)::integer FROM app.agent_items $$";
        const QString procedure = "CREATE PROCEDURE app.agent_refresh() LANGUAGE plpgsql AS "
                                  "$$ BEGIN INSERT INTO app.agent_items VALUES (1); END; $$";
        const QString package = "CREATE PACKAGE \"app\".agent_pkg AS\n"
                                "  FUNCTION value_for_test RETURN INTEGER;\nEND agent_pkg;\n/\n";
        const QString body = "CREATE PACKAGE BODY \"app\".agent_pkg AS\n"
                             "  FUNCTION value_for_test RETURN INTEGER IS\n"
                             "  BEGIN RETURN 1; END value_for_test;\nEND agent_pkg;\n/\n";
        const QStringList addedObjects{
            function + "; CREATE VIEW app.agent_total_view AS SELECT app.agent_total() AS total",
            procedure, "DROP FUNCTION IF EXISTS app.agent_total()",
            "DROP PROCEDURE IF EXISTS app.agent_refresh()", "DROP SEQUENCE app.agent_id_seq",
            "DROP MATERIALIZED VIEW app.agent_view", "CREATE TYPE app.agent_status AS ENUM ('ready', 'done')",
            "DROP TYPE app.agent_status", "CREATE POLICY agent_policy ON app.agent_items USING (id > 0)",
            "DROP POLICY agent_policy ON app.agent_items", "CREATE SCHEMA IF NOT EXISTS app", "DROP SCHEMA app RESTRICT",
            package + body + "DROP PACKAGE BODY \"app\".agent_pkg; DROP PACKAGE \"app\".agent_pkg;",
            "CREATE SYNONYM \"app\".agent_alias FOR \"app\".agent_items", "DROP SYNONYM \"app\".agent_alias"};
        for (const auto &statement : addedObjects) {
            const auto error = validationError(statement);
            QVERIFY2(error.isEmpty(), qPrintable(statement + '\n' + error));
        }
        QString generatedPackage = package + body;
        generatedPackage.replace("\"app\".", "app.");
        generatedPackage.replace("\n/\n", "\n");
        const auto packageError = validationError(generatedPackage);
        QVERIFY2(packageError.isEmpty(), qPrintable(packageError));
        QVERIFY(validationError(generatedPackage + "DROP TABLE other.agent_items;").contains("第 3 条 SQL · 对象超出"));
        auto foreignPackage = generatedPackage;
        foreignPackage.replace("BEGIN RETURN 1;", "BEGIN DELETE FROM other.agent_items; RETURN 1;");
        QVERIFY(validationError(foreignPackage).contains("第 2 条 SQL · 对象超出"));
        QVERIFY(validationError("DROP FUNCTION app.agent_total(), other.agent_total()").contains("授权范围"));
        QVERIFY(validationError("DROP SCHEMA other CASCADE").contains("授权范围"));
        QVERIFY(validationError("DROP DATABASE reporting").contains("语句类型暂不支持"));
        QVERIFY(validationError("DROP PACKAGE \"other\".agent_pkg").contains("授权范围"));
        QVERIFY(validationError("CREATE SYNONYM \"app\".agent_alias FOR \"other\".outside").contains("授权范围"));
        auto foreignFunction = function;
        foreignFunction.replace("FROM app.agent_items", "FROM other.agent_items");
        QVERIFY(validationError(foreignFunction).contains("授权范围"));
        auto elevatedFunction = function;
        elevatedFunction.replace("LANGUAGE SQL", "SECURITY DEFINER LANGUAGE SQL");
        QVERIFY(validationError(elevatedFunction).contains("无法限定"));
        const auto routineReview = submitScopedAgentReview(workspace, scope, {{"sql", function}});
        QVERIFY2(routineReview, qPrintable(routineReview.message));
        QString oversizedScript;
        for (int i = 0; i < 13; ++i)
            oversizedScript += ddl + ";\n";
        QVERIFY(validationError(oversizedScript).contains("每次最多运行 12 条 SQL"));
        QVERIFY(canExecuteAgentDirectSql(workspace, ddl, profile, scope.database, scope.schema));
        QVERIFY(!canExecuteAgentDirectSql(workspace, ddl, profile, scope.database, "other"));
        QVERIFY(!canExecuteAgentDirectSql(workspace, "CREATE TABLE hg_audit.agent_items (id INTEGER)",
                                          profile, scope.database, "hg_audit"));
        const auto review = submitScopedAgentReview(workspace, scope, {{"sql", commentedTable}});
        QVERIFY2(review, qPrintable(review.code + " " + review.message));
        QCOMPARE(review.data.value("statements").toInt(), 2);
        const auto reviewId = review.data.value("id").toString();
        QVERIFY(!authorizeAgentReview(workspace, reviewId, commentedTable, true).isEmpty());
        QVERIFY(canExecuteAgentReview(workspace, reviewId, commentedTable, profile, scope.database, scope.schema));

        setAgentDatabaseScopes(policy, profile, {{scope.database, "data-write"}});
        saveAgentPolicy(workspace, policy);
        QVERIFY(validationError(function).contains("完全访问"));
        QVERIFY(!validationError("DROP FUNCTION app.agent_total()").isEmpty());
        QVERIFY(canExecuteAgentDirectSql(workspace, "UPDATE app.agent_items SET id=2 WHERE id=1",
                                         profile, scope.database, scope.schema));
        QVERIFY(!canExecuteAgentDirectSql(workspace, ddl, profile, scope.database, scope.schema));
        QVERIFY(validationError(sequence).contains("「数据读写」仅允许"));
        QVERIFY(validationError(comment).contains("「数据读写」仅允许"));
        QVERIFY(!canExecuteAgentReview(workspace, reviewId, commentedTable, profile, scope.database, scope.schema));
        QCOMPARE(agentDatabasePermission(policy, profile, profile.database), AgentPermission::Disabled);
        profile.readOnly = true;
        QCOMPARE(agentDatabasePermission(policy, profile, scope.database), AgentPermission::ReadOnly);
        QVERIFY(!agentSupportsWriteReview(profile));
    }

    void allDatabasesDefaultRespectsExplicitScopesAndExecutionPermission() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto workspace = localStorePath(directory.path());
        ConnectionProfile profile;
        profile.id = "default-database-scope";
        profile.driver = DatabaseKind::OceanBase;
        profile.name = "OceanBase test";
        profile.database = "oceanbase";
        ProfileStore(workspace).save({profile});
        const AgentScope scope{profile.id, "test", {}};
        const auto discover = [&] { return runScopedAgentTool(workspace, scope, "quesail_connections", {}); };
        const auto connection = [](const AgentToolResult &result) {
            return result.data.value("connections").toArray().first().toObject();
        };
        const QString ddl = "CREATE TABLE sample(id INT PRIMARY KEY)";
        QJsonObject policy;
        setAgentDefaultPermission(policy, AgentPermission::FullAccess);
        saveAgentPolicy(workspace, policy);
        QCOMPARE(discover().code, QString("DATABASE_OUT_OF_SCOPE"));
        QVERIFY(!canExecuteAgentDirectSql(workspace, ddl, profile, scope.database, scope.schema));

        setAgentDefaultAllDatabases(policy, true);
        saveAgentPolicy(workspace, policy);
        const auto listed = runAgentTool(workspace, "quesail_connections", {});
        QVERIFY(listed);
        QCOMPARE(connection(listed).value("databaseScope").toString(), QString("all"));
        const auto bound = discover();
        QVERIFY(bound);
        QCOMPARE(connection(bound).value("database").toString(), scope.database);
        QCOMPARE(connection(bound).value("permission").toString(), QString("full-access"));
        QVERIFY(canExecuteAgentDirectSql(workspace, ddl, profile, scope.database, scope.schema));
        QVERIFY(!canExecuteAgentDirectSql(workspace, "CREATE TABLE oceanbase.sample(id INT)", profile, scope.database, scope.schema));
        QCOMPARE(runScopedAgentTool(workspace, scope, "quesail_objects", {{"database", "oceanbase"}}).code, QString("SCOPE_DENIED"));

        setAgentDatabaseScopes(policy, profile, {{"test", "read-only"}});
        saveAgentPolicy(workspace, policy);
        QCOMPARE(connection(discover()).value("permission").toString(), QString("read-only"));
        QCOMPARE(agentDatabasePermission(policy, profile, profile.database), AgentPermission::Disabled);
        QVERIFY(!canExecuteAgentDirectSql(workspace, ddl, profile, scope.database, scope.schema));
        setAgentDefaultPermission(policy, AgentPermission::Disabled);
        QCOMPARE(agentDatabaseScopes(policy, profile).value("test").toString(), QString("read-only"));
        QCOMPARE(agentDatabasePermission(policy, profile, scope.database), AgentPermission::Disabled);

        setAgentDefaultPermission(policy, AgentPermission::FullAccess);
        setAgentDatabaseScopes(policy, profile, {});
        profile.readOnly = true;
        QCOMPARE(agentDatabasePermission(policy, profile, scope.database), AgentPermission::ReadOnly);
        QCOMPARE(agentReviewPermission(policy, profile, scope.database), AgentPermission::Disabled);
        ConnectionProfile redis;
        redis.driver = DatabaseKind::Redis;
        QCOMPARE(agentDatabasePermission(policy, redis, "3"), AgentPermission::FullAccess);
        QCOMPARE(agentDatabasePermission(policy, redis, "not-a-database"), AgentPermission::Disabled);
        redis.redis.mode = RedisMode::Cluster;
        QCOMPARE(agentDatabasePermission(policy, redis, "3"), AgentPermission::Disabled);
        QCOMPARE(agentDatabasePermission(policy, redis, "0"), AgentPermission::FullAccess);
    }

    void inheritedPermissionsAndReviewedSchemaScript() {
        Fixture f;
        f.create();
        auto other = f.profile;
        other.id = "other-shared-connection";
        ProfileStore(f.workspace).save({f.profile, other});
        QJsonObject policy;
        QCOMPARE(agentPermission(policy, f.profile), AgentPermission::Disabled);
        setAgentDefaultPermission(policy, AgentPermission::DataWrite);
        setAgentPermission(policy, other, AgentPermission::Disabled);
        QCOMPARE(agentConnectionPermission(policy, f.profile), AgentPermission::Inherit);
        QCOMPARE(agentPermission(policy, f.profile), AgentPermission::DataWrite);
        QCOMPARE(agentPermission(policy, other), AgentPermission::Disabled);
        saveAgentPolicy(f.workspace, policy);

        const AgentScope scope{f.profile.id, f.profile.database, "main"};
        const auto submit = [&](const QString &sql) { return submitScopedAgentReview(f.workspace, scope, {{"sql", sql}}); };
        QCOMPARE(submit("UPDATE agent_values SET note='all'").code, QString("INVALID_SQL"));
        QCOMPARE(submit("DELETE FROM agent_values WHERE 1=1").code, QString("INVALID_SQL"));
        QCOMPARE(submit("CREATE TABLE review_first(id INTEGER PRIMARY KEY)").code, QString("INVALID_SQL"));
        QVERIFY(submit("UPDATE agent_values SET note='one' WHERE id=1"));
        const auto direct = [&](const QString &sql) {
            return canExecuteAgentDirectSql(f.workspace, sql, f.profile, f.profile.database, "main");
        };
        QVERIFY(direct("UPDATE agent_values SET note='one' WHERE id=1"));
        QVERIFY(!direct("DELETE FROM agent_values WHERE 1=1"));
        QVERIFY(!direct("CREATE TABLE review_first(id INTEGER PRIMARY KEY)"));
        QCOMPARE(agentReviews(f.workspace).size(), 1);

        setAgentDefaultPermission(policy, AgentPermission::FullAccess);
        setAgentPermission(policy, other, AgentPermission::ReadOnly);
        saveAgentPolicy(f.workspace, policy);
        const auto discovered = runScopedAgentTool(f.workspace, scope, "quesail_connections", {});
        QVERIFY(discovered);
        const auto current = discovered.data.value("connections").toArray();
        QCOMPARE(current.size(), 1);
        QCOMPARE(current.first().toObject().value("id").toString(), f.profile.id);
        QCOMPARE(current.first().toObject().value("permission").toString(), QString("full-access"));
        QVERIFY(current.first().toObject().value("writeReview").toBool());
        QCOMPARE(current.first().toObject().value("maxReviewStatements").toInt(), 12);
        QCOMPARE(submit("CREATE TABLE temp.cross_scope(id INTEGER);").code, QString("INVALID_SQL"));

        const QString script =
            "CREATE TABLE review_first(id INTEGER PRIMARY KEY);\n"
            "CREATE TABLE review_second(id INTEGER PRIMARY KEY);\n"
            "CREATE TABLE review_third(id INTEGER PRIMARY KEY);\n"
            "CREATE INDEX review_lookup ON review_second(id);\n"
            "CREATE TRIGGER review_copy AFTER INSERT ON review_first BEGIN "
            "INSERT INTO review_third(id) VALUES (NEW.id); END;";
        QVERIFY(direct(script));
        const auto requested = submit(script);
        QVERIFY2(requested, qPrintable(requested.code + " " + requested.message));
        QCOMPARE(requested.data.value("statements").toInt(), 5);
        const auto id = requested.data.value("id").toString();
        const auto objects = [&] {
            return runScopedAgentTool(f.workspace, scope, "quesail_objects", {{"filter", "review_"}});
        };
        QVERIFY(objects().data.value("objects").toArray().isEmpty());
        setAgentDefaultPermission(policy, AgentPermission::ReadOnly);
        saveAgentPolicy(f.workspace, policy);
        QVERIFY(authorizeAgentReview(f.workspace, id, script, true).isEmpty());
        QVERIFY(!direct(script));
        setAgentDefaultPermission(policy, AgentPermission::FullAccess);
        saveAgentPolicy(f.workspace, policy);
        QVERIFY(!authorizeAgentReview(f.workspace, id, script, true).isEmpty());
        QVERIFY(canExecuteAgentReview(f.workspace, id, script, f.profile, f.profile.database, "main"));
        QVERIFY(canExecuteAgentReview(f.workspace, id, script, f.profile, f.profile.database, {}));
        QVERIFY(!canExecuteAgentReview(f.workspace, id, script, f.profile, f.profile.database, "temp"));
        QVERIFY(canExecuteAgentDirectSql(f.workspace, "DELETE FROM main.agent_values", f.profile, f.profile.database, "main"));
        QVERIFY(!canExecuteAgentDirectSql(f.workspace, "DELETE FROM main.agent_values", f.profile, f.profile.database, "temp"));

        QueryService service;
        QSignalSpy executed(&service, &QueryService::completed);
        QVERIFY(service.run(f.profile, script));
        QTRY_COMPARE(executed.size(), 1);
        const auto outcome = executed.first().first().value<QueryOutcome>();
        QVERIFY2(outcome.result.error.isEmpty(), qPrintable(outcome.result.error));
        QCOMPARE(outcome.executedStatements, 5);
        QCOMPARE(objects().data.value("objects").toArray().size(), 3);
        const auto indexes = runScopedAgentTool(f.workspace, scope, "quesail_table_objects", {{"object", "review_second"}, {"kind", "indexes"}});
        QVERIFY2(indexes, qPrintable(indexes.code + " " + indexes.message));
        const auto indexObjects = indexes.data.value("objects").toArray();
        QVERIFY(std::any_of(indexObjects.cbegin(), indexObjects.cend(), [](const auto &item) {
            return item.toObject().value("name") == "review_lookup";
        }));
        const auto triggers = runScopedAgentTool(f.workspace, scope, "quesail_table_objects", {{"object", "review_first"}, {"kind", "triggers"}});
        QVERIFY2(triggers, qPrintable(triggers.code + " " + triggers.message));
        const auto triggerObjects = triggers.data.value("objects").toArray();
        QVERIFY(std::any_of(triggerObjects.cbegin(), triggerObjects.cend(), [](const auto &item) {
            return item.toObject().value("name") == "review_copy";
        }));
    }

    void encryptedModelProfileAndSkillReference() {
        Fixture f;
        f.create();
        AiProfile profile;
        profile.id = "model-fixture";
        profile.name = "Model profile";
        profile.endpoint = "https://mock.example/v1/responses";
        profile.api = AiApi::OpenAiResponses;
        profile.model = "test";
        saveAiProfiles(f.workspace, {{profile}, profile.id});
        saveAiProfileSecrets(f.workspace, profile, {"test-secret-value", {{"X-Header", "secret-test-header"}}});
        const auto catalog = loadAiProfiles(f.workspace);
        QVERIFY(activeAiProfile(catalog));
        QCOMPARE(loadAiProfileSecrets(f.workspace, *activeAiProfile(catalog)).key, QByteArray("test-secret-value"));
        auto changed = profile;
        changed.endpoint = "https://another.example/v1/responses";
        QVERIFY(loadAiProfileSecrets(f.workspace, changed).key.isEmpty());
        QVERIFY(!LocalStore(f.workspace).document("ai-model-catalog-v2")->contains("test-secret-value"));

        const auto root = QDir(f.root.path()).filePath("skills");
        const auto entry = installAgentSkill(root);
        const auto skills = discoverAiSkills({root});
        QCOMPARE(skills.size(), 1);
        QVERIFY(readAiSkill(skills.first()).contains("name: quesail"));
        QVERIFY(readAiSkillFile(skills.first(), "SKILL.md").contains("name: quesail"));
        QVERIFY(readAiSkillFile(skills.first(), "../../workspace/quesail.sqlite").isEmpty());
        QVERIFY(readAiSkillFile(skills.first(), entry).isEmpty());
    }

    void schemaCatalogFixture() {
        const auto kind = databaseKindFromKey(qEnvironmentVariable("QUESAIL_AGENT_FIXTURE_DRIVER"));
        const auto port = qEnvironmentVariableIntValue("QUESAIL_AGENT_FIXTURE_PORT");
        if (!port || (kind != DatabaseKind::PostgreSQL && kind != DatabaseKind::HighGo))
            QSKIP("Set a disposable PostgreSQL or HighGo fixture with an empty CatalogCase schema.");
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto workspace = localStorePath(root.path());
        ConnectionProfile profile;
        profile.id = "catalog-fixture";
        profile.name = "Disposable catalog fixture";
        profile.driver = kind;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = "agentfixture";
        profile.user = "agentfixture";
        profile.tls = false;
        profile.credentialSource = CredentialSource::Passwordless;
        ProfileStore(workspace).save({profile});
        QJsonObject policy;
        setAgentPermission(policy, profile, AgentPermission::Schema);
        saveAgentPolicy(workspace, policy);

        const AgentScope scope{profile.id, profile.database, "catalogcase"};
        const auto list = runAgentTool(workspace, "quesail_schemas", {{"connection", profile.id}, {"filter", "CASE"}});
        QVERIFY2(list, qPrintable(list.code + ": " + list.message));
        QCOMPARE(list.data.value("database").toString(), profile.database);
        QCOMPARE(list.data.value("schemas").toArray(), QJsonArray{"CatalogCase"});
        const auto folded = runScopedAgentTool(workspace, scope, "quesail_schemas", {});
        QVERIFY2(folded, qPrintable(folded.code + ": " + folded.message));
        QCOMPARE(folded.data.value("schemas").toArray(), QJsonArray{"CatalogCase"});
        QVERIFY(folded.data.value("currentSchema").isNull());
        const AgentScope exact{profile.id, profile.database, "CatalogCase"};
        const auto matched = runScopedAgentTool(workspace, exact, "quesail_schemas", {{"filter", "%"}});
        QVERIFY2(matched, qPrintable(matched.code + ": " + matched.message));
        QCOMPARE(matched.data.value("currentSchema").toString(), exact.schema);
        QVERIFY(matched.data.value("schemas").toArray().isEmpty());
        QCOMPARE(runScopedAgentTool(workspace, exact, "quesail_schemas", {{"schema", "public"}}).code,
                 QString("SCOPE_DENIED"));
        QCOMPARE(runAgentTool(workspace, "quesail_schemas", {{"connection", profile.id}, {"database", "outside"}}).code,
                 QString("DATABASE_OUT_OF_SCOPE"));
        AgentPreferences settings;
        settings.disabledTools = {"quesail_schemas"};
        saveAgentPreferences(workspace, settings);
        QCOMPARE(runScopedAgentTool(workspace, exact, "quesail_schemas", {}).code, QString("TOOL_DISABLED"));
        QVERIFY(!QJsonDocument(visibleAgentTools(workspace, exact)).toJson().contains("quesail_schemas"));
        settings.disabledTools.clear();
        saveAgentPreferences(workspace, settings);
        setAgentPermission(policy, profile, AgentPermission::ReadOnly);
        setAgentRemoteSql(policy, profile, true);
        saveAgentPolicy(workspace, policy);
        const auto raw = runScopedAgentTool(workspace, exact, "quesail_query",
            {{"sql", "SELECT nspname FROM pg_catalog.pg_namespace"}});
        QCOMPARE(raw.code, QString("UNSAFE_SELECT"));
        QVERIFY(raw.message.contains("quesail_schemas"));
    }

    void scopedDdlExecutionFixture() {
        const auto port = qEnvironmentVariableIntValue("QUESAIL_AGENT_DDL_FIXTURE_PORT");
        if (!port)
            QSKIP("Supply a disposable PostgreSQL server with an unused agent_ddl_check schema.");
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto workspace = localStorePath(root.path());
        ConnectionProfile profile;
        profile.id = "scoped-ddl-fixture";
        profile.name = "Scoped DDL fixture";
        profile.driver = DatabaseKind::PostgreSQL;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = "postgres";
        profile.user = "postgres";
        profile.credentialSource = CredentialSource::Passwordless;
        profile.tls = false;
        ProfileStore(workspace).save({profile});
        QJsonObject policy;
        setAgentPermission(policy, profile, AgentPermission::FullAccess);
        saveAgentPolicy(workspace, policy);
        const QString schema = "agent_ddl_check";
        const QString create = "CREATE TYPE agent_ddl_check.sample_state AS ENUM ('ready');\n"
                               "CREATE SEQUENCE agent_ddl_check.sample_id;\n"
                               "CREATE OR REPLACE FUNCTION agent_ddl_check.sample_value() RETURNS integer "
                               "LANGUAGE SQL IMMUTABLE AS $$ SELECT 29 $$;\n"
                               "CREATE VIEW agent_ddl_check.sample_view AS SELECT agent_ddl_check.sample_value() AS id;\n"
                               "CREATE MATERIALIZED VIEW agent_ddl_check.sample_snapshot AS SELECT id FROM agent_ddl_check.sample_view;\n"
                               "CREATE PROCEDURE agent_ddl_check.sample_proc() LANGUAGE plpgsql AS $$ BEGIN NULL; END; $$;";
        const QString drop = "DROP PROCEDURE agent_ddl_check.sample_proc();\n"
                             "DROP MATERIALIZED VIEW agent_ddl_check.sample_snapshot;\n"
                             "DROP VIEW agent_ddl_check.sample_view;\n"
                             "DROP FUNCTION agent_ddl_check.sample_value();\n"
                             "DROP SEQUENCE agent_ddl_check.sample_id;\n"
                             "DROP TYPE agent_ddl_check.sample_state;";
        QueryService service;
        QSignalSpy executed(&service, &QueryService::completed);
        QueryExecutionOptions options;
        options.schema = schema;
        options.atomicScript = true;
        for (const auto &script : {create, drop}) {
            const auto error = agentDirectSqlError(workspace, script, profile, profile.database, schema);
            QVERIFY2(error.isEmpty(), qPrintable(error));
            QVERIFY(service.run(profile, script, {}, options));
            QTRY_COMPARE(executed.size(), 1);
            const auto outcome = executed.takeFirst().first().value<QueryOutcome>();
            QVERIFY2(outcome.result.error.isEmpty(), qPrintable(outcome.result.error));
            QCOMPARE(outcome.executedStatements, 6);
            QVERIFY(outcome.scriptCommitted);
        }
    }

    void highGoDesktopRoutineAndPackageCatalogFixture() {
        const auto port = qEnvironmentVariableIntValue("QUESAIL_TEST_HIGHGO_CATALOG_PORT");
        if (!port)
            QSKIP("Supply a disposable HighGo Oracle-mode server with the fixture_catalog objects.");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::HighGo;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = "postgres";
        profile.user = "agentfixture";
        profile.tls = false;
        const auto cancel = cancellation();
        try {
            auto db = connectDatabase(profile);
            CatalogNode folder;
            folder.database = profile.database;
            folder.schema = "fixture_catalog";
            folder.kind = "schema";
            const auto schema = loadCatalog(*db, profile, folder, cancel);
            QVERIFY2(schema.error.isEmpty(), qPrintable(schema.error));
            QVERIFY(std::any_of(schema.nodes.cbegin(), schema.nodes.cend(),
                [](const auto &node) { return node.kind == "packages"; }));
            for (const auto &entry : {qMakePair(QString("functions"), QString("read_count")),
                                      qMakePair(QString("procedures"), QString("run_count"))}) {
                folder.kind = entry.first;
                const auto list = loadCatalog(*db, profile, folder, cancel);
                QVERIFY2(list.error.isEmpty(), qPrintable(list.error));
                QCOMPARE(list.nodes.size(), 1);
                QCOMPARE(list.nodes.front().object, entry.second);
                const auto definition = readSourceDefinition(*db, profile, list.nodes.front(), cancel);
                QVERIFY(definition.exists);
                QVERIFY(definition.sql.contains(entry.second));
                QCOMPARE(definition.parameters.size(), 1);
                QCOMPARE(definition.parameters.front().name, QString("n"));
            }

            folder.kind = "packages";
            const auto packages = loadCatalog(*db, profile, folder, cancel);
            QVERIFY2(packages.error.isEmpty(), qPrintable(packages.error));
            const auto package = std::find_if(packages.nodes.cbegin(), packages.nodes.cend(),
                [](const auto &node) { return node.object == "demo_pkg"; });
            QVERIFY(package != packages.nodes.cend());
            const auto parts = loadCatalog(*db, profile, *package, cancel);
            QVERIFY2(parts.error.isEmpty(), qPrintable(parts.error));
            QCOMPARE(parts.nodes.size(), 3);
            QCOMPARE(parts.nodes[0].kind, QString("packageSpec"));
            QCOMPARE(parts.nodes[1].kind, QString("packageBody"));
            QCOMPARE(parts.nodes[2].object, QString("active_count"));
            const auto ddl = packageScript(*db, profile, *package, cancel);
            QVERIFY(ddl.contains("PACKAGE fixture_catalog.demo_pkg AUTHID DEFINER"));
            QVERIFY(ddl.contains("PACKAGE BODY fixture_catalog.demo_pkg"));
            QVERIFY(!ddl.contains("U&"));
            QVERIFY(ddl.contains("PACKAGE BODY"));
            QVERIFY(ddl.contains("RETURN 1"));

            const auto specOnly = std::find_if(packages.nodes.cbegin(), packages.nodes.cend(),
                [](const auto &node) { return node.object == "spec_only"; });
            QVERIFY(specOnly != packages.nodes.cend());
            const auto specParts = loadCatalog(*db, profile, *specOnly, cancel);
            QVERIFY2(specParts.error.isEmpty(), qPrintable(specParts.error));
            QVERIFY(std::none_of(specParts.nodes.cbegin(), specParts.nodes.cend(),
                [](const auto &node) { return node.kind == "packageBody"; }));
            QVERIFY(std::none_of(packages.nodes.cbegin(), packages.nodes.cend(),
                [](const auto &node) { return node.object == "neighbor"; }));

            DatabaseSearchRequest request;
            request.schema = folder.schema;
            request.text = "RETURN 1";
            request.scope = DatabaseSearchScope::ObjectDefinitions;
            request.objectKinds = {"package"};
            const auto search = searchDatabase(profile, request, cancel);
            QCOMPARE(search.hits.size(), 1);
            QCOMPARE(search.hits.front().node.object, QString("demo_pkg"));
            const auto mode=db->execute("SELECT current_setting('rp_compatible_level',true)",{1,4096,256},cancel);
            if (mode.rows.value(0).value(0).toString()=="oracle") {
                QVERIFY(db->execute("SET rp_compatible_level=pg",{},cancel).error.isEmpty());
                QVERIFY_EXCEPTION_THROWN(verifyPackageWriteScope(*db,profile,*package,cancel),std::runtime_error);
            }
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void highGoTablePreviewAndCatalogDdlFixture() {
        const auto port = qEnvironmentVariableIntValue("QUESAIL_TEST_HIGHGO_CATALOG_PORT");
        if (!port) QSKIP("Supply a disposable HighGo Oracle-mode server with quesail.demo_obj_detail.");
        ConnectionProfile profile;
        profile.driver=DatabaseKind::HighGo;
        profile.host="127.0.0.1";
        profile.port=port;
        profile.database="postgres";
        profile.user="agentfixture";
        profile.tls=false;
        const auto cancel=cancellation();
        try {
            auto db=connectDatabase(profile);
            CatalogNode table;
            table.database=profile.database;
            table.schema="quesail";
            table.kind="table";
            table.object=table.name="demo_obj_detail";
            DataPageRequest request;
            request.node=table;
            request.filters={{"main_id",DataFilter::Equal,1}};
            request.order={{"item_no",false}};
            const auto page=readDataPage(profile,request,cancel);
            QVERIFY2(page.error.isEmpty(),qPrintable(page.error));
            QVERIFY2(page.result.error.isEmpty(),qPrintable(page.result.error));
            QCOMPARE(page.result.rows.size(),1);
            QCOMPARE(page.result.rows.front().at(3).toInt(),3);
            QVERIFY(readCatalogDdl(*db,profile,table,CatalogDdl::Create,cancel).contains("CREATE TABLE U&\"quesail\".U&\"demo_obj_detail\""));
            QCOMPARE(readCatalogDdl(*db,profile,table,CatalogDdl::Drop,cancel),
                QString("DROP TABLE U&\"quesail\".U&\"demo_obj_detail\";"));

            auto index=table;
            index.kind="index";
            index.name="demo_detail_main";
            QVERIFY(readCatalogDdl(*db,profile,index,CatalogDdl::Create,cancel).contains("CREATE INDEX"));
            QVERIFY(readCatalogDdl(*db,profile,index,CatalogDdl::Drop,cancel).startsWith("DROP INDEX"));

            auto folder=table;
            folder.kind="functions";
            folder.object.clear();
            const auto routines=loadCatalog(*db,profile,folder,cancel);
            QVERIFY2(routines.error.isEmpty(),qPrintable(routines.error));
            QCOMPARE(routines.nodes.size(),1);
            const auto& routine=routines.nodes.front();
            QVERIFY(nodeActions(routine,true,profile.driver).contains(NodeAction::GenerateSql));
            const auto ddl=readCatalogDdl(*db,profile,routine,CatalogDdl::Create,cancel);
            QVERIFY2(ddl.contains("RETURNS numeric"),qPrintable(ddl));
            QVERIFY(readCatalogDdl(*db,profile,routine,CatalogDdl::Drop,cancel).endsWith("(p_mid bigint);"));
        } catch (const std::exception& error) {
            QFAIL(error.what());
        }
    }

    void highGoViewCatalogAndPreviewFixture() {
        const auto port = qEnvironmentVariableIntValue("QUESAIL_TEST_HIGHGO_CATALOG_PORT");
        if (!port)
            QSKIP("Supply a disposable HighGo Oracle-mode server with display_view and display_matview.");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::HighGo;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = "postgres";
        profile.user = "agentfixture";
        profile.tls = false;
        const auto cancel = cancellation();
        try {
            auto db = connectDatabase(profile);
            const QVector<QPair<QString, QString>> views{
                {"view", "display_view"}, {"materializedView", "display_matview"}};
            for (const auto &[kind, name] : views) {
                CatalogNode node;
                node.database = profile.database;
                node.schema = "fixture_catalog";
                node.kind = kind;
                node.object = name;
                const auto definition = readSourceDefinition(*db, profile, node, cancel);
                QVERIFY(definition.exists);
                QVERIFY(definition.sql.contains("U&\"fixture_catalog\".U&\"" + name + '"'));
                const bool materialized = kind == "materializedView";
                if (materialized) {
                    const auto ddl = postgresMaterializedViewScript(definition);
                    QVERIFY(ddl.contains("CREATE MATERIALIZED VIEW"));
                    QVERIFY(ddl.contains("WITH DATA"));
                    QVERIFY(ddl.contains("OWNER TO U&\"system\""));
                } else {
                    QVERIFY(definition.sql.contains("U&\"MixedCol\""));
                }

                const auto preview = db->execute(previewSql(profile, node), {2,8192,256}, cancel);
                QVERIFY2(preview.error.isEmpty(), qPrintable(preview.error));
                QCOMPARE(preview.rows.value(0).value(0).toInt(), 7);
                DataPageRequest request;
                request.node = node;
                request.filters = {{"id", DataFilter::Equal, 7}};
                request.order = {{"id", false}};
                const auto page = readDataPage(profile, request, cancel);
                QVERIFY2(page.error.isEmpty(), qPrintable(page.error));
                QVERIFY2(page.result.error.isEmpty(), qPrintable(page.result.error));
                QCOMPARE(page.result.rows.size(), 1);
                QCOMPARE(page.result.rows.front().front().toInt(), 7);
                if (!materialized)
                    QCOMPARE(page.result.rows.front().at(1).toInt(), 10);
            }
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void highGoOracleAgentCatalogFixture() {
        const auto port = qEnvironmentVariableIntValue("QUESAIL_AGENT_HIGHGO_ORACLE_PORT");
        if (!port)
            QSKIP("Supply a disposable HighGo Oracle-mode server with quesail.test and quesail.fixture_probe.");
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto workspace = localStorePath(root.path());
        ConnectionProfile profile;
        profile.id = "highgo-oracle-catalog";
        profile.name = "Disposable HighGo Oracle-mode fixture";
        profile.driver = DatabaseKind::HighGo;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = "postgres";
        profile.user = "agentfixture";
        profile.tls = false;
        ProfileStore(workspace).save({profile});
        auto runtime = profile;
        runtime.password = qEnvironmentVariable("QUESAIL_AGENT_HIGHGO_ORACLE_PASSWORD");
        QJsonObject policy;
        setAgentPermission(policy, profile, AgentPermission::ReadOnly);
        setAgentRemoteSql(policy, profile, true);
        saveAgentPolicy(workspace, policy);
        const AgentScope scope{profile.id, profile.database, "quesail"};
        const auto call = [&](const QString &tool, const QJsonObject &args = {}) {
            return runScopedAgentTool(workspace, scope, tool, args, {}, nullptr, &runtime);
        };
        const auto schemas = call("quesail_schemas");
        QVERIFY2(schemas, qPrintable(schemas.code + ": " + schemas.message));
        QCOMPARE(schemas.data.value("currentSchema").toString(), scope.schema);
        try {
            auto db = connectDatabase(runtime);
            const auto snapshot = collectMetadata(*db, runtime, scope.schema, cancellation());
            const auto table = std::find_if(snapshot.objects.cbegin(), snapshot.objects.cend(), [&scope](const auto &object) {
                return object.schema == scope.schema && object.name == "test";
            });
            QVERIFY(table != snapshot.objects.cend());
            QCOMPARE(table->columns.size(), 2);
            QVERIFY(table->columns.first().nonNullKnown);
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
        const auto objects = call("quesail_objects", {{"filter", "test"}});
        QVERIFY2(objects, qPrintable(objects.code + ": " + objects.message));
        QCOMPARE(objects.data.value("objects").toArray().size(), 1);
        const auto first = objects.data.value("objects").toArray().first().toObject();
        QCOMPARE(first.value("name").toString(), QString("test"));
        const auto context = call("quesail_context", {{"filter", "test"}});
        QVERIFY2(context, qPrintable(context.code + ": " + context.message));
        QCOMPARE(context.data.value("context").toArray().size(), 1);
        const auto described = call("quesail_describe", {{"object", "test"}});
        QVERIFY2(described, qPrintable(described.code + ": " + described.message));
        QCOMPARE(described.data.value("columns").toArray().at(1).toObject().value("name").toString(), QString("label"));
        QCOMPARE(described.data.value("knownPrimaryKey").toArray(), QJsonArray{"id"});
        const auto procedures = call("quesail_objects", {{"kind", "procedure"}, {"filter", "fixture_probe"}});
        QVERIFY2(procedures, qPrintable(procedures.code + ": " + procedures.message));
        QCOMPARE(procedures.data.value("objects").toArray().size(), 1);

        const auto raw = call("quesail_query", {{"sql", "SELECT * FROM quesail.test"}});
        QVERIFY2(raw, qPrintable(raw.code + ": " + raw.message));
        QCOMPARE(raw.data.value("rows").toArray().first().toArray().first().toString(), QString("7"));
        QCOMPARE(call("quesail_query", {{"sql", "SELECT * FROM \"OTHER_SCHEMA\".test"}}).code,
                 QString("UNSAFE_SELECT"));
        const auto sample = call("quesail_sample", {{"object", "test"}, {"columns", QJsonArray{"label"}}});
        QVERIFY2(sample, qPrintable(sample.code + ": " + sample.message));
        QCOMPARE(sample.data.value("rows").toArray().first().toArray().first().toString(), QString("fixture"));
        const auto select = call("quesail_select", {{"object", "test"}, {"columns", QJsonArray{"label"}},
            {"where", QJsonArray{QJsonObject{{"column", "id"}, {"op", "eq"}, {"value", 7}}}}});
        QVERIFY2(select, qPrintable(select.code + ": " + select.message));
        QCOMPARE(select.data.value("rows").toArray().first().toArray().first().toString(), QString("fixture"));
    }

    void remoteSamplingFixture() {
        const auto kind = databaseKindFromKey(qEnvironmentVariable("QUESAIL_AGENT_FIXTURE_DRIVER"));
        const auto port = qEnvironmentVariableIntValue("QUESAIL_AGENT_FIXTURE_PORT");
        if (!port || (kind != DatabaseKind::PostgreSQL && kind != DatabaseKind::HighGo &&
                      kind != DatabaseKind::MySQL && kind != DatabaseKind::MariaDB))
            QSKIP("Set the fixture driver and localhost port to test a disposable server.");
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto workspace = localStorePath(root.path());
        ConnectionProfile p;
        p.id = "remote-fixture";
        p.name = "Disposable server fixture";
        p.driver = kind;
        p.host = "127.0.0.1";
        p.port = port;
        p.database = "agentfixture";
        p.user = "agentfixture";
        p.credentialSource = CredentialSource::LocalEncrypted;
        p.savePassword = true;
        p.password = qEnvironmentVariable("QUESAIL_AGENT_FIXTURE_PASSWORD");
        p.tls = false;
        ProfileStore(workspace).save({p});
        QJsonObject policy;
        setAgentPermission(policy, p, AgentPermission::ReadOnly);
        saveAgentPolicy(workspace, policy);
        QJsonObject sample{{"connection", p.id}, {"object", "agent_values"},
                           {"columns", QJsonArray{"label"}}, {"limit", 1}};
        const auto result = runAgentTool(workspace, "quesail_sample", sample);
        QVERIFY2(result, qPrintable(result.code + ": " + result.message));
        QCOMPARE(result.data.value("rows").toArray().size(), 1);
        QCOMPARE(result.data.value("truncated").toBool(), true);

        const auto objects = runAgentTool(workspace, "quesail_objects", {{"connection", p.id}, {"filter", "agent_values"}});
        QVERIFY2(objects, qPrintable(objects.code + ": " + objects.message));
        QCOMPARE(objects.data.value("objects").toArray().size(), 1);

        const auto raw = runAgentTool(workspace, "quesail_query",
                                      {{"connection", p.id}, {"sql", "SELECT 1"}});
        QCOMPARE(raw.code, QString("QUERY_UNSUPPORTED"));
        const QJsonObject aggregate{{"connection", p.id}, {"object", "agent_values"},
            {"metrics", QJsonArray{QJsonObject{{"function", "count"}, {"alias", "total"}}}},
            {"where", QJsonArray{QJsonObject{{"column", "label"}, {"op", "eq"}, {"value", "second"}}}}};
        const auto counts = runAgentTool(workspace, "quesail_select", aggregate);
        QVERIFY2(counts, QJsonDocument(counts.json()).toJson().constData());
        QCOMPARE(counts.data.value("rows").toArray().at(0).toArray().at(0).toVariant().toInt(), 1);
        QCOMPARE(counts.data.value("parameters").toArray(), QJsonArray{"second"});
        setAgentRemoteSql(policy, p, true);
        saveAgentPolicy(workspace, policy);
        if (kind == DatabaseKind::HighGo) {
            auto systemSample = sample;
            systemSample.insert("schema", "hg_audit");
            systemSample.insert("object", "mcp_system_probe");
            QCOMPARE(runAgentTool(workspace, "quesail_sample", systemSample).code, QString("SCOPE_DENIED"));
            QCOMPARE(runAgentTool(workspace, "quesail_query", {{"connection", p.id},
                {"sql", "SELECT * FROM hg_audit.mcp_system_probe"}}).code, QString("UNSAFE_SELECT"));
        }
        const auto select = runAgentTool(workspace, "quesail_query", {{"connection", p.id},
            {"sql", "SELECT count(*) AS total FROM agent_values a JOIN agent_values b ON a.id = b.id WHERE a.id > 0"}});
        QVERIFY2(select, QJsonDocument(select.json()).toJson().constData());
        QCOMPARE(select.data.value("rows").toArray().at(0).toArray().at(0).toVariant().toInt(), 2);
        for (const QString forbidden : {QString("SELECT * FROM agent_view"), QString("SELECT 1; DELETE FROM agent_values"),
                 QString("SELECT load_file('/tmp/test')"), QString("SELECT pg_sleep(1)"), QString("SELECT id FROM agent_values FOR UPDATE")}) {
            const auto denied = runAgentTool(workspace, "quesail_query", {{"connection", p.id}, {"sql", forbidden}});
            QVERIFY2(!denied, qPrintable(forbidden));
        }
        AgentReadSession session;
        const QJsonObject target{{"connection", p.id}};
        const auto opened = runAgentTool(workspace, "quesail_open_session", target, {}, &session);
        QVERIFY2(opened, QJsonDocument(opened.json()).toJson().constData());
        auto writer = connectDatabase(p);
        const auto inserted = writer->execute("INSERT INTO agent_values VALUES (3, 'after snapshot')", {}, cancellation());
        QVERIFY2(inserted.error.isEmpty(), qPrintable(inserted.error));
        const QJsonObject count{{"connection", p.id}, {"sql", "SELECT count(*) FROM agent_values"}};
        const auto pinned = runAgentTool(workspace, "quesail_query", count, {}, &session);
        QVERIFY2(pinned, QJsonDocument(pinned.json()).toJson().constData());
        QCOMPARE(pinned.data.value("rows").toArray().at(0).toArray().at(0).toVariant().toInt(), 2);
        const auto latest = runAgentTool(workspace, "quesail_query", count);
        QVERIFY2(latest, QJsonDocument(latest.json()).toJson().constData());
        QCOMPARE(latest.data.value("rows").toArray().at(0).toArray().at(0).toVariant().toInt(), 3);
        setAgentDatabaseScopes(policy, p, {{"agentfixture", "schema"}});
        saveAgentPolicy(workspace, policy);
        QCOMPARE(runAgentTool(workspace, "quesail_select", aggregate).code, QString("QUERY_NOT_ALLOWED"));
        auto outside = aggregate;
        outside.insert("database", "outside");
        QCOMPARE(runAgentTool(workspace, "quesail_select", outside).code, QString("DATABASE_OUT_OF_SCOPE"));
        setAgentDatabaseScopes(policy, p, {});
        saveAgentPolicy(workspace, policy);
        sample.insert("columns", QJsonArray{"missing_column"});
        QCOMPARE(runAgentTool(workspace, "quesail_sample", sample).code, QString("COLUMN_NOT_SAMPLEABLE"));
        sample.insert("columns", QJsonArray{"label"});
        sample.insert("object", "agent_view");
        QCOMPARE(runAgentTool(workspace, "quesail_sample", sample).code, QString("TABLE_NOT_SAMPLEABLE"));
    }

    void documentToolsFixture() {
        const auto kind = databaseKindFromKey(qEnvironmentVariable("QUESAIL_AGENT_FIXTURE_DRIVER"));
        const auto port = qEnvironmentVariableIntValue("QUESAIL_AGENT_FIXTURE_PORT");
        if (!port || (kind != DatabaseKind::Redis && kind != DatabaseKind::MongoDb))
            QSKIP("Set a disposable Redis or MongoDB fixture.");
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto workspace = localStorePath(root.path());
        ConnectionProfile profile;
        profile.id = "document-fixture";
        profile.name = "Document fixture";
        profile.driver = kind;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = kind == DatabaseKind::Redis ? "0" : "agentfixture";
        profile.credentialSource = CredentialSource::Passwordless;
        profile.tls = false;
        ProfileStore(workspace).save({profile});
        QJsonObject policy;
        setAgentPermission(policy, profile, AgentPermission::ReadOnly);
        saveAgentPolicy(workspace, policy);
        const auto result = kind == DatabaseKind::Redis ?
            runAgentTool(workspace, "quesail_redis_read", {{"connection", profile.id}, {"key", "test-key"}}) :
            runAgentTool(workspace, "quesail_mongo_find", {{"connection", profile.id}, {"object", "test"},
                  {"fields", QJsonArray{"value"}}, {"equals", QJsonObject{{"value", "fixture-value"}}}});
        QVERIFY2(result, QJsonDocument(result.json()).toJson().constData());
        QVERIFY(QJsonDocument(result.data).toJson().contains("fixture-value"));
        if (kind == DatabaseKind::MongoDb) {
            QVERIFY(!QJsonDocument(result.data).toJson().contains("fixture-private"));
            const auto deniedFilter = runAgentTool(workspace, "quesail_mongo_find", {{"connection", profile.id},
                {"object", "test"}, {"fields", QJsonArray{"value"}},
                {"equals", QJsonObject{{"value", QJsonObject{{"$ne", "absent"}}}}}});
            QCOMPARE(deniedFilter.code, QString("INVALID_FILTER"));
        }
        const auto collection = kind == DatabaseKind::Redis ? QString("quesail_redis_scan") : QString("quesail_mongo_collections");
        const auto listed = runAgentTool(workspace, collection, {{"connection", profile.id}});
        QVERIFY2(listed, QJsonDocument(listed.json()).toJson().constData());
        QVERIFY(!listed.data.value("rows").toArray().isEmpty());
        const auto denied = runAgentTool(workspace, collection, {{"connection", profile.id}, {"database", "unshared"}});
        QCOMPARE(denied.code, QString("DATABASE_OUT_OF_SCOPE"));
    }

    void desktopBridgeFixture() {
        const auto desktop = qEnvironmentVariable("QUESAIL_AGENT_FIXTURE_DESKTOP");
        if (desktop.isEmpty())
            QSKIP("Supply the Quesail desktop executable to test the local desktop bridge.");
        const auto cli = qEnvironmentVariable("QUESAIL_AGENT_FIXTURE_CLI", QString::fromUtf8(QUESAIL_TEST_AGENT_CLI));
        Fixture f;
        f.create();
        f.grant(AgentPermission::ReadOnly);
        AgentPreferences preferences;
        preferences.desktopControls = true;
        saveAgentPreferences(f.workspace, preferences);
        QProcess window;
        window.start(desktop, {"--data-dir", f.directory, "--no-auto-connect"});
        QVERIFY(window.waitForStarted(3000));
        const auto shutdown = qScopeGuard([&window] {
            if (window.state() == QProcess::NotRunning)
                return;
            window.terminate();
            if (!window.waitForFinished(2000)) {
                window.kill();
                window.waitForFinished(2000);
            }
        });
        const auto invoke = [&](const QStringList &arguments, const QByteArray &input = {}) {
            QProcess child;
            child.start(cli, QStringList{"--data-dir", f.directory, "--connection", f.profile.id} + arguments);
            if (!child.waitForStarted(3000))
                return QJsonObject{};
            if (!input.isEmpty())
                child.write(input);
            child.closeWriteChannel();
            if (!child.waitForFinished(6000))
                return QJsonObject{};
            return QJsonDocument::fromJson(child.exitCode() == 0 ? child.readAllStandardOutput() :
                                                                   child.readAllStandardError()).object();
        };
        QJsonObject draft;
        for (int retry = 0; retry < 12; ++retry) {
            draft = invoke({"open-sql"}, "UPDATE agent_values SET note = 'draft' WHERE id = 1");
            if (draft.value("opened").toBool() || draft.value("error").toObject().value("code") != "DESKTOP_UNAVAILABLE")
                break;
            QTest::qWait(250);
        }
        QVERIFY2(draft.value("opened").toBool(), QJsonDocument(draft).toJson().constData());
        const auto object = invoke({"open", "--schema", "main", "--object", "agent_values"});
        QVERIFY2(object.value("opened").toBool(), QJsonDocument(object).toJson().constData());
        const auto existing = runAgentTool(f.workspace, "quesail_query", {{"connection", f.profile.id},
            {"sql", "SELECT note FROM agent_values WHERE id = 1"}});
        QVERIFY(existing);
        QVERIFY(existing.data.value("rows").toArray().first().toArray().first().isNull());
        f.grant(AgentPermission::Disabled);
        const auto revoked = invoke({"open-sql"}, "SELECT 1");
        QVERIFY(QJsonDocument(revoked).toJson().contains("ACCESS_DENIED"));
    }

    void configurationAndSkill() {
        QTemporaryDir installed;
        QVERIFY(installed.isValid());
        const auto mounted = installAgentSkill(installed.path());
        QCOMPARE(installAgentSkill(installed.path()), mounted);
        QFile file(mounted);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(file.readAll().contains("name: quesail"));
        file.close();
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(file.write("custom"), qint64(6));
        file.close();
        QVERIFY_EXCEPTION_THROWN(installAgentSkill(installed.path()), std::runtime_error);

        const auto codex = agentCodexConfig("/my path/quesail-cli", "/data dir");
        QVERIFY(codex.contains("[mcp_servers.quesail]"));
        QVERIFY(codex.contains("command = \"/my path/quesail-cli\""));
        QVERIFY(codex.contains("\"--data-dir\",\"/data dir\",\"mcp\""));
    }

    void modelStreamingSeparatesEnvelopeFromReplySize() {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        const auto frame = [](const QJsonObject &delta, const QString &reason = {}) {
            QJsonObject choice{{"delta", delta}};
            if (!reason.isEmpty())
                choice.insert("finish_reason", reason);
            const QJsonObject event{{"id", QString(160, 'f')}, {"choices", QJsonArray{choice}}};
            return "data: " + QJsonDocument(event).toJson(QJsonDocument::Compact) + "\n\n";
        };
        const auto tool = [](const QString &arguments) {
            return QJsonObject{{"tool_calls", QJsonArray{QJsonObject{{"index", 0}, {"id", "fixture-call"},
                {"function", QJsonObject{{"name", "quesail_query"}, {"arguments", arguments}}}}}}};
        };
        const QString arguments = R"({"sql":"SELECT 1"})";
        constexpr int repeatedFrames = 6000;
        QByteArray body = frame({{"content", "x"}}).repeated(repeatedFrames) +
            frame(tool(arguments), "tool_calls") + "data: [DONE]\n\n";
        QVERIFY(body.size() > 1024 * 1024);
        connect(&server, &QTcpServer::newConnection, &server, [&] {
            auto *socket = server.nextPendingConnection();
            const auto received = std::make_shared<QByteArray>();
            connect(socket, &QTcpSocket::readyRead, socket, [&, socket, received] {
                received->append(socket->readAll());
                const auto start = received->indexOf("\r\n\r\n");
                if (start < 0 || received->size() < start + 4 + httpHeader(*received, "content-length").toInt())
                    return;
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nContent-Length: " +
                              QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
        AiCompletion client;
        QSignalSpy replies(&client, &AiCompletion::replied);
        QSignalSpy failures(&client, &AiCompletion::failed);
        AiModelRequest model;
        model.endpoint = aiCompletionEndpoint(QString("http://127.0.0.1:%1/v1").arg(server.serverPort()));
        model.model = "fixture";
        model.stream = true;
        const auto messages = aiAssistantMessages({{"question", "Streaming fixture"}});
        client.send(model, messages);
        QTRY_COMPARE(replies.size(), 1);
        QCOMPARE(failures.size(), 0);
        const auto response = replies.first().first().toJsonObject();
        QCOMPARE(response.value("content").toString(), QString(repeatedFrames, 'x'));
        QCOMPARE(response.value("tool_calls").toArray().first().toObject().value("function").toObject()
                    .value("arguments").toString(), arguments);

        const auto oversized = QStringLiteral("{\"sql\":\"") + QString(1024 * 1024, 'x') + QStringLiteral("\"}");
        body = frame(tool(oversized), "tool_calls") + "data: [DONE]\n\n";
        client.send(model, messages);
        QTRY_COMPARE(failures.size(), 1);
        QCOMPARE(replies.size(), 1);
        QVERIFY(failures.first().first().toString().contains("正文或工具参数"));
    }

    void streamingResponsesCountsRepeatedTextOnlyOnce() {
        const QString text(640 * 1024, 'x');
        const auto frame = [](const QJsonObject &event) {
            return "data: " + QJsonDocument(event).toJson(QJsonDocument::Compact) + "\n\n";
        };
        AiStreamReply parser(AiApi::OpenAiResponses);
        QCOMPARE(parser.append(frame({{"type", "response.output_text.delta"}, {"delta", text}})), text);
        const QJsonObject item{{"type", "output_text"}, {"text", text}};
        const QJsonObject message{{"type", "message"}, {"content", QJsonArray{item}}};
        const QJsonObject response{{"status", "completed"}, {"output", QJsonArray{message}}};
        parser.append(frame({{"type", "response.completed"}, {"response", response}}));
        parser.finish();
        QVERIFY2(parser.error().isEmpty(), qPrintable(parser.error()));
        QCOMPARE(parser.message().value("content").toString(), text);
    }

    void streamingProtocolReassemblesProviderEvents() {
        const auto feed = [](AiStreamReply &parser, const QByteArray &events) {
            QString text;
            for (qsizetype offset = 0; offset < events.size(); offset += 7)
                text += parser.append(events.mid(offset, 7));
            return text + parser.finish();
        };

        AiStreamReply chat(AiApi::ChatCompletions);
        QCOMPARE(feed(chat, "data: {\"choices\":[{\"delta\":{\"content\":\"查询结果\"}}]}\r\n\r\n"
            "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"call\","
            "\"function\":{\"name\":\"quesail_query\",\"arguments\":\"{\\\"sql\\\":\"}}]}}]}\n\n"
            "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"function\":{"
            "\"arguments\":\"\\\"SELECT 1\\\"}\"}}]},\"finish_reason\":\"tool_calls\"}]}\n\n"
            "data: {\"choices\":[],\"usage\":{\"prompt_tokens\":41,\"completion_tokens\":12}}\n\n"
            "data: [DONE]\n\n"), QString("查询结果"));
        QVERIFY(chat.error().isEmpty());
        const auto call = chat.message().value("tool_calls").toArray().first().toObject();
        QCOMPARE(call.value("function").toObject().value("arguments").toString(), QString("{\"sql\":\"SELECT 1\"}"));
        QCOMPARE(chat.message().value("usage").toObject().value("input").toInt(), 41);

        AiStreamReply responses(AiApi::OpenAiResponses);
        QCOMPARE(feed(responses, "event: response.output_text.delta\ndata: {\"delta\":\"First \"}\n\n"
            "data: {\"type\":\"response.output_text.delta\",\"delta\":\"second\"}\n\n"
            "data: {\"type\":\"response.completed\",\"response\":{\"status\":\"completed\",\"output\":["
            "{\"type\":\"message\",\"content\":[{\"type\":\"output_text\",\"text\":\"First second\"}]}],"
            "\"usage\":{\"input_tokens\":61,\"output_tokens\":14}}}\n\n"),
            QString("First second"));
        QCOMPARE(responses.message().value("content").toString(), QString("First second"));
        QCOMPARE(responses.message().value("usage").toObject().value("output").toInt(), 14);

        AiStreamReply anthropic(AiApi::AnthropicMessages);
        QCOMPARE(feed(anthropic, "data: {\"type\":\"message_start\",\"message\":{\"usage\":{\"input_tokens\":35}}}\n\n"
            "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n"
            "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"Done.\"}}\n\n"
            "data: {\"type\":\"content_block_stop\",\"index\":0}\n\n"
            "data: {\"type\":\"message_delta\",\"usage\":{\"output_tokens\":8}}\n\n"
            "data: {\"type\":\"message_stop\"}\n\n"), QString("Done."));
        QCOMPARE(anthropic.message().value("content").toString(), QString("Done."));
        QCOMPARE(anthropic.message().value("usage").toObject().value("input").toInt(), 35);
        QCOMPARE(anthropic.message().value("usage").toObject().value("output").toInt(), 8);

        AiStreamReply interrupted(AiApi::ChatCompletions);
        QCOMPARE(feed(interrupted, "data: {\"choices\":[{\"delta\":{\"content\":\"Partial\"}}]}\n\n"), QString("Partial"));
        QVERIFY(!interrupted.error().isEmpty());
        QVERIFY(interrupted.message().isEmpty());
    }

    void scopedAgentCompactsOversizedToolExchangeWithReceipt() {
        Fixture f;
        f.create();
        f.grant(AgentPermission::FullAccess);
        const AgentScope scope{f.profile.id, f.profile.database, "main"};
        QTcpServer model;
        QVERIFY(model.listen(QHostAddress::LocalHost));
        QVector<QJsonObject> requests;
        installModelFixture(model, [&](const QByteArray &, const QJsonObject &body) -> QJsonObject {
            requests.append(body);
            QJsonObject message{{"content", "The earlier execution outcome was uncertain."}};
            if (requests.size() <= 2) {
                const auto args = requests.size() == 1 ? R"({"sql":"SELECT 1"})" : R"({"sql":"SELECT 2"})";
                const QJsonObject function{{"name", AiAgent::executeSqlTool}, {"arguments", args}};
                const QJsonObject call{{"id", QString("execution-%1").arg(requests.size())},
                                       {"type", "function"}, {"function", function}};
                message = {{"tool_calls", QJsonArray{call}}};
            }
            return {{"choices", QJsonArray{QJsonObject{{"message", message}}}}};
        });
        auto messages = aiAssistantMessages({{"question", QString(8000, 'q')}}, true);
        AiModelRequest request;
        request.endpoint = aiCompletionEndpoint(QString("http://127.0.0.1:%1/v1").arg(model.serverPort()));
        request.model = "fixture";
        request.outputTokens = 256;
        // Leave room for the execution tool, a compact receipt and a denied retry, but not the full error.
        const auto budget = QJsonDocument(messages).toJson(QJsonDocument::Compact).size() +
            QJsonDocument(visibleAgentTools(f.workspace, scope)).toJson(QJsonDocument::Compact).size() + 3600;
        request.contextTokens = int((budget + 2) / 3) + request.outputTokens;
        AiAgent agent;
        QSignalSpy completed(&agent, &AiAgent::completed);
        QSignalSpy failures(&agent, &AiAgent::failed);
        QSignalSpy steps(&agent, &AiAgent::stepStarted);
        int executions = 0;
        agent.start(f.workspace, scope, request, messages, 8, {}, {}, false,
            [&executions](const QString &, AiAgent::SqlCompletion complete) {
                ++executions;
                complete({{{"state", "failed"}, {"dispatched", true}, {"rolledBack", true},
                           {"executionUnknown", true}, {"committed", false},
                           {"failedStatement", 2}, {"rows", QJsonArray{"private-row-fixture"}},
                           {"detail", QStringLiteral("Original database error. ") + QString(7000, 'v')}}, {}, {}}, true);
            });
        QTRY_VERIFY(completed.size() + failures.size() > 0);
        if (!failures.isEmpty())
            QFAIL(qPrintable(failures.first().first().toString()));
        QCOMPARE(completed.size(), 1);
        QCOMPARE(requests.size(), 3);
        QCOMPARE(executions, 1);
        QCOMPARE(steps.at(1).at(2).toBool(), true);
        const auto nextMessages = requests.at(1).value("messages").toArray();
        QCOMPARE(nextMessages.size(), 2);
        const auto summary = nextMessages.first().toObject().value("content").toString();
        QVERIFY(summary.contains("sqlExecutionReceipt"));
        QVERIFY(summary.contains("\"rolledBack\":true"));
        QVERIFY(summary.contains("\"failedStatement\":2"));
        QVERIFY(summary.contains("\"canRetry\":false"));
        QVERIFY(!summary.contains("private-row-fixture"));
        QVERIFY(summary.contains("Original database error."));
        QVERIFY(!summary.contains(QString(680, 'v')));
        const auto lastTool = requests.last().value("messages").toArray().last().toObject();
        const auto denied = QJsonDocument::fromJson(lastTool.value("content").toString().toUtf8()).object();
        QCOMPARE(denied.value("error").toObject().value("code").toString(), QString("SQL_ALREADY_DISPATCHED"));
    }

    void scopedAgentCompactsRejectedSqlAttemptsBeforeRetry() {
        Fixture f;
        f.create();
        f.grant(AgentPermission::FullAccess);
        QTcpServer model;
        QVERIFY(model.listen(QHostAddress::LocalHost));
        const QStringList scripts{
            QStringLiteral("SELECT 'oversized-sql-marker") + QString(44000, 'x') + "'",
            QStringLiteral("SELECT 'first-correction-marker'"),
            QStringLiteral("SELECT 'latest-correction-marker'")};
        QVector<QJsonObject> requests;
        installModelFixture(model, [&](const QByteArray &, const QJsonObject &body) -> QJsonObject {
            const auto index = requests.size();
            requests.append(body);
            QJsonObject message{{"content", "The SQL draft needs changes."}};
            if (index < scripts.size()) {
                const auto args = QJsonDocument(QJsonObject{{"sql", scripts.at(index)}}).toJson(QJsonDocument::Compact);
                const QJsonObject function{{"name", AiAgent::executeSqlTool}, {"arguments", QString::fromUtf8(args)}};
                const QJsonObject call{{"id", QString("attempt-%1").arg(index)}, {"type", "function"},
                                       {"function", function}};
                message = {{"tool_calls", QJsonArray{call}}};
            }
            return {{"choices", QJsonArray{QJsonObject{{"message", message}}}}};
        });
        AiAgent agent;
        QSignalSpy completed(&agent, &AiAgent::completed);
        QSignalSpy failures(&agent, &AiAgent::failed);
        QSignalSpy steps(&agent, &AiAgent::stepStarted);
        int attempts = 0;
        const auto endpoint = aiCompletionEndpoint(QString("http://127.0.0.1:%1/v1").arg(model.serverPort()));
        agent.start(f.workspace, {f.profile.id, f.profile.database, "main"}, {AiApi::ChatCompletions, endpoint, "fixture"},
                    aiAssistantMessages({{"question", "Try the selected SQL."}}, true), 3, {}, {}, false,
                    [&](const QString &statement, AiAgent::SqlCompletion complete) {
            QCOMPARE(statement, scripts.at(attempts));
            switch (++attempts) {
            case 1:
                complete({{}, "SQL_BATCH_BYTES_EXCEEDED", "Configured limit is 12000 bytes."}, false);
                break;
            case 2:
                complete({{}, "SQL_PREFLIGHT_REJECTED", "Statement type is unsupported."}, false);
                break;
            case 3:
                complete({{}, "SQL_PREFLIGHT_REJECTED", "Use a schema-qualified name."}, false);
                break;
            }
        });
        QTRY_COMPARE(completed.size(), 1);
        QCOMPARE(failures.size(), 0);
        QCOMPARE(requests.size(), 4);
        QCOMPARE(steps.at(1).at(2).toBool(), true);
        QCOMPARE(steps.last().at(2).toBool(), true);
        const auto afterOversized = QJsonDocument(requests.at(1)).toJson(QJsonDocument::Compact);
        QVERIFY(!afterOversized.contains("oversized-sql-marker"));
        QVERIFY(afterOversized.contains("Configured limit is 12000 bytes."));
        const auto afterFirstCorrection = QJsonDocument(requests.at(2)).toJson(QJsonDocument::Compact);
        QVERIFY(afterFirstCorrection.contains("first-correction-marker"));
        const auto afterLastCorrection = QJsonDocument(requests.last()).toJson(QJsonDocument::Compact);
        QVERIFY(!afterLastCorrection.contains("first-correction-marker"));
        QVERIFY(afterLastCorrection.contains("Statement type is unsupported."));
        QVERIFY(afterLastCorrection.contains("latest-correction-marker"));
        QVERIFY(afterLastCorrection.contains("Use a schema-qualified name."));
    }

    void scopedAgentRecoversFromOversizedToolBatch() {
        Fixture f;
        f.create();
        f.grant(AgentPermission::ReadOnly);
        QTcpServer model;
        QVERIFY(model.listen(QHostAddress::LocalHost));
        QVector<QJsonObject> requests;
        const auto calls = [](int first, int last, const QString &prefix) {
            QJsonArray result;
            for (int number = first; number <= last; ++number) {
                const auto sql = QString("SELECT %1 AS sample").arg(number);
                const auto args = QJsonDocument(QJsonObject{{"sql", sql}}).toJson(QJsonDocument::Compact);
                const QJsonObject function{{"name", "quesail_query"}, {"arguments", QString::fromUtf8(args)}};
                result.append(QJsonObject{{"id", prefix + QString::number(number)}, {"type", "function"},
                                          {"function", function}});
            }
            return result;
        };
        installModelFixture(model, [&](const QByteArray &, const QJsonObject &body) -> QJsonObject {
            requests.append(body);
            QJsonObject message{{"content", "All requested reads completed."}};
            if (requests.size() == 1)
                message = {{"tool_calls", calls(1, 8, "original-")}};
            if (requests.size() == 2)
                message = {{"tool_calls", calls(5, 8, "retry-")}};
            return {{"choices", QJsonArray{QJsonObject{{"message", message}}}}};
        });
        AiAgent agent;
        QSignalSpy completed(&agent, &AiAgent::completed);
        QSignalSpy failures(&agent, &AiAgent::failed);
        QSignalSpy tools(&agent, &AiAgent::toolFinished);
        QSignalSpy steps(&agent, &AiAgent::stepStarted);
        const auto endpoint = aiCompletionEndpoint(QString("http://127.0.0.1:%1/v1").arg(model.serverPort()));
        agent.start(f.workspace, {f.profile.id, f.profile.database, "main"}, {AiApi::ChatCompletions, endpoint, "fixture"},
                    aiAssistantMessages({{"question", "Read eight independent values."}}, true), 2);
        QTRY_COMPARE(completed.size(), 1);
        QCOMPARE(failures.size(), 0);
        QCOMPARE(steps.size(), 3);
        QCOMPARE(steps.last().at(1).toInt(), 3);
        QCOMPARE(requests.size(), 3);
        QCOMPARE(tools.size(), 12);
        for (qsizetype index = 0; index < tools.size(); ++index) {
            const auto result = tools.at(index).at(1).toJsonObject();
            if (index >= 4 && index < 8) {
                QCOMPARE(result.value("error").toObject().value("code").toString(), QString("TOOL_BATCH_LIMIT"));
            } else {
                const auto rows = result.value("rows").toArray();
                QVERIFY2(!rows.isEmpty(), QJsonDocument(result).toJson(QJsonDocument::Compact).constData());
                const auto row = rows.first().toArray();
                QCOMPARE(row.size(), 1);
                const auto expected = index < 4 ? index + 1 : index - 3;
                QCOMPARE(row.first().toString(), QString::number(expected));
            }
        }
        QStringList returnedIds;
        for (const auto &entry : requests.at(1).value("messages").toArray()) {
            const auto message = entry.toObject();
            if (message.value("role") == "tool")
                returnedIds.append(message.value("tool_call_id").toString());
        }
        QCOMPARE(returnedIds, (QStringList{"original-1", "original-2", "original-3", "original-4",
                                           "original-5", "original-6", "original-7", "original-8"}));
    }

    void scopedAgentRequestsSeparateSqlCallAfterMixedBatch() {
        Fixture f;
        f.create();
        f.grant(AgentPermission::FullAccess);
        QTcpServer model;
        QVERIFY(model.listen(QHostAddress::LocalHost));
        constexpr auto sql = "SELECT 1";
        const auto call = [](const QString &id, const QString &name, const QJsonObject &args) {
            const auto encoded = QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact));
            const QJsonObject function{{"name", name}, {"arguments", encoded}};
            return QJsonObject{{"id", id}, {"type", "function"}, {"function", function}};
        };
        const QJsonObject args{{"sql", sql}};
        int requests = 0;
        installModelFixture(model, [&](const QByteArray &, const QJsonObject &) -> QJsonObject {
            QJsonObject message{{"content", "Execution completed."}};
            if (++requests == 1) {
                const QJsonArray mixed{
                    call("connections", "quesail_connections", {}),
                    call("read-one", "quesail_query", args),
                    call("read-two", "quesail_query", {{"sql", "SELECT 2"}}),
                    call("read-three", "quesail_query", {{"sql", "SELECT 3"}}),
                    call("mixed-sql", AiAgent::executeSqlTool, args)};
                message = {{"tool_calls", mixed}};
            } else if (requests == 2) {
                message = {{"tool_calls", QJsonArray{call("separate-sql", AiAgent::executeSqlTool, args)}}};
            }
            return {{"choices", QJsonArray{QJsonObject{{"message", message}}}}};
        });
        AiAgent agent;
        QSignalSpy completed(&agent, &AiAgent::completed);
        QSignalSpy failures(&agent, &AiAgent::failed);
        QSignalSpy tools(&agent, &AiAgent::toolFinished);
        int executions = 0;
        const auto endpoint = aiCompletionEndpoint(QString("http://127.0.0.1:%1/v1").arg(model.serverPort()));
        agent.start(f.workspace, {f.profile.id, f.profile.database, "main"}, {AiApi::ChatCompletions, endpoint, "fixture"},
                    aiAssistantMessages({{"question", "Run the requested SQL."}}, true), 2, {}, {}, false,
                    [&](const QString &statement, AiAgent::SqlCompletion complete) {
            ++executions;
            QCOMPARE(requests, 2);
            QCOMPARE(statement, QString(sql));
            complete({{{"state", "completed"}, {"dispatched", true}}, {}, {}}, true);
        });
        QTRY_COMPARE(completed.size(), 1);
        QCOMPARE(failures.size(), 0);
        QCOMPARE(executions, 1);
        QCOMPARE(requests, 3);
        QCOMPARE(tools.size(), 6);
        for (qsizetype index = 0; index < 5; ++index) {
            const auto result = tools.at(index).at(1).toJsonObject();
            QCOMPARE(result.value("error").toObject().value("code").toString(), QString("SQL_CALL_MUST_BE_ALONE"));
        }
    }

    void scopedAgentStopsRepeatedToolCalls() {
        Fixture f;
        f.create();
        f.grant(AgentPermission::ReadOnly);
        QTcpServer model;
        QVERIFY(model.listen(QHostAddress::LocalHost));
        int step = 0;
        installModelFixture(model, [&](const QByteArray &, const QJsonObject &) -> QJsonObject {
            const QJsonObject call{{"id", QString("repeated-%1").arg(++step)}, {"type", "function"},
                {"function", QJsonObject{{"name", "quesail_connections"}, {"arguments", "{}"}}}};
            const QJsonObject message{{"tool_calls", QJsonArray{call}}};
            return {{"choices", QJsonArray{QJsonObject{{"message", message}}}},
                    {"usage", QJsonObject{{"prompt_tokens", 40}, {"completion_tokens", 12}}}};
        });
        AiAgent agent;
        QSignalSpy tools(&agent, &AiAgent::toolFinished);
        QSignalSpy steps(&agent, &AiAgent::stepStarted);
        QSignalSpy usage(&agent, &AiAgent::tokensUsed);
        QSignalSpy failures(&agent, &AiAgent::failed);
        const auto endpoint = aiCompletionEndpoint(QString("http://127.0.0.1:%1/v1").arg(model.serverPort()));
        agent.start(f.workspace, {f.profile.id, f.profile.database, "main"}, {AiApi::ChatCompletions, endpoint, "fixture"},
                    aiAssistantMessages({{"question", "Inspect the available connection."}}, true));
        QTRY_COMPARE(failures.size(), 1);
        QCOMPARE(step, 3);
        QCOMPARE(tools.size(), 2);
        QCOMPARE(steps.size(), 3);
        QCOMPARE(usage.last().at(0).toLongLong(), 120);
        QCOMPARE(usage.last().at(1).toLongLong(), 36);
        QCOMPARE(usage.last().at(2).toBool(), false);
        QVERIFY(failures.first().first().toString().contains("重复"));
        QVERIFY(!agent.active());
    }

    void scopedAgentSubmitsAnAuthorizedChangeForReview() {
        Fixture f;
        f.create();
        f.grant(AgentPermission::ReadOnly);
        auto policy = loadAgentPolicy(f.workspace);
        setAgentWriteReview(policy, f.profile, true);
        saveAgentPolicy(f.workspace, policy);
        QTcpServer model;
        QVERIFY(model.listen(QHostAddress::LocalHost));
        int requests = 0;
        bool exposedReview = false;
        const QString sql = "UPDATE agent_values SET note = 'review only' WHERE id = 1";
        installModelFixture(model, [&](const QByteArray &, const QJsonObject &body) -> QJsonObject {
            if (++requests == 1) {
                exposedReview = QJsonDocument(body.value("tools").toArray()).toJson().contains("quesail_propose_sql");
                const auto args = QString::fromUtf8(QJsonDocument(QJsonObject{{"sql", sql}}).toJson(QJsonDocument::Compact));
                const QJsonObject function{{"name", "quesail_propose_sql"}, {"arguments", args}};
                const QJsonObject call{{"id", "review-fixture"}, {"type", "function"}, {"function", function}};
                return {{"choices", QJsonArray{QJsonObject{{"message", QJsonObject{{"tool_calls", QJsonArray{call}}}}}}}};
            }
            return {{"choices", QJsonArray{QJsonObject{{"message", QJsonObject{{"content", "Review queued."}}}}}}};
        });
        AiAgent agent;
        QSignalSpy completed(&agent, &AiAgent::completed);
        QSignalSpy tool(&agent, &AiAgent::toolFinished);
        const auto endpoint = aiCompletionEndpoint(QString("http://127.0.0.1:%1/v1").arg(model.serverPort()));
        agent.start(f.workspace, {f.profile.id, f.profile.database, "main"}, {AiApi::ChatCompletions, endpoint, "fixture"},
                    aiAssistantMessages({{"question", "Submit this update for review."}}, true), 8, {}, {}, true);
        QTRY_COMPARE(completed.size(), 1);
        QVERIFY(exposedReview && tool.size() == 1);
        const auto reviews = agentReviews(f.workspace);
        QCOMPARE(reviews.size(), 1);
        QCOMPARE(reviews.first().toObject().value("state").toString(), QString("pending"));
        QCOMPARE(reviews.first().toObject().value("sql").toString(), sql);
        const auto result = runAgentTool(f.workspace, "quesail_query",
            {{"connection", f.profile.id}, {"sql", "SELECT note FROM agent_values WHERE id = 1"}});
        QVERIFY(result);
        QVERIFY(result.data.value("rows").toArray().first().toArray().first().isNull());
    }

    void scopedAgentExecutesToolsAcrossApis() {
        Fixture f;
        f.create();
        f.grant(AgentPermission::ReadOnly);
        for (const auto api : {AiApi::ChatCompletions, AiApi::OpenAiResponses, AiApi::AnthropicMessages}) {
            QTcpServer model;
            QVERIFY(model.listen(QHostAddress::LocalHost));
            int requests = 0;
            bool configured = false;
            bool sawData = false;
            const QJsonObject spec{{"object", "agent_values"},
                {"metrics", QJsonArray{QJsonObject{{"function", "count"}, {"alias", "total"}}}}};
            const auto arguments = QString::fromUtf8(QJsonDocument(spec).toJson(QJsonDocument::Compact));
            installModelFixture(model, [&](const QByteArray &headers, const QJsonObject &body) -> QJsonObject {
                ++requests;
                if (requests == 1) {
                    configured = body.value("tools").isArray() && !body.value("tools").toArray().isEmpty();
                    const auto expectedPath = api == AiApi::OpenAiResponses ? "/v1/responses" :
                        api == AiApi::AnthropicMessages ? "/v1/messages" : "/v1/chat/completions";
                    configured &= headers.startsWith("POST " + QByteArray(expectedPath) + " ");
                    if (api == AiApi::OpenAiResponses)
                        return {{"output", QJsonArray{QJsonObject{{"type", "function_call"},
                            {"id", "fc_fixture"}, {"call_id", "call_fixture"},
                            {"name", "quesail_select"}, {"arguments", arguments}}}}};
                    if (api == AiApi::AnthropicMessages)
                        return {{"content", QJsonArray{QJsonObject{{"type", "tool_use"}, {"id", "toolu_fixture"},
                            {"name", "quesail_select"}, {"input", spec}}}}};
                    const QJsonObject function{{"name", "quesail_select"}, {"arguments", arguments}};
                    const QJsonObject call{{"id", "call_fixture"}, {"type", "function"}, {"function", function}};
                    const QJsonObject message{{"tool_calls", QJsonArray{call}}};
                    return {{"choices", QJsonArray{QJsonObject{{"message", message}}}}};

                }
                const auto encoded = QJsonDocument(body).toJson(QJsonDocument::Compact);
                sawData = encoded.contains("COUNT(*)") && encoded.contains("rows") &&
                          (api == AiApi::OpenAiResponses ? encoded.contains("function_call_output") :
                           api == AiApi::AnthropicMessages ? encoded.contains("tool_result") : encoded.contains("tool_call_id"));
                if (api == AiApi::OpenAiResponses)
                    return {{"output", QJsonArray{QJsonObject{{"type", "message"}, {"content",
                        QJsonArray{QJsonObject{{"type", "output_text"}, {"text", "Two rows."}}}}}}}};
                if (api == AiApi::AnthropicMessages)
                    return {{"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", "Two rows."}}}}};
                return {{"choices", QJsonArray{QJsonObject{{"message", QJsonObject{{"content", "Two rows."}}}}}}};
            });
            AiAgent agent;
            QSignalSpy completed(&agent, &AiAgent::completed);
            QSignalSpy tool(&agent, &AiAgent::toolFinished);
            QSignalSpy error(&agent, &AiAgent::failed);
            const auto endpoint = aiCompletionEndpoint(QString("http://127.0.0.1:%1/v1").arg(model.serverPort()), api);
            agent.start(f.workspace, {f.profile.id, f.profile.database, "main"},
                        {api, endpoint, "fixture", {}, {}, {}, {}},
                        aiAssistantMessages({{"question", "Count rows in agent_values."}}, true));
            QTRY_VERIFY_WITH_TIMEOUT(completed.size() + error.size() > 0, 5000);
            QVERIFY2(error.isEmpty(), error.isEmpty() ? "" : qPrintable(error.first().first().toString()));
            QCOMPARE(completed.first().first().toString(), QString("Two rows."));
            QCOMPARE(tool.size(), 1);
            QCOMPARE(tool.first().at(1).toJsonObject().value("rows").toArray().at(0).toArray().at(0).toString(), QString("2"));
            QVERIFY(configured && sawData);
        }
        const auto denied = runScopedAgentTool(f.workspace, {f.profile.id, f.profile.database, "main"},
            "quesail_select", {{"connection", "other-connection"}, {"object", "agent_values"}});
        QCOMPARE(denied.code, QString("SCOPE_DENIED"));
    }

    void cliProvidersReadStructuredResponses() {
#ifdef Q_OS_WIN
        QSKIP("The local CLI test doubles use POSIX scripts.");
#endif
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto fake = [&](const QString &name, const QByteArray &payload) {
            QFile script(QDir(root.path()).filePath(name));
            if (!script.open(QIODevice::WriteOnly))
                return QString{};
            script.write("#!/bin/sh\ncase \"$*\" in *approval_mode*) exit 1;; esac\ncat >/dev/null\nprintf '%s\\n' '" + payload + "'\n");
            script.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
            return script.fileName();
        };
        const auto codex = fake("codex", R"({"type":"item.completed","item":{"type":"agent_message","text":"Codex fixture"}})");
        const auto claude = fake("claude", R"({"is_error":false,"result":"Claude fixture"})");
        for (const auto kind : {AiCliKind::Codex, AiCliKind::ClaudeCode}) {
            AiLocalCli local;
            QSignalSpy completed(&local, &AiLocalCli::completed);
            QSignalSpy error(&local, &AiLocalCli::failed);
            local.run(kind, kind == AiCliKind::Codex ? codex : claude, {}, "Test fixture.");
            QTRY_VERIFY_WITH_TIMEOUT(completed.size() + error.size() > 0, 5000);
            QVERIFY2(error.isEmpty(), error.isEmpty() ? "" : qPrintable(error.first().first().toString()));
            QCOMPARE(completed.first().first().toString(),
                     kind == AiCliKind::Codex ? QString("Codex fixture") : QString("Claude fixture"));
        }
        QFile slow(root.filePath("slow-cli"));
        QVERIFY(slow.open(QIODevice::WriteOnly));
        QVERIFY(slow.write("#!/bin/sh\nexec /bin/sleep 20\n") > 0);
        QVERIFY(slow.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
        slow.close();
        AiLocalCli local;
        QSignalSpy completed(&local, &AiLocalCli::completed);
        QSignalSpy failed(&local, &AiLocalCli::failed);
        local.run(AiCliKind::Codex, slow.fileName(), {}, "Start a slow test fixture.");
        QVERIFY(local.active());
        local.run(AiCliKind::Codex, codex, {}, "Send while the previous fixture is active.");
        QCOMPARE(failed.size(), 1);
        local.cancel();
        QTRY_VERIFY(!local.active());
        local.run(AiCliKind::Codex, codex, {}, "Send after stopping.");
        QTRY_COMPARE(completed.size(), 1);
    }

    void modelRequestAndDraft() {
        QCOMPARE(aiCompletionEndpoint("https://provider.example/api/").path(), QString("/api/chat/completions"));
        QVERIFY(aiCompletionEndpoint("http://provider.example/v1").isEmpty());
        QVERIFY(aiCompletionEndpoint("https://u:p@provider.example/v1").isEmpty());
        QVERIFY(aiCompletionEndpoint("https://provider.example/v1?key=private").isEmpty());
        QCOMPARE(aiExecutableSql("```sql\r\nCREATE TABLE a(id INT);\r\nINSERT INTO a VALUES (1);\r\n```\r\n"),
                 QString("CREATE TABLE a(id INT);\nINSERT INTO a VALUES (1);"));
        QVERIFY(aiExecutableSql("Example only\n```sql\nCREATE TABLE a(id INT);\n```").isEmpty());
        QVERIFY(aiExecutableSql("```sql\nCREATE TABLE a(id INT);\n```\n```sql\nDROP TABLE a;\n```").isEmpty());
        QCOMPARE(aiSqlDraft("First\n```sql\nSELECT 1;\n```\nNext\n```SQL\nSELECT 2;\n```"),
                 QString("SELECT 1;\n\nSELECT 2;"));

        QTcpServer model;
        QVERIFY(model.listen(QHostAddress::LocalHost));
        QByteArray request;
        connect(&model, &QTcpServer::newConnection, this, [&] {
            auto *socket = model.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
                request += socket->readAll();
                const auto start = request.indexOf("\r\n\r\n");
                if (start < 0 || !request.endsWith("}"))
                    return;
                const QByteArray answer = R"({"choices":[{"message":{"content":"SQL draft\n```sql\nSELECT 1;\n```"}}]})";
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                              QByteArray::number(answer.size()) + "\r\nConnection: close\r\n\r\n" + answer);
                socket->disconnectFromHost();
            });
        });
        AiCompletion client;
        QSignalSpy ok(&client, &AiCompletion::completed);
        QSignalSpy failure(&client, &AiCompletion::failed);
        client.send(aiCompletionEndpoint(QString("http://127.0.0.1:%1/v1").arg(model.serverPort())),
                    "fixture-model", "fake-token", aiAssistantMessages({{"question", "produce SQL"}}));
        QTRY_COMPARE_WITH_TIMEOUT(ok.size(), 1, 4000);
        QCOMPARE(failure.size(), 0);
        QCOMPARE(aiSqlDraft(ok.first().first().toString()), QString("SELECT 1;"));
        QVERIFY(request.startsWith("POST /v1/chat/completions "));
        QVERIFY(request.toLower().contains("authorization: bearer fake-token"));
        QVERIFY(request.contains("produce SQL"));
    }

    void modelRetryHonorsBackoffAndCancellation() {
        QTcpServer model;
        QVERIFY(model.listen(QHostAddress::LocalHost));
        QVector<QByteArray> requests;
        QByteArray status = "429 Too Many Requests";
        int recoverAfter = 1;
        connect(&model, &QTcpServer::newConnection, this, [&] {
            auto *socket = model.nextPendingConnection();
            const auto buffer = std::make_shared<QByteArray>();
            connect(socket, &QTcpSocket::readyRead, socket, [&, socket, buffer] {
                *buffer += socket->readAll();
                const auto start = buffer->indexOf("\r\n\r\n");
                if (start < 0 || buffer->size() < start + 4 + httpHeader(*buffer, "content-length").toInt())
                    return;
                requests.append(buffer->mid(start + 4));
                const bool recovered = requests.size() > recoverAfter;
                const QByteArray body = recovered ? R"({"choices":[{"message":{"content":"Fixture ready"}}]})" : "{}";
                socket->write("HTTP/1.1 " + (recovered ? QByteArray("200 OK") : status) +
                    "\r\nRetry-After: 1\r\nContent-Type: application/json\r\nContent-Length: " +
                    QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
        AiModelRequest options;
        options.endpoint = aiCompletionEndpoint(QString("http://127.0.0.1:%1/v1").arg(model.serverPort()));
        options.model = "fixture";
        options.maxRetries = 2;
        const auto question = aiAssistantMessages({{"question", "Retry fixture"}});
        AiCompletion client;
        QSignalSpy scheduled(&client, &AiCompletion::retryScheduled);
        QSignalSpy completed(&client, &AiCompletion::completed);
        QSignalSpy failed(&client, &AiCompletion::failed);
        client.send(options, question);
        QTRY_COMPARE(scheduled.size(), 1);
        QCOMPARE(scheduled.first().at(1).toInt(), 1000);
        QTRY_COMPARE(completed.size(), 1);
        QCOMPARE(requests.size(), 2);
        QCOMPARE(requests.front(), requests.back());
        QCOMPARE(failed.size(), 0);

        recoverAfter = 20;
        client.send(options, question);
        QTRY_COMPARE(scheduled.size(), 2);
        QVERIFY(client.active());
        client.cancel();
        QTest::qWait(1150);
        QVERIFY(!client.active());
        QCOMPARE(requests.size(), 3);
        QCOMPARE(completed.size(), 1);
        QCOMPARE(failed.size(), 0);

        status = "401 Unauthorized";
        client.send(options, question);
        QTRY_COMPARE(failed.size(), 1);
        QVERIFY(!client.active());
        QCOMPARE(scheduled.size(), 2);
    }

    void compatibleModelsAdvertiseReasoningByModel() {
        QTcpServer model;
        QVERIFY(model.listen(QHostAddress::LocalHost));
        QJsonObject outgoing;
        installModelFixture(model, [&](const QByteArray &headers, const QJsonObject &body) -> QJsonObject {
            if (headers.startsWith("GET /v1/models "))
                return {{"data", QJsonArray{
                    QJsonObject{{"id", "alpha"}, {"reasoning_levels", QJsonArray{"high", "high", "bad value", QJsonObject{{"effort", "extra-high"}}}}},
                    QJsonObject{{"id", "beta"}, {"supported_reasoning_levels", QJsonArray{"minimal"}}},
                    QJsonObject{{"id", "plain"}}}}};
            outgoing = body;
            return {{"choices", QJsonArray{QJsonObject{{"message", QJsonObject{{"content", "Fixture ready"}}}}}}};
        });
        AiCompletion client;
        AiModelRequest options;
        options.endpoint = aiCompletionEndpoint(QString("http://127.0.0.1:%1/v1").arg(model.serverPort()));
        options.model = "alpha";
        QMap<QString, QStringList> levels;
        QStringList models;
        connect(&client, &AiCompletion::modelsReady, this, [&](const QStringList &names, const QMap<QString, QStringList> &choices) {
            models = names;
            levels = choices;
        });
        client.discover(options);
        QTRY_COMPARE(models.size(), 3);
        QCOMPARE(levels.value("alpha"), (QStringList{"high", "extra-high"}));
        QCOMPARE(levels.value("beta"), QStringList{"minimal"});
        QVERIFY(!levels.contains("plain"));
        options.reasoning = levels.value("alpha").last();
        client.send(options, aiAssistantMessages({{"question", "Reasoning fixture"}}));
        QTRY_COMPARE(outgoing.value("reasoning_effort").toString(), options.reasoning);
    }

    void modelProfileRequestUsesAuthAndBudget() {
        QTcpServer model;
        QVERIFY(model.listen(QHostAddress::LocalHost));
        QByteArray headers;
        QJsonObject sent;
        installModelFixture(model, [&](const QByteArray &request, const QJsonObject &body) -> QJsonObject {
            headers = request;
            sent = body;
            return {{"choices", QJsonArray{QJsonObject{{"message", QJsonObject{{"content", "Fixture ready"}}}}}}};
        });
        AiProfile profile;
        profile.endpoint = QString("http://127.0.0.1:%1/v1/chat/completions").arg(model.serverPort());
        profile.model = "fixture";
        profile.outputTokens = 256;
        profile.contextTokens = 1600;
        profile.sendApiKey = false;
        AiProfileSecrets secrets{"fixture-not-to-send", {{"X-Test", "works"}}};
        auto request = aiModelRequest(profile, secrets);
        AiCompletion client;
        QSignalSpy completed(&client, &AiCompletion::completed);
        QSignalSpy failed(&client, &AiCompletion::failed);
        const auto prompt = aiAssistantMessages({{"question", "Check configured budget."}});
        client.send(request, prompt);
        QTRY_COMPARE(completed.size(), 1);
        QCOMPARE(sent.value("max_tokens").toInt(), 256);
        QVERIFY(!headers.toLower().contains("authorization:"));
        QVERIFY(headers.toLower().contains("x-test: works"));
        request.contextTokens = 100;
        client.send(request, prompt);
        QCOMPARE(failed.size(), 1);
        QVERIFY(!client.active());
    }
};

QTEST_GUILESS_MAIN(AgentAccessTest)
#include "agent_access_test.moc"
