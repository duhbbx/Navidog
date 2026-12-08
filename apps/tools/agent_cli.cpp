#include "agent_mcp.hpp"
#include "quesail/agent_management.hpp"
#include "quesail/agent_desktop.hpp"
#include "quesail/ai_completion.hpp"
#include "quesail/ai_local_cli.hpp"
#include "quesail/ai_agent.hpp"
#include "quesail/ai_profiles.hpp"
#include "quesail/local_store.hpp"
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <algorithm>
#include <stdexcept>

using namespace quesail;

namespace {
bool writeCsv(const QJsonObject &result) {
    if (!result.value("columns").isArray() || !result.value("rows").isArray())
        return false;
    const auto writeRow = [](const QJsonArray &row) {
        QByteArray line;
        bool first = true;
        for (const auto &value : row) {
            if (!first)
                line += ',';
            first = false;
            QString field = value.isString() ? value.toString() : value.isNull() ? QString() : value.toVariant().toString();
            if (value.isObject() || value.isArray()) {
                const auto json = value.isObject() ? QJsonDocument(value.toObject()) : QJsonDocument(value.toArray());
                field = QString::fromUtf8(json.toJson(QJsonDocument::Compact));
            }
            line += '"' + field.toUtf8().replace("\"", "\"\"") + '"';
        }
        line += '\n';
        return std::fwrite(line.constData(), 1, size_t(line.size()), stdout) == size_t(line.size());
    };
    bool good = writeRow(result.value("columns").toArray());
    for (const auto &row : result.value("rows").toArray())
        good = writeRow(row.toArray()) && good;
    std::fflush(stdout);
    return good;
}
QString readInput(const QString &file = {}) {
    QFile input(file);
    if (!(file.isEmpty() ? input.open(stdin, QIODevice::ReadOnly) : input.open(QIODevice::ReadOnly)))
        throw std::runtime_error("Could not open standard input.");
    const auto bytes = input.read(64 * 1024 + 1);
    if (bytes.size() > 64 * 1024)
        throw std::runtime_error("Standard input exceeds 64 KiB.");
    const auto text = QString::fromUtf8(bytes);
    if (text.toUtf8() != bytes || text.contains(QChar::Null))
        throw std::runtime_error("Standard input must be valid UTF-8 text.");
    return text;
}

AgentToolResult askModel(const QCommandLineParser &parser, const QString &directory, const AgentScope &scope) {
    const auto question = readInput(parser.value("file")).trimmed();
    const auto dialect = parser.value("dialect");
    if (question.isEmpty() || question.size() > 10000 || dialect.size() > 200)
        return {{}, "INVALID_QUESTION", "Provide a question of 1 to 10,000 characters on stdin."};
    QJsonObject input{{"question", question}};
    if (!dialect.isEmpty())
        input.insert("dialect", dialect);

    const auto workspace = localStorePath(directory);
    const auto catalog = loadAiProfiles(workspace);
    const auto *selected = activeAiProfile(catalog);
    if (parser.isSet("profile")) {
        const auto name = parser.value("profile");
        const auto found = std::find_if(catalog.entries.cbegin(), catalog.entries.cend(), [&name](const auto &entry) {
            return entry.id == name || entry.name == name;
        });
        if (found == catalog.entries.cend())
            return {{}, "MODEL_PROFILE_NOT_FOUND", "Choose a model profile configured in Quesail."};
        selected = &*found;
    }
    QString provider = parser.value("provider");
    if (selected && !parser.isSet("provider") && !parser.isSet("endpoint")) {
        provider = selected->provider == AiProviderKind::Codex ? "codex" :
                   selected->provider == AiProviderKind::ClaudeCode ? "claude" : "api";
    }
    const auto messages = aiAssistantMessages(input, !scope.connection.isEmpty());
    QEventLoop waiting;
    bool done = false;
    AgentToolResult result;
    const auto success = [&](const QString &answer) {
        result.data = {{"answer", answer}, {"sqlDraft", aiSqlDraft(answer)}};
        done = true;
        waiting.quit();
    };
    const auto failure = [&](const QString &message) {
        result = {{}, "MODEL_REQUEST_FAILED", message};
        done = true;
        waiting.quit();
    };
    AiCompletion client;
    AiLocalCli local;
    AiAgent agent;
    if (provider == "codex" || provider == "claude") {
        QObject::connect(&local, &AiLocalCli::completed, &waiting, success);
        QObject::connect(&local, &AiLocalCli::failed, &waiting, failure);
        QString prompt;
        for (const auto &entry : messages)
            prompt += entry.toObject().value("content").toString() + "\n\n";
        local.run(provider == "codex" ? AiCliKind::Codex : AiCliKind::ClaudeCode,
                  parser.isSet("executable") || !selected ? parser.value("executable") : selected->executable,
                  parser.isSet("model") || !selected ? parser.value("model") : selected->model,
                  prompt, directory, scope);
    } else if (provider == "api") {
        AiProfile use = selected ? *selected : AiProfile{};
        if (parser.isSet("api")) {
            const auto style = parser.value("api");
            if (!QStringList{"chat", "responses", "anthropic"}.contains(style))
                return {{}, "INVALID_API", "Choose chat, responses, or anthropic for --api."};
            use.api = aiApiFromKey(style);
        }
        if (parser.isSet("endpoint"))
            use.endpoint = aiCompletionEndpoint(parser.value("endpoint"), use.api).toString();
        if (parser.isSet("model"))
            use.model = parser.value("model");
        if (use.endpoint.isEmpty() || use.model.trimmed().isEmpty())
            return {{}, "MODEL_NOT_CONFIGURED", "Configure a model in Quesail or pass --endpoint and --model."};
        auto credentials = selected && use.api == selected->api && use.endpoint == selected->endpoint ?
            loadAiProfileSecrets(workspace, *selected) : AiProfileSecrets{};
        if (credentials.key.isEmpty())
            credentials.key = qgetenv("QUESAIL_AI_API_KEY");
        const auto options = aiModelRequest(use, credentials);
        if (scope.connection.isEmpty()) {
            QObject::connect(&client, &AiCompletion::completed, &waiting, success);
            QObject::connect(&client, &AiCompletion::failed, &waiting, failure);
            client.send(options, messages);
        } else {
            QObject::connect(&agent, &AiAgent::completed, &waiting, success);
            QObject::connect(&agent, &AiAgent::failed, &waiting, failure);
            agent.start(localStorePath(directory), scope, options, messages);
        }
    } else {
        return {{}, "INVALID_PROVIDER", "Choose api, codex, or claude for --provider."};
    }
    if (!done)
        waiting.exec();
    return result;
}

int fail(const QString &code, const QString &message) {
    writeAgentJson(stderr, AgentToolResult{{}, code, message}.json());
    return 1;
}
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    app.setApplicationName("Quesail");
    app.setOrganizationName("Quesail");
    app.setApplicationVersion(QUESAIL_VERSION);

