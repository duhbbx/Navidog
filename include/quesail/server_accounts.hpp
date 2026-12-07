#pragma once

#include "database.hpp"

namespace quesail {

enum class AccountEngine {
    None, File, Postgres, Cockroach, SqlServer, SqlServerInstance, Oracle, MySql, Doris, StarRocks,
    ClickHouse, H2, Db2, Mongo, Redis, Firebird, Cassandra, Snowflake, Databricks, Hive, Impala, Manticore, Spanner, Hana, Databend, Vertica, Teradata, Exasol, GBase8a, QuestDb, Tdengine, IoTDb, CnosDb, Informix, SunDb, Oscar, XuguDb, Redshift, Trino, Dremio, HsqlDb, Derby, Milvus, Weaviate, Etcd, Nacos, RisingWave, Materialize, InterSystems, Ignite3, Ignite2
};
enum class AccountRealm { Database, Instance };
enum class PrincipalKind { User, Role };
enum class AccountAction {
    Create, Drop, Rename, Password, Enable, Disable, Grant, Revoke, Deny
};
enum class AccountScope {
    Membership, Server, Database, Schema, Relation, Sequence, Routine,
    RedisCommand, RedisKeys, RedisChannels, Function, Package, EtcdKey, EtcdPrefix, NacosResource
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
    QStringList providers;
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
    QString expectedDatabase;
    bool option = false;
    AccountRealm realm = AccountRealm::Database;
    QString defaultTablespace, defaultIndexTablespace, temporaryTablespace;
    std::optional<int> tablespaceQuotaMiB;
    int permanentSpaceMiB = 0;
    QString currentPassword;
};

std::unique_ptr<Database> connectIgnite3AccountManagement(const ConnectionProfile&);
AccountEngine accountEngine(DatabaseKind, AccountRealm = AccountRealm::Database);
QString accountEngineDescription(AccountEngine);
QString accountScopeLabel(AccountEngine, AccountScope);
QString principalLabel(const ServerPrincipal &);
bool accountActionAvailable(AccountEngine, AccountAction, const ServerPrincipal &,
                            DatabaseKind = DatabaseKind::Unknown);
QVector<AccountScope> accountScopes(AccountEngine, PrincipalKind);
QStringList accountPrivileges(AccountEngine, AccountScope);
bool accountDelegationAvailable(AccountEngine, AccountScope);
bool accountScopeUsesSchema(AccountEngine, AccountScope);
bool accountScopeUsesObject(AccountScope);
QStringList serverAccountSchemas(Database &, const ConnectionProfile &, const Cancellation &);
QStringList serverAccountObjects(Database &, const ConnectionProfile &, AccountScope, const QString &, const Cancellation &);
ServerAccountCatalog readServerAccounts(Database &, const ConnectionProfile &, const Cancellation &, AccountRealm = AccountRealm::Database);
ServerAccountDetails readServerAccountDetails(Database &, const ConnectionProfile &, const ServerPrincipal &, const Cancellation &, AccountRealm = AccountRealm::Database);
struct AccountTablespaces {
    QStringList data, index, temporary;
};
AccountTablespaces accountTablespaces(Database&, const ConnectionProfile&, const Cancellation&);
QString previewServerAccountChange(const ConnectionProfile &, const ServerAccountChange &);
void applyServerAccountChange(Database &, const ConnectionProfile &, const ServerAccountChange &, const Cancellation &,
                              QString* issuedCredential = nullptr);

} // namespace quesail
