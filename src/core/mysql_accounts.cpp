#include "quesail/mysql_accounts.hpp"
#include "quesail/catalog.hpp"
#include "quesail/tablespaces.hpp"
#include <QRegularExpression>

namespace quesail {
namespace {

constexpr int maxAccounts = 5000;
constexpr int maxCatalogNames = 5000;
constexpr int maxGrants = 5000;

[[noreturn]] void fail(const QString &message) {
    throw std::runtime_error(message.toStdString());
}

void validateName(const QString &value, int limit, bool allowEmpty = false) {
    static const QRegularExpression controls("[\\x00-\\x1f\\x7f]");
    if ((!allowEmpty && value.isEmpty()) || value.size() > limit ||
        controls.match(value).hasMatch())
        fail("账号或对象名称为空、过长，或包含控制字符。");
}

QString quote(const QString &value) {
    return quoteIdentifier(value, DatabaseKind::MySQL);
}

QString account(const MySqlAccountKey &key, bool allowAnonymous = true) {
    validateName(key.user, 128, allowAnonymous);
    validateName(key.host, 255);
    // Backtick-quoted account components work under all MySQL SQL modes.
    return quote(key.user) + "@" + quote(key.host);
}

QString passwordLiteral(QString password) {
    if (password.isEmpty() || password.size() > 1024 ||
        password.contains(QChar::Null))
        fail("请输入非空密码（最多 1024 字符）。");
    password.replace("\\", "\\\\");
    password.replace("'", "''");
    return "'" + password + "'";
}

QString hexLiteral(const QString &name) {
    return "X'" + QString::fromLatin1(name.toUtf8().toHex()) + "'";
}

bool usesPassword(MySqlAccountAction action) {
    return action == MySqlAccountAction::Create ||
           action == MySqlAccountAction::SetPassword;
}

QueryResult checked(Database &db, const QString &sql,
                    const Cancellation &cancel,
                    QueryLimits limits = {1, 32768, 4096}) {
    if (cancel->load())
        fail("操作已取消。");
    auto result = db.executeDefinition(sql, limits, cancel);
    if (result.cancelled || cancel->load())
        fail("操作已取消。");
    if (!result.error.isEmpty())
        fail(result.error);
    return result;
}

MySqlAccountState flag(const QVariant &value, bool defaultFalse = false) {
    if (value.isNull())
        return defaultFalse ? MySqlAccountState::No
                            : MySqlAccountState::Unknown;
    const auto normalized = value.toString().toLower();
    if (normalized == "y" || normalized == "true" || normalized == "1")
        return MySqlAccountState::Yes;
    if (normalized == "n" || normalized == "false" || normalized == "0")
        return MySqlAccountState::No;
    return MySqlAccountState::Unknown;
}

bool partialRevokes(Database &db, DatabaseKind kind,
                    const Cancellation &cancel) {
    if (!usesStandardMySqlDialect(kind))
        return false;
    const auto rows =
        checked(db, "SHOW VARIABLES WHERE Variable_name = 'partial_revokes'",
                cancel)
            .rows;
    return !rows.isEmpty() && rows.front().value(1).toString().compare(
                                  "ON", Qt::CaseInsensitive) == 0;
}

QString targetSql(const MySqlPrivilegeTarget &target, bool literalDatabase) {
    if (target.scope == MySqlPrivilegeScope::Global)
        return "*.*";
    validateName(target.database, 64);
    if (target.scope == MySqlPrivilegeScope::Table) {
        validateName(target.table, 64);
        return quote(target.database) + "." + quote(target.table);
    }
    auto name = target.database;
    if (name.contains('\\'))
        fail("数据库名称含反斜杠，无法使用精确库级授权。");
    if (!literalDatabase) {
        name.replace("%", "\\%");
        name.replace("_", "\\_");
    }
    return quote(name) + ".*";
}

QString changeSql(DatabaseKind kind, const MySqlAccountChange &change,
                  bool literalDatabase, bool preview) {
    if (!supportsMySqlAccountWorkbench(kind))
        fail("当前连接不支持 MySQL 用户与权限管理。");
    const bool distributed = kind == DatabaseKind::PolarDbX;
    if (distributed && (change.action == MySqlAccountAction::RenameHost ||
        change.action == MySqlAccountAction::Lock || change.action == MySqlAccountAction::Unlock))
        fail("此账号操作请在 PolarDB-X 控制台完成。");
    const auto user =
        account(change.key, change.action != MySqlAccountAction::Create);
    const QString password =
        usesPassword(change.action)
            ? (preview ? "'[密码已隐藏]'" : passwordLiteral(change.password))
            : QString{};
    switch (change.action) {
    case MySqlAccountAction::Create: {
        if (distributed && !QRegularExpression("^[A-Za-z][A-Za-z0-9]{3,19}$").match(change.key.user).hasMatch())
            fail("PolarDB-X 用户名需为 4–20 位英文字母或数字，并以字母开头。");
        auto sql = "CREATE USER " + user + " IDENTIFIED BY " + password;
        if (!change.defaultTablespace.isEmpty()) {
            if (kind != DatabaseKind::OceanBase)
                fail("当前连接不支持设置用户默认表空间。");
            validateName(change.defaultTablespace, 64);
            sql += " DEFAULT TABLESPACE " + quote(change.defaultTablespace);
        }
        return sql;
    }
    case MySqlAccountAction::RenameHost:
        return "RENAME USER " + user + " TO " +
               account({change.key.user, change.newHost});
    case MySqlAccountAction::SetPassword:
        return "SET PASSWORD FOR " + user + " = " +
               (kind == DatabaseKind::MariaDB || distributed ? "PASSWORD(" + password + ")"
                                              : password);
    case MySqlAccountAction::Lock:
        return "ALTER USER " + user + " ACCOUNT LOCK";
    case MySqlAccountAction::Unlock:
        return "ALTER USER " + user + " ACCOUNT UNLOCK";
    case MySqlAccountAction::Drop:
        return "DROP USER " + user;
    case MySqlAccountAction::Grant:
    case MySqlAccountAction::Revoke: {
        const auto allowed = mySqlScopePrivileges(change.privilegesOn.scope,kind);
        if (distributed && change.privilegesOn.scope == MySqlPrivilegeScope::Global)
            fail("PolarDB-X 账号工作台仅支持数据库和表级授权。");
        QStringList privileges;
        for (const auto &privilege : change.privileges) {
            if (!allowed.contains(privilege))
                fail("该权限不适用于所选范围。");
            if (!privileges.contains(privilege))
                privileges << privilege;
        }
        if (privileges.isEmpty())
            fail("请勾选至少一项权限。");
        const bool grant = change.action == MySqlAccountAction::Grant;
        const auto target = targetSql(change.privilegesOn, literalDatabase || distributed);
        return (grant ? "GRANT " : "REVOKE ") + privileges.join(", ") + " ON " +
               target + (grant ? " TO " : " FROM ") + user +
               (grant && change.grantOption ? " WITH GRANT OPTION" : "");
    }
    }
    fail("未知账号操作。");
}

QStringList values(const QueryResult &result, int max, const QString &error) {
    if (result.truncated || result.cellTruncated || result.rows.size() > max)
        fail(error);
    QStringList names;
    for (const auto &row : result.rows)
        names << row.value(0).toString();
    return names;
}

} // namespace

bool supportsMySqlAccountWorkbench(DatabaseKind kind) {
    return usesStandardMySqlDialect(kind) || kind == DatabaseKind::MariaDB ||
           kind == DatabaseKind::OceanBase || kind == DatabaseKind::PolarDbX;
}

QString mySqlAccountLabel(const MySqlAccountKey &key) {
    return (key.user.isEmpty() ? QString("(匿名)") : key.user) + "@" + key.host;
}

MySqlAccountCatalog readMySqlAccountCatalog(Database &db, DatabaseKind kind,
                                            const Cancellation &cancel) {
    if (!supportsMySqlAccountWorkbench(kind))
        fail("当前连接不支持用户与权限工作台。");
    MySqlAccountCatalog catalog;
    catalog.defaultTablespace = kind == DatabaseKind::OceanBase &&
        supportsOceanBaseMySqlDefaultTablespace(db.serverVersion());
    const auto sql =
        kind == DatabaseKind::MariaDB
            ? "SELECT User,Host,JSON_VALUE(Priv,'$.plugin'),"
              "JSON_VALUE(Priv,'$.account_locked'),"
              "COALESCE(JSON_VALUE(Priv,'$.password_last_changed'),1)=0,"
              "FROM_UNIXTIME(NULLIF(JSON_VALUE(Priv,'$.password_last_changed'),0)) "
              "FROM mysql.global_priv "
              "WHERE COALESCE(JSON_VALUE(Priv,'$.is_role'),0)=0 "
              "ORDER BY User,Host LIMIT 5001"
            : "SELECT "
              "User,Host,plugin,account_locked,password_expired,password_last_"
              "changed "
              "FROM mysql.user ORDER BY User,Host LIMIT 5001";
    QueryResult result;
    bool details = true;
    try {
        result =
            checked(db, sql, cancel, {maxAccounts + 1, 4 * 1024 * 1024, 4096});
        catalog.accountLocking = kind != DatabaseKind::PolarDbX;
    } catch (const std::exception &detailsError) {
        details = false;
        if (cancel->load())
            throw;
        try {
            const auto basic =
                kind == DatabaseKind::MariaDB
                    ? "SELECT User,Host,plugin FROM mysql.user WHERE "
                      "BINARY is_role=X'4E' ORDER BY User,Host LIMIT 5001"
                    : kind == DatabaseKind::PolarDbX
                        ? "SELECT User,Host,NULL FROM mysql.user ORDER BY User,Host LIMIT 5001"
                        : "SELECT User,Host,plugin FROM mysql.user ORDER BY User,Host LIMIT 5001";
            result = checked(db, basic, cancel,
                             {maxAccounts + 1, 4 * 1024 * 1024, 4096});
            catalog.notice = "服务器未提供完整账号状态。 " +
                             QString::fromUtf8(detailsError.what()).left(512);
        } catch (const std::exception &listError) {
            if (cancel->load())
                throw;
            auto row =
                checked(db, "SELECT CURRENT_USER()", cancel).rows.value(0);
            auto current = row.value(0).toString();
            const auto split = current.lastIndexOf('@');
            if (split < 0)
                fail("无法读取账号目录或当前账号。");
            result.rows = {{current.left(split), current.mid(split + 1)}};
            catalog.notice = "账号目录读取失败，仅显示当前账号。 " +
                             QString::fromUtf8(listError.what()).left(512);
        }
    }
    for (int i = 0; i < result.rows.size() && i < maxAccounts; ++i) {
        const auto &row = result.rows.at(i);
        MySqlAccount entry;
        entry.key = {row.value(0).toString(), row.value(1).toString()};
        entry.plugin = row.value(2).toString();
        if (details) {
            entry.locked = flag(row.value(3), kind == DatabaseKind::MariaDB);
            entry.passwordExpired = flag(row.value(4));
            entry.passwordChanged = row.value(5).toString();
        }
        catalog.accounts << std::move(entry);
    }
    if (result.rows.size() > maxAccounts || result.truncated)
        catalog.notice += " 账号列表最多显示 5000 条。";
    try {
        catalog.databases =
            values(checked(db, "SHOW DATABASES", cancel,
                           {maxCatalogNames + 1, 2 * 1024 * 1024, 1024}),
                   maxCatalogNames, "可见数据库超过 5000 个。");
    } catch (...) {
        if (cancel->load())
            throw;
        catalog.notice += " 无法加载数据库范围。";
    }
    try {
        catalog.partialRevokes = partialRevokes(db, kind, cancel);
    } catch (...) {
        if (cancel->load())
            throw;
        catalog.notice += " 提交前将重新检查库级授权规则。";
    }
    return catalog;
}

QStringList readMySqlAccountGrants(Database &db, const MySqlAccountKey &key,
                                   const Cancellation &cancel) {
    auto grants = values(checked(db, "SHOW GRANTS FOR " + account(key), cancel,
                                 {maxGrants + 1, 2 * 1024 * 1024, 65536}),
                         maxGrants, "授权明细超过显示上限。");
    // MariaDB versions can embed authentication hashes in SHOW GRANTS.
    // Remove the authentication clause before handing any text to the UI.
    static const QRegularExpression authentication(
        "\\bIDENTIFIED\\s+(?:BY|WITH|VIA)\\b",
        QRegularExpression::CaseInsensitiveOption);
    for (auto &grant : grants) {
        const auto match = authentication.match(grant);
        if (match.hasMatch())
            grant = grant.left(match.capturedStart()).trimmed() +
                    " /* 认证信息已隐藏 */";
    }
    return grants;
}

QStringList readMySqlPrivilegeTables(Database &db, const QString &database,
                                     const Cancellation &cancel) {
    validateName(database, 64);
    return values(checked(db,
                          "SELECT TABLE_NAME FROM information_schema.TABLES "
                          "WHERE CAST(TABLE_SCHEMA AS BINARY)=" +
                              hexLiteral(database) +
                              " ORDER BY TABLE_NAME LIMIT 5001",
                          cancel, {maxCatalogNames + 1, 2 * 1024 * 1024, 1024}),
                  maxCatalogNames, "该数据库的可见表超过 5000 个。");
}

QStringList mySqlScopePrivileges(MySqlPrivilegeScope scope, DatabaseKind kind) {
    if (kind == DatabaseKind::PolarDbX)
        return {"CREATE","DROP","ALTER","INDEX","INSERT","DELETE","UPDATE","SELECT"};
    QStringList result = {"SELECT",     "INSERT",      "UPDATE",    "DELETE",
                          "CREATE",     "DROP",        "ALTER",     "INDEX",
                          "REFERENCES", "CREATE VIEW", "SHOW VIEW", "TRIGGER"};
    if (scope != MySqlPrivilegeScope::Table)
        result << "CREATE TEMPORARY TABLES" << "LOCK TABLES" << "EXECUTE"
               << "CREATE ROUTINE" << "ALTER ROUTINE" << "EVENT";
    if (scope == MySqlPrivilegeScope::Global)
        result << "CREATE USER" << "SHOW DATABASES" << "PROCESS" << "RELOAD"
               << "FILE" << "REPLICATION CLIENT" << "REPLICATION SLAVE";
    return result;
}

QString previewMySqlAccountChange(DatabaseKind kind,
                                  const MySqlAccountChange &change,
                                  bool literalDatabase) {
    return changeSql(kind, change, literalDatabase, true);
}

void applyMySqlAccountChange(Database &db, const ConnectionProfile &profile,
                             const MySqlAccountChange &change,
                             const Cancellation &cancel) {
    if (profile.readOnly || profile.http.enabled)
        fail("账号变更需要可写的直连或 SSH 连接。");
    bool literalDatabase = false;
    if ((change.action == MySqlAccountAction::Grant ||
         change.action == MySqlAccountAction::Revoke) &&
        change.privilegesOn.scope == MySqlPrivilegeScope::Database)
        literalDatabase = partialRevokes(db, profile.driver, cancel);
    if (!change.defaultTablespace.isEmpty() &&
        (profile.driver != DatabaseKind::OceanBase ||
         !supportsOceanBaseMySqlDefaultTablespace(db.serverVersion())))
        fail("设置用户默认表空间需要 OceanBase MySQL 5.0.1 或更新版本。");
    const auto sql = changeSql(profile.driver, change, literalDatabase, false);
    const bool password = usesPassword(change.action);
    if (password || (profile.driver == DatabaseKind::MariaDB &&
                     change.action == MySqlAccountAction::Grant)) {
        auto mode = checked(db, "SELECT @@SESSION.sql_mode", cancel)
                        .rows.value(0)
                        .value(0)
                        .toString();
        auto modes = mode.split(',', Qt::SkipEmptyParts);
        if (password)
            modes.removeAll("NO_BACKSLASH_ESCAPES");
        // Older MariaDB allows GRANT to create a missing account. A stale
        // selection must fail instead of implicitly creating an account.
        if (profile.driver == DatabaseKind::MariaDB &&
            change.action == MySqlAccountAction::Grant &&
            !modes.contains("NO_AUTO_CREATE_USER"))
            modes << "NO_AUTO_CREATE_USER";
        const auto normalized = modes.join(',');
        if (!QRegularExpression("^[A-Z0-9_,]*$").match(normalized).hasMatch())
            fail("无法识别会话 SQL 模式。");
        checked(db, "SET SESSION sql_mode='" + normalized + "'", cancel);
    }
    if (password) {
        try {
            checked(db, sql, cancel);
        } catch (...) {
            if (cancel->load())
                fail("操作已取消，请刷新账号状态。");
            fail("服务器拒绝账号变更。请检查账号是否存在、连接权限和服务器密码"
                 "策略。");
        }
    } else {
        checked(db, sql, cancel);
    }
}

} // namespace quesail
