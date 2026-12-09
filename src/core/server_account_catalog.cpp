#include "quesail/intersystems.hpp"
#include "dremio.hpp"
#include "quesail/informix.hpp"
#include "databend_table.hpp"
#include "quesail/hive_catalog.hpp"
#include "quesail/bigquery.hpp"
#include "quesail/impala_catalog.hpp"
#include "quesail/manticore.hpp"
#include "postgres_catalog_names.hpp"
#include "server_accounts_internal.hpp"
#include "quesail/tdengine.hpp"
#include "quesail/iotdb.hpp"
#include "quesail/cnosdb.hpp"
#include "quesail/snowflake_catalog.hpp"
#include "quesail/databricks_catalog.hpp"
#include "quesail/vector_service.hpp"
#include <QRegularExpression>
#include <QJsonDocument>
#include <QSet>
#include <QVersionNumber>
#include <algorithm>

namespace quesail {
using E = AccountEngine;
using P = PrincipalKind;
using S = AccountScope;
using namespace accounts;

namespace {
QVariant showField(const QueryResult& result,const QVector<QVariant>& row,const QString& name) {
    const auto column=std::find_if(result.columns.cbegin(),result.columns.cend(),[&](const auto& label) {
        return label.compare(name,Qt::CaseInsensitive)==0;
    });
    return column==result.columns.cend() ? QVariant{} : row.value(column-result.columns.cbegin());
}

template<class Load>
void readSection(QString &notice, const Cancellation &cancel, const QString &label, Load load) {
    try {
        load();
    } catch (const std::exception &error) {
        if (cancel->load())
            throw;
        if (!notice.isEmpty())
            notice += "\n";
        notice += label + " · " + QString::fromUtf8(error.what()).left(300);
    }
}

void appendPrincipals(ServerAccountCatalog &catalog, const QueryResult &result, P kind) {
    for (const auto &row : result.rows)
        catalog.principals << ServerPrincipal{row.value(0).toString(), {}, kind,
                                              row.value(1).toString(), row.value(2).toBool()};
}

void appendRows(ServerAccountDetails &details, const QueryResult &result, const QString &section = {}) {
    for (const auto &row : result.rows) {
        QStringList parts;
        if (!section.isEmpty())
            parts << section;
        for (const auto &cell : row)
            if (!cell.toString().isEmpty())
                parts << cell.toString();
        details.permissions << parts.join("  ·  ");
    }
}

void catalogPg(Database &db, const ConnectionProfile &p, const Cancellation &cancel,
               ServerAccountCatalog &out) {
    if (accountEngine(p.driver) == E::Cockroach) {
        for (const auto &row : read(db, "SHOW USERS", cancel).rows) {
            const auto name = row.value(0).toString();
            const auto options = row.value(1).toString();
            const auto role = options.contains("NOLOGIN", Qt::CaseInsensitive);
            out.principals << ServerPrincipal{name, {}, role ? P::Role : P::User, options,
                                              name == "root" || name == "admin" || name == "public"};
        }
        return;
    }
    const PostgresCatalogNames names(p.driver);
    const auto result = read(db,
        "SELECT rolname,CASE WHEN rolcanlogin THEN 1 ELSE 0 END,CASE WHEN rolsuper THEN 1 ELSE 0 END,"
        "CASE WHEN rolcreaterole THEN 1 ELSE 0 END,CASE WHEN rolcreatedb THEN 1 ELSE 0 END,CASE WHEN rolname=current_user THEN 1 ELSE 0 END "
        "FROM " + names.object("roles") + " ORDER BY rolname LIMIT 5001", cancel);
    for (const auto &row : result.rows) {
        const auto name = row.value(0).toString();
        QStringList status;
        const bool canLogin = row.value(1).toBool();
        status << (canLogin ? "LOGIN" : "NOLOGIN");
        if (row.value(2).toBool()) status << "SUPERUSER";
        if (row.value(3).toBool()) status << "CREATEROLE";
        if (row.value(4).toBool()) status << "CREATEDB";
        out.principals << ServerPrincipal{name, {}, canLogin ? P::User : P::Role, status.join(" · "),
                                          name.startsWith(names.prefix) || row.value(5).toBool()};
    }
}

void catalogOracle(Database &db, const ConnectionProfile& profile, const Cancellation &cancel, ServerAccountCatalog &out) {
    const bool yashan = profile.driver == DatabaseKind::YashanDb;
    readSection(out.notice, cancel, "用户目录", [&] {
        try {
            if (yashan) {
                appendPrincipals(out, read(db, "SELECT username,account_status,CASE WHEN database_maintained='Y' OR "
                    "username=SYS_CONTEXT('USERENV','SESSION_USER') THEN 1 ELSE 0 END FROM SYS.DBA_USERS "
                    "ORDER BY username FETCH FIRST 5001 ROWS ONLY", cancel), P::User);
                return;
            }
            appendPrincipals(out, read(db, "SELECT username,account_status,CASE WHEN username IN "
                "('SYS','SYSTEM') OR username=USER THEN 1 ELSE 0 END "
                "FROM (SELECT username,account_status FROM dba_users ORDER BY username) WHERE ROWNUM<=5001", cancel), P::User);
        } catch (const std::exception &) {
            if (cancel->load()) throw;
            appendPrincipals(out, read(db, "SELECT username,NULL,CASE WHEN username IN ('SYS','SYSTEM') OR username=USER "
                "THEN 1 ELSE 0 END FROM (SELECT username FROM all_users ORDER BY username) WHERE ROWNUM<=5001", cancel), P::User);
            out.notice = "连接可查看 ALL_USERS。账号状态需要 DBA_USERS 读取权限。";
        }
    });
    readSection(out.notice, cancel, "角色目录", [&] {
        try {
            if (yashan) {
                appendPrincipals(out, read(db, "SELECT role,type,CASE WHEN sys_maintained='YES' THEN 1 ELSE 0 END "
                    "FROM SYS.DBA_ROLES ORDER BY role FETCH FIRST 5001 ROWS ONLY", cancel), P::Role);
                return;
            }
            appendPrincipals(out, read(db, "SELECT role,authentication_type,0 FROM "
                "(SELECT role,authentication_type FROM dba_roles ORDER BY role) WHERE ROWNUM<=5001", cancel), P::Role);
        } catch (const std::exception &) {
            if (cancel->load()) throw;
            appendPrincipals(out, read(db, QString(yashan ? "SELECT granted_role,admin_option,1 FROM user_role_privs " :
                "SELECT granted_role,admin_option,0 FROM user_role_privs ") +
                "WHERE ROWNUM<=5001 ORDER BY granted_role", cancel), P::Role);
            if (!out.notice.isEmpty()) out.notice += "\n";
            out.notice += "角色列表仅显示当前用户获得的角色。";
        }
    });
}

void catalogMySql(Database &db, const ConnectionProfile &p, const Cancellation &cancel, ServerAccountCatalog &out) {
    const auto engine = accountEngine(p.driver);
    if (engine == E::MySql) {
        const bool supportsRoleVersion = p.driver == DatabaseKind::CustomMySql || p.driver == DatabaseKind::PolarDbXStandard || p.driver == DatabaseKind::GreatSql;
        const auto version = supportsRoleVersion ? QVersionNumber::fromString(db.serverVersion()) : QVersionNumber{};
        const bool customMySqlRoles = p.driver != DatabaseKind::CustomMySql ||
            (version >= QVersionNumber(8,0) && !db.serverVersion().contains("MariaDB",Qt::CaseInsensitive));
        QSet<QPair<QString,QString>> memberships;
        if (customMySqlRoles && p.driver != DatabaseKind::TdSql && p.driver != DatabaseKind::GoldenDb && (version.isNull() || version >= QVersionNumber(8,0))) readSection(out.notice, cancel, "角色目录", [&] {
            try {
                for (const auto &row : read(db, "SELECT DISTINCT FROM_USER,FROM_HOST FROM mysql.role_edges LIMIT 5001", cancel).rows)
                    memberships.insert({row.value(0).toString(), row.value(1).toString()});
            } catch (const std::exception &) {
                if (cancel->load()) throw;
                for (const auto &row : read(db, "SELECT DISTINCT granted_role,granted_role_host FROM information_schema.applicable_roles LIMIT 5001", cancel).rows)
                    memberships.insert({row.value(0).toString(), row.value(1).toString()});
            }
        });
        const auto list=[&] {
            try {
                return read(db, "SELECT User,Host,plugin,CASE WHEN account_locked='Y' "
                    "AND COALESCE(authentication_string,'')='' THEN 1 ELSE 0 END "
                    "FROM mysql.user ORDER BY User,Host LIMIT 5001", cancel);
            } catch (const std::exception &) {
                if (cancel->load()) throw;
                try {
                    return read(db, "SELECT User,Host,plugin FROM mysql.user ORDER BY User,Host LIMIT 5001", cancel);
                } catch (const std::exception&) {
                    if ((!supportsRoleVersion && p.driver != DatabaseKind::Dolt && p.driver != DatabaseKind::TdSql && p.driver != DatabaseKind::GoldenDb) ||
                        cancel->load()) throw;
                    const auto self = read(db,"SELECT CURRENT_USER()",cancel).rows.value(0).value(0).toString();
                    const auto separator = self.lastIndexOf('@');
                    if (separator < 0) throw;
                    out.principals << ServerPrincipal{self.left(separator),self.mid(separator+1),P::User,{},true};
                    if (!out.notice.isEmpty()) out.notice += '\n';
                    out.notice += "账号目录需要额外权限，当前仅显示已认证的账号。";
                    return QueryResult{};
                }
            }
        }();
        for (const auto &row : list.rows) {
            const auto name = row.value(0).toString();
            const auto host = row.value(1).toString();
            const bool role = memberships.contains({name,host}) || row.value(3).toBool();
            out.principals << ServerPrincipal{name, host, role ? P::Role : P::User,
                                              row.value(2).toString(), false};
        }
        return;
    }
    auto parseIdentity = [](const QString &identity) {
        static const QRegularExpression quoted(R"re(^['`](.*)['`]@['`](.*)['`]$)re");
        auto match = quoted.match(identity);
        if (match.hasMatch())
            return ServerPrincipal{match.captured(1), match.captured(2), P::User, {}, false};
        const auto at = identity.lastIndexOf('@');
        return ServerPrincipal{at < 0 ? identity : identity.left(at),
                               at < 0 ? "%" : identity.mid(at + 1), P::User, {}, false};
    };
    readSection(out.notice, cancel, "用户目录", [&] {
        const auto list = read(db, engine == E::Doris ? "SHOW ALL GRANTS" : "SHOW USERS", cancel);
        for (const auto &row : list.rows)
            out.principals << parseIdentity(row.value(0).toString());
    });
    readSection(out.notice, cancel, "角色目录", [&] {
        appendPrincipals(out, read(db, "SHOW ROLES", cancel), P::Role);
    });
}

void detailsPg(Database &db, const ConnectionProfile &p, const ServerPrincipal &principal,
               const Cancellation &cancel, ServerAccountDetails &details) {
    if (accountEngine(p.driver) == E::Cockroach) {
        auto grants=read(db,"SHOW GRANTS FOR "+identifier(principal.name,p.driver),cancel);
        const int grantee=grants.columns.indexOf("grantee");
        if (grantee>=0) {
            auto &rows=grants.rows;
            rows.erase(std::remove_if(rows.begin(),rows.end(),[&](const auto &row) {
                return row.value(grantee).toString()!=principal.name;
            }),rows.end());
        }
        appendRows(details,grants);
        readSection(details.notice,cancel,"所属角色",[&] {
            appendRows(details,read(db,"SELECT role,CASE WHEN \"isAdmin\" THEN 'ADMIN OPTION' ELSE NULL END "
                "FROM system.role_members WHERE member="+pgLiteral(principal.name)+" ORDER BY role LIMIT 5001",cancel),"角色");
        });
        if (principal.kind==P::Role)
            readSection(details.notice,cancel,"角色成员列表",[&] {
                appendRows(details,read(db,"SELECT member,CASE WHEN \"isAdmin\" THEN 'ADMIN OPTION' ELSE NULL END "
                    "FROM system.role_members WHERE role="+pgLiteral(principal.name)+" ORDER BY member LIMIT 5001",cancel),"成员");
            });
        return;
    }
    const PostgresCatalogNames names(p.driver);
    const auto grantee = "=(SELECT oid FROM " + names.object("roles") + " WHERE rolname=" + pgLiteral(principal.name) + ")";
    readSection(details.notice, cancel, "角色成员", [&] {
        appendRows(details, read(db, names.qualifyCatalogSql("SELECT r.rolname,CASE WHEN m.admin_option THEN 'ADMIN OPTION' END,g.rolname "
            "FROM pg_catalog.pg_auth_members m JOIN pg_catalog.pg_roles r ON r.oid=m.roleid "
            "LEFT JOIN pg_catalog.pg_roles g ON g.oid=m.grantor WHERE m.member") + grantee +
            " ORDER BY r.rolname,g.rolname LIMIT 5001", cancel), "角色");
    });
    if (principal.kind==P::Role)
        readSection(details.notice,cancel,"角色成员列表",[&] {
            appendRows(details,read(db,names.qualifyCatalogSql("SELECT member.rolname,CASE WHEN m.admin_option THEN 'ADMIN OPTION' END "
                "FROM pg_catalog.pg_auth_members m JOIN pg_catalog.pg_roles member ON member.oid=m.member "
                "WHERE m.roleid")+grantee+" ORDER BY member.rolname LIMIT 5001",cancel),"成员");
        });
    readSection(details.notice, cancel, "直接权限", [&] {
        try {
            const auto result = read(db, names.qualifyCatalogSql(
                "SELECT source, target,privilege_type,CASE WHEN is_grantable THEN 'GRANT OPTION' END, "
                "pg_catalog.pg_get_userbyid(grantor) FROM ("
                "SELECT '数据库' AS source, quote_ident(d.datname) AS target,a.* FROM pg_catalog.pg_database d "
                "CROSS JOIN LATERAL pg_catalog.aclexplode(d.datacl) a WHERE d.datname=current_database() "
                "UNION ALL SELECT '架构',quote_ident(n.nspname),a.* FROM pg_catalog.pg_namespace n "
                "CROSS JOIN LATERAL pg_catalog.aclexplode(n.nspacl) a "
                "UNION ALL SELECT CASE WHEN c.relkind='S' THEN '序列' ELSE '对象' END,"
                "quote_ident(n.nspname)||'.'||quote_ident(c.relname),a.* FROM pg_catalog.pg_class c "
                "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace CROSS JOIN LATERAL pg_catalog.aclexplode(c.relacl) a "
                "UNION ALL SELECT '例程',p.oid::regprocedure::text,a.* FROM pg_catalog.pg_proc p "
                "CROSS JOIN LATERAL pg_catalog.aclexplode(p.proacl) a"
                ") grants WHERE grantee") + grantee + " ORDER BY source,target,privilege_type LIMIT 5001", cancel);
            appendRows(details,result);
        } catch (const std::exception &) {
            if (cancel->load()) throw;
            const auto key=pgLiteral(principal.name);
            appendRows(details,read(db,"SELECT table_schema,table_name,privilege_type,grantor,is_grantable "
                "FROM information_schema.table_privileges WHERE grantee="+key+
                " ORDER BY table_schema,table_name,privilege_type LIMIT 5001",cancel),"可见表权限");
            if (!details.notice.isEmpty()) details.notice+="\n";
            details.notice+="服务器未提供完整 ACL 目录，当前显示连接可见的表权限。";
        }
    });
}

void detailsSqlServer(Database &db, const QString &key, P kind, const Cancellation &cancel, ServerAccountDetails &details) {
    if (kind==P::Role)
        readSection(details.notice,cancel,"角色成员列表",[&] {
            appendRows(details,read(db,"SELECT TOP 5001 member.name FROM sys.database_role_members m "
                "JOIN sys.database_principals member ON member.principal_id=m.member_principal_id "
                "WHERE m.role_principal_id=DATABASE_PRINCIPAL_ID(N"+key+") ORDER BY member.name",cancel),"成员");
        });
    readSection(details.notice, cancel, "角色成员", [&] {
        appendRows(details, read(db, "SELECT TOP 5001 r.name FROM sys.database_role_members m "
            "JOIN sys.database_principals r ON r.principal_id=m.role_principal_id "
            "WHERE m.member_principal_id=DATABASE_PRINCIPAL_ID(N" + key + ") ORDER BY r.name", cancel), "角色");
    });
    readSection(details.notice, cancel, "直接权限", [&] {
        appendRows(details, read(db, "SELECT TOP 5001 p.state_desc,p.permission_name,"
            "CASE WHEN p.class=0 THEN DB_NAME() WHEN p.class=3 THEN QUOTENAME(s.name) "
            "WHEN p.class=1 THEN COALESCE(QUOTENAME(OBJECT_SCHEMA_NAME(p.major_id))+'.'+"
            "QUOTENAME(OBJECT_NAME(p.major_id))+COALESCE('.'+QUOTENAME(COL_NAME(p.major_id,p.minor_id)),''),"
            "CONVERT(varchar(20),p.major_id)) ELSE p.class_desc+' #'+CONVERT(varchar(20),p.major_id) END,"
            "USER_NAME(p.grantor_principal_id) FROM sys.database_permissions p "
            "LEFT JOIN sys.schemas s ON p.class=3 AND s.schema_id=p.major_id "
            "WHERE p.grantee_principal_id=DATABASE_PRINCIPAL_ID(N" + key + ") ORDER BY p.class,p.major_id,p.minor_id,p.permission_name", cancel));
    });
}

void detailsSqlServerInstance(Database &db, const QString &key, P kind, const Cancellation &cancel,
                              ServerAccountDetails &details) {
    const auto id="(SELECT principal_id FROM sys.server_principals WHERE name=N"+key+")";
    readSection(details.notice,cancel,"所属角色",[&] {
        appendRows(details,read(db,"SELECT TOP 5001 r.name FROM sys.server_role_members m "
            "JOIN sys.server_principals r ON r.principal_id=m.role_principal_id "
            "WHERE m.member_principal_id="+id+" ORDER BY r.name",cancel),"角色");
    });
    if (kind==P::Role)
        readSection(details.notice,cancel,"角色成员列表",[&] {
            appendRows(details,read(db,"SELECT TOP 5001 member.name FROM sys.server_role_members m "
                "JOIN sys.server_principals member ON member.principal_id=m.member_principal_id "
                "WHERE m.role_principal_id="+id+" ORDER BY member.name",cancel),"成员");
        });
    readSection(details.notice,cancel,"实例权限",[&] {
        appendRows(details,read(db,"SELECT TOP 5001 p.state_desc,p.permission_name,p.class_desc,"
            "CASE WHEN p.class=101 THEN sp.name ELSE CONVERT(varchar(32),p.major_id) END,grantor.name "
            "FROM sys.server_permissions p LEFT JOIN sys.server_principals sp ON p.class=101 AND sp.principal_id=p.major_id "
            "LEFT JOIN sys.server_principals grantor ON grantor.principal_id=p.grantor_principal_id "
            "WHERE p.grantee_principal_id="+id+" ORDER BY p.class,p.major_id,p.permission_name",cancel));
    });
}

void detailsOracle(Database &db, const QString &name, P kind, const Cancellation &cancel,
                   ServerAccountDetails &details, bool yashan) {
    const QString option = yashan ? "'Y'" : "'YES'";
    const QString owner = yashan ? "owner" : "table_schema";
    if (kind==P::Role)
        readSection(details.notice,cancel,"角色成员列表",[&] {
            appendRows(details,read(db,"SELECT grantee,CASE WHEN admin_option=" + option + " THEN 'ADMIN OPTION' END "
                "FROM dba_role_privs WHERE granted_role="+name+" AND ROWNUM<=5001 ORDER BY grantee",cancel),"成员");
        });
    readSection(details.notice, cancel, "角色成员", [&] {
        try {
            appendRows(details, read(db, "SELECT granted_role,CASE WHEN admin_option=" + option + " THEN 'ADMIN OPTION' END "
                "FROM dba_role_privs WHERE grantee=" + name + " AND ROWNUM<=5001 ORDER BY granted_role", cancel), "角色");
        } catch (const std::exception &) {
            if (cancel->load()) throw;
            appendRows(details, read(db, "SELECT granted_role,CASE WHEN admin_option=" + option + " THEN 'ADMIN OPTION' END "
                "FROM user_role_privs WHERE username=" + name + " AND ROWNUM<=5001 ORDER BY granted_role", cancel), "角色");
            details.notice += "角色成员使用 USER_ROLE_PRIVS 的可见范围。";
        }
    });
    readSection(details.notice, cancel, "系统权限", [&] {
        try {
            appendRows(details, read(db, "SELECT privilege,CASE WHEN admin_option=" + option + " THEN 'ADMIN OPTION' END "
                "FROM dba_sys_privs WHERE grantee=" + name + " AND ROWNUM<=5001 ORDER BY privilege", cancel), "系统");
        } catch (const std::exception &) {
            if (cancel->load()) throw;
            appendRows(details, read(db, "SELECT privilege,CASE WHEN admin_option=" + option + " THEN 'ADMIN OPTION' END "
                "FROM user_sys_privs WHERE username=" + name + " AND ROWNUM<=5001 ORDER BY privilege", cancel), "系统");
            if (!details.notice.isEmpty()) details.notice += "\n";
            details.notice += "系统权限使用 USER_SYS_PRIVS 的可见范围。";
        }
    });
    readSection(details.notice, cancel, "对象权限", [&] {
        try {
            appendRows(details, read(db, "SELECT owner,table_name,privilege,CASE WHEN grantable=" + option + " THEN 'GRANT OPTION' END,grantor "
                "FROM dba_tab_privs WHERE grantee=" + name + " AND ROWNUM<=5001 ORDER BY owner,table_name,privilege", cancel), "对象");
        } catch (const std::exception &) {
            if (cancel->load()) throw;
            appendRows(details, read(db, "SELECT " + owner + ",table_name,privilege,CASE WHEN grantable=" + option + " THEN 'GRANT OPTION' END,grantor "
                "FROM all_tab_privs WHERE grantee=" + name + " AND ROWNUM<=5001 ORDER BY " + owner + ",table_name,privilege", cancel), "对象");
            if (!details.notice.isEmpty()) details.notice += "\n";
            details.notice += "对象权限使用 ALL_TAB_PRIVS 的可见范围。";
        }
    });
}

void detailsDb2(Database &db, const QString &key, P kind, const Cancellation &cancel, ServerAccountDetails &details) {
    if (kind==P::Role)
        readSection(details.notice,cancel,"角色成员列表",[&] {
            appendRows(details,read(db,"SELECT GRANTEE,GRANTEETYPE,GRANTOR FROM SYSCAT.ROLEAUTH "
                "WHERE ROLENAME="+key+" ORDER BY GRANTEE FETCH FIRST 5001 ROWS ONLY",cancel),"成员");
        });
    readSection(details.notice, cancel, "角色成员", [&] {
        appendRows(details, read(db, "SELECT ROLENAME,CASE WHEN ADMIN='Y' THEN 'ADMIN OPTION' END,GRANTOR "
            "FROM SYSCAT.ROLEAUTH WHERE GRANTEE=" + key + " ORDER BY ROLENAME FETCH FIRST 5001 ROWS ONLY", cancel), "角色");
    });
    readSection(details.notice, cancel, "数据库权限", [&] {
        appendRows(details, read(db, "SELECT GRANTOR,CASE WHEN CONNECTAUTH<>'N' THEN 'CONNECT' END,"
            "CASE WHEN CREATETABAUTH<>'N' THEN 'CREATETAB' END,CASE WHEN BINDADDAUTH<>'N' THEN 'BINDADD' END,"
            "CASE WHEN IMPLSCHEMAAUTH<>'N' THEN 'IMPLICIT_SCHEMA' END, CASE WHEN DBADMAUTH<>'N' THEN 'DBADM' END "
            "FROM SYSCAT.DBAUTH WHERE GRANTEE=" + key + " FETCH FIRST 5001 ROWS ONLY", cancel), "数据库");
    });
    readSection(details.notice, cancel, "架构权限", [&] {
        appendRows(details, read(db, "SELECT SCHEMANAME,CASE WHEN CREATEINAUTH<>'N' THEN 'CREATEIN' END,"
            "CASE WHEN ALTERINAUTH<>'N' THEN 'ALTERIN' END,CASE WHEN DROPINAUTH<>'N' THEN 'DROPIN' END,GRANTOR "
            "FROM SYSCAT.SCHEMAAUTH WHERE GRANTEE=" + key + " ORDER BY SCHEMANAME FETCH FIRST 5001 ROWS ONLY", cancel), "架构");
    });
    readSection(details.notice, cancel, "对象权限", [&] {
        appendRows(details, read(db, "SELECT TABSCHEMA,TABNAME,CASE WHEN SELECTAUTH<>'N' THEN 'SELECT' END,"
            "CASE WHEN INSERTAUTH<>'N' THEN 'INSERT' END,CASE WHEN UPDATEAUTH<>'N' THEN 'UPDATE' END,"
            "CASE WHEN DELETEAUTH<>'N' THEN 'DELETE' END,CASE WHEN REFAUTH<>'N' THEN 'REFERENCES' END,GRANTOR "
            "FROM SYSCAT.TABAUTH WHERE GRANTEE=" + key + " ORDER BY TABSCHEMA,TABNAME FETCH FIRST 5001 ROWS ONLY", cancel), "对象");
    });
}
// GBase exposes group membership through role_edges. The built-in role
// record marker also identifies groups that have no members yet.
// Only the classification flag leaves the server, never the password field.
constexpr auto gbaseRoleFlag =
    "(COALESCE(u.Password,'')='*273A88CB37BFAB343D2A9DB9FAC9E15FE959B38A' OR "
    "EXISTS(SELECT 1 FROM gbase.role_edges r WHERE r.FROM_USER=u.User AND r.FROM_HOST=u.Host))";

QString gbasePrincipalSelect() {
    return QString("SELECT u.User,u.Host,")+gbaseRoleFlag+" FROM gbase.user u";
}
} // namespace

void accounts::requireGbasePrincipal(Database &db,const ServerPrincipal &principal,const Cancellation &cancel) {
    const auto host=principal.host.isEmpty()?QString("%"):principal.host;
    const auto result=db.executeDefinition(gbasePrincipalSelect()+" WHERE u.User=? AND u.Host=?",
        {2,16384,4096},cancel,{principal.name,host});
    if (cancel->load() || result.cancelled) fail("操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated || result.rows.size()!=1 ||
        result.rows.front().value(0).toString()!=principal.name || result.rows.front().value(1).toString()!=host ||
        result.rows.front().value(2).toBool()!=(principal.kind==P::Role))
        fail("GBase 8a 账号或用户组已不存在或身份已变化，请刷新列表。");
}

QString accounts::activeDatabase(Database &db, const ConnectionProfile &p, const Cancellation &cancel) {
    switch (accountEngine(p.driver)) {
    case E::Mongo: return p.database.isEmpty() ? QString("admin") : p.database;
    case E::Redis: case E::Cassandra: case E::Manticore: case E::Exasol: case E::QuestDb: return {};
    case E::CnosDb: case E::IoTDb: case E::Tdengine: return p.database;
    case E::Oracle: case E::Spanner: case E::Hana: case E::InterSystems: return p.database;
    case E::Databricks: return firstColumn(read(db,"SELECT current_catalog()",cancel)).value(0);
    case E::Dremio: case E::Derby: return {};
    case E::Trino: return firstColumn(read(db,"SELECT current_catalog",cancel)).value(0);
    case E::SqlServer: return firstColumn(read(db, "SELECT DB_NAME()", cancel)).value(0);
    case E::H2: return firstColumn(read(db, "SELECT CURRENT_CATALOG", cancel)).value(0);
    case E::HsqlDb: return firstColumn(read(db,"VALUES CURRENT_CATALOG",cancel)).value(0);
    case E::Db2: return firstColumn(read(db, "VALUES CURRENT SERVER", cancel)).value(0);
    case E::XuguDb: return firstColumn(read(db,
        "SELECT DB_NAME FROM ALL_DATABASES WHERE DB_ID=CURRENT_DB_ID",cancel)).value(0);
    case E::Informix: return informixDatabase(db,cancel);
    case E::Firebird:
        return firstColumn(read(db, "SELECT RDB$GET_CONTEXT('SYSTEM','DB_NAME') FROM RDB$DATABASE", cancel)).value(0);
    case E::ClickHouse: return firstColumn(read(db, "SELECT currentDatabase()", cancel)).value(0);
    case E::Teradata: return firstColumn(read(db,"SELECT DATABASE",cancel)).value(0);
    case E::Databend: return firstColumn(read(db,"SELECT current_database()",cancel)).value(0);
    case E::MySql: case E::Doris: case E::StarRocks: case E::GBase8a:
        return firstColumn(read(db, "SELECT DATABASE()", cancel)).value(0);
    default: return firstColumn(read(db, "SELECT current_database()", cancel)).value(0);
    }
}

ServerAccountCatalog readServerAccounts(Database &db, const ConnectionProfile &p, const Cancellation &cancel, AccountRealm realm) {
    const auto engine = accountEngine(p.driver,realm);
    if (engine == E::Mongo || engine == E::Redis)
        return readCommandAccounts(db, p, cancel);
    ServerAccountCatalog out;
    if (engine==E::Ignite2) {
        out.notice="仅显示当前节点活跃客户端的账号。可输入已知账号以管理离线用户。";
        readSection(out.notice,cancel,"活跃客户端",[&] {
            const auto result=read(db,"SELECT DISTINCT \"USER\" FROM SYS.CLIENT_CONNECTIONS "
                "WHERE \"USER\" IS NOT NULL ORDER BY \"USER\"",cancel);
            for (const auto& name:firstColumn(result)) {
                if (!name.isEmpty()) out.principals<<ServerPrincipal{name,{},P::User,"活跃客户端",name=="ignite"};
            }
        });
        if (!p.user.isEmpty() && std::none_of(out.principals.cbegin(),out.principals.cend(),
            [&p](const ServerPrincipal& user){ return user.name==p.user; }))
            out.principals<<ServerPrincipal{p.user,{},P::User,"连接配置中的账号",p.user=="ignite"};
        return out;
    }
    if (engine==E::Ignite3) {
        const auto result=jsonAccountResult(db,{{"operation","ignite3Accounts"}},cancel);
        for (const auto& row:result.rows) {
            const auto provider=row.value(0).toString();
            const auto user=row.value(1).toString();
            if (provider.isEmpty()) fail("Ignite 3 账号提供方缺失。");
            if (user.isEmpty()) out.providers<<provider;
            else out.principals<<ServerPrincipal{user,provider,P::User,"Basic",
                user.compare(p.user,Qt::CaseInsensitive)==0};
        }
        if (out.providers.isEmpty()) out.notice="当前集群没有 Basic 认证提供方。";
        return out;
    }
    if (engine==E::Nacos) {
        for (const auto kind : {P::User,P::Role}) {
            const bool role=kind==P::Role;
            readSection(out.notice,cancel,role ? "角色" : "用户",[&] {
                auto names=firstColumn(jsonAccountResult(db,{{"operation",role ? "accountRoles" : "accountUsers"}},cancel));
                names.removeDuplicates();
                for (const auto& name : names) {
                    if (name.isEmpty()) continue;
                    const bool fixed=role ? name=="ROLE_ADMIN" : name==p.user || name=="nacos";
                    out.principals << ServerPrincipal{name,{},kind,{},fixed};
                }
            });
        }
        return out;
    }
    if (engine==E::Etcd) {
        for (const auto kind : {P::User,P::Role}) {
            const bool role=kind==P::Role;
            const auto operation=role ? "accountListRoles" : "accountListUsers";
            readSection(out.notice,cancel,role ? "角色" : "用户",[&] {
                for (const auto& name : firstColumn(jsonAccountResult(db,{{"operation",operation}},cancel))) {
                    if (name.isEmpty()) continue;
                    const bool fixed=name=="root" || (!role && name==p.user);
                    out.principals << ServerPrincipal{name,{},kind,{},fixed};
                }
            });
        }
        return out;
    }
    if (engine == E::Milvus) {
        out.database = p.database.isEmpty() ? QString("default") : p.database;
        for (const auto kind : {P::User, P::Role}) {
            const auto operation = kind == P::User ? "accountListUsers" : "accountListRoles";
            readSection(out.notice,cancel,kind == P::User ? "用户" : "角色", [&] {
                for (const auto& name : firstColumn(jsonAccountResult(db, {{"operation",operation}}, cancel))) {
                    if (name.isEmpty()) continue;
                    const bool fixed = kind == P::User ? name == "root" || name == p.user ||
                        (p.password.contains(':') && p.password.section(':',0,0) == name) :
                        name == "admin" || name == "public";
                    out.principals << ServerPrincipal{name,{},kind,{},fixed};
                }
            });
        }
        return out;
    }
    if (engine == E::Weaviate) {
        QString current;
        readSection(out.notice,cancel,"当前账号",[&] {
            const auto result=jsonAccountResult(db,{{"operation","accountOwnInfo"}},cancel);
            current=result.rows.value(0).value(result.columns.indexOf("username")).toString();
        });
        readSection(out.notice,cancel,"用户",[&] {
            const auto result=jsonAccountResult(db,{{"operation","accountListUsers"}},cancel);
            for (const auto& row : result.rows) {
                const auto username=row.value(result.columns.indexOf("userId")).toString();
                const auto type=row.value(result.columns.indexOf("dbUserType")).toString();
                const bool active=row.value(result.columns.indexOf("active")).toBool();
                if (username.isEmpty()) continue;
                const auto status=active ? QString("活动") : QString("已停用");
                out.principals << ServerPrincipal{username,{},P::User,status,username==current || type=="db_env_user"};
            }
        });
        readSection(out.notice,cancel,"角色",[&] {
            const auto result=jsonAccountResult(db,{{"operation","accountListRoles"}},cancel);
            for (const auto& name : firstColumn(result)) {
                if (!name.isEmpty()) out.principals << ServerPrincipal{name,{},P::Role,{},weaviateBuiltInRole(name)};
            }
        });
        return out;
    }
    readSection(out.notice, cancel, "当前数据库", [&] { out.database = activeDatabase(db,p,cancel); });
    switch (engine) {
    case E::Postgres: case E::Cockroach: catalogPg(db,p,cancel,out); break;
    case E::Informix:
        for (const auto& row : read(db,"SELECT username,usertype,defrole FROM sysusers ORDER BY username",cancel).rows) {
            const auto name=row.value(0).toString().trimmed();
            const auto type=row.value(1).toString().trimmed();
            if (name.isEmpty()) continue;
            const auto status=QMap<QString,QString>{{"G","角色"},{"C","CONNECT"},{"D","DBA"},{"R","RESOURCE"},{"U","默认角色授权"}}.value(type,type);
            const auto defaultRole=row.value(2).toString().trimmed();
            out.principals << ServerPrincipal{name,{},type=="G"?P::Role:P::User,
                status+(defaultRole.isEmpty()?QString{}:" · 默认角色 "+defaultRole),
                name.compare("public",Qt::CaseInsensitive)==0 || name==p.user};
        }
        break;
    case E::CnosDb: {
        QMap<QString,QString> members;
        readSection(out.notice,cancel,"租户成员",[&] {
            for (const auto& row:read(db,"SELECT user_name, role_name FROM information_schema.members ORDER BY user_name",cancel).rows)
                members.insert(row.value(0).toString(),row.value(1).toString());
        });
        readSection(out.notice,cancel,"全局用户",[&] {
            for (const auto& row:read(db,"SELECT user_name, is_admin FROM cluster_schema.users ORDER BY user_name",cancel).rows) {
                const auto name=row.value(0).toString();
                if (!name.isEmpty() && !members.contains(name)) members.insert(name,{});
            }
        });
        for (auto it=members.cbegin();it!=members.cend();++it)
            if (!it.key().isEmpty()) out.principals<<ServerPrincipal{it.key(),{},P::User,it.value(),
                it.key().compare("root",Qt::CaseInsensitive)==0 || it.key()==p.user};
        readSection(out.notice,cancel,"租户角色",[&] {
            for (const auto& row:read(db,"SELECT role_name, role_type FROM information_schema.roles ORDER BY role_name",cancel).rows) {
                const auto name=row.value(0).toString();
                if (!name.isEmpty()) out.principals<<ServerPrincipal{name,{},P::Role,row.value(1).toString(),
                    name=="owner" || name=="member"};
            }
        });
        break;
    }
    case E::IoTDb:
        readSection(out.notice,cancel,"IoTDB 用户",[&] {
            const auto result=read(db,"LIST USER",cancel);
            const auto users=result.columns.indexOf("User");
            for (const auto& row:result.rows) {
                const auto name=row.value(users<0?row.size()-1:users).toString();
                if (!name.isEmpty()) out.principals<<ServerPrincipal{name,{},P::User,{},
                    name.compare("root",Qt::CaseInsensitive)==0 || name==p.user};
            }
        });
        readSection(out.notice,cancel,"IoTDB 角色",[&] {
            for (const auto& name:firstColumn(read(db,"LIST ROLE",cancel)))
                if (!name.isEmpty()) out.principals<<ServerPrincipal{name,{},P::Role,{},false};
        });
        break;
    case E::Tdengine:
        readSection(out.notice,cancel,"TDengine 用户",[&] {
            for (const auto& row:read(db,"SHOW USERS",cancel).rows) {
                const auto name=row.value(0).toString();
                if (!name.isEmpty()) out.principals<<ServerPrincipal{name,{},P::User,
                    row.value(2).toBool()?"已启用":"已禁用",name=="root" || name==p.user};
            }
        });
        readSection(out.notice,cancel,"TDengine Enterprise 角色",[&] {
            for (const auto& row:read(db,"SHOW ROLES",cancel).rows) {
                const auto name=row.value(0).toString();
                if (!name.isEmpty()) out.principals<<ServerPrincipal{name,{},P::Role,row.value(4).toString(),
                    row.value(4).toString().compare("SYSTEM",Qt::CaseInsensitive)==0};
            }
        });
        break;
    case E::QuestDb:
        readSection(out.notice,cancel,"QuestDB Enterprise 用户",[&] {
            for (const auto& row:read(db,"SHOW USERS",cancel).rows) {
                const auto name=row.value(0).toString();
                if (!name.isEmpty())
                    out.principals<<ServerPrincipal{name,{},P::User,row.value(1).toString(),
                        name.compare("admin",Qt::CaseInsensitive)==0 || name==p.user};
            }
        });
        readSection(out.notice,cancel,"QuestDB Enterprise 用户组",[&] {
            for (const auto& name:firstColumn(read(db,"SHOW GROUPS",cancel)))
                if (!name.isEmpty()) out.principals<<ServerPrincipal{name,{},P::Role,{},false};
        });
        break;
    case E::GBase8a:
        readSection(out.notice,cancel,"GBase 8a 用户和用户组",[&] {
            const auto result=read(db,gbasePrincipalSelect()+" ORDER BY 1,2 LIMIT 5001",cancel);
            for (const auto& row:result.rows) {
                const auto name=row.value(0).toString();
                const auto host=row.value(1).toString();
                if (name.isEmpty() || host.isEmpty()) continue;
                const bool role=row.value(2).toBool();
                out.principals<<ServerPrincipal{name,host,role?P::Role:P::User,{},
                    name.compare("root",Qt::CaseInsensitive)==0 || (!role && name==p.user)};
            }
        });
        break;
    case E::Databend: {
        readSection(out.notice,cancel,"租户用户",[&] {
            const auto result=read(db,"SHOW USERS",cancel);
            for (const auto& row:result.rows) {
                const auto name=row.value(0).toString();
                const auto host=row.value(1).toString();
                const auto configured=row.value(3).toString().toLower();
                const bool fixed=QStringList{"yes","true","1"}.contains(configured) || name.compare(p.user,Qt::CaseInsensitive)==0;
                if (!name.isEmpty()) out.principals<<ServerPrincipal{name,host,P::User,row.value(2).toString(),fixed};
            }
        });
        readSection(out.notice,cancel,"租户角色",[&] {
            for (const auto& name:firstColumn(read(db,"SHOW ROLES",cancel)))
                if (!name.isEmpty()) out.principals<<ServerPrincipal{name,{},P::Role,{},name=="account_admin" || name=="public"};
        });
        break;
    }
    case E::Exasol:
        readSection(out.notice,cancel,"Exasol 用户",[&] {
            for (const auto& name:firstColumn(read(db,"SELECT user_name FROM EXA_ALL_USERS ORDER BY 1",cancel))) {
                if (!name.isEmpty()) out.principals<<ServerPrincipal{name,{},P::User,{},
                    name.compare("SYS",Qt::CaseInsensitive)==0 || name.compare(p.user,Qt::CaseInsensitive)==0};
            }
        });
        readSection(out.notice,cancel,"Exasol 角色",[&] {
            for (const auto& name:firstColumn(read(db,"SELECT role_name FROM EXA_ALL_ROLES ORDER BY 1",cancel))) {
                if (!name.isEmpty()) out.principals<<ServerPrincipal{name,{},P::Role,{},
                    QStringList{"DBA","PUBLIC"}.contains(name,Qt::CaseInsensitive)};
            }
        });
        break;
    case E::Teradata:
        readSection(out.notice,cancel,"Teradata 用户",[&] {
            for (const auto& name:firstColumn(read(db,"SELECT UserName FROM DBC.UsersV ORDER BY 1",cancel))) {
                CatalogNode node;
                node.kind="database";
                node.database=name;
                if (!name.isEmpty()) out.principals<<ServerPrincipal{name,{},P::User,{},
                    isSystemCatalogNode(p.driver,node) || name.compare(p.user,Qt::CaseInsensitive)==0};
            }
        });
        readSection(out.notice,cancel,"Teradata 角色",[&] {
            for (const auto& row:read(db,"SELECT RoleName,ExtRole FROM DBC.RoleInfoVX ORDER BY 1",cancel).rows) {
                const auto name=row.value(0).toString();
                const bool external=row.value(1).toString()=="Y";
                if (!name.isEmpty()) out.principals<<ServerPrincipal{name,{},P::Role,external?"外部角色":"角色",
                    external || name.compare("PUBLIC",Qt::CaseInsensitive)==0};
            }
        });
        break;
    case E::Vertica:
        readSection(out.notice,cancel,"Vertica 用户",[&] {
            for (const auto& row:read(db,"SELECT user_name,CASE WHEN is_super_user THEN 1 ELSE 0 END,"
                "CASE WHEN is_locked THEN 1 ELSE 0 END FROM v_catalog.users ORDER BY user_name",cancel).rows) {
                const auto name=row.value(0).toString();
                const bool fixed=verticaBuiltInPrincipal(name) || row.value(1).toBool() || name.compare(p.user,Qt::CaseInsensitive)==0;
                if (!name.isEmpty()) out.principals<<ServerPrincipal{name,{},P::User,row.value(2).toBool()?"锁定":"启用",fixed};
            }
        });
        readSection(out.notice,cancel,"Vertica 角色",[&] {
            for (const auto& row:read(db,"SELECT name,ldap_dn FROM v_catalog.roles ORDER BY name",cancel).rows) {
                const auto name=row.value(0).toString();
                const bool external=!row.value(1).toString().isEmpty();
                if (!name.isEmpty()) out.principals<<ServerPrincipal{name,{},P::Role,external?"LDAP 角色":"角色",
                    external || verticaBuiltInPrincipal(name)};
            }
        });
        break;
    case E::Hana: {
        const auto fixed=[&](const QString& name) {
            return name=="SYSTEM" || name=="SYS" || name=="PUBLIC" || name.startsWith("_SYS_") ||
                name.compare(p.user,Qt::CaseInsensitive)==0;
        };
        for (const auto& row : read(db,"SELECT USER_NAME,USER_DEACTIVATED FROM SYS.USERS ORDER BY USER_NAME",cancel).rows) {
            const auto name=row.value(0).toString();
            if (!name.isEmpty()) out.principals<<ServerPrincipal{name,{},P::User,
                row.value(1).toString()=="TRUE"?"已停用":"启用",fixed(name)};
        }
        for (const auto& name : firstColumn(read(db,"SELECT ROLE_NAME FROM SYS.ROLES ORDER BY ROLE_NAME",cancel)))
            if (!name.isEmpty()) out.principals<<ServerPrincipal{name,{},P::Role,"角色",fixed(name)};
        break;
    }
    case E::Spanner: {
        const bool postgres=p.driver==DatabaseKind::SpannerPostgres;
        const auto sql=postgres ? "SELECT ROLE_NAME,SPANNER_IS_SYSTEM FROM INFORMATION_SCHEMA.ENABLED_ROLES ORDER BY ROLE_NAME" :
            "SELECT ROLE_NAME,IS_SYSTEM FROM INFORMATION_SCHEMA.ROLES ORDER BY ROLE_NAME";
        for (const auto& row : read(db,sql,cancel).rows) {
            const auto name=row.value(0).toString();
            if (name.isEmpty()) continue;
            const bool fixed=postgres ? row.value(1).toString()=="YES" || name=="public" : row.value(1).toBool();
            out.principals<<ServerPrincipal{name,{},P::Role,fixed ? "系统角色" : "数据库角色",fixed};
        }
        break;
    }
    case E::InterSystems: {
        auto admin=p;
        admin.database="%SYS"; admin.advanced.initialSql.clear();
        auto system=connectDatabase(admin);
        for (const auto& row:read(*system,"SELECT Name,Enabled FROM Security.Users_List('*','*','*',0) ORDER BY Name",cancel).rows) {
            const auto name=row.value(0).toString();
            if (name.isEmpty()) continue;
            const auto enabled=row.value(1).toString().toLower();
            const bool fixed=name.compare(p.user,Qt::CaseInsensitive)==0 ||
                QStringList{"_system","superuser","admin","unknownuser","cspsystem","%system","_public"}.contains(name.toLower());
            out.principals<<ServerPrincipal{name,{},P::User,QStringList{"1","yes","true"}.contains(enabled)?"已启用":"已停用",fixed};
        }
        for (const auto& row:read(*system,"SELECT Name,CanBeEdited FROM Security.Roles_List('*','*',0) ORDER BY Name",cancel).rows) {
            const auto name=row.value(0).toString();
            if (!name.isEmpty()) out.principals<<ServerPrincipal{name,{},P::Role,"角色",
                name.startsWith('%') || !row.value(1).toBool()};
        }
        break;
    }
    case E::Materialize:
        for (const auto& row : read(db,"SELECT name,id,rolcanlogin,rolsuper FROM mz_catalog.mz_roles ORDER BY name",cancel).rows) {
            const auto name=row.value(0).toString();
            const auto yes=[](const QVariant& value) {
                return value.toBool() && value.toString()!="f" && value.toString()!="false";
            };
            const bool fixed=name==p.user || !row.value(1).toString().startsWith('u');
            const bool login=yes(row.value(2));
            out.principals<<ServerPrincipal{name,{},login ? P::User : P::Role,yes(row.value(3)) ? "超级角色" :
                login ? "可登录" : "角色",fixed};
        }
        break;
    case E::RisingWave:
        for (const auto& row : read(db,"SELECT name,is_super,can_login FROM rw_catalog.rw_users ORDER BY name",cancel).rows) {
            const auto name=row.value(0).toString();
            if (name.isEmpty()) continue;
            const auto truth=[](const QVariant& value) {
                return QStringList{"t","true","1"}.contains(value.toString().toLower());
            };
            out.principals<<ServerPrincipal{name,{},P::User,truth(row.value(1)) ? "超级用户" :
                truth(row.value(2)) ? "可登录" : "停用",name==p.user || name=="root" || name=="rwadmin"};
        }
        break;
    case E::Manticore:
        for (const auto& name : firstColumn(read(db,"SHOW USERS",cancel)))
            if (!name.isEmpty()) out.principals<<ServerPrincipal{name,{},P::User,"用户",name==p.user};
        break;
    case E::Impala: {
        readSection(out.notice,cancel,"当前 Impala 用户",[&] {
            const auto user=firstColumn(read(db,"SELECT user()",cancel)).value(0);
            if (!user.isEmpty()) out.principals<<ServerPrincipal{user,{},P::User,"USER",false};
        });
        QSet<QString> roles;
        readSection(out.notice,cancel,"Impala 角色",[&] {
            for (const auto& name:firstColumn(read(db,"SHOW ROLES",cancel)))
                if (!name.isEmpty()) roles.insert(name);
        });
        if (roles.isEmpty()) readSection(out.notice,cancel,"当前 Impala 角色",[&] {
            for (const auto& name:firstColumn(read(db,"SHOW CURRENT ROLES",cancel)))
                if (!name.isEmpty()) roles.insert(name);
        });
        auto sorted=QStringList(roles.values());
        sorted.sort(Qt::CaseInsensitive);
        for (const auto& role:sorted) out.principals<<ServerPrincipal{role,{},P::Role,"ROLE",false};
        break;
    }
    case E::Hive: {
        const auto current=firstColumn(read(db,"SELECT current_user()",cancel)).value(0);
        QSet<QString> roles,users;
        if (!current.isEmpty()) users.insert(current);
        readSection(out.notice,cancel,"当前 Hive 角色",[&] {
            for (const auto& role:firstColumn(read(db,"SHOW CURRENT ROLES",cancel)))
                if (!role.isEmpty()) roles.insert(role);
        });
        readSection(out.notice,cancel,"Hive 角色目录",[&] {
            for (const auto& role:firstColumn(read(db,"SHOW ROLES",cancel)))
                if (!role.isEmpty()) roles.insert(role);
        });
        for (const auto& role:roles) {
            if (role.compare("public",Qt::CaseInsensitive)==0) continue;
            readSection(out.notice,cancel,"Hive 角色成员",[&] {
                const auto members=read(db,"SHOW PRINCIPALS "+quoteIdentifier(role,p.driver),cancel);
                for (const auto& row:members.rows) {
                    if (row.value(1).toString().compare("USER",Qt::CaseInsensitive)!=0) continue;
                    const auto user=row.value(0).toString();
                    if (!user.isEmpty()) users.insert(user);
                }
            });
        }
        auto roleNames=QStringList(roles.values()),userNames=QStringList(users.values());
        roleNames.sort(Qt::CaseInsensitive);
        userNames.sort(Qt::CaseInsensitive);
        for (const auto& user:userNames) out.principals<<ServerPrincipal{user,{},P::User,"USER",false};
        for (const auto& role:roleNames)
            out.principals<<ServerPrincipal{role,{},P::Role,"ROLE",QStringList{"public","admin"}.contains(role.toLower())};
        break;
    }
    case E::Databricks:
        for (const auto type:{P::User,P::Role}) {
            const bool role=type==P::Role;
            readSection(out.notice,cancel,role ? "工作区组" : "用户",[&] {
                const auto result=read(db,role ? "SHOW GROUPS" : "SHOW USERS",cancel);
                for (const auto& row:result.rows) {
                    const auto name=row.value(0).toString();
                    if (!name.isEmpty()) out.principals<<ServerPrincipal{name,{},type,role ? "GROUP" : "USER",
                        role && QStringList{"admins","users","account users"}.contains(name.toLower())};
                }
            });
        }
        break;
    case E::Snowflake: {
        const auto current=firstColumn(read(db,"SELECT CURRENT_USER()",cancel)).value(0);
        for (const auto kind : {P::User,P::Role}) {
            const bool role=kind==P::Role;
            readSection(out.notice,cancel,role ? "角色目录" : "用户目录",[&] {
                const auto result=read(db,role ? "SHOW ROLES LIMIT 5001" : "SHOW USERS LIMIT 5001",cancel);
                for (const auto& row:result.rows) {
                    const auto name=showField(result,row,"name").toString();
                    if (name.isEmpty()) continue;
                    const bool fixed=role ? snowflakeSystemRole(name) : name==current;
                    auto status=showField(result,row,role ? "owner" : "type").toString();
                    if (!role && showField(result,row,"disabled").toBool()) status+=" · 已禁用";
                    out.principals<<ServerPrincipal{name,{},kind,status,fixed};
                }
            });
        }
        break;
    }
    case E::Dremio: {
        readSection(out.notice,cancel,"用户目录",[&] {
            appendPrincipals(out,read(db,"SELECT user_name,user_type,CASE WHEN user_name=QUERY_USER() OR user_name='$dremio$' "
                "THEN 1 ELSE 0 END FROM sys.users ORDER BY user_name LIMIT 5001",cancel),P::User);
        });
        readSection(out.notice,cancel,"角色目录",[&] {
            appendPrincipals(out,read(db,"SELECT role_name,role_type,CASE WHEN UPPER(role_name) IN "
                "('ADMIN','PUBLIC') OR role_type<>'LOCAL' THEN 1 ELSE 0 END FROM sys.roles ORDER BY role_name LIMIT 5001",cancel),P::Role);
        });
        break;
    }
    case E::Trino: {
        const auto user=firstColumn(read(db,"SELECT current_user",cancel)).value(0);
        if (!user.isEmpty()) out.principals << ServerPrincipal{user,{},P::User,"外部认证 · 当前用户",true};
        if (out.database.isEmpty() || out.database.compare("system",Qt::CaseInsensitive)==0) {
            out.notice="请在导航中选择支持角色管理的用户 Catalog。";
            break;
        }
        readSection(out.notice,cancel,"角色目录",[&] {
            const auto roles=read(db,"SHOW ROLES FROM "+identifier(out.database,p.driver),cancel);
            for (const auto& name : firstColumn(roles)) {
                if (name.isEmpty()) continue;
                const bool fixed=QStringList{"admin","public"}.contains(name.toLower());
                out.principals << ServerPrincipal{name,{},P::Role,fixed?"内置角色":"Catalog 角色",fixed};
            }
        });
        break;
    }
    case E::Redshift:
        readSection(out.notice,cancel,"用户目录",[&] {
            appendPrincipals(out,read(db,"SELECT usename,CASE WHEN usesuper THEN '超级用户' ELSE '数据库用户' END,"
                "CASE WHEN usesuper OR usename=current_user OR usename LIKE 'IAM:%' OR usename LIKE 'IAMR:%' "
                "THEN 1 ELSE 0 END FROM pg_user ORDER BY usename LIMIT 5001",cancel),P::User);
        });
        readSection(out.notice,cancel,"角色目录",[&] {
            appendPrincipals(out,read(db,"SELECT role_name,role_owner,CASE WHEN role_name LIKE 'sys:%' THEN 1 "
                "ELSE 0 END FROM svv_roles ORDER BY role_name LIMIT 5001",cancel),P::Role);
        });
        break;
    case E::XuguDb:
        readSection(out.notice,cancel,"用户目录",[&] {
            appendPrincipals(out,read(db,"SELECT USER_NAME,CASE WHEN LOCKED THEN '已锁定' "
                "WHEN EXPIRED THEN '密码已过期' ELSE '有效' END,"
                "CASE WHEN IS_SYS OR USER_NAME=CURRENT_USER THEN 1 ELSE 0 END "
                "FROM DBA_USERS WHERE DB_ID=CURRENT_DB_ID AND IS_ROLE=FALSE ORDER BY USER_NAME LIMIT 5001",cancel),P::User);
        });
        readSection(out.notice,cancel,"角色目录",[&] {
            appendPrincipals(out,read(db,"SELECT USER_NAME,NULL,CASE WHEN IS_SYS THEN 1 ELSE 0 END "
                "FROM DBA_ROLES WHERE DB_ID=CURRENT_DB_ID ORDER BY USER_NAME LIMIT 5001",cancel),P::Role);
        });
        break;
    case E::Oscar:
        readSection(out.notice,cancel,"用户目录",[&] {
            const auto users=read(db,"SELECT USERNAME,ACCOUNT_STATUS,CASE WHEN USERNAME=CURRENT_USER OR UPPER(USERNAME) IN "
                "('SYSDBA','SYSSECURE','SYSAUDIT','SYSFTSDBA','PUBLIC') THEN 1 ELSE 0 END "
                "FROM DBA_USERS ORDER BY USERNAME LIMIT 5001",cancel);
            appendPrincipals(out,users,P::User);
        });
        readSection(out.notice,cancel,"角色目录",[&] {
            appendPrincipals(out,read(db,"SELECT ROLENAME,NULL,CASE WHEN UPPER(ROLENAME) IN "
                "('SYSDBA','SYSSECURE','SYSAUDIT','RESOURCE','CONNECT','DBA','PUBLIC','SECURE','SECURE_OPER','AUDIT','AUDIT_OPER') "
                "THEN 1 ELSE 0 END FROM INFO_SCHEM.V_SYS_ROLE ORDER BY ROLENAME LIMIT 5001",cancel),P::Role);
        });
        break;
    case E::SunDb:
        appendPrincipals(out,read(db,"SELECT USERNAME,NULL,CASE WHEN USERNAME IN "
            "('SYS','SYSTEM','ADMIN','PUBLIC') OR USERNAME=SESSION_USER THEN 1 ELSE 0 END "
            "FROM DICTIONARY_SCHEMA.ALL_USERS ORDER BY USERNAME FETCH FIRST 5001 ROWS ONLY",cancel),P::User);
        out.notice="目录显示当前账号可访问的 SUNDB 用户。";
        break;
    case E::Oracle: catalogOracle(db,p,cancel,out); break;
    case E::MySql: case E::Doris: case E::StarRocks: catalogMySql(db,p,cancel,out); break;
    case E::SqlServer:
        for (const auto &row : read(db, "SELECT TOP 5001 name,type,authentication_type_desc,CASE WHEN "
            "is_fixed_role=1 OR principal_id<=4 OR name=USER_NAME() THEN 1 ELSE 0 END,type_desc "
            "FROM sys.database_principals WHERE type IN ('R','S','U','G','E','X','A','C','K') ORDER BY name", cancel).rows) {
            const auto type = row.value(1).toString();
            out.principals << ServerPrincipal{row.value(0).toString(), {}, type=="R" ? P::Role : P::User,
                row.value(2).toString(), row.value(3).toBool() || QStringList{"A","C","K"}.contains(type)};
        }
        break;
    case E::SqlServerInstance:
        for (const auto &row : read(db,"SELECT TOP 5001 name,type,type_desc,is_disabled,"
            "CASE WHEN is_fixed_role=1 OR principal_id=1 OR name='public' OR sid=SUSER_SID() THEN 1 ELSE 0 END "
            "FROM sys.server_principals WHERE type IN ('R','S','U','G','E','X','C','K') ORDER BY name",cancel).rows) {
            const auto type=row.value(1).toString();
            auto status=row.value(2).toString();
            if (type!="R" && row.value(3).toBool()) status+=" · 已禁用";
            out.principals << ServerPrincipal{row.value(0).toString(),{},type=="R" ? P::Role : P::User,
                status,row.value(4).toBool() || type=="C" || type=="K"};
        }
        break;
    case E::ClickHouse:
        readSection(out.notice,cancel,"用户目录",[&] {
            appendPrincipals(out, read(db, "SELECT name,storage,storage='users.xml' FROM system.users ORDER BY name LIMIT 5001",cancel),P::User);
        });
        readSection(out.notice,cancel,"角色目录",[&] {
            appendPrincipals(out, read(db, "SELECT name,storage,storage='users.xml' FROM system.roles ORDER BY name LIMIT 5001",cancel),P::Role);
        });
        break;
    case E::Derby: {
        const auto roles=read(db,"SELECT ROLEID FROM SYS.SYSROLES WHERE ISDEF='Y' "
            "ORDER BY ROLEID FETCH FIRST 5001 ROWS ONLY",cancel);
        for (const auto& row:roles.rows)
            out.principals<<ServerPrincipal{row.value(0).toString(),{},P::Role,{},false};
        readSection(out.notice,cancel,"本地 NATIVE 用户目录",[&] {
            const auto users=read(db,"SELECT u.USERNAME,CAST(u.LASTMODIFIED AS VARCHAR(32)),"
                "CASE WHEN u.USERNAME=CURRENT_USER OR u.USERNAME=s.AUTHORIZATIONID THEN 1 ELSE 0 END "
                "FROM SYS.SYSUSERS u CROSS JOIN SYS.SYSSCHEMAS s WHERE s.SCHEMANAME='SYSIBM' "
                "ORDER BY u.USERNAME FETCH FIRST 5001 ROWS ONLY",cancel);
            appendPrincipals(out,users,P::User);
        });
        break;
    }
    case E::HsqlDb: {
        const auto rows=read(db,"SELECT AUTHORIZATION_NAME,AUTHORIZATION_TYPE,AUTHORIZATION_NAME=CURRENT_USER "
            "FROM INFORMATION_SCHEMA.AUTHORIZATIONS ORDER BY AUTHORIZATION_NAME FETCH FIRST 5001 ROWS ONLY",cancel);
        const QSet<QString> fixed{"_SYSTEM","DBA","PUBLIC","CREATE_SCHEMA","CHANGE_AUTHORIZATION","SCRIPT_OPS"};
        for (const auto& row:rows.rows) {
            const auto name=row.value(0).toString();
            const auto type=row.value(1).toString();
            if (name.isEmpty() || (type!="ROLE" && type!="USER")) continue;
            out.principals << ServerPrincipal{name,{},type=="ROLE"?P::Role:P::User,{},fixed.contains(name)||row.value(2).toBool()};
        }
        break;
    }
    case E::H2:
        appendPrincipals(out, read(db,"SELECT USER_NAME,CASE WHEN IS_ADMIN THEN 'ADMIN' ELSE '' END,USER_NAME=CURRENT_USER "
            "FROM INFORMATION_SCHEMA.USERS ORDER BY USER_NAME FETCH FIRST 5001 ROWS ONLY",cancel),P::User);
        readSection(out.notice,cancel,"角色目录",[&] {
            appendPrincipals(out,read(db,"SELECT ROLE_NAME,NULL,ROLE_NAME='PUBLIC' FROM INFORMATION_SCHEMA.ROLES "
                "ORDER BY ROLE_NAME FETCH FIRST 5001 ROWS ONLY",cancel),P::Role);
        });
        break;
    case E::Firebird:
        readSection(out.notice, cancel, "用户目录", [&] {
            const auto users = read(db, "SELECT TRIM(TRAILING FROM SEC$USER_NAME), SEC$PLUGIN, SEC$ACTIVE, "
                "SEC$ADMIN, SEC$USER_NAME=CURRENT_USER FROM SEC$USERS ORDER BY SEC$USER_NAME,SEC$PLUGIN ROWS 5001", cancel);
            for (const auto& row : users.rows) {
                const auto name = row[0].toString();
                auto status = row[2].toBool() ? QString("已启用") : QString("已停用");
                if (row[3].toBool()) status += " · 管理员";
                out.principals << ServerPrincipal{name, row[1].toString().trimmed(), P::User, status,
                    name.compare("SYSDBA", Qt::CaseInsensitive) == 0 || row[4].toBool()};
            }
        });
        readSection(out.notice, cancel, "角色目录", [&] {
            appendPrincipals(out, read(db, "SELECT TRIM(TRAILING FROM RDB$ROLE_NAME), NULL, "
                "CASE WHEN RDB$ROLE_NAME IN ('RDB$ADMIN','PUBLIC') OR COALESCE(RDB$SYSTEM_FLAG,0)<>0 "
                "THEN 1 ELSE 0 END FROM RDB$ROLES ORDER BY RDB$ROLE_NAME ROWS 5001", cancel), P::Role);
        });
        break;
    case E::Cassandra: {
        const auto result = read(db, "LIST ROLES", cancel);
        const int role = result.columns.indexOf("role");
        const int login = result.columns.indexOf("login");
        const int super = result.columns.indexOf("super");
        if (role < 0 || login < 0 || super < 0) fail("未获取到 CQL 角色目录字段。");
        for (const auto& row : result.rows) {
            const auto name = row.value(role).toString();
            auto status = row.value(login).toBool() ? QString("可登录") : QString("无登录权限");
            if (row.value(super).toBool()) status += " · 超级用户";
            out.principals << ServerPrincipal{name, {}, row.value(login).toBool() ? P::User : P::Role,
                status, name == "cassandra" || name == p.user};
        }
        break;
    }
    case E::Db2:
        appendPrincipals(out,read(db,"SELECT ROLENAME FROM SYSCAT.ROLES ORDER BY ROLENAME FETCH FIRST 5001 ROWS ONLY",cancel),P::Role);
        readSection(out.notice,cancel,"已有授权用户",[&] {
            appendPrincipals(out,read(db,"SELECT DISTINCT GRANTEE FROM (SELECT GRANTEE FROM SYSCAT.DBAUTH WHERE GRANTEETYPE='U' "
                "UNION SELECT GRANTEE FROM SYSCAT.ROLEAUTH WHERE GRANTEETYPE='U' "
                "UNION SELECT GRANTEE FROM SYSCAT.SCHEMAAUTH WHERE GRANTEETYPE='U' "
                "UNION SELECT GRANTEE FROM SYSCAT.TABAUTH WHERE GRANTEETYPE='U') A ORDER BY GRANTEE FETCH FIRST 5001 ROWS ONLY",cancel),P::User);
        });
        break;
    default: break;
    }
    return out;
}

ServerAccountDetails readServerAccountDetails(Database &db, const ConnectionProfile &p,
                                              const ServerPrincipal &principal, const Cancellation &cancel, AccountRealm realm) {
    const auto engine=accountEngine(p.driver,realm);
    if (engine==E::Mongo || engine==E::Redis)
        return readCommandDetails(db,p,principal,cancel);
    if (engine==E::Ignite3) {
        return {QStringList{"认证提供方 · "+principal.host,"认证方式 · Basic"},{}};
    }
    if (engine==E::Ignite2) return {{principal.status},{}};
    checkName(principal.name,128,engine==E::MySql);
    if (engine==E::Nacos) {
        ServerAccountDetails details;
        const bool role=principal.kind==P::Role;
        readSection(details.notice,cancel,role ? "成员" : "所属角色",[&] {
            const auto membership=jsonAccountResult(db,{{"operation","accountRoles"},
                {role ? "role" : "username",principal.name}},cancel);
            for (const auto& row : membership.rows)
                details.permissions << (role ? "成员 · " : "所属角色 · ")+row.value(role ? 1 : 0).toString();
        });
        if (role) readSection(details.notice,cancel,"资源权限",[&] {
            const auto permissions=jsonAccountResult(db,{{"operation","accountPermissions"},{"role",principal.name}},cancel);
            for (const auto& row : permissions.rows)
                details.permissions << row.value(2).toString()+" · "+row.value(1).toString();
        });
        return details;
    }
    if (engine==E::Etcd) {
        ServerAccountDetails details;
        const bool role=principal.kind==P::Role;
        const auto records=jsonAccountResult(db,{{"operation",role ? "accountRole" : "accountUser"},
            {"principal",principal.name}},cancel);
        for (const auto& row : records.rows) {
            if (!role) details.permissions << "所属角色 · " + row.value(0).toString();
            else {
                const auto end=row.value(2).toString();
                details.permissions << row.value(0).toString() + " · " + row.value(1).toString() +
                    (end.isEmpty() ? QString{} : " → " + end);
            }
        }
        return details;
    }
    if (engine==E::Milvus) {
        ServerAccountDetails details;
        if (principal.kind == P::User) {
            const auto roles = jsonAccountResult(db, {{"operation","accountUser"},{"userName",principal.name}}, cancel);
            for (const auto& role : firstColumn(roles)) details.permissions << "所属角色 · " + role;
        } else {
            const auto database = p.database.isEmpty() ? QString("default") : p.database;
            const auto grants = jsonAccountResult(db, {{"operation","accountRole"},{"roleName",principal.name},{"dbName",database}}, cancel);
            const int privilege = grants.columns.indexOf("privilege");
            const int grantDatabase = grants.columns.indexOf("dbName");
            const int object = grants.columns.indexOf("objectName");
            const int grantor = grants.columns.indexOf("grantor");
            for (const auto& row : grants.rows) {
                auto label = row.value(privilege).toString() + " · " + row.value(grantDatabase).toString() +
                    " / " + row.value(object).toString();
                const auto grantedBy = row.value(grantor).toString();
                if (!grantedBy.isEmpty()) label += " · " + grantedBy;
                details.permissions << label;
            }
        }
        return details;
    }
    if (engine==E::Weaviate) {
        ServerAccountDetails details;
        const auto operation=principal.kind==P::User ? "accountUser" : "accountRole";
        const auto result=jsonAccountResult(db,{{"operation",operation},{"principal",principal.name}},cancel);
        if (principal.kind==P::User) {
            for (const auto& role : firstColumn(result)) details.permissions << "所属角色 · " + role;
        } else {
            const auto raw=result.rows.value(0).value(result.columns.indexOf("permissions")).toString();
            for (const auto& permission : QJsonDocument::fromJson(raw.toUtf8()).array())
                details.permissions << QString::fromUtf8(QJsonDocument(permission.toObject()).toJson(QJsonDocument::Compact));
        }
        return details;
    }
    const auto key=literal(principal.name);
    ServerAccountDetails details;
    switch (engine) {
    case E::Postgres: case E::Cockroach: detailsPg(db,p,principal,cancel,details); break;
    case E::Dremio: {
        const auto label=literal(principal.kind==P::Role?"role":"user");
        readSection(details.notice,cancel,"直接授权",[&] {
            appendRows(details,read(db,"SELECT privilege,object_type,object_id FROM sys.privileges WHERE grantee_id="+key+
                " AND LOWER(grantee_type)="+label+" ORDER BY object_type,object_id,privilege LIMIT 5001",cancel),"授权");
        });
        readSection(details.notice,cancel,"角色成员",[&] {
            appendRows(details,read(db,"SELECT role_name,member_name,member_type FROM sys.membership WHERE (member_name="+key+
                " AND LOWER(member_type)="+label+")"+(principal.kind==P::Role?" OR role_name="+key:"")+
                " ORDER BY role_name,member_name LIMIT 5001",cancel),"成员");
        });
        break;
    }
    case E::Trino: {
        const auto catalog=activeDatabase(db,p,cancel);
        if (catalog.isEmpty() || catalog.compare("system",Qt::CaseInsensitive)==0) break;
        const auto name=identifier(catalog,p.driver);
        readSection(details.notice,cancel,"可见表授权",[&] {
            appendRows(details,read(db,"SELECT table_schema,table_name,privilege_type,is_grantable FROM "+name+
                ".information_schema.table_privileges WHERE grantee="+key+
                " AND grantee_type="+literal(principal.kind==P::Role?"ROLE":"USER")+
                " ORDER BY table_schema,table_name,privilege_type",cancel),"表授权");
        });
        if (p.driver==DatabaseKind::PrestoSql && principal.kind==P::Role)
            readSection(details.notice,cancel,"直接角色成员",[&] {
                appendRows(details,read(db,"SELECT grantee,grantee_type,is_grantable FROM "+name+
                    ".information_schema.role_authorization_descriptors WHERE role_name="+key+
                    " ORDER BY grantee,grantee_type",cancel),"成员");
            });
        if (principal.kind==P::User)
            readSection(details.notice,cancel,"当前用户角色",[&] {
                appendRows(details,read(db,"SHOW ROLE GRANTS FROM "+name,cancel),"角色");
            });
        break;
    }
    case E::CnosDb: {
        const auto name=cnosDbLiteral(principal.name);
        if (principal.kind==P::Role) {
            readSection(details.notice,cancel,"数据库授权",[&] {
                appendRows(details,read(db,"SELECT database_name, privilege_type FROM information_schema.database_privileges "
                    "WHERE role_name = "+name,cancel),"直接授权");
            });
            readSection(details.notice,cancel,"角色成员",[&] {
                appendRows(details,read(db,"SELECT user_name FROM information_schema.members WHERE role_name = "+
                    name,cancel),"成员");
            });
        } else {
            readSection(details.notice,cancel,"租户角色",[&] {
                appendRows(details,read(db,"SELECT role_name FROM information_schema.members WHERE user_name = "+
                    name,cancel),"角色");
            });
        }
        break;
    }
    case E::IoTDb: {
        const bool role=principal.kind==P::Role;
        auto name=quoteIdentifier(principal.name,p.driver);
        if (!p.iotdbTable) name="`"+QString(principal.name).replace("`","``")+"`";
        if (principal.name=="root" && !role) name="root";
        readSection(details.notice,cancel,"权限",[&] {
            appendRows(details,read(db,QString(role?"LIST PRIVILEGES OF ROLE ":"LIST PRIVILEGES OF USER ")+name,cancel),"权限");
        });
        readSection(details.notice,cancel,"角色关系",[&] {
            appendRows(details,read(db,QString(role?"LIST USER OF ROLE ":"LIST ROLE OF USER ")+name,cancel),"角色关系");
        });
        break;
    }
    case E::Tdengine:
        readSection(details.notice,cancel,"权限",[&] {
            const bool role=principal.kind==P::Role;
            appendRows(details,read(db,QString(role?"SELECT * FROM information_schema.ins_role_privileges WHERE role_name = ":
                "SELECT * FROM information_schema.ins_user_privileges WHERE user_name = ")+
                tdengineLiteral(principal.name),cancel),"直接授权");
        });
        readSection(details.notice,cancel,"角色关系",[&] {
            const bool role=principal.kind==P::Role;
            appendRows(details,read(db,QString(role?"SELECT subroles FROM information_schema.ins_roles WHERE name = ":
                "SELECT roles FROM information_schema.ins_users WHERE name = ")+
                tdengineLiteral(principal.name),cancel),"角色关系");
        });
        break;
    case E::QuestDb:
        readSection(details.notice,cancel,"权限",[&] {
            appendRows(details,read(db,"SHOW PERMISSIONS "+identifier(principal.name,p.driver),cancel),"权限");
        });
        if (principal.kind==P::User)
            readSection(details.notice,cancel,"所属用户组",[&] {
                appendRows(details,read(db,"SHOW GROUPS "+identifier(principal.name,p.driver),cancel),"用户组");
            });
        break;
    case E::Databend: {
        const bool role=principal.kind==P::Role;
        auto name=databendString(principal.name);
        if (!role && !principal.host.isEmpty()) name+="@"+databendString(principal.host);
        appendRows(details,read(db,QString(role?"SHOW GRANTS FOR ROLE ":"SHOW GRANTS FOR ")+name,cancel),"直接授权");
        break;
    }
    case E::Exasol:
        readSection(details.notice,cancel,"角色成员",[&] {
            appendRows(details,read(db,"SELECT granted_role,admin_option FROM EXA_DBA_ROLE_PRIVS WHERE grantee="+key+" ORDER BY 1",cancel),"所属角色");
            if (principal.kind==P::Role)
                appendRows(details,read(db,"SELECT grantee,admin_option FROM EXA_DBA_ROLE_PRIVS WHERE granted_role="+key+" ORDER BY 1",cancel),"成员");
        });
        readSection(details.notice,cancel,"系统权限",[&] {
            appendRows(details,read(db,"SELECT privilege,admin_option FROM EXA_DBA_SYS_PRIVS WHERE grantee="+key+" ORDER BY 1",cancel),"系统权限");
        });
        readSection(details.notice,cancel,"对象权限",[&] {
            appendRows(details,read(db,"SELECT object_schema,object_name,object_type,privilege,grantor FROM EXA_ALL_OBJ_PRIVS "
                "WHERE grantee="+key+" ORDER BY 1,2,3,4",cancel),"对象权限");
        });
        break;
    case E::Teradata:
        appendRows(details,read(db,"SELECT RoleName,Grantor,WithAdmin,DefaultRole FROM DBC.RoleMembersVX "
            "WHERE Grantee="+key+" ORDER BY 1",cancel),"所属角色、授权者、管理权限、默认角色");
        if (principal.kind==P::Role) {
            appendRows(details,read(db,"SELECT Grantee,Grantor,WithAdmin FROM DBC.RoleMembersVX "
                "WHERE RoleName="+key+" ORDER BY 1",cancel),"成员");
            appendRows(details,read(db,"SELECT DatabaseName,TableName,ColumnName,AccessRight,GrantorName FROM DBC.AllRoleRightsV "
                "WHERE RoleName="+key+" ORDER BY 1,2,3,4",cancel),"直接授权");
        } else {
            appendRows(details,read(db,"SELECT DatabaseName,TableName,ColumnName,AccessRight,GrantorName,GrantAuthority "
                "FROM DBC.AllRightsVX WHERE UserName="+key+" ORDER BY 1,2,3,4",cancel),"直接授权");
        }
        break;
    case E::Vertica:
        appendRows(details,read(db,"SELECT object_name,grantor FROM v_catalog.grants WHERE object_type='ROLE' "
            "AND grantee="+key+" ORDER BY object_name",cancel),"所属角色");
        if (principal.kind==P::Role)
            appendRows(details,read(db,"SELECT grantee,grantor FROM v_catalog.grants WHERE object_type='ROLE' "
                "AND object_name="+key+" ORDER BY grantee",cancel),"成员");
        appendRows(details,read(db,"SELECT object_type,object_schema,object_name,privileges_description,grantor "
            "FROM v_catalog.grants WHERE object_type<>'ROLE' AND grantee="+key+
            " ORDER BY object_type,object_schema,object_name",cancel),"直接授权");
        break;
    case E::Hana:
        appendRows(details,read(db,"SELECT ROLE_NAME,IS_GRANTABLE FROM SYS.GRANTED_ROLES WHERE GRANTEE="+key,cancel),"所属角色");
        appendRows(details,read(db,"SELECT PRIVILEGE,SCHEMA_NAME,OBJECT_NAME,IS_GRANTABLE FROM SYS.GRANTED_PRIVILEGES WHERE GRANTEE="+key,cancel),"直接授权");
        break;
    case E::InterSystems:
        readSection(details.notice,cancel,"所属角色",[&] {
            auto admin=p;
            admin.database="%SYS"; admin.advanced.initialSql.clear();
            auto system=connectDatabase(admin);
            const auto names=principal.kind==P::User ?
                read(*system,"SELECT Roles FROM Security.Users_List('*','*','*',0) WHERE Name="+key,cancel):
                read(*system,"SELECT GrantedRoles FROM Security.Roles_List('*','*',0) WHERE Name="+key,cancel);
            appendRows(details,names,"所属角色");
        });
        readSection(details.notice,cancel,"直接表权限",[&] {
            appendRows(details,read(db,"SELECT TABLE_SCHEMA,TABLE_NAME,PRIVILEGE_TYPE,IS_GRANTABLE "
                "FROM INFORMATION_SCHEMA.TABLE_PRIVILEGES WHERE GRANTEE="+key+" ORDER BY TABLE_SCHEMA,TABLE_NAME,PRIVILEGE_TYPE",cancel),
                "直接表权限");
        });
        break;
    case E::Materialize:
        readSection(details.notice,cancel,"角色成员关系",[&] {
            const auto memberships="SELECT r.name,m.name,g.name FROM mz_catalog.mz_role_members x"
                " JOIN mz_catalog.mz_roles r ON r.id=x.role_id JOIN mz_catalog.mz_roles m ON m.id=x.member"
                " JOIN mz_catalog.mz_roles g ON g.id=x.grantor";
            appendRows(details,read(db,QString(memberships)+" WHERE m.name="+key+" ORDER BY r.name",cancel),"所属角色");
            appendRows(details,read(db,QString(memberships)+" WHERE r.name="+key+" ORDER BY m.name",cancel),"成员");
        });
        readSection(details.notice,cancel,"直接授权",[&] {
            appendRows(details,read(db,"SHOW PRIVILEGES FOR "+quoteIdentifier(principal.name,p.driver),cancel),"直接授权");
        });
        break;
    case E::RisingWave: {
        const auto prefix=literal(principal.name+'=');
        const auto catalog=[&](const QString& sql,const QString& label) {
            readSection(details.notice,cancel,label,[&] {
                appendRows(details,read(db,"SELECT name,grant_entry FROM ("+sql+
                    ") privileges WHERE left(grant_entry,length("+prefix+"))="+prefix+
                    " ORDER BY name,grant_entry",cancel),label);
            });
        };
        catalog("SELECT name,unnest(acl) AS grant_entry FROM rw_catalog.rw_databases","数据库权限");
        catalog("SELECT name,unnest(acl) AS grant_entry FROM rw_catalog.rw_schemas","Schema 权限");
        catalog("SELECT s.name||'.'||r.name AS name,unnest(r.acl) AS grant_entry "
                "FROM rw_catalog.rw_relations r JOIN rw_catalog.rw_schemas s ON s.id=r.schema_id","对象权限");
        break;
    }
    case E::Spanner: {
        if (p.driver==DatabaseKind::SpannerPostgres) {
            const auto grantee=literal(principal.name);
            readSection(details.notice,cancel,"角色关系",[&] {
                appendRows(details,read(db,"SELECT ROLE_NAME FROM INFORMATION_SCHEMA.APPLICABLE_ROLES WHERE GRANTEE="+grantee,cancel),"所属角色");
                appendRows(details,read(db,"SELECT GRANTEE FROM INFORMATION_SCHEMA.APPLICABLE_ROLES WHERE ROLE_NAME="+grantee,cancel),"成员");
            });
            readSection(details.notice,cancel,"关系权限",[&] {
                appendRows(details,read(db,"SELECT PRIVILEGE_TYPE,TABLE_SCHEMA,TABLE_NAME FROM INFORMATION_SCHEMA.TABLE_PRIVILEGES WHERE GRANTEE="+grantee,cancel),"关系权限");
            });
            readSection(details.notice,cancel,"字段权限",[&] {
                appendRows(details,read(db,"SELECT PRIVILEGE_TYPE,TABLE_SCHEMA,TABLE_NAME,COLUMN_NAME FROM INFORMATION_SCHEMA.COLUMN_PRIVILEGES WHERE GRANTEE="+grantee,cancel),"字段权限");
            });
            break;
        }
        const auto grantee=bigQueryString(principal.name);
        appendRows(details,read(db,"SELECT ROLE_NAME FROM INFORMATION_SCHEMA.ROLE_GRANTEES WHERE GRANTEE="+grantee,cancel),"所属角色");
        appendRows(details,read(db,"SELECT GRANTEE FROM INFORMATION_SCHEMA.ROLE_GRANTEES WHERE ROLE_NAME="+grantee,cancel),"成员");
        appendRows(details,read(db,"SELECT PRIVILEGE_TYPE,TABLE_SCHEMA,TABLE_NAME FROM INFORMATION_SCHEMA.TABLE_PRIVILEGES WHERE GRANTEE="+grantee,cancel),"表权限");
        break;
    }
    case E::Manticore:
        appendRows(details,read(db,"SHOW PERMISSIONS FOR "+manticoreText(principal.name),cancel));
        break;
    case E::Impala: {
        const auto principalType=principal.kind==P::Role ? "ROLE " : "USER ";
        const auto identifier=quoteIdentifier(principal.name,p.driver);
        readSection(details.notice,cancel,"Impala Ranger 授权",[&] {
            appendRows(details,read(db,QString("SHOW GRANT ")+principalType+identifier,cancel),"授权");
        });
        break;
    }
    case E::Hive: {
        const bool role=principal.kind==P::Role;
        const auto name=quoteIdentifier(principal.name,p.driver);
        const auto specification=QString(role ? "ROLE " : "USER ")+name;
        readSection(details.notice,cancel,"所属 Hive 角色",[&] {
            appendRows(details,read(db,"SHOW ROLE GRANT "+specification,cancel),"角色");
        });
        readSection(details.notice,cancel,"Hive 表授权",[&] {
            appendRows(details,read(db,"SHOW GRANT "+specification+
                (usesTranswarpWarehouse(p.driver) ? QString{} : QString(" ON ALL")),cancel),"表授权");
        });
        if (role) readSection(details.notice,cancel,"Hive 角色成员",[&] {
            appendRows(details,read(db,"SHOW PRINCIPALS "+name,cancel),"成员");
        });
        break;
    }
    case E::Databricks: {
        const auto grantee=quoteIdentifier(principal.name,p.driver);
        readSection(details.notice,cancel,"所属组",[&] {
            const auto groups=read(db,QString(principal.kind==P::Role ? "SHOW GROUPS WITH GROUP " :
                "SHOW GROUPS WITH USER ")+grantee,cancel);
            for (const auto& row:groups.rows)
                details.permissions<<row.value(0).toString()+(row.value(1).toBool() ? " · 直接成员" : " · 间接成员");
        });
        const auto catalog=activeDatabase(db,p,cancel);
        if (catalog.isEmpty() || catalog=="hive_metastore") break;
        readSection(details.notice,cancel,"Catalog 授权",[&] {
            const auto grants=read(db,"SHOW GRANTS "+grantee+" ON CATALOG "+quoteIdentifier(catalog,p.driver),cancel);
            for (const auto& row:grants.rows)
                details.permissions<<row.value(1).toString()+" · "+row.value(2).toString()+" · "+row.value(3).toString();
        });
        const auto prefix=quoteIdentifier(catalog,p.driver)+".information_schema.";
        readSection(details.notice,cancel,"可见的 Schema 和表授权",[&] {
            for (const auto& [relation,columns]:{std::pair{"schema_privileges","schema_name"},
                {"table_privileges","table_schema,table_name"}}) {
                const auto privileges=read(db,"SELECT privilege_type,"+QString(columns)+" FROM "+prefix+
                    relation+" WHERE grantee="+databricksLiteral(principal.name),cancel);
                for (const auto& row:privileges.rows) {
                    auto object=row.value(1).toString();
                    if (row.size()>2) object+='.'+row.value(2).toString();
                    details.permissions<<row.value(0).toString()+" · "+catalog+'.'+object;
                }
            }
        });
        break;
    }
    case E::Snowflake: {
        const bool role=principal.kind==P::Role;
        const auto result=read(db,QString(role ? "SHOW GRANTS TO ROLE " : "SHOW GRANTS TO USER ")+
            quoteIdentifier(principal.name,p.driver),cancel);
        for (const auto& row:result.rows) {
            const auto privilege=showField(result,row,"privilege").toString();
            const auto target=showField(result,row,"name").toString();
            const auto type=showField(result,row,"granted_on").toString();
            const auto membership=showField(result,row,"role").toString();
            if (!membership.isEmpty()) details.permissions<<"角色 · "+membership;
            if (!privilege.isEmpty()) details.permissions<<privilege+" · "+type+" · "+target+
                (showField(result,row,"grant_option").toBool() ? " · 可转授" : "");
        }
        break;
    }
    case E::SqlServer: detailsSqlServer(db,key,principal.kind,cancel,details); break;
    case E::SqlServerInstance: detailsSqlServerInstance(db,key,principal.kind,cancel,details); break;
    case E::Redshift:
        readSection(details.notice,cancel,"所属角色",[&] {
            const auto sql=principal.kind==P::Role ?
                QString("SELECT granted_role_name FROM svv_role_grants WHERE role_name=") :
                QString("SELECT role_name FROM svv_user_grants WHERE user_name=");
            appendRows(details,read(db,sql+key+" ORDER BY 1 LIMIT 5001",cancel),"所属角色");
        });
        readSection(details.notice,cancel,"关系权限",[&] {
            appendRows(details,read(db,"SELECT namespace_name || '.' || relation_name,privilege_type,admin_option "
                "FROM svv_relation_privileges WHERE identity_type="+literal(principal.kind==P::Role?"role":"user")+
                " AND identity_name="+key+" ORDER BY 1,2 LIMIT 5001",cancel),"关系权限");
        });
        readSection(details.notice,cancel,"模式权限",[&] {
            appendRows(details,read(db,"SELECT namespace_name,privilege_type,admin_option "
                "FROM svv_schema_privileges WHERE identity_type="+literal(principal.kind==P::Role?"role":"user")+
                " AND identity_name="+key+" ORDER BY 1,2 LIMIT 5001",cancel),"模式权限");
        });
        break;
    case E::XuguDb:
        readSection(details.notice,cancel,"角色成员",[&] {
            appendRows(details,read(db,
                "SELECT r.USER_NAME FROM DBA_ROLE_MEMBERS m JOIN DBA_ROLES r "
                "ON r.DB_ID=m.DB_ID AND r.USER_ID=m.ROLE_ID JOIN DBA_USERS u "
                "ON u.DB_ID=m.DB_ID AND u.USER_ID=m.USER_ID "
                "WHERE m.DB_ID=CURRENT_DB_ID AND u.USER_NAME="+key+" ORDER BY r.USER_NAME LIMIT 5001",cancel),"所属角色");
        });
        readSection(details.notice,cancel,"对象授权",[&] {
            appendRows(details,read(db,
                "SELECT s.SCHEMA_NAME || '.' || o.OBJ_NAME,a.AUTHORITY,a.REGRANT "
                "FROM DBA_ACLS a JOIN DBA_USERS u ON u.DB_ID=a.DB_ID AND u.USER_ID=a.GRANTEE_ID "
                "JOIN ALL_OBJECTS o ON o.DB_ID=a.DB_ID AND o.OBJ_ID=a.OBJECT_ID AND o.OBJ_TYPE=a.OBJECT_TYPE "
                "JOIN ALL_SCHEMAS s ON s.DB_ID=o.DB_ID AND s.SCHEMA_ID=o.SCHEMA_ID "
                "WHERE a.DB_ID=CURRENT_DB_ID AND o.OBJ_TYPE IN(5,9) AND u.USER_NAME="+key+
                " ORDER BY 1 LIMIT 5001",cancel),"直接授权 · 权限掩码");
        });
        break;
    case E::Oscar:
        readSection(details.notice,cancel,"角色成员",[&] {
            const bool role=principal.kind==P::Role;
            appendRows(details,read(db,QString(role ?
                "SELECT GRANTEE FROM DBA_ROLE_PRIVS WHERE GRANTED_ROLE=" :
                "SELECT GRANTED_ROLE FROM DBA_ROLE_PRIVS WHERE GRANTEE=")+key+" ORDER BY 1 LIMIT 5001",cancel),
                role ? "成员" : "角色");
        });
        readSection(details.notice,cancel,"表授权",[&] {
            appendRows(details,read(db,"SELECT TABLE_SCHEM || '.' || TABLE_NAME,PRIVILEGE,IS_GRANTABLE,GRANTOR "
                "FROM INFO_SCHEM.V_SYS_TABLE_PRIVILEGES WHERE GRANTEE="+key+
                " ORDER BY TABLE_SCHEM,TABLE_NAME,PRIVILEGE LIMIT 5001",cancel),"表");
        });
        break;
    case E::SunDb:
        readSection(details.notice,cancel,"数据库授权",[&] {
            appendRows(details,read(db,"SELECT PRIVILEGE,GRANTABLE,GRANTOR "
                "FROM DICTIONARY_SCHEMA.ALL_DB_PRIVS WHERE GRANTEE="+key+" ORDER BY PRIVILEGE",cancel),"数据库");
        });
        readSection(details.notice,cancel,"表授权",[&] {
            appendRows(details,read(db,"SELECT TABLE_SCHEMA || '.' || TABLE_NAME,PRIVILEGE_TYPE,IS_GRANTABLE,GRANTOR "
                "FROM INFORMATION_SCHEMA.TABLE_PRIVILEGES WHERE GRANTEE="+key+
                " ORDER BY TABLE_SCHEMA,TABLE_NAME,PRIVILEGE_TYPE",cancel),"表");
        });
        break;
    case E::Oracle: detailsOracle(db,key,principal.kind,cancel,details,p.driver==DatabaseKind::YashanDb); break;
    case E::Db2: detailsDb2(db,key,principal.kind,cancel,details); break;
    case E::Informix: {
        appendRows(details,read(db,"SELECT usertype,defrole FROM sysusers WHERE username="+key,cancel),"数据库级授权、默认角色");
        appendRows(details,read(db,"SELECT rolename,is_grantable FROM sysroleauth WHERE grantee="+key,cancel),"已授予角色");
        if (principal.kind==P::Role)
            appendRows(details,read(db,"SELECT grantee,is_grantable FROM sysroleauth WHERE rolename="+key,cancel),"成员");
        appendRows(details,read(db,"SELECT t.owner,t.tabname,a.tabauth,a.grantor FROM systabauth a "
            "JOIN systables t ON a.tabid=t.tabid WHERE a.grantee="+key+" AND t.tabid>=100 ORDER BY 1,2",cancel),"表及视图直接授权");
        appendRows(details,read(db,"SELECT t.owner,t.tabname,c.colname,a.colauth,a.grantor FROM syscolauth a "
            "JOIN systables t ON a.tabid=t.tabid JOIN syscolumns c ON c.tabid=t.tabid AND c.colno=a.colno "
            "WHERE a.grantee="+key+" AND t.tabid>=100 ORDER BY 1,2,3",cancel),"字段直接授权");
        break;
    }
    case E::Cassandra:
        readSection(details.notice, cancel, "角色", [&] {
            const auto result = read(db, "LIST ROLES OF " + key + " NORECURSIVE", cancel);
            for (const auto& role : firstColumn(result))
                if (role != principal.name) details.permissions << "角色  ·  " + role;
        });
        readSection(details.notice, cancel, "直接授权", [&] {
            const auto grants = read(db, "LIST ALL PERMISSIONS OF " + key + " NORECURSIVE", cancel);
            appendRows(details, grants, "权限");
        });
        break;
    case E::Firebird: {
        const QString type = principal.kind == P::Role ? "13" : "8";
        const auto grants = read(db, "SELECT TRIM(RDB$RELATION_NAME), TRIM(RDB$PRIVILEGE), "
            "TRIM(RDB$FIELD_NAME), COALESCE(RDB$GRANT_OPTION,0), TRIM(RDB$GRANTOR) FROM RDB$USER_PRIVILEGES "
            "WHERE RDB$USER=" + key + " AND RDB$USER_TYPE=" + type +
            " ORDER BY RDB$RELATION_NAME,RDB$PRIVILEGE,RDB$FIELD_NAME ROWS 5001", cancel);
        const QHash<QString, QString> labels{{"S","SELECT"}, {"I","INSERT"}, {"U","UPDATE"},
            {"D","DELETE"}, {"R","REFERENCES"}, {"X","EXECUTE"}, {"G","USAGE"}, {"M","所属角色"}};
        for (const auto& row : grants.rows) {
            const auto code = row[1].toString();
            auto target = row[0].toString();
            if (!row[2].toString().isEmpty()) target += " (" + row[2].toString() + ")";
            auto label = labels.value(code, code) + " · " + target;
            if (row[3].toInt() > 0) label += " · 可转授权";
            if (!row[4].toString().isEmpty()) label += " · 授权者 " + row[4].toString();
            details.permissions << label;
        }
        if (principal.kind == P::Role)
            appendRows(details, read(db, "SELECT TRIM(RDB$USER) FROM RDB$USER_PRIVILEGES "
                "WHERE RDB$OBJECT_TYPE=13 AND RDB$PRIVILEGE='M' AND RDB$RELATION_NAME=" + key +
                " ORDER BY RDB$USER ROWS 5001", cancel), "成员");
        break;
    }
    case E::Derby: {
        appendRows(details,read(db,"SELECT ROLEID,GRANTOR FROM SYS.SYSROLES WHERE ISDEF='N' AND GRANTEE="+key+
            " ORDER BY ROLEID FETCH FIRST 5001 ROWS ONLY",cancel),"所属角色");
        if (principal.kind==P::Role)
            appendRows(details,read(db,"SELECT GRANTEE,GRANTOR FROM SYS.SYSROLES WHERE ISDEF='N' AND ROLEID="+key+
                " ORDER BY GRANTEE FETCH FIRST 5001 ROWS ONLY",cancel),"成员");
        const auto grants=read(db,"SELECT s.SCHEMANAME,t.TABLENAME,p.GRANTOR,p.SELECTPRIV,p.INSERTPRIV,p.UPDATEPRIV,"
            "p.DELETEPRIV,p.REFERENCESPRIV,p.TRIGGERPRIV FROM SYS.SYSTABLEPERMS p JOIN SYS.SYSTABLES t ON t.TABLEID=p.TABLEID "
            "JOIN SYS.SYSSCHEMAS s ON s.SCHEMAID=t.SCHEMAID WHERE p.GRANTEE="+key+
            " ORDER BY s.SCHEMANAME,t.TABLENAME FETCH FIRST 5001 ROWS ONLY",cancel);
        const QStringList privileges{"SELECT","INSERT","UPDATE","DELETE","REFERENCES","TRIGGER"};
        for (const auto& row:grants.rows) for (int i=0;i<privileges.size();++i)
            if (row.value(3+i).toString().compare("Y",Qt::CaseInsensitive)==0)
                details.permissions<<privileges[i]+" · "+row.value(0).toString()+"."+row.value(1).toString()+
                    " · "+row.value(2).toString();
        break;
    }
    case E::HsqlDb:
        appendRows(details,read(db,"SELECT ROLE_NAME,IS_GRANTABLE FROM INFORMATION_SCHEMA.ROLE_AUTHORIZATION_DESCRIPTORS "
            "WHERE GRANTEE="+key+" AND ROLE_NAME<>'PUBLIC' ORDER BY ROLE_NAME FETCH FIRST 5001 ROWS ONLY",cancel),"所属角色");
        if (principal.kind==P::Role)
            appendRows(details,read(db,"SELECT GRANTEE FROM INFORMATION_SCHEMA.ROLE_AUTHORIZATION_DESCRIPTORS "
                "WHERE ROLE_NAME="+key+" AND ROLE_NAME<>'PUBLIC' ORDER BY GRANTEE FETCH FIRST 5001 ROWS ONLY",cancel),"成员");
        appendRows(details,read(db,"SELECT TABLE_SCHEMA,TABLE_NAME,PRIVILEGE_TYPE,IS_GRANTABLE,GRANTOR "
            "FROM INFORMATION_SCHEMA.TABLE_PRIVILEGES WHERE GRANTEE="+key+
            " ORDER BY TABLE_SCHEMA,TABLE_NAME,PRIVILEGE_TYPE FETCH FIRST 5001 ROWS ONLY",cancel),"直接表授权");
        break;
    case E::H2:
        appendRows(details,read(db,"SELECT GRANTEDROLE,RIGHTS,TABLE_SCHEMA,TABLE_NAME FROM INFORMATION_SCHEMA.RIGHTS "
            "WHERE GRANTEE="+key+" ORDER BY GRANTEDROLE,TABLE_SCHEMA,TABLE_NAME FETCH FIRST 5001 ROWS ONLY",cancel));
        if (principal.kind==P::Role)
            readSection(details.notice,cancel,"角色成员列表",[&] {
                appendRows(details,read(db,"SELECT GRANTEE FROM INFORMATION_SCHEMA.RIGHTS WHERE GRANTEDROLE="+key+
                    " ORDER BY GRANTEE FETCH FIRST 5001 ROWS ONLY",cancel),"成员");
            });
        break;
    case E::MySql: case E::Doris: case E::StarRocks: case E::ClickHouse: case E::GBase8a: {
        const auto id=engine==E::ClickHouse ? identifier(principal.name,p.driver) :
            engine==E::GBase8a ? gbasePrincipal(principal) : mysqlPrincipal(principal,engine);
        if (engine==E::Doris && principal.kind==P::Role) {
            auto roles=read(db,"SHOW ROLES",cancel);
            auto &rows=roles.rows;
            rows.erase(std::remove_if(rows.begin(),rows.end(),[&](const auto &row) {
                return row.value(0).toString()!=principal.name;
            }),rows.end());
            appendRows(details,roles);
            break;
        }
        const QString forRole=principal.kind==P::Role && engine==E::StarRocks ? "ROLE " : "";
        auto result=read(db,"SHOW GRANTS FOR "+forRole+id,cancel);
        static const QRegularExpression redact("\\bIDENTIFIED\\s+(?:BY|WITH|VIA)\\b",QRegularExpression::CaseInsensitiveOption);
        for (auto &row: result.rows) {
            for (auto &cell:row) {
                const auto original=cell.toString();
                const auto match=redact.match(original);
                if (match.hasMatch()) cell=original.left(match.capturedStart()).trimmed()+" /* 认证信息已隐藏 */";
            }
        }
        appendRows(details,result);
        if (engine==E::GBase8a) {
            const auto host=principal.host.isEmpty()?QString("%"):principal.host;
            readSection(details.notice,cancel,"GBase 8a 用户组关系",[&] {
                const bool group=principal.kind==P::Role;
                const auto query=group
                    ? "SELECT TO_USER,TO_HOST,WITH_ADMIN_OPTION FROM gbase.role_edges WHERE FROM_USER=? AND FROM_HOST=?"
                    : "SELECT FROM_USER,FROM_HOST,WITH_ADMIN_OPTION FROM gbase.role_edges WHERE TO_USER=? AND TO_HOST=?";
                const auto memberships=db.executeDefinition(query,{5001,4194304,16384},cancel,{principal.name,host});
                if (cancel->load() || memberships.cancelled) fail("读取已停止。");
                if (!memberships.error.isEmpty()) fail(memberships.error);
                if (memberships.truncated || memberships.cellTruncated) fail("用户组关系过多，读取范围已达上限。");
                appendRows(details,memberships,group?"成员":"所属用户组");
            });
        }
        if (engine==E::ClickHouse && principal.kind==P::Role)
            readSection(details.notice,cancel,"角色成员列表",[&] {
                appendRows(details,read(db,"SELECT user_name,role_name FROM system.role_grants WHERE granted_role_name="+backslashLiteral(principal.name)+
                    " LIMIT 5001",cancel),"成员");
            });
        break;
    }
    default: break;
    }
    return details;
}

QStringList serverAccountSchemas(Database &db, const ConnectionProfile &p, const Cancellation &cancel) {
    switch (accountEngine(p.driver)) {
    case E::Milvus:
        return firstColumn(read(db, R"({"operation":"databases"})", cancel));
    case E::Exasol: {
        QStringList schemas;
        for (const auto& name:firstColumn(read(db,"SELECT schema_name FROM EXA_ALL_SCHEMAS ORDER BY 1",cancel))) {
            CatalogNode node;
            node.kind="schema";
            node.schema=name;
            if (!name.isEmpty() && !isSystemCatalogNode(p.driver,node)) schemas<<name;
        }
        return schemas;
    }
    case E::Teradata: {
        QStringList databases;
        for (const auto& name:firstColumn(read(db,"SELECT DatabaseName FROM DBC.DatabasesVX ORDER BY 1",cancel))) {
            CatalogNode node;
            node.kind="database";
            node.database=name;
            if (!name.isEmpty() && !isSystemCatalogNode(p.driver,node)) databases<<name;
        }
        return databases;
    }
    case E::Vertica: {
        QStringList schemas;
        for (const auto& name:firstColumn(read(db,"SELECT schema_name FROM v_catalog.schemata ORDER BY schema_name",cancel))) {
            CatalogNode node;
            node.kind="schema";
            node.schema=name;
            if (!name.isEmpty() && !isSystemCatalogNode(p.driver,node)) schemas<<name;
        }
        return schemas;
    }
    case E::InterSystems: {
        CatalogNode root;
        root.kind="database"; root.database=p.database;
        QStringList schemas;
        for (const auto& node:loadInterSystemsSchemas(db,p,root,cancel).nodes)
            if (!isSystemCatalogNode(p.driver,node)) schemas<<node.schema;
        return schemas;
    }
    case E::Materialize:
        return firstColumn(read(db,"SELECT s.name FROM mz_catalog.mz_schemas s JOIN mz_catalog.mz_databases d ON s.database_id=d.id"
            " WHERE d.name=current_database() ORDER BY s.name",cancel));
    case E::RisingWave:
        return firstColumn(read(db,"SELECT name FROM rw_catalog.rw_schemas WHERE name NOT IN "
            "('rw_catalog','pg_catalog','information_schema') ORDER BY name",cancel));
    case E::Hana: return firstColumn(read(db,"SELECT SCHEMA_NAME FROM SYS.SCHEMAS ORDER BY SCHEMA_NAME",cancel));
    case E::Spanner: {
        QStringList names;
        const auto result=read(db,"SELECT SCHEMA_NAME FROM INFORMATION_SCHEMA.SCHEMATA ORDER BY SCHEMA_NAME",cancel);
        for (const auto& row : result.rows) {
            CatalogNode node;
            node.kind="schema";
            node.schema=row.value(0).toString();
            if (!node.schema.isEmpty() && !isSystemCatalogNode(p.driver,node)) names<<node.schema;
        }
        return names;
    }
    case E::Hive: case E::Impala: case E::Databend: return firstColumn(read(db,"SHOW DATABASES",cancel));
    case E::CnosDb: case E::IoTDb: case E::GBase8a: {
        auto names=firstColumn(read(db,"SHOW DATABASES",cancel));
        names.erase(std::remove_if(names.begin(), names.end(), [&](const QString& name) {
            CatalogNode node;
            node.kind="database";
            node.database=name;
            return name.isEmpty() || isSystemCatalogNode(p.driver,node);
        }), names.end());
        return names;
    }
    case E::Databricks: case E::Snowflake: {
        CatalogNode root;
        root.kind="database";
        root.database=activeDatabase(db,p,cancel);
        if (root.database.isEmpty()) return {};
        const auto result=loadCatalog(db,p,root,cancel);
        if (!result.error.isEmpty()) fail(result.error);
        QStringList names;
        for (const auto& node:result.nodes)
            if (!isSystemCatalogNode(p.driver,node)) names<<node.name;
        return names;
    }
    case E::Dremio: {
        const auto catalog=loadDremioCatalog(db,{},cancel);
        if (catalog.cancelled || catalog.truncated || !catalog.error.isEmpty()) fail("未完整读取 Dremio 路径。");
        QStringList names;
        for (const auto& node:catalog.nodes)
            if (node.kind=="schema" && !isSystemCatalogNode(p.driver,node)) names<<node.schema;
        return names;
    }
    case E::Trino: {
        if (p.database.isEmpty() || p.database.compare("system",Qt::CaseInsensitive)==0) return {};
        auto names=firstColumn(read(db,"SHOW SCHEMAS FROM "+identifier(p.database,p.driver),cancel));
        names.removeAll("information_schema");
        names.removeAll("system");
        return names;
    }
    case E::Redshift:
        return firstColumn(read(db,"SELECT schema_name FROM svv_redshift_schemas "
            "WHERE database_name=current_database() ORDER BY 1 LIMIT 5001",cancel));
    case E::XuguDb:
        return firstColumn(read(db,"SELECT SCHEMA_NAME FROM ALL_SCHEMAS WHERE DB_ID=CURRENT_DB_ID ORDER BY 1 LIMIT 5001",cancel));
    case E::Oscar:
        return firstColumn(read(db,"SELECT NSPNAME FROM INFO_SCHEM.V_SYS_NAMESPACE ORDER BY 1 LIMIT 5001",cancel));
    case E::Informix: return firstColumn(read(db,
        "SELECT DISTINCT TRIM(owner) FROM systables WHERE tabid>=100 AND tabtype IN ('T','V') ORDER BY 1",cancel));
    case E::Mongo: case E::Redis: case E::Firebird: return {};
    case E::Cassandra:
        return firstColumn(read(db, "SELECT keyspace_name FROM system_schema.keyspaces", cancel));
    case E::Oracle: return firstColumn(read(db,"SELECT username FROM all_users WHERE ROWNUM<=5001 ORDER BY username",cancel));
    case E::Derby: {
        auto names=firstColumn(read(db,"SELECT SCHEMANAME FROM SYS.SYSSCHEMAS ORDER BY SCHEMANAME FETCH FIRST 5001 ROWS ONLY",cancel));
        names.erase(std::remove_if(names.begin(), names.end(), [&](const auto& name) {
            CatalogNode scope;
            scope.kind="schema";
            scope.schema=name;
            return isSystemCatalogNode(p.driver,scope);
        }), names.end());
        return names;
    }
    case E::HsqlDb: {
        auto names=firstColumn(read(db,"SELECT SCHEMA_NAME FROM INFORMATION_SCHEMA.SCHEMATA "
            "ORDER BY SCHEMA_NAME FETCH FIRST 5001 ROWS ONLY",cancel));
        names.erase(std::remove_if(names.begin(), names.end(), [&](const auto& name) {
            CatalogNode scope;
            scope.kind="schema";
            scope.schema=name;
            return isSystemCatalogNode(p.driver,scope);
        }), names.end());
        return names;
    }
    case E::Db2: return firstColumn(read(db,"SELECT SCHEMANAME FROM SYSCAT.SCHEMATA ORDER BY SCHEMANAME FETCH FIRST 5001 ROWS ONLY",cancel));
    case E::MySql: case E::Doris: case E::StarRocks: case E::ClickHouse: case E::Tdengine:
        return firstColumn(read(db,"SHOW DATABASES",cancel));
    default: return firstColumn(read(db,"SELECT schema_name FROM information_schema.schemata ORDER BY schema_name",cancel));
    }
}

QStringList serverAccountObjects(Database &db, const ConnectionProfile &p, S scope,
                                  const QString &schema, const Cancellation &cancel) {
    const auto engine=accountEngine(p.driver);
    if (engine==E::Milvus && scope==S::Relation)
        return firstColumn(read(db, vectorServiceCommandText({{"operation","collections"},{"dbName",schema}}), cancel));
    if (engine==E::Weaviate && scope==S::Relation)
        return firstColumn(read(db, R"({"operation":"collections"})", cancel));
    if (engine==E::Mongo) {
        QStringList names;
        for (const auto &row:read(db,"{\"listCollections\":1,\"nameOnly\":true,\"authorizedCollections\":true}",cancel).rows)
            names << QJsonDocument::fromJson(row.value(0).toString().toUtf8()).object().value("name").toString();
        names.removeAll(QString());
        return names;
    }
    if (engine==E::Redis || !accountScopeUsesObject(scope)) return {};
    if (engine==E::InterSystems && (scope==S::Relation || scope==S::Routine)) {
        if (schema.isEmpty() || interSystemsSystemSchema(schema)) return {};
        return firstColumn(read(db,(scope==S::Relation ?
            "SELECT TABLE_NAME FROM INFORMATION_SCHEMA.TABLES WHERE TABLE_SCHEMA=" :
            "SELECT ROUTINE_NAME FROM INFORMATION_SCHEMA.ROUTINES WHERE ROUTINE_SCHEMA=")+literal(schema)+" ORDER BY 1",cancel));
    }
    if (engine==E::Materialize && scope==S::Relation)
        return firstColumn(read(db,"SELECT o.name FROM mz_catalog.mz_objects o JOIN mz_catalog.mz_schemas s ON s.id=o.schema_id"
            " JOIN mz_catalog.mz_databases d ON d.id=s.database_id WHERE d.name=current_database() AND s.name="+literal(schema)+
            " AND o.type IN ('table','view','materialized-view','source') ORDER BY o.name",cancel));
    if (engine==E::RisingWave && scope==S::Relation)
        return firstColumn(read(db,"SELECT r.name FROM rw_catalog.rw_tables r JOIN rw_catalog.rw_schemas s ON s.id=r.schema_id "
            "WHERE s.name="+literal(schema)+" ORDER BY r.name",cancel));
    if (engine==E::Derby && scope==S::Relation)
        return firstColumn(read(db,"SELECT t.TABLENAME FROM SYS.SYSTABLES t JOIN SYS.SYSSCHEMAS s "
            "ON s.SCHEMAID=t.SCHEMAID WHERE t.TABLETYPE IN ('T','V') AND s.SCHEMANAME="+literal(schema)+
            " ORDER BY t.TABLENAME FETCH FIRST 5001 ROWS ONLY",cancel));
    if (engine==E::HsqlDb && scope==S::Relation)
        return firstColumn(read(db,"SELECT TABLE_NAME FROM INFORMATION_SCHEMA.SYSTEM_TABLES "
            "WHERE TABLE_SCHEM="+literal(schema)+" AND TABLE_TYPE IN ('TABLE','VIEW') "
            "ORDER BY TABLE_NAME FETCH FIRST 5001 ROWS ONLY",cancel));
    if (engine==E::Dremio && scope==S::Relation) {
        CatalogNode folder;
        folder.kind="tables";
        folder.schema=schema;
        if (isSystemCatalogNode(p.driver,folder)) return {};
        const auto catalog=loadDremioCatalog(db,folder,cancel);
        if (catalog.cancelled || catalog.truncated || !catalog.error.isEmpty()) fail("未完整读取 Dremio 表目录。");
        QStringList tables;
        for (const auto& item:catalog.nodes) tables<<item.object;
        return tables;
    }
    if (engine==E::Trino && scope==S::Relation) {
        if (p.database.isEmpty() || schema.isEmpty() || p.database.compare("system",Qt::CaseInsensitive)==0 ||
            QStringList{"system","information_schema"}.contains(schema.toLower())) return {};
        return firstColumn(read(db,"SHOW TABLES FROM "+identifier(p.database,p.driver)+"."+identifier(schema,p.driver),cancel));
    }
    if (engine==E::Redshift && scope==S::Relation)
        return firstColumn(read(db,"SELECT table_name FROM svv_redshift_tables WHERE database_name=current_database() "
            "AND schema_name="+literal(schema)+" ORDER BY 1 LIMIT 5001",cancel));
    if (engine==E::XuguDb && scope==S::Relation)
        return firstColumn(read(db,"SELECT o.OBJ_NAME FROM ALL_OBJECTS o JOIN ALL_SCHEMAS s "
            "ON s.DB_ID=o.DB_ID AND s.SCHEMA_ID=o.SCHEMA_ID WHERE o.DB_ID=CURRENT_DB_ID "
            "AND o.OBJ_TYPE IN(5,9) AND o.IS_SYS=FALSE AND o.DROPED=FALSE AND s.SCHEMA_NAME="+
            literal(schema)+" ORDER BY o.OBJ_NAME LIMIT 5001",cancel));
    if (engine==E::Oscar && scope==S::Relation)
        return firstColumn(read(db,"SELECT TABLE_NAME FROM INFO_SCHEM.V_SYS_TABLES WHERE TABLE_SCHEM="+
            literal(schema)+" AND TABLE_TYPE IN ('TABLE','BASE TABLE') ORDER BY 1 LIMIT 5001",cancel));
    if (engine==E::Informix && scope==S::Relation)
        return firstColumn(read(db,"SELECT tabname FROM systables WHERE tabid>=100 AND owner="+literal(schema)+
            " AND tabtype IN ('T','V') ORDER BY tabname",cancel));
    if (engine==E::IoTDb) {
        CatalogNode node;
        node.database=schema;
        node.kind=p.iotdbTable?"tables":"iotdbDevices";
        const auto result=loadIoTDbCatalog(db,p,node,cancel);
        if (!result.error.isEmpty() || result.truncated) fail(result.error.isEmpty()?"目录超过上限":result.error);
        QStringList objects;
        for (const auto& entry:result.nodes) objects<<entry.name;
        return objects;
    }
    if (engine==E::Tdengine) {
        auto names=firstColumn(read(db,"SELECT table_name FROM information_schema.ins_tables WHERE db_name = "+
            tdengineLiteral(schema),cancel));
        names+=firstColumn(read(db,"SELECT stable_name FROM information_schema.ins_stables WHERE db_name = "+
            tdengineLiteral(schema),cancel));
        names.removeDuplicates();
        names.sort(Qt::CaseInsensitive);
        return names;
    }
    if (engine==E::QuestDb)
        return firstColumn(read(db,"SELECT table_name FROM information_schema.tables WHERE table_schema='public' ORDER BY table_name",cancel));
    if (engine==E::Databend) return firstColumn(read(db,"SELECT name FROM system.tables WHERE catalog=current_catalog() AND database="+
        databendString(schema)+" AND table_type='BASE TABLE' ORDER BY name",cancel));
    if (engine==E::Exasol) {
        if (scope==S::Routine)
            return firstColumn(read(db,"SELECT function_name FROM EXA_ALL_FUNCTIONS WHERE function_schema="+literal(schema)+" ORDER BY 1",cancel));
        return firstColumn(read(db,"SELECT table_name FROM EXA_ALL_TABLES WHERE NOT table_is_virtual AND table_schema="+
            literal(schema)+" UNION SELECT view_name FROM EXA_ALL_VIEWS WHERE view_schema="+literal(schema)+" ORDER BY 1",cancel));
    }
    if (engine==E::Teradata)
        return firstColumn(read(db,"SELECT TableName FROM DBC.TablesVX WHERE TableKind IN ('T','O','V') AND DatabaseName="+
            literal(schema)+" ORDER BY 1",cancel));
    if (engine==E::Vertica) {
        if (scope==S::Sequence)
            return firstColumn(read(db,"SELECT sequence_name FROM v_catalog.sequences WHERE sequence_schema="+
                literal(schema)+" ORDER BY sequence_name",cancel));
        return firstColumn(read(db,"SELECT table_name FROM v_catalog.tables WHERE NOT is_temp_table AND table_schema="+
            literal(schema)+" UNION SELECT table_name FROM v_catalog.views WHERE table_schema="+literal(schema)+" ORDER BY 1",cancel));
    }
    if (engine==E::Hana) {
        const auto filter=" WHERE SCHEMA_NAME="+literal(schema);
        if (scope==S::Routine)
            return firstColumn(read(db,"SELECT PROCEDURE_NAME FROM SYS.PROCEDURES"+filter+
                " UNION SELECT FUNCTION_NAME FROM SYS.FUNCTIONS"+filter,cancel));
        if (scope==S::Sequence) return firstColumn(read(db,"SELECT SEQUENCE_NAME FROM SYS.SEQUENCES"+filter,cancel));
        return firstColumn(read(db,"SELECT TABLE_NAME FROM SYS.TABLES"+filter+
            " UNION SELECT VIEW_NAME FROM SYS.VIEWS"+filter,cancel));
    }
    if (engine==E::Spanner && p.driver==DatabaseKind::SpannerPostgres)
        return firstColumn(read(db,scope==S::Sequence ?
            "SELECT SEQUENCE_NAME FROM INFORMATION_SCHEMA.SEQUENCES WHERE SEQUENCE_SCHEMA="+literal(schema)+" ORDER BY SEQUENCE_NAME" :
            "SELECT TABLE_NAME FROM INFORMATION_SCHEMA.TABLES WHERE TABLE_TYPE IN ('BASE TABLE','VIEW') AND TABLE_SCHEMA="+
                literal(schema)+" ORDER BY TABLE_NAME",cancel));
    if (engine==E::Spanner)
        return firstColumn(read(db,scope==S::Sequence ?
            "SELECT SEQUENCE_NAME FROM INFORMATION_SCHEMA.SEQUENCES WHERE SEQUENCE_SCHEMA="+bigQueryString(schema)+" ORDER BY SEQUENCE_NAME" :
            "SELECT TABLE_NAME FROM INFORMATION_SCHEMA.TABLES WHERE TABLE_TYPE='BASE TABLE' AND TABLE_SCHEMA="+
                bigQueryString(schema)+" ORDER BY TABLE_NAME",cancel));
    if (engine==E::Manticore) {
        QStringList names;
        for (const auto& name : firstColumn(read(db,"SHOW TABLES",cancel)))
            if (!name.isEmpty() && !name.startsWith("system.")) names<<name;
        return names;
    }
    if (engine==E::Impala) {
        if (schema.isEmpty()) return {};
        QStringList names;
        for (const auto& item:QStringList{"tables","views"}) {
            CatalogNode folder;
            folder.kind=item;
            folder.database=schema;
            const auto result=loadImpalaCatalog(db,p,folder,cancel);
            if (!result.error.isEmpty() || result.truncated || result.cancelled)
                fail("Impala 没有返回完整关系目录。"+result.error);
            for (const auto& node:result.nodes)
                if (!isSystemCatalogNode(p.driver,node)) names<<node.object;
        }
        names.removeDuplicates();
        return names;
    }
    if (engine==E::Hive) {
        if (schema.isEmpty()) return {};
        QStringList names;
        for (const auto& kind:QStringList{"tables","views","materializedViews"}) {
            CatalogNode folder;
            folder.kind=kind;
            folder.schema=schema;
            const auto result=loadCatalog(db,p,folder,cancel);
            if (!result.error.isEmpty() || result.truncated || result.cancelled)
                fail("Hive 关系目录未完整读取。"+result.error);
            for (const auto& node:result.nodes)
                if (!isSystemCatalogNode(p.driver,node)) names<<node.name;
        }
        names.removeDuplicates();
        return names;
    }
    if (engine==E::Databricks) {
        CatalogNode folder;
        folder.kind="tables";
        folder.database=activeDatabase(db,p,cancel);
        folder.schema=schema;
        if (folder.database.isEmpty() || schema.isEmpty()) return {};
        const auto result=loadDatabricksCatalog(db,p,folder,cancel);
        if (!result.error.isEmpty()) fail(result.error);
        QStringList names;
        for (const auto& node:result.nodes) names<<node.name;
        return names;
    }
    if (engine==E::Snowflake) {
        const auto database=activeDatabase(db,p,cancel);
        if (database.isEmpty() || schema.isEmpty()) return {};
        const auto prefix=quoteIdentifier(database,p.driver)+"."+quoteIdentifier(schema,p.driver);
        const auto result=read(db,QString(scope==S::Sequence ? "SHOW SEQUENCES IN SCHEMA " : "SHOW TABLES IN SCHEMA ")+prefix,cancel);
        QStringList names;
        for (const auto& row:result.rows) names<<showField(result,row,"name").toString();
        names.removeAll(QString{});
        return names;
    }
    if (engine == E::Cassandra) {
        checkName(schema);
        return firstColumn(read(db, "SELECT table_name FROM system_schema.tables WHERE keyspace_name=" +
            literal(schema), cancel));
    }
    if (engine == E::Firebird) {
        if (scope == S::Sequence)
            return firstColumn(read(db, "SELECT TRIM(RDB$GENERATOR_NAME) FROM RDB$GENERATORS "
                "WHERE COALESCE(RDB$SYSTEM_FLAG,0)=0 ORDER BY RDB$GENERATOR_NAME ROWS 5001", cancel));
        if (scope == S::Function)
            return firstColumn(read(db,"SELECT TRIM(RDB$FUNCTION_NAME) FROM RDB$FUNCTIONS "
                "WHERE RDB$PACKAGE_NAME IS NULL AND COALESCE(RDB$SYSTEM_FLAG,0)=0 "
                "ORDER BY RDB$FUNCTION_NAME ROWS 5001",cancel));
        if (scope == S::Package)
            return firstColumn(read(db,"SELECT TRIM(RDB$PACKAGE_NAME) FROM RDB$PACKAGES "
                "WHERE COALESCE(RDB$SYSTEM_FLAG,0)=0 ORDER BY RDB$PACKAGE_NAME ROWS 5001",cancel));
        if (scope == S::Routine)
            return firstColumn(read(db, "SELECT TRIM(RDB$PROCEDURE_NAME) FROM RDB$PROCEDURES "
                "WHERE RDB$PACKAGE_NAME IS NULL AND COALESCE(RDB$SYSTEM_FLAG,0)=0 "
                "ORDER BY RDB$PROCEDURE_NAME ROWS 5001", cancel));
        return firstColumn(read(db, "SELECT TRIM(RDB$RELATION_NAME) FROM RDB$RELATIONS "
            "WHERE COALESCE(RDB$SYSTEM_FLAG,0)=0 ORDER BY RDB$RELATION_NAME ROWS 5001", cancel));
    }
    checkName(schema);
    const auto key=engine==E::Postgres || engine==E::Cockroach ? pgLiteral(schema) : literal(schema);
    if (engine==E::Oracle) {
        const QString types=scope==S::Relation ? "'TABLE','VIEW','MATERIALIZED VIEW'" :
                            scope==S::Sequence ? "'SEQUENCE'" : p.driver == DatabaseKind::YashanDb ? "'PROCEDURE','UDF','PACKAGE'"
                            : "'PROCEDURE','FUNCTION','PACKAGE'";
        return firstColumn(read(db,"SELECT DISTINCT object_name FROM all_objects WHERE owner="+key+
            " AND object_type IN ("+types+") AND ROWNUM<=5001 ORDER BY object_name",cancel));
    }
    if (engine==E::Db2)
        return firstColumn(read(db,"SELECT TABNAME FROM SYSCAT.TABLES WHERE TABSCHEMA="+key+
            " AND TYPE IN ('T','V','S','N') ORDER BY TABNAME FETCH FIRST 5001 ROWS ONLY",cancel));
    if (engine==E::ClickHouse)
        return firstColumn(read(db,"SHOW TABLES FROM "+identifier(schema,p.driver),cancel));
    if (engine==E::MySql || engine==E::Doris || engine==E::StarRocks)
        return firstColumn(read(db,"SHOW FULL TABLES FROM "+identifier(schema,p.driver),cancel));
    const QString national=engine==E::SqlServer ? "N" : "";
    if (scope==S::Sequence)
        return firstColumn(read(db,"SELECT sequence_name FROM information_schema.sequences WHERE sequence_schema="+key+" ORDER BY sequence_name",cancel));
    if (scope==S::Routine)
        return firstColumn(read(db,"SELECT DISTINCT routine_name FROM information_schema.routines WHERE routine_schema="+national+key+" ORDER BY routine_name",cancel));
    return firstColumn(read(db,"SELECT table_name FROM information_schema.tables WHERE table_schema="+national+key+" ORDER BY table_name",cancel));
}
} // namespace quesail
