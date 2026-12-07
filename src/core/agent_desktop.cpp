#include "quesail/agent_desktop.hpp"
#include "quesail/agent_management.hpp"
#include "quesail/profile_store.hpp"
#include <QCryptographicHash>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLocalSocket>
#include <algorithm>

namespace quesail {

QString agentDesktopServerName(const QString &workspace) {
    const QFileInfo file(workspace);
    const auto canonical = file.canonicalFilePath();
    const auto digest = QCryptographicHash::hash((canonical.isEmpty() ? file.absoluteFilePath() : canonical).toUtf8(),
                                                QCryptographicHash::Sha256).toHex().left(24);
    return "quesail-agent-" + QString::fromLatin1(digest);
}

QJsonArray agentDesktopTools() {
    const auto text = [](int maximum) { return QJsonObject{{"type", "string"}, {"maxLength", maximum}}; };
    const auto make = [](const QString &name, const QString &description, const QJsonObject &properties,
                         const QJsonArray &required) {
        return QJsonObject{{"name", name}, {"description", description},
            {"annotations", QJsonObject{{"readOnlyHint", true}}},
            {"inputSchema", QJsonObject{{"type", "object"}, {"properties", properties},
                                       {"required", required}, {"additionalProperties", false}}}};
    };
    const QJsonObject common{{"connection", text(256)}, {"database", text(256)}, {"schema", text(256)}};
    auto object = common;
    object.insert("object", text(256));
    auto draft = common;
    draft.insert("sql", text(16000));
    return {make("quesail_open_object", "Open an authorized object's structure in the local Quesail desktop.", object,
                 {"connection", "object"}),
            make("quesail_open_sql_draft", "Open SQL text in a new query tab in the local Quesail desktop.", draft,
                 {"connection", "sql"})};
}

AgentToolResult requestAgentDesktop(const QString &workspace, const QString &name, QJsonObject arguments,
                                    const Cancellation &cancel) {
    const auto prefs = loadAgentPreferences(workspace);
    if (!prefs.desktopControls || prefs.disabledTools.contains(name))
        return {{}, "DESKTOP_TOOL_DISABLED", "Enable desktop actions in Quesail's MCP tool settings."};
    const bool open = name == "quesail_open_object";
    if (!open && name != "quesail_open_sql_draft")
        return {{}, "UNKNOWN_TOOL", "Unknown Quesail desktop action."};
    const QStringList allowed{"connection", "database", "schema", open ? "object" : "sql"};
    for (auto it = arguments.constBegin(); it != arguments.constEnd(); ++it)
        if (!allowed.contains(it.key()) || !it.value().isString() || it.value().toString().contains(QChar::Null) ||
            it.value().toString().size() > (it.key() == "sql" ? 16000 : 256))
            return {{}, "INVALID_ARGUMENTS", "Invalid desktop action arguments."};
    const auto connectionId = arguments.value("connection").toString();
    const auto policy = loadAgentPolicy(workspace);
    const auto profiles = ProfileStore(workspace).load();
    const auto found = std::find_if(profiles.cbegin(), profiles.cend(), [&connectionId](const auto &p) {
        return p.id == connectionId;
    });
    if (found == profiles.cend() || agentPermission(policy, *found) == AgentPermission::Disabled)
        return {{}, "ACCESS_DENIED", "The desktop target must be shared with the Quesail MCP and CLI."};
    auto database = arguments.value("database").toString(found->database);
    const auto scopes = agentDatabaseScopes(policy, *found);
    if (scopes.isEmpty() ? database != found->database : !scopes.contains(database))
        return {{}, "DATABASE_OUT_OF_SCOPE", "This database is outside the authorized connection scope."};
    if (open) {
        const auto object = runAgentTool(workspace, "quesail_describe", arguments, cancel);
        if (!object)
            return object;
        arguments.insert("objectKind", object.data.value("kind").toString());
        arguments.insert("schema", object.data.value("schema").toString());
    } else if (arguments.value("sql").toString().trimmed().isEmpty()) {
        return {{}, "INVALID_ARGUMENTS", "Provide SQL text to open as a draft."};
    }
    arguments.insert("database", database);
    arguments.insert("action", name);
    arguments.insert("identity", agentProfileIdentity(*found));
    if (cancel && cancel->load())
        return {{}, "CANCELLED", "The desktop action was cancelled."};
    QLocalSocket socket;
    socket.connectToServer(agentDesktopServerName(workspace));
    if (!socket.waitForConnected(800))
        return {{}, "DESKTOP_UNAVAILABLE", "Open this Quesail workspace to use desktop actions."};
    socket.write(QJsonDocument(arguments).toJson(QJsonDocument::Compact) + '\n');
    socket.flush();
    for (int step = 0; step < 30 && !socket.canReadLine(); ++step) {
        if (cancel && cancel->load())
            return {{}, "CANCELLED", "The desktop action was cancelled."};
        socket.waitForReadyRead(100);
    }
    const auto result = QJsonDocument::fromJson(socket.readLine(8192)).object();
    if (result.value("opened").toBool())
        return {QJsonObject{{"opened", true}}, {}, {}};
    return {{}, "DESKTOP_ACTION_FAILED", "Quesail did not open the scoped object or draft."};
}
}
