#pragma once

#include "types.hpp"
#include <QJsonArray>
#include <QJsonObject>

namespace quesail {
struct MetadataObject;

enum class AgentPermission { Inherit = -1, Disabled, Schema, ReadOnly, DataWrite, FullAccess };
enum class AgentAccessLimit { None, Unsupported, SchemaOnly, ReadOnlyDriver, ReadOnlyConnection, Production };

struct AgentConnectionAccess {
    AgentPermission selection, requested, effective;
    AgentAccessLimit limit;
};

AgentConnectionAccess agentConnectionAccess(const QJsonObject &policy, const ConnectionProfile &profile);

bool agentSupportsSchema(const ConnectionProfile &profile);
bool agentSupportsSchemaCatalog(const ConnectionProfile &profile);
bool agentSupportsQuery(const ConnectionProfile &profile);
bool agentSupportsDataWrite(const ConnectionProfile &profile);
bool agentSupportsWriteReview(const ConnectionProfile &profile);
bool agentIsProtectedConnection(const ConnectionProfile &profile, const QString &workspace);
QString agentPermissionKey(AgentPermission permission);
AgentPermission agentDefaultPermission(const QJsonObject &policy);
void setAgentDefaultPermission(QJsonObject &policy, AgentPermission permission);
bool agentDefaultAllDatabases(const QJsonObject &policy);
void setAgentDefaultAllDatabases(QJsonObject &policy, bool enabled);
AgentPermission agentConnectionPermission(const QJsonObject &policy, const ConnectionProfile &profile);
AgentPermission agentPermission(const QJsonObject &policy, const ConnectionProfile &profile);
AgentPermission agentDatabasePermission(const QJsonObject &policy, const ConnectionProfile &profile, const QString &database);
bool agentAllowsRead(AgentPermission permission);
void setAgentPermission(QJsonObject &policy, const ConnectionProfile &profile, AgentPermission permission);
QString agentProfileIdentity(const ConnectionProfile &profile);
bool agentSupportsRemoteSql(DatabaseKind driver);
bool agentRemoteSqlAllowed(const QJsonObject &policy, const ConnectionProfile &profile);
void setAgentRemoteSql(QJsonObject &policy, const ConnectionProfile &profile, bool enabled);
bool agentWriteReviewAllowed(const QJsonObject &policy, const ConnectionProfile &profile);
AgentPermission agentReviewPermission(const QJsonObject &policy, const ConnectionProfile &profile, const QString &database);
constexpr int agentReviewStatementLimit(AgentPermission permission, int batchLimit) {
    return permission > AgentPermission::ReadOnly ? batchLimit : permission == AgentPermission::ReadOnly ? 1 : 0;
}
void setAgentWriteReview(QJsonObject &policy, const ConnectionProfile &profile, bool enabled);
bool agentSupportsDatabaseScopes(DatabaseKind kind);
bool agentAllowsAllDatabases(const QJsonObject &policy, const ConnectionProfile &profile);
QJsonObject agentDatabaseScopes(const QJsonObject &policy, const ConnectionProfile &profile);
void setAgentDatabaseScopes(QJsonObject &policy, const ConnectionProfile &profile, const QJsonObject &databases);
QJsonObject loadAgentPolicy(const QString &workspace);
void saveAgentPolicy(const QString &workspace, const QJsonObject &policy);

QString defaultWorkspaceDirectory();
QString agentExecutable();
QJsonObject agentClientConfig(const QString &executable, const QString &directory);
QString agentCodexConfig(const QString &executable, const QString &directory);
QJsonObject agentSkillStatus(const QString &directory);
QString installAgentSkill(const QString &directory);

struct AgentToolResult {
    QJsonObject data;
    QString code;
    QString message;
    explicit operator bool() const { return code.isEmpty(); }
    QJsonObject json() const;
};

class Database;
struct AgentReadSession {
    AgentReadSession();
    ~AgentReadSession();
    AgentReadSession(const AgentReadSession &) = delete;
    AgentReadSession &operator=(const AgentReadSession &) = delete;
    QString connection, identity, database, schema;
    std::unique_ptr<Database> handle;
};
QJsonArray agentSessionTools();
struct AgentScope {
    QString connection, database, schema;
};

QJsonArray scopedAgentToolDefinitions(const AgentScope &scope);
AgentToolResult runScopedAgentTool(const QString &workspace, const AgentScope &scope, const QString &name,
                                   QJsonObject arguments, const Cancellation &cancellation = {},
                                   AgentReadSession *session = nullptr,
                                   const ConnectionProfile *runtime = nullptr);
QJsonArray agentToolDefinitions();
bool isAgentDocumentWriteTool(const QString &name);
AgentToolResult runAgentTool(const QString &workspace, const QString &name, const QJsonObject &args,
                             const Cancellation &cancellation = {}, AgentReadSession *session = nullptr,
                             const ConnectionProfile *runtime = nullptr, const AgentScope *discoveryScope = nullptr);
QJsonObject agentMetadataObject(const MetadataObject &object, bool includeColumns);
}
