#include "agent_mcp.hpp"
#include "quesail/agent_desktop.hpp"
#include "quesail/agent_management.hpp"
#include "quesail/agent_review.hpp"
#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QJsonDocument>
#include <QPointer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUuid>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

using namespace quesail;

void writeAgentJson(FILE *stream, const QJsonObject &object) {
    static std::mutex output;
    const std::lock_guard<std::mutex> lock(output);
    auto bytes = QJsonDocument(object).toJson(QJsonDocument::Compact);
    bytes.append('\n');
    std::fwrite(bytes.constData(), 1, size_t(bytes.size()), stream);
    std::fflush(stream);
}

namespace {
constexpr int maxMessageBytes = 256 * 1024;

const auto modernMcp = QStringLiteral("2026-07-28");
const auto metaProtocol = QStringLiteral("io.modelcontextprotocol/protocolVersion");
const auto metaClient = QStringLiteral("io.modelcontextprotocol/clientInfo");
const QStringList legacyVersions{"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"};

QJsonObject rpcMetadata(const QJsonObject &request) {
    return request.value("params").toObject().value("_meta").toObject();
}
QString clientName(const QJsonObject &identity) {
    return (identity.value("name").toString() + " " + identity.value("version").toString()).simplified().left(96);
}

QJsonObject rpcError(const QJsonValue &id, int code, const QString &message) {
    return {{"jsonrpc", "2.0"}, {"id", id},
            {"error", QJsonObject{{"code", code}, {"message", message}}}};
}

QJsonObject rpcResult(const QJsonValue &id, QJsonObject result, bool modern = false) {
    if (modern)
        result.insert("resultType", "complete");
    return {{"jsonrpc", "2.0"}, {"id", id}, {"result", result}};
}

QJsonObject versionError(const QJsonValue &id, const QString &requested) {
    const auto supported = QStringList{modernMcp} + legacyVersions;
    return {{"jsonrpc", "2.0"}, {"id", id}, {"error", QJsonObject{{"code", -32022},
        {"message", "Unsupported protocol version"}, {"data", QJsonObject{
            {"requested", requested}, {"supported", QJsonArray::fromStringList(supported)}}}}}};
}

class McpServer {
public:
    using Reply = std::function<void(const QJsonObject &)>;

    explicit McpServer(QString workspace, AgentScope scope = {}, QString transport = "stdio", bool readOnly = false,
                       bool allowReviewRequest = false)
        : workspace_(std::move(workspace)), scope_(std::move(scope)), transport_(std::move(transport)),
          readOnly_(readOnly), allowReviewRequest_(allowReviewRequest), worker_([this] { work(); }) {}
    ~McpServer() {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        available_.notify_all();
        worker_.join();
    }

    bool idle() {
        const std::lock_guard<std::mutex> lock(mutex_);
        return inFlight_.isEmpty();
    }

