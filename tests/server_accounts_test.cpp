#include "quesail/server_accounts.hpp"
#include "../src/core/ignite3_accounts.hpp"
#include "quesail/node_actions.hpp"
#include <QJsonDocument>
#include "quesail/etcd_commands.hpp"
#include "quesail/native_wire_profiles.hpp"
#include <QJsonArray>
#include <QTest>
#include <QUuid>
#include <algorithm>

using namespace quesail;
using K = DatabaseKind;
using E = AccountEngine;
using P = PrincipalKind;
using A = AccountAction;
using S = AccountScope;

class ServerAccountsTest final : public QObject {
    Q_OBJECT
private slots:
    void ignite2AccountsReadActiveClientsAndManageExactNames() {
        class Fixture final:public Database {
        public:
            QString lastSql;
            QString error;
            QueryResult execute(const QString& sql,QueryLimits,const Cancellation&) override {
                lastSql=sql;
                QueryResult result;
                if (sql.startsWith("SELECT")) result.rows={{"ignite"},{"Mixed.Name"}};
                else result.error=error;
                return result;
            }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return {}; }
        } db;
        ConnectionProfile profile;
        profile.driver=K::Ignite2;
        profile.user="operator";
        QCOMPARE(accountEngine(profile.driver),E::Ignite2);
        QVERIFY(accountScopes(E::Ignite2,P::User).isEmpty());
        QVERIFY(nodeActions("connection",false,profile.driver).contains(NodeAction::ServerAccounts));
        const auto catalog=readServerAccounts(db,profile,cancellation());
        QVERIFY(db.lastSql.contains("FROM SYS.CLIENT_CONNECTIONS"));
        QCOMPARE(catalog.principals.size(),3);
        QVERIFY(!accountActionAvailable(E::Ignite2,A::Drop,catalog.principals.front(),profile.driver));
        QVERIFY(accountActionAvailable(E::Ignite2,A::Password,catalog.principals.front(),profile.driver));
        ServerAccountChange change;
        change.principal={"Mixed.Name",{},P::User,{},false};
        change.password="s'afe";
        const auto preview=previewServerAccountChange(profile,change);
        QCOMPARE(preview,QString(R"(CREATE USER "Mixed.Name" WITH PASSWORD '[密码已隐藏]')"));
        applyServerAccountChange(db,profile,change,cancellation());
        QCOMPARE(db.lastSql,QString(R"(CREATE USER "Mixed.Name" WITH PASSWORD 's''afe')"));
        change.action=A::Password;
        db.error="server echoed "+change.password;
        QString failure;
        try { applyServerAccountChange(db,profile,change,cancellation()); }
        catch (const std::runtime_error& error) { failure=QString::fromUtf8(error.what()); }
        QVERIFY(!failure.isEmpty() && !failure.contains(change.password));
        change.principal.name="bad\"name";
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,previewServerAccountChange(profile,change));
        change.principal.name="ignite";
        change.action=A::Drop;
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,previewServerAccountChange(profile,change));
    }

    void ignite3AccountsUseProviderScopedPatchesAndRedactPasswords() {
        ConnectionProfile profile;
        profile.driver=K::Ignite3;
        profile.user="operator";
        QCOMPARE(accountEngine(profile.driver),E::Ignite3);
        QVERIFY(accountScopes(E::Ignite3,P::User).isEmpty());
        QVERIFY(nodeActions("connection",false,profile.driver).contains(NodeAction::ServerAccounts));
        const QJsonArray providers{
            QJsonObject{{"name","local.prod"},{"type","basic"},{"users",QJsonArray{
                QJsonObject{{"username","operator"},{"password","*****"}},
                QJsonObject{{"username","old.user"},{"password","*****"}}}}},
            QJsonObject{{"name","directory"},{"type","ldap"}},
            QJsonObject{{"name","empty"},{"type","basic"},{"users",QJsonArray{}}}
        };
        const auto catalog=ignite3AccountCatalog(providers,profile.user);
        QCOMPARE(catalog.providers,(QStringList{"empty","local.prod"}));
        QCOMPARE(catalog.principals.size(),2);
        QVERIFY(catalog.principals.back().fixed);
        QVERIFY(!accountActionAvailable(E::Ignite3,A::Drop,catalog.principals.back(),profile.driver));
        QVERIFY(!accountActionAvailable(E::Ignite3,A::Create,ServerPrincipal{{},{},P::Role,{},false},profile.driver));

        ServerAccountChange change;
        change.principal={"new.user","local.prod",P::User,{},false};
        change.password="fixture-secret";
        const auto preview=previewServerAccountChange(profile,change);
        QVERIFY(preview.startsWith("PATCH /management/v1/configuration/cluster/"));
        QVERIFY(preview.contains("local.prod"));
        QVERIFY(!preview.contains(change.password));
        auto users=[&](const QJsonObject& patch) {
            return patch.value("ignite").toObject().value("security").toObject()
                .value("authentication").toObject().value("providers").toObject()
                .value("local.prod").toObject().value("users").toObject();
        };
        QCOMPARE(users(ignite3AccountPatch(change,false)).value("new.user").toObject().value("password").toString(),
            change.password);
        change.action=A::Drop;
        change.principal.name="old.user";
        QVERIFY(users(ignite3AccountPatch(change,false)).value("old.user").isNull());

        class Fixture final:public Database {
        public:
            QString operation;
            QVector<QVariant> bindings;
            QueryResult execute(const QString&,QueryLimits,const Cancellation&) override { return {}; }
            QueryResult executeBound(const QString& text,const QVector<QVariant>& args,QueryLimits,const Cancellation&) override {
                const auto command=QJsonDocument::fromJson(text.toUtf8()).object();
                operation=command.value("operation").toString();
                bindings=args;
                QueryResult result;
                if (operation=="ignite3Accounts") result.rows={{"local.prod",QVariant{}},{"local.prod","operator"}};
                return result;
            }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return {}; }
        } db;
        const auto decoded=readServerAccounts(db,profile,cancellation());
        QCOMPARE(decoded.providers,QStringList{"local.prod"});
        QVERIFY(decoded.principals.front().fixed);
        change.action=A::Password;
        change.principal.name="old.user";
        applyServerAccountChange(db,profile,change,cancellation());
        QCOMPARE(db.operation,"ignite3AccountChange");
        QCOMPARE(db.bindings,QVector<QVariant>{change.password});
        change.principal.name=profile.user;
        QVERIFY_EXCEPTION_THROWN(applyServerAccountChange(db,profile,change,cancellation()),std::runtime_error);
    }

    void etcdV2UsesRoleOnCreateAndNativePatternPermissions() {
        ConnectionProfile profile;
        profile.driver=K::EtcdV2;
        QCOMPARE(accountEngine(profile.driver),E::Etcd);
        ServerAccountChange change;
        change.principal={"reader +",{},P::User,{},false};
        change.password="fixture-secret";
        QVERIFY_EXCEPTION_THROWN(previewServerAccountChange(profile,change),std::runtime_error);
        change.extra="readers";
        const auto create=previewServerAccountChange(profile,change);
        QVERIFY(create.startsWith("PUT /v2/auth/users/reader%20%2B"));
        QVERIFY(create.contains("readers"));
        QVERIFY(!create.contains(change.password));
        change.action=A::Revoke;
        change.principal={"readers",{},P::Role,{},false};
        change.scope=S::EtcdPrefix;
        change.object="/config/";
        change.privilege="READ";
        const auto revoke=previewServerAccountChange(profile,change);
        QVERIFY(revoke.contains("PUT /v2/auth/roles/readers"));
        QVERIFY(revoke.contains("\"revoke\""));
        QVERIFY(revoke.contains("\"/config/*\""));
        QVERIFY(!revoke.contains("\"write\""));
        const auto read=etcdV2AccountRequest(profile,{{"operation","accountListUsers"}});
        const auto catalog=decodeEtcdV2Account(read,{{"users",QJsonArray{QJsonObject{{"user","reader"}}}}},{});
        QCOMPARE(catalog.rows.first().value(0).toString(),"reader");
    }

    void etcdUsesExactPermissionRangesAndBoundPasswords() {
        ConnectionProfile profile;
        profile.driver=K::Etcd;
        QCOMPARE(accountEngine(profile.driver),E::Etcd);
        ServerAccountChange change;
        change.principal={"reader",{},P::User,{},false};
        change.password="fixture-secret";
        const auto preview=previewServerAccountChange(profile,change);
        QVERIFY(preview.startsWith("POST /v3/auth/user/add"));
        QVERIFY(!preview.contains(change.password));
        change.action=A::Grant;
        change.principal={"readers",{},P::Role,{},false};
        change.scope=S::EtcdPrefix;
        change.object="/config/";
        change.privilege="READ";
        const auto grant=previewServerAccountChange(profile,change);
        QVERIFY(grant.contains("键前缀 · /config/"));
        QVERIFY(grant.contains("/v3/auth/role/grant"));
        QVERIFY(grant.contains(QString::fromLatin1(QByteArray("/config0").toBase64())));
        change.action=A::Revoke;
        const auto revoke=previewServerAccountChange(profile,change);
        QVERIFY(revoke.contains("/v3/auth/role/revoke"));
        QVERIFY(!revoke.contains("permType"));
        const auto lookup=etcdV3AccountRequest(profile,{{"operation","accountRole"},{"principal","readers"}});
        const QJsonObject permission{{"permType","WRITE"},{"key","L2NvbmZpZy8="},{"range_end","L2NvbmZpZzA="}};
        const auto details=decodeEtcdV3Account(lookup,{{"header",QJsonObject{}},{"perm",QJsonArray{permission}}},{});
        QCOMPARE(details.rows.first().value(0).toString(),"WRITE");
        QCOMPARE(details.rows.first().value(1).toString(),"/config/");
        QCOMPARE(details.rows.first().value(2).toString(),"/config0");
        change.principal.name="root";
        QVERIFY_EXCEPTION_THROWN(previewServerAccountChange(profile,change),std::runtime_error);
    }

    void weaviateUsesNativeScopedRolesAndGeneratedKeys() {
        ConnectionProfile profile;
        profile.driver=K::Weaviate;
        QCOMPARE(accountEngine(profile.driver),E::Weaviate);
        ServerAccountChange request;
        request.principal={"reader@example.com",{},P::User,{},false};
        QCOMPARE(previewServerAccountChange(profile,request),QString("POST /v1/users/db/reader%40example.com"));
        request.action=A::Password;
        QCOMPARE(previewServerAccountChange(profile,request),QString("POST /v1/users/db/reader%40example.com/rotate-key"));
        request.action=A::Grant;
        request.object="reporting";
        const auto membership=previewServerAccountChange(profile,request);
        QVERIFY(membership.startsWith("POST /v1/authz/users/reader%40example.com/assign"));
        QVERIFY(membership.contains(R"("userType": "db")"));
        request.principal={"reporting",{},P::Role,{},false};
        request.scope=S::Relation;
        request.object="Articles";
        request.privilege="read_data";
        const auto access=previewServerAccountChange(profile,request);
        QVERIFY(access.startsWith("POST /v1/authz/roles/reporting/add-permissions"));
        QVERIFY(access.contains(R"("collection": "Articles")"));
        request.object="Article.*";
        QVERIFY_EXCEPTION_THROWN(previewServerAccountChange(profile,request),std::runtime_error);
    }

    void milvusAccountPreviewsPreserveScopeAndHideCredentials() {
        ConnectionProfile profile;
        profile.driver=K::Milvus;
        profile.database="default";
        QCOMPARE(accountEngine(profile.driver),E::Milvus);
        ServerAccountChange change;
        change.principal={"reader",{},P::User,{},false};
        change.action=A::Password;
        change.currentPassword="old_fixture_secret";
        change.password="new_fixture_secret";
        const auto password=previewServerAccountChange(profile,change);
        QVERIFY(password.startsWith("POST /v2/vectordb/users/update_password\n"));
        QVERIFY(!password.contains(change.currentPassword));
        QVERIFY(!password.contains(change.password));
        change.action=A::Grant;
        change.principal={"research_role",{},P::Role,{},false};
        change.scope=S::Relation;
        change.schema="research";
        change.object="embeddings";
        change.privilege="Search";
        const auto grant=previewServerAccountChange(profile,change);
        QVERIFY(grant.startsWith("POST /v2/vectordb/roles/grant_privilege_v2\n"));
        QVERIFY(grant.contains(R"("dbName": "research")"));
        QVERIFY(grant.contains(R"("collectionName": "embeddings")"));
        QVERIFY(grant.contains(R"("privilege": "Search")"));
        change.object="*";
        QVERIFY_EXCEPTION_THROWN(previewServerAccountChange(profile,change),std::runtime_error);
    }

    void trinoRoleChangesRequireAnExplicitCatalog() {
        ConnectionProfile p;
        p.driver=K::Trino;
        p.database="data-lake";
        ServerAccountChange change;
        change.principal={"reporting",{},P::Role,{},false};
        QCOMPARE(previewServerAccountChange(p,change),QString(R"(CREATE ROLE "reporting" IN "data-lake")"));
        change.action=A::Grant;
        change.scope=S::Membership;
        change.object="reader";
        change.option=true;
        QCOMPARE(previewServerAccountChange(p,change),QString(R"(GRANT "reader" TO ROLE "reporting" WITH ADMIN OPTION IN "data-lake")"));
        change.scope=S::Relation;
        change.schema="ops";
        change.object="events";
        change.privilege="SELECT";
        QCOMPARE(previewServerAccountChange(p,change),QString(R"(GRANT SELECT ON TABLE "data-lake"."ops"."events" TO ROLE "reporting" WITH GRANT OPTION)"));
        p.driver=K::PrestoSql;
        change.action=A::Create;
        QCOMPARE(previewServerAccountChange(p,change),QString(R"(CREATE ROLE "reporting")"));
        change.action=A::Grant;
        change.scope=S::Membership;
        change.object="reader";
        QCOMPARE(previewServerAccountChange(p,change),QString(R"(GRANT "reader" TO ROLE "reporting" WITH ADMIN OPTION)"));
        p.database="system";
        QVERIFY_EXCEPTION_THROWN(previewServerAccountChange(p,change),std::runtime_error);
    }
    void redshiftGrantsToUsersAndRolesWithExactScope() {
        ConnectionProfile p;
        p.driver=K::Redshift;
        QCOMPARE(accountEngine(p.driver),E::Redshift);
        ServerAccountChange change;
        change.principal={"reporting",{},P::Role,{},false};
        change.action=A::Grant;
        change.scope=S::Membership;
        change.object="reader";
        QCOMPARE(previewServerAccountChange(p,change),QString(R"(GRANT ROLE "reader" TO ROLE "reporting")"));
        change.scope=S::Relation;
        change.schema="ops";
        change.object="events";
        change.privilege="SELECT";
        change.action=A::Revoke;
        QCOMPARE(previewServerAccountChange(p,change),QString(R"(REVOKE SELECT ON TABLE "ops"."events" FROM ROLE "reporting")"));
    }
    void xuguUsesNativeUsersAndMembership() {
        ConnectionProfile p;
        p.driver=K::XuguDb;
        QCOMPARE(accountEngine(p.driver),E::XuguDb);
        ServerAccountChange change;
        change.principal={"REPORTER",{},P::User,{},false};
        change.password="secret password";
        change.action=A::Create;
        const auto create=previewServerAccountChange(p,change);
        QVERIFY(create.startsWith(R"(CREATE USER "REPORTER" IDENTIFIED BY ')"));
        QVERIFY(!create.contains(change.password));
        change.action=A::Disable;
        QCOMPARE(previewServerAccountChange(p,change),QString(R"(ALTER USER "REPORTER" ACCOUNT LOCK)"));
        change.action=A::Grant;
        change.scope=S::Membership;
        change.object="READERS";
        QCOMPARE(previewServerAccountChange(p,change),QString(R"(GRANT ROLE "READERS" TO "REPORTER")"));
    }
    void oscarDistinguishesUsersAndRolesInGrantTargets() {
        ConnectionProfile p;
        p.driver=K::Oscar;
        QCOMPARE(accountEngine(p.driver),E::Oscar);
        ServerAccountChange change;
        change.principal={"REPORTER",{},P::User,{},false};
        change.action=A::Grant;
        change.scope=S::Membership;
        change.object="READERS";
        QCOMPARE(previewServerAccountChange(p,change),QString(R"(GRANT ROLE "READERS" TO USER "REPORTER")"));
        change.scope=S::Relation;
        change.schema="APP";
        change.object="EVENTS";
        change.privilege="SELECT";
        QCOMPARE(previewServerAccountChange(p,change),QString(R"(GRANT SELECT ON "APP"."EVENTS" TO "REPORTER")"));
        change.principal={"READERS",{},P::Role,{},false};
        QCOMPARE(previewServerAccountChange(p,change),QString(R"(GRANT SELECT ON "APP"."EVENTS" TO ROLE "READERS")"));
    }
    void sunDbUsesNativeAccountAndGrantSyntax() {
        ConnectionProfile p;
        p.driver=K::SunDb;
        QCOMPARE(accountEngine(p.driver),E::SunDb);
        ServerAccountChange change;
        change.principal={"REPORTER",{},P::User,{},false};
        change.password="private test value";
        const auto preview=previewServerAccountChange(p,change);
        QVERIFY(preview.startsWith("CREATE USER \"REPORTER\" IDENTIFIED BY "));
        QVERIFY(!preview.contains(change.password));
        change.action=A::Grant;
        change.scope=S::Server;
        change.privilege="CREATE SESSION";
        QCOMPARE(previewServerAccountChange(p,change),
                 QString(R"(GRANT CREATE SESSION ON DATABASE TO "REPORTER")"));
        change.action=A::Drop;
        change.principal.name="SYS";
        QVERIFY_EXCEPTION_THROWN(previewServerAccountChange(p,change),std::runtime_error);
    }
    void informixManagesExistingIdentitiesAndDatabaseRoleGrants() {
        ConnectionProfile p;
        p.driver=K::Informix;
        QCOMPARE(accountEngine(p.driver),E::Informix);
        QCOMPARE(accountEngine(p.driver,AccountRealm::Instance),E::None);
        ServerAccountChange change;
        change.principal={"reader",{},P::User,{},false};
        QCOMPARE(previewServerAccountChange(p,change),QString("GRANT CONNECT TO \"reader\""));
        change.action=A::Grant;
        change.object="auditors";
        change.option=true;
        QCOMPARE(previewServerAccountChange(p,change),QString("GRANT \"auditors\" TO \"reader\" WITH GRANT OPTION"));
        change.scope=S::Relation;
        change.schema="app";
        change.object="events";
        change.privilege="SELECT";
        QCOMPARE(previewServerAccountChange(p,change),
                 QString("GRANT SELECT ON \"app\".\"events\" TO \"reader\" WITH GRANT OPTION"));
        change.scope=S::Database;
        change.privilege="DBA";
        QVERIFY_EXCEPTION_THROWN(previewServerAccountChange(p,change),std::runtime_error);
    }
    void everyDriverHasExplicitPolicy() {
        for (const auto &driver : driverRegistry())
            if (driver.id != K::RabbitMq && !isEtcd(driver.id) && !isTrinoFamily(driver.id) && !isHiveThrift(driver.id) && !isSpanner(driver.id) && driver.id != K::BigQuery && driver.id!=DatabaseKind::IoTDb && !isGraphDatabase(driver.id) && !isHttpMetadataService(driver.id) && driver.id!=K::Mqtt && driver.id!=K::Nats && driver.id!=K::DocumentDb && driver.id!=K::Ssh && !isManualJdbc(driver.id) && !nativeWireProfile(driver.id) && driver.id != K::Databend && driver.id != K::Kafka && driver.id != K::RocketMq && driver.id != K::ZooKeeper && driver.id != K::CnosDb && driver.id != K::Access && driver.id != K::Tdengine && driver.id != K::Ignite2 && driver.id != K::Ignite3)
                QVERIFY2(accountEngine(driver.id)!=E::None,qPrintable(driver.name));
        QCOMPARE(accountEngine(K::Firebird), E::Firebird);
        QCOMPARE(accountEngine(K::Cassandra), E::Cassandra);
        QCOMPARE(accountEngine(K::ScyllaDb), E::Cassandra);
        QCOMPARE(accountEngine(K::RabbitMq), E::None);
        QCOMPARE(accountEngine(K::Nats), E::None);
        QCOMPARE(accountEngine(K::Ssh), E::None);
        QCOMPARE(accountEngine(K::DocumentDb), E::Mongo);
        QCOMPARE(accountEngine(K::Valkey), E::Redis);
        QCOMPARE(accountEngine(K::TimescaleDb), E::Postgres);
        QCOMPARE(accountEngine(K::Iris), E::InterSystems);
        QCOMPARE(accountEngine(K::Cache), E::InterSystems);
        QCOMPARE(accountEngine(K::Iris, AccountRealm::Instance), E::None);
        QCOMPARE(accountEngine(K::Cache, AccountRealm::Instance), E::None);
        QCOMPARE(accountEngine(K::SQLite),E::File);
        QCOMPARE(accountEngine(K::DuckDb),E::File);
        QVERIFY(!accountActionAvailable(E::Redis,A::Create,{"sample",{},P::Role,{},false}));
        QVERIFY(!accountActionAvailable(E::Db2,A::Drop,{"sample",{},P::User,{},false}));
    }

    void gbaseAccountsUseExactHostAndNativeRoleMembership() {
        ConnectionProfile profile;
        profile.driver=K::GBase8a;
        QCOMPARE(accountEngine(profile.driver),E::GBase8a);
        ServerAccountChange change;
        change.principal={"reader",{},P::Role,{},false};
        QCOMPARE(previewServerAccountChange(profile,change),QString("CREATE ROLE `reader`"));
        change.principal={"reporter","192.0.2.10",P::User,{},false};
        change.action=A::Grant;
        change.scope=S::Membership;
        change.object="reader";
        change.option=true;
        QCOMPARE(previewServerAccountChange(profile,change),
                 QString("GRANT `reader` TO `reporter`@`192.0.2.10` WITH ADMIN OPTION"));
        change.action=A::Rename;
        change.extra="new reporter";
        QCOMPARE(previewServerAccountChange(profile,change),
                 QString("RENAME USER `reporter`@`192.0.2.10` TO `new reporter`@`192.0.2.10`"));
        change.action=A::Disable;
        QCOMPARE(previewServerAccountChange(profile,change),
                 QString("ALTER USER `reporter`@`192.0.2.10` ACCOUNT LOCK"));
    }

    void firebirdGrantsKeepProcedureFunctionAndPackageDistinct() {
        ConnectionProfile p;
        p.driver=K::Firebird;
        ServerAccountChange change;
        change.principal={"APP READER",{},P::Role,{},false};
        change.action=A::Grant;
        change.privilege="EXECUTE";
        change.object="API OBJECT";
        change.scope=S::Function;
        QCOMPARE(previewServerAccountChange(p,change),
                 QString("GRANT EXECUTE ON FUNCTION \"API OBJECT\" TO ROLE \"APP READER\""));
        change.scope=S::Package;
        QCOMPARE(previewServerAccountChange(p,change),
                 QString("GRANT EXECUTE ON PACKAGE \"API OBJECT\" TO ROLE \"APP READER\""));
        change.scope=S::Routine;
        QCOMPARE(previewServerAccountChange(p,change),
                 QString("GRANT EXECUTE ON PROCEDURE \"API OBJECT\" TO ROLE \"APP READER\""));
    }

    void spannerOnlyManagesDatabaseRoles() {
        ConnectionProfile profile;
        profile.driver=K::Spanner;
        profile.database="projects/test/instances/test/databases/test";
        QCOMPARE(accountEngine(profile.driver),E::Spanner);
        ServerAccountChange change;
        change.principal={"reader",{},P::Role,{},false};
        QCOMPARE(previewServerAccountChange(profile,change),QString("CREATE ROLE `reader`"));
        change.action=A::Grant;
        change.scope=S::Membership;
        change.object="reviewer";
        QCOMPARE(previewServerAccountChange(profile,change),QString("GRANT ROLE `reviewer` TO ROLE `reader`"));
        change.scope=S::Schema;
        change.privilege="USAGE";
        QCOMPARE(previewServerAccountChange(profile,change),QString("GRANT USAGE ON SCHEMA DEFAULT TO ROLE `reader`"));
        change.scope=S::Relation;
        change.schema="inventory";
        change.object="orders";
        change.privilege="SELECT";
        change.action=A::Revoke;
        QCOMPARE(previewServerAccountChange(profile,change),QString("REVOKE SELECT ON TABLE `inventory`.`orders` FROM ROLE `reader`"));
        change.principal.name="spanner_info_reader";
        QVERIFY_EXCEPTION_THROWN(previewServerAccountChange(profile,change),std::runtime_error);
    }

    void materializeUsesSqlRolesAndMembership() {
        ConnectionProfile profile;
        profile.driver=K::Materialize;
        profile.database="dev";
        profile.user="localadmin";
        QCOMPARE(accountEngine(profile.driver),E::Materialize);
        ServerAccountChange change;
        change.principal={"reporter",{},P::Role,{},false};
        QCOMPARE(previewServerAccountChange(profile,change),QString(R"(CREATE ROLE "reporter")"));
        change.action=A::Grant;
        change.scope=S::Membership;
        change.object="reader";
        QCOMPARE(previewServerAccountChange(profile,change),QString(R"(GRANT "reader" TO "reporter")"));
        change.scope=S::Database;
        change.privilege="USAGE";
        QCOMPARE(previewServerAccountChange(profile,change),QString(R"(GRANT USAGE ON DATABASE "dev" TO "reporter")"));
        change.option=true;
        QVERIFY_EXCEPTION_THROWN(previewServerAccountChange(profile,change),std::runtime_error);
    }

    void risingWaveUsesNativeUserAndGrantSyntax() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::RisingWave;
        profile.database="dev";
        profile.user="root";
        ServerAccountChange change;
        change.principal.name="reporter";
        change.password="fixture-password";
        const auto preview=previewServerAccountChange(profile,change);
        QVERIFY(preview.startsWith("CREATE USER \"reporter\" PASSWORD"));
        QVERIFY(!preview.contains(change.password));
        change.action=AccountAction::Grant;
        change.scope=AccountScope::Relation;
        change.schema="analytics";
        change.object="orders";
        change.privilege="SELECT";
        QCOMPARE(previewServerAccountChange(profile,change),
            QString("GRANT SELECT ON TABLE \"analytics\".\"orders\" TO \"reporter\""));
        change.scope=AccountScope::Membership;
        QVERIFY_EXCEPTION_THROWN(previewServerAccountChange(profile,change),std::runtime_error);
    }

    void spannerPostgresRoleDdlPreservesDialect() {
        ConnectionProfile profile;
        profile.driver=K::SpannerPostgres;
        profile.database="projects/test/instances/test/databases/test";
        QCOMPARE(accountEngine(profile.driver),E::Spanner);
        ServerAccountChange change;
        change.principal={"reader",{},P::Role,{},false};
        QCOMPARE(previewServerAccountChange(profile,change),QString("CREATE ROLE \"reader\""));
        change.action=A::Grant;
        change.scope=S::Membership;
        change.object="reviewer";
        QCOMPARE(previewServerAccountChange(profile,change),QString("GRANT \"reviewer\" TO \"reader\""));
        change.action=A::Revoke;
        change.scope=S::Relation;
        change.privilege="SELECT";
        change.schema="public";
        change.object="orders";
        QCOMPARE(previewServerAccountChange(profile,change),QString("REVOKE SELECT ON TABLE \"public\".\"orders\" FROM \"reader\""));
        change.principal.name="pg_reserved";
        QVERIFY_EXCEPTION_THROWN(previewServerAccountChange(profile,change),std::runtime_error);
    }

    void previewsUseNativeScopesAndHidePasswords() {
        ConnectionProfile p;
        p.database="owned";
        ServerAccountChange change;
        change.principal={"sample\" principal",{},P::User,{},false};
        change.password="synthetic-test'\\value";
        for (auto driver : {K::PostgreSQL,K::CockroachDb,K::Oracle,K::SQLServer,K::ClickHouse,K::H2,K::MongoDb,K::Redis}) {
            p.driver=driver;
            const auto preview=previewServerAccountChange(p,change);
            QVERIFY2(preview.contains("[密码已隐藏]"),qPrintable(databaseKindName(driver)));
            QVERIFY(!preview.contains(change.password));
        }

        change.action=A::Grant;
        change.scope=S::Membership;
        change.object="some role";
        p.driver=K::SQLServer;
        QCOMPARE(previewServerAccountChange(p,change),QString("ALTER ROLE [some role] ADD MEMBER [sample\" principal]"));
        change.realm=AccountRealm::Instance;
        QCOMPARE(previewServerAccountChange(p,change),QString("ALTER SERVER ROLE [some role] ADD MEMBER [sample\" principal]"));
        change.action=A::Create;
        const auto login=previewServerAccountChange(p,change);
        QVERIFY(login.startsWith("CREATE LOGIN [sample\" principal] WITH PASSWORD = N'"));
        QVERIFY(!login.contains(change.password));
        change.action=A::Grant;
        change.realm=AccountRealm::Database;
        p.driver=K::PostgreSQL;
        change.option=true;
        QCOMPARE(previewServerAccountChange(p,change),QString("GRANT \"some role\" TO \"sample\"\" principal\" WITH ADMIN OPTION"));
        p.driver=K::Oracle;
        change.scope=S::Server;
        change.privilege="CREATE SESSION";
        QCOMPARE(previewServerAccountChange(p,change),QString("GRANT CREATE SESSION TO \"sample\"\" principal\" WITH ADMIN OPTION"));

        p.driver=K::SQLServer;
        change.scope=S::Relation;
        change.privilege="SELECT";
        change.schema="owned";
        change.object="name] weird";
        change.option=false;
        change.action=A::Deny;
        QVERIFY(previewServerAccountChange(p,change).contains("ON OBJECT::[owned].[name]] weird]"));
        change.privilege="SELECT; DROP TABLE ignored";
        bool rejected=false;
        try { previewServerAccountChange(p,change); }
        catch (const std::runtime_error &) { rejected=true; }
        QVERIFY(rejected);

        p.driver=K::Redis;
        change.principal.name="sample";
        change.action=A::Revoke;
        change.scope=S::RedisKeys;
        QCOMPARE(previewServerAccountChange(p,change),QString("ACL SETUSER \"sample\" resetkeys"));
    }

    void nativeLifecycle() {
        const auto driver=databaseKindFromKey(qEnvironmentVariable("QUESAIL_OWNED_ACCOUNT_FIXTURE"));
        if (driver==K::Unknown)
            QSKIP("Set QUESAIL_OWNED_ACCOUNT_FIXTURE for an isolated test server only");
        if (!availableDrivers().contains(driver))
            QSKIP("Native driver is unavailable");
        ConnectionProfile p;
        p.id="owned-account-test";
        p.driver=driver;
        p.host="127.0.0.1";
        p.port=qEnvironmentVariableIntValue("QUESAIL_OWNED_ACCOUNT_PORT");
        p.database=qEnvironmentVariable("QUESAIL_OWNED_ACCOUNT_DATABASE");
        p.user=qEnvironmentVariable("QUESAIL_OWNED_ACCOUNT_ADMIN");
        p.password=qEnvironmentVariable("QUESAIL_OWNED_ACCOUNT_SECRET");
        p.jdbcDriverJar=qEnvironmentVariable("QUESAIL_OWNED_ACCOUNT_JDBC_JAR");
        p.oracle.clientDirectory=qEnvironmentVariable("QUESAIL_TEST_ORACLE_CLIENT_DIR");
        p.tls=false;
        p.credentialSource=p.password.isEmpty() ? CredentialSource::Passwordless : CredentialSource::Prompt;
        p.secretsLoaded=true;
        p.advanced.connectTimeout=5;
        p.advanced.readTimeout=15;
        const auto engine=accountEngine(p.driver);
        const auto unique=QUuid::createUuid().toString(QUuid::Id128).left(10).toUpper();
        const auto user=QString("NDG_U_")+unique;
        const auto role=engine==E::Cockroach ? QString("ndg_r_")+unique.toLower() : QString("NDG_R_")+unique;
        const auto password=QString("Nad8!_")+QUuid::createUuid().toString(QUuid::Id128);
        const auto token=cancellation();
        try {
            auto db=connectDatabase(p);
            const auto initial=readServerAccounts(*db,p,token);
            QVERIFY2(!initial.principals.isEmpty(),qPrintable(initial.notice));
            if (!initial.database.isEmpty()) p.database=initial.database;
            auto apply=[&](const ServerAccountChange &change){ applyServerAccountChange(*db,p,change,token); };
            auto find=[&](const QString &name, P kind) {
                const auto catalog=readServerAccounts(*db,p,token);
                auto match=std::find_if(catalog.principals.cbegin(),catalog.principals.cend(),[&](const auto &item) {
                    return item.name==name && item.kind==kind;
                });
                if (match!=catalog.principals.cend()) return *match;
                throw std::runtime_error(("Account fixture could not find "+name+" · "+catalog.notice).toStdString());
            };
            auto details=[&](const ServerPrincipal &principal) {
                return readServerAccountDetails(*db,p,principal,token);
            };

            ServerAccountChange operation;
            operation.principal={user,{},P::User,{},false};
            operation.password=password;
            if (engine==E::Redis) {
                apply(operation);
                operation.principal=find(user,P::User);
                operation.password.clear();
                operation.action=A::Grant;
                operation.scope=S::RedisCommand;
                operation.object="get";
                apply(operation);
                operation.scope=S::RedisKeys;
                operation.object="quesail_fixture:*";
                apply(operation);
                operation.action=A::Enable;
                apply(operation);
                const auto info=details(operation.principal);
                QVERIFY(info.permissions.join("\n").contains("quesail_fixture:"));
                QVERIFY(info.permissions.join("\n").contains("+get"));
                QVERIFY(!info.permissions.join("\n").contains(password));
                operation.action=A::Revoke;
                apply(operation);
                QVERIFY(!details(operation.principal).permissions.join("\n").contains("quesail_fixture:"));
                operation.action=A::Drop;
                apply(operation);
                return;
            }

            ServerAccountChange createRole;
            createRole.principal={role,{},P::Role,{},false};
            apply(createRole);
            auto createdRole=find(role,P::Role);
            if (engine==E::Postgres || engine==E::Mongo) {
                auto mismatch=createRole;
                mismatch.action=A::Drop;
                mismatch.expectedDatabase="another_fixture_database";
                bool refused=false;
                try { apply(mismatch); }
                catch (const std::runtime_error &) { refused=true; }
                QVERIFY(refused);
                QCOMPARE(find(role,P::Role).name,role);
            }
            if (engine==E::Cockroach) {
                ServerAccountChange member;
                member.principal={"ndg_member_"+unique.toLower(),{},P::Role,{},false};
                apply(member);
                member.action=A::Grant;
                member.scope=S::Membership;
                member.object=role;
                apply(member);
                QVERIFY(details(member.principal).permissions.join("\n").contains(role));
                QVERIFY(details(createdRole).permissions.join("\n").contains(member.principal.name));
                member.action=A::Revoke;
                apply(member);
                QVERIFY(!details(member.principal).permissions.join("\n").contains(role));
                member.action=A::Drop;
                apply(member);
                ServerAccountChange grant;
                grant.action=A::Grant;
                grant.scope=S::Relation;
                grant.principal=createdRole;
                grant.schema="public";
                grant.object="ndg_"+unique.toLower();
                grant.privilege="SELECT";
                const auto table=db->execute("CREATE TABLE public."+grant.object+"(n INTEGER)",{},token);
                QVERIFY2(table.error.isEmpty(),qPrintable(table.error));
                apply(grant);
                QVERIFY(details(createdRole).permissions.join("\n").contains(grant.object));
                grant.action=A::Revoke;
                apply(grant);
                QVERIFY(!details(createdRole).permissions.join("\n").contains(grant.object));
            }
            if (engine==E::Cockroach || engine==E::Db2) {
                ServerAccountChange drop=createRole;
                drop.action=A::Drop;
                apply(drop);
                return;
            }
            if (engine==E::SqlServer) operation.password.clear();
            if (engine==E::MySql || engine==E::Doris || engine==E::StarRocks) operation.principal.host="%";
            apply(operation);
            operation.principal=find(user,P::User);
            operation.action=A::Grant;
            operation.scope=S::Membership;
            operation.object=role;
            apply(operation);
            const auto membership=details(operation.principal);
            QVERIFY2(membership.permissions.join("\n").contains(role,Qt::CaseInsensitive),qPrintable(membership.notice));
            operation.action=A::Revoke;
            apply(operation);
            QVERIFY(!details(operation.principal).permissions.join("\n").contains(role,Qt::CaseInsensitive));

            ServerAccountChange privilege;
            privilege.action=A::Grant;
            privilege.principal=createdRole;
            privilege.scope=engine==E::Oracle ? S::Server : S::Relation;
            privilege.privilege=engine==E::Oracle ? "CREATE SESSION" : engine==E::Mongo ? "find" :
                                engine==E::Doris ? "SELECT_PRIV" : "SELECT";
            privilege.object="NDG_ACCOUNT_"+unique;
            privilege.schema=engine==E::SqlServer ? "dbo" : engine==E::Postgres ? "public" : engine==E::H2 ? "PUBLIC" : p.database;
            QString statement;
            if (engine==E::SqlServer || engine==E::Postgres || engine==E::H2)
                statement="CREATE TABLE "+privilege.schema+".\""+privilege.object+"\"(n INTEGER)";
            else if (engine==E::ClickHouse)
                statement="CREATE TABLE "+privilege.object+"(n Int32) ENGINE=Memory";
            if (engine==E::MySql || engine==E::Doris || engine==E::StarRocks) {
                const auto database="ndg_db_"+unique.toLower();
                const auto create=db->execute("CREATE DATABASE "+database,{},token);
                QVERIFY2(create.error.isEmpty(),qPrintable(create.error));
                privilege.schema=database;
                statement="CREATE TABLE "+database+"."+privilege.object+"(n INT)";
                if (engine!=E::MySql)
                    statement+=" ENGINE=OLAP DUPLICATE KEY(n) DISTRIBUTED BY HASH(n) BUCKETS 1 "
                               "PROPERTIES(\"replication_num\"=\"1\")";
            }
            if (!statement.isEmpty()) {
                const auto result=db->executeDefinition(statement,{},token);
                QVERIFY2(result.error.isEmpty(),qPrintable(result.error));
            }
            if (!statement.isEmpty() || engine==E::Oracle || engine==E::Mongo) {
                apply(privilege);
                const auto rights=details(createdRole);
                QVERIFY2(rights.permissions.join("\n").contains(privilege.privilege,Qt::CaseInsensitive),qPrintable(rights.notice));
                privilege.action=A::Revoke;
                apply(privilege);
                QVERIFY(!details(createdRole).permissions.join("\n").contains(privilege.privilege,Qt::CaseInsensitive));
            }
            if (engine!=E::SqlServer) {
                operation.action=A::Password;
                operation.password=password+"2";
                apply(operation);
            }
            operation.action=A::Drop;
            apply(operation);
            createRole.action=A::Drop;
            apply(createRole);
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }
};

QTEST_GUILESS_MAIN(ServerAccountsTest)
#include "server_accounts_test.moc"
