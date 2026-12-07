#pragma once

#include "quesail/agent_access.hpp"

namespace quesail {
class Database;

bool agentSupportsSample(DatabaseKind kind);
AgentToolResult sampleAgentTable(Database &database, const ConnectionProfile &profile,
                                 const QJsonObject &arguments, const Cancellation &cancel,
                                 bool inSession = false);
QJsonObject agentSelectProperties();
bool verifyAgentBaseTable(Database &database, const ConnectionProfile &profile, const QString &schema,
                          const QString &table, const Cancellation &cancel);
AgentToolResult queryAgentServer(Database &database, const ConnectionProfile &profile, const QString &schema,
                                 const QString &sql, int limit, const Cancellation &cancel, bool inSession);
QJsonObject agentResultData(const QueryResult &result);
}