    QCommandLineParser parser;
    parser.setApplicationDescription("Quesail database tools for AI agents. Successful commands print JSON.");
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addOption({"endpoint", "OpenAI-compatible endpoint for ask.", "url"});
    parser.addOption({"model", "Model name for ask.", "name"});
    parser.addOption({"api", "API style for ask (chat, responses, anthropic).", "style", "chat"});
    parser.addOption({"profile", "Saved Quesail model profile ID or name for ask.", "profile"});
    parser.addOption({"provider", "Provider for ask (api, codex, claude).", "provider", "api"});
    parser.addOption({"executable", "Override the local Codex or Claude Code executable.", "path"});
    parser.addOption({"file", "Read SQL, structured select JSON, or a prompt from this file.", "path"});
    parser.addOption({"dialect", "SQL dialect to include with ask.", "name"});
    parser.addOption({"port", "Loopback HTTP MCP port (0 chooses a free port).", "port", "5225"});
    parser.addOption({"transport", "MCP configuration transport (stdio or http).", "transport", "stdio"});
    parser.addOption({"rotate", "Rotate the stored HTTP MCP token."});
    parser.addOption({"format", "Output format (json, csv for row results, or codex for configuration).", "format", "json"});
    parser.addOption({"data-dir", "Use this Quesail workspace directory.", "path"});
    parser.addOption({"connection", "ID from the connections command.", "id"});
    parser.addOption({"database", "Bind tools to the selected database name.", "name"});
    parser.addOption({"read-only", "Restrict this MCP invocation to read-only tools."});
    parser.addOption({"allow-review-request", "Allow one scoped SQL proposal for manual desktop review in read-only stdio MCP."});
    parser.addOption({"schema", "Restrict discovery to one schema.", "name"});
    parser.addOption({"filter", "Search object names for this substring.", "text"});
    parser.addOption({"columns", "One exact column name per --columns option for sample.", "name"});
    parser.addOption({"object", "Exact object name for describe.", "name"});
    parser.addOption({"limit", "Maximum number of objects or query rows.", "count"});
    parser.addOption({"skills-dir", "Parent directory for the Quesail Skill.", "path"});
    parser.addPositionalArgument("command", "connections, schemas, objects, describe, sample, select, query, ask, doctor, capabilities, context, open, open-sql, mcp, serve, config, agent setup, agent status, or agent http-token.");
    parser.process(app);

