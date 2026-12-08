#include "quesail/agent_management.hpp"
#include "quesail/local_store.hpp"
#include "quesail/secret_store.hpp"
#include "quesail/profile_store.hpp"
#include <QDateTime>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {
constexpr auto preferencesKey = "agent-preferences-v2";
constexpr auto auditKey = "agent-audit-v2";
constexpr auto tokenKey = "agent-http-token-v2";

QJsonArray auditRecords(LocalStore &store) {
    const auto bytes = store.document(auditKey);
    return bytes ? QJsonDocument::fromJson(*bytes).array() : QJsonArray{};
}

QString quoted(const QString &value) {
    const auto encoded = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(encoded.mid(1, encoded.size() - 2));
}
}

AgentPreferences loadAgentPreferences(const QString &workspace) {
    if (!QFileInfo(workspace).isFile())
        return {};
    const auto value = LocalStore(workspace).document(preferencesKey);
    if (!value)
        return {};
    const auto document = QJsonDocument::fromJson(*value);
    if (!document.isObject())
        throw std::runtime_error("Invalid MCP tool policy.");
    const auto config = document.object();
    AgentPreferences prefs;
    prefs.audit = config.value("audit").toBool();
    prefs.desktopControls = config.value("desktopControls").toBool();
    prefs.auditLimit = std::clamp(config.value("auditLimit").toInt(200), 10, 500);
    prefs.queryTimeoutSeconds = std::clamp(config.value("queryTimeoutSeconds").toInt(10), 1, 60);
    for (const auto &tool : config.value("disabledTools").toArray()) {
        const auto name = tool.toString();
        if (!name.isEmpty())
            prefs.disabledTools.append(name);
    }
    return prefs;
}

void saveAgentPreferences(const QString &workspace, const AgentPreferences &preferences) {
    LocalStore(workspace).putDocument(preferencesKey, QJsonDocument(QJsonObject{
        {"audit", preferences.audit}, {"desktopControls", preferences.desktopControls}, {"auditLimit", std::clamp(preferences.auditLimit, 10, 500)},
        {"disabledTools", QJsonArray::fromStringList(preferences.disabledTools)},
        {"queryTimeoutSeconds", std::clamp(preferences.queryTimeoutSeconds, 1, 60)}}).toJson(QJsonDocument::Compact));
}

QJsonArray visibleAgentTools(const QString &workspace, const AgentScope &scope) {
    try {
        const auto configured = loadAgentPreferences(workspace);
        QJsonArray visible;
        std::optional<ConnectionProfile> selected;
        if (!scope.connection.isEmpty() && QFileInfo(workspace).isFile()) {
            for (const auto &profile : ProfileStore(workspace).load()) {
                if (profile.id != scope.connection) continue;
                selected = profile;
                break;
            }
        }
        const auto policy = selected ? loadAgentPolicy(workspace) : QJsonObject{};
        const auto list = scope.connection.isEmpty() ? agentToolDefinitions() : scopedAgentToolDefinitions(scope);
        for (const auto &tool : list) {
            const auto name = tool.toObject().value("name").toString();
            if (configured.disabledTools.contains(name))
                continue;
            if (selected && name != "quesail_connections") {
                const auto &profile = *selected;
                const auto database = scope.database.isEmpty() ? profile.database : scope.database;
                const auto permission = agentDatabasePermission(policy, profile, database);
                if (permission == AgentPermission::Disabled) continue;
                const bool read = agentAllowsRead(permission);
                if (isRedisFamily(profile.driver)) {
                    if (!read || !name.startsWith("quesail_redis_")) continue;
                } else if (isMongoFamily(profile.driver)) {
                    if (!name.startsWith("quesail_mongo_") || (!read && name != "quesail_mongo_collections"))
                        continue;
                } else {
                    if (!agentSupportsSchema(profile) || name.startsWith("quesail_redis_") || name.startsWith("quesail_mongo_"))
                        continue;
                    if ((name == "quesail_sample" || name == "quesail_select") && (!read || !agentSupportsQuery(profile)))
                        continue;
                    if (name == "quesail_query" && (!read || (profile.driver != DatabaseKind::SQLite && !agentRemoteSqlAllowed(policy, profile))))
                        continue;
                }
            }
            visible.append(tool);
        }
        return visible;
    } catch (const std::exception &) {
        return {};
    }
}

QJsonArray agentAuditHistory(const QString &workspace) {
    if (!QFileInfo(workspace).isFile())
        return {};
    LocalStore store(workspace);
    return auditRecords(store);
}

void recordAgentAudit(const QString &workspace, const QString &transport, const QString &client,
                      const QString &tool, const QString &connection, const QString &state, qint64 elapsedMs) {
    try {
        const auto prefs = loadAgentPreferences(workspace);
        if (!prefs.audit)
            return;
        LocalStore store(workspace);
        store.transaction([&] {
            auto calls = auditRecords(store);
            calls.append(QJsonObject{{"time", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
                {"transport", transport.left(24)}, {"client", client.left(96)}, {"tool", tool.left(64)},
                {"connection", connection.left(80)}, {"state", state.left(48)}, {"elapsedMs", double(elapsedMs)}});
            while (calls.size() > prefs.auditLimit)
                calls.removeFirst();
            store.putDocument(auditKey, QJsonDocument(calls).toJson(QJsonDocument::Compact));
        });
    } catch (const std::exception &) {
        // Audit availability cannot alter or repeat an already completed call.
    }
}

void clearAgentAudit(const QString &workspace) {
    LocalStore(workspace).putDocument(auditKey, "[]");
}

QByteArray agentHttpToken(const QString &workspace) {
    if (!QFileInfo(workspace).isFile())
        return {};
    return readWorkspaceSecret(workspace, tokenKey);
}

QByteArray rotateAgentHttpToken(const QString &workspace) {
    quint32 random[8];
    QRandomGenerator::system()->fillRange(random);
    const auto value = QByteArray(reinterpret_cast<const char *>(random), sizeof(random)).toHex();
    writeWorkspaceSecret(workspace, tokenKey, value);
    return value;
}

bool validAgentHttpToken(const QByteArray &token) {
    static const QRegularExpression pattern("^[A-Za-z0-9_-]{32,128}$");
    return pattern.match(QString::fromLatin1(token)).hasMatch();
}

QJsonObject agentHttpConfig(int port, const QByteArray &token) {
    const auto endpoint = QString("http://127.0.0.1:%1/mcp").arg(port);
    return {{"mcpServers", QJsonObject{{"quesail", QJsonObject{{"type", "http"}, {"url", endpoint},
        {"headers", QJsonObject{{"Authorization", QString("Bearer ") + QString::fromLatin1(token)}}}}}}}};
}

QString agentHttpCodexConfig(int port, const QByteArray &token) {
    return QStringLiteral("[mcp_servers.quesail]\nurl = %1\nhttp_headers = { Authorization = %2 }\n")
        .arg(quoted(QString("http://127.0.0.1:%1/mcp").arg(port)),
             quoted(QString("Bearer ") + QString::fromLatin1(token)));
}
}
