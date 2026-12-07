#include "quesail/agent_access.hpp"
#include "quesail/ai_completion.hpp"
#include "quesail/local_store.hpp"
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QEventLoop>
#include <QSettings>
#include <QJsonDocument>
#include <QHash>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <cstdio>
#include <stdexcept>

using namespace quesail;

namespace {
constexpr int maxMessageBytes = 256 * 1024;

void writeJson(FILE *stream, const QJsonObject &object) {
    static std::mutex output;
    const std::lock_guard<std::mutex> lock(output);
    auto bytes = QJsonDocument(object).toJson(QJsonDocument::Compact);
    bytes.append('\n');
    std::fwrite(bytes.constData(), 1, size_t(bytes.size()), stream);
    std::fflush(stream);
}

QJsonObject rpcError(const QJsonValue &id, int code, const QString &message) {
    return {{"jsonrpc", "2.0"}, {"id", id},
            {"error", QJsonObject{{"code", code}, {"message", message}}}};
}

QJsonObject rpcResult(const QJsonValue &id, const QJsonObject &result) {
    return {{"jsonrpc", "2.0"}, {"id", id}, {"result", result}};
}

class McpServer {
public:
    explicit McpServer(QString workspace)
        : workspace_(std::move(workspace)), workers_{std::thread([this] { work(); }), std::thread([this] { work(); })} {}
    ~McpServer() {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        available_.notify_all();
        for (auto &worker : workers_)
            worker.join();
    }

    QJsonObject request(const QByteArray &bytes) {
        QJsonParseError error;
        const auto document = QJsonDocument::fromJson(bytes, &error);
        if (error.error != QJsonParseError::NoError)
            return rpcError(QJsonValue::Null, -32700, "Parse error");
        if (!document.isObject())
            return rpcError(QJsonValue::Null, -32600, "Invalid request");

        const auto object = document.object();
        const auto id = object.value("id");
        const auto method = object.value("method");
        if (object.value("jsonrpc").toString() != "2.0" || !method.isString() ||
            (!id.isUndefined() && !id.isString() && !id.isDouble()))
            return rpcError(QJsonValue::Null, -32600, "Invalid request");
        if (id.isUndefined()) {
            if (method.toString() == "notifications/initialized" && phase_ == Phase::Negotiated)
                phase_ = Phase::Ready;
            else if (method.toString() == "notifications/cancelled")
                cancel(object.value("params").toObject().value("requestId"));
            return {};
        }

        const auto params = object.value("params");
        if (!params.isUndefined() && !params.isObject())
            return rpcError(id, -32602, "Expected named parameters");
        if (method.toString() == "initialize")
            return initialize(id, params.toObject());
        if (method.toString() == "ping")
            return rpcResult(id, {});
        if (phase_ != Phase::Ready)
            return rpcError(id, -32002, "Server is not initialized");
        if (method.toString() == "tools/list") {
            if (params.toObject().contains("cursor"))
                return rpcError(id, -32602, "There is no next page");
            return rpcResult(id, {{"tools", agentToolDefinitions()}});
        }
        if (method.toString() == "tools/call") {
            const auto name = params.toObject().value("name");
            const auto args = params.toObject().value("arguments");
            if (!name.isString() || (!args.isUndefined() && !args.isObject()))
                return rpcError(id, -32602, "Expected a tool name and arguments object");
            return enqueue(id, name.toString(), args.toObject());
        }
        return rpcError(id, -32601, "Method not found");
    }

private:
    enum class Phase { New, Negotiated, Ready };
    Phase phase_ = Phase::New;
    QString workspace_;

    struct State {
        const Cancellation token = std::make_shared<std::atomic_bool>(false);
        bool cancelled = false;
    };
    struct Call {
        QByteArray key;
        QJsonValue id;
        QString name;
        QJsonObject arguments;
        std::shared_ptr<State> state;
    };
    std::mutex mutex_;
    std::condition_variable available_;
    std::deque<Call> queue_;
    QHash<QByteArray, std::shared_ptr<State>> inFlight_;
    bool stopping_ = false;
    std::thread workers_[2];

    static QByteArray requestKey(const QJsonValue &id) {
        return QJsonDocument(QJsonArray{id}).toJson(QJsonDocument::Compact);
    }

