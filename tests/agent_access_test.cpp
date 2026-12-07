#include "quesail/agent_access.hpp"
#include "quesail/ai_completion.hpp"
#include "quesail/database.hpp"
#include "quesail/local_store.hpp"
#include "quesail/profile_store.hpp"
#include <QDir>
#include <QJsonDocument>
#include <QProcess>
#include <QSettings>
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
        QCOMPARE(receive(child).value("result").toObject().value("tools").toArray().size(), 5);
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

    void remoteSamplingFixture() {
        const auto kind = databaseKindFromKey(qEnvironmentVariable("QUESAIL_AGENT_FIXTURE_DRIVER"));
        const auto port = qEnvironmentVariableIntValue("QUESAIL_AGENT_FIXTURE_PORT");
        if (!port || (kind != DatabaseKind::PostgreSQL && kind != DatabaseKind::MySQL && kind != DatabaseKind::MariaDB))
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
        sample.insert("columns", QJsonArray{"missing_column"});
        QCOMPARE(runAgentTool(workspace, "quesail_sample", sample).code, QString("COLUMN_NOT_SAMPLEABLE"));
        sample.insert("columns", QJsonArray{"label"});
        sample.insert("object", "agent_view");
        QCOMPARE(runAgentTool(workspace, "quesail_sample", sample).code, QString("TABLE_NOT_SAMPLEABLE"));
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

    void modelRequestAndDraft() {
        QCOMPARE(aiCompletionEndpoint("https://provider.example/api/").path(), QString("/api/chat/completions"));
        QVERIFY(aiCompletionEndpoint("http://provider.example/v1").isEmpty());
        QVERIFY(aiCompletionEndpoint("https://u:p@provider.example/v1").isEmpty());
        QVERIFY(aiCompletionEndpoint("https://provider.example/v1?key=private").isEmpty());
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
};

QTEST_GUILESS_MAIN(AgentAccessTest)
#include "agent_access_test.moc"
