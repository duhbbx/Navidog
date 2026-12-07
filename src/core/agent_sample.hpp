#pragma once

#include "quesail/agent_access.hpp"

namespace quesail {
class Database;

bool agentSupportsSample(DatabaseKind kind);
AgentToolResult sampleAgentTable(Database &database, const ConnectionProfile &profile,
                                 const QJsonObject &arguments, const Cancellation &cancel);
QJsonObject agentResultData(const QueryResult &result);
}
