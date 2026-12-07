#include "ignite3_accounts.hpp"
#include "quesail/intersystems.hpp"
#include "quesail/materialize.hpp"
#include "dremio.hpp"
#include "quesail/nacos_accounts.hpp"
#include "quesail/informix.hpp"
#include "databend_table.hpp"
#include "postgres_catalog_names.hpp"
#include "server_accounts_internal.hpp"
#include "quesail/vector_service.hpp"
#include "quesail/etcd_commands.hpp"
#include "quesail/tdengine.hpp"
#include "quesail/iotdb.hpp"
#include "quesail/cnosdb.hpp"
#include "quesail/manticore.hpp"
#include "quesail/spanner.hpp"
#include "quesail/namespace_design.hpp"
#include "quesail/snowflake_catalog.hpp"
#include "quesail/databricks_catalog.hpp"
#include "quesail/tablespaces.hpp"
#include <QVersionNumber>
#include <QJsonDocument>

namespace quesail {
using E = AccountEngine;
using A = AccountAction;
using S = AccountScope;
using P = PrincipalKind;
using namespace accounts;

namespace {

void checkMySqlRoleVersion(const ConnectionProfile& profile, const ServerAccountChange& change,
                               const QString& serverVersion) {
    const auto version = QVersionNumber::fromString(serverVersion);
    const bool standardTooOld = profile.driver == DatabaseKind::CustomMySql &&
        (version < QVersionNumber(8,0) || serverVersion.contains("MariaDB",Qt::CaseInsensitive));
    const bool vendorTooOld = (profile.driver == DatabaseKind::PolarDbXStandard || profile.driver == DatabaseKind::GreatSql) &&
        !version.isNull() && version < QVersionNumber(8,0);
    if ((standardTooOld || vendorTooOld) &&
        (change.principal.kind == P::Role ||
         (change.scope == S::Membership && (change.action == A::Grant || change.action == A::Revoke))))
        fail("角色管理需要 MySQL 8.0 或以上兼容内核。");
}

QString passwordSql(DatabaseKind kind, QString password, bool preview) {
    if (preview)
        password = "[密码已隐藏]";
    checkName(password, kind == DatabaseKind::YashanDb ? 64 : 1024);
    switch (accountEngine(kind)) {
    case E::Postgres: case E::Cockroach: return pgLiteral(password);
    case E::Exasol:
        return quoteIdentifier(password,kind);
    case E::Teradata:
        if (password.contains('"')) fail("Teradata 密码不能包含双引号。");
        return "\"" + password + "\"";
    case E::SunDb: case E::Oracle:
        if (password.contains('"'))
            fail("Oracle 密码不能包含双引号。");
        return "\"" + password + "\"";
    case E::SqlServer: return "N" + literal(password);
    case E::MySql: case E::GBase8a: case E::ClickHouse: return backslashLiteral(password);
    case E::Doris: case E::StarRocks:
        if (password.contains('\\') || password.contains('\''))
            fail("当前数据库的账号表单不接受引号或反斜杠密码。");
        return literal(password);
    default: return literal(password);
    }
}

bool permissionAction(A action) {
    return action == A::Grant || action == A::Revoke || action == A::Deny;
}

QString principalSql(DatabaseKind kind, const ServerPrincipal &principal) {
    const auto engine=accountEngine(kind);
    if (engine==E::GBase8a) return gbasePrincipal(principal);
    if (engine==E::MySql || engine==E::Doris || engine==E::StarRocks)
        return mysqlPrincipal(principal,engine);
    if (engine == E::Cassandra) {
        checkName(principal.name, 128);
        return literal(principal.name);
    }
    return identifier(engine==E::Cockroach ? principal.name.toLower() : principal.name,kind);
}

QString roleStatement(const ConnectionProfile &p, const ServerAccountChange &change, const QString &recipient) {
    const auto engine=accountEngine(p.driver,change.realm);
    const bool grant=change.action==A::Grant;
    if (change.action==A::Deny)
        fail("角色成员不支持 DENY，请使用添加或移除成员。");
    if (change.object.compare(change.principal.name,engine==E::Cockroach ? Qt::CaseInsensitive : Qt::CaseSensitive)==0 &&
        (change.extra.isEmpty() || change.extra==change.principal.host))
        fail("角色不能加入自身。");
    const auto role=principalSql(p.driver,{change.object,change.extra,P::Role,{},false});
    if (engine==E::SqlServer || engine==E::SqlServerInstance)
        return QString(engine==E::SqlServerInstance ? "ALTER SERVER ROLE " : "ALTER ROLE ")+role+
               (grant ? " ADD MEMBER " : " DROP MEMBER ")+recipient;
    const auto roleKeyword=engine==E::Db2 ? "ROLE " : "";
    const auto recipientKind=engine==E::StarRocks ? (change.principal.kind==P::Role ? "ROLE " : "USER ") : "";
    return QString(grant ? "GRANT " : "REVOKE ")+roleKeyword+role+(grant ? " TO " : " FROM ")+recipientKind+recipient+
           (grant && change.option ? " WITH ADMIN OPTION" : "");
}

QString privilegeScope(const ConnectionProfile &p, const ServerAccountChange &change, bool mysqlLiteral) {
    const auto engine=accountEngine(p.driver,change.realm);
    const auto scope=change.scope;
    if (scope==S::Server) {
        if (engine == E::Cassandra) return " ON ALL KEYSPACES";
        return engine==E::MySql || engine==E::GBase8a || engine==E::ClickHouse ? " ON *.*" : "";
    }
    if (scope==S::Database) {
        if (engine==E::SqlServer) return {};
        if (engine==E::Db2) return " ON DATABASE";
        return " ON DATABASE "+identifier(p.database,p.driver);
    }
    if (engine == E::Firebird) {
        const auto object = identifier(change.object, p.driver);
        if (scope == S::Sequence) return " ON SEQUENCE " + object;
        if (scope == S::Routine) return " ON PROCEDURE " + object;
        if (scope == S::Function) return " ON FUNCTION " + object;
        if (scope == S::Package) return " ON PACKAGE " + object;
        return " ON TABLE " + object;
    }
    const auto schema=identifier(change.schema,p.driver);
    if (scope==S::Schema) {
        if (engine == E::Cassandra) return " ON KEYSPACE " + schema;
        if (engine==E::MySql || engine==E::GBase8a) {
            auto exact=change.schema;
            if (exact.contains('\\'))
                fail("此数据库名含反斜杠，请使用原生 SQL 确认精确授权范围。");
            if (!mysqlLiteral) {
                exact.replace("_","\\_");
                exact.replace("%","\\%");
            }
            return " ON "+identifier(exact,p.driver)+".*";
        }
        if (engine==E::ClickHouse || engine==E::Doris)
            return " ON "+schema+".*";
        if (engine==E::StarRocks)
            return " ON ALL TABLES IN DATABASE "+schema;
        return (engine==E::SqlServer ? " ON SCHEMA::" : " ON SCHEMA ")+schema;
    }
    const auto name=schema+"."+identifier(change.object,p.driver);
    if (engine==E::SqlServer) return " ON OBJECT::"+name;
    if (engine==E::StarRocks || engine==E::Cassandra) return " ON TABLE "+name;
    if (engine==E::Oracle || engine==E::MySql || engine==E::GBase8a || engine==E::Doris || engine==E::ClickHouse ||
        engine==E::H2 || engine==E::Db2) return " ON "+name;
    return (scope==S::Sequence ? " ON SEQUENCE " : " ON TABLE ")+name;
}

QString sqlChange(const ConnectionProfile &p, const ServerAccountChange &change, bool preview, bool mysqlLiteral) {
    checkMySqlRoleVersion(p, change, p.serverVersion);
    const auto engine=accountEngine(p.driver,change.realm);
    const auto role=change.principal.kind==P::Role;
    const auto action=change.action;
    checkName(change.principal.name,128,engine==E::MySql && action!=A::Create && !role);
    if (action == A::Drop && !role && engine == E::Oracle) {
        CatalogNode schema;
        schema.kind = "schema";
        schema.schema = change.principal.name;
        if (isSystemCatalogNode(p.driver, schema))
            fail("不能删除数据库内置用户和其 Schema。");
    }
    const auto name=principalSql(p.driver,change.principal);
    const auto kind=engine==E::SqlServerInstance ? (role ? "SERVER ROLE " : "LOGIN ") :
                    (role ? "ROLE " : "USER ");
    if (permissionAction(action)) {
        if (change.scope==S::Membership)
            return roleStatement(p,change,engine==E::Db2 || engine==E::Firebird ? QString(kind)+name : name);
        const auto target=privilegeScope(p,change,mysqlLiteral);
        const auto recipient=engine==E::Db2 || engine==E::StarRocks || engine==E::Firebird || (engine==E::Doris && role)
            ? QString(kind)+name : name;
        const auto verb=action==A::Grant ? "GRANT " : action==A::Revoke ? "REVOKE " : "DENY ";
        if (change.option && engine==E::Oracle && role && change.scope!=S::Server)
            fail("Oracle 对象权限的 GRANT OPTION 只能授予用户。");
        const auto option=engine==E::Oracle && change.scope==S::Server ? " WITH ADMIN OPTION" : " WITH GRANT OPTION";
        return verb+change.privilege+target+(action==A::Revoke ? " FROM " : " TO ")+recipient+
               (action==A::Grant && change.option ? option : "");
    }
    const auto plugin = engine == E::Firebird && !role && !change.principal.host.isEmpty()
        ? " USING PLUGIN " + identifier(change.principal.host, p.driver) : QString{};
    if (engine == E::Cassandra) {
        if (action == A::Drop) return "DROP ROLE " + name;
        if (action == A::Enable || action == A::Disable)
            return "ALTER ROLE " + name + " WITH LOGIN = " + (action == A::Enable ? "true" : "false");
        if (action == A::Create && role)
            return "CREATE ROLE " + name + " WITH LOGIN = false";
        const auto password = passwordSql(p.driver, change.password, preview);
        return action == A::Create ? "CREATE ROLE " + name + " WITH LOGIN = true AND PASSWORD = " + password
                                  : "ALTER ROLE " + name + " WITH PASSWORD = " + password;
    }
    if (action==A::Drop)
        return QString("DROP ")+(engine==E::Postgres || engine==E::Cockroach ? "ROLE " : kind)+name+plugin;
    if (action==A::Rename) {
        if (engine==E::MySql || engine==E::GBase8a) {
            auto renamed=change.principal;
            renamed.name=change.extra;
            return "RENAME USER "+name+" TO "+principalSql(p.driver,renamed);
        }
        const auto rename=identifier(change.extra,p.driver);
        if (engine==E::SqlServer || engine==E::SqlServerInstance)
            return QString("ALTER ")+kind+name+" WITH NAME = "+rename;
        const auto type=engine==E::Postgres || engine==E::Cockroach ? "ROLE " : kind;
        return QString("ALTER ")+type+name+" RENAME TO "+rename;
    }
    if (action==A::Disable || action==A::Enable) {
        const bool enable=action==A::Enable;
        if (engine==E::Postgres || engine==E::Cockroach)
            return "ALTER ROLE "+name+(enable ? " LOGIN" : " NOLOGIN");
        if (engine==E::SqlServerInstance)
            return "ALTER LOGIN "+name+(enable ? " ENABLE" : " DISABLE");
        if (engine == E::Firebird)
            return "ALTER USER " + name + (enable ? " ACTIVE" : " INACTIVE") + plugin;
        return "ALTER USER "+name+(enable ? " ACCOUNT UNLOCK" : " ACCOUNT LOCK");
    }
    if (action==A::Create && role) {
        if (p.driver == DatabaseKind::GaussDb || usesGaussWireCatalog(p.driver))
            return "CREATE ROLE " + name + " NOLOGIN PASSWORD DISABLE";
        return QString("CREATE ")+kind+name+(engine==E::Postgres || engine==E::Cockroach ? " NOLOGIN" : "");
    }
    if (action==A::Create && engine==E::SqlServer && change.password.isEmpty()) {
        if (change.extra.isEmpty()) return "CREATE USER "+name+" WITHOUT LOGIN";
        return "CREATE USER "+name+" FOR LOGIN "+identifier(change.extra,p.driver);
    }
    const auto password=passwordSql(p.driver,change.password,preview);
    if (engine==E::Postgres || engine==E::Cockroach) {
        auto statement=action==A::Create ? "CREATE ROLE "+name+" LOGIN" : "ALTER ROLE "+name;
        if ((hasGaussDatabaseNode(p.driver) || usesGaussWireCatalog(p.driver)) && action==A::Create && change.tablespaceQuotaMiB) {
            const auto quota=*change.tablespaceQuotaMiB;
            if (quota<1 || quota>1048576) fail("用户持久空间配额范围为 1 到 1048576 MiB。");
            statement+=" PERM SPACE '"+QString::number(quota)+"M'";
        }
        return statement + " PASSWORD " + password;
    }
    if (engine==E::SqlServer || engine==E::SqlServerInstance)
        return QString(action==A::Create ? "CREATE " : "ALTER ")+kind+name+" WITH PASSWORD = "+password;
    if (engine == E::Firebird)
        return QString(action == A::Create ? "CREATE USER " : "ALTER USER ") + name + " PASSWORD " + password + plugin;
    if (engine==E::H2)
        return (action==A::Create ? "CREATE USER "+name+" PASSWORD " : "ALTER USER "+name+" SET PASSWORD ")+password;
    if (engine==E::ClickHouse)
        return (action==A::Create ? "CREATE USER "+name : "ALTER USER "+name)+" IDENTIFIED WITH sha256_password BY "+password;
    auto statement = (action==A::Create ? "CREATE USER "+name : "ALTER USER "+name)+" IDENTIFIED BY "+password;
    if (p.driver == DatabaseKind::Dameng && action == A::Create) {
        if (!change.defaultTablespace.isEmpty())
            statement += " DEFAULT TABLESPACE " + identifier(change.defaultTablespace, p.driver);
        if (!change.defaultIndexTablespace.isEmpty())
            statement += " DEFAULT INDEX TABLESPACE " + identifier(change.defaultIndexTablespace, p.driver);
        if (change.tablespaceQuotaMiB) {
            const auto quota = *change.tablespaceQuotaMiB;
            if (quota < -1 || quota > 1048576) fail("表空间配额超出范围。");
            if (quota == -1) statement += " QUOTA UNLIMITED";
            else if (quota == 0) statement += " QUOTA 0";
            else {
                if (change.defaultTablespace.isEmpty()) fail("设置固定配额前请选择默认数据表空间。");
                statement += " QUOTA " + QString::number(quota) + "M ON " + identifier(change.defaultTablespace, p.driver);
            }
        }
    }
    if (p.driver == DatabaseKind::YashanDb && action == A::Create) {
        if (!change.defaultTablespace.isEmpty())
            statement += " DEFAULT TABLESPACE " + identifier(change.defaultTablespace, p.driver);
        if (!change.temporaryTablespace.isEmpty())
            statement += " TEMPORARY TABLESPACE " + identifier(change.temporaryTablespace, p.driver);
        if (change.tablespaceQuotaMiB) {
            const int quota = *change.tablespaceQuotaMiB;
            if (quota < -1 || quota > 1048576) fail("表空间配额超出范围。");
            if (change.defaultTablespace.isEmpty()) fail("设置配额前请选择默认数据表空间。");
            statement += " QUOTA " + (quota == -1 ? QString("UNLIMITED") :
                quota == 0 ? QString("0") : QString::number(quota) + "M") +
                " ON " + identifier(change.defaultTablespace, p.driver);
        }
    }
    return statement;
}

QString impalaChange(const ConnectionProfile& profile,const ServerAccountChange& change) {
    const auto kind=profile.driver;
    const auto name=identifier(change.principal.name,kind);
    if (change.action==A::Create) return "CREATE ROLE "+name;
    if (change.action==A::Drop) return "DROP ROLE "+name;
    const bool grant=change.action==A::Grant;
    const auto command=QString(grant ? "GRANT " : "REVOKE ");
    const auto direction=QString(grant ? " TO " : " FROM ");
    if (change.scope==S::Membership)
        return command+"ROLE "+name+direction+"GROUP "+identifier(change.object,kind);
    QString target;
    if (change.scope==S::Server) target="SERVER";
    else {
        if (change.schema.startsWith("_impala",Qt::CaseInsensitive))
            fail("Impala 系统数据库授权由服务端管理。");
        target=change.scope==S::Database ? "DATABASE "+identifier(change.schema,kind) :
            "TABLE "+identifier(change.schema,kind)+"."+identifier(change.object,kind);
    }
    return command+change.privilege+" ON "+target+direction+(change.principal.kind==P::Role ? "ROLE " : "USER ")+name+
        (change.option ? " WITH GRANT OPTION" : "");
}

QString hiveChange(const ConnectionProfile& profile,const ServerAccountChange& change) {
    const auto kind=profile.driver;
    const bool role=change.principal.kind==P::Role;
    const auto principal=identifier(change.principal.name,kind);
    const bool protectedRole=role && QStringList{"public","admin"}.contains(change.principal.name.toLower());
    if (protectedRole) fail("Hive 内置角色由服务器管理。");
    if (change.action==A::Create) return "CREATE ROLE "+principal;
    if (change.action==A::Drop) return "DROP ROLE "+principal;
    const bool grant=change.action==A::Grant;
    const auto grantee=QString(grant?" TO ":" FROM ")+(role?"ROLE ":"USER ")+principal;
    const auto command=QString(grant?"GRANT ":"REVOKE ");
    if (change.scope==S::Membership) {
        if (role && change.object.compare(change.principal.name,Qt::CaseInsensitive)==0)
            fail("Hive 角色不能包含自身。");
        if (QStringList{"public","admin"}.contains(change.object.toLower()))
            fail("Hive 内置角色成员由服务器配置管理。");
        return command+identifier(change.object,kind)+grantee+(change.option ? " WITH ADMIN OPTION" : "");
    }
    CatalogNode node;
    node.kind="table";
    node.schema=change.schema;
    node.object=change.object;
    if (isSystemCatalogNode(kind,node)) fail("系统关系由 Hive 管理。");
    return command+change.privilege+" ON TABLE "+identifier(node.schema,kind)+"."+identifier(node.object,kind)+
        grantee+(change.option ? " WITH GRANT OPTION" : "");
}

QString databricksChange(const ConnectionProfile& profile,const ServerAccountChange& change) {
    const auto driver=profile.driver;
    const auto principal=identifier(change.principal.name,driver);
    const bool group=change.principal.kind==P::Role;
    if (group && QStringList{"users","admins","account users"}.contains(change.principal.name.toLower()))
        fail("系统组由 Databricks 管理。");
    if (change.action==A::Create) return "CREATE GROUP "+principal;
    if (change.action==A::Drop) return "DROP GROUP "+principal;
    const bool grant=change.action==A::Grant;
    if (change.scope==S::Membership) {
        if (group && change.object.compare(change.principal.name,Qt::CaseInsensitive)==0)
            fail("不能将组设为自身的成员。");
        return "ALTER GROUP "+identifier(change.object,driver)+(grant ? " ADD " : " DROP ")+
            (group ? "GROUP " : "USER ")+principal;
    }
    CatalogNode node;
    node.database=profile.database;
    node.schema=change.schema;
    node.object=change.object;
    node.kind=change.scope==S::Database ? "database" : change.scope==S::Schema ? "schema" : "table";
    if (node.database=="hive_metastore" || isSystemCatalogNode(driver,node))
        fail("此授权表单适用于 Unity Catalog 用户对象。");
    return QString(grant ? "GRANT " : "REVOKE ")+change.privilege+" ON "+
        (node.kind=="database" ? QString("CATALOG") : node.kind.toUpper())+" "+
        databricksQualifiedName(profile,node)+(grant ? " TO " : " FROM ")+principal;
}

QString snowflakeChange(const ConnectionProfile& profile,const ServerAccountChange& change,bool preview) {
    const auto kind=profile.driver;
    const bool role=change.principal.kind==P::Role;
    const auto principal=QString(role ? "ROLE " : "USER ")+identifier(change.principal.name,kind);
    const auto action=change.action;
    if (action==A::Drop) return "DROP "+principal;
    if (action==A::Rename) return "ALTER "+principal+" RENAME TO "+identifier(change.extra,kind);
    if (action==A::Enable || action==A::Disable)
        return "ALTER "+principal+" SET DISABLED="+QString(action==A::Disable ? "TRUE" : "FALSE");
    if (action==A::Create && role) return "CREATE "+principal;
    if (action==A::Create || action==A::Password) {
        const auto password=preview ? QString("[密码已隐藏]") : change.password;
        checkName(password,1024);
        return QString(action==A::Create ? "CREATE " : "ALTER ")+principal+
            (action==A::Create ? " PASSWORD=" : " SET PASSWORD=")+snowflakeLiteral(password);
    }
    const bool grant=action==A::Grant;
    const auto verb=QString(grant ? "GRANT " : "REVOKE ");
    const auto recipient=QString(grant ? " TO " : " FROM ")+principal;
    if (change.scope==S::Membership) {
        if (role && change.object==change.principal.name) fail("角色不能加入自身。");
        return verb+"ROLE "+identifier(change.object,kind)+recipient;
    }
    CatalogNode scope;
    scope.database=profile.database;
    scope.schema=change.schema;
    scope.object=change.object;
    scope.kind=change.scope==S::Database ? "database" : change.scope==S::Schema ? "schema" :
        change.scope==S::Sequence ? "sequence" : "table";
    if (isSystemCatalogNode(kind,scope)) fail("只能通过此入口授权用户对象。");
    return verb+change.privilege+" ON "+scope.kind.toUpper()+" "+snowflakeQualifiedName(profile,scope)+
        recipient+(change.option ? " WITH GRANT OPTION" : "");
}

void validate(const ConnectionProfile &p, const ServerAccountChange &change) {
    if (change.realm==AccountRealm::Instance && p.driver!=DatabaseKind::SQLServer)
        fail("此数据库没有独立的实例级账号工作台。");
    const auto engine=accountEngine(p.driver,change.realm);
    if (!accountActionAvailable(engine,change.action,change.principal,p.driver))
        fail("此账号或数据库类型不可执行该操作。");
    if (engine==E::Milvus) {
        const auto& name = change.principal.name;
        checkName(name);
        if (change.action != A::Password && (change.principal.kind == P::Role ?
            name == "admin" || name == "public" : name == "root" || name == p.user ||
                (p.password.contains(':') && name == p.password.section(':',0,0))))
            fail("请使用其他 Milvus 用户或自定义角色。");
        if (change.action == A::Create && change.principal.kind == P::User) checkName(change.password,1024);
        if (change.action == A::Password) {
            checkName(change.currentPassword,1024);
            checkName(change.password,1024);
        }
        if (permissionAction(change.action) && change.scope == S::Membership) {
            checkName(change.object);
            if (change.object == "public") fail("public 为自动授予的内置角色。");
        }
        if (permissionAction(change.action) && (change.scope == S::Relation || change.scope == S::Schema)) {
            checkName(change.schema);
            if (change.schema == "*") fail("请选择目标数据库。");
        }
        if (permissionAction(change.action) && change.scope == S::Relation) {
            checkName(change.object);
            if (change.object == "*") fail("请选择目标集合。");
        }
    }
    if (engine==E::Weaviate) {
        checkName(change.principal.name);
        if (change.principal.kind==P::Role && weaviateBuiltInRole(change.principal.name))
            fail("请选择 Weaviate 自定义角色。");
        if (permissionAction(change.action)) {
            checkName(change.object);
            if (change.scope==S::Relation) {
                static const QRegularExpression collection(R"(^[A-Z][A-Za-z0-9_]{0,254}$)");
                if (!collection.match(change.object).hasMatch()) fail("请选择一个明确的 Weaviate 集合。");
            }
        }
    }
    if (engine==E::GBase8a) {
        if (change.principal.name.compare("root",Qt::CaseInsensitive)==0 ||
            (change.action!=A::Create && change.principal.kind==P::User && change.principal.name==p.user) ||
            (change.action==A::Rename && change.extra.compare("root",Qt::CaseInsensitive)==0))
            fail("此入口不变更内置管理员或当前连接的 GBase 8a 账号。");
        CatalogNode scope;
        scope.kind="database";
        scope.database=change.schema;
        if (permissionAction(change.action) && change.scope!=S::Server && change.scope!=S::Membership &&
            isSystemCatalogNode(p.driver,scope))
            fail("请选择用户数据库。");
    }
    if (engine==E::Snowflake && ((change.principal.kind==P::Role && snowflakeSystemRole(change.principal.name)) ||
        (change.principal.kind==P::User && change.action!=A::Create &&
         change.principal.name.compare(p.user,Qt::CaseInsensitive)==0)))
        fail("此入口只操作其他用户和自定义账号角色。");
    if (engine == E::Cassandra && (change.principal.name == "cassandra" ||
        (!p.user.isEmpty() && change.principal.name == p.user)))
        fail("内置角色和当前连接角色不能通过此工作台修改。");
    if (engine==E::Manticore && change.action!=A::Create && !p.user.isEmpty() && change.principal.name==p.user)
        fail("请在其他账号的管理会话中变更当前用户。");
    if (p.driver == DatabaseKind::YashanDb && (protectedSchema(p.driver, change.principal.name) ||
        (change.action != A::Create && change.principal.kind == P::User && change.principal.name == p.user)))
        fail("内置账号和当前连接用户不能通过此工作台修改。");
    if (engine==E::Derby) {
        if (change.principal.name=="PUBLIC" || change.principal.name=="_SYSTEM" ||
            (change.action!=A::Create && change.principal.name==p.user))
            fail("请选择其他 Derby 用户或角色。");
        if (permissionAction(change.action) && change.scope==S::Membership &&
            (change.object=="PUBLIC" || change.object==change.principal.name))
            fail("请选择其他 Derby 用户角色。");
    }
    if (engine==E::HsqlDb) {
        static const QSet<QString> protectedNames{"_SYSTEM","DBA","PUBLIC","CREATE_SCHEMA","CHANGE_AUTHORIZATION","SCRIPT_OPS"};
        if (protectedNames.contains(change.principal.name) ||
            (change.action!=A::Create && change.principal.name.compare(p.user,Qt::CaseInsensitive)==0))
            fail("请选择其他 HyperSQL 用户或自定义角色。");
        if (permissionAction(change.action) && change.scope==S::Membership &&
            (protectedNames.contains(change.object) || change.object==change.principal.name))
            fail("请选择其他自定义 HyperSQL 角色。");
    }
    if (engine==E::Dremio) {
        checkName(change.principal.name,128);
        if (QStringList{"admin","public","$dremio$"}.contains(change.principal.name.toLower()) ||
            (change.action!=A::Create && change.principal.name.compare(p.user,Qt::CaseInsensitive)==0))
            fail("请选择其他 Dremio 用户或自定义角色。");
    }
    if (engine==E::Trino) {
        if (p.database.isEmpty() || p.database.compare("system",Qt::CaseInsensitive)==0 ||
            QStringList{"admin","public"}.contains(change.principal.name.toLower()))
            fail("请选择用户 Catalog 下的自定义角色。");
        if (permissionAction(change.action) && change.scope==S::Membership &&
            change.object.compare(change.principal.name,Qt::CaseInsensitive)==0)
            fail("角色不能加入自身。");
    }
    if (engine==E::Redshift) {
        const auto name=change.principal.name.toLower();
        if (name=="rdsdb" || name=="public" || name.startsWith("sys:") ||
            name.startsWith("iam:") || name.startsWith("iamr:") ||
            change.principal.name.compare(p.user,Qt::CaseInsensitive)==0)
            fail("请选择其他 Redshift 数据库用户或自定义角色。");
        if (permissionAction(change.action) && change.scope==S::Membership &&
            change.object.compare(change.principal.name,Qt::CaseInsensitive)==0)
            fail("角色不能加入自身。");
    }
    if (engine==E::XuguDb) {
        const auto name=change.principal.name.toUpper();
        if (QStringList{"SYSDBA","SYSTEM","DBA","PUBLIC","RESOURCE","CONNECT","GUEST"}.contains(name) ||
            change.principal.name.compare(p.user,Qt::CaseInsensitive)==0)
            fail("请选择其他虚谷用户或自定义角色。");
        if (permissionAction(change.action) && change.scope==S::Membership &&
            change.object==change.principal.name)
            fail("角色不能加入自身。");
    }
    if (engine==E::Oscar) {
        const auto name=change.principal.name.toUpper();
        if (QStringList{"SYSDBA","SYSSECURE","SYSAUDIT","SYSFTSDBA","PUBLIC","DBA","RESOURCE","CONNECT",
                "SECURE","SECURE_OPER","AUDIT","AUDIT_OPER"}.contains(name) ||
            (change.principal.kind==P::User && change.principal.name==p.user))
            fail("请选择其他神通用户或自定义角色。");
        CatalogNode target;
        target.kind="table";
        target.schema=change.schema;
        if (permissionAction(change.action) && change.scope==S::Relation && isSystemCatalogNode(p.driver,target))
            fail("请选择用户 Schema 中的表。");
    }
    if (engine==E::SunDb) {
        const auto protectedAccount=[](const QString& name) {
            return QStringList{"SYS","SYSTEM","ADMIN","PUBLIC","SYSDBA"}.contains(name.toUpper());
        };
        if (protectedAccount(change.principal.name) || change.principal.name==p.user)
            fail("请选择其他 SUNDB 用户。");
        CatalogNode target;
        target.kind="table";
        target.schema=change.schema;
        if (change.scope==S::Relation && permissionAction(change.action) && isSystemCatalogNode(p.driver,target))
            fail("请选择用户 Schema 下的表。");
    }
    if (!permissionAction(change.action))
        return;
    if (!accountScopes(engine,change.principal.kind).contains(change.scope))
        fail("当前数据库不支持该授权范围。");
    if (change.option && (change.action!=A::Grant || !accountDelegationAvailable(engine,change.scope)))
        fail("当前操作不支持转授权。");
    const auto privileges=accountPrivileges(engine,change.scope);
    if (!privileges.isEmpty() && !privileges.contains(change.privilege))
        fail("请从当前范围的权限列表中选择。");
}

QJsonObject milvusAccountCommand(const ServerAccountChange& change) {
    const bool role = change.principal.kind == P::Role;
    QJsonObject command{{role ? "roleName" : "userName",change.principal.name}};
    if (change.action == A::Create) command["operation"] = role ? "accountCreateRole" : "accountCreateUser";
    else if (change.action == A::Drop) command["operation"] = role ? "accountDropRole" : "accountDropUser";
    else if (change.action == A::Password) command["operation"] = "accountPassword";
    else if (change.scope == S::Membership) {
        command["operation"] = change.action == A::Grant ? "accountGrantRole" : "accountRevokeRole";
        command["roleName"] = change.object;
    } else {
        command["operation"] = change.action == A::Grant ? "accountGrantPrivilege" : "accountRevokePrivilege";
        command["dbName"] = change.scope == S::Server ? "*" : change.schema;
        command["collectionName"] = change.scope == S::Relation ? change.object : "*";
        command["privilege"] = change.privilege;
    }
    return command;
}

QJsonObject weaviateAccountCommand(const ServerAccountChange& change) {
    const bool role=change.principal.kind==P::Role;
    QJsonObject command{{"principal",change.principal.name}};
    switch (change.action) {
    case A::Create: command["operation"]=role ? "accountCreateRole" : "accountCreateUser"; break;
    case A::Drop: command["operation"]=role ? "accountDropRole" : "accountDropUser"; break;
    case A::Password: command["operation"]="accountRotateKey"; break;
    case A::Enable: command["operation"]="accountEnableUser"; break;
    case A::Disable: command["operation"]="accountDisableUser"; break;
    case A::Grant: case A::Revoke:
        if (change.scope==S::Membership) {
            command["operation"]=change.action==A::Grant ? "accountGrantRole" : "accountRevokeRole";
            command["role"]=change.object;
        } else {
            command["operation"]=change.action==A::Grant ? "accountGrantPrivilege" : "accountRevokePrivilege";
            QJsonObject scope{{"collection",change.object}};
            const auto resource=change.privilege.section('_',-1);
            if (resource=="data" || resource=="tenants") scope["tenant"]="*";
            command["permission"]=QJsonObject{{"action",change.privilege},{resource,scope}};
        }
        break;
    default: fail("此 Weaviate 账号操作不可用。");
    }
    return command;
}

QJsonObject etcdAccountCommand(const ConnectionProfile& profile,const ServerAccountChange& change) {
    const bool role=change.principal.kind==P::Role;
    const bool grant=change.action==A::Grant;
    const bool legacy=profile.driver==DatabaseKind::EtcdV2;
    QJsonObject command{{"principal",change.principal.name}};
    switch (change.action) {
    case A::Create:
        command["operation"]=role ? "accountCreateRole" : "accountCreateUser";
        if (!role && legacy) command["role"]=change.extra;
        break;
    case A::Drop: command["operation"]=role ? "accountDropRole" : "accountDropUser"; break;
    case A::Password: command["operation"]="accountPassword"; break;
    case A::Grant: case A::Revoke:
        if (change.scope==S::Membership) {
            command["operation"]=grant ? "accountGrantRole" : "accountRevokeRole";
            command["role"]=change.object;
        } else {
            command["operation"]=grant ? "accountGrantPermission" : "accountRevokePermission";
            command["key"]=change.object;
            command["prefix"]=change.scope==S::EtcdPrefix;
            if (grant || legacy) command["privilege"]=change.privilege;
        }
        break;
    default: fail("此 etcd 账号操作不可用。");
    }
    return command;
}

QString build(const ConnectionProfile &p, const ServerAccountChange &change, bool preview, bool mysqlLiteral = false) {
    validate(p,change);
    const auto engine=accountEngine(p.driver,change.realm);
    if (engine==E::Ignite3)
        return "PATCH /management/v1/configuration/cluster/\n"+
            QString::fromUtf8(QJsonDocument(ignite3AccountPatch(change,true)).toJson());
    if (engine==E::Ignite2) {
        const auto& name=change.principal.name;
        checkName(name,60);
        if (name.contains('"') || name.toUtf8().size()>60)
            fail("Ignite 2 用户名最多 60 个 UTF-8 字节，且不能包含双引号。");
        const auto principal=quoteIdentifier(name,DatabaseKind::Ignite2);
        if (change.action==A::Drop) return "DROP USER "+principal;
        if (change.password.isEmpty() || change.password.size()>1024 || change.password.contains(QChar(0)))
            fail("请输入有效的 Ignite 2 密码。");
        return (change.action==A::Create ? "CREATE USER " : "ALTER USER ")+principal+
            " WITH PASSWORD "+literal(preview ? QString("[密码已隐藏]") : change.password);
    }
    if (engine==E::Milvus) {
        auto command = milvusAccountCommand(change);
        if (change.action == A::Password) command["newPassword"] = "••••••••";
        if ((change.action == A::Create && change.principal.kind == P::User) ||
            change.action == A::Password) command["password"] = "••••••••";
        const auto request = vectorServiceRequest(p, command, {});
        return QString::fromLatin1(request.method) + ' ' + QString::fromLatin1(request.path) +
            "\n" + vectorServiceCommandText(request.body);
    }
    if (engine==E::Weaviate) {
        const auto request=vectorServiceRequest(p,weaviateAccountCommand(change),{});
        const auto summary=QString::fromLatin1(request.method)+' '+QString::fromLatin1(request.path);
        return request.body.isEmpty() ? summary : summary+'\n'+vectorServiceCommandText(request.body);
    }
    if (engine==E::Nacos) {
        const auto command=nacosAccountCommand(p,change);
        const auto operation=command.value("operation").toString();
        const bool secret=operation=="accountCreateUser" || operation=="accountPassword";
        if (secret) checkName(change.password,1024);
        const auto request=nacosAccountRequest(p,command,secret ? QString("[密码已隐藏]") : QString{});
        auto preview=command;
        if (secret) preview["password"]="••••••••";
        return QString::fromLatin1(request.method)+" "+QString::fromLatin1(request.path).section('?',0,0)+
            '\n'+vectorServiceCommandText(preview);
    }
    if (engine==E::Etcd) {
        const auto command=etcdAccountCommand(p,change);
        auto request=p.driver==DatabaseKind::EtcdV2 ? etcdV2AccountRequest(p,command) : etcdV3AccountRequest(p,command);
        if (request.needsPassword) {
            checkName(change.password,1024);
            request.body["password"]="••••••••";
        }
        QString scope;
        if (change.scope==S::EtcdPrefix || change.scope==S::EtcdKey)
            scope=accountScopeLabel(engine,change.scope)+" · "+change.object+"\n";
        const auto summary=scope + QString::fromLatin1(request.method) + ' ' + QString::fromLatin1(request.path);
        return request.body.isEmpty() ? summary : summary+'\n'+vectorServiceCommandText(request.body);
    }
    if (engine==E::Derby) {
        const auto name=identifier(change.principal.name,p.driver);
        const bool role=change.principal.kind==P::Role;
        if (role && change.action==A::Create) return "CREATE ROLE "+name;
        if (role && change.action==A::Drop) return "DROP ROLE "+name;
        if (change.action==A::Drop) return "CALL SYSCS_UTIL.SYSCS_DROP_USER("+literal(name)+")";
        if (change.action==A::Create || change.action==A::Password) {
            checkName(change.password,1024);
            return QString(change.action==A::Create ? "CALL SYSCS_UTIL.SYSCS_CREATE_USER(" : "CALL SYSCS_UTIL.SYSCS_RESET_PASSWORD(")+
                literal(name)+", "+passwordSql(p.driver,change.password,preview)+")";
        }
        const bool grant=change.action==A::Grant;
        const auto command=QString(grant?"GRANT ":"REVOKE ");
        const auto recipient=QString(grant?" TO ":" FROM ")+name;
        if (change.scope==S::Membership) return command+identifier(change.object,p.driver)+recipient;
        CatalogNode relation;
        relation.schema=change.schema;
        relation.object=change.object;
        relation.kind="table";
        if (relation.schema.isEmpty() || relation.object.isEmpty() || isSystemCatalogNode(p.driver,relation))
            fail("请选择 Derby 用户表或视图。");
        return command+change.privilege+" ON TABLE "+identifier(relation.schema,p.driver)+"."+
            identifier(relation.object,p.driver)+recipient;
    }
    if (engine==E::HsqlDb) {
        const bool role=change.principal.kind==P::Role;
        const auto name=identifier(change.principal.name,p.driver);
        const auto subject=QString(role ? "ROLE " : "USER ")+name;
        if (change.action==A::Drop) return "DROP "+subject+" RESTRICT";
        if (change.action==A::Create && role) return "CREATE "+subject;
        if (change.action==A::Create || change.action==A::Password) {
            checkName(change.password,1024);
            return (change.action==A::Create ? "CREATE "+subject+" PASSWORD " : "ALTER "+subject+" SET PASSWORD ")+
                passwordSql(p.driver,change.password,preview);
        }
        const bool grant=change.action==A::Grant;
        const auto command=QString(grant ? "GRANT " : "REVOKE ");
        const auto recipient=QString(grant ? " TO " : " FROM ")+name+(grant ? "" : " RESTRICT");
        if (change.scope==S::Membership) return command+identifier(change.object,p.driver)+recipient;
        CatalogNode table;
        table.kind="table";
        table.schema=change.schema;
        table.object=change.object;
        if (table.schema.isEmpty() || table.object.isEmpty() || isSystemCatalogNode(p.driver,table))
            fail("请选择 HyperSQL 用户表或视图。");
        return command+change.privilege+" ON TABLE "+identifier(table.schema,p.driver)+"."+
            identifier(table.object,p.driver)+recipient;
    }
    if (engine==E::Dremio) {
        const auto subject=QString(change.principal.kind==P::Role?"ROLE ":"USER ")+identifier(change.principal.name,p.driver);
        if (change.action==A::Create) return "CREATE "+subject;
        if (change.action==A::Drop) return "DROP "+subject;
        if (change.action==A::Password) {
            checkName(change.password,1024);
            return "ALTER "+subject+" SET PASSWORD "+(preview?QString("'••••••'"):dremioString(change.password));
        }
        const bool grant=change.action==A::Grant;
        auto sql=QString(grant?"GRANT ":"REVOKE ");
        if (change.scope==S::Membership) {
            checkName(change.object,128);
            if (change.object.compare(change.principal.name,Qt::CaseInsensitive)==0)
                fail("角色不能加入自身。");
            sql+="ROLE "+identifier(change.object,p.driver);
        } else {
            CatalogNode table;
            table.kind="table";
            table.schema=change.schema;
            table.object=change.object;
            if (table.schema.isEmpty() || table.object.isEmpty() || isSystemCatalogNode(p.driver,table))
                fail("请选择 Dremio 用户表。");
            sql+=change.privilege+" ON TABLE "+dremioObjectName(table);
        }
        return sql+(grant?" TO ":" FROM ")+subject;
    }
    if (engine==E::Trino) {
        const auto catalog=identifier(p.database,p.driver);
        const auto role=identifier(change.principal.name,p.driver);
        const auto in=p.driver==DatabaseKind::PrestoSql ? QString{} : " IN "+catalog;
        if (change.action==A::Create) return "CREATE ROLE "+role+in;
        if (change.action==A::Drop) return "DROP ROLE "+role+in;
        const bool grant=change.action==A::Grant;
        const auto recipient=QString(grant?" TO ROLE ":" FROM ROLE ")+role;
        if (change.scope==S::Membership) {
            const auto parent=identifier(change.object,p.driver);
            return QString(grant?"GRANT ":change.option?"REVOKE ADMIN OPTION FOR ":"REVOKE ")+parent+
                recipient+(grant && change.option?" WITH ADMIN OPTION":"")+in;
        }
        if (QStringList{"information_schema","system"}.contains(change.schema.toLower()))
            fail("请选择用户 Schema。");
        const auto schema=catalog+"."+identifier(change.schema,p.driver);
        const auto on=change.scope==S::Schema ? " ON SCHEMA "+schema :
            " ON TABLE "+schema+"."+identifier(change.object,p.driver);
        return QString(grant?"GRANT ":change.option?"REVOKE GRANT OPTION FOR ":"REVOKE ")+change.privilege+
            on+recipient+(grant && change.option?" WITH GRANT OPTION":"");
    }
    if (engine==E::Redshift) {
        const bool role=change.principal.kind==P::Role;
        const auto name=principalSql(p.driver,change.principal);
        if (change.action==A::Create) return role ? "CREATE ROLE "+name :
            "CREATE USER "+name+" PASSWORD "+passwordSql(p.driver,change.password,preview);
        if (change.action==A::Drop) return role ? "DROP ROLE "+name+" RESTRICT" : "DROP USER "+name;
        if (change.action==A::Password)
            return "ALTER USER "+name+" PASSWORD "+passwordSql(p.driver,change.password,preview);
        const auto grant=change.action==A::Grant;
        const auto action=grant ? "GRANT " : "REVOKE ";
        const auto recipient=QString(grant?" TO ":" FROM ")+(role?"ROLE ":"")+name;
        if (change.scope==S::Membership)
            return action+QString("ROLE ")+identifier(change.object,p.driver)+recipient;
        const auto schema=identifier(change.schema,p.driver);
        return action+change.privilege+(change.scope==S::Schema ? " ON SCHEMA "+schema :
            " ON TABLE "+schema+"."+identifier(change.object,p.driver))+recipient;
    }
    if (engine==E::XuguDb) {
        const auto name=principalSql(p.driver,change.principal);
        const bool role=change.principal.kind==P::Role;
        switch (change.action) {
        case A::Create:
            return role ? "CREATE ROLE "+name :
                "CREATE USER "+name+" IDENTIFIED BY "+passwordSql(p.driver,change.password,preview);
        case A::Drop: return role ? "DROP ROLE "+name : "DROP USER "+name+" RESTRICT";
        case A::Password: return "ALTER USER "+name+" IDENTIFIED BY "+passwordSql(p.driver,change.password,preview);
        case A::Rename: return "ALTER USER "+name+" RENAME TO "+identifier(change.extra,p.driver);
        case A::Enable: return "ALTER USER "+name+" ACCOUNT UNLOCK";
        case A::Disable: return "ALTER USER "+name+" ACCOUNT LOCK";
        case A::Grant:
        case A::Revoke: {
            const auto action=change.action==A::Grant ? "GRANT " : "REVOKE ";
            const auto recipient=(change.action==A::Grant ? " TO " : " FROM ")+name;
            if (change.scope==S::Membership)
                return action+QString("ROLE ")+identifier(change.object,p.driver)+recipient;
            return action+change.privilege+" ON "+identifier(change.schema,p.driver)+"."+
                identifier(change.object,p.driver)+recipient;
        }
        case A::Deny: fail("虚谷授权不支持 DENY。");
        }
    }
    if (engine==E::Oscar) {
        const auto action=change.action;
        const bool role=change.principal.kind==P::Role;
        const auto name=principalSql(p.driver,change.principal);
        if (action==A::Create && role) return "CREATE ROLE "+name;
        if (action==A::Create || action==A::Password)
            return QString(action==A::Create ? "CREATE USER " : "ALTER USER ")+name+
                (action==A::Create ? " PASSWORD " : " WITH PASSWORD ")+passwordSql(p.driver,change.password,preview);
        if (action==A::Drop) return QString(role ? "DROP ROLE " : "DROP USER ")+name+(role ? "" : " RESTRICT");
        const auto recipient=(role ? "ROLE " : "")+name;
        const auto verb=action==A::Grant ? "GRANT " : "REVOKE ";
        const auto target=action==A::Grant ? " TO " : " FROM ";
        if (change.scope==S::Membership)
            return verb+QString("ROLE ")+identifier(change.object,p.driver)+target+"USER "+name;
        return verb+change.privilege+" ON "+identifier(change.schema,p.driver)+"."+
            identifier(change.object,p.driver)+target+recipient;
    }
    if (engine==E::SunDb) {
        const auto action=change.action;
        const auto user=principalSql(p.driver,change.principal);
        if (action==A::Create || action==A::Password)
            return QString(action==A::Create ? "CREATE USER " : "ALTER USER ")+user+
                " IDENTIFIED BY "+passwordSql(p.driver,change.password,preview);
        if (action==A::Drop) return "DROP USER "+user+" RESTRICT";
        if (action==A::Enable || action==A::Disable)
            return "ALTER USER "+user+(action==A::Enable ? " ACCOUNT UNLOCK" : " ACCOUNT LOCK");
        const auto target=change.scope==S::Server ? QString(" ON DATABASE") :
            " ON TABLE "+identifier(change.schema,p.driver)+"."+identifier(change.object,p.driver);
        return QString(action==A::Grant ? "GRANT " : "REVOKE ")+change.privilege+target+
            (action==A::Grant ? " TO " : " FROM ")+user+
            (action==A::Grant && change.option ? " WITH GRANT OPTION" : "");
    }
    if (engine==E::Informix) {
        const auto& principal=change.principal;
        checkName(principal.name,32);
        if (principal.name.compare("public",Qt::CaseInsensitive)==0 || principal.name==p.user)
            fail("请选择其他 Informix 用户或自定义角色。");
        const auto recipient=identifier(principal.name,p.driver);
        const auto role=principal.kind==P::Role;
        if (change.action==A::Create) return role ? "CREATE ROLE "+recipient : "GRANT CONNECT TO "+recipient;
        if (change.action==A::Drop) return role ? "DROP ROLE "+recipient : "REVOKE CONNECT FROM "+recipient;
        const bool grant=change.action==A::Grant;
        const auto suffix=QString(grant ? " TO " : " FROM ")+recipient+
            (change.option ? " WITH GRANT OPTION" : "");
        const auto verb=QString(grant ? "GRANT " : "REVOKE ");
        if (change.scope==S::Membership) {
            if (change.object==principal.name) fail("角色不能加入自身。");
            return verb+identifier(change.object,p.driver)+suffix;
        }
        if (change.scope==S::Database) return verb+change.privilege+suffix;
        return verb+change.privilege+" ON "+identifier(change.schema,p.driver)+"."+
            identifier(change.object,p.driver)+suffix;
    }
    if (engine==E::CnosDb) {
        const auto& principal=change.principal;
        const bool role=principal.kind==P::Role;
        if (principal.name.compare("root",Qt::CaseInsensitive)==0 || (!role && principal.name==p.user) ||
            (role && (principal.name=="owner" || principal.name=="member")))
            fail("请选择 CnosDB 非内置账号或自定义角色");
        const auto target=cnosDbIdentifier(principal.name);
        const auto scope=cnosDbIdentifier(p.cnosTenant.isEmpty()?QString("cnosdb"):p.cnosTenant);
        const auto secret=[&] {
            if (change.password.isEmpty()) fail("请输入 CnosDB 密码");
            return preview?QString("'••••••'"):cnosDbLiteral(change.password);
        };
        switch (change.action) {
        case A::Create:
            return role?"CREATE ROLE "+target+" INHERIT member":"CREATE USER "+target+" WITH PASSWORD = "+secret();
        case A::Drop:
            return role?"DROP ROLE "+target:"DROP USER "+target;
        case A::Password:
            return "ALTER USER "+target+" SET PASSWORD = "+secret();
        case A::Grant: case A::Revoke: {
            const bool grant=change.action==A::Grant;
            if (change.scope==S::Membership) {
                if (!grant) return "ALTER TENANT "+scope+" REMOVE USER "+target;
                const auto verb=principal.status.isEmpty()?" ADD USER ":" SET USER ";
                return "ALTER TENANT "+scope+verb+target+" AS "+cnosDbIdentifier(change.object);
            }
            CatalogNode node;
            node.kind="database";
            node.database=change.schema;
            if (isSystemCatalogNode(p.driver,node)) fail("请选择 CnosDB 用户数据库");
            return QString(grant?"GRANT ":"REVOKE ")+change.privilege+" ON DATABASE "+
                cnosDbIdentifier(change.schema)+(grant?" TO ROLE ":" FROM ROLE ")+target;
        }
        default: fail("当前 CnosDB 账号操作不受支持");
        }
    }
    if (engine==E::IoTDb) {
        const auto& principal=change.principal;
        const bool role=principal.kind==P::Role;
        if (principal.name.compare("root",Qt::CaseInsensitive)==0 ||
            (change.action!=A::Create && principal.name==p.user))
            fail("请选择非内置 IoTDB 用户或角色");
        const auto name=[&](const QString& value) {
            static const QRegularExpression allowed(R"(\A[A-Za-z0-9!@#$%^&*()_+=-]{4,32}\z)");
            if (!allowed.match(value).hasMatch()) fail("请输入有效的 IoTDB 用户或角色名称");
            return p.iotdbTable?quoteIdentifier(value,p.driver):"`"+value+"`";
        };
        const auto target=name(principal.name);
        const auto noun=role?QString("ROLE "):QString("USER ");
        const auto password=[&] {
            if (change.password.size()<4 || change.password.size()>32 || change.password.contains(QChar::Null))
                fail("IoTDB 密码需要 4–32 个字符");
            return preview?QString("'••••••'"):iotdbLiteral(change.password,"TEXT");
        };
        switch (change.action) {
        case A::Create: return "CREATE "+noun+target+(role?QString{}:" "+password());
        case A::Drop: return "DROP "+noun+target;
        case A::Password: return "ALTER USER "+target+" SET PASSWORD "+password();
        case A::Grant: case A::Revoke: {
            const bool grant=change.action==A::Grant;
            const auto verb=QString(grant?"GRANT ":"REVOKE ");
            const auto direction=QString(grant?" TO ":" FROM ");
            if (change.scope==S::Membership) return verb+"ROLE "+name(change.object)+direction+target;
            const auto scope=iotdbNamespaceName(p,change.schema);
            if (p.iotdbTable) {
                const auto object=change.scope==S::Schema?"DATABASE "+scope:
                    scope+"."+quoteIdentifier(change.object,p.driver);
                if (change.scope==S::Relation) checkName(change.object,128,false);
                const auto privilege=change.privilege=="READ_DATA"?"SELECT":"INSERT, DELETE";
                return verb+privilege+" ON "+object+direction+noun+target;
            }
            const auto& privilege=change.privilege;
            const auto object=change.scope==S::Schema?scope:iotdbPath(change.object);
            if (change.scope==S::Relation && !object.startsWith(scope+'.'))
                fail("IoTDB 设备不在授权数据库内");
            return verb+privilege+" ON "+object+".**"+direction+noun+target;
        }
        default: fail("此 IoTDB 账号操作不受支持");
        }
    }
    if (engine==E::Tdengine) {
        const auto& principal=change.principal;
        const bool role=principal.kind==P::Role;
        checkName(principal.name,role?64:24,false);
        if (!role && change.action!=A::Create &&
            (principal.name.compare("root",Qt::CaseInsensitive)==0 || principal.name==p.user))
            fail("请通过另一个管理会话操作非内置 TDengine 用户");
        const auto target=tdengineIdentifier(principal.name);
        const auto noun=role?QString("ROLE "):QString("USER ");
        const auto password=[&] {
            if (change.password.isEmpty() || change.password.contains(QChar(0))) fail("请输入 TDengine 密码");
            return preview?QString("'••••••'"):tdengineLiteral(change.password);
        };
        switch (change.action) {
        case A::Create: return "CREATE " + noun + target + (role?QString{}:" PASS " + password());
        case A::Drop: return "DROP " + noun + target;
        case A::Password: return "ALTER USER " + target + " PASS " + password();
        case A::Enable: case A::Disable:
            return "ALTER USER " + target + (change.action==A::Enable?" ENABLE 1":" ENABLE 0");
        case A::Grant: case A::Revoke: {
            const bool grant=change.action==A::Grant;
            const auto suffix=QString(grant?" TO ":" FROM ") + target;
            const auto verb=QString(grant?"GRANT ":"REVOKE ");
            if (change.scope==S::Membership) return verb+"ROLE "+tdengineIdentifier(change.object)+suffix;
            CatalogNode database;
            database.kind="database";
            database.name=database.database=change.schema;
            if (isSystemCatalogNode(p.driver,database)) fail("请选择 TDengine 用户数据库");
            const auto object=tdengineIdentifier(change.schema) + "." +
                (change.scope==S::Schema?QString("*"):tdengineIdentifier(change.object));
            return verb+change.privilege+" ON "+object+suffix;
        }
        default: fail("此 TDengine 账号操作不受支持");
        }
    }
    if (engine==E::QuestDb) {
        const auto name=change.principal.name;
        checkName(name,128,false);
        const bool group=change.principal.kind==P::Role;
        if (!group && change.action!=A::Create &&
            (name.compare("admin",Qt::CaseInsensitive)==0 || name==p.user))
            fail("请在独立的管理账号下修改非内置用户");
        const auto target=identifier(name,p.driver);
        const auto kind=group ? QString("GROUP ") : QString("USER ");
        const auto password=[&] {
            if (change.password.isEmpty() || change.password.contains(QChar(0)))
                fail("请填写有效的 QuestDB 密码");
            return preview ? QString("'••••••'") : literal(change.password);
        };
        switch (change.action) {
        case A::Create:
            return "CREATE " + kind + target + (group ? QString{} : " WITH PASSWORD " + password());
        case A::Drop: return "DROP " + kind + target;
        case A::Password:
            if (group) fail("QuestDB 用户组没有密码");
            return "ALTER USER " + target + " WITH PASSWORD " + password();
        case A::Grant: case A::Revoke: {
            const bool grant=change.action==A::Grant;
            if (change.scope==S::Membership) {
                if (group) fail("请选择要加入用户组的用户");
                checkName(change.object,128,false);
                const auto membership=identifier(change.object,p.driver);
                return grant ? "ADD USER " + target + " TO " + membership :
                               "REMOVE USER " + target + " FROM " + membership;
            }
            if (!accountPrivileges(engine,change.scope).contains(change.privilege))
                fail("请选择对应范围的 QuestDB 权限");
            QString scope;
            if (change.scope==S::Relation) {
                checkName(change.object,128,false);
                scope=" ON "+identifier(change.object,p.driver);
            }
            return QString(grant?"GRANT ":"REVOKE ")+change.privilege+scope+
                (grant?" TO ":" FROM ")+target+(grant && change.option?" WITH GRANT OPTION":"");
        }
        default: fail("此 QuestDB 账号操作不受支持");
        }
    }
    if (engine==E::Snowflake) return snowflakeChange(p,change,preview);
    if (engine==E::Databricks) return databricksChange(p,change);
    if (engine==E::Hive) return hiveChange(p,change);
    if (engine==E::Impala) return impalaChange(p,change);
    if (engine==E::Databend) {
        const auto name=change.principal.name;
        checkName(name,128,false);
        const bool role=change.principal.kind==P::Role;
        if ((role && (name=="account_admin" || name=="public")) ||
            (!role && change.action!=A::Create && name.compare(p.user,Qt::CaseInsensitive)==0))
            fail("请在另一个管理会话中修改自定义账号。");
        auto target=databendString(name);
        if (!role) {
            const auto host=change.principal.host.isEmpty()?QString("%"):change.principal.host;
            checkName(host,128,false);
            target+="@"+databendString(host);
        }
        const auto keyword=QString(role?"ROLE ":"USER ");
        if (change.action==A::Drop) return "DROP "+keyword+target;
        if (change.action==A::Enable || change.action==A::Disable)
            return "ALTER USER "+target+" WITH DISABLED = "+(change.action==A::Enable?"false":"true");
        if (change.action==A::Create || change.action==A::Password) {
            if (role) return "CREATE ROLE "+target;
            if (change.password.isEmpty()) fail("请输入 Databend 用户密码。");
            return QString(change.action==A::Create?"CREATE USER ":"ALTER USER ")+target+" IDENTIFIED BY "+
                (preview?QString("[密码已隐藏]"):databendString(change.password));
        }
        const bool grant=change.action==A::Grant;
        const auto direction=grant?" TO ":" FROM ";
        if (change.scope==S::Membership) {
            checkName(change.object,128,false);
            if (role && change.object.compare(name,Qt::CaseInsensitive)==0) fail("角色不能加入自身。");
            return QString(grant?"GRANT ROLE ":"REVOKE ROLE ")+databendString(change.object)+direction+
                (role?"ROLE ":"")+target;
        }
        auto object=QString("*.*");
        if (change.scope==S::Schema || change.scope==S::Relation) {
            checkName(change.schema,128,false);
            if (QStringList{"system","information_schema"}.contains(change.schema,Qt::CaseInsensitive))
                fail("请选择用户数据库。");
            object=quoteIdentifier(change.schema,p.driver)+".*";
        }
        if (change.scope==S::Relation) {
            checkName(change.object,128,false);
            object=quoteIdentifier(change.schema,p.driver)+"."+quoteIdentifier(change.object,p.driver);
        }
        return QString(grant?"GRANT ":"REVOKE ")+change.privilege+" ON "+object+direction+"ROLE "+target;
    }
    if (engine==E::Exasol) {
        const auto name=change.principal.name;
        const auto fixed=[&](const QString& principal) {
            return QStringList{"SYS","DBA","PUBLIC"}.contains(principal,Qt::CaseInsensitive) ||
                principal.compare(p.user,Qt::CaseInsensitive)==0;
        };
        if (fixed(name)) fail("请选择其他 Exasol 自定义用户或角色。");
        const bool role=change.principal.kind==P::Role;
        const QString type=role?"ROLE ":"USER ";
        const auto recipient=identifier(name,p.driver);
        switch (change.action) {
        case A::Drop: return "DROP "+type+recipient;
        case A::Rename:
            if (fixed(change.extra)) fail("不能使用 Exasol 内置账号名称。");
            return "RENAME "+type+recipient+" TO "+identifier(change.extra,p.driver);
        case A::Create:
            if (role) return "CREATE ROLE "+recipient;
            [[fallthrough]];
        case A::Password:
            if (change.password.isEmpty()) fail("请输入 Exasol 用户密码。");
            return QString(change.action==A::Create?"CREATE USER ":"ALTER USER ")+recipient+" IDENTIFIED BY "+
                passwordSql(p.driver,change.password,preview);
        default: break;
        }
        if (change.scope==S::Membership) {
            if (name.compare(change.object,Qt::CaseInsensitive)==0) fail("角色不能加入自身。");
            return roleStatement(p,change,recipient);
        }
        const bool grant=change.action==A::Grant;
        QString object;
        if (change.scope!=S::Server) {
            CatalogNode node;
            node.kind="schema";
            node.schema=change.schema;
            if (isSystemCatalogNode(p.driver,node)) fail("请选择 Exasol 用户 Schema。");
            object=" ON "+identifier(change.schema,p.driver);
            if (accountScopeUsesObject(change.scope)) object+="."+identifier(change.object,p.driver);
        }
        if (role && change.privilege=="REFERENCES") fail("Exasol 的 REFERENCES 只能授予用户。");
        return QString(grant?"GRANT ":"REVOKE ")+change.privilege+object+
            (grant?" TO ":" FROM ")+recipient+(grant && change.option?" WITH ADMIN OPTION":"");
    }
    if (engine==E::Teradata) {
        const auto name=change.principal.name;
        const bool role=change.principal.kind==P::Role;
        CatalogNode target;
        target.kind="database";
        target.database=name;
        if (isSystemCatalogNode(p.driver,target) || name.compare("PUBLIC",Qt::CaseInsensitive)==0 ||
            name.compare(p.user,Qt::CaseInsensitive)==0)
            fail("请选择其他 Teradata 自定义用户或角色。");
        const auto recipient=identifier(name,p.driver);
        if (change.action==A::Drop) return QString(role?"DROP ROLE ":"DROP USER ")+recipient;
        if (change.action==A::Create || change.action==A::Password) {
            if (role) return "CREATE ROLE "+recipient;
            if (change.password.isEmpty() || change.password.contains('"'))
                fail("请输入有效的 Teradata 密码，双引号不可用。");
            auto sql=QString(change.action==A::Create?"CREATE USER ":"MODIFY USER ")+recipient+" AS ";
            if (change.action==A::Create) {
                if (change.permanentSpaceMiB<0) fail("持久空间必须为非负值。");
                sql+="PERMANENT = "+QString::number(qint64(change.permanentSpaceMiB)*1048576)+" BYTES, ";
            }
            return sql+"PASSWORD = "+passwordSql(p.driver,change.password,preview);
        }
        if (change.scope==S::Membership) {
            if (name.compare(change.object,Qt::CaseInsensitive)==0) fail("角色不能加入自身。");
            return roleStatement(p,change,recipient);
        }
        if (role && change.option) fail("Teradata 对象转授权只能授予用户。");
        target.database=change.schema;
        if (isSystemCatalogNode(p.driver,target)) fail("请选择 Teradata 用户数据库。");
        auto object=identifier(change.schema,p.driver);
        if (change.scope==S::Relation) object+="."+identifier(change.object,p.driver);
        const bool grant=change.action==A::Grant;
        return QString(grant?"GRANT ":"REVOKE ")+change.privilege+" ON "+object+
            (grant?" TO ":" FROM ")+recipient+(grant && change.option?" WITH GRANT OPTION":"");
    }
    if (engine==E::Vertica) {
        const auto name=change.principal.name;
        const auto reserved=[&](const QString& target) {
            return verticaBuiltInPrincipal(target) || target.compare(p.user,Qt::CaseInsensitive)==0;
        };
        if (reserved(name)) fail("请在另一个管理会话中修改 Vertica 自定义账号。");
        const auto recipient=identifier(name,p.driver);
        const QString kind=change.principal.kind==P::Role ? "ROLE " : "USER ";
        switch (change.action) {
        case A::Drop: return "DROP "+kind+recipient;
        case A::Rename:
            if (reserved(change.extra)) fail("不能使用 Vertica 内置账号名称。");
            return "ALTER "+kind+recipient+" RENAME TO "+identifier(change.extra,p.driver);
        case A::Enable: return "ALTER USER "+recipient+" ACCOUNT UNLOCK";
        case A::Disable: return "ALTER USER "+recipient+" ACCOUNT LOCK";
        case A::Create: case A::Password:
            if (change.principal.kind==P::Role) return "CREATE ROLE "+recipient;
            if (change.password.isEmpty()) fail("请输入 Vertica 用户密码。");
            return QString(change.action==A::Create?"CREATE USER ":"ALTER USER ")+recipient+" IDENTIFIED BY "+
                passwordSql(p.driver,change.password,preview);
        default: break;
        }
        if (change.scope==S::Membership) {
            if (name.compare(change.object,Qt::CaseInsensitive)==0) fail("角色不能加入自身。");
            return roleStatement(p,change,recipient);
        }
        CatalogNode schemaNode;
        schemaNode.kind="schema";
        schemaNode.schema=change.schema;
        if (isSystemCatalogNode(p.driver,schemaNode)) fail("请选择 Vertica 用户 Schema。");
        auto target=identifier(change.schema,p.driver);
        if (change.scope==S::Schema) target="SCHEMA "+target;
        else {
            target+="."+identifier(change.object,p.driver);
            if (change.scope==S::Sequence) target="SEQUENCE "+target;
        }
        const bool grant=change.action==A::Grant;
        return QString(grant?"GRANT ":"REVOKE ")+change.privilege+" ON "+target+
            (grant?" TO ":" FROM ")+recipient+(grant && change.option?" WITH GRANT OPTION":"");
    }
    if (engine==E::Hana) {
        const auto name=change.principal.name;
        checkName(name,128,false);
        const auto upper=name.toUpper();
        if (upper=="SYSTEM" || upper=="SYS" || upper=="PUBLIC" || upper.startsWith("_SYS_") ||
            (change.action!=A::Create && name.compare(p.user,Qt::CaseInsensitive)==0))
            fail("请在另一个管理会话中修改自定义账号。");
        const auto account=quoteIdentifier(name,p.driver);
        const auto kind=QString(change.principal.kind==P::Role?"ROLE ":"USER ");
        if (change.action==A::Drop) return "DROP "+kind+account+(change.principal.kind==P::User?" RESTRICT":"");
        if (change.action==A::Enable || change.action==A::Disable)
            return "ALTER USER "+account+(change.action==A::Enable?" ACTIVATE USER NOW":" DEACTIVATE USER NOW");
        if (change.action==A::Create || change.action==A::Password) {
            if (change.principal.kind==P::Role) return "CREATE ROLE "+account;
            if (change.password.isEmpty()) fail("请输入 SAP HANA 用户密码。");
            return QString(change.action==A::Create?"CREATE USER ":"ALTER USER ")+account+" PASSWORD "+
                (preview?QString("[密码已隐藏]"):quoteIdentifier(change.password,p.driver));
        }
        const bool revoke=change.action==A::Revoke;
        const auto verb=QString(revoke?"REVOKE ":"GRANT ");
        const auto recipient=(revoke?" FROM ":" TO ")+account;
        if (change.scope==S::Membership) {
            checkName(change.object,128,false);
            return verb+quoteIdentifier(change.object,p.driver)+recipient+(change.option?" WITH ADMIN OPTION":"");
        }
        if (change.scope==S::Server)
            return verb+change.privilege+recipient+(change.option?" WITH ADMIN OPTION":"");
        checkName(change.schema,128,false);
        CatalogNode node;
        node.kind="schema";
        node.schema=change.schema;
        if (isSystemCatalogNode(p.driver,node)) fail("请选择 SAP HANA 用户 Schema。");
        const auto schema=quoteIdentifier(change.schema,p.driver);
        if (change.scope==S::Schema)
            return verb+change.privilege+" ON SCHEMA "+schema+recipient+(change.option?" WITH GRANT OPTION":"");
        checkName(change.object,128,false);
        return verb+change.privilege+" ON "+schema+"."+quoteIdentifier(change.object,p.driver)+recipient+
            (change.option?" WITH GRANT OPTION":"");
    }
    if (engine==E::InterSystems) {
        const auto name=change.principal.name;
        const bool role=change.principal.kind==P::Role;
        checkName(name,role?64:128,false);
        if (name.startsWith('%') || name.contains('*') || name.contains('@') || name.contains(',') || name.contains(':') ||
            QStringList{"_system","superuser","admin","unknownuser","cspsystem","_public"}.contains(name.toLower()) ||
            name.compare(p.user,Qt::CaseInsensitive)==0)
            fail("请选择可管理的 InterSystems 用户或角色。");
        const auto subject=quoteIdentifier(name,p.driver);
        if (change.action==A::Drop) return QString(role?"DROP ROLE ":"DROP USER ")+subject;
        if (change.action==A::Create && role) return "CREATE ROLE "+subject;
        if (change.action==A::Create || change.action==A::Password) {
            checkName(change.password,32,false);
            if (change.password.size()<3 || change.password.contains(QChar(39)) || change.password.contains(QChar(10)) ||
                change.password.contains(QChar(13)))
                fail("InterSystems SQL 密码须为 3 至 32 个字符，且不能包含单引号或换行。");
            return QString(change.action==A::Create?"CREATE USER ":"ALTER USER ")+subject+" WITH PASSWORD "+
                (preview ? QString("'[密码已隐藏]'") : literal(change.password));
        }
        const auto revoke=change.action==A::Revoke;
        const auto verb=QString(revoke?"REVOKE ":"GRANT ");
        const auto recipient=(revoke?" FROM ":" TO ")+subject;
        if (change.scope==S::Membership) {
            checkName(change.object,64,false);
            if (change.object==name || change.object.contains(',') || change.object.contains(':'))
                fail("请选择不同的 InterSystems 角色。");
            return verb+quoteIdentifier(change.object,p.driver)+recipient+
                (!revoke && change.option?" WITH ADMIN OPTION":"");
        }
        CatalogNode target;
        target.database=p.database; target.schema=change.schema; target.object=change.object;
        if (isSystemCatalogNode(p.driver,target)) fail("请选择用户 Schema 对象。");
        return verb+change.privilege+" ON "+interSystemsRelationName(target,p.driver)+recipient+
            (!revoke && change.option?" WITH GRANT OPTION":"");
    }
    if (engine==E::Materialize) {
        const auto quote=[&](const QString& value) {
            checkName(value,63,false);
            if (value.toUtf8().size()>63 || value.startsWith("mz_") || value.compare("public",Qt::CaseInsensitive)==0)
                fail("请输入有效的 Materialize 用户标识符。");
            return quoteIdentifier(value,p.driver);
        };
        const auto role=quote(change.principal.name);
        if (change.principal.name==p.user && change.action!=A::Password)
            fail("请选择其他 Materialize 角色。");
        if (change.action==A::Drop) return "DROP ROLE "+role;
        if (change.action==A::Enable || change.action==A::Disable)
            return "ALTER ROLE "+role+(change.action==A::Enable ? " LOGIN" : " NOLOGIN");
        if (change.action==A::Create || change.action==A::Password) {
            if (change.action==A::Create && change.principal.kind==P::Role) return "CREATE ROLE "+role;
            checkName(change.password,1024,false);
            return (change.action==A::Create ? "CREATE ROLE "+role+" LOGIN PASSWORD " : "ALTER ROLE "+role+" PASSWORD ")+
                (preview ? QString("'[密码已隐藏]'") : pgLiteral(change.password));
        }
        const auto revoke=change.action==A::Revoke;
        const auto verb=QString(revoke ? "REVOKE " : "GRANT ");
        const auto to=(revoke ? " FROM " : " TO ")+role;
        if (change.scope==S::Membership) return verb+quote(change.object)+to;
        if (change.scope==S::Database)
            return verb+change.privilege+" ON DATABASE "+quote(p.database)+to;
        CatalogNode node;
        node.schema=change.schema;
        if (isSystemCatalogNode(p.driver,node)) fail("请选择 Materialize 用户 Schema。");
        if (change.scope==S::Schema)
            return verb+change.privilege+" ON SCHEMA "+quote(change.schema)+to;
        node.database=p.database;
        node.object=change.object;
        return verb+change.privilege+" ON TABLE "+materializeQualifiedName(node)+to;
    }
    if (engine==E::RisingWave) {
        const auto quote=[&](const QString& value) {
            checkName(value,63,false);
            if (value.toUtf8().size()>63 || value=="rwadmin") fail("请选择有效的 RisingWave 用户对象名。");
            return quoteIdentifier(value,p.driver);
        };
        const auto user=quote(change.principal.name);
        if ((change.principal.name==p.user || change.principal.name=="root") && change.action!=A::Password)
            fail("请选择其他 RisingWave 用户。");
        if (change.action==A::Drop) return "DROP USER "+user;
        if (change.action==A::Rename) return "ALTER USER "+user+" RENAME TO "+quote(change.extra);
        if (change.action==A::Create || change.action==A::Password) {
            if (change.action==A::Password || !change.password.isEmpty()) {
                checkName(change.password,1024,false);
                return QString(change.action==A::Create ? "CREATE USER " : "ALTER USER ")+user+" PASSWORD "+
                    (preview ? QString("'[密码已隐藏]'") : pgLiteral(change.password));
            }
            return "CREATE USER "+user;
        }
        const auto revoke=change.action==A::Revoke;
        QString target;
        if (change.scope==S::Database) target="DATABASE "+quote(p.database);
        else {
            CatalogNode node;
            node.kind="schema";
            node.schema=change.schema;
            if (isSystemCatalogNode(p.driver,node)) fail("请选择用户 Schema。");
            target=change.scope==S::Schema ? "SCHEMA "+quote(change.schema) :
                "TABLE "+quote(change.schema)+"."+quote(change.object);
        }
        return QString(revoke ? "REVOKE " : "GRANT ")+change.privilege+" ON "+target+
            (revoke ? " FROM " : " TO ")+user+(!revoke && change.option ? " WITH GRANT OPTION" : "");
    }
    if (engine==E::Spanner) {
        CatalogNode target;
        target.object=change.principal.name;
        const auto role=spannerObjectName(p,target);
        if (target.object.compare("public",Qt::CaseInsensitive)==0 ||
            target.object.startsWith("spanner_",Qt::CaseInsensitive) ||
            (p.driver==DatabaseKind::SpannerPostgres && target.object.startsWith("pg_",Qt::CaseInsensitive)))
            fail("请选择用户定义的 Spanner 数据库角色。");
        if (change.action==A::Create) return "CREATE ROLE "+role;
        if (change.action==A::Drop) return "DROP ROLE "+role;
        const bool revoke=change.action==A::Revoke;
        const auto verb=QString(revoke?"REVOKE ":"GRANT ");
        const bool postgres=p.driver==DatabaseKind::SpannerPostgres;
        const auto recipient=(postgres ? (revoke?" FROM ":" TO ") : (revoke?" FROM ROLE ":" TO ROLE "))+role;
        if (change.scope==S::Membership) {
            target.object=change.object;
            if (target.object.compare(change.principal.name,Qt::CaseInsensitive)==0)
                fail("角色不能加入自身。");
            return verb+(postgres ? "" : "ROLE ")+spannerObjectName(p,target)+recipient;
        }
        target.kind="schema";
        target.schema=change.schema;
        if (isSystemCatalogNode(p.driver,target)) fail("请选择 Spanner 用户 Schema。");
        if (change.scope==S::Schema) {
            target.object=change.schema;
            target.schema.clear();
            return verb+"USAGE ON SCHEMA "+(target.object.isEmpty() && !postgres ? "DEFAULT" : spannerObjectName(p,target))+recipient;
        }
        target.object=change.object;
        return verb+change.privilege+(change.scope==S::Sequence?" ON SEQUENCE ":" ON TABLE ")+
            spannerObjectName(p,target)+recipient;
    }
    if (engine==E::Manticore) {
        checkName(change.principal.name,128,false);
        const auto user=manticoreText(change.principal.name);
        if (change.action==A::Drop) return "DROP USER "+user;
        if (change.action==A::Create || change.action==A::Password) {
            if (change.password.isEmpty()) fail("请输入 Manticore 用户密码。");
            const auto password=manticoreText(preview ? "<password>" : change.password);
            return change.action==A::Create ? "CREATE USER "+user+" IDENTIFIED BY "+password :
                "SET PASSWORD "+password+" FOR "+user;
        }
        auto target=QString("*");
        if (change.scope==S::Relation) {
            manticoreName(change.object);
            target=manticoreText(change.object);
        }
        const bool revoke=change.action==A::Revoke;
        return QString(revoke ? "REVOKE " : "GRANT ")+change.privilege+" ON "+target+
            (revoke ? " FROM " : " TO ")+user+(change.action==A::Deny ? " WITH ALLOW 0" : "");
    }
    return engine==E::Redis || engine==E::Mongo ? commandChange(p,change,preview) :
                                                 sqlChange(p,change,preview,mysqlLiteral);
}

bool credentialChange(E engine, const ServerAccountChange &change) {
    return change.action==A::Password || (change.action==A::Create && change.principal.kind==P::User &&
           engine!=E::Informix && (engine!=E::SqlServer || !change.password.isEmpty()));
}

QStringList pgwireRoleTablespaces(const ConnectionProfile& profile,const ServerAccountChange& change) {
    if ((profile.driver!=DatabaseKind::PolarDbPostgres && profile.driver!=DatabaseKind::IvorySql && profile.driver!=DatabaseKind::HighGo && profile.driver!=DatabaseKind::CustomPostgres && !usesGaussWireCatalog(profile.driver) &&
         !usesPostgresCoordinator(profile.driver) && !usesPostgresJdbcBindings(profile.driver)) || change.action!=A::Create || change.principal.kind!=P::User)
        return {};
    if ((!hasGaussDatabaseNode(profile.driver) && !usesGaussWireCatalog(profile.driver) && change.tablespaceQuotaMiB) || !change.defaultIndexTablespace.isEmpty())
        fail("此连接的角色支持默认和临时表空间设置。");
    const auto role=principalSql(profile.driver,change.principal);
    QStringList spaces{change.defaultTablespace,change.temporaryTablespace};
    spaces.removeAll(QString{});
    spaces.removeDuplicates();
    QStringList statements;
    for (const auto& space:spaces) {
        if (space.compare(PostgresCatalogNames(profile.driver).prefix+"global",Qt::CaseInsensitive)==0)
            fail("角色不能使用全局系统表空间作为默认表空间。");
        statements << "GRANT CREATE ON TABLESPACE "+identifier(space,profile.driver)+" TO "+role;
    }
    if (!change.defaultTablespace.isEmpty())
        statements << "ALTER ROLE "+role+" SET default_tablespace TO "+pgLiteral(change.defaultTablespace);
    if (!change.temporaryTablespace.isEmpty())
        statements << "ALTER ROLE "+role+" SET temp_tablespaces TO "+(profile.driver==DatabaseKind::IvorySql ?
            pgLiteral(quoteIdentifier(change.temporaryTablespace,DatabaseKind::PostgreSQL)) :
            identifier(change.temporaryTablespace,profile.driver));
    return statements;
}

} // namespace

QString previewServerAccountChange(const ConnectionProfile &p, const ServerAccountChange &change) {
    const auto command=build(p,change,true);
    const auto storage=pgwireRoleTablespaces(p,change);
    return storage.isEmpty() ? command : (QStringList{"BEGIN",command}+storage+QStringList{"COMMIT"}).join(";\n");
}

AccountTablespaces accountTablespaces(Database& db, const ConnectionProfile& profile, const Cancellation& cancel) {
    if (profile.driver==DatabaseKind::PolarDbPostgres || profile.driver==DatabaseKind::IvorySql ||
        profile.driver==DatabaseKind::HighGo || profile.driver==DatabaseKind::CustomPostgres || usesGaussWireCatalog(profile.driver) ||
        usesPostgresCoordinator(profile.driver) || usesPostgresJdbcBindings(profile.driver)) {
        const PostgresCatalogNames catalog(profile.driver);
        const auto choices=read(db,"SELECT spcname FROM " + catalog.object("tablespace") +
            " WHERE LOWER(spcname)<>'" + catalog.prefix + "global' AND " + catalog.builtin("has_tablespace_privilege") +
            "(oid,'CREATE WITH GRANT OPTION') ORDER BY spcname",cancel);
        const auto names=firstColumn(choices);
        return {names,{},names};
    }
    if (!usesSchemaOnlyJdbc(profile.driver)) return {};
    const bool yashan = profile.driver == DatabaseKind::YashanDb;
    const auto result = loadTablespaces(db, profile, cancel);
    if (result.cancelled || cancel->load()) fail("读取已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated) fail("未能完整读取表空间。");
    AccountTablespaces choices;
    const QStringList excluded = yashan ? QStringList{"SYSTEM","SYSAUX","CACHE"}
                                       : QStringList{"SYSTEM","RLOG","ROLL","TEMP","HMAIN"};
    for (const auto& space : result.nodes) {
        if (space.tableProperties.value("status").toString() != "ONLINE") continue;
        if (space.detail == "PERMANENT" && !excluded.contains(space.object)) choices.data << space.object;
        if (yashan && space.detail == "TEMPORARY") choices.temporary << space.object;
    }
    choices.data.removeDuplicates();
    choices.temporary.removeDuplicates();
    if (!yashan) choices.index = choices.data;
    return choices;
}

void applyServerAccountChange(Database &db, const ConnectionProfile &p, const ServerAccountChange &change,
                              const Cancellation &cancel, QString* issuedCredential) {
    if (p.readOnly || p.http.enabled)
        fail("账号变更需要可写的直连或 SSH 连接。");
    validate(p,change);
    const auto engine=accountEngine(p.driver,change.realm);
    if (engine==E::Ignite3) {
        if (change.principal.name.compare(p.user,Qt::CaseInsensitive)==0)
            fail("请使用其他 Ignite 3 账号执行此变更。");
        ignite3AccountPatch(change,true);
        const auto action=change.action==A::Create ? "create" : change.action==A::Password ? "password" : "drop";
        jsonAccountResult(db,{{"operation","ignite3AccountChange"},{"action",action},
            {"provider",change.principal.host},{"username",change.principal.name}},cancel,
            change.action==A::Drop ? QVector<QVariant>{} : QVector<QVariant>{change.password});
        return;
    }
    if (engine==E::Ignite2) {
        const auto command=build(p,change,false);
        if (cancel->load()) fail("操作已取消。");
        QueryResult result;
        try {
            result=db.executeDefinition(command,{1,8192,4096},cancel);
        } catch (const std::exception&) {
            fail("Ignite 2 账号请求未能确认，请核对服务器状态。");
        }
        if (result.cancelled || result.executionUnknown || cancel->load())
            fail("Ignite 2 账号请求未能确认，请核对服务器状态。");
        if (!result.error.isEmpty())
            fail("Ignite 2 拒绝了账号操作。请核对精确名称、认证配置和当前账号权限。");
        return;
    }
    if (engine==E::Milvus) {
        const auto command = milvusAccountCommand(change);
        if (change.action != A::Create) {
            const auto kind = change.principal.kind == P::User ? "accountListUsers" : "accountListRoles";
            if (!firstColumn(jsonAccountResult(db,{{"operation",kind}},cancel)).contains(change.principal.name))
                fail("目标 Milvus 账号已变更，请刷新列表。");
        }
        if (permissionAction(change.action)) {
            if (change.scope == S::Membership &&
                !firstColumn(jsonAccountResult(db,{{"operation","accountListRoles"}},cancel)).contains(change.object))
                fail("Milvus 角色已变更，请刷新列表。");
            if (change.scope == S::Schema && !serverAccountSchemas(db,p,cancel).contains(change.schema))
                fail("Milvus 数据库已变更，请刷新目录。");
            if (change.scope == S::Relation && !serverAccountObjects(db,p,change.scope,change.schema,cancel).contains(change.object))
                fail("Milvus 集合已变更，请刷新目录。");
        }
        QVector<QVariant> parameters;
        if (change.action == A::Password) parameters << change.currentPassword << change.password;
        else if (change.action == A::Create && change.principal.kind == P::User) parameters << change.password;
        jsonAccountResult(db, command, cancel, parameters);
        return;
    }
    if (engine==E::Weaviate) {
        const auto command=weaviateAccountCommand(change);
        const auto operation=command.value("operation").toString();
        const bool generatesKey=operation=="accountCreateUser" || operation=="accountRotateKey";
        if (generatesKey && !issuedCredential) fail("请从用户与权限工作区接收新生成的 API 密钥。");
        if (change.principal.kind==P::User && change.action!=A::Create) {
            const auto own=jsonAccountResult(db,{{"operation","accountOwnInfo"}},cancel);
            const auto current=own.rows.value(0).value(own.columns.indexOf("username")).toString();
            if (current.isEmpty()) fail("无法核对当前 Weaviate 账号。");
            if (current==change.principal.name) fail("请从其他管理员账号管理当前用户。");
        }
        if (permissionAction(change.action) && change.scope==S::Relation &&
            !serverAccountObjects(db,p,change.scope,{},cancel).contains(change.object))
            fail("Weaviate 集合已变更，请刷新目录。");
        const auto result=jsonAccountResult(db,command,cancel);
        if (generatesKey) *issuedCredential=result.rows.value(0).value(0).toString();
        return;
    }
    if (engine==E::Nacos) {
        const auto command=nacosAccountCommand(p,change);
        const auto operation=command.value("operation").toString();
        const bool secret=operation=="accountCreateUser" || operation=="accountPassword";
        jsonAccountResult(db,command,cancel,secret ? QVector<QVariant>{change.password} : QVector<QVariant>{});
        return;
    }
    if (engine==E::Etcd) {
        const auto command=etcdAccountCommand(p,change);
        const bool legacy=p.driver==DatabaseKind::EtcdV2;
        const auto request=legacy ? etcdV2AccountRequest(p,command) : etcdV3AccountRequest(p,command);
        if (change.action!=A::Create) {
            const auto operation=change.principal.kind==P::Role ? "accountRole" : "accountUser";
            jsonAccountResult(db,{{"operation",operation},{"principal",change.principal.name}},cancel);
        }
        if (permissionAction(change.action) && change.scope==S::Membership)
            jsonAccountResult(db,{{"operation","accountRole"},{"principal",change.object}},cancel);
        if (legacy && change.action==A::Create && change.principal.kind==P::User)
            jsonAccountResult(db,{{"operation","accountRole"},{"principal",change.extra}},cancel);
        QVector<QVariant> parameters;
        if (request.needsPassword) {
            checkName(change.password,1024);
            parameters << change.password;
        }
        jsonAccountResult(db,command,cancel,parameters);
        return;
    }
    const bool secret=credentialChange(engine,change);
    if (p.driver == DatabaseKind::CustomMySql || p.driver == DatabaseKind::PolarDbXStandard || p.driver == DatabaseKind::GreatSql)
        checkMySqlRoleVersion(p,change,db.serverVersion());
    bool mysqlLiteral=false;
    if (engine==E::MySql || engine==E::GBase8a) {
        if (secret) {
            auto mode=firstColumn(read(db,"SELECT @@SESSION.sql_mode",cancel)).value(0).split(',',Qt::SkipEmptyParts);
            mode.removeAll("NO_BACKSLASH_ESCAPES");
            const auto normalized=mode.join(',');
            for (auto c:normalized)
                if (!(c>='A' && c<='Z') && !(c>='0' && c<='9') && c!='_' && c!=',')
                    fail("无法验证会话 SQL 模式。");
            read(db,"SET SESSION sql_mode="+literal(normalized),cancel);
        }
        if (engine==E::MySql && p.driver != DatabaseKind::TdSql && change.scope==S::Schema && permissionAction(change.action)) {
            const auto settings=read(db,"SHOW VARIABLES WHERE Variable_name='partial_revokes'",cancel);
            mysqlLiteral=settings.rows.value(0).value(1).toString().compare("ON",Qt::CaseInsensitive)==0;
        }
    }
    auto scoped=p;
    if (!change.expectedDatabase.isEmpty() ||
        (change.scope==S::Database && permissionAction(change.action) && !p.database.isEmpty())) {
        const auto expected=change.expectedDatabase.isEmpty() ? p.database : change.expectedDatabase;
        const auto actual=activeDatabase(db,p,cancel);
        if (actual!=expected)
            fail("连接打开的数据库与预览范围不一致。请刷新工作台。");
        scoped.database=actual;
    }
    if (engine==E::Derby) {
        const bool userManagement=change.principal.kind==P::User &&
            (change.action==A::Create || change.action==A::Drop || change.action==A::Password);
        if (userManagement) {
            const auto mode=firstColumn(read(db,"VALUES SYSCS_UTIL.SYSCS_GET_DATABASE_PROPERTY('derby.authentication.provider')",cancel)).value(0);
            if (mode.compare("NATIVE::LOCAL",Qt::CaseInsensitive)!=0)
                fail("仅已启用本地 NATIVE 认证的 Derby 数据库允许管理用户。");
            const auto auth=read(db,"SELECT s.AUTHORIZATIONID,CURRENT_USER FROM SYS.SYSSCHEMAS s WHERE s.SCHEMANAME='SYSIBM'",cancel);
            const auto owner=auth.rows.value(0).value(0).toString();
            const auto current=auth.rows.value(0).value(1).toString();
            if (auth.rows.size()!=1 || owner.isEmpty() || owner!=current || owner==change.principal.name)
                fail("请由数据库所有者管理其他 Derby 用户。");
            const auto nativeName=identifier(change.principal.name,p.driver);
            const auto found=read(db,"SELECT USERNAME FROM SYS.SYSUSERS WHERE USERNAME="+literal(change.principal.name),cancel);
            if ((change.action==A::Create)!=found.rows.isEmpty())
                fail("Derby 用户目录已变化，请重新读取。");
            const auto drop=change.action==A::Drop;
            const auto result=db.executeBound(drop?"CALL SYSCS_UTIL.SYSCS_DROP_USER(?)":
                change.action==A::Create?"CALL SYSCS_UTIL.SYSCS_CREATE_USER(?,?)":"CALL SYSCS_UTIL.SYSCS_RESET_PASSWORD(?,?)",
                drop?QVector<QVariant>{nativeName}:QVector<QVariant>{nativeName,change.password},{2,8192,1024},cancel);
            if (result.cancelled || cancel->load()) fail("操作已停止，请核对 Derby 用户目录。");
            if (!result.error.isEmpty()) fail("Derby 拒绝账号变更。请核对数据库权限和密码策略。");
            return;
        }
        if (permissionAction(change.action) && change.scope==S::Membership) {
            const auto roles=firstColumn(read(db,"SELECT ROLEID FROM SYS.SYSROLES WHERE ISDEF='Y'",cancel));
            if (!roles.contains(change.object)) fail("请选择仍存在的 Derby 自定义角色。");
        }
        if (permissionAction(change.action) && change.scope==S::Relation &&
            !serverAccountObjects(db,p,S::Relation,change.schema,cancel).contains(change.object))
            fail("Derby 关系目录已变化，请刷新后再授权。");
    }
    if (engine==E::HsqlDb && change.action!=A::Create) {
        const auto current=readServerAccounts(db,p,cancel,change.realm);
        const auto principal=std::find_if(current.principals.cbegin(),current.principals.cend(),[&](const auto& item) {
            return item.name==change.principal.name && item.kind==change.principal.kind && !item.fixed;
        });
        if (principal==current.principals.cend()) fail("HyperSQL 账号已变化，请刷新列表。");
        if (permissionAction(change.action) && change.scope==S::Membership) {
            const auto role=std::find_if(current.principals.cbegin(),current.principals.cend(),[&](const auto& item) {
                return item.name==change.object && item.kind==P::Role && !item.fixed;
            });
            if (role==current.principals.cend()) fail("请选择可见的 HyperSQL 用户角色。");
        }
        if (permissionAction(change.action) && change.scope==S::Relation &&
            !serverAccountObjects(db,p,S::Relation,change.schema,cancel).contains(change.object))
            fail("HyperSQL 关系目录已变化，请刷新后再授权。");
    }
    if (engine==E::Dremio && change.action!=A::Create) {
        const auto current=readServerAccounts(db,p,cancel,change.realm);
        const auto matching=[&](const auto& item) {
            return item.name==change.principal.name && item.kind==change.principal.kind && !item.fixed;
        };
        const auto principal=std::find_if(current.principals.cbegin(),current.principals.cend(),matching);
        if (principal==current.principals.cend() || !accountActionAvailable(engine,change.action,*principal,p.driver))
            fail("Dremio 主体已变化，请刷新账号列表。");
        if (permissionAction(change.action) && change.scope==S::Relation &&
            !serverAccountObjects(db,p,S::Relation,change.schema,cancel).contains(change.object))
            fail("Dremio 表已变化，请刷新目录。");
    }
    if (engine==E::Trino) {
        if (activeDatabase(db,p,cancel)!=scoped.database)
            fail("实际 Catalog 与预览范围不一致，请重新打开权限工作台。");
        const auto roles=firstColumn(read(db,"SHOW ROLES FROM "+identifier(scoped.database,p.driver),cancel));
        if (change.action!=A::Create && !roles.contains(change.principal.name))
            fail("角色已变化，请刷新目录。");
        if (permissionAction(change.action) && change.scope==S::Membership && !roles.contains(change.object))
            fail("父角色已变化，请刷新目录。");
        if (permissionAction(change.action) && change.scope==S::Relation &&
            !serverAccountObjects(db,scoped,S::Relation,change.schema,cancel).contains(change.object))
            fail("目标表已变化，请刷新目录。");
    }
    if (engine==E::Redshift && change.action!=A::Create) {
        const auto identity=change.principal.kind==P::Role ?
            QString("SELECT role_name FROM svv_roles WHERE role_name=") :
            QString("SELECT usename FROM pg_user WHERE NOT usesuper AND usename<>current_user AND usename=");
        if (read(db,identity+literal(change.principal.name),cancel).rows.size()!=1)
            fail("所选 Redshift 主体已变化，请刷新目录。");
    }
    if (engine==E::XuguDb && change.action!=A::Create) {
        const bool role=change.principal.kind==P::Role;
        const auto directory=role ? "DBA_ROLES" : "DBA_USERS";
        const auto principal=read(db,"SELECT USER_NAME FROM "+QString(directory)+
            " WHERE DB_ID=CURRENT_DB_ID AND IS_SYS=FALSE AND USER_NAME<>CURRENT_USER AND USER_NAME="+
            literal(change.principal.name),cancel);
        if (principal.rows.size()!=1) fail("所选虚谷用户或角色已变化，请刷新目录。");
        if (permissionAction(change.action) && change.scope==S::Relation &&
            !serverAccountObjects(db,p,S::Relation,change.schema,cancel).contains(change.object))
            fail("所选虚谷对象已变化或为系统对象。");
    }
    if (engine==E::Oscar && change.action!=A::Create) {
        const auto target=change.principal.kind==P::Role
            ? "SELECT ROLENAME FROM INFO_SCHEM.V_SYS_ROLE WHERE ROLENAME="
            : "SELECT USERNAME FROM DBA_USERS WHERE USERNAME<>CURRENT_USER AND USERNAME=";
        if (read(db,target+literal(change.principal.name),cancel).rows.size()!=1)
            fail("所选神通用户或角色已变化，请刷新目录。");
        if (permissionAction(change.action) && change.scope==S::Membership &&
            read(db,"SELECT ROLENAME FROM INFO_SCHEM.V_SYS_ROLE WHERE ROLENAME="+literal(change.object),cancel).rows.size()!=1)
            fail("所选神通角色已变化，请刷新目录。");
    }
    if (engine==E::SunDb) {
        const auto current=read(db,"SELECT SESSION_USER FROM DUAL",cancel);
        if (current.rows.size()!=1 || current.rows.front().value(0).toString()==change.principal.name)
            fail("请选择其他 SUNDB 用户。");
        if (change.action!=A::Create) {
            const auto users=read(db,"SELECT USERNAME FROM DICTIONARY_SCHEMA.ALL_USERS WHERE USERNAME="+
                literal(change.principal.name),cancel);
            if (users.rows.size()!=1) fail("SUNDB 用户已变化，请刷新后重试。");
        }
    }
    if (engine==E::Informix) {
        if (informixDatabase(db,cancel).isEmpty()) fail("请选择 Informix 数据库。");
        const auto verify=[&](const QString& name,bool role,bool create) {
            const auto found=db.executeBound("SELECT usertype FROM sysusers WHERE username=?",
                {name},{2,8192,1024},cancel);
            if (found.cancelled || cancel->load()) fail("账号操作已停止。");
            if (!found.error.isEmpty()) fail(found.error);
            if (found.truncated || found.cellTruncated ||
                (create ? !found.rows.isEmpty() : (found.rows.size()!=1 ||
                    (found.rows.front().value(0).toString()=="G")!=role)))
                fail("Informix 用户或角色已变化，请刷新后重试。");
        };
        verify(change.principal.name,change.principal.kind==P::Role,change.action==A::Create);
        if (permissionAction(change.action) && change.scope==S::Membership) verify(change.object,true,false);
    }
    if (engine==E::GBase8a && change.action!=A::Create) {
        requireGbasePrincipal(db,change.principal,cancel);
        if (change.scope==S::Membership && permissionAction(change.action))
            requireGbasePrincipal(db,{change.object,{},P::Role,{},false},cancel);
    }
    if (engine==E::Redis) {
        const auto rows=read(db,"ACL GETUSER "+redisArg(change.principal.name),cancel);
        const bool exists=!rows.rows.value(0).value(1).isNull();
        if ((change.action==A::Create)==exists)
            fail(exists ? "ACL 用户已经存在。" : "ACL 用户已不存在。请刷新列表。");
    }
    if ((usesSchemaOnlyJdbc(p.driver) || p.driver==DatabaseKind::PolarDbPostgres || p.driver==DatabaseKind::IvorySql ||
         p.driver==DatabaseKind::HighGo || p.driver==DatabaseKind::CustomPostgres || usesGaussWireCatalog(p.driver) ||
         usesPostgresCoordinator(p.driver) || usesPostgresJdbcBindings(p.driver)) &&
        change.action == A::Create && change.principal.kind == P::User &&
        (!change.defaultTablespace.isEmpty() || !change.defaultIndexTablespace.isEmpty() || !change.temporaryTablespace.isEmpty())) {
        const auto spaces = accountTablespaces(db, p, cancel);
        const auto available = [](const QString& name, const QStringList& choices) { return name.isEmpty() || choices.contains(name); };
        if (!available(change.defaultTablespace, spaces.data) || !available(change.defaultIndexTablespace, spaces.index) ||
            !available(change.temporaryTablespace, spaces.temporary))
            fail("所选表空间已不可用，请刷新后重新选择。");
    }
    const auto command=build(scoped,change,false,mysqlLiteral);
    const auto storage=pgwireRoleTablespaces(scoped,change);
    bool transaction=false, committing=false;
    try {
        if (!storage.isEmpty()) {
            read(db,"BEGIN",cancel);
            transaction=true;
        }
        read(db,command,cancel);
        if (transaction) {
            for (const auto& sql:storage) read(db,sql,cancel);
            committing=true;
            read(db,"COMMIT",cancel);
        }
    } catch (...) {
        if (transaction) {
            try { read(db,"ROLLBACK",cancellation()); } catch (...) {}
            if (committing) fail("无法确认账号及其表空间设置的提交结果，请刷新目录。");
        }
        if (!secret)
            throw;
        if (cancel->load())
            fail("操作已取消，请刷新确认服务器状态。");
        fail("服务器拒绝账号变更。请核对账号范围、当前权限和服务器密码策略。");
    }
}
} // namespace quesail
