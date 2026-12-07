#pragma once

#include "types.hpp"
#include <QJsonArray>
#include <QJsonObject>

namespace quesail {
struct MetadataObject;

enum class AgentPermission { Disabled, Schema, ReadOnly };

bool agentSupportsSchema(const ConnectionProfile &profile);
bool agentSupportsQuery(const ConnectionProfile &profile);
QString agentPermissionKey(AgentPermission permission);
AgentPermission agentPermission(const QJsonObject &policy, const ConnectionProfile &profile);
void setAgentPermission(QJsonObject &policy, const ConnectionProfile &profile, AgentPermission permission);
QJsonObject loadAgentPolicy(const QString &workspace);
void saveAgentPolicy(const QString &workspace, const QJsonObject &policy);

QString defaultWorkspaceDirectory();
QString agentExecutable();
QJsonObject agentClientConfig(const QString &executable, const QString &directory);
QString agentCodexConfig(const QString &executable, const QString &directory);
QString installAgentSkill(const QString &directory);

struct AgentToolResult {
    QJsonObject data;
    QString code;
    QString message;
    explicit operator bool() const { return code.isEmpty(); }
    QJsonObject json() const;
};

QJsonArray agentToolDefinitions();
AgentToolResult runAgentTool(const QString &workspace, const QString &name, const QJsonObject &args,
                             const Cancellation &cancellation = {});
QJsonObject agentMetadataObject(const MetadataObject &object, bool includeColumns);
}