    QJsonObject request(const QByteArray &bytes, Reply reply = {}) {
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
        const auto meta = rpcMetadata(object);
        const auto version = meta.value(metaProtocol).toString();
        const bool modern = !version.isEmpty() || method == "server/discover";
        if (modern && !version.isEmpty() && version != modernMcp)
            return versionError(id, version);
        if (method == "server/discover")
            return rpcResult(id, {{"supportedVersions", QJsonArray::fromStringList(QStringList{modernMcp} + legacyVersions)},
                {"capabilities", QJsonObject{{"tools", QJsonObject{}}}},
                {"_meta", QJsonObject{{"io.modelcontextprotocol/serverInfo",
                    QJsonObject{{"name", "quesail"}, {"version", QUESAIL_VERSION}}}}},
                {"instructions", "Inspect explicitly authorized schemas or data through Quesail."}}, true);
        if (!modern && method.toString() == "initialize")
            return initialize(id, params.toObject());
        if (method.toString() == "ping")
            return rpcResult(id, {}, modern);
        if (!modern && phase_ != Phase::Ready)
            return rpcError(id, -32002, "Server is not initialized");
        if (method.toString() == "tools/list") {
            if (params.toObject().contains("cursor"))
                return rpcError(id, -32602, "There is no next page");
            return rpcResult(id, {{"tools", discoverTools()}}, modern);
        }
        if (method.toString() == "tools/call") {
            const auto name = params.toObject().value("name");
            const auto args = params.toObject().value("arguments");
            if (!name.isString() || (!args.isUndefined() && !args.isObject()))
                return rpcError(id, -32602, "Expected a tool name and arguments object");
            return enqueue(id, name.toString(), args.toObject(), std::move(reply), modern,
                           modern ? clientName(meta.value(metaClient).toObject()) : client_);
        }
        return rpcError(id, -32601, "Method not found");
    }

private:
    enum class Phase { New, Negotiated, Ready };
    Phase phase_ = Phase::New;
    QString workspace_;
    AgentScope scope_;
    QString transport_, client_;
    bool readOnly_;
    bool allowReviewRequest_;
    bool reviewSubmitted_ = false;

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
        Reply reply;
        QString client;
        bool modern = false;
    };
    std::mutex mutex_;
    std::condition_variable available_;
    std::deque<Call> queue_;
    QHash<QByteArray, std::shared_ptr<State>> inFlight_;
    bool stopping_ = false;
    std::thread worker_;

    static QByteArray requestKey(const QJsonValue &id) {
        return QJsonDocument(QJsonArray{id}).toJson(QJsonDocument::Compact);
    }

