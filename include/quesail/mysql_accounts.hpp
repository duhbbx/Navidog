#pragma once

#include "database.hpp"

namespace quesail {

struct MySqlAccountKey {
    QString user, host;
    bool valid() const { return !host.isEmpty(); }
    bool operator==(const MySqlAccountKey &other) const {
        return user == other.user && host == other.host;
    }
};

enum class MySqlAccountState { Unknown, No, Yes };

struct MySqlAccount {
    MySqlAccountKey key;
    QString plugin, passwordChanged;
    MySqlAccountState locked = MySqlAccountState::Unknown;
    MySqlAccountState passwordExpired = MySqlAccountState::Unknown;
};

struct MySqlAccountCatalog {
    QVector<MySqlAccount> accounts;
    QStringList databases;
    QString notice;
    bool accountLocking = false;
    bool partialRevokes = false;
    bool defaultTablespace = false;
};

enum class MySqlPrivilegeScope { Global, Database, Table };
struct MySqlPrivilegeTarget {
    MySqlPrivilegeScope scope = MySqlPrivilegeScope::Database;
    QString database, table;
};

enum class MySqlAccountAction {
    Create,
    RenameHost,
    SetPassword,
    Lock,
    Unlock,
    Drop,
    Grant,
    Revoke
};
struct MySqlAccountChange {
    MySqlAccountAction action = MySqlAccountAction::Create;
    MySqlAccountKey key;
    QString newHost, password, defaultTablespace;
    MySqlPrivilegeTarget privilegesOn;
    QStringList privileges;
    bool grantOption = false;
};

bool supportsMySqlAccountWorkbench(DatabaseKind);
QString mySqlAccountLabel(const MySqlAccountKey &);
MySqlAccountCatalog readMySqlAccountCatalog(Database &, DatabaseKind,
                                            const Cancellation &);
QStringList readMySqlAccountGrants(Database &, const MySqlAccountKey &,
                                   const Cancellation &);
QStringList readMySqlPrivilegeTables(Database &, const QString &database,
                                     const Cancellation &);
QStringList mySqlScopePrivileges(MySqlPrivilegeScope, DatabaseKind = DatabaseKind::MySQL);
QString previewMySqlAccountChange(DatabaseKind, const MySqlAccountChange &,
                                  bool partialRevokes);
void applyMySqlAccountChange(Database &, const ConnectionProfile &,
                             const MySqlAccountChange &, const Cancellation &);

} // namespace quesail
