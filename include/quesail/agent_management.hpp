#pragma once
#include "agent_access.hpp"

namespace quesail {
inline constexpr int maxAgentReadStatements = 8;

struct AgentPreferences {
    bool audit = false;
    bool desktopControls = false;
    int auditLimit = 200;
    QStringList disabledTools;
    int queryTimeoutSeconds = 10;
    int queryStatementLimit = 1;
};

AgentPreferences loadAgentPreferences(const QString &workspace);
void saveAgentPreferences(const QString &workspace, const AgentPreferences &preferences);
QJsonObject agentReadQueryDefinition(QJsonObject tool, int statementLimit);
QJsonObject agentMcpQueryDefinition(QJsonObject tool, bool scoped);
QJsonArray visibleAgentTools(const QString &workspace, const AgentScope &scope = {});
QJsonArray agentAuditHistory(const QString &workspace);
void recordAgentAudit(const QString &workspace, const QString &transport, const QString &client,
                      const QString &tool, const QString &connection, const QString &state, qint64 elapsedMs);
void clearAgentAudit(const QString &workspace);

QByteArray agentHttpToken(const QString &workspace);
QByteArray rotateAgentHttpToken(const QString &workspace);
bool validAgentHttpToken(const QByteArray &token);
QJsonObject agentHttpConfig(int port, const QByteArray &token);
QString agentHttpCodexConfig(int port, const QByteArray &token);
}