    QJsonObject enqueue(const QJsonValue &id, const QString &name, QJsonObject args, Reply reply,
                        bool modern, const QString &client) {
        const auto key = modern && reply ? QUuid::createUuid().toByteArray(QUuid::Id128) : requestKey(id);
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (inFlight_.contains(key))
                return rpcError(id, -32600, "A request with this ID is already running");
            if (inFlight_.size() >= 8)
                return rpcError(id, -32000, "Too many concurrent Quesail tool requests");
            const auto state = std::make_shared<State>();
            queue_.push_back({key, id, name, std::move(args), state, std::move(reply), client, modern});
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

    QJsonArray discoverTools() const {
        auto tools = visibleAgentTools(workspace_, scope_);
        AgentPreferences policy;
        try { policy = loadAgentPreferences(workspace_); } catch (const std::exception &) { return {}; }
        for (int i = 0; i < tools.size(); ++i) {
            auto tool = tools.at(i).toObject();
            if (isAgentDocumentWriteTool(tool.value("name").toString())) {
                if (readOnly_ || !scope_.connection.isEmpty()) tools.removeAt(i--);
                continue;
            }
            const auto name = tool.value("name").toString();
            if (name == "quesail_connections" || name.startsWith("quesail_redis_") || name.startsWith("quesail_mongo_"))
                continue;
            auto schema = tool.value("inputSchema").toObject();
            auto properties = schema.value("properties").toObject();
            properties.insert("session", QJsonObject{{"type", "string"}, {"description", "Optional pinned read-only session ID"}});
            if (auto required = schema.value("required").toArray(); scope_.connection.isEmpty()) {
                QJsonArray shortened;
                for (const auto &key : required)
                    if (key != "connection")
                        shortened.append(key);
                schema.insert("required", shortened);
            }
            schema.insert("properties", properties);
            tool.insert("inputSchema", schema);
            tools.replace(i, tool);
        }
        const bool exposesTableReads = std::any_of(tools.cbegin(), tools.cend(), [](const auto &item) {
            return item.toObject().value("name") == "quesail_select";
        });
        for (const auto &entry : exposesTableReads ? agentSessionTools() : QJsonArray{}) {
            auto tool = entry.toObject();
            if (policy.disabledTools.contains(tool.value("name").toString()))
                continue;
            if (!scope_.connection.isEmpty() && tool.value("name") == "quesail_open_session") {
                auto schema = tool.value("inputSchema").toObject();
                auto properties = schema.value("properties").toObject();
                properties.remove("connection");
                properties.remove("database");
                if (!scope_.schema.isEmpty())
                    properties.remove("schema");
                schema.insert("properties", properties);
                schema.insert("required", QJsonArray{});
                tool.insert("inputSchema", schema);
            }
            tools.append(tool);
        }
        if (!readOnly_ && scope_.connection.isEmpty())
            for (const auto &entry : agentReviewTools())
                if (!policy.disabledTools.contains(entry.toObject().value("name").toString()))
                    tools.append(entry);
        if (allowReviewRequest_ && !policy.disabledTools.contains("quesail_propose_sql"))
            tools.append(scopedAgentReviewTool());
        if (!readOnly_ && scope_.connection.isEmpty() && policy.desktopControls)
            for (const auto &entry : agentDesktopTools())
                if (!policy.disabledTools.contains(entry.toObject().value("name").toString()))
                    tools.append(entry);
        if (!readOnly_ && scope_.connection.isEmpty() && policy.desktopControls) {
            try {
                const auto permission = agentDefaultPermission(loadAgentPolicy(workspace_));
                for (const auto &entry : agentConnectionTools()) {
                    const auto name = entry.toObject().value("name").toString();
                    if (permission >= agentConnectionToolPermission(name) && !policy.disabledTools.contains(name))
                        tools.append(entry);
                }
            } catch (const std::exception &) {}
        }
        return tools;
    }

    struct SavedSession {
        std::shared_ptr<AgentReadSession> state;
        qint64 touched = 0;
    };

    AgentToolResult callTool(const Call &call, QHash<QString, SavedSession> &sessions) {
        const auto now = QDateTime::currentMSecsSinceEpoch();
        const auto options = loadAgentPreferences(workspace_);
        for (auto it = sessions.begin(); it != sessions.end();) {
            if (now - it->touched > 120000)
                it = sessions.erase(it);
            else
                ++it;
        }
        const bool manageConnection = agentConnectionToolPermission(call.name) != AgentPermission::Disabled;
        if (manageConnection || call.name == "quesail_open_object" || call.name == "quesail_open_sql_draft") {
            if (readOnly_ || !scope_.connection.isEmpty() || (manageConnection && call.arguments.contains("session")))
                return {{}, "ACCESS_DENIED", "Desktop actions are unavailable to this scoped client."};
            return requestAgentDesktop(workspace_, call.name, call.arguments, call.state->token);
        }
        if (isAgentReviewTool(call.name)) {
            if (allowReviewRequest_ && call.name == "quesail_propose_sql") {
                if (reviewSubmitted_)
                    return {{}, "REVIEW_ALREADY_SUBMITTED", "This request has already submitted a SQL review."};
                if (call.state->token->load())
                    return {{}, "CANCELLED", "The review request was cancelled."};
                auto result = submitScopedAgentReview(workspace_, scope_, call.arguments);
                reviewSubmitted_ = bool(result);
                return result;
            }
            if (readOnly_ || !scope_.connection.isEmpty())
                return {{}, "ACCESS_DENIED", "SQL review tools are unavailable to this read-only scoped client."};
            return runAgentReviewTool(workspace_, call.name, call.arguments);
        }
        if (isAgentDocumentWriteTool(call.name) &&
            (readOnly_ || !scope_.connection.isEmpty() || call.arguments.contains("session")))
            return {{}, "ACCESS_DENIED", "Writes are unavailable from a read-only, scoped or pinned MCP client."};
        auto args = call.arguments;
        const auto handle = args.take("session").toString();
        if (call.name == "quesail_close_session") {
            if (options.disabledTools.contains(call.name))
                return {{}, "TOOL_DISABLED", "Session closing through this tool is disabled."};
            if (!sessions.remove(handle))
                return {{}, "SESSION_NOT_FOUND", "The session does not exist or expired."};
            return {QJsonObject{{"state", "closed"}}, {}, {}};
        }
        const bool opening = call.name == "quesail_open_session";
        if (opening && (sessions.size() >= 4 || !handle.isEmpty()))
            return {{}, "SESSION_LIMIT", "Close an existing session before opening another snapshot."};
        auto pinned = handle.isEmpty() ? sessions.end() : sessions.find(handle);
        if (!handle.isEmpty() && pinned == sessions.end())
            return {{}, "SESSION_NOT_FOUND", "The read-only session does not exist or expired."};
        if (pinned != sessions.end() && call.name == "quesail_connections")
            return {{}, "INVALID_ARGUMENTS", "Connection discovery does not run inside a database session."};
        auto state = opening ? std::make_shared<AgentReadSession>() : pinned != sessions.end() ? pinned->state : nullptr;
        auto scope = scope_;
        if (pinned != sessions.end()) {
            pinned->touched = now;
            scope = {state->connection, state->database, state->schema};
        }
        auto result = scope.connection.isEmpty() ?
            runAgentTool(workspace_, call.name, args, call.state->token, state.get()) :
            runScopedAgentTool(workspace_, scope, call.name, args, call.state->token, state.get());
        if (opening && result) {
            const auto id = QUuid::createUuid().toString(QUuid::Id128);
            sessions.insert(id, {std::move(state), now});
            result.data.insert("session", id);
            result.data.insert("idleTimeoutSeconds", 120);
        } else if (pinned != sessions.end() && !result &&
                   QStringList{"ACCESS_DENIED", "DATABASE_OUT_OF_SCOPE", "SESSION_SCOPE_CHANGED",
                               "QUERY_NOT_ALLOWED", "TIMEOUT", "CANCELLED"}.contains(result.code)) {
            sessions.erase(pinned);
        }
        return result;
    }

    void work() {
        QHash<QString, SavedSession> sessions;
        while (true) {
            Call call;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                if (!available_.wait_for(lock, std::chrono::seconds(30), [this] { return stopping_ || !queue_.empty(); })) {
                    lock.unlock();
                    const auto now = QDateTime::currentMSecsSinceEpoch();
                    for (auto it = sessions.begin(); it != sessions.end();)
                        it = now - it->touched > 120000 ? sessions.erase(it) : std::next(it);
                    continue;
                }
                if (queue_.empty())
                    return;
                call = std::move(queue_.front());
                queue_.pop_front();
            }
            QJsonObject response;
            QString state = "INTERNAL_ERROR";
            QElapsedTimer elapsed;
            elapsed.start();
            try {
                const auto result = callTool(call, sessions);
                state = result ? QString("OK") : result.code;
                if (result.code == "UNKNOWN_TOOL") {
                    response = rpcError(call.id, -32602, result.message);
                } else {
                    const auto data = result.json();
                    const auto content = QString::fromUtf8(QJsonDocument(data).toJson(QJsonDocument::Compact));
                    response = rpcResult(call.id, {{"structuredContent", data}, {"isError", !result},
                        {"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", content}}}}}, call.modern);
                }
            } catch (const std::exception &) {
                response = rpcError(call.id, -32603, "Quesail tool failed unexpectedly");
            }
            bool cancelled;
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                inFlight_.remove(call.key);
                cancelled = call.state->cancelled;
            }
            recordAgentAudit(workspace_, transport_, call.client, call.name,
                scope_.connection.isEmpty() ? call.arguments.value("connection").toString() : scope_.connection,
                cancelled ? QString("CANCELLED") : state, elapsed.elapsed());
            if (!cancelled || call.reply) {
                if (cancelled)
                    response = rpcError(call.id, -32800, "Tool request cancelled");
                if (call.reply)
                    call.reply(response);
                else
                    writeAgentJson(stdout, response);
            }
        }
    }

    QJsonObject initialize(const QJsonValue &id, const QJsonObject &params) {
        if (phase_ != Phase::New)
            return rpcError(id, -32600, "The connection has already initialized");
        const auto requested = params.value("protocolVersion");
        if (!requested.isString())
            return rpcError(id, -32602, "Missing protocolVersion");
        phase_ = Phase::Negotiated;
        client_ = clientName(params.value("clientInfo").toObject());
        return rpcResult(id, {{"protocolVersion", legacyVersions.contains(requested.toString()) ?
            requested : QJsonValue(legacyVersions.front())},
            {"serverInfo", QJsonObject{{"name", "quesail"}, {"version", QUESAIL_VERSION}}},
            {"capabilities", QJsonObject{{"tools", QJsonObject{}}}},
            {"instructions", "List explicitly shared connections first. Inspect schema before drafting SQL."}});
    }
};