    QJsonObject enqueue(const QJsonValue &id, const QString &name, QJsonObject args) {
        const auto key = requestKey(id);
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (inFlight_.contains(key))
                return rpcError(id, -32600, "A request with this ID is already running");
            if (inFlight_.size() >= 8)
                return rpcError(id, -32000, "Too many concurrent Quesail tool requests");
            const auto state = std::make_shared<State>();
            queue_.push_back({key, id, name, std::move(args), state});
            inFlight_.insert(key, state);
        }
        available_.notify_one();
        return {};
    }

    void cancel(const QJsonValue &id) {
        if (!id.isString() && !id.isDouble())
            return;
        const std::lock_guard<std::mutex> lock(mutex_);
        if (const auto state = inFlight_.value(requestKey(id))) {
            state->cancelled = true;
            state->token->store(true);
        }
    }

    void work() {
        while (true) {
            Call call;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                available_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
                if (queue_.empty())
                    return;
                call = std::move(queue_.front());
                queue_.pop_front();
            }
            QJsonObject response;
            try {
                const auto result = runAgentTool(workspace_, call.name, call.arguments, call.state->token);
                if (result.code == "UNKNOWN_TOOL") {
                    response = rpcError(call.id, -32602, result.message);
                } else {
                    const auto data = result.json();
                    const auto content = QString::fromUtf8(QJsonDocument(data).toJson(QJsonDocument::Compact));
                    response = rpcResult(call.id, {{"structuredContent", data}, {"isError", !result},
                        {"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", content}}}}});
                }
            } catch (const std::exception &) {
                response = rpcError(call.id, -32603, "Quesail tool failed unexpectedly");
            }
            const std::lock_guard<std::mutex> lock(mutex_);
            inFlight_.remove(call.key);
            if (!call.state->cancelled)
                writeJson(stdout, response);
        }
    }

    QJsonObject initialize(const QJsonValue &id, const QJsonObject &params) {
        if (phase_ != Phase::New)
            return rpcError(id, -32600, "The connection has already initialized");
        const auto requested = params.value("protocolVersion");
        if (!requested.isString())
            return rpcError(id, -32602, "Missing protocolVersion");
        phase_ = Phase::Negotiated;
        const QString latest = "2025-11-25";
        const QStringList supported{latest, "2025-06-18", "2025-03-26", "2024-11-05"};
        return rpcResult(id, {{"protocolVersion", supported.contains(requested.toString()) ? requested : QJsonValue(latest)},
            {"serverInfo", QJsonObject{{"name", "quesail"}, {"version", QUESAIL_VERSION}}},
            {"capabilities", QJsonObject{{"tools", QJsonObject{}}}},
            {"instructions", "List explicitly shared connections first. Inspect schema before drafting SQL."}});
    }
};

QString readInput() {
    QFile input;
    if (!input.open(stdin, QIODevice::ReadOnly))
        throw std::runtime_error("Could not open standard input.");
    const auto bytes = input.read(64 * 1024 + 1);
    if (bytes.size() > 64 * 1024)
        throw std::runtime_error("Standard input exceeds 64 KiB.");
    const auto text = QString::fromUtf8(bytes);
    if (text.toUtf8() != bytes || text.contains(QChar::Null))
        throw std::runtime_error("Standard input must be valid UTF-8 text.");
    return text;
}

AgentToolResult askModel(const QString &endpoint, const QString &model, const QString &dialect) {
    const auto question = readInput().trimmed();
    if (question.isEmpty() || question.size() > 10000 || dialect.size() > 200)
        return {{}, "INVALID_QUESTION", "Provide a question of 1 to 10,000 characters on stdin."};
    QJsonObject input{{"question", question}};
    if (!dialect.isEmpty())
        input.insert("dialect", dialect);

    QSettings settings;
    auto url = aiCompletionEndpoint(endpoint.isEmpty() ? settings.value("ai/endpoint").toString() : endpoint);
    const auto modelName = model.isEmpty() ? settings.value("ai/model").toString() : model;
    if (url.isEmpty() || modelName.trimmed().isEmpty())
        return {{}, "MODEL_NOT_CONFIGURED", "Configure a model in Quesail or pass --endpoint and --model."};

    AiCompletion client;
    QEventLoop waiting;
    bool done = false;
    AgentToolResult result;
    QObject::connect(&client, &AiCompletion::completed, &waiting, [&](const QString &answer) {
        result.data = {{"answer", answer}, {"sqlDraft", aiSqlDraft(answer)}};
        done = true;
        waiting.quit();
    });
    QObject::connect(&client, &AiCompletion::failed, &waiting, [&](const QString &message) {
        result = {{}, "MODEL_REQUEST_FAILED", message};
        done = true;
        waiting.quit();
    });
    client.send(url, modelName.trimmed(), qgetenv("QUESAIL_AI_API_KEY"), aiAssistantMessages(input));
    if (!done)
        waiting.exec();
    return result;
}

