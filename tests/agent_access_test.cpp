#include "../src/core/ai_protocol.hpp"
#include "quesail/agent_access.hpp"
#include "quesail/agent_management.hpp"
#include "quesail/agent_review.hpp"
#include "quesail/ai_agent.hpp"
#include "quesail/ai_profiles.hpp"
#include "quesail/ai_skills.hpp"
#include "quesail/ai_completion.hpp"
#include "quesail/database.hpp"
#include "quesail/local_store.hpp"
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
        profile.database = ensureDemoDatabase(root.path());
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
        QCOMPARE(receive(child).value("result").toObject().value("tools").toArray().size(), 16);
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
        QVERIFY(child.readAllStandardError().isEmpty());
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
        QCOMPARE(agentPermission(policy, profile), AgentPermission::FullAccess);
        QCOMPARE(agentReviewPermission(policy, profile, "reporting"), AgentPermission::Disabled);
        setAgentDatabaseScopes(policy, profile, {{"reporting", "inherit"}});
        saveAgentPolicy(workspace, policy);

        const AgentScope scope{profile.id, "reporting", "app"};
        const auto discovered = runScopedAgentTool(workspace, scope, "quesail_connections", {});
        QVERIFY2(discovered, qPrintable(discovered.code + " " + discovered.message));
        const auto target = discovered.data.value("connections").toArray().first().toObject();
        QCOMPARE(target.value("driver").toString(), QString("highgo"));
        QCOMPARE(target.value("database").toString(), scope.database);
        QCOMPARE(target.value("reviewPermission").toString(), QString("full-access"));

        const QString ddl = "CREATE TABLE app.agent_items (id INTEGER PRIMARY KEY)";
        QVERIFY(canExecuteAgentDirectSql(workspace, ddl, profile, scope.database, scope.schema));
        QVERIFY(!canExecuteAgentDirectSql(workspace, ddl, profile, scope.database, "other"));
        QVERIFY(!canExecuteAgentDirectSql(workspace, "CREATE TABLE hg_audit.agent_items (id INTEGER)",
                                          profile, scope.database, "hg_audit"));
        const auto review = submitScopedAgentReview(workspace, scope, {{"sql", ddl}});
        QVERIFY2(review, qPrintable(review.code + " " + review.message));

        setAgentDatabaseScopes(policy, profile, {{scope.database, "data-write"}});
        saveAgentPolicy(workspace, policy);
        const QString update = "UPDATE app.agent_items SET id=2 WHERE id=1";
        QVERIFY(canExecuteAgentDirectSql(workspace, update, profile, scope.database, scope.schema));
        QVERIFY(!canExecuteAgentDirectSql(workspace, ddl, profile, scope.database, scope.schema));
        QVERIFY(!canExecuteAgentDirectSql(workspace, update, profile, profile.database, scope.schema));
        profile.readOnly = true;
        QVERIFY(!canExecuteAgentDirectSql(workspace, update, profile, scope.database, scope.schema));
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
            "data: [DONE]\n\n"), QString("查询结果"));
        QVERIFY(chat.error().isEmpty());
        const auto call = chat.message().value("tool_calls").toArray().first().toObject();
        QCOMPARE(call.value("function").toObject().value("arguments").toString(), QString("{\"sql\":\"SELECT 1\"}"));

        AiStreamReply responses(AiApi::OpenAiResponses);
        QCOMPARE(feed(responses, "event: response.output_text.delta\ndata: {\"delta\":\"First \"}\n\n"
            "data: {\"type\":\"response.output_text.delta\",\"delta\":\"second\"}\n\n"
            "data: {\"type\":\"response.completed\",\"response\":{\"status\":\"completed\",\"output\":["
            "{\"type\":\"message\",\"content\":[{\"type\":\"output_text\",\"text\":\"First second\"}]}]}}\n\n"),
            QString("First second"));
        QCOMPARE(responses.message().value("content").toString(), QString("First second"));

        AiStreamReply anthropic(AiApi::AnthropicMessages);
        QCOMPARE(feed(anthropic, "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n"
            "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"Done.\"}}\n\n"
            "data: {\"type\":\"content_block_stop\",\"index\":0}\n\n"
            "data: {\"type\":\"message_stop\"}\n\n"), QString("Done."));
        QCOMPARE(anthropic.message().value("content").toString(), QString("Done."));

        AiStreamReply interrupted(AiApi::ChatCompletions);
        QCOMPARE(feed(interrupted, "data: {\"choices\":[{\"delta\":{\"content\":\"Partial\"}}]}\n\n"), QString("Partial"));
        QVERIFY(!interrupted.error().isEmpty());
        QVERIFY(interrupted.message().isEmpty());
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