class HttpMcp final : public QTcpServer {
public:
    explicit HttpMcp(QString workspace, AgentScope scope, bool readOnly)
        : workspace_(std::move(workspace)), scope_(std::move(scope)), readOnly_(readOnly), modern_(workspace_, scope_, "http", readOnly_) {
        connect(this, &QTcpServer::newConnection, this, [this] { acceptSockets(); });
        auto *cleanup = new QTimer(this);
        cleanup->setInterval(30000);
        connect(cleanup, &QTimer::timeout, this, [this] { expire(); });
        cleanup->start();
    }

private:
    struct Session {
        std::shared_ptr<McpServer> server;
        qint64 touched = 0;
    };
    struct HttpInput {
        QByteArray buffer, method, session, protocol, protocolMethod, protocolName;
        int bodyOffset = -1;
        int length = 0;
    };
    QString workspace_;
    AgentScope scope_;
    QHash<QByteArray, Session> sessions_;
    int activeSockets_ = 0;
    bool readOnly_;
    McpServer modern_;

    static void respond(QTcpSocket *socket, int status, const QByteArray &reason,
                        const QJsonObject &result = {}, const QByteArray &session = {}) {
        if (socket->state() != QAbstractSocket::ConnectedState)
            return;
        const auto response = result.isEmpty() ? QByteArray{} : QJsonDocument(result).toJson(QJsonDocument::Compact);
        QByteArray message = "HTTP/1.1 " + QByteArray::number(status) + " " + reason +
            "\r\nConnection: close\r\nCache-Control: no-store\r\nContent-Length: " +
            QByteArray::number(response.size()) + "\r\n";
        if (!response.isEmpty())
            message += "Content-Type: application/json\r\n";
        if (!session.isEmpty())
            message += "Mcp-Session-Id: " + session + "\r\n";
        if (status == 401)
            message += "WWW-Authenticate: Bearer\r\n";
        if (status == 405)
            message += "Allow: POST, DELETE\r\n";
        socket->write(message + "\r\n" + response);
        socket->disconnectFromHost();
    }

