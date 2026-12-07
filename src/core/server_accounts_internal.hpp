#pragma once

#include "navidog/server_accounts.hpp"
#include <QJsonArray>
#include <QJsonObject>

namespace navidog::accounts {
bool verticaBuiltInPrincipal(const QString& name);

inline bool snowflakeSystemRole(const QString& role) {
    return QStringList{"ACCOUNTADMIN","ORGADMIN","GLOBALORGADMIN","SECURITYADMIN",
                       "SYSADMIN","USERADMIN","PUBLIC"}.contains(role.toUpper());
}

inline bool weaviateBuiltInRole(const QString& role) {
    return QStringList{"root","admin","viewer","operator_metadata_reader"}.contains(role);
}

[[noreturn]] void fail(const QString &message);
QString identifier(const QString &value, DatabaseKind kind);
void checkName(const QString &name, int max = 128, bool empty = false);
QString literal(QString value);
QString pgLiteral(QString value);
QString backslashLiteral(QString value);
QString redisArg(const QString &value);
QString jsonCommand(const QString &verb, const QJsonValue &argument, const QJsonObject &options = {});
QString gbasePrincipal(const ServerPrincipal &);
void requireGbasePrincipal(Database &,const ServerPrincipal &,const Cancellation &);
QString mysqlPrincipal(const ServerPrincipal &, AccountEngine);
QueryResult read(Database &, const QString &, const Cancellation &, QueryLimits = {5001, 4 * 1024 * 1024, 16384});
QStringList firstColumn(const QueryResult &);
QJsonObject mongoResponse(Database &, const QString &, const Cancellation &);
QString activeDatabase(Database &, const ConnectionProfile &, const Cancellation &);
QString commandChange(const ConnectionProfile &, const ServerAccountChange &, bool preview);
ServerAccountCatalog readCommandAccounts(Database &, const ConnectionProfile &, const Cancellation &);
ServerAccountDetails readCommandDetails(Database &, const ConnectionProfile &, const ServerPrincipal &, const Cancellation &);
QueryResult vectorAccountResult(Database&, const QJsonObject&, const Cancellation&, const QVector<QVariant>& parameters = {});

} // namespace navidog::accounts
