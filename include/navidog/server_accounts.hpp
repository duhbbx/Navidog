#pragma once

#include "database.hpp"

namespace navidog {

enum class AccountEngine {
    None, File, Postgres, Cockroach, SqlServer, Oracle, MySql, Doris, StarRocks,
    ClickHouse, H2, Db2, Mongo, Redis
};
enum class PrincipalKind { User, Role };
enum class AccountAction {
    Create, Drop, Rename, Password, Enable, Disable, Grant, Revoke, Deny
};
enum class AccountScope {
    Membership, Server, Database, Schema, Relation, Sequence, Routine,
    RedisCommand, RedisKeys, RedisChannels
};

struct ServerPrincipal {
    QString name;
    QString host;
    PrincipalKind kind = PrincipalKind::User;
    QString status;
    bool fixed = false;
};
struct ServerAccountCatalog {
    QVector<ServerPrincipal> principals;
    QString database;
    QString notice;
};
struct ServerAccountDetails {
    QStringList permissions;
    QString notice;
};
struct ServerAccountChange {
    AccountAction action = AccountAction::Create;
    ServerPrincipal principal;
    AccountScope scope = AccountScope::Membership;
    QString privilege, schema, object, extra, password;
    bool option = false;
};

AccountEngine accountEngine(DatabaseKind);
QString accountEngineDescription(AccountEngine);
QString accountScopeLabel(AccountEngine, AccountScope);
QString principalLabel(const ServerPrincipal &);
bool accountActionAvailable(AccountEngine, AccountAction, const ServerPrincipal &);
QVector<AccountScope> accountScopes(AccountEngine, PrincipalKind);
QStringList accountPrivileges(AccountEngine, AccountScope);
bool accountDelegationAvailable(AccountEngine, AccountScope);
bool accountScopeUsesSchema(AccountEngine, AccountScope);
bool accountScopeUsesObject(AccountScope);
QStringList serverAccountSchemas(Database &, const ConnectionProfile &, const Cancellation &);
QStringList serverAccountObjects(Database &, const ConnectionProfile &, AccountScope, const QString &, const Cancellation &);
ServerAccountCatalog readServerAccounts(Database &, const ConnectionProfile &, const Cancellation &);
ServerAccountDetails readServerAccountDetails(Database &, const ConnectionProfile &, const ServerPrincipal &, const Cancellation &);
QString previewServerAccountChange(const ConnectionProfile &, const ServerAccountChange &);
void applyServerAccountChange(Database &, const ConnectionProfile &, const ServerAccountChange &, const Cancellation &);

} // namespace navidog