    void acceptSockets() {
        while (hasPendingConnections()) {
            auto *socket = nextPendingConnection();
            if (activeSockets_ >= 32) {
                socket->deleteLater();
                continue;
            }
            ++activeSockets_;
            socket->setReadBufferSize(maxMessageBytes + 16 * 1024);
            const auto input = std::make_shared<HttpInput>();
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            connect(socket, &QObject::destroyed, this, [this] { --activeSockets_; });
            connect(socket, &QTcpSocket::readyRead, this, [this, socket, input] { receive(socket, *input); });
            QTimer::singleShot(20000, socket, [socket] {
                if (socket->state() == QAbstractSocket::ConnectedState)
                    respond(socket, 408, "Request Timeout");
            });
            if (socket->bytesAvailable())
                receive(socket, *input);
        }
    }

    bool processHeaders(QTcpSocket *socket, HttpInput &input, int offset) {
        const auto lines = input.buffer.left(offset).split('\n');
        const auto requestLine = lines.value(0).trimmed().split(' ');
        if (requestLine.size() != 3 || requestLine.at(1) != "/mcp" || requestLine.at(2) != "HTTP/1.1") {
            respond(socket, 404, "Not Found");
            return false;
        }
        QHash<QByteArray, QByteArray> headers;
        for (int index = 1; index < lines.size(); ++index) {
            const auto line = lines.at(index).trimmed();
            const auto point = line.indexOf(':');
            const auto name = line.left(point).toLower();
            if (point < 1 || headers.contains(name)) {
                respond(socket, 400, "Invalid Header");
                return false;
            }
            headers.insert(name, line.mid(point + 1).trimmed());
        }
        const auto port = QByteArray::number(serverPort());
        const auto host = headers.value("host").toLower();
        const auto origin = headers.value("origin").toLower();
        if ((host != "127.0.0.1:" + port && host != "localhost:" + port) ||
            (!origin.isEmpty() && origin != "http://127.0.0.1:" + port && origin != "http://localhost:" + port)) {
            respond(socket, 403, "Untrusted Host or Origin");
            return false;
        }
        QByteArray token;
        try { token = agentHttpToken(workspace_); } catch (const std::exception &) {}
        const auto authorization = headers.value("authorization");
        const auto expected = "Bearer " + token;
        unsigned different = unsigned(authorization.size() != expected.size());
        for (int index = 0; index < expected.size(); ++index)
            different |= unsigned(expected.at(index) ^ (index < authorization.size() ? authorization.at(index) : '\0'));
        if (!validAgentHttpToken(token) || different != 0) {
            respond(socket, 401, "Unauthorized");
            return false;
        }
        input.method = requestLine.at(0);
        input.session = headers.value("mcp-session-id");
        input.protocol = headers.value("mcp-protocol-version");
        input.protocolMethod = headers.value("mcp-method");
        input.protocolName = headers.value("mcp-name");
        if (input.method != "POST" && input.method != "DELETE") {
            respond(socket, 405, "Method Not Allowed");
            return false;
        }
        if (headers.contains("transfer-encoding")) {
            respond(socket, 400, "Unsupported Transfer Encoding");
            return false;
        }
        bool parsed = false;
        const auto length = headers.value("content-length").toInt(&parsed);
        if (input.method == "POST" &&
            (!parsed || length < 2 || length > maxMessageBytes ||
             headers.value("content-type").split(';').value(0).trimmed().toLower() != "application/json")) {
            respond(socket, 400, "Invalid Body");
            return false;
        }
        input.bodyOffset = offset + 4;
        input.length = input.method == "DELETE" ? 0 : length;
        return true;
    }