    const auto words = parser.positionalArguments();
    if (words.isEmpty())
        parser.showHelp(1);
    const auto directory = parser.isSet("data-dir") ?
        QDir(parser.value("data-dir")).absolutePath() : defaultWorkspaceDirectory();
    const auto workspace = localStorePath(directory);
    const auto command = words.front();
    const auto launcher = agentExecutable();
    const auto executable = launcher.isEmpty() ? app.applicationFilePath() : launcher;
    try {
        bool validPort = false;
        const auto port = parser.value("port").toInt(&validPort);
        if (!validPort || port < 0 || port > 65535)
            return fail("INVALID_PORT", "Use a port between 0 and 65535.");
        if (words == QStringList{"agent", "http-token"}) {
            if (!QFileInfo(workspace).isFile())
                return fail("WORKSPACE_UNAVAILABLE", "Open Quesail to initialize this workspace.");
            auto token = agentHttpToken(workspace);
            if (token.isEmpty() || parser.isSet("rotate"))
                token = rotateAgentHttpToken(workspace);
            writeAgentJson(stdout, {{"token", QString::fromLatin1(token)}});
            return 0;
        }
        if (command == "agent" && words.size() == 2 && (words.at(1) == "setup" || words.at(1) == "status")) {
            const auto skills = parser.isSet("skills-dir") ? QDir(parser.value("skills-dir")).absolutePath() :
                QDir(QDir::homePath()).filePath(".agents/skills");
            if (words.at(1) == "status") {
                writeAgentJson(stdout, agentSkillStatus(skills));
                return 0;
            }
            const auto path = installAgentSkill(skills);
            writeAgentJson(stdout, {{"skill", path}, {"mcp", agentClientConfig(executable, directory)}});
            return 0;
        }
        if (words.size() != 1 || !QStringList{"mcp", "config", "connections", "schemas", "objects", "describe", "sample", "select", "query", "ask", "doctor", "capabilities", "context", "serve", "open", "open-sql"}.contains(command))
            return fail("INVALID_COMMAND", "Run quesail-cli --help for supported commands.");
        const AgentScope scope{parser.value("connection"), parser.value("database"), parser.value("schema")};
        const bool readOnly = parser.isSet("read-only");
        const bool allowReviewRequest = parser.isSet("allow-review-request");
        if (allowReviewRequest && (command != "mcp" || !readOnly || scope.connection.isEmpty()))
            return fail("INVALID_SCOPE", "SQL review requests require scoped, read-only stdio MCP.");
        if (command == "mcp" || command == "serve") {
            if (scope.connection.isEmpty() && (!scope.database.isEmpty() || !scope.schema.isEmpty()))
                return fail("INVALID_SCOPE", "A database or schema binding requires --connection.");
            return command == "serve" ? runAgentHttpMcp(workspace, scope, port, readOnly) :
                                      runAgentStdioMcp(workspace, scope, readOnly, allowReviewRequest);
        }
        if (command == "doctor" || command == "capabilities") {
            const auto connections = runAgentTool(workspace, "quesail_connections", {});
            if (!connections)
                return fail(connections.code, connections.message);
            QJsonObject info{{"version", QUESAIL_VERSION}, {"workspaceExists", QFileInfo(workspace).isFile()},
                             {"authorizedConnections", connections.data.value("connections").toArray().size()},
                             {"codexAvailable", !aiCliExecutable(AiCliKind::Codex).isEmpty()},
                             {"claudeCodeAvailable", !aiCliExecutable(AiCliKind::ClaudeCode).isEmpty()}};
            if (command == "capabilities") {
                info.insert("connections", connections.data.value("connections"));
                info.insert("tools", agentToolDefinitions());
            }
            writeAgentJson(stdout, info);
            return 0;
        }
        if (command == "config") {
            const auto format = parser.value("format");
            const auto transport = parser.value("transport");
            if (transport != "stdio" && transport != "http")
                return fail("INVALID_TRANSPORT", "Choose stdio or http.");
            const auto token = transport == "http" ? agentHttpToken(workspace) : QByteArray{};
            if (transport == "http" && (!validAgentHttpToken(token) || port == 0))
                return fail("HTTP_CONFIG_UNAVAILABLE", "Set up the HTTP token and specify the service port.");
            if (format == "json")
                writeAgentJson(stdout, transport == "http" ? agentHttpConfig(port, token) : agentClientConfig(executable, directory));
            else if (format == "codex") {
                const auto config = (transport == "http" ? agentHttpCodexConfig(port, token) :
                                                          agentCodexConfig(executable, directory)).toUtf8();
                std::fwrite(config.constData(), 1, size_t(config.size()), stdout);
            } else
                return fail("INVALID_FORMAT", "Choose json or codex.");
            return 0;
        }
        if (command == "ask") {
            const auto result = askModel(parser, directory, scope);
            writeAgentJson(result ? stdout : stderr, result.json());
            return result ? 0 : 1;
        }
        QJsonObject arguments;
        for (const auto &option : {QString("connection"), QString("database"), QString("schema"), QString("object"), QString("filter")})
            if (parser.isSet(option))
                arguments.insert(option, parser.value(option));
        if (parser.isSet("columns"))
            arguments.insert("columns", QJsonArray::fromStringList(parser.values("columns")));
        if (parser.isSet("limit")) {
            bool valid = false;
            const int limit = parser.value("limit").toInt(&valid);
            if (!valid)
                return fail("INVALID_LIMIT", "--limit must be an integer.");
            arguments.insert("limit", limit);
        }
        if (command == "query")
            arguments.insert("sql", readInput(parser.value("file")));
        if (command == "select") {
            const auto request = QJsonDocument::fromJson(readInput(parser.value("file")).toUtf8());
            if (!request.isObject())
                return fail("INVALID_SELECT", "Pass a structured select JSON object on stdin or with --file.");
            auto spec = request.object();
            for (auto it = arguments.begin(); it != arguments.end(); ++it)
                spec.insert(it.key(), it.value());
            arguments = std::move(spec);
        }
        if (command == "open" || command == "open-sql") {
            if (command == "open-sql")
                arguments.insert("sql", readInput(parser.value("file")));
            const auto result = requestAgentDesktop(workspace,
                command == "open" ? QString("quesail_open_object") : QString("quesail_open_sql_draft"), arguments);
            writeAgentJson(result ? stdout : stderr, result.json());
            return result ? 0 : 1;
        }
        const auto result = runAgentTool(workspace, "quesail_" + command, arguments);
        if (result && parser.value("format") == "csv") {
            if (!writeCsv(result.data))
                return fail("CSV_UNAVAILABLE", "CSV output requires a row-producing tool.");
        } else {
            writeAgentJson(result ? stdout : stderr, result.json());
        }
        return result ? 0 : 1;
    } catch (const std::exception &error) {
        return fail("LOCAL_ERROR", QString::fromUtf8(error.what()).left(600));
    }
}
