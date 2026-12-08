#pragma once
#include "agent_access.hpp"

namespace quesail {
QJsonArray agentReviewTools(const QString &workspace);
QJsonObject scopedAgentReviewTool(const QString &workspace);
bool isAgentReviewTool(const QString &name);
AgentToolResult runAgentReviewTool(const QString &workspace, const QString &name, const QJsonObject &arguments);
AgentToolResult submitScopedAgentReview(const QString &workspace, const AgentScope &scope, QJsonObject arguments);
QJsonArray agentReviews(const QString &workspace);
QJsonObject authorizeAgentReview(const QString &workspace, const QString &id, const QString &expectedSql, bool approve);
bool agentSqlSchemaMatches(DatabaseKind driver, const QString &expected, const QString &actual);
bool canExecuteAgentReview(const QString &workspace, const QString &id, const QString &sql,
                           const ConnectionProfile &profile, const QString &database, const QString &schema);
QString agentDirectSqlError(const QString &workspace, const QString &sql, const ConnectionProfile &profile,
                            const QString &database, const QString &schema);
bool canExecuteAgentDirectSql(const QString &workspace, const QString &sql, const ConnectionProfile &profile,
                              const QString &database, const QString &schema);
void updateAgentReviewResult(const QString &workspace, const QString &id, const QString &state);
}