    void receive(QTcpSocket *socket, HttpInput &input) {
        if (input.bodyOffset == -2) {
            socket->readAll();
            return;
        }
        input.buffer += socket->readAll();
        if (input.bodyOffset < 0) {
            const auto end = input.buffer.indexOf("\r\n\r\n");
            if (end < 0 && input.buffer.size() < 16 * 1024)
                return;
            if (end < 0 || end >= 16 * 1024) {
                input.bodyOffset = -2;
                respond(socket, 431, "Headers Too Large");
                return;
            }
            if (!processHeaders(socket, input, end)) {
                input.bodyOffset = -2;
                return;
            }
        }
        if (input.buffer.size() < input.bodyOffset + input.length)
            return;
        const auto body = input.buffer.mid(input.bodyOffset, input.length);
        input.bodyOffset = -2;
        input.buffer.clear();
        dispatch(socket, input, body);
    }

    void dispatch(QTcpSocket *socket, const HttpInput &http, const QByteArray &body) {
        const auto request = QJsonDocument::fromJson(body).object();
        const auto method = http.method;
        auto id = http.session;
        const auto protocol = rpcMetadata(request).value(metaProtocol).toString();
        if (!protocol.isEmpty() || request.value("method") == "server/discover" ||
            (!http.protocol.isEmpty() && !legacyVersions.contains(QString::fromLatin1(http.protocol)))) {
            const auto requestId = request.value("id");
            if (!protocol.isEmpty() && protocol != modernMcp) {
                respond(socket, 400, "Unsupported Protocol Version", versionError(requestId, protocol));
                return;
            }
            if (method != "POST") {
                respond(socket, 405, "Method Not Allowed");
                return;
            }
            const auto rpcMethod = request.value("method").toString().toUtf8();
            const bool named = rpcMethod == "tools/call" || rpcMethod == "resources/read" || rpcMethod == "prompts/get";
            const auto params = request.value("params").toObject();
            const auto name = params.value(rpcMethod == "resources/read" ? "uri" : "name").toString().toUtf8();
            if (http.protocol != modernMcp.toLatin1() || protocol != modernMcp ||
                http.protocolMethod != rpcMethod || (named && http.protocolName != name)) {
                respond(socket, 400, "MCP Header Mismatch", rpcError(requestId, -32020, "MCP headers must match request metadata"));
                return;
            }
            requestReply(socket, modern_, body, request, {});
            return;
        }
        const bool initializing = method == "POST" && request.value("method") == "initialize" && id.isEmpty();
        if (initializing) {
            expire();
            if (sessions_.size() >= 24) {
                respond(socket, 503, "Session Limit");
                return;
            }
            id = QUuid::createUuid().toByteArray(QUuid::Id128);
            sessions_.insert(id, {std::make_shared<McpServer>(workspace_, scope_, "http", readOnly_), QDateTime::currentMSecsSinceEpoch()});
        }
        auto session = sessions_.find(id);
        if (session == sessions_.end()) {
            respond(socket, 404, "MCP Session Not Found");
            return;
        }
        session->touched = QDateTime::currentMSecsSinceEpoch();
        if (method == "DELETE") {
            if (!session->server->idle()) {
                respond(socket, 409, "Session Busy");
                return;
            }
            sessions_.erase(session);
            respond(socket, 200, "OK");
            return;
        }
        requestReply(socket, *session->server, body, request, initializing ? id : QByteArray{});
    }

