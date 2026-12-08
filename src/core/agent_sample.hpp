#pragma once

#include "quesail/agent_access.hpp"

namespace quesail {
class Database;

constexpr bool agentUsesPostgresSql(DatabaseKind kind) {
    return kind == DatabaseKind::PostgreSQL || kind == DatabaseKind::HighGo;
}

bool agentPostgresUserSchema(DatabaseKind kind, const QString &schema);
QString quoteAgentCatalogIdentifier(const QString &name, DatabaseKind kind);
bool agentSupportsSample(DatabaseKind kind);
AgentToolResult readAgentSchemaCatalog(Database &db, DatabaseKind driver, const QString &schema,
                                       const QString &filter, int limit, const Cancellation &cancel);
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
