#pragma once
#include "quesail/agent_access.hpp"

namespace quesail {
class Database;
bool isAgentDocumentTool(const QString &name);
bool agentDocumentToolReadsData(const QString &name);
QJsonArray agentDocumentTools();
AgentToolResult runAgentDocumentTool(const QString &workspace, const QString &name, const QJsonObject &arguments,
                                     const Cancellation &cancel, const ConnectionProfile *runtime, int timeoutSeconds);
}