    void requestReply(QTcpSocket *socket, McpServer &server, const QByteArray &body,
                      const QJsonObject &request, const QByteArray &newSession) {
        const QPointer<QTcpSocket> guarded(socket);
        const auto immediate = server.request(body, [this, guarded](const QJsonObject &output) {
            QMetaObject::invokeMethod(this, [guarded, output] {
                if (guarded)
                    respond(guarded, 200, "OK", output);
            }, Qt::QueuedConnection);
        });
        if (!immediate.isEmpty()) {
            if (!newSession.isEmpty() && immediate.contains("error")) {
                sessions_.remove(newSession);
                respond(socket, 200, "OK", immediate);
            } else {
                const auto error = immediate.value("error").toObject().value("code").toInt();
                if (&server == &modern_ && error == -32601)
                    respond(socket, 404, "Unknown Method", immediate);
                else
                    respond(socket, 200, "OK", immediate, newSession);
            }
        } else if (!request.contains("id")) {
            respond(socket, 202, "Accepted");
        }
    }

    void expire() {
        const auto cutoff = QDateTime::currentMSecsSinceEpoch() - 30 * 60 * 1000;
        for (auto it = sessions_.begin(); it != sessions_.end();) {
            if (it->touched < cutoff && it->server->idle())
                it = sessions_.erase(it);
            else
                ++it;
        }
    }
};


}

int runAgentStdioMcp(const QString &workspace, const AgentScope &scope, bool readOnly, bool allowReviewRequest) {
    QFile input;
    if (!input.open(stdin, QIODevice::ReadOnly))
        return 1;
    McpServer server(workspace, scope, "stdio", readOnly, allowReviewRequest);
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
            writeAgentJson(stdout, response);
        overflow = false;
        message.clear();
    }
    return 0;
}

int runAgentHttpMcp(const QString &workspace, const AgentScope &scope, int port, bool readOnly) {
    if (!validAgentHttpToken(agentHttpToken(workspace))) {
        writeAgentJson(stderr, AgentToolResult{{}, "HTTP_TOKEN_REQUIRED", "Set up a token using quesail-cli agent http-token."}.json());
        return 1;
    }
    HttpMcp server(workspace, scope, readOnly);
    if (!server.listen(QHostAddress::LocalHost, quint16(port))) {
        writeAgentJson(stderr, AgentToolResult{{}, "HTTP_LISTEN_FAILED", "Could not bind the loopback MCP service to the selected port."}.json());
        return 1;
    }
    writeAgentJson(stdout, {{"url", QString("http://127.0.0.1:%1/mcp").arg(server.serverPort())},
                       {"port", int(server.serverPort())}});
    return QCoreApplication::exec();
}
