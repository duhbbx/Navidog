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

AgentPermission agentConnectionToolPermission(const QString &name) {
    if (name == "quesail_delete_connection") return AgentPermission::FullAccess;
    if (name == "quesail_add_connection" || name == "quesail_duplicate_connection") return AgentPermission::DataWrite;
    return AgentPermission::Disabled;
}

QJsonArray agentConnectionTools() {
    const auto string = [](int maximum) {
        return QJsonObject{{"type", "string"}, {"maxLength", maximum}};
    };
    const auto make = [](const QString &name, const QString &description, const QJsonObject &properties,
                         const QJsonArray &required) {
        return QJsonObject{{"name", name}, {"description", description},
            {"annotations", QJsonObject{{"readOnlyHint", false}, {"destructiveHint", name == "quesail_delete_connection"}}},
            {"inputSchema", QJsonObject{{"type", "object"}, {"properties", properties}, {"required", required},
                                        {"additionalProperties", false}}}};
    };
    return {make("quesail_add_connection", "Save a local database connection in Quesail. Requires global Data Write or Full Access.",
                 {{"name", string(120)}, {"driver", string(80)}, {"host", string(256)}, {"database", string(4096)},
                  {"user", string(256)}, {"port", QJsonObject{{"type", "integer"}, {"minimum", 1}, {"maximum", 65535}}},
                  {"tls", QJsonObject{{"type", "boolean"}}}, {"passwordless", QJsonObject{{"type", "boolean"}}}},
                 {"name", "driver"}),
            make("quesail_duplicate_connection", "Copy a saved Quesail connection without its credentials. Requires global Data Write or Full Access.",
                 {{"connection", string(256)}, {"name", string(120)}}, {"connection"}),
            make("quesail_delete_connection", "Remove a saved local connection by exact ID. Requires global Full Access.",
                 {{"connection", string(256)}}, {"connection"})};
}

bool validAgentConnectionArguments(const QString &name, const QJsonObject &args) {
    const bool add = name == "quesail_add_connection";
    const bool duplicate = name == "quesail_duplicate_connection";
    const auto allowed = add ? QStringList{"name", "driver", "host", "database", "user", "port", "tls", "passwordless"} :
        duplicate ? QStringList{"connection", "name"} : QStringList{"connection"};
    for (auto it = args.constBegin(); it != args.constEnd(); ++it) {
        const auto &key = it.key();
        const auto value = it.value();
        if (!allowed.contains(key)) return false;
        if (key == "port") {
            if (!value.isDouble() || value.toDouble() != value.toInt() || value.toInt() < 1 || value.toInt() > 65535)
                return false;
        } else if (key == "tls" || key == "passwordless") {
            if (!value.isBool()) return false;
        } else {
            const auto text = value.toString();
            const int maximum = key == "database" ? 4096 : key == "name" ? 120 : key == "driver" ? 80 : 256;
            if (!value.isString() || text.size() > maximum || text.contains(QChar::Null) ||
                text.contains('\r') || text.contains('\n'))
                return false;
        }
    }
    if (args.contains("name") && args.value("name").toString().trimmed().isEmpty())
        return false;
    return add ? args.contains("name") && !args.value("driver").toString().isEmpty() :
                 agentConnectionToolPermission(name) != AgentPermission::Disabled && !args.value("connection").toString().isEmpty();
}

namespace {
AgentToolResult sendToDesktop(const QString &workspace, QJsonObject request, const Cancellation &cancel) {
    if (cancel && cancel->load())
        return {{}, "CANCELLED", "The desktop action was cancelled."};
    QLocalSocket socket;
    socket.connectToServer(agentDesktopServerName(workspace));
    if (!socket.waitForConnected(800))
        return {{}, "DESKTOP_UNAVAILABLE", "Open this Quesail workspace to use desktop actions."};
    socket.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
    socket.flush();
    for (int step = 0; step < 30 && !socket.canReadLine(); ++step) {
        if (cancel && cancel->load())
            return {{}, "DESKTOP_OUTCOME_UNKNOWN", "Check the saved connections or desktop before retrying."};
        socket.waitForReadyRead(100);
    }
    const auto result = QJsonDocument::fromJson(socket.readLine(8192)).object();
    if (result.isEmpty())
        return {{}, "DESKTOP_OUTCOME_UNKNOWN", "The desktop did not confirm the operation. Check before retrying."};
    const auto error = result.value("error").toObject();
    if (!error.isEmpty())
        return {{}, error.value("code").toString(), error.value("message").toString()};
    if (result.value("opened").toBool() || result.contains("state"))
        return {result, {}, {}};
    return {{}, "DESKTOP_ACTION_FAILED", "Quesail did not open the scoped object or draft."};
}
}

AgentToolResult requestAgentDesktop(const QString &workspace, const QString &name, QJsonObject arguments,
                                    const Cancellation &cancel) {
    const auto prefs = loadAgentPreferences(workspace);
    if (!prefs.desktopControls || prefs.disabledTools.contains(name))
        return {{}, "DESKTOP_TOOL_DISABLED", "Enable desktop actions in Quesail's MCP tool settings."};
    const auto minimum = agentConnectionToolPermission(name);
    if (minimum != AgentPermission::Disabled) {
        if (agentDefaultPermission(loadAgentPolicy(workspace)) < minimum)
            return {{}, "ACCESS_DENIED", "This operation requires a higher global MCP permission."};
        if (!validAgentConnectionArguments(name, arguments))
            return {{}, "INVALID_ARGUMENTS", "Supply only the fields for the selected connection action."};
        return sendToDesktop(workspace, {{"action", name}, {"arguments", arguments}}, cancel);
    }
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
    if (agentDatabasePermission(policy, *found, database) == AgentPermission::Disabled)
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
    return sendToDesktop(workspace, arguments, cancel);
}
}
