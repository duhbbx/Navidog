#include "server_accounts_internal.hpp"
#include "navidog/catalog.hpp"
#include "navidog/redis_commands.hpp"
#include <QJsonDocument>

namespace navidog {

using E = AccountEngine;
using A = AccountAction;
using S = AccountScope;
using P = PrincipalKind;

AccountEngine accountEngine(DatabaseKind kind, AccountRealm realm) {
    using K = DatabaseKind;
    switch (kind) {
    case K::Ignite3: return realm==AccountRealm::Database ? E::Ignite3 : E::None;
    case K::Ignite2: return realm==AccountRealm::Database ? E::Ignite2 : E::None;
    case K::Iris: case K::Cache: return realm==AccountRealm::Database ? E::InterSystems : E::None;
    case K::Materialize: return realm==AccountRealm::Database ? E::Materialize : E::None;
    case K::RisingWave: return realm==AccountRealm::Database ? E::RisingWave : E::None;
    case K::PostgreSQL: case K::CustomPostgres: case K::PolarDbPostgres: case K::IvorySql: case K::YugabyteDb: case K::TimescaleDb:
    case K::HighGo: case K::Vastbase: case K::GBase8c: case K::Doltgres: case K::OpenTenBase: case K::Cloudberry: case K::Kingbase: case K::UxDb: case K::OpenGauss: case K::GaussDb: case K::MogDb:
        return E::Postgres;
    case K::CockroachDb: case K::KwDb: return E::Cockroach;
    case K::SQLServer: return realm==AccountRealm::Instance ? E::SqlServerInstance : E::SqlServer;
    case K::Oracle: case K::OceanBaseOracle: case K::Dameng: case K::YashanDb: return E::Oracle;
    case K::MySQL: case K::CustomMySql: case K::MariaDB: case K::OceanBase: case K::TiDB:
    case K::PolarDbMySql: case K::PolarDbX: case K::PolarDbXStandard: case K::GreatSql: case K::Dolt: case K::TdSql: case K::GoldenDb: return E::MySql;
    case K::Doris: case K::SelectDb: return E::Doris;
    case K::StarRocks: return E::StarRocks;
    case K::ClickHouse: return E::ClickHouse;
    case K::H2: case K::H2Legacy: return E::H2;
    case K::HsqlDb: return realm==AccountRealm::Database ? E::HsqlDb : E::None;
    case K::Derby: return realm==AccountRealm::Database ? E::Derby : E::None;
    case K::Db2: return E::Db2;
    case K::Firebird: return E::Firebird;
    case K::Dremio: return realm==AccountRealm::Database ? E::Dremio : E::None;
    case K::PrestoSql: case K::Trino: return realm==AccountRealm::Database ? E::Trino : E::None;
    case K::Redshift: return realm==AccountRealm::Database ? E::Redshift : E::None;
    case K::XuguDb: return realm==AccountRealm::Database ? E::XuguDb : E::None;
    case K::Oscar: return realm==AccountRealm::Database ? E::Oscar : E::None;
    case K::SunDb: return realm==AccountRealm::Database ? E::SunDb : E::None;
    case K::Informix: case K::GBase8s: return realm==AccountRealm::Database ? E::Informix : E::None;
    case K::MongoDb: case K::DocumentDb: return E::Mongo;
    case K::Milvus: return realm==AccountRealm::Database ? E::Milvus : E::None;
    case K::Weaviate: return realm==AccountRealm::Database ? E::Weaviate : E::None;
    case K::Nacos: return realm==AccountRealm::Database ? E::Nacos : E::None;
    case K::Etcd: case K::EtcdV2: return realm==AccountRealm::Database ? E::Etcd : E::None;
    case K::Redis: case K::Valkey: return E::Redis;
    case K::Cassandra: case K::ScyllaDb: return E::Cassandra;
    case K::Snowflake: return E::Snowflake;
    case K::DatabricksSql: return E::Databricks;
    case K::Hive: case K::Inceptor: case K::ArgoDb: return E::Hive;
    case K::Impala: return E::Impala;
    case K::ManticoreSearch: return E::Manticore;
    case K::QuestDb: return E::QuestDb;
    case K::Tdengine: return E::Tdengine;
    case K::IoTDb: return E::IoTDb;
    case K::CnosDb: return E::CnosDb;
    case K::Spanner: case K::SpannerPostgres: return E::Spanner;
    case K::SapHana: return E::Hana;
    case K::Vertica: return E::Vertica;
    case K::Teradata: return E::Teradata;
    case K::Exasol: return E::Exasol;
    case K::GBase8a: return E::GBase8a;
    case K::Databend: return E::Databend;
    case K::Nats: case K::Ssh: return E::None;
    case K::SQLite: case K::DuckDb: return E::File;
    default: return E::None;
    }
}

QString accountEngineDescription(E engine) {
    switch (engine) {
    case E::Cockroach:
        return "用户和角色在实例级定义。账号名统一为小写。对象权限使用当前数据库。";
    case E::Postgres:
        return "登录用户和组角色在实例级定义。对象权限显示当前数据库中的直接授权。";
    case E::SqlServer:
        return "管理当前数据库的用户和角色。关联现有登录时，请填写实例登录名。";
    case E::SqlServerInstance:
        return "管理 SQL Server 实例的登录、服务器角色和实例级权限。新建登录使用 SQL Server 身份验证。";
    case E::Oracle:
        return "管理当前服务或容器中的用户和角色。新用户连接数据库需要 CREATE SESSION。";
    case E::Derby: return "在当前 Derby 数据库管理角色和对象授权。用户操作需要已启用的本地 NATIVE 认证。";
    case E::Milvus: return "管理 Milvus 用户、角色和集合权限。账号由当前实例管理，修改密码需要验证原密码。";
    case E::Weaviate: return "管理 Weaviate 数据库用户和角色。创建用户或轮换密钥后，服务器仅返回一次新密钥。";
    case E::Nacos: return "管理默认鉴权插件的本地用户、角色和资源权限。新角色需要至少绑定一个用户。";
    case E::Ignite3: return "通过集群管理端点浏览 Basic 认证账号，支持新建用户、修改密码和删除用户。";
    case E::Ignite2: return "浏览当前节点活跃客户端的账号，也可按准确名称管理已知用户。需要启用 Ignite 认证。";
    case E::InterSystems: return "管理实例用户、角色与成员关系，以及当前命名空间的表和例程权限。";
    case E::Materialize: return "管理 Materialize SQL 角色、成员关系及数据库、Schema 和表授权。登录角色需要自托管服务。";
    case E::RisingWave: return "管理 RisingWave 用户、登录密码及数据库、Schema 和表的直接权限。";
    case E::Etcd: return "管理 etcd 用户、角色，以及单个键或键前缀的读写权限。";
    case E::HsqlDb: return "管理 HyperSQL 当前数据库的用户、角色、成员和表权限。";
    case E::Dremio: return "管理 Dremio Enterprise 用户、角色和表授权。外部账号的登录密码由身份提供方管理。";
    case E::Trino: return "管理当前 Catalog 的角色和表授权。用户身份由外部认证服务管理。";
    case E::Redshift: return "管理 Redshift 集群用户、角色及当前数据库的直接授权。";
    case E::XuguDb: return "管理当前虚谷数据库的用户、角色、角色成员和对象授权。";
    case E::Oscar:
        return "管理神通用户、角色、成员与表授权。";
    case E::SunDb:
        return "管理 SUNDB 用户、登录状态及数据库和表权限。新用户需单独获得 CREATE SESSION。";
    case E::Informix:
        return "在当前数据库授予现有认证用户访问权限，管理数据库角色、成员与表授权。用户密码由外部认证系统管理。";
    case E::Firebird:
        return "用户由 Firebird 安全数据库管理。密码和启用状态按认证插件修改。角色及对象权限作用于当前数据库。";
    case E::Db2:
        return "Db2 用户由操作系统或目录服务管理。这里管理数据库角色及其授权。";
    case E::Cassandra:
        return "CQL 使用角色管理登录和继承权限。表单支持配置登录、密码、所属角色及键空间和表权限。";
    case E::Impala:
        return "通过 Ranger 管理 Impala 角色、用户和角色的授权，以及外部组的角色成员资格。";
    case E::Databend: return "管理当前 Databend 租户的 SQL 用户、角色及对象授权。";
    case E::Exasol: return "管理 Exasol 用户、角色、成员关系、系统权限和对象授权。新建账号可单独授予 CREATE SESSION。";
    case E::GBase8a: return "管理 GBase 8a 用户、用户组、所含成员及直接数据库和表权限。";
    case E::QuestDb: return "通过 QuestDB Enterprise 管理用户、用户组和表权限。";
    case E::CnosDb: return "管理 CnosDB 用户、当前租户的成员和数据库授权。";
    case E::IoTDb: return "管理 IoTDB 用户、角色和数据权限。";
    case E::Tdengine: return "管理 TDengine 用户和对象授权。角色及成员关系需要 Enterprise。";
    case E::Teradata: return "管理 Teradata 用户、角色、成员关系及数据库和表授权。";
    case E::Vertica: return "管理当前 Vertica 数据库的用户、角色、成员关系及对象授权。";
    case E::Hana:
        return "管理 SAP HANA 用户、数据库角色及对象授权。";
    case E::Spanner:
        return "管理当前 Spanner 数据库内的角色、成员关系及对象权限。云账号由 IAM 管理。";
    case E::Manticore:
        return "在启用认证的 Manticore 服务上管理用户及服务器和搜索表权限。";
    case E::Hive:
        return "管理 Hive 角色、成员及表授权。用户身份由 HiveServer2 的认证系统管理。";
    case E::Databricks:
        return "管理 Unity Catalog 授权和工作区本地组。账号身份由 Databricks 账号或身份提供方管理。";
    case E::Snowflake:
        return "用户和账号角色在实例级管理。数据库、Schema 和表权限授予账号角色。";
    case E::Mongo:
        return "当前数据库定义用户和角色。用户通过所属角色获得权限，自定义角色可直接授权。";
    case E::Redis:
        return "Redis 使用服务器级 ACL。规则在当前实例生效，重启后的持久化由服务器配置决定。";
    case E::None:
        return "当前连接没有可用的用户和权限适配器。";
    case E::File:
        return "此文件数据库没有服务端用户、角色或 GRANT。请通过文件和目录的访问权限控制读写。";
    default:
        return "选择用户或角色，查看直接授权并预览要提交的变更。";
    }
}

QString principalLabel(const ServerPrincipal &principal) {
    return principal.host.isEmpty() ? principal.name
                                    : principal.name + "@" + principal.host;
}

QString accountScopeLabel(E engine, S scope) {
    switch (scope) {
    case S::Membership: return engine==E::Impala ? "外部组成员资格" : "所属角色";
    case S::Server: return engine == E::Cassandra ? "全部键空间" : engine == E::Oracle ? "系统权限" : engine == E::SqlServerInstance ? "实例权限" : "全局";
    case S::Database: return engine==E::Databricks ? "Catalog" : "数据库";
    case S::Schema: return engine==E::Teradata || engine==E::GBase8a || engine==E::Tdengine || engine==E::IoTDb || engine==E::CnosDb || engine==E::Milvus ? "数据库" : engine == E::Cassandra ? "键空间" : engine == E::Doris || engine == E::StarRocks ? "数据库" : "架构";
    case S::Relation: return engine == E::Mongo || engine == E::Milvus || engine == E::Weaviate ? "集合" : engine==E::Spanner ? "表" : "表 / 视图";
    case S::Sequence: return "序列";
    case S::Routine: return engine == E::Firebird ? "存储过程" : "例程";
    case S::Function: return "函数";
    case S::Package: return "程序包";
    case S::RedisCommand: return "命令 / 命令类别";
    case S::RedisKeys: return "键模式";
    case S::RedisChannels: return "频道模式";
    case S::EtcdKey: return "单个键";
    case S::EtcdPrefix: return "键前缀";
    case S::NacosResource: return "Nacos 资源";
    }
    return {};
}

bool accountActionAvailable(E engine, A action, const ServerPrincipal &principal, DatabaseKind driver) {
    if (driver == DatabaseKind::GoldenDb && principal.kind == P::Role) return false;
    if (driver == DatabaseKind::TdSql && (principal.kind == P::Role || action == A::Rename ||
        action == A::Enable || action == A::Disable))
        return false;
    if (driver == DatabaseKind::Dolt && (action == A::Rename || action == A::Password ||
        action == A::Enable || action == A::Disable))
        return false;
    if (engine == E::None || engine == E::File)
        return false;
    if (engine==E::Ignite3) return principal.kind==P::User && !principal.fixed &&
        (action==A::Create || action==A::Drop || action==A::Password);
    if (engine==E::Ignite2) return principal.kind==P::User &&
        (action==A::Create || action==A::Password || (action==A::Drop && principal.name!="ignite"));
    if (engine==E::InterSystems) return !principal.fixed &&
        (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke ||
         (principal.kind==P::User && action==A::Password));
    if (engine==E::Materialize) return !principal.fixed &&
        (action==A::Drop || action==A::Grant || action==A::Revoke || action==A::Create ||
         (principal.kind==P::User && (action==A::Password || action==A::Enable || action==A::Disable)));
    if (engine==E::RisingWave) return principal.kind==P::User && !principal.fixed &&
        (action==A::Create || action==A::Drop || action==A::Rename || action==A::Password || action==A::Grant || action==A::Revoke);
    if (engine==E::Milvus)
        return (principal.kind==P::User && action==A::Password) || (!principal.fixed &&
            (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke));
    if (engine==E::Weaviate)
        return !principal.fixed && (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke ||
            (principal.kind==P::User && (action==A::Password || action==A::Enable || action==A::Disable)));
    if (engine==E::Nacos)
        return (principal.kind==P::User && action==A::Password) || (!principal.fixed &&
            (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke));
    if (engine==E::Etcd)
        return (principal.kind==P::User && action==A::Password) || (!principal.fixed &&
            (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke));
    if (engine==E::Dremio) return !principal.fixed &&
        (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke ||
         (action==A::Password && principal.kind==P::User && principal.status=="LOCAL"));
    if (engine==E::Trino) return !principal.fixed && principal.kind==P::Role &&
        (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke);
    if (engine==E::Redshift) return !principal.fixed &&
        (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke ||
         (principal.kind==P::User && action==A::Password));
    if (engine==E::XuguDb) return !principal.fixed &&
        (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke ||
         (principal.kind==P::User && (action==A::Password || action==A::Rename ||
             action==A::Enable || action==A::Disable)));
    if (engine==E::Oscar) return !principal.fixed &&
        (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke ||
            (principal.kind==P::User && action==A::Password));
    if (engine==E::SunDb) return !principal.fixed && principal.kind==P::User &&
        action!=A::Rename && action!=A::Deny;
    if (engine==E::Informix)
        return !principal.fixed && (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke);
    if (engine==E::CnosDb)
        return !principal.fixed && (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke ||
            (principal.kind==P::User && action==A::Password));
    if (engine==E::IoTDb)
        return !principal.fixed && (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke ||
            (principal.kind==P::User && action==A::Password));
    if (engine==E::Tdengine)
        return !principal.fixed && (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke ||
            (principal.kind==P::User && (action==A::Password || action==A::Enable || action==A::Disable)));
    if (engine==E::QuestDb)
        return action==A::Create || (!principal.fixed && (action==A::Drop || action==A::Grant ||
            action==A::Revoke || (principal.kind==P::User && action==A::Password)));
    if (engine==E::GBase8a)
        return !principal.fixed && (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke ||
            (principal.kind==P::User && (action==A::Rename || action==A::Password || action==A::Enable || action==A::Disable)));
    if (engine==E::Exasol || engine==E::Teradata)
        return !principal.fixed && (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke ||
            (engine==E::Exasol && action==A::Rename) || (principal.kind==P::User && action==A::Password));
    if (engine==E::Vertica)
        return !principal.fixed && (action==A::Create || action==A::Drop || action==A::Rename ||
            action==A::Grant || action==A::Revoke ||
            (principal.kind==P::User && (action==A::Password || action==A::Enable || action==A::Disable)));
    if (engine==E::Hana || engine==E::Databend)
        return !principal.fixed && (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke ||
            (principal.kind==P::User && (action==A::Password || action==A::Enable || action==A::Disable)));
    if (engine==E::Spanner)
        return !principal.fixed && principal.kind==P::Role &&
            (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke);
    if (engine==E::Manticore)
        return !principal.fixed && principal.kind==P::User && (action==A::Create || action==A::Drop ||
            action==A::Password || action==A::Grant || action==A::Revoke || action==A::Deny);
    if (engine==E::Databricks || engine==E::Hive || engine==E::Impala)
        return !principal.fixed && (action==A::Grant || action==A::Revoke ||
            (principal.kind==P::Role && (action==A::Create || action==A::Drop)));
    if (action == A::Grant || action == A::Revoke || action == A::Deny)
        return !principal.fixed && (action != A::Deny || engine == E::SqlServer || engine == E::SqlServerInstance);
    if (principal.fixed)
        return false;
    const bool user = principal.kind == P::User;
    switch (action) {
    case A::Create: return !(user && engine == E::Db2) && !(!user && engine == E::Redis);
    case A::Drop: return !(user && engine == E::Db2);
    case A::Rename:
        return engine == E::Postgres || engine == E::SqlServer || engine == E::SqlServerInstance ||
               engine == E::ClickHouse || engine==E::Snowflake || (user && (engine == E::H2 || engine == E::MySql));
    case A::Password:
        return (user || engine == E::Cassandra) && engine != E::Db2 &&
               (engine != E::SqlServer || principal.status == "DATABASE") &&
               (engine != E::SqlServerInstance || principal.status.startsWith("SQL_LOGIN"));
    case A::Enable: case A::Disable:
        return (engine == E::Postgres || engine == E::Cockroach || engine == E::Cassandra) ||
               (user && (engine == E::Oracle || engine == E::Redis || engine == E::SqlServerInstance || engine==E::Snowflake ||
                         (engine == E::Firebird && principal.host.compare("Legacy_UserManager", Qt::CaseInsensitive) != 0)));
    default: return false;
    }
}

QVector<S> accountScopes(E engine, P kind) {
    switch (engine) {
    case E::Ignite3: case E::Ignite2: return {};
    case E::Postgres: return {S::Membership, S::Database, S::Schema, S::Relation, S::Sequence};
    case E::Cockroach: return {S::Membership, S::Database, S::Schema, S::Relation, S::Sequence};
    case E::SqlServer: return {S::Membership, S::Database, S::Schema, S::Relation, S::Routine};
    case E::SqlServerInstance: return {S::Membership,S::Server};
    case E::Oracle: return {S::Membership, S::Server, S::Relation, S::Sequence, S::Routine};
    case E::Dremio: return {S::Membership,S::Relation};
    case E::Milvus: return kind==P::User ? QVector<S>{S::Membership} : QVector<S>{S::Relation,S::Schema,S::Server};
    case E::Weaviate: return kind==P::User ? QVector<S>{S::Membership} : QVector<S>{S::Relation};
    case E::Nacos: return kind==P::User ? QVector<S>{S::Membership} : QVector<S>{S::NacosResource};
    case E::Etcd: return kind==P::User ? QVector<S>{S::Membership} : QVector<S>{S::EtcdKey,S::EtcdPrefix};
    case E::Trino: case E::Redshift: return {S::Membership,S::Schema,S::Relation};
    case E::XuguDb: return {S::Membership,S::Relation};
    case E::Oscar: return kind==P::User ? QVector<S>{S::Membership,S::Relation} : QVector<S>{S::Relation};
    case E::SunDb: return kind==P::User ? QVector<S>{S::Server,S::Relation} : QVector<S>{};
    case E::MySql: return {S::Membership, S::Server, S::Schema, S::Relation};
    case E::CnosDb: return kind==P::User ? QVector<S>{S::Membership}:QVector<S>{S::Schema};
    case E::IoTDb: return kind==P::User ? QVector<S>{S::Membership,S::Schema,S::Relation} : QVector<S>{S::Schema,S::Relation};
    case E::Tdengine: return {S::Membership,S::Schema,S::Relation};
    case E::QuestDb: return kind==P::User ? QVector<S>{S::Membership,S::Server,S::Relation} :
        QVector<S>{S::Server,S::Relation};
    case E::GBase8a: return kind==P::User ? QVector<S>{S::Membership,S::Server,S::Schema,S::Relation} :
        QVector<S>{S::Server,S::Schema,S::Relation};
    case E::Doris:
        return kind == P::User ? QVector<S>{S::Membership, S::Schema, S::Relation} : QVector<S>{S::Schema,S::Relation};
    case E::StarRocks: return {S::Membership, S::Schema, S::Relation};
    case E::ClickHouse: return {S::Membership, S::Server, S::Schema, S::Relation};
    case E::H2: return {S::Membership, S::Schema, S::Relation};
    case E::HsqlDb: case E::Derby: return {S::Membership,S::Relation};
    case E::Db2: return {S::Membership, S::Database, S::Schema, S::Relation};
    case E::Informix: return kind==P::User ? QVector<S>{S::Membership,S::Database,S::Relation} :
        QVector<S>{S::Membership,S::Relation};
    case E::Cassandra: return {S::Membership, S::Server, S::Schema, S::Relation};
    case E::Firebird:
        return kind == P::Role ? QVector<S>{S::Relation, S::Sequence, S::Routine, S::Function, S::Package}
                               : QVector<S>{S::Membership, S::Relation, S::Sequence, S::Routine, S::Function, S::Package};
    case E::Mongo:
        return kind == P::Role ? QVector<S>{S::Membership, S::Database, S::Relation}
                               : QVector<S>{S::Membership};
    case E::Databricks: return {S::Membership,S::Database,S::Schema,S::Relation};
    case E::Hive: return {S::Membership,S::Relation};
    case E::Databend: return kind==P::Role ? QVector<S>{S::Membership,S::Server,S::Schema,S::Relation} : QVector<S>{S::Membership};
    case E::Teradata: return {S::Membership,S::Schema,S::Relation};
    case E::Exasol: return {S::Membership,S::Server,S::Schema,S::Relation,S::Routine};
    case E::Vertica: return {S::Membership,S::Schema,S::Relation,S::Sequence};
    case E::Hana: return {S::Membership,S::Server,S::Schema,S::Relation,S::Sequence,S::Routine};
    case E::Spanner: return kind==P::Role ? QVector<S>{S::Membership,S::Schema,S::Relation,S::Sequence} : QVector<S>{};
    case E::InterSystems: return {S::Membership,S::Relation,S::Routine};
    case E::Materialize: return {S::Membership,S::Database,S::Schema,S::Relation};
    case E::RisingWave: return kind==P::User ? QVector<S>{S::Database,S::Schema,S::Relation} : QVector<S>{};
    case E::Manticore: return kind==P::User ? QVector<S>{S::Server,S::Relation} : QVector<S>{};
    case E::Impala:
        return kind==P::Role ? QVector<S>{S::Membership,S::Server,S::Database,S::Relation} :
            QVector<S>{S::Server,S::Database,S::Relation};
    case E::Snowflake:
        return kind==P::Role ? QVector<S>{S::Membership,S::Database,S::Schema,S::Relation,S::Sequence}
                             : QVector<S>{S::Membership};
    case E::Redis: return {S::RedisCommand, S::RedisKeys, S::RedisChannels};
    default: return {};
    }
}

QStringList accountPrivileges(E engine, S scope) {
    if (engine==E::InterSystems) {
        if (scope==S::Relation) return {"SELECT","INSERT","UPDATE","DELETE","REFERENCES","%ALTER"};
        return scope==S::Routine?QStringList{"EXECUTE"}:QStringList{};
    }
    if (engine==E::Materialize) {
        if (scope==S::Database || scope==S::Schema) return {"USAGE","CREATE"};
        if (scope==S::Relation) return {"SELECT","INSERT","UPDATE","DELETE"};
        return {};
    }
    if (engine==E::RisingWave) {
        if (scope==S::Database) return {"CONNECT","CREATE"};
        if (scope==S::Schema) return {"USAGE","CREATE"};
        if (scope==S::Relation) return {"SELECT","INSERT","UPDATE","DELETE"};
        return {};
    }
    if (engine==E::Nacos) return scope==S::NacosResource ? QStringList{"r","w","rw"} : QStringList{};
    if (engine==E::Etcd) return scope==S::Membership ? QStringList{} : QStringList{"READ","WRITE","READWRITE"};
    if (engine==E::Weaviate && scope==S::Relation)
        return {"read_data","create_data","update_data","delete_data","read_collections","update_collections",
            "delete_collections","read_tenants","create_tenants","update_tenants","delete_tenants"};
    if (engine==E::Milvus) {
        if (scope==S::Relation) return {"Query","Search","Insert","Upsert","Delete","DescribeCollection","Load","Release",
            "GetStatistics","IndexDetail","CreateIndex","DropIndex","ShowPartitions","CreatePartition","DropPartition"};
        if (scope==S::Schema) return {"ShowCollections","DescribeDatabase","AlterDatabase","CreateCollection","DropCollection"};
        if (scope==S::Server) return {"ListDatabases","CreateDatabase","DropDatabase","SelectOwnership","ManageOwnership",
            "CreateOwnership","DropOwnership","SelectUser","UpdateUser"};
        return {};
    }
    if (engine==E::Dremio && scope==S::Relation) return {"SELECT","INSERT","UPDATE","DELETE","ALTER","TRUNCATE","DROP"};
    if (engine==E::Derby && scope==S::Relation) return {"SELECT","INSERT","UPDATE","DELETE","REFERENCES","TRIGGER"};
    if (engine==E::Trino && (scope==S::Schema || scope==S::Relation))
        return {"SELECT","INSERT","UPDATE","DELETE"};
    if (scope == S::Membership)
        return {};
    if (engine==E::Informix) {
        if (scope==S::Database) return {"CONNECT","RESOURCE","DBA"};
        if (scope==S::Relation) return {"SELECT","INSERT","UPDATE","DELETE","INDEX","ALTER","REFERENCES"};
        return {};
    }
    if (engine==E::CnosDb && scope==S::Schema) return {"READ","WRITE","ALL"};
    if (engine==E::IoTDb && (scope==S::Schema || scope==S::Relation)) return {"READ_DATA","WRITE_DATA"};
    if (engine==E::Tdengine) {
        if (scope==S::Schema) return {"READ","WRITE","ALL"};
        if (scope==S::Relation) return {"READ","WRITE","ALTER","ALL"};
        return {};
    }
    if (engine==E::QuestDb) {
        if (scope==S::Server) return {"PGWIRE","HTTP","LIST USERS","USER DETAILS","CREATE TABLE","CREATE VIEW","CREATE MATERIALIZED VIEW"};
        if (scope==S::Relation) return {"SELECT","INSERT","UPDATE","TRUNCATE TABLE","DROP TABLE","ADD COLUMN","DROP COLUMN","VACUUM TABLE"};
        return {};
    }
    if (engine==E::GBase8a) {
        if (scope==S::Server) return {"SELECT","INSERT","UPDATE","DELETE","CREATE USER","PROCESS","EVENT"};
        if (scope==S::Schema) return {"SELECT","INSERT","UPDATE","DELETE","CREATE","ALTER","DROP","CREATE VIEW","SHOW VIEW","EVENT"};
        return {"SELECT","INSERT","UPDATE","DELETE","ALTER","INDEX","DROP","SHOW VIEW"};
    }
    if (engine==E::Hive) return {"SELECT","INSERT","UPDATE","DELETE","ALL"};
    if (engine==E::Databend) {
        if (scope==S::Server) return {"CREATE USER","CREATE ROLE","CREATE DATABASE","SELECT"};
        if (scope==S::Schema) return {"SELECT","INSERT","CREATE","ALTER","DROP"};
        return {"SELECT","INSERT"};
    }
    if (engine==E::Exasol) {
        if (scope==S::Server) return {"CREATE SESSION","CREATE SCHEMA","USE ANY SCHEMA","CREATE TABLE","CREATE VIEW","CREATE FUNCTION"};
        if (scope==S::Schema) return {"USAGE","SELECT","INSERT","UPDATE","DELETE","ALTER","EXECUTE"};
        if (scope==S::Routine) return {"EXECUTE"};
        return {"SELECT","INSERT","UPDATE","DELETE","ALTER","REFERENCES"};
    }
    if (engine==E::Teradata) {
        if (scope==S::Schema) return {"SELECT","INSERT","UPDATE","DELETE","REFERENCES","CREATE TABLE","DROP TABLE","CREATE VIEW","DROP VIEW","EXECUTE PROCEDURE","EXECUTE FUNCTION"};
        return {"SELECT","INSERT","UPDATE","DELETE","REFERENCES"};
    }
    if (engine==E::Vertica) {
        if (scope==S::Schema) return {"USAGE","CREATE"};
        if (scope==S::Sequence) return {"SELECT","ALTER","DROP"};
        return {"SELECT","INSERT","UPDATE","DELETE","REFERENCES","ALTER","DROP","TRUNCATE"};
    }
    if (engine==E::Hana) {
        if (scope==S::Server) return {"CATALOG READ","CREATE SCHEMA","USER ADMIN","ROLE ADMIN"};
        if (scope==S::Schema) return {"SELECT","INSERT","UPDATE","DELETE","CREATE ANY","ALTER","DROP","EXECUTE"};
        if (scope==S::Routine) return {"EXECUTE"};
        if (scope==S::Sequence) return {"SELECT","ALTER","DROP"};
        return {"SELECT","INSERT","UPDATE","DELETE","REFERENCES","ALTER","DROP"};
    }
    if (engine==E::Spanner) {
        if (scope==S::Schema) return {"USAGE"};
        if (scope==S::Sequence) return {"SELECT","UPDATE"};
        return {"SELECT","INSERT","UPDATE","DELETE"};
    }
    if (engine==E::Manticore) return scope==S::Server ? QStringList{"read","write","schema","admin","backup","replication"} :
        scope==S::Relation ? QStringList{"read","write","schema"} : QStringList{};
    if (engine==E::Impala) return scope==S::Relation ? QStringList{"SELECT","INSERT","REFRESH","ALTER","DROP","ALL"} :
        QStringList{"SELECT","INSERT","REFRESH","CREATE","ALTER","DROP","ALL"};
    if (engine==E::Databricks) {
        if (scope==S::Database) return {"USE CATALOG","CREATE SCHEMA","BROWSE","MANAGE"};
        if (scope==S::Schema) return {"USE SCHEMA","CREATE TABLE","CREATE FUNCTION","MANAGE"};
        return {"SELECT","MODIFY","REFERENCES","MANAGE"};
    }
    if (engine==E::Snowflake) {
        if (scope==S::Database) return {"USAGE","CREATE SCHEMA","MONITOR"};
        if (scope==S::Schema) return {"USAGE","CREATE TABLE","CREATE VIEW","CREATE SEQUENCE","MONITOR"};
        if (scope==S::Sequence) return {"USAGE"};
        return {"SELECT","INSERT","UPDATE","DELETE","TRUNCATE","REFERENCES"};
    }
    if (engine == E::Mongo)
        return {"find", "insert", "update", "remove", "createIndex", "dropIndex",
                "listIndexes", "listCollections"};
    if (engine == E::Redis)
        return {};
    if (engine == E::Cassandra) {
        QStringList permissions{"SELECT", "MODIFY", "ALTER", "DROP", "AUTHORIZE"};
        if (scope != S::Relation)
            permissions << "CREATE";
        return permissions;
    }
    if (engine == E::SqlServerInstance && scope == S::Server)
        return {"CONNECT SQL","VIEW ANY DATABASE","VIEW SERVER STATE","VIEW ANY DEFINITION",
                "ALTER ANY LOGIN","ALTER ANY SERVER ROLE","CREATE ANY DATABASE","CONTROL SERVER"};
    if (engine==E::Redshift) {
        if (scope==S::Schema) return {"USAGE","CREATE"};
        if (scope==S::Relation) return {"SELECT","INSERT","UPDATE","DELETE","REFERENCES"};
        return {};
    }
    if (engine==E::Oscar || engine==E::XuguDb) return scope==S::Membership ? QStringList{} :
        QStringList{"SELECT","INSERT","UPDATE","DELETE","REFERENCES"};
    if (engine==E::SunDb) return scope==S::Server ?
        QStringList{"CREATE SESSION","CREATE SCHEMA","CREATE USER","ALTER USER","DROP USER"} :
        QStringList{"SELECT","INSERT","UPDATE","DELETE","REFERENCES","ALTER","INDEX","LOCK"};
    if (engine == E::Oracle && scope == S::Server)
        return {"CREATE SESSION", "CREATE TABLE", "CREATE VIEW", "CREATE SEQUENCE",
                "CREATE PROCEDURE", "CREATE TRIGGER", "CREATE SYNONYM"};
    if (scope == S::Routine || (engine==E::Firebird && (scope==S::Function || scope==S::Package)))
        return {"EXECUTE"};
    if (scope == S::Sequence && engine == E::Firebird)
        return {"USAGE"};
    if (scope == S::Sequence)
        return engine == E::Oracle ? QStringList{"SELECT", "ALTER"} :
               QStringList{"USAGE", "SELECT", "UPDATE"};
    if (scope == S::Database) {
        if (engine == E::SqlServer)
            return {"CONNECT", "CREATE TABLE", "CREATE VIEW", "CREATE PROCEDURE",
                    "SELECT", "INSERT", "UPDATE", "DELETE", "EXECUTE", "VIEW DEFINITION"};
        if (engine == E::Db2)
            return {"CONNECT", "CREATETAB", "BINDADD", "IMPLICIT_SCHEMA"};
        return {"CONNECT", "CREATE", "TEMPORARY"};
    }
    if (scope == S::Schema) {
        if (engine == E::SqlServer)
            return {"SELECT", "INSERT", "UPDATE", "DELETE", "EXECUTE", "ALTER", "REFERENCES", "VIEW DEFINITION"};
        if (engine == E::Db2)
            return {"CREATEIN", "ALTERIN", "DROPIN"};
        if (engine == E::Postgres || engine == E::Cockroach)
            return {"USAGE", "CREATE"};
    }
    if (engine == E::Doris)
        return {"SELECT_PRIV", "LOAD_PRIV", "ALTER_PRIV", "DROP_PRIV"};
    if (engine == E::StarRocks)
        return {"SELECT", "INSERT", "UPDATE", "DELETE", "ALTER", "DROP"};
    if (engine == E::ClickHouse)
        return {"SELECT", "INSERT", "ALTER", "TRUNCATE", "DROP TABLE", "SHOW TABLES"};
    QStringList privileges{"SELECT", "INSERT", "UPDATE", "DELETE"};
    if (engine != E::H2)
        privileges << "REFERENCES";
    if (engine == E::MySql)
        privileges << "CREATE" << "DROP" << "INDEX" << "ALTER" << "SHOW VIEW";
    if (engine == E::Postgres)
        privileges << "TRUNCATE" << "TRIGGER";
    if (engine == E::Oracle)
        privileges << "ALTER" << "INDEX";
    if (engine == E::SqlServer)
        privileges << "ALTER" << "VIEW DEFINITION";
    return privileges;
}

bool accountDelegationAvailable(E engine, S scope) {
    if (engine==E::InterSystems) return scope==S::Membership || scope==S::Relation || scope==S::Routine;
    if (engine==E::Materialize) return false;
    if (engine==E::Milvus || engine==E::Weaviate || engine==E::Etcd || engine==E::Nacos) return false;
    if (engine==E::Trino) return scope==S::Membership || scope==S::Schema || scope==S::Relation;
    if (engine==E::Oscar || engine==E::XuguDb || engine==E::Redshift || engine==E::Dremio || engine==E::HsqlDb || engine==E::Derby) return false;
    if (engine==E::Informix) return scope==S::Membership || scope==S::Relation;
    if (engine==E::Manticore || engine==E::Spanner || engine==E::Databend) return false;
    if (engine==E::Databricks) return false;
    if (engine==E::Tdengine || engine==E::IoTDb || engine==E::CnosDb) return false;
    if (engine==E::QuestDb) return scope==S::Server || scope==S::Relation;
    if (engine==E::Exasol) return scope==S::Membership || scope==S::Server;
    if (engine==E::Impala) return scope!=S::Membership;
    if (engine==E::Snowflake) return scope!=S::Membership;
    if (engine == E::Mongo || engine == E::Redis || engine == E::H2 ||
        engine == E::Doris || engine == E::Db2 || engine == E::Cassandra)
        return false;
    return scope != S::Membership || (engine != E::SqlServer && engine != E::SqlServerInstance && engine != E::StarRocks);
}

bool accountScopeUsesSchema(E engine, S scope) {
    return scope == S::Schema || (engine==E::Impala && scope==S::Database) ||
        (accountScopeUsesObject(scope) && engine!=E::Mongo && engine!=E::Firebird && engine!=E::Manticore &&
         engine!=E::QuestDb && engine!=E::Weaviate && engine!=E::Etcd && engine!=E::Nacos);
}

bool accountScopeUsesObject(S scope) {
    return scope == S::Relation || scope == S::Sequence || scope == S::Routine || scope==S::Function || scope==S::Package ||
        scope==S::EtcdKey || scope==S::EtcdPrefix || scope==S::NacosResource;
}

namespace accounts {

bool verticaBuiltInPrincipal(const QString& name) {
    static const QStringList builtIn{"public","dbadmin","dbduser","pseudosuperuser","sysmonitor","logreader","logwriter","logadmin"};
    return builtIn.contains(name,Qt::CaseInsensitive);
}

[[noreturn]] void fail(const QString &message) {
    throw std::runtime_error(message.toStdString());
}
void checkName(const QString &name, int max, bool empty) {
    if ((!empty && name.isEmpty()) || name.size() > max)
        fail("名称为空或超出长度限制。");
    for (auto c : name)
        if (c.category() == QChar::Other_Control)
            fail("名称含控制字符。");
}

QString identifier(const QString &value, DatabaseKind kind) {
    checkName(value);
    if ((accountEngine(kind) == E::Postgres || accountEngine(kind) == E::Cockroach) &&
        value.toUtf8().size() > 63)
        fail("此名称超过 63 个 UTF-8 字节。");
    if (kind == DatabaseKind::YashanDb && value.toUtf8().size() > 64)
        fail("崖山名称不能超过 64 个 UTF-8 字节。");
    if (kind == DatabaseKind::ClickHouse) {
        auto escaped = value;
        escaped.replace("\\", "\\\\");
        escaped.replace("`", "\\`");
        return "`" + escaped + "`";
    }
    return quoteIdentifier(value, kind);
}

QString literal(QString value) {
    value.replace("'", "''");
    return "'" + value + "'";
}

QString backslashLiteral(QString value) {
    value.replace("\\", "\\\\");
    return literal(value);
}

QString pgLiteral(QString value) { return "E" + backslashLiteral(value); }

QString redisArg(const QString &value) { return quoteRedisArgument(value.toUtf8()); }

QString jsonCommand(const QString &verb, const QJsonValue &argument, const QJsonObject &options) {
    const auto encoded = QJsonDocument(QJsonArray{argument}).toJson(QJsonDocument::Compact);
    const auto fields = QJsonDocument(options).toJson(QJsonDocument::Compact);
    auto result = "{\"" + verb + "\":" + QString::fromUtf8(encoded.mid(1, encoded.size() - 2));
    if (!options.isEmpty())
        result += "," + QString::fromUtf8(fields.mid(1, fields.size() - 2));
    return result + "}";
}

QString gbasePrincipal(const ServerPrincipal &p) {
    if (p.kind==P::Role) return identifier(p.name,DatabaseKind::GBase8a);
    const auto host=p.host.isEmpty() ? QString("%") : p.host;
    checkName(host,255);
    return identifier(p.name,DatabaseKind::GBase8a)+"@"+identifier(host,DatabaseKind::GBase8a);
}

QString mysqlPrincipal(const ServerPrincipal &p, E engine) {
    checkName(p.name, 128, p.kind == P::User);
    if (p.kind == P::Role && p.host.isEmpty()) {
        if (engine == E::Doris) {
            if (p.name.contains('\\')) fail("此角色名含反斜杠，请使用原生 SQL。");
            return literal(p.name);
        }
        return quoteIdentifier(p.name, DatabaseKind::MySQL);
    }
    const auto host = p.host.isEmpty() ? QString("%") : p.host;
    checkName(host, 255);
    if (engine == E::StarRocks || engine == E::Doris) {
        // Both engines expose user identities as SQL strings. Avoid dependence
        // on their session backslash-escaping modes when rebuilding them.
        if (p.name.contains('\\') || host.contains('\\'))
            fail("该用户名或主机含反斜杠，请使用服务器原生命令。");
        return literal(p.name) + "@" + literal(host);
    }
    return quoteIdentifier(p.name, DatabaseKind::MySQL) + "@" +
           quoteIdentifier(host, DatabaseKind::MySQL);
}

QueryResult read(Database &db, const QString &source, const Cancellation &cancel, QueryLimits limits) {
    if (cancel->load())
        fail("操作已取消。");
    auto result = db.executeDefinition(source, limits, cancel);
    if (result.cancelled || cancel->load())
        fail("操作已取消。");
    if (!result.error.isEmpty())
        fail(result.error);
    if (result.truncated || result.cellTruncated || result.rows.size() >= 5001)
        fail("目录超过 5000 条或返回值过大，请缩小访问范围。");
    return result;
}

QStringList firstColumn(const QueryResult &result) {
    QStringList names;
    for (const auto &row : result.rows)
        names << row.value(0).toString();
    return names;
}

QJsonObject mongoResponse(Database &db, const QString &command, const Cancellation &cancel) {
    const auto result = read(db, command, cancel, {1, 4 * 1024 * 1024, 1024 * 1024});
    const auto document = QJsonDocument::fromJson(result.rows.value(0).value(0).toString().toUtf8());
    if (!document.isObject())
        fail("MongoDB 返回的信息超出读取上限或格式无效。");
    return document.object();
}

} // namespace accounts
} // namespace navidog