int runMcp(const QString &workspace) {
    QFile input;
    if (!input.open(stdin, QIODevice::ReadOnly))
        return 1;
    McpServer server(workspace);
    QByteArray message;
    bool overflow = false;
    while (true) {
        const auto chunk = input.readLine(maxMessageBytes + 2);
        if (chunk.isEmpty())
            break;
        if (message.size() + chunk.size() > maxMessageBytes)
            overflow = true;
        if (!overflow)
            message += chunk;
        if (!chunk.endsWith('\n'))
            continue;
        const auto response = overflow ? rpcError(QJsonValue::Null, -32600, "Message exceeds 256 KiB") :
            server.request(message);
        if (!response.isEmpty())
            writeJson(stdout, response);
        overflow = false;
        message.clear();
    }
    return 0;
}

int fail(const QString &code, const QString &message) {
    writeJson(stderr, AgentToolResult{{}, code, message}.json());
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
    parser.addOption({"dialect", "SQL dialect to include with ask.", "name"});
    parser.addOption({"format", "Client configuration format (json or codex).", "format", "json"});
    parser.addOption({"data-dir", "Use this Quesail workspace directory.", "path"});
    parser.addOption({"connection", "ID from the connections command.", "id"});
    parser.addOption({"schema", "Restrict discovery to one schema.", "name"});
    parser.addOption({"filter", "Search object names for this substring.", "text"});
    parser.addOption({"columns", "One exact column name per --columns option for sample.", "name"});
    parser.addOption({"object", "Exact object name for describe.", "name"});
    parser.addOption({"limit", "Maximum number of objects or query rows.", "count"});
    parser.addOption({"skills-dir", "Parent directory for the Quesail Skill.", "path"});
    parser.addPositionalArgument("command", "connections, objects, describe, sample, query (SQL on stdin), ask (question on stdin), mcp, config, or agent setup.");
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
        if (command == "agent" && words == QStringList{"agent", "setup"}) {
            const auto skills = parser.isSet("skills-dir") ? QDir(parser.value("skills-dir")).absolutePath() :
                QDir(QDir::homePath()).filePath(".agents/skills");
            const auto path = installAgentSkill(skills);
            writeJson(stdout, {{"skill", path}, {"mcp", agentClientConfig(executable, directory)}});
            return 0;
        }
        if (words.size() != 1 || !QStringList{"mcp", "config", "connections", "objects", "describe", "sample", "query", "ask"}.contains(command))
            return fail("INVALID_COMMAND", "Run quesail-cli --help for supported commands.");
        if (command == "mcp")
            return runMcp(workspace);
        if (command == "config") {
            const auto format = parser.value("format");
            if (format == "json")
                writeJson(stdout, agentClientConfig(executable, directory));
            else if (format == "codex") {
                const auto config = agentCodexConfig(executable, directory).toUtf8();
                std::fwrite(config.constData(), 1, size_t(config.size()), stdout);
            } else
                return fail("INVALID_FORMAT", "Choose json or codex.");
            return 0;
        }
        if (command == "ask") {
            const auto result = askModel(parser.value("endpoint"), parser.value("model"), parser.value("dialect"));
            writeJson(result ? stdout : stderr, result.json());
            return result ? 0 : 1;
        }
        QJsonObject arguments;
        for (const auto &option : {QString("connection"), QString("schema"), QString("object"), QString("filter")})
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
            arguments.insert("sql", readInput());
        const auto result = runAgentTool(workspace, "quesail_" + command, arguments);
        writeJson(result ? stdout : stderr, result.json());
        return result ? 0 : 1;
    } catch (const std::exception &error) {
        return fail("LOCAL_ERROR", QString::fromUtf8(error.what()).left(600));
    }
}
