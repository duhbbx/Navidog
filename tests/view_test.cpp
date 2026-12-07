#include "navidog/informix.hpp"
#include "navidog/analytical_jdbc.hpp"
#include "../src/core/jdbc_catalog.hpp"
#include "../src/core/hsql_objects.hpp"
#include "../src/core/derby_objects.hpp"
#include "../src/core/ignite3_objects.hpp"
#include "../src/core/ignite2_objects.hpp"
#include "../src/core/database_search_internal.hpp"
#include "navidog/etcd_commands.hpp"
#include "navidog/consul_commands.hpp"
#include "navidog/consul_acl.hpp"
#include "navidog/nacos_commands.hpp"
#include "navidog/nacos_accounts.hpp"
#include "navidog/zookeeper_commands.hpp"
#include "navidog/kafka_commands.hpp"
#include "navidog/pulsar_commands.hpp"
#include "navidog/rocketmq_commands.hpp"
#include "navidog/rabbitmq_commands.hpp"
#include "navidog/nats_commands.hpp"
#include "navidog/artemis_commands.hpp"
#include "navidog/sqs_commands.hpp"
#include "navidog/service_bus_commands.hpp"
#include "navidog/pubsub_commands.hpp"
#include "navidog/mqtt_commands.hpp"
#include "navidog/salesforce_commands.hpp"
#include "../src/drivers/rabbitmq_stomp.hpp"
#include "navidog/oscar.hpp"
#include "navidog/sequence_design.hpp"
#include "navidog/node_actions.hpp"
#include "navidog/source_design.hpp"
#include "navidog/sql.hpp"
#include "navidog/view_design.hpp"
#include "navidog/postgres_materialized_view.hpp"
#include "navidog/postgres_routine.hpp"
#include "navidog/table_design.hpp"
#include "navidog/result_filter.hpp"
#include "navidog/vector_service.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>
#include <functional>
#ifdef NAVIDOG_VIEW_DUCKDB
#include <duckdb.h>
#endif

using namespace navidog;
namespace {
class ViewCatalog final : public Database {
public:
    std::function<QueryResult(const QString&)> answer;
    std::function<QueryResult(JdbcMetadata,const QString&,const QString&)> metadata;
    QStringList statements;
    QVector<QVariant> bindings;
    QString version = "owned fixture";
    QueryResult execute(const QString& sql, QueryLimits, const Cancellation&) override {
        statements << sql;
        return answer(sql);
    }
    QueryResult executeBound(const QString& sql, const QVector<QVariant>& values, QueryLimits limits,
                             const Cancellation& cancel) override {
        bindings = values;
        return execute(sql, limits, cancel);
    }
    QueryResult transaction(TransactionAction action, const Cancellation&) override {
        const auto sql = action == TransactionAction::Begin ? "BEGIN" :
            action == TransactionAction::Commit ? "COMMIT" : "ROLLBACK";
        return execute(sql,{},cancellation());
    }
    QueryResult jdbcMetadata(JdbcMetadata type,const QString& schema,const QString& name,QueryLimits,
                             const Cancellation&) override {
        return metadata ? metadata(type,schema,name) : QueryResult{};
    }
    QStringList tables() override { return {}; }
    QString serverVersion() override { return version; }
};
QueryResult rows(QVector<QVector<QVariant>> values, QStringList columns={"definition"}) {
    QueryResult r; r.columns=columns; r.rows=values; return r;
}
CatalogNode viewNode(QString schema="main", QString name="view_owned") {
    CatalogNode n; n.kind="view"; n.schema=schema; n.name=n.object=name; return n;
}
}
class ViewTest final : public QObject {
    Q_OBJECT
private slots:
    void nacosRetainsConfigurationIdentityAndCasHashes() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Nacos;
        profile.database="fixture";
        const auto listing=nacosRequest(profile,{{"operation","configs"},{"pageNo",2}});
        QVERIFY(listing.path.startsWith("/nacos/v3/admin/cs/config/list?namespaceId=fixture"));
        const auto result=decodeNacos(listing,200,R"json({"code":0,"data":{"pageNumber":2,"pagesAvailable":3,
            "pageItems":[{"namespaceId":"fixture","dataId":"app.yml","groupName":"OWNED",
            "id":"873475812546842624","type":"yaml"},{"namespaceId":"other","dataId":"other","groupName":"OWNED"}]}})json",
            {},cancellation());
        QCOMPARE(result.rows.size(),1);
        QCOMPARE(result.rows.first().at(5).toString(),"873475812546842624");
        QCOMPARE(result.nativeNextPage,3);
        QCOMPARE(result.cachedRecordKind,CachedRecordKind::NacosConfig);
        const auto update=nacosRequest(profile,{{"operation","updateConfig"},{"groupName","OWNED"},{"dataId","app.yml"},
            {"expectedMd5","0123456789abcdef0123456789abcdef"},{"expectedId","873475812546842624"},
            {"expectedModified","1760000000123"},{"content","a+b & 配置"}});
        QCOMPARE(update.method,QByteArray("POST"));
        QCOMPARE(update.expectedMd5,QByteArray("0123456789abcdef0123456789abcdef"));
        QVERIFY(update.body.contains("content=a%2Bb%20%26%20"));
        QVERIFY(!update.body.contains("expectedId"));
        const auto conflict=decodeNacos(update,500,R"({"code":20005})",{},cancellation());
        QVERIFY(!conflict.error.isEmpty());
        QVERIFY(!conflict.executionUnknown);
        QVERIFY_EXCEPTION_THROWN(nacosRequest(profile,{{"operation","deleteNamespace"},{"namespaceId","public"},
            {"confirm","public"}}),std::runtime_error);
        profile.readOnly=true;
        QVERIFY_EXCEPTION_THROWN(nacosRequest(profile,{{"operation","createConfig"},{"dataId","app.yml"},
            {"content","owned fixture"}}),std::runtime_error);
    }

    void nacosSearchStreamsPagesAndKeepsNamespaceScope() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Nacos;
        profile.database="fixture";
        ViewCatalog db;
        int streamed=0;
        db.answer=[&](const QString& sql) {
            const auto command=QJsonDocument::fromJson(sql.toUtf8()).object();
            if (command.value("namespaceId")!="fixture") throw std::runtime_error("scope mismatch");
            const int page=command.value("pageNo").toInt();
            if (page==2 && streamed!=1) throw std::runtime_error("first hit was not streamed");
            auto result=rows({{page==1 ? "app-one" : "app-two","OWNED"}},{"配置 ID","组"});
            if (page==1) result.nativeNextPage=2;
            return result;
        };
        DatabaseSearchRequest request;
        request.text="app";
        request.scope=DatabaseSearchScope::ObjectNames;
        request.objectKinds={"nacosConfig"};
        const auto result=search_detail::nacosObjects(db,profile,{},request,cancellation(),[&](const auto&) { ++streamed; });
        QCOMPARE(result.scanned,2);
        QCOMPARE(streamed,2);
        QCOMPARE(result.hits.last().node.database,"fixture");
        QVERIFY(result.warnings.isEmpty());
    }

    void nacosAccountDirectoryOmitsCredentialFields() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Nacos;
        profile.user="local-admin";
        const auto users=nacosAccountRequest(profile,{{"operation","accountUsers"}});
        const auto result=decodeNacosAccounts(users,200,
            R"({"code":0,"data":{"pageNumber":1,"pagesAvailable":1,"pageItems":[{"username":"fixture","password":"ignored"}]}})",
            {},cancellation());
        QCOMPARE(result.rows.size(),1);
        QCOMPARE(result.rows.first(),QVector<QVariant>{"fixture"});
        const auto permission=nacosAccountRequest(profile,{{"operation","accountGrant"},{"role","reader"},
            {"resource","public:DEFAULT_GROUP:config/owned.yml"},{"action","r"}});
        QCOMPARE(permission.path,QByteArray("/nacos/v3/auth/permission"));
        QVERIFY(permission.body.contains("public%3ADEFAULT_GROUP%3Aconfig%2Fowned.yml"));
        QVERIFY_EXCEPTION_THROWN(nacosAccountRequest(profile,{{"operation","accountDropUser"},
            {"username","local-admin"}}),std::runtime_error);
    }

    void consulAclReadsOmitSecretsAndWritesRequireScopedInputs() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Consul;
        const auto token=consulAclRequest(profile,{{"operation","aclSelf"}});
        QCOMPARE(token.path,QByteArray("/v1/acl/token/self"));
        const QByteArray response=R"json({"AccessorID":"dba15a1a-91a9-47bd-b0f6-418aed024b37",
            "Description":"owned fixture","SecretID":"hidden fixture","Hash":"old hash","Local":false,
            "Roles":[{"ID":"b9356457-d5fc-4d77-bbb4-ddc281248ac0","Name":"owned"}]})json";
        QString secret;
        const auto reply=decodeConsulAcl(token,200,response,{},cancellation(),&secret);
        QCOMPARE(reply.rows.size(),1);
        QVERIFY(secret.isEmpty());
        QVERIFY(!reply.rows.first().last().toString().contains("SecretID"));
        QVERIFY(reply.rows.first().last().toString().contains("owned"));
        const auto create=consulAclRequest(profile,{{"operation","aclCreate"},{"resource","token"},
            {"properties",QJsonObject{{"Description","owned fixture"},{"Local",false}}}});
        QCOMPARE(create.path,QByteArray("/v1/acl/token"));
        QCOMPARE(decodeConsulAcl(create,200,response,{},cancellation(),&secret).affectedRows,1);
        QCOMPARE(secret,"hidden fixture");
        const auto policies=consulAclRequest(profile,{{"operation","aclList"},{"resource","policy"}});
        QCOMPARE(policies.path,QByteArray("/v1/acl/policies"));
        QVERIFY(!decodeConsulAcl(policies,403,"forbidden",{},cancellation()).error.isEmpty());
        const QJsonObject invalid{{"operation","aclCreate"},{"resource","token"},
            {"properties",QJsonObject{{"SecretID","unsupported"}}}};
        QVERIFY_EXCEPTION_THROWN(consulAclRequest(profile,invalid),std::runtime_error);
        profile.readOnly=true;
        QVERIFY_EXCEPTION_THROWN(consulAclRequest(profile,{{"operation","aclCreate"},{"resource","token"},
            {"properties",QJsonObject{{"Description","owned fixture"}}}}),std::runtime_error);
    }

    void consulCasKeepsBinaryAndUnsignedValuesExact() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Consul;
        profile.database="app/";
        const auto keys=consulKvRequest(profile,{{"operation","keys"}});
        QCOMPARE(keys.path,QByteArray("/v1/kv/app/?keys=true&separator=%2F&consistent"));
        const auto change=consulKvRequest(profile,{{"operation","update"},{"key","app/a?b"},
            {"modifyIndex","18446744073709551615"},{"flags","18446744073709551614"},{"value_b64","AP8="}});
        QCOMPARE(change.method,QByteArray("PUT"));
        QCOMPARE(change.path,QByteArray("/v1/kv/app/a%3Fb?cas=18446744073709551615&flags=18446744073709551614"));
        QCOMPARE(change.body,QByteArray::fromHex("00ff"));
        const auto cancel=cancellation();
        QVERIFY(!decodeConsulKv(change,200,"false",{},cancel).error.isEmpty());
        QCOMPARE(decodeConsulKv(change,200,"true",{},cancel).affectedRows,1);
        QVERIFY(decodeConsulKv(change,200,"null",{},cancel).executionUnknown);
        const auto read=consulKvRequest(profile,{{"operation","list"}});
        const auto result=decodeConsulKv(read,200,R"json([
            {"Key":"app/123","Value":"AP8=","ModifyIndex":18446744073709551615,
             "CreateIndex":9007199254740993,"Flags":18446744073709551614,"LockIndex":0},
            {"Key":"app/456","Value":null,"ModifyIndex":18446744073709551614,
             "CreateIndex":9007199254740993,"Flags":0,"LockIndex":0}
        ])json",{},cancel);
        QCOMPARE(result.cachedRecordKind,CachedRecordKind::ConsulKey);
        QCOMPARE(result.rows.at(0).at(0).toString(),"app/123");
        QCOMPARE(result.rows.at(0).at(1).toByteArray(),QByteArray::fromHex("00ff"));
        QCOMPARE(result.rows.at(0).at(2).toString(),"18446744073709551615");
        QVERIFY(result.rows.at(1).at(1).isNull());
        QCOMPARE(filterCachedResult(result,profile.driver,
            QString::fromUtf8("\"修改索引\" = '18446744073709551615'"),cancel),QVector<int>{0});
        QVERIFY_EXCEPTION_THROWN(consulKvRequest(profile,{{"operation","get"},{"key","app/../x"}}),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(consulKvRequest(profile,{{"operation","delete"},{"key","app/123"},
            {"modifyIndex","1"},{"confirm","app/456"}}),std::runtime_error);
        profile.readOnly=true;
        QVERIFY_EXCEPTION_THROWN(consulKvRequest(profile,{{"operation","create"},{"key","app/123"},{"value","x"}}),std::runtime_error);
    }

    void consulCatalogAndSearchUseBoundedPrefixReads() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Consul;
        profile.database="app/";
        ViewCatalog db;
        db.answer=[](const QString& sql) {
            const auto command=QJsonDocument::fromJson(sql.toUtf8()).object();
            if (command.value("operation")=="keys") return rows({{"app/folder/"},{"app/folder/"},{"app/item"}},{"键"});
            if (command.value("operation")=="scanKeys") return rows({{"app/item"},{"app/name"}},{"键"});
            return rows({{command.value("key").toString(),QByteArray("fixture payload")}},{"键","值"});
        };
        CatalogNode root;
        root.kind="consulKeys";
        root.object="app/";
        const auto catalog=consulKvCatalog(db,root,cancellation());
        QCOMPARE(catalog.nodes.size(),2);
        QCOMPARE(catalog.nodes.at(0).kind,"consulPrefix");
        QCOMPARE(catalog.nodes.at(1).kind,"consulKey");
        DatabaseSearchRequest request;
        request.text="payload";
        request.scope=DatabaseSearchScope::Data;
        int streamed=0;
        const auto search=search_detail::consulObjects(db,profile,request,cancellation(),[&](const auto&) { ++streamed; });
        QCOMPARE(streamed,2);
        QCOMPARE(search.hits.size(),2);
        QCOMPARE(search.hits.front().node.object,"app/item");
        QCOMPARE(search.scanned,2);
        QVERIFY(search.warnings.isEmpty());
    }

    void rabbitMqMessageRequestsScopeTheVhostAndAlwaysRequeue() {
        const auto read=parseRabbitMqMessageCommand(false,{{"resource","messages"},
            {"vhost","team/a"},{"name","jobs/a%2F"},{"confirm","jobs/a%2F"},{"count",20},{"key","owned"}},
            {4,4096,64});
        QCOMPARE(read.path,QByteArray("/api/queues/team%2Fa/jobs%2Fa%252F/get"));
        QCOMPARE(read.body.value("count").toInt(),4);
        QCOMPARE(read.body.value("truncate").toInt(),64);
        QCOMPARE(read.body.value("ackmode").toString(),"ack_requeue_true");
        const auto publish=parseRabbitMqMessageCommand(false,{{"resource","publish"},{"vhost","/"},
            {"name",""},{"key","owned-queue"},{"confirm","amq.default"},{"payload_b64","AP8="}}, {});
        QCOMPARE(publish.path,QByteArray("/api/exchanges/%2F/amq.default/publish"));
        QCOMPARE(publish.body.value("routing_key").toString(),"owned-queue");
        QCOMPARE(publish.body.value("payload").toString(),"AP8=");
        QVERIFY_EXCEPTION_THROWN(parseRabbitMqMessageCommand(true,{{"resource","messages"},{"vhost","/"},
            {"name","owned-queue"},{"confirm","owned-queue"}},{}),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(parseRabbitMqMessageCommand(false,{{"resource","messages"},{"vhost","/"},
            {"name","owned-queue"},{"confirm","owned-queue"},{"ackmode","ack_requeue_false"}},{}),std::runtime_error);
        ConnectionProfile profile;
        profile.driver=DatabaseKind::RabbitMq;
        CatalogNode host;
        host.kind="rabbitVhost";
        host.schema="team/a";
        ViewCatalog db;
        const auto folders=loadCatalog(db,profile,host,cancellation());
        QCOMPARE(folders.nodes.size(),4);
        const auto entry=QJsonDocument::fromJson(previewSql(profile,folders.nodes.last()).toUtf8()).object();
        QCOMPARE(entry.value("resource").toString(),"consumers");
        QCOMPARE(entry.value("vhost").toString(),"team/a");
    }

    void genericJdbcPostgresObjectsRequireMatchingLiveCatalog() {
        using K=DatabaseKind;
        using M=JdbcMetadata;
        const auto cancel=cancellation();
        for (const auto kind:{K::CustomJdbc,K::JdbcX}) {
            ConnectionProfile profile;
            profile.driver=kind;
            profile.database="app";
            CatalogNode scope;
            scope.kind="schema";
            scope.database="app";
            scope.schema="tenant";
            ViewCatalog db;
            QString product="PostgreSQL";
            db.metadata=[&](auto operation,const QString&,const QString&) {
                if (operation!=M::GenericCapabilities) return QueryResult{};
                return rows({{"app","tenant","\"",".","true","false","true",product,"16.9","true","true","false"}},
                    {"CURRENT_CATALOG","CURRENT_SCHEMA","IDENTIFIER_QUOTE","CATALOG_SEPARATOR","CATALOG_FIRST",
                     "CATALOGS_IN_DML","SCHEMAS_IN_DML","PRODUCT_NAME","PRODUCT_VERSION","TRANSACTIONS",
                     "SERIALIZABLE","DRIVER_READ_ONLY"});
            };
            db.answer=[&](const QString& sql) {
                if (sql.startsWith("SET ")) return QueryResult{};
                if (sql.startsWith("SELECT p.proname,p.oid"))
                    return rows({{"calc","55","x integer",""},{"calc","56","x bigint",""}});
                if (sql.startsWith("SELECT pg_catalog.pg_get_functiondef"))
                    return rows({{"CREATE OR REPLACE FUNCTION tenant.calc(x integer) RETURNS integer LANGUAGE sql AS $$ SELECT x; $$",
                                  "47","x integer","f"}});
                if (sql.startsWith("SELECT pg_catalog.current_database"))
                    return rows({{"app","tenant","calc","f","sql",0,true,"SELECT x;"}});
                if (sql.contains("WITH ORDINALITY"))
                    return rows({{1,"x","i","integer","pg_catalog","int4",false,"b",1}});
                if (sql.startsWith("SELECT t.tgname,c.relname"))
                    return rows({{"audit","orders","tenant","D"}});
                if (sql.startsWith("SELECT pg_catalog.pg_get_triggerdef"))
                    return rows({{"CREATE TRIGGER audit BEFORE INSERT ON tenant.orders FOR EACH ROW EXECUTE FUNCTION tenant.audit()"}});
                if (sql.startsWith("SELECT c.relname,t.tgenabled"))
                    return rows({{"orders","D","83","82","tenant","audit","test"}});
                QueryResult missing;
                missing.error="Unexpected SQL "+sql;
                return missing;
            };
            const auto find=[](const CatalogResult& catalog,const QString& wanted) {
                for (const auto& node:catalog.nodes) if (node.kind==wanted) return node;
                return CatalogNode{};
            };
            const auto folders=loadJdbcCatalog(db,profile,scope,cancel);
            const auto functions=find(folders,"functions");
            const auto triggers=find(folders,"triggers");
            QVERIFY(nodeActions(functions,true,kind).contains(NodeAction::NewSource));
            QVERIFY(nodeActions(triggers,true,kind).contains(NodeAction::NewSource));
            const auto directory=loadJdbcCatalog(db,profile,functions,cancel);
            QCOMPARE(directory.nodes.size(),2);
            const auto routine=directory.nodes.front();
            QCOMPARE(routine.key,"55");
            QVERIFY(nodeActions(routine,true,kind).contains(NodeAction::DebugSource));
            const auto definition=readSourceDefinition(db,profile,routine,cancel);
            QVERIFY(definition.creationContext.value("pgGenericJdbc").toBool());
            QCOMPARE(definition.parameters.size(),1);
            QCOMPARE(definition.parameters.front().detail,"IN integer");
            QCOMPARE(postgresRoutineCallSql(definition,{{0,{JdbcRoutineArgumentMode::Value,"7"}}}),
                QString(R"(SELECT * FROM "tenant"."calc"(E'7'::"pg_catalog"."int4");)"));
            QCOMPARE(catalogObjectChangeSql(profile,definition.node,CatalogObjectChange::Drop),
                QString(R"(DROP FUNCTION "tenant"."calc"(x integer) RESTRICT)"));
            const auto trigger=loadJdbcCatalog(db,profile,triggers,cancel).nodes.value(0);
            const auto triggerDefinition=readSourceDefinition(db,profile,trigger,cancel);
            QVERIFY(!triggerDefinition.creationContext.value("enabled").toBool());
            QVERIFY(sourceTemplate(profile,trigger).contains(R"(ON "tenant"."orders")"));
            QCOMPARE(catalogObjectChangeSql(profile,trigger,CatalogObjectChange::Drop),
                QString(R"(DROP TRIGGER "audit" ON "tenant"."orders" RESTRICT)"));
            auto wrong=routine;
            wrong.database="other";
            QVERIFY_THROWS_EXCEPTION(std::runtime_error,readSourceDefinition(db,profile,wrong,cancel));
            product="H2";
            QVERIFY_THROWS_EXCEPTION(std::runtime_error,readSourceDefinition(db,profile,routine,cancel));
            const auto fallback=loadJdbcCatalog(db,profile,scope,cancel);
            QVERIFY(std::none_of(fallback.nodes.cbegin(),fallback.nodes.cend(),
                [](const auto& node){ return node.kind=="triggers"; }));
        }
    }

    void genericJdbcOrdinaryViewCatalogAndStatements() {
        using K=DatabaseKind;
        using M=JdbcMetadata;
        for (const auto driver:{K::CustomJdbc,K::JdbcX}) {
            for (const auto engine:{K::PostgreSQL,K::H2,K::HsqlDb}) {
                ConnectionProfile profile;
                profile.driver=driver;
                const auto product=engine==K::PostgreSQL ? "PostgreSQL" : engine==K::H2 ? "H2" : "HSQL Database Engine";
                const auto version=engine==K::PostgreSQL ? "16.9" : engine==K::H2 ? "2.3.232" : "2.7.4";
                ViewCatalog fixture;
                fixture.metadata=[=](M kind,const QString&,const QString&) {
                    if (kind==M::GenericCapabilities)
                        return rows({{"app","tenant","\"",".","true","false","true",product,version,"true","true","false"}},
                            {"CURRENT_CATALOG","CURRENT_SCHEMA","IDENTIFIER_QUOTE","CATALOG_SEPARATOR","CATALOG_FIRST",
                             "CATALOGS_IN_DML","SCHEMAS_IN_DML","PRODUCT_NAME","PRODUCT_VERSION","TRANSACTIONS",
                             "SERIALIZABLE","DRIVER_READ_ONLY"});
                    if (kind==M::GenericRelations)
                        return rows({{"app","tenant","owned.view","VIEW","fixture"}},
                            {"TABLE_CAT","TABLE_SCHEM","TABLE_NAME","TABLE_TYPE","REMARKS"});
                    return QueryResult{};
                };
                fixture.answer=[=](const QString& sql) {
                    if (sql.contains("TABLE_NAME,TABLE_TYPE,TABLE_CLASS"))
                        return rows({{"owned.view","VIEW","org.h2.table.TableView","fixture"},
                                     {"mv","VIEW","org.h2.table.MaterializedView","other"},
                                     {"mv$1","BASE TABLE","org.h2.mvstore.db.MVTable","internal"}});
                    if (sql.startsWith("SET ")) return QueryResult{};
                    if (sql.contains("c.relkind='v'"))
                        return rows({{QString("59")}});
                    if (sql.startsWith("SELECT t.TABLE_NAME"))
                        return rows({{"owned.view"}});
                    if (sql.contains("pg_get_viewdef")) return rows({{"SELECT 1 AS v"}});
                    if (sql.contains("unnest(c.reloptions)")) return rows({{"security_barrier=true"}});
                    if (sql.contains("attname") || sql.contains("SELECT COLUMN_NAME"))
                        return rows({{"v"}});
                    if (sql.contains("SELECT VIEW_DEFINITION"))
                        return rows({{"SELECT 1 AS v","NONE"}});
                    QueryResult error;
                    error.error="Unexpected SQL: "+sql;
                    return error;
                };
                CatalogNode scope;
                scope.kind="schema";
                scope.database="app";
                scope.schema="tenant";
                const auto token=cancellation();
                const auto folders=loadJdbcCatalog(fixture,profile,scope,token);
                const auto folder=*std::find_if(folders.nodes.cbegin(),folders.nodes.cend(),
                    [](const auto& node){return node.kind=="views";});
                QVERIFY(nodeActions(folder,true,driver).contains(NodeAction::NewSource));
                const auto directory=loadJdbcCatalog(fixture,profile,folder,token);
                QCOMPARE(directory.nodes.size(),1);
                const auto target=directory.nodes.constFirst();
                QCOMPARE(genericJdbcViewDialect(target),engine);
                QVERIFY(supportsSourceDesign(driver,target));
                QVERIFY(nodeActions(target,true,driver).contains(NodeAction::EditSource));
                QVERIFY(nodeActions(target,true,driver).contains(NodeAction::DropSource));
                const auto definition=readSourceDefinition(fixture,profile,target,token);
                QVERIFY(definition.sql.contains("SELECT 1 AS v"));
                if (engine==K::PostgreSQL) {
                    QCOMPARE(definition.node.key,"59");
                    QVERIFY(definition.sql.contains("security_barrier=true"));
                }
                const QString name="\"tenant\".\"owned.view\"";
                QCOMPARE(genericJdbcViewSaveSql(target,sourceTemplate(profile,target),false),
                    "CREATE VIEW "+name+" AS\nSELECT 1 AS id;");
                const auto replace=genericJdbcViewSaveSql(target,definition.sql,true);
                QVERIFY(replace.startsWith((engine==K::HsqlDb ? QString("ALTER VIEW ") : QString("CREATE OR REPLACE VIEW "))+name));
                QCOMPARE(catalogObjectChangeSql(profile,target,CatalogObjectChange::Drop),
                    "DROP VIEW "+name+" RESTRICT");
                QVERIFY_THROWS_EXCEPTION(std::runtime_error,genericJdbcViewSaveSql(target,
                    "CREATE MATERIALIZED VIEW "+name+" AS SELECT 1",true));
                QVERIFY_THROWS_EXCEPTION(std::runtime_error,genericJdbcViewSaveSql(target,
                    "CREATE VIEW "+name+" AS SELECT 1; DROP VIEW "+name,true));
                QVERIFY_THROWS_EXCEPTION(std::runtime_error,genericJdbcViewSaveSql(target,
                    "CREATE VIEW \"other\".\"owned.view\" AS SELECT 1",true));
                auto wrong=target;
                wrong.database="other";
                QVERIFY_THROWS_EXCEPTION(std::runtime_error,readSourceDefinition(fixture,profile,wrong,token));
                wrong=target;
                wrong.tableProperties.clear();
                QVERIFY(!nodeActions(wrong,true,driver).contains(NodeAction::DropSource));
                if (engine==K::H2) {
                    auto m=folder;
                    m.kind="materializedViews";
                    const auto mv=loadJdbcCatalog(fixture,profile,m,token);
                    QCOMPARE(mv.nodes.size(),1);
                    QCOMPARE(mv.nodes.front().object,"mv");
                    QVERIFY(!nodeActions(mv.nodes.front(),true,driver).contains(NodeAction::EditSource));
                }
            }
        }
    }

    void genericJdbcMetadataUsesExactCatalogAndSchema() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::CustomJdbc;
        ViewCatalog db;
        db.metadata=[](JdbcMetadata kind,const QString& schema,const QString& object) {
            using M=JdbcMetadata;
            if (kind==M::GenericCapabilities)
                return rows({{"app","tenant","\"",".","true","true","true","PostgreSQL","true","true","false"}},
                    {"CURRENT_CATALOG","CURRENT_SCHEMA","IDENTIFIER_QUOTE","CATALOG_SEPARATOR","CATALOG_FIRST",
                     "CATALOGS_IN_DML","SCHEMAS_IN_DML","PRODUCT_NAME","TRANSACTIONS","SERIALIZABLE","DRIVER_READ_ONLY"});
            if (kind==M::GenericSchemas)
                return rows({{"other","tenant"},{"app","tenant"},{"app","tenant"}},
                    {"TABLE_CATALOG","TABLE_SCHEM"});
            if (kind==M::GenericRelations && schema=="tenant")
                return rows({{"other","tenant","Order","TABLE","other catalog"},
                    {"app","archive","Order","TABLE","other schema"},
                    {"app","tenant","Order","TABLE","owned table"},
                    {"app","tenant","Other","VIEW","other relation"}},
                    {"TABLE_CAT","TABLE_SCHEM","TABLE_NAME","TABLE_TYPE","REMARKS"});
            if (kind==M::GenericColumns && schema=="tenant" && object=="Order")
                return rows({{"app","archive","Order","wrong",4,"INTEGER",1,0},
                    {"app","tenant","Order","label",12,"VARCHAR",2,1},
                    {"app","tenant","Order","id",4,"INTEGER",1,0}},
                    {"TABLE_CAT","TABLE_SCHEM","TABLE_NAME","COLUMN_NAME","DATA_TYPE","TYPE_NAME","ORDINAL_POSITION","NULLABLE"});
            if (kind==M::GenericPrimaryKeys && schema=="tenant" && object=="Order")
                return rows({{"app","tenant","Order","id",1,"order_pk"}},
                    {"TABLE_CAT","TABLE_SCHEM","TABLE_NAME","COLUMN_NAME","KEY_SEQ","PK_NAME"});
            return QueryResult{};
        };
        const auto token=cancellation();
        const auto root=loadJdbcCatalog(db,profile,{},token);
        QCOMPARE(root.nodes.size(),1);
        QCOMPARE(root.nodes.first().database,QString("app"));
        auto scope=root.nodes.first();
        scope.kind="tables";
        const auto relations=loadJdbcCatalog(db,profile,scope,token);
        QCOMPARE(relations.nodes.size(),1);
        const auto relation=relations.nodes.first();
        QCOMPARE(relation.object,QString("Order"));
        const auto table=readGenericJdbcTable(db,relation,token);
        QCOMPARE(table.columns.size(),2);
        QCOMPARE(table.columns[0].name,QString("id"));
        QCOMPARE(table.columns[0].primaryKey,1);
        QCOMPARE(table.columns[1].name,QString("label"));
        QCOMPARE(table.node.tableProperties.value("jdbcColumnTypes").toList(),QVariantList({4,12}));
        const auto capabilities=readGenericJdbcNames(db,token);
        QCOMPARE(capabilities.relation(relation),QString("\"app\".\"tenant\".\"Order\""));
        QCOMPARE(capabilities.identifier("field\"with quote"),QString("\"field\"\"with quote\""));
        auto other=relation;
        other.database="other";
        QVERIFY_EXCEPTION_THROWN(capabilities.relation(other),std::runtime_error);
        const auto details=readCatalogObjectDetails(db,profile,relation,token);
        QVERIFY2(details.error.isEmpty(),qPrintable(details.error));
        QVERIFY(details.properties.contains({"字段数","2"}));
        QVERIFY(nodeActions(relation,true,profile.driver).contains(NodeAction::Preview));
        QVERIFY(!nodeActions(relation,true,profile.driver).contains(NodeAction::DropTable));
        profile.driver=DatabaseKind::JdbcX;
        QCOMPARE(loadJdbcCatalog(db,profile,scope,token).nodes.size(),1);
        QVERIFY(supportsCachedSqlWhere(profile.driver));
        QVERIFY(db.statements.isEmpty());
    }

    void salesforceQueriesUseTheDetectedApiAndTrustedLocators() {
        const auto api=salesforceApiPath("API-68.0");
        QCOMPARE(api,QByteArray("/services/data/v68.0"));
        QCOMPARE(salesforceQueryPath(api,"SELECT Id FROM Contact"),
            QByteArray("/services/data/v68.0/query?q=SELECT%20Id%20FROM%20Contact"));
        QCOMPARE(salesforceQueryPath(api,"SELECT Id FROM Account",false,true),
            QByteArray("/services/data/v68.0/queryAll?q=SELECT%20Id%20FROM%20Account"));
        QCOMPARE(salesforceNextPath(api,"/services/data/v68.0/query/01gFixture-4000"),
            QByteArray("/services/data/v68.0/query/01gFixture-4000"));
        QVERIFY_EXCEPTION_THROWN(salesforceNextPath(api,"//other.example/services/data/v68.0/query/fake"),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(salesforceNextPath(api,"/services/data/v67.0/query/01gFixture-4000"),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(salesforceDescribePath(api,"Account/../Contact"),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(salesforceQueryPath(api,"UPDATE Contact"),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(salesforceQueryPath(api,"SELECT Id FROM Account",true,true),std::runtime_error);
    }

    void mqttCommandsAndFramesPreserveBinary() {
        QVERIFY(mqttTopicMatches("events/#","events"));
        QVERIFY(mqttTopicMatches("events/+/done","events//done"));
        QVERIFY(!mqttTopicMatches("#","$SYS/broker"));
        QVERIFY(mqttTopicMatches("$SYS/#","$SYS/broker"));
        QVERIFY(!mqttTopicMatches("events/#/done","events/one/done"));
        QVERIFY_EXCEPTION_THROWN(parseMqttCommand(false,{{"operation","subscribe"},{"filter","$share/group/#"}}),std::runtime_error);
        const auto binary=QByteArray::fromHex("00ff");
        const auto msg=parseMqttPublication(0x3b,mqttField("events/new")+QByteArray::fromHex("aabb")+binary);
        QVERIFY(msg.duplicate && msg.retained);
        QCOMPARE(msg.id,quint16(0xaabb));
        QCOMPARE(msg.payload,binary);
        const auto publish=parseMqttCommand(false,{{"operation","publish"},{"topic","events/new"},
            {"confirm","events/new"},{"body_b64","AP8="}});
        QCOMPARE(publish.payload,binary);
        QVERIFY_EXCEPTION_THROWN(parseMqttCommand(true,{{"operation","publish"},{"topic","events/new"},
            {"confirm","events/new"},{"body","fixture"}}),std::runtime_error);
    }

    void pubSubCommandsScopeProjectAndPreserveBinary() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::PubSub;
        profile.database="fixture-project";
        QCOMPARE(pubSubResourcePath(profile,"owned%events",true),QByteArray("/v1/projects/fixture-project/topics/owned%25events"));
        QVERIFY_EXCEPTION_THROWN(pubSubResourcePath(profile,"projects/other-project/topics/test",true),std::runtime_error);
        const auto read=parsePubSubCommand(profile,{{"operation","subscribe"},{"resource","owned-events"},
            {"confirm","owned-events"},{"count",20}}, {3,4096,256});
        QVERIFY(read.ephemeral);
        QCOMPARE(read.body.value("maxMessages").toInt(),3);
        const QJsonObject publish{{"operation","publish"},{"resource","owned-events"},{"confirm","owned-events"},
            {"body_b64","AP8="},{"attributes",QJsonObject{{"fixture","value"}}}};
        const auto request=parsePubSubCommand(profile,publish,{});
        QCOMPARE(request.body.value("messages").toArray().first().toObject().value("data").toString(),"AP8=");
        profile.readOnly=true;
        QVERIFY_EXCEPTION_THROWN(parsePubSubCommand(profile,publish,{}),std::runtime_error);
    }

    void serviceBusMessageCommandsKeepManagementAndDataCredentialsSeparate() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::ServiceBus;
        profile.host="management.azure.com";
        profile.database="00000000-0000-0000-0000-000000000000/resource/fixture-servicebus";
        profile.readOnly=true;
        const auto read=serviceBusMessageCommand(profile,{{"operation","peek"},{"topic","events"},
            {"subscription","fixture"},{"fromSequence","9007199254740993"},{"count",20}}, {5,4096,256});
        QCOMPARE(read.value("Host").toString(),"fixture-servicebus.servicebus.windows.net");
        QCOMPARE(read.value("FromSequence").toString(),"9007199254740993");
        QCOMPARE(read.value("Count").toInt(),5);
        QVERIFY(!read.contains("Token"));
        QVERIFY_EXCEPTION_THROWN(serviceBusMessageCommand(profile,{{"operation","peek"},{"topic","events"},
            {"fromSequence","0"}},{}),std::runtime_error);
        const QJsonObject publish{{"operation","publish"},{"queue","jobs"},{"body_b64","AP8="},
            {"confirm","jobs"},{"messageId","fixture-1"}};
        QVERIFY_EXCEPTION_THROWN(serviceBusMessageCommand(profile,publish,{}),std::runtime_error);
        profile.readOnly=false;
        const auto write=serviceBusMessageCommand(profile,publish,{});
        QCOMPARE(write.value("Body").toString(),"AP8=");
        QCOMPARE(write.value("MessageID").toString(),"fixture-1");
    }

    void sqsRequestsUseTheConfiguredEndpointAndZeroVisibility() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Sqs;
        profile.host="sqs.us-east-1.amazonaws.com";
        profile.port=443;
        const QString queue="https://sqs.us-east-1.amazonaws.com/123456789012/jobs.fifo";
        const QJsonObject preview{{"operation","subscribe"},{"resource",queue},{"confirm","jobs.fifo"},
            {"count",10},{"messageId","known-id"}};
        const auto read=parseSqsMessageCommand(profile,preview,{4,4096,256});
        QCOMPARE(read.request.value("QueueUrl").toString(),queue);
        QCOMPARE(read.request.value("VisibilityTimeout").toInt(-1),0);
        QCOMPARE(read.request.value("WaitTimeSeconds").toInt(),10);
        QCOMPARE(read.request.value("MaxNumberOfMessages").toInt(),4);
        QCOMPARE(read.messageId,"known-id");
        QVERIFY_EXCEPTION_THROWN(sqsQueueUrl(profile,"https://other.example/123456789012/jobs.fifo"),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(sqsQueueUrl(profile,queue+"?redirect=1"),std::runtime_error);
        const QJsonObject publish{{"operation","publish"},{"resource",queue},{"confirm","jobs.fifo"},
            {"body","测试"},{"groupId","owned"},{"deduplicationId","dedup-1"}};
        const auto write=parseSqsMessageCommand(profile,publish,{});
        QCOMPARE(write.request.value("MessageGroupId").toString(),"owned");
        QCOMPARE(write.request.value("MessageDeduplicationId").toString(),"dedup-1");
        auto malformed=publish;
        malformed["delay"]=0;
        QVERIFY_EXCEPTION_THROWN(parseSqsMessageCommand(profile,malformed,{}),std::runtime_error);
        profile.readOnly=true;
        QVERIFY_EXCEPTION_THROWN(parseSqsMessageCommand(profile,preview,{}),std::runtime_error);
    }

    void artemisCommandsUseExactManagementTargets() {
        const auto browse=parseArtemisCommand(true,{{"operation","browse"},{"resource","owned/jobs"},
            {"messageId","ID:one'two"},{"page",2},{"count",20}}, {4,4096,256});
        QCOMPARE(browse.page,2);
        QCOMPARE(browse.count,4);
        QCOMPARE(browse.filter,"AMQUserID = 'ID:one''two'");
        QCOMPARE(artemisQueueMBean("0.0.0.0","a*","ANYCAST","queue,\"b?"),
            QString("org.apache.activemq.artemis:broker=\"0.0.0.0\",component=addresses,address=\"a\\*\","
                    "subcomponent=queues,routing-type=\"anycast\",queue=\"queue,\\\"b\\?\""));
        const QJsonObject write{{"operation","publish"},{"resource","owned/jobs"},{"confirm","owned/jobs"},
            {"body_b64","AP8="}};
        QVERIFY(parseArtemisCommand(false,write,{}).binary);
        QVERIFY_EXCEPTION_THROWN(parseArtemisCommand(true,write,{}),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(parseArtemisCommand(false,{{"operation","subscribe"},{"address","a::q"},{"confirm","a::q"}},{}),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(parseArtemisCommand(false,{{"operation","publish"},{"resource","jobs"},{"confirm","jobs"},
            {"body","fixture"},{"password","unexpected"}},{}),std::runtime_error);
    }

    void jetStreamCommandsPreserveSubjectsAndIntegerSequences() {
        QVERIFY(natsSubjectMatches("orders.*","orders.created"));
        QVERIFY(natsSubjectMatches("orders.>","orders.line.created"));
        QVERIFY(!natsSubjectMatches("orders.>","orders"));
        QVERIFY(!natsSubjectMatches("orders.*","orders.line.created"));
        QVERIFY(!natsSubjectMatches("orders.*","prefix.orders.created"));
        const auto follow=parseNatsMessageCommand(true,{{"operation","follow"},{"stream","ORDERS"},
            {"subject","orders.created"},{"sequence","9007199254740993"},{"seconds",3}});
        QCOMPARE(follow.sequence,9007199254740993ULL);
        QCOMPARE(natsMessageGetBody(follow.sequence,follow.subject),
            QByteArray(R"({"seq":9007199254740993,"next_by_subj":"orders.created"})"));
        const auto message=parseNatsStoredMessage(
            R"({"message":{"subject":"orders.created","seq":9007199254740993,"hdrs":"Tg==","data":"AP8="}})");
        QVERIFY(message);
        QCOMPARE(message->sequence,follow.sequence);
        QCOMPARE(message->body,QByteArray::fromHex("00ff"));
        QCOMPARE(message->headers,QByteArray("N"));
        const auto empty=parseNatsStoredMessage(R"({"message":{"subject":"orders.created","seq":2}})");
        QVERIFY(empty && empty->body.isEmpty());
        const auto maximum=parseNatsStoredMessage(R"({"message":{"subject":"orders.created","seq":18446744073709551615}})");
        QVERIFY(maximum);
        QCOMPARE(maximum->sequence,18446744073709551615ULL);
        QVERIFY(!parseNatsStoredMessage(R"({"error":{"err_code":10037}})"));
        QVERIFY_EXCEPTION_THROWN(parseNatsStoredMessage(R"({"message":{"subject":"a","seq":0}})"),std::runtime_error);
        const QJsonObject publish{{"operation","publish"},{"stream","ORDERS"},{"subject","orders.created"},
            {"data_b64","AP8="},{"confirm","orders.created"},{"messageId","fixture-1"}};
        QCOMPARE(parseNatsMessageCommand(false,publish).payload,QByteArray::fromHex("00ff"));
        QVERIFY_EXCEPTION_THROWN(parseNatsMessageCommand(true,publish),std::runtime_error);
    }

    void rabbitMqStreamFramesPreserveOffsetsAndBinaryBodies() {
        const auto sub=parseRabbitMqMessageCommand(true,{{"resource","subscribe"},{"name","my/stream"},
            {"vhost","/team"},{"offset","offset=9007199254740993"},{"count",4}}, {});
        QCOMPARE(sub.path,QByteArray("/api/queues/%2Fteam/my%2Fstream"));
        QCOMPARE(sub.streamOffset,QByteArray("offset=9007199254740993"));
        QCOMPARE(native::rabbitMqStreamDestination("my/stream"),QByteArray("/amq/queue/my%2Fstream"));
        QVERIFY_EXCEPTION_THROWN(native::rabbitMqStreamDestination("my%2Fstream"),std::runtime_error);
        auto bytes=QByteArray("\r\nMESSAGE\r\nsubscription:navidog\r\nx-stream-offset:9007199254740993\r\n"
            "destination:/queue/my\\cstream\r\ncontent-length:3\r\n\r\n")+QByteArray("a\0",2);
        QVERIFY(!native::takeStompFrame(bytes));
        bytes+=QByteArray("b\0\n",3);
        const auto message=native::takeStompFrame(bytes);
        QVERIFY(message);
        QCOMPARE(message->headers.value("destination"),QByteArray("/queue/my:stream"));
        QCOMPARE(message->headers.value("x-stream-offset"),QByteArray("9007199254740993"));
        QCOMPARE(message->body,QByteArray("a\0b",3));
        QVERIFY(!native::takeStompFrame(bytes));
        QVERIFY(bytes.isEmpty());
    }

    void rocketMqCommandsPreserveQueueScopeAndIntegerOffsets() {
        const auto publish=parseRocketMqMessageCommand(false,{{"op","publish"},{"topic","owned-events"},
            {"confirm","owned-events"},{"broker","broker-a"},{"queue",2},{"body_b64","AP8="},{"key","route"}});
        QCOMPARE(publish.payload,QByteArray::fromHex("00ff"));
        QCOMPARE(publish.queue,2);
        QCOMPARE(publish.broker,"broker-a");
        QVERIFY_EXCEPTION_THROWN(parseRocketMqMessageCommand(true,{{"op","publish"},{"topic","owned-events"},
            {"confirm","owned-events"},{"broker","broker-a"},{"queue",2},{"body","fixture"}}),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(parseRocketMqMessageCommand(false,{{"op","publish"},{"topic","%RETRY%group"},
            {"confirm","%RETRY%group"},{"broker","broker-a"},{"queue",2},{"body","fixture"}}),std::runtime_error);
        const auto follow=parseRocketMqMessageCommand(false,{{"op","follow"},{"topic","owned-events"},
            {"broker","broker-a"},{"queue",2},{"offset","9007199254740993"},{"seconds",3}});
        QCOMPARE(follow.offset,9007199254740993LL);
        QCOMPARE(follow.seconds,3);
        QVERIFY_EXCEPTION_THROWN(parseRocketMqMessageCommand(false,{{"op","follow"},{"topic","owned-events"},
            {"broker","broker-a"},{"queue",2},{"group","existing-group"}}),std::runtime_error);
        ConnectionProfile profile;
        profile.driver=DatabaseKind::RocketMq;
        CatalogNode folder;
        folder.kind="rocketOffsets";
        folder.object="owned-events";
        ViewCatalog db;
        db.answer=[](const QString&) { return rows({{"broker-a","owned-events",2,42,50}}); };
        const auto catalog=loadCatalog(db,profile,folder,cancellation());
        QCOMPARE(catalog.nodes.size(),1);
        const auto command=parseRocketMqMessageCommand(false,
            QJsonDocument::fromJson(previewSql(profile,catalog.nodes.front()).toUtf8()).object());
        QCOMPARE(command.queue,2);
        QCOMPARE(command.topic,"owned-events");
        QCOMPARE(command.offset,-1);
    }

    void pulsarUsesScopedPathsAndRequiresExactPublishTarget() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Pulsar;
        const auto publish=parsePulsarCommand(profile,{{"operation","publish"},
            {"topic","persistent://team/prod/a + b-partition-3"},{"confirm","persistent://team/prod/a + b-partition-3"},
            {"payload_b64","AP8="},{"key","route"}});
        QCOMPARE(publish.httpPath,QByteArray("/admin/v2/persistent/team/prod/a%20%2B%20b/partitions"));
        QCOMPARE(publish.socketPath,QByteArray("/ws/v2/producer/persistent/team/prod/a%20%2B%20b-partition-3"));
        QCOMPARE(publish.payload,QByteArray::fromHex("00ff"));
        QVERIFY(publish.partition && *publish.partition==3);
        const auto read=parsePulsarCommand(profile,{{"operation","read"},{"topic","persistent://team/prod/a"},
            {"messageId","+/8="},{"seconds",2}});
        QCOMPARE(read.start,"+/8=");
        QCOMPARE(read.seconds,2);
        QVERIFY_EXCEPTION_THROWN(parsePulsarCommand(profile,{{"operation","namespaces"},{"tenant","../other"}}),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(parsePulsarCommand(profile,{{"operation","publish"},
            {"topic","persistent://team/prod/a"},{"confirm","persistent://other/prod/a"},{"payload","owned"}}),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(parsePulsarCommand(profile,{{"operation","read"},
            {"topic","non-persistent://team/prod/a"},{"messageId","earliest"}}),std::runtime_error);
        profile.readOnly=true;
        QVERIFY_EXCEPTION_THROWN(parsePulsarCommand(profile,{{"operation","publish"},
            {"topic","persistent://team/prod/a"},{"confirm","persistent://team/prod/a"},{"payload","owned"}}),std::runtime_error);
        CatalogNode subscription;
        subscription.kind="pulsarSubscription";
        subscription.object="persistent://team/prod/a";
        subscription.key="consumer-a";
        const auto info=parsePulsarCommand(profile,QJsonDocument::fromJson(previewSql(profile,subscription).toUtf8()).object());
        QCOMPARE(info.subscription,"consumer-a");
        QCOMPARE(info.httpPath,QByteArray("/admin/v2/persistent/team/prod/a/subscriptions"));
    }

    void kafkaMessageCommandsPreserveOffsetsAndBytes() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Kafka;
        const auto preview=parseKafkaCommand(profile,
            R"({"operation":"preview","topic":"owned.events","partition":0,"offset":"9007199254740993","key_b64":"AP8="})");
        QCOMPARE(preview.offset,9007199254740993LL);
        QVERIFY(preview.key);
        QCOMPARE(*preview.key,QByteArray::fromHex("00ff"));
        const auto tombstone=parseKafkaCommand(profile,
            R"({"operation":"publish","topic":"owned.events","confirm":"owned.events","value":null,"key":""})");
        QVERIFY(!tombstone.value);
        QVERIFY(tombstone.key);
        QVERIFY(tombstone.key->isEmpty());
        const auto empty=parseKafkaCommand(profile,
            R"({"operation":"publish","topic":"owned.events","confirm":"owned.events","value_b64":""})");
        QVERIFY(empty.value);
        QVERIFY(empty.value->isEmpty());
        const auto subscription=parseKafkaCommand(profile,
            R"({"operation":"subscribe","topic":"owned.events","from":"latest","seconds":3})");
        QVERIFY(subscription.latest);
        QCOMPARE(subscription.seconds,3);
        QVERIFY_EXCEPTION_THROWN(parseKafkaCommand(profile,
            R"({"operation":"subscribe","topic":"owned.events","group":"production"})"),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(parseKafkaCommand(profile,
            R"({"operation":"publish","topic":"owned.events","confirm":"other.events","value":"test"})"),std::runtime_error);
        profile.readOnly=true;
        QVERIFY_EXCEPTION_THROWN(parseKafkaCommand(profile,
            R"({"operation":"publish","topic":"owned.events","confirm":"owned.events","value":"test"})"),std::runtime_error);
    }

    void kafkaCachedMessageFilterKeepsOffsetsAndBinaryKeysExact() {
        auto result=rows({{qlonglong(9007199254740993LL),QByteArray::fromHex("00ff")},
                          {qlonglong(9007199254740992LL),QByteArray("other")}},
                         {"Offset","键"});
        QCOMPARE(filterCachedResult(result,DatabaseKind::Kafka,
                 R"("Offset" = 9007199254740993 AND hex("键") = '00FF')",cancellation()),QVector<int>{0});
    }

    void kafkaPartitionCatalogOpensOffsetPreview() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Kafka;
        ViewCatalog db;
        db.answer=[](const QString&) { return rows({{2,1,"1","1"}},{"Partition","Leader","副本","同步副本"}); };
        CatalogNode topic;
        topic.kind="kafkaTopic";
        topic.name=topic.object="owned.events";
        const auto catalog=loadCatalog(db,profile,topic,cancellation());
        QVERIFY2(catalog.error.isEmpty(),qPrintable(catalog.error));
        QCOMPARE(catalog.nodes.size(),1);
        const auto& partition=catalog.nodes.front();
        QCOMPARE(partition.kind,"kafkaPartition");
        QCOMPARE(partition.object,"owned.events");
        const auto command=parseKafkaCommand(profile,previewSql(profile,partition));
        QCOMPARE(command.partition,2);
        QCOMPARE(command.offset,-1);
        QVERIFY(nodeActions(partition.kind,true,profile.driver).contains(NodeAction::KafkaCommands));
    }

    void zooKeeperRequiresExactVersionsAndPreservesPayloadEncoding() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::ZooKeeper;
        profile.database="/app";
        const auto read=parseZooKeeperCommand(profile,"{\"operation\":\"children\"}");
        QCOMPARE(read.path,"/app");
        const auto change=parseZooKeeperCommand(profile,"{\"operation\":\"set\",\"path\":\"/app/owned\","
            "\"version\":0,\"creation_zxid\":\"9007199254740993\",\"data_b64\":\"AP8=\"}");
        QVERIFY(change.writes);
        QCOMPARE(change.version,0);
        QVERIFY(change.creationZxid && *change.creationZxid==9007199254740993LL);
        QCOMPARE(change.data,QByteArray::fromHex("00ff"));
        const auto nil=parseZooKeeperCommand(profile,"{\"operation\":\"set\",\"path\":\"/app/owned\",\"version\":1,\"data\":null}");
        QVERIFY(nil.nullData);
        const auto acl=parseZooKeeperCommand(profile,"{\"operation\":\"setAcl\",\"path\":\"/app/owned\","
            "\"version\":2,\"confirm\":\"/app/owned\",\"acl\":[{\"scheme\":\"world\",\"id\":\"anyone\",\"permissions\":1}]}");
        QCOMPARE(acl.acl.size(),1);
        QCOMPARE(acl.acl.first().permissions,1);
        QVERIFY_EXCEPTION_THROWN(parseZooKeeperCommand(profile,"{\"operation\":\"delete\",\"path\":\"/app/owned\","
            "\"version\":-1,\"confirm\":\"/app/owned\"}"),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(parseZooKeeperCommand(profile,"{\"operation\":\"create\",\"path\":\"/app/../owned\"}"),std::runtime_error);
        profile.readOnly=true;
        QVERIFY_EXCEPTION_THROWN(parseZooKeeperCommand(profile,"{\"operation\":\"create\",\"path\":\"/app/owned\"}"),std::runtime_error);
    }

    void zooKeeperSearchOmitsSystemNodesAndStreamsBinaryMatches() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::ZooKeeper;
        DatabaseSearchRequest request;
        request.text="00ff";
        request.scope=DatabaseSearchScope::Data;
        request.excludeSystemObjects=true;
        ViewCatalog db;
        int streamed=0;
        db.answer=[&](const QString& sql) {
            const auto command=QJsonDocument::fromJson(sql.toUtf8()).object();
            const auto path=command.value("path").toString();
            if (path=="/zookeeper") throw std::runtime_error("system node visited");
            if (command.value("operation")=="children") return rows({{"app"},{"zookeeper"}},{"节点"});
            if (path=="/") return rows({{"/",QByteArray{},0,2}},{"路径","数据","版本","子节点数"});
            return rows({{path,QByteArray::fromHex("00ff"),1,0}},{"路径","数据","版本","子节点数"});
        };
        const auto result=search_detail::zooKeeperObjects(db,profile,request,cancellation(),[&](const auto&) { ++streamed; });
        QCOMPARE(streamed,1);
        QCOMPARE(result.hits.size(),1);
        QCOMPARE(result.hits.first().node.object,"/app");
        QCOMPARE(result.scanned,2);
        QVERIFY(result.warnings.isEmpty());
    }

    void etcdV2KeepsFormEncodingAndEmptyDirectoryGuard() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::EtcdV2;
        const auto put=etcdV2Mutation(profile,{{"operation","update"},{"key","/settings/branch +%"},
            {"value","c+d&x=1"},{"expected_revision","9007199254740993"},{"ttl","300"}});
        QCOMPARE(put.method,"PUT");
        QCOMPARE(put.path,"/v2/keys/settings/branch%20%2B%25");
        QCOMPARE(put.body,"prevIndex=9007199254740993&value=c%2Bd%26x%3D1&ttl=300");
        const auto folder=etcdV2Mutation(profile,{{"operation","createDirectory"},{"key","/settings/new"}});
        QCOMPARE(folder.body,"prevExist=false&dir=true");
        const auto exact=etcdV2Mutation(profile,{{"operation","delete"},{"key","/settings/old"},
            {"expected_revision","9007199254740993"},{"confirm","/settings/old"}});
        QCOMPARE(exact.path,"/v2/keys/settings/old?prevIndex=9007199254740993");
        const auto remove=etcdV2Mutation(profile,{{"operation","deleteDirectory"},{"key","/settings/old"},{"confirm","/settings/old"}});
        QCOMPARE(remove.path,"/v2/keys/settings/old?dir=true");
        QVERIFY(!remove.path.contains("recursive"));
        QVERIFY(decodeEtcdV2Mutation(remove,{{"errorCode",108}},{}).error.contains("子项"));
        QVERIFY_EXCEPTION_THROWN(etcdV2Mutation(profile,{{"operation","deleteDirectory"},{"key","/"},{"confirm","/"}}),std::runtime_error);
    }

    void etcdV2SearchTraversesDirectoriesAndStreamsScopedResults() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::EtcdV2;
        profile.database="/other";
        DatabaseSearchRequest request;
        request.schema="/app";
        request.text="need";
        request.scope=DatabaseSearchScope::ObjectNames | DatabaseSearchScope::Data;
        request.objectKinds={"etcdKey","etcdDirectory"};
        ViewCatalog db;
        int progress=0;
        QStringList paths;
        db.answer=[&](const auto& sql) {
            const auto command=QJsonDocument::fromJson(sql.toUtf8()).object();
            const auto path=command.value("prefix").toString();
            paths << path;
            if (path=="/app") return rows({{"/app/need-folder",QString{},true},
                {"/app/setting","the value is needed",false},{"/other/no","need",false}});
            if (progress!=2) throw std::runtime_error("matches were not streamed before descending");
            return rows({{"/app/need-folder/child","need",false}});
        };
        const auto result=search_detail::etcdObjects(db,profile,request,cancellation(),[&](const auto&) { ++progress; });
        QCOMPARE(paths,(QStringList{"/app","/app/need-folder"}));
        QCOMPARE(result.hits.size(),3);
        QCOMPARE(progress,3);
        QCOMPARE(result.hits.first().node.kind,"etcdDirectory");
        QCOMPARE(result.hits.last().node.object,"/app/need-folder/child");
    }

    void etcdV3WritesCompareExactKeysAndRevisions() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Etcd;
        const auto key=QByteArray::fromHex("0061ff");
        auto command=etcdKeySelector(key);
        command["operation"]="create";
        command["value_b64"]="AP8=";
        auto create=etcdV3Mutation(profile,command);
        const auto compare=create.transaction.value("compare").toArray().first().toObject();
        const auto put=create.transaction.value("success").toArray().first().toObject().value("request_put").toObject();
        QCOMPARE(compare.value("target").toString(),"VERSION");
        QCOMPARE(compare.value("version").toString(),"0");
        QCOMPARE(put.value("key").toString(),QString::fromLatin1(key.toBase64()));
        QCOMPARE(put.value("value").toString(),"AP8=");
        command["operation"]="update";
        command["expected_revision"]="9007199254740993";
        const auto update=etcdV3Mutation(profile,command);
        QCOMPARE(update.transaction.value("compare").toArray().first().toObject().value("mod_revision").toString(),"9007199254740993");
        QVERIFY(update.transaction.value("success").toArray().first().toObject().value("request_put").toObject().value("ignore_lease").toBool());
        const QJsonObject header{{"header",QJsonObject{{"revision","9007199254740994"}}}};
        const auto conflict=decodeEtcdV3Mutation(update,header,{});
        QVERIFY(conflict.error.contains("键已变化"));
        auto updated=header;
        updated["succeeded"]=true;
        updated["responses"]=QJsonArray{QJsonObject{{"response_put",QJsonObject{}}}};
        QCOMPARE(decodeEtcdV3Mutation(update,updated,{}).rows.first().value(1).toLongLong(),9007199254740994LL);
        command.remove("value_b64");
        command["operation"]="delete";
        QVERIFY_EXCEPTION_THROWN(etcdV3Mutation(profile,command),std::runtime_error);
        command["confirm"]="0x0061ff";
        const auto remove=etcdV3Mutation(profile,command);
        const auto deleteRange=remove.transaction.value("success").toArray().first().toObject().value("request_delete_range").toObject();
        QCOMPARE(deleteRange.keys(),QStringList{"key"});
        updated["responses"]=QJsonArray{QJsonObject{{"response_delete_range",QJsonObject{{"deleted","1"}}}}};
        QCOMPARE(decodeEtcdV3Mutation(remove,updated,{}).affectedRows,1);
        profile.readOnly=true;
        QVERIFY_EXCEPTION_THROWN(etcdV3Mutation(profile,command),std::runtime_error);
    }

    void etcdSearchStreamsPagesAtOneRevisionAndKeepsBinaryKeys() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Etcd;
        profile.database="/config/";
        DatabaseSearchRequest request;
        request.text="hello";
        request.scope=DatabaseSearchScope::Data;
        request.objectKinds={"etcdKey"};
        ViewCatalog db;
        int streamed=0;
        const QByteArray binary=QByteArray("/config/") + char(255);
        QString firstPrefix, secondRevision, secondAfter;
        db.answer=[&](const QString& sql) {
            const auto json=QJsonDocument::fromJson(sql.toUtf8()).object();
            if (!json.contains("after_b64")) {
                firstPrefix=json.value("prefix").toString();
                auto result=rows({{"/config/a","hello",8,2,0,15}},{"键","值","修改 Revision","创建 Revision","租约","读取 Revision"});
                result.truncated=true;
                return result;
            }
            secondRevision=json.value("revision").toString();
            secondAfter=json.value("after_b64").toString();
            if (streamed!=1) throw std::runtime_error("first search hit was not streamed");
            return rows({{binary,"hello!",9,5,0,15}},{"键","值","修改 Revision","创建 Revision","租约","读取 Revision"});
        };
        const auto result=search_detail::etcdObjects(db,profile,request,cancellation(),[&](const auto&) { ++streamed; });
        QCOMPARE(firstPrefix,profile.database);
        QCOMPARE(secondRevision,"15");
        QCOMPARE(secondAfter,QString::fromLatin1(QByteArray("/config/a").toBase64()));
        QCOMPARE(streamed,2);
        QCOMPARE(result.hits.size(),2);
        QCOMPARE(result.hits.last().node.key,QString::fromLatin1(binary.toBase64()));
        QCOMPARE(result.hits.last().node.name,etcdKeyLabel(binary));
        QVERIFY(result.hits.last().previewSql.contains("key_b64"));
        const auto cache=rows({{QString("/config/a"),QString("hello"),9007199254740993LL}},
                              {"键","值","修改 Revision"});
        QCOMPARE(filterCachedResult(cache,profile.driver,"WHERE \"修改 Revision\" = 9007199254740993",cancellation()),
                 QVector<int>{0});
    }

    void chromaUsesTenantDatabaseAndCollectionIdentity() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::ChromaDb;
        profile.database="research/workbench";
        QCOMPARE(vectorProfileNamespace(profile),"research/workbench");
        const QString id="ae2252de-51f8-427c-b6bb-c7ce03d38a20";
        CatalogNode collection;
        collection.kind="vectorCollection";
        collection.database="research/archives";
        collection.object="articles";
        collection.key=id;
        auto describe=vectorServiceCommand(profile.driver,collection,true);
        QCOMPARE(describe.value("tenant").toString(),"research");
        const auto lookup=vectorServiceRequest(profile,describe,{});
        QCOMPARE(lookup.path,"/api/v2/tenants/research/databases/archives/collections/articles");
        QVERIFY_EXCEPTION_THROWN(decodeVectorServiceResult(profile.driver,lookup,200,
            "{\"id\":\"different-identity\",\"name\":\"articles\"}",{},cancellation()),std::runtime_error);
        const auto read=vectorServiceRequest(profile,vectorServiceCommand(profile.driver,collection),{25});
        QCOMPARE(read.path,QByteArray("/api/v2/tenants/research/databases/archives/collections/")+id.toLatin1()+"/get");
        QCOMPARE(read.body.value("limit").toInt(),25);
        auto deletion=describe;
        deletion["operation"]="dropCollection";
        deletion["confirm"]="research/archives/articles";
        const auto drop=vectorServiceRequest(profile,deletion,{});
        QCOMPARE(drop.method,"DELETE");
        QCOMPARE(drop.path,lookup.path);
        deletion.remove("collectionId");
        QVERIFY_EXCEPTION_THROWN(vectorServiceRequest(profile,deletion,{}),std::runtime_error);
        profile.readOnly=true;
        describe["operation"]="dropCollection";
        describe["confirm"]="research/archives/articles";
        QVERIFY_EXCEPTION_THROWN(vectorServiceRequest(profile,describe,{}),std::runtime_error);
    }

    void chromaReturnsGroupedResultsAndValidatesBatchLengths() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::ChromaDb;
        const QString id="ae2252de-51f8-427c-b6bb-c7ce03d38a20";
        const auto request=vectorServiceRequest(profile,{{"operation","query"},{"collectionId",id},
            {"query_embeddings",QJsonArray{QJsonArray{0.1,0.2},QJsonArray{0.3,0.4}}},
            {"n_results",3}}, {3});
        QCOMPARE(request.body.value("n_results").toInt(),1);
        const QByteArray reply="{\"ids\":[[\"a\"],[\"b\"]],\"documents\":[[\"first\"],[\"second\"]],"
            "\"metadatas\":[[{\"tag\":\"article\"}],[null]],\"distances\":[[0.2],[0.4]]}";
        const auto result=decodeVectorServiceResult(profile.driver,request,200,reply,{},cancellation());
        QCOMPARE(result.rows.size(),2);
        QCOMPARE(result.vectorRecordScope.value("collectionId").toString(),id);
        QCOMPARE(result.rows.last().value(result.columns.indexOf("query_index")).toInt(),2);
        QCOMPARE(result.rows.first().value(result.columns.indexOf("id")).toString(),"a");
        QCOMPARE(filterCachedResult(result,profile.driver,"WHERE \"metadata.tag\" = 'article'",cancellation()),QVector<int>{0});
        const auto single=vectorServiceRequest(profile,{{"operation","get"},{"collectionId",id}},{});
        const auto page=decodeVectorServiceResult(profile.driver,single,200,
            "{\"ids\":[\"record\"],\"documents\":[\"content\"],\"metadatas\":[null]}",{},cancellation());
        QCOMPARE(page.rows.first().value(page.columns.indexOf("document")).toString(),"content");
        const auto countRequest=vectorServiceRequest(profile,{{"operation","count"},{"collectionId",id}},{});
        const auto count=decodeVectorServiceResult(profile.driver,countRequest,200,"184",{},cancellation());
        QCOMPARE(count.rows.first().value(0).toLongLong(),184);
        auto insert=QJsonObject{{"operation","insert"},{"collectionId",id},{"ids",QJsonArray{"a","b"}},
            {"embeddings",QJsonArray{QJsonArray{0.1,0.2},QJsonArray{0.3,0.4}}}};
        QVERIFY(vectorServiceRequest(profile,insert,{}).wireBody.contains("\"ids\":[\"a\",\"b\"]"));
        insert["documents"]=QJsonArray{"one"};
        QVERIFY_EXCEPTION_THROWN(vectorServiceRequest(profile,insert,{}),std::runtime_error);
    }

    void chromaResultEditingUsesExactScopeAndConditionalWrite() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::ChromaDb;
        profile.database="other/default";
        CatalogNode selected;
        selected.kind="chromaRecord";
        selected.schema="research";
        selected.database="articles";
        selected.object="ae2252de-51f8-427c-b6bb-c7ce03d38a20";
        selected.key="record/one";
        const auto read=vectorServiceRequest(profile,chromaRecordRead(selected),{2});
        const auto prefix=QByteArray("/api/v2/tenants/research/databases/articles/collections/")+selected.object.toLatin1();
        QCOMPARE(read.path,prefix+"/conditional/get");
        const auto snapshot=decodeVectorServiceResult(profile.driver,read,200,
            "{\"read_token\":9007199254740993,\"ids\":[\"record/one\"],\"documents\":[\"original\"]}",
            vectorRecordReadLimits,cancellation());
        QCOMPARE(snapshot.vectorReadToken,"9007199254740993");
        QCOMPARE(snapshot.rows.size(),1);
        auto update=chromaRecordChange(selected,snapshot.vectorReadToken,{{"documents","updated"}},false);
        const auto write=vectorServiceRequest(profile,update,{});
        QCOMPARE(write.path,prefix+"/conditional/commit");
        QVERIFY(write.writes);
        QVERIFY(write.wireBody.contains("\"read_token\":9007199254740993"));
        const auto payload=QJsonDocument::fromJson(write.wireBody).object();
        QCOMPARE(payload.value("read_ids").toArray(),QJsonArray{"record/one"});
        const auto operation=payload.value("operations").toArray().first().toObject();
        QCOMPARE(operation.value("operation").toString(),"update");
        QCOMPARE(operation.value("payload").toObject().value("ids").toArray(),QJsonArray{"record/one"});
        const auto conflict=decodeVectorServiceResult(profile.driver,write,409,"{}",{},cancellation());
        QVERIFY(conflict.error.contains("已变化"));
        QVERIFY(!conflict.executionUnknown);
        const auto unknown=decodeVectorServiceResult(profile.driver,write,200,"{}",{},cancellation());
        QVERIFY(unknown.executionUnknown);
        QCOMPARE(decodeVectorServiceResult(profile.driver,write,200,"{\"record_count\":1}",{},cancellation()).affectedRows,1);
        update["read_ids"]=QJsonArray{"other-record"};
        QVERIFY_EXCEPTION_THROWN(vectorServiceRequest(profile,update,{}),std::runtime_error);
        const auto remove=chromaRecordChange(selected,snapshot.vectorReadToken,{},true);
        const auto deletion=vectorServiceRequest(profile,remove,{});
        QVERIFY(deletion.wireBody.contains("\"operation\":\"delete\""));
        profile.readOnly=true;
        QVERIFY_EXCEPTION_THROWN(vectorServiceRequest(profile,remove,{}),std::runtime_error);
    }

    void chromaRestoresCollectionUuidFromOfflineSearch() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path=directory.filePath("catalog.sqlite");
        ConnectionProfile profile;
        profile.driver=DatabaseKind::ChromaDb;
        profile.id="chroma-offline-catalog";
        profile.database="research/workbench";
        profile.host="offline-fixture";
        const QString id="ae2252de-51f8-427c-b6bb-c7ce03d38a20";
        MetadataSnapshot snapshot;
        snapshot.profileId=profile.id;
        snapshot.identity=metadataIdentity(profile);
        snapshot.database=profile.database;
        snapshot.schema="navidog-chroma-search-v1-comments";
        snapshot.key=metadataKey(profile,snapshot.database,snapshot.schema);
        snapshot.driver=profile.driver;
        snapshot.refreshedMs=QDateTime::currentMSecsSinceEpoch();
        snapshot.tablesComplete=snapshot.definitionsRead=snapshot.commentsRead=snapshot.commentsComplete=true;
        MetadataObject collection;
        collection.kind="vectorCollection";
        collection.key=collection.name=collection.type="articles";
        collection.database=snapshot.database;
        collection.definition=id;
        collection.comments="Research articles";
        snapshot.objects << collection;
        MetadataStore store(path);
        store.replace(snapshot);
        DatabaseSearchRequest criteria;
        criteria.text="articles";
        criteria.scope=DatabaseSearchScope::ObjectNames | DatabaseSearchScope::Comments;
        criteria.objectKinds={"vectorCollection"};
        const auto result=searchDatabaseObjects(profile,profile.database,criteria,path,false,cancellation());
        QCOMPARE(result.cachedScopes,1);
        QCOMPARE(result.hits.size(),1);
        QCOMPARE(result.hits.front().node.key,id);
        const auto command=QJsonDocument::fromJson(result.hits.front().previewSql.toUtf8()).object();
        QCOMPARE(command.value("collectionId").toString(),id);
    }

    void weaviateUsesExactCollectionTenantAndObjectIdentity() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Weaviate;
        CatalogNode collection;
        collection.kind="vectorCollection";
        collection.object="Articles";
        collection.tableProperties["vectorTenants"]=true;
        QCOMPARE(vectorServiceCommand(profile.driver,collection).value("operation").toString(),"tenants");
        const auto id="ae2252de-51f8-427c-b6bb-c7ce03d38a20";
        CatalogNode tenant=collection;
        tenant.kind="vectorTenant";
        tenant.key="north-1";
        auto preview=vectorServiceCommand(profile.driver,tenant);
        preview["after"]=id;
        const auto list=vectorServiceRequest(profile,preview,{21});
        QCOMPARE(list.path,QByteArray("/v1/objects?after=")+id+"&class=Articles&limit=21&tenant=north-1");
        const auto deleteTenant=vectorServiceRequest(profile,{{"operation","dropTenant"},{"collectionName","Articles"},
            {"tenant","north-1"},{"confirm","Articles/north-1"}},{});
        QCOMPARE(deleteTenant.path,"/v1/schema/Articles/tenants");
        QCOMPARE(deleteTenant.method,"DELETE");
        QCOMPARE(deleteTenant.wireBody,R"(["north-1"])");
        const auto update=vectorServiceRequest(profile,{{"operation","update"},{"collectionName","Articles"},{"id",id},
            {"tenant","north-1"},{"properties",QJsonObject{{"name","new name"}}},
            {"confirm",QString("Articles/north-1/")+id}},{});
        QCOMPARE(update.path,QByteArray("/v1/objects/Articles/")+id);
        QCOMPARE(update.body.value("tenant").toString(),"north-1");
        profile.readOnly=true;
        QVERIFY_EXCEPTION_THROWN(vectorServiceRequest(profile,{{"operation","dropTenant"},{"collectionName","Articles"},
            {"tenant","north-1"},{"confirm","Articles/north-1"}},{}),std::runtime_error);
    }

    void weaviateGraphQlPreservesStructureAndChecksErrors() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Weaviate;
        const auto quotedValue=QString("x") + QChar('"') + "}) {bad}";
        QJsonObject command{{"operation","query"},{"collectionName","Articles"},{"tenant","north-1"},
            {"properties",QJsonArray{"name"}},
            {"nearVector",QJsonObject{{"vector",QJsonArray{0.2,0.3}}}},
            {"where",QJsonObject{{"path",QJsonArray{"name"}},{"operator","Equal"},{"valueText",quotedValue}}}};
        const auto request=vectorServiceRequest(profile,command,{18});
        QCOMPARE(request.path,"/v1/graphql");
        const auto gql=request.body.value("query").toString();
        QVERIFY(gql.contains("limit:18"));
        QVERIFY(gql.contains("operator:Equal"));
        const auto json=QJsonDocument(QJsonArray{quotedValue}).toJson(QJsonDocument::Compact);
        QVERIFY(gql.contains("valueText:" + QString::fromUtf8(json.mid(1,json.size()-2))));
        QVERIFY(gql.contains("_additional { id distance }"));
        command["properties"]=QJsonArray{"name} }"};
        QVERIFY_EXCEPTION_THROWN(vectorServiceRequest(profile,command,{}),std::runtime_error);
        const auto error=decodeVectorServiceResult(profile.driver,request,200,R"({"errors":[{"message":"tenant is inactive"}]})",{},cancellation());
        QVERIFY(error.error.contains("tenant is inactive"));
        const auto data=decodeVectorServiceResult(profile.driver,request,200,
            R"({"data":{"Get":{"Articles":[{"name":"sample","_additional":{"id":"abc","distance":0.2}}]}}})",{},cancellation());
        QCOMPARE(data.rows.size(),1);
        QCOMPARE(data.rows.front().front().toString(),"abc");
        QCOMPARE(filterCachedResult(data,profile.driver,"WHERE name = 'sample'",cancellation()),QVector<int>{0});
    }

    void weaviateResultEditingUsesExactScopeAndSmallPatches() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Weaviate;
        CatalogNode node;
        node.kind="weaviateRecord";
        node.object="Articles";
        node.schema="north-1";
        node.key="ae2252de-51f8-427c-b6bb-c7ce03d38a20";
        const auto read=vectorServiceRequest(profile,weaviateRecordRead(node),{2});
        QCOMPARE(read.path,"/v1/objects/Articles/ae2252de-51f8-427c-b6bb-c7ce03d38a20?consistency_level=ALL&include=vector&tenant=north-1");
        QCOMPARE(read.recordScope.value("collection").toString(),node.object);
        const QByteArray data=R"({"id":"ae2252de-51f8-427c-b6bb-c7ce03d38a20","class":"Articles","tenant":"north-1","creationTimeUnix":10000,"lastUpdateTimeUnix":10001,"properties":{"title":"original","keep":7},"vectors":{"body":[0.5],"title":[0.2]}})";
        const auto row=decodeVectorServiceResult(profile.driver,read,200,data,vectorRecordReadLimits,cancellation());
        QCOMPARE(row.vectorRecordScope,read.recordScope);
        auto conflicting=data;
        conflicting.replace("north-1","south-1");
        QVERIFY(decodeVectorServiceResult(profile.driver,read,200,conflicting,{},cancellation()).vectorRecordScope.isEmpty());
        auto truncated=decodeVectorServiceResult(profile.driver,read,200,data,{2,4096,8},cancellation());
        QVERIFY(truncated.cellTruncated);
        QVERIFY(truncated.vectorRecordScope.isEmpty());
        const auto decoded=QJsonDocument::fromJson(data).object();
        const QJsonObject snapshot{{"properties",decoded.value("properties")},{"vectors",decoded.value("vectors")}};
        const auto patch=weaviateRecordPatch(snapshot,{{"properties",QJsonObject{{"title","changed"},{"keep",7}}},
            {"vectors",QJsonObject{{"body",QJsonArray{0.5}},{"title",QJsonArray{0.6}}}}});
        const QJsonObject properties{{"title","changed"}};
        const QJsonObject vectors{{"title",QJsonArray{0.6}}};
        QCOMPARE(patch.value("properties").toObject(),properties);
        QCOMPARE(patch.value("vectors").toObject(),vectors);
        const QJsonObject newProperty{{"other",1}};
        QVERIFY_EXCEPTION_THROWN(weaviateRecordPatch(snapshot,{{"properties",newProperty}}),std::runtime_error);
        const QJsonObject wideProperty{{"keep",qint64(9007199254740993LL)}};
        QVERIFY_EXCEPTION_THROWN(weaviateRecordPatch(snapshot,{{"properties",wideProperty}}),std::runtime_error);
        const auto change=weaviateRecordChange(node,patch,false);
        const auto request=vectorServiceRequest(profile,change,{});
        QCOMPARE(request.method,"PATCH");
        QCOMPARE(request.path,"/v1/objects/Articles/ae2252de-51f8-427c-b6bb-c7ce03d38a20?consistency_level=ALL");
        QCOMPARE(request.body.value("tenant").toString(),node.schema);
        QCOMPARE(request.body.value("properties").toObject(),properties);
        QCOMPARE(decodeVectorServiceResult(profile.driver,request,204,{}, {},cancellation()).affectedRows,1);
        QCOMPARE(decodeVectorServiceResult(profile.driver,request,200,{}, {},cancellation()).affectedRows,0);
        const auto erase=vectorServiceRequest(profile,weaviateRecordChange(node,{},true),{});
        QCOMPARE(erase.method,"DELETE");
        QCOMPARE(erase.path,"/v1/objects/Articles/ae2252de-51f8-427c-b6bb-c7ce03d38a20?consistency_level=ALL&tenant=north-1");
        QVERIFY(erase.body.isEmpty());
        profile.readOnly=true;
        QVERIFY_EXCEPTION_THROWN(vectorServiceRequest(profile,change,{}),std::runtime_error);
    }

    void weaviatePropertyIndexMutationsKeepTaskState() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Weaviate;
        auto update=vectorServiceRequest(profile,{{"operation","upsertPropertyIndex"},{"collectionName","Articles"},
            {"fieldName","name"},{"indexName","searchable"},{"config",QJsonObject{{"tokenization","word"}}},
            {"confirm","Articles/name · searchable"}},{});
        QCOMPARE(update.path,"/v1/schema/Articles/properties/name/index/searchable");
        QCOMPARE(update.method,"PUT");
        QCOMPARE(update.body.value("tokenization").toString(),"word");
        const auto status=decodeVectorServiceResult(profile.driver,update,202,R"({"status":"STARTED","taskId":"id-ops"})",{},cancellation());
        QVERIFY(status.error.isEmpty());
        QCOMPARE(status.rows.front().value(status.columns.indexOf("status")).toString(),"STARTED");
        const auto indexes=vectorServiceRequest(profile,{{"operation","propertyIndexes"},{"collectionName","Articles"}},{});
        const auto listing=decodeVectorServiceResult(profile.driver,indexes,200,
            R"({"properties":[{"name":"name","indexes":[{"type":"searchable","status":"indexing","progress":0.25}]}]})",{},cancellation());
        QCOMPARE(listing.rows.front().front().toString(),"name · searchable");
    }

    void qdrantUsesNativePathsAndExactUnsignedPointIds() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Qdrant;
        const auto input=parseVectorServiceCommand(profile.driver,
            R"({"operation":"upsert","collectionName":"test data","confirm":"test data",
                "points":[{"id":18446744073709551615,"vector":[0.1],"payload":{"text":"18446744073709551615"}}]})");
        const auto upsert=vectorServiceRequest(profile,input,{});
        QCOMPARE(upsert.path,"/collections/test%20data/points?wait=true");
        QCOMPARE(upsert.method,"PUT");
        QVERIFY(upsert.wireBody.contains(R"("id":18446744073709551615)"));
        QVERIFY(upsert.wireBody.contains(R"("text":"18446744073709551615")"));
        QVERIFY(!upsert.wireBody.contains("confirm"));
        profile.readOnly=true;
        QVERIFY_EXCEPTION_THROWN(vectorServiceRequest(profile,input,{}),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(vectorServiceRequest(profile,{{"operation","describe"},{"collectionName","../admin"}},{}),std::runtime_error);
        profile.readOnly=false;
        QVERIFY_EXCEPTION_THROWN(vectorServiceRequest(profile,{{"operation","delete"},{"collectionName","points"},
            {"confirm","points"},{"filter",QJsonObject{{"must",QJsonArray{}}}}},{}),std::runtime_error);
        const auto alias=vectorServiceRequest(profile,{{"operation","renameAlias"},{"aliasName","one"},{"newAliasName","two"},
            {"confirm","one"}},{});
        QCOMPARE(alias.path,"/collections/aliases");
        QVERIFY(alias.wireBody.contains(R"("old_alias_name":"one")"));
    }

    void qdrantDecodesPointPagesAndPayloadIndexProperties() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Qdrant;
        auto request=vectorServiceRequest(profile,{{"operation","scroll"},{"collectionName","tests"},
            {"limit",500},{"offset","18446744073709551615"}},{25});
        QVERIFY(request.wireBody.contains(R"("offset":18446744073709551615)"));
        QCOMPARE(request.body.value("limit").toInt(),25);
        const auto result=decodeVectorServiceResult(profile.driver,request,200,
            R"({"status":"ok","result":{"points":[{"id":18446744073709551615,"payload":{"tag":"article","order":12}},
                {"id":1,"payload":{"tag":"other"}}],"next_page_offset":18446744073709551614}})",{},cancellation());
        QCOMPARE(result.rows.first().first().toString(),"18446744073709551615");
        QCOMPARE(result.moreResults.size(),1);
        QCOMPARE(result.moreResults.first().rows.first().first().toString(),"18446744073709551614");
        QCOMPARE(filterCachedResult(result,profile.driver,R"(WHERE "payload.tag" = 'article')",cancellation()),QVector<int>{0});
        request=vectorServiceRequest(profile,{{"operation","indexes"},{"collectionName","tests"}},{});
        const auto indexes=decodeVectorServiceResult(profile.driver,request,200,
            R"({"status":"ok","result":{"payload_schema":{"city":{"data_type":"keyword","points":2}}}})",{},cancellation());
        QCOMPARE(indexes.rows.first().value(0).toString(),"city");
        QCOMPARE(indexes.rows.first().value(1).toString(),"keyword");
    }

    void qdrantPointEditingKeepsShardAndUnsignedIdentity() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Qdrant;
        CatalogNode node;
        node.kind="qdrantRecord";
        node.object="source data";
        node.key="18446744073709551615";
        node.tableProperties["shardKey"]="123";
        const auto read=vectorServiceRequest(profile,qdrantRecordRead(node),{2});
        QCOMPARE(read.path,"/collections/source%20data/points?consistency=all");
        QVERIFY(read.wireBody.contains(R"("ids":[18446744073709551615])"));
        QVERIFY(read.wireBody.contains(R"("shard_key":"123")"));
        const QByteArray points=R"({"status":"ok","result":[{"id":18446744073709551615,"shard_key":"123","payload":{"big":9007199254740993},"vector":{"sparse":{"indices":[1,4],"values":[0.5,0.6]},"dense":[0.25]}}]})";
        const auto decoded=decodeVectorServiceResult(profile.driver,read,200,points,vectorRecordReadLimits,cancellation());
        QCOMPARE(decoded.vectorRecordScope,read.recordScope);
        const auto payload=decoded.rows.front().value(decoded.columns.indexOf("payload")).toString();
        QVERIFY(payload.contains("9007199254740993"));
        auto incompatible=points;
        incompatible.replace(R"("shard_key":"123")",R"("shard_key":123)");
        QVERIFY(decodeVectorServiceResult(profile.driver,read,200,incompatible,{},cancellation()).vectorRecordScope.isEmpty());
        incompatible=points;
        incompatible.replace(R"("shard_key":"123")",R"("shard_key":18446744073709551615)");
        QVERIFY(decodeVectorServiceResult(profile.driver,read,200,incompatible,{},cancellation()).vectorRecordScope.isEmpty());

        const QJsonObject old{{"keep",1},{"edit",2},{"remove","old"}};
        const QJsonObject proposed{{"keep",1},{"edit",qint64(9007199254740993LL)},{"remove",QJsonValue::Null}};
        const auto patch=qdrantRecordPatch({{"payload",old}},{{"payload",proposed}});
        const auto payloadCommand=qdrantRecordChange(node,"payload",patch);
        const auto save=vectorServiceRequest(profile,payloadCommand,{});
        QCOMPARE(save.path,"/collections/source%20data/points/payload?wait=true&ordering=strong");
        QVERIFY(save.wireBody.contains(R"("edit":9007199254740993)"));
        QVERIFY(save.wireBody.contains(R"("remove":null)"));
        QVERIFY(!save.wireBody.contains(R"("keep")"));
        const auto completed=decodeVectorServiceResult(profile.driver,save,200,
            R"({"status":"ok","result":{"status":"completed","operation_id":17}})",{},cancellation());
        QCOMPARE(completed.affectedRows,1);
        const auto pending=decodeVectorServiceResult(profile.driver,save,200,
            R"({"status":"ok","result":{"status":"acknowledged","operation_id":17}})",{},cancellation());
        QVERIFY(pending.executionUnknown);
        QCOMPARE(pending.affectedRows,0);

        const QJsonObject dense{{"dense",QJsonArray{0.8}}};
        const auto update=vectorServiceRequest(profile,qdrantRecordChange(node,"vector",{{"vector",dense}}),{});
        QCOMPARE(update.path,"/collections/source%20data/points/vectors?wait=true&ordering=strong");
        QVERIFY(update.wireBody.contains(R"("id":18446744073709551615)"));
        const auto erase=vectorServiceRequest(profile,qdrantRecordChange(node,"delete",{}),{});
        QCOMPARE(erase.path,"/collections/source%20data/points/delete?wait=true&ordering=strong");
        QVERIFY(erase.wireBody.contains(R"("points":[18446744073709551615])"));
        const auto replacePoint=qdrantRecordChange(node,"vector",{{"vector",QJsonObject{{"text","invalid"}}}});
        QVERIFY_EXCEPTION_THROWN(vectorServiceRequest(profile,replacePoint,{}),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(parseVectorServiceCommand(profile.driver,
            R"({"operation":"recordSetPayload","payload":{"number":18446744073709551615}})"),std::runtime_error);
        profile.readOnly=true;
        QVERIFY_EXCEPTION_THROWN(vectorServiceRequest(profile,payloadCommand,{}),std::runtime_error);
    }

    void milvusDirectResultEditingRequiresExactPartitionAndKeepsRequiredVector() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Milvus;
        CatalogNode node;
        node.kind="milvusRecord";
        node.database="research";
        node.object="vectors";
        node.schema="pilot";
        node.key="-9007199254740993";
        const auto describe=vectorServiceRequest(profile,{{"operation","describe"},{"dbName",node.database},
            {"collectionName",node.object}}, {});
        const auto structure=decodeVectorServiceResult(profile.driver,describe,200,
            R"({"code":0,"data":{"collectionName":"vectors","collectionID":9007199254740993,"autoId":false,
               "fields":[{"name":"pk","type":"Int64","primaryKey":true,"nullable":false},
                         {"name":"label","type":"VarChar","nullable":false},
                         {"name":"vector","type":"FloatVector","nullable":false}]}})",{},cancellation());
        const auto schema=milvusRecordSchema(structure,node.object);
        QCOMPARE(schema.collectionId,"9007199254740993");
        QCOMPARE(schema.primaryKey,"pk");
        QCOMPARE(schema.primaryType,"Int64");
        QCOMPARE(schema.requiredVectors,QSet<QString>{"vector"});
        const auto selected=vectorServiceRequest(profile,milvusRecordRead(node,schema),navidog::vectorRecordReadLimits);
        QCOMPARE(selected.path,"/v2/vectordb/entities/get");
        QCOMPARE(selected.body.value("consistencyLevel").toString(),"Strong");
        QCOMPARE(selected.body.value("partitionNames").toArray(),QJsonArray{"pilot"});
        QCOMPARE(selected.body.value("id").toVariant().toLongLong(),-9007199254740993LL);
        const auto data=decodeVectorServiceResult(profile.driver,selected,200,
            R"({"code":0,"data":[{"pk":-9007199254740993,"label":"example","vector":[0.5]}]})",
            navidog::vectorRecordReadLimits,cancellation());
        QCOMPARE(data.vectorRecordScope.value("partition").toString(),node.schema);
        QCOMPARE(data.rows.front().value(data.columns.indexOf("pk")).toLongLong(),-9007199254740993LL);
        const auto change=milvusRecordChange(node,schema,{{"label","replacement"}},false);
        const auto update=vectorServiceRequest(profile,change,{});
        QCOMPARE(update.path,"/v2/vectordb/entities/upsert");
        QCOMPARE(update.body.value("partitionName").toString(),"pilot");
        QVERIFY(update.body.value("partialUpdate").toBool());
        auto wire=QJsonDocument(update.body).toJson(QJsonDocument::Compact);
        QVERIFY(wire.contains(R"("pk":-9007199254740993)"));
        QVERIFY(!wire.contains(R"("vector":[)"));
        QVERIFY_EXCEPTION_THROWN(milvusRecordChange(node,schema,{{"vector",QJsonArray{0.6}}},false),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(milvusRecordChange(node,schema,{{"pk",9}},false),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(milvusRecordSchema(structure,"alias"),std::runtime_error);
        auto autoId=schema;
        autoId.autoId=true;
        QVERIFY_EXCEPTION_THROWN(milvusRecordChange(node,autoId,{{"label","new"}},false),std::runtime_error);
        const auto erase=vectorServiceRequest(profile,milvusRecordChange(node,schema,{},true),{});
        QCOMPARE(erase.path,"/v2/vectordb/entities/delete");
        QCOMPARE(erase.body.value("filter").toString(),"pk == {navidog_record_id}");
        QCOMPARE(erase.body.value("exprParams").toObject().value("navidog_record_id").toVariant().toLongLong(),-9007199254740993LL);
        node.schema.clear();
        QVERIFY_EXCEPTION_THROWN(milvusRecordChange(node,schema,{},true),std::runtime_error);
        profile.readOnly=true;
        QVERIFY_EXCEPTION_THROWN(vectorServiceRequest(profile,change,{}),std::runtime_error);
    }

    void milvusUsesScopedNativeRestRequests() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Milvus;
        profile.database = "research";
        const auto request = vectorServiceRequest(profile, {{"operation","query"},{"collectionName","embeddings"},
            {"filter","rank >= 2"},{"limit",500}}, {40});
        QCOMPARE(request.method, "POST");
        QCOMPARE(request.path, "/v2/vectordb/entities/query");
        QCOMPARE(request.body.value("dbName").toString(), "research");
        QCOMPARE(request.body.value("limit").toInt(), 40);
        QVERIFY(request.headers.contains(qMakePair(QByteArray("Accept-Type-Allow-Int64"), QByteArray("true"))));
        QVERIFY(!request.writes);
        const auto rename = vectorServiceRequest(profile, {{"operation","renameCollection"},{"collectionName","embeddings"},
            {"newCollectionName","descriptions"},{"confirm","research/embeddings"}}, {});
        QCOMPARE(rename.body.value("newDbName").toString(), "research");
        QVERIFY(!rename.body.contains("confirm"));
        QVERIFY(rename.writes);
        QVERIFY(vectorCatalogWrite(profile.driver,rename.operation));
        QJsonObject remove{{"operation","delete"},{"collectionName","embeddings"},{"partitionName","jobs"},
                           {"filter","id == 1"},{"confirm","research/jobs"}};
        QVERIFY_EXCEPTION_THROWN(vectorServiceRequest(profile, remove, {}), std::runtime_error);
        remove["confirm"] = "research/embeddings/jobs";
        QVERIFY(vectorServiceRequest(profile, remove, {}).writes);
        profile.readOnly = true;
        QVERIFY_EXCEPTION_THROWN(vectorServiceRequest(profile, remove, {}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(vectorServiceRequest(profile, {{"operation","query"},{"collectionName","embeddings"},
            {"offset",16384}}, {}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(vectorServiceRequest(profile, {{"operation","query"},{"collectionName","embeddings"},
            {"path","/alternate"}}, {}), std::runtime_error);
    }

    void milvusPreservesPrecisionAndReportsNativeErrors() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Milvus;
        const auto command = vectorServiceRequest(profile, {{"operation","query"},{"collectionName","embeddings"},
            {"outputFields",QJsonArray{"id","title","vector"}}}, {});
        const auto result = decodeVectorServiceResult(profile.driver, command, 200,
            R"({"code":0,"data":[{"id":9223372036854775806,"title":"alpha","vector":[1.02,0.3]},
                                {"id":9007199254740993,"title":"beta","nullable":null}]})", {}, cancellation());
        QCOMPARE(result.rows.size(), 2);
        QCOMPARE(result.columns, QStringList({"id","title","vector","nullable"}));
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
        QCOMPARE(result.columnTypes.first(), "BIGINT");
#endif
        QCOMPARE(result.rows.first().first().toLongLong(), 9223372036854775806LL);
        QCOMPARE(result.rows.first().value(2).toString(), "[1.02,0.3]");
        QVERIFY(!result.rows.last().last().isValid());
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
        QCOMPARE(filterCachedResult(result, profile.driver, "WHERE id > 9007199254740993", cancellation()), QVector<int>{0});
#endif
        const auto failure = decodeVectorServiceResult(profile.driver, command, 200,
            R"({"code":101,"message":"collection not loaded"})", {}, cancellation());
        QVERIFY(failure.error.contains("collection not loaded"));
        QVERIFY(failure.rows.isEmpty());
        const auto truncated = decodeVectorServiceResult(profile.driver, command, 200,
            R"({"code":0,"data":[{"title":"wide cell"},{"title":"another"}]})", {1,4096,6}, cancellation());
        QVERIFY(truncated.cellTruncated);
        QVERIFY(truncated.truncated);
    }

    void milvusCatalogCommandsKeepParentScope() {
        CatalogNode node;
        node.kind="vectorPartition";
        node.database="research";
        node.object="embeddings";
        node.name=node.key="recent";
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Milvus;
        const auto command=QJsonDocument::fromJson(previewSql(profile,node).toUtf8()).object();
        QCOMPARE(command.value("partitionNames").toArray(), QJsonArray{"recent"});
        QVERIFY(nodeActions(node,false,profile.driver).contains(NodeAction::VectorCommands));
        const auto definition=QJsonDocument::fromJson(definitionSql(profile,node).toUtf8()).object();
        QCOMPARE(definition.value("operation").toString(),"partitionStats");
        QCOMPARE(definition.value("partitionName").toString(),"recent");
        node.kind="vectorField";
        node.name=node.key="weight";
        const auto field=vectorServiceRequest(profile,vectorServiceCommand(profile.driver,node,true),{});
        QVERIFY(!field.body.contains("fieldName"));
        QCOMPARE(field.body.value("collectionName").toString(),"embeddings");
        const auto result=decodeVectorServiceResult(profile.driver,field,200,
            R"({"code":0,"data":{"fields":[{"name":"id","type":"Int64"},{"name":"weight","type":"Float"}]}})",{},cancellation());
        QCOMPARE(result.rows.size(),1);
        QCOMPARE(result.rows.first().first().toString(),"weight");
    }

    void milvusSearchReusesOnlyCurrentCatalogMetadata() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath("catalog.sqlite");
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Milvus;
        profile.id="milvus-offline-catalog";
        profile.database="research";
        profile.host="offline-fixture";
        constexpr auto scope="navidog-vector-search-comments";
        MetadataSnapshot snapshot;
        snapshot.key=metadataKey(profile,profile.database,scope);
        snapshot.profileId=profile.id;
        snapshot.identity=metadataIdentity(profile);
        snapshot.database=profile.database;
        snapshot.schema=scope;
        snapshot.driver=profile.driver;
        snapshot.refreshedMs=QDateTime::currentMSecsSinceEpoch();
        snapshot.tablesComplete=true;
        snapshot.definitionsRead=true;
        snapshot.commentsRead=true;
        snapshot.commentsComplete=true;
        MetadataObject collection;
        collection.kind="vectorCollection";
        collection.key=collection.name=collection.type="embeddings";
        collection.database=profile.database;
        collection.comments="Text embeddings for search";
        snapshot.objects << collection;
        MetadataStore store(path);
        store.replace(snapshot);
        DatabaseSearchRequest criteria;
        criteria.text="embeddings";
        criteria.scope=DatabaseSearchScope::ObjectNames | DatabaseSearchScope::Comments;
        criteria.objectKinds={"vectorCollection"};
        int streamed=0;
        const auto match=searchDatabaseObjects(profile,profile.database,criteria,path,false,cancellation(),
            [&](const auto&) { ++streamed; });
        QCOMPARE(match.cachedScopes,1);
        QCOMPARE(match.hits.size(),1);
        QCOMPARE(streamed,1);
        QCOMPARE(match.hits.first().node.object,"embeddings");
        QCOMPARE(match.hits.first().matchedIn,"名称、注释");
        store.invalidate(profile.id, profile.database);
        const auto invalid=searchDatabaseObjects(profile,profile.database,criteria,path,false,cancellation());
        QVERIFY(invalid.hits.isEmpty());
        QCOMPARE(invalid.cachedScopes,0);
    }

    void ignite2RequiresCalciteAndNativeTransactionSupport() {
        CatalogNode table;
        table.kind="table";
        table.schema="PUBLIC";
        table.object="T_OWNED";
        bool transactions=true;
        QString engine="calcite";
        QString mode="TRANSACTIONAL";
        ViewCatalog db;
        db.answer=[&](const QString& sql) {
            if (sql=="SELECT QUERY_ENGINE()") return rows({{engine}});
            if (sql.contains("FROM SYS.TABLES")) {
                return rows({{58,"OWNED_CACHE","I2_TEST_KEY","I2_TEST_VALUE","ID",mode,
                    "default","PARTITIONED",0,false,"OWNED_CACHE","PRIMARY_SYNC",false,1,
                    QVariant{},QVariant{},false,false,QVariant{},QVariant{}}});
            }
            return QueryResult{};
        };
        db.metadata=[&](JdbcMetadata item,const QString&,const QString&) {
            return item==JdbcMetadata::TransactionSupport ? rows({{transactions}}) : QueryResult{};
        };
        table.key=ignite2TableIdentity(db,table,cancellation());
        QVERIFY(!table.key.isEmpty());
        QVERIFY(ignite2TransactionalTable(db,table,cancellation()));
        engine="h2";
        QVERIFY(!ignite2TransactionalTable(db,table,cancellation()));
        engine="calcite";
        transactions=false;
        QVERIFY(!ignite2TransactionalTable(db,table,cancellation()));
        transactions=true;
        mode="ATOMIC";
        QVERIFY(!ignite2TransactionalTable(db,table,cancellation()));
    }

    void ignite2TransferPreservesSafeStorageSettingsAndViewOrder() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Ignite2;
        CatalogNode scope;
        scope.kind="schema";
        scope.schema="PUBLIC";
        TableDefinition source;
        source.node=scope;
        source.node.kind="table";
        source.node.name=source.node.object="ORDERS";
        source.exists=source.detailsLoaded=true;
        auto& props=source.node.tableProperties;
        props["ignite2CacheName"]="SQL_PUBLIC_ORDERS";
        props["ignite2ValueType"]="SQL_PUBLIC_ORDERS_01234567_89ab_cdef_0123_456789abcdef";
        props["ignite2KeyType"]="java.lang.Integer";
        props["ignite2StorageSettings"]=QVariantList{"SQL_PUBLIC_ORDERS","PRIMARY_SYNC",false,1,
            QVariant{},QVariant{},false,false,"ID",QVariant{}};
        props["ignite2CacheMode"]="PARTITIONED";
        props["ignite2Atomicity"]="TRANSACTIONAL";
        props["ignite2Backups"]=2;
        props["ignite2Affinity"]="ID";
        props["ignite2DataRegion"]="orders_region";
        TableColumn id, code;
        id.name=id.originalName="ID";
        id.type="INTEGER";
        id.primaryKey=1;
        id.nullable=false;
        code.name=code.originalName="CODE";
        code.type="VARCHAR(40)";
        source.columns={id,code};
        TableObject index, proxy;
        index.name=index.originalName="ORDERS_CODE";
        index.method="SORTED";
        index.expression="\"CODE\" DESC, \"_KEY\" ASC";
        index.sqlMode="14";
        proxy=index;
        proxy.name=proxy.originalName="ORDERS_CODE_proxy";
        proxy.protectedReason="代理索引";
        source.objects={index,proxy};

        const auto script=ignite2TableScript(source,source.node);
        QCOMPARE(script.size(),2);
        QVERIFY(script[0].contains("TEMPLATE=PARTITIONED,ATOMICITY=TRANSACTIONAL"));
        QVERIFY(script[0].contains("BACKUPS=2,DATA_REGION=orders_region"));
        QCOMPARE(script[1],QString("CREATE INDEX \"ORDERS_CODE\" ON \"PUBLIC\".\"ORDERS\" (\"CODE\" DESC) INLINE_SIZE 14"));
        auto copy=source.node;
        copy.object=copy.name="ORDERS_COPY";
        const auto copyScript=ignite2TableScript(source,copy);
        QVERIFY(copyScript[0].startsWith("CREATE TABLE \"PUBLIC\".\"ORDERS_COPY\""));
        QVERIFY(copyScript[1].startsWith("CREATE INDEX \"NDG_"));
        QVERIFY(copyScript[1].contains("ON \"PUBLIC\".\"ORDERS_COPY\""));
        props["ignite2DataRegion"]="invalid,ATOMICITY=ATOMIC";
        QVERIFY_EXCEPTION_THROWN(ignite2TableScript(source,source.node),std::runtime_error);

        bool cycle=false;
        ViewCatalog db;
        db.answer=[&](const QString& sql) {
            if (sql.contains("FROM SYS.SCHEMAS")) return rows({{true}});
            if (sql.contains("FROM SYS.VIEWS"))
                return rows({{"A_VIEW","SELECT * FROM B_VIEW"},
                    {"B_VIEW",cycle?"SELECT * FROM A_VIEW":"SELECT 1 AS ID"}});
            return QueryResult{};
        };
        const auto views=readIgnite2SchemaScript(db,scope,{cancellation(),{}});
        QCOMPARE(views.size(),2);
        QVERIFY(views[0].startsWith("CREATE VIEW \"PUBLIC\".\"B_VIEW\""));
        QVERIFY(views[1].startsWith("CREATE VIEW \"PUBLIC\".\"A_VIEW\""));
        cycle=true;
        QVERIFY_EXCEPTION_THROWN(readIgnite2SchemaScript(db,scope,{cancellation(),{}}),std::runtime_error);
        QVERIFY(nodeActions(scope,false,profile.driver).contains(NodeAction::DumpDatabaseSql));
        QVERIFY(nodeActions(source.node,false,profile.driver).contains(NodeAction::CopyTable));
        QVERIFY(nodeActions(source.node,false,profile.driver).contains(NodeAction::DumpTable));
    }

    void ignite2ReadsNativeViewAndRestrictsInPlaceColumnChanges() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Ignite2;
        const auto view=viewNode("PUBLIC","OWNED_VIEW");
        ViewCatalog db;
        db.answer=[](const QString& sql) {
            return sql.contains("FROM SYS.VIEWS") ? rows({{"SELECT 1 AS ID"}}) : QueryResult{};
        };
        const auto source=readSourceDefinition(db,profile,view,cancellation());
        QCOMPARE(source.sql,QString("CREATE VIEW \"PUBLIC\".\"OWNED_VIEW\" AS\nSELECT 1 AS ID"));
        QCOMPARE(db.bindings,(QVector<QVariant>{"PUBLIC","OWNED_VIEW"}));
        auto actions=nodeActions(view,false,profile.driver);
        QVERIFY(actions.contains(NodeAction::EditSource));
        auto system=viewNode("SYS","OWNED_VIEW");
        actions=nodeActions(system,false,profile.driver);
        QVERIFY(!actions.contains(NodeAction::EditSource));
        TableDefinition before;
        before.node.kind="table";
        before.node.schema="PUBLIC";
        before.node.object="OWNED_TABLE";
        before.exists=true;
        TableColumn id;
        id.name=id.originalName="ID";
        id.type="INTEGER";
        id.primaryKey=1;
        id.nullable=false;
        before.columns<<id;
        auto after=before;
        TableColumn column;
        column.name="VALUE_TEXT";
        column.type="VARCHAR(128)";
        after.columns<<column;
        QCOMPARE(tableChangeSql(profile,before,after),(QStringList{QString(
            R"(ALTER TABLE "PUBLIC"."OWNED_TABLE" ADD COLUMN ("VALUE_TEXT" VARCHAR(128)))")}));
        after.columns.front().type="SMALLINT";
        QVERIFY_EXCEPTION_THROWN(tableChangeSql(profile,before,after),std::runtime_error);
    }

    void ignite3ReadsExactCatalogAndLimitsDdlToNativeOperations() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Ignite3;
        CatalogNode table;
        table.kind="table";
        table.schema="Mixed";
        table.object="orders";
        table.key="71";
        ViewCatalog db;
        db.answer=[](const QString& sql) {
            if (sql.startsWith("SELECT TABLE_ID,TABLE_PK_INDEX_ID"))
                return rows({{71,72,"Default","default"}});
            if (sql.contains("FROM SYSTEM.TABLE_COLUMNS"))
                return rows({{"code","INT32",false,-1,-1,-1,0,0},
                             {"amount","DECIMAL",true,22,7,-1,QVariant{},QVariant{}}});
            if (sql.contains("FROM SYSTEM.INDEXES"))
                return rows({{72,"orders_PK","HASH",true,"AVAILABLE","code",QVariant{}},
                             {74,"amount_ix","SORTED",false,"AVAILABLE","amount","DESC_NULLS_FIRST"}});
            return QueryResult{};
        };
        const auto definition=readIgnite3Table(db,table,cancellation(),true);
        QCOMPARE(definition.node.key,QString("71"));
        QCOMPARE(definition.columns[1].type,QString("DECIMAL(22,7)"));
        QCOMPARE(definition.primaryKeyName,QString("orders_PK"));
        QCOMPARE(ignite3IndexSql(table,definition.objects.front()),
            QString(R"(CREATE INDEX "amount_ix" ON "Mixed"."orders" USING SORTED ("amount" DESC NULLS FIRST))"));
        QVERIFY(ignite3CreateTable(definition).contains(R"(PRIMARY KEY USING HASH ("code"))"));
        QVERIFY(ignite3CreateTable(definition).contains(R"(COLOCATE BY ("code") ZONE "Default" STORAGE PROFILE 'default')"));
        auto draft=definition;
        draft.columns[1].type="DECIMAL(25,7)";
        QCOMPARE(tableChangeSql(profile,definition,draft),
            (QStringList{QString(R"(ALTER TABLE "Mixed"."orders" ALTER COLUMN "amount" SET DATA TYPE DECIMAL(25,7))")}));
        draft.columns[1].nullable=false;
        QVERIFY_EXCEPTION_THROWN(tableChangeSql(profile,definition,draft),std::runtime_error);
        draft=definition;
        draft.objects[0].expression=R"("amount" ASC)";
        QVERIFY_EXCEPTION_THROWN(tableChangeSql(profile,definition,draft),std::runtime_error);
        draft.objects[0].name="amount_asc";
        QCOMPARE(tableChangeSql(profile,definition,draft),(QStringList{
            QString(R"(CREATE INDEX "amount_asc" ON "Mixed"."orders" USING SORTED ("amount" ASC))"),
            QString(R"(DROP INDEX "Mixed"."amount_ix")")}));
        table.key="73";
        QVERIFY_EXCEPTION_THROWN(readIgnite3Table(db,table,cancellation(),false),std::runtime_error);
        QCOMPARE(dropNamespaceSql(profile,NamespaceKind::Schema,"Mixed",true),QString("DROP SCHEMA \"Mixed\" CASCADE;"));
        QVERIFY_EXCEPTION_THROWN(dropNamespaceSql(profile,NamespaceKind::Schema,"SYSTEM",true),std::runtime_error);
    }

    void ignite3TransfersExactTableLayoutsAndRejectsIncompleteData() {
        ViewCatalog db;
        CatalogNode scope;
        scope.kind="schema";
        scope.name=scope.schema="Mixed";
        CatalogNode source=scope;
        source.kind="table";
        source.name=source.object="orders";
        source.key="71";
        bool created=false, truncated=false, failInsert=false, preciseTime=false;
        QString copiedIndex;
        db.answer=[&](const QString& sql) {
            if (sql.startsWith("SELECT SCHEMA_ID")) return rows({{50}});
            if (sql.startsWith("SELECT TABLE_NAME,TABLE_ID")) return rows({{"orders",71}});
            const bool target=db.bindings.value(1)=="copy";
            if (sql.startsWith("SELECT TABLE_ID FROM"))
                return target ? (created ? rows({{81}}) : QueryResult{}) : rows({{71}});
            if (sql.startsWith("SELECT TABLE_ID,TABLE_PK_INDEX_ID"))
                return target ? rows({{81,82,"Default","default"}}) : rows({{71,72,"Default","default"}});
            if (sql.contains("FROM SYSTEM.TABLE_COLUMNS"))
                return preciseTime ? rows({{"code","INT32",false,-1,-1,-1,0,0},
                                           {"amount","TIMESTAMP",true,9,-1,-1,QVariant{},QVariant{}}}) :
                    rows({{"code","INT32",false,-1,-1,-1,0,0},
                          {"amount","DECIMAL",true,22,7,-1,QVariant{},QVariant{}}});
            if (sql.contains("FROM SYSTEM.INDEXES")) {
                if (db.bindings.value(0)==81)
                    return rows({{82,"copy_PK","HASH",true,"AVAILABLE","code",QVariant{}},
                                 {84,copiedIndex,"SORTED",false,"AVAILABLE","amount","DESC_NULLS_FIRST"}});
                return rows({{72,"orders_PK","HASH",true,"AVAILABLE","code",QVariant{}},
                             {74,"amount_ix","SORTED",false,"AVAILABLE","amount","DESC_NULLS_FIRST"}});
            }
            if (sql.startsWith("SELECT \"code\", \"amount\"")) {
                auto out=rows({{1,"987654321012345.1234567"}},{"code","amount"});
                out.truncated=truncated;
                return out;
            }
            if (sql.startsWith("CREATE TABLE")) created=true;
            if (sql.startsWith("CREATE INDEX")) copiedIndex=sql.section('"',1,1);
            QueryResult result;
            if (sql.startsWith("INSERT INTO")) {
                if (failInsert) result.error="Fixture write failed";
                else result.affectedRows=1;
            }
            return result;
        };
        const auto scopeScript=readIgnite3SchemaScript(db,scope,{cancellation(),{}});
        QCOMPARE(scopeScript.size(),3);
        QCOMPARE(scopeScript.front(),QString(R"(CREATE SCHEMA IF NOT EXISTS "Mixed")"));
        QVERIFY(scopeScript.back().contains(R"(INDEX "amount_ix")"));
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        TableTask task;
        task.node=source;
        task.action=TableAction::ExportSql;
        task.path=folder.filePath("orders.sql");
        auto exported=exportIgnite3Table(db,task,{cancellation(),{}});
        QVERIFY(exported.applied);
        QCOMPARE(exported.rows,1);
        QFile file(task.path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto content=file.readAll();
        file.close();
        QVERIFY(content.contains("987654321012345.1234567"));
        truncated=true;
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,exportIgnite3Table(db,task,{cancellation(),{}}));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(),content);
        task.action=TableAction::CopyData;
        task.targetName="copy";
        auto copied=copyIgnite3Table(db,task,{cancellation(),{}});
        QVERIFY2(copied.applied,qPrintable(copied.error));
        QCOMPARE(copied.rows,1);
        QVERIFY(copiedIndex.startsWith("NDG_"));
        QVERIFY(db.statements.contains(QString(R"(INSERT INTO "Mixed"."copy" ("code", "amount") SELECT "code", "amount" FROM "Mixed"."orders")")));
        QCOMPARE(db.statements.back(),QString("COMMIT"));
        const auto collision=copyIgnite3Table(db,task,{cancellation(),{}});
        QVERIFY(!collision.applied && !collision.partial);
        created=false;
        failInsert=true;
        const auto rejected=copyIgnite3Table(db,task,{cancellation(),{}});
        QVERIFY(rejected.partial && rejected.rolledBack && !rejected.commitUnknown);
        QCOMPARE(db.statements.back(),QString("ROLLBACK"));
        preciseTime=true;
        task.action=TableAction::ExportSql;
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,exportIgnite3Table(db,task,{cancellation(),{}}));
        task.withData=false;
        QVERIFY(exportIgnite3Table(db,task,{cancellation(),{}}).applied);
    }

    void ignite3BindsBinaryAndRejectsLossyTemporalValues() {
        TableColumn column;
        column.type="VARBINARY(10)";
        QVariant value="00ff";
        QCOMPARE(ignite3BoundValue("?",value,column),QString("CAST(? AS VARBINARY(10))"));
        QCOMPARE(value.toByteArray(),QByteArray::fromHex("00ff"));
        column.type="TIMESTAMP(3) WITH LOCAL TIME ZONE";
        QVariant stamp="2026-12-07T00:00:00.123000000Z";
        QCOMPARE(ignite3BoundValue("?",stamp,column),QString("CAST(? AS TIMESTAMP(3) WITH LOCAL TIME ZONE)"));
        QCOMPARE(stamp.toString(),QString("2026-12-07 00:00:00.123"));
        QVariant precise="2026-12-07T00:00:00.123000001Z";
        QVERIFY_EXCEPTION_THROWN(ignite3BoundValue("?",precise,column),std::runtime_error);
        column.type="TIMESTAMP(9)";
        QVERIFY(!ignite3WritableColumn(column));
    }

    void derbyReadsNativeViewIdentityAndMaintainsRestrictedMenus() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Derby;
        auto view=viewNode("APP","ORDERS_VIEW");
        const QString id="5100aed4-0199-4e80-a4b2-9032810eb261";
        ViewCatalog db;
        db.answer=[&](const QString& sql) {
            if (sql.contains("FROM SYS.SYSVIEWS")) return rows({{"CREATE VIEW APP.ORDERS_VIEW AS SELECT ID FROM APP.ORDERS",id,"APP"}});
            return QueryResult{};
        };
        const auto source=readSourceDefinition(db,profile,view,cancellation());
        QCOMPARE(source.node.key,id);
        QCOMPARE(source.creationContext.value("derbyCompileSchema").toString(),QString("APP"));
        const auto actions=nodeActions(view.kind,false,profile.driver);
        QVERIFY(actions.contains(NodeAction::EditSource));
        QVERIFY(actions.contains(NodeAction::DropSource));
        QVERIFY(!actions.contains(NodeAction::DropCascade));
        view.key="4100aed4-0199-4e80-a4b2-9032810eb261";
        QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db,profile,view,cancellation()),std::runtime_error);
    }

    void derbyUsesExactTableUuidAndNativeColumnOrder() {
        ViewCatalog db;
        const QString id="5100aed4-0199-4e80-a4b2-9032810eb262";
        db.answer=[&](const QString& sql) {
            if (sql.contains("FROM SYS.SYSTABLES") && sql.contains("TABLETYPE='T'")) return rows({{id}});
            return QueryResult{};
        };
        CatalogNode table;
        table.kind="table"; table.object="ORDERS"; table.schema="APP";
        QCOMPARE(derbyTableId(db,table,cancellation()),id);
        QCOMPARE(db.bindings,(QVector<QVariant>{"APP","ORDERS"}));
        QVector<TableColumn> fields(2);
        fields[0].name="ID";
        fields[1].name="Group";
        QCOMPARE(derbyColumnOrdinals("UNIQUE BTREE (2 DESC, 1)",fields,true),
                 (QStringList{QString(R"sql("Group" DESC)sql"),QString(R"sql("ID")sql")}));
        QVERIFY_EXCEPTION_THROWN(derbyColumnOrdinals("BTREE (3)",fields),std::runtime_error);
        table.schema="SYS";
        QCOMPARE(derbyTableId(db,table,cancellation()),QString{});
    }

    void hsqlNativeScriptIsRestrictedToTheRequestedObject() {
        ViewCatalog db;
        db.answer=[](const QString& sql) {
            if (sql=="SCRIPT") return rows({
                {"CREATE USER ADMIN PASSWORD DIGEST 'unused_fixture'"},
                {"CREATE SCHEMA APP AUTHORIZATION DBA"},
                {"CREATE MEMORY TABLE APP.ITEM(ID INTEGER PRIMARY KEY)"},
                {"CREATE INDEX APP.ITEM_IDX ON APP.ITEM(ID)"},
                {"CREATE VIEW APP.ITEMS AS SELECT ID FROM APP.ITEM"},
                {"CREATE MEMORY TABLE APP.ITEM2(ID INTEGER)"},
                {"CREATE MEMORY TABLE OTHER.ITEM(ID INTEGER)"},
                {"GRANT SELECT ON TABLE APP.ITEM TO PUBLIC"}
            });
            if (sql.contains("FROM INFORMATION_SCHEMA.SYSTEM_TABLES")) return rows({{"MEMORY",false}});
            return QueryResult{};
        };
        CatalogNode table;
        table.kind="table"; table.schema="APP"; table.object=table.name="ITEM";
        QVERIFY(hsqlWritableBaseTable(db,table,cancellation()));
        QCOMPARE(db.bindings,(QVector<QVariant>{"APP","ITEM"}));
        const auto statements=readHsqlStructure(db,table,cancellation());
        QCOMPARE(statements,(QStringList{"CREATE MEMORY TABLE APP.ITEM(ID INTEGER PRIMARY KEY)",
                                        "CREATE INDEX APP.ITEM_IDX ON APP.ITEM(ID)"}));
        table.schema="SYSTEM_LOBS";
        QVERIFY(!hsqlWritableBaseTable(db,table,cancellation()));
    }

    void hsqlSplitsCompoundTriggerAndNextStatement() {
        const std::string script="CREATE TRIGGER APP.TR AFTER INSERT ON APP.T FOR EACH ROW BEGIN ATOMIC "
            "DECLARE V INTEGER DEFAULT 0; IF V=0 THEN SET V=1; END IF; "
            "SET V=CASE WHEN V=1 THEN 2 ELSE 0 END; END; VALUES 1;";
        const auto spans=sql::splitStatements(script,sql::Dialect::HsqlDb);
        QCOMPARE(spans.size(),size_t(2));
        const auto text=[&](const auto& span) {
            return QString::fromStdString(script.substr(span.begin,span.end-span.begin)).trimmed();
        };
        QVERIFY(text(spans.front()).endsWith("END"));
        QCOMPARE(text(spans.back()),QString("VALUES 1"));
    }

    void hsqlViewPreservesNativeCheckOptionsAndMenus() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::HsqlDb;
        const auto node=viewNode("APP","ITEMS");
        ViewCatalog db;
        db.answer=[](const QString& sql) {
            if (sql.contains("FROM INFORMATION_SCHEMA.VIEWS"))
                return rows({{"SELECT ID FROM APP.ITEM WITH LOCAL CHECK OPTION","LOCAL"}});
            if (sql.contains("FROM INFORMATION_SCHEMA.COLUMNS")) return rows({{"ID"}});
            return QueryResult{};
        };
        const auto source=readSourceDefinition(db,profile,node,cancellation());
        QCOMPARE(source.sql.count("CHECK OPTION"),1);
        QVERIFY(source.sql.contains(R"sql(CREATE VIEW "APP"."ITEMS" ("ID"))sql"));
        QVERIFY(nodeActions(node.kind,false,profile.driver).contains(NodeAction::EditSource));
        QVERIFY(nodeActions(node.kind,false,profile.driver).contains(NodeAction::DropCascade));
        QVERIFY(!nodeActions(node.kind,false,profile.driver).contains(NodeAction::CompileObject));
        QVERIFY(nodeActions("triggers",false,profile.driver).contains(NodeAction::NewSource));
    }

    void redshiftUsesNativeMaterializedDirectoryAndRefreshSettings() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Redshift;
        auto view=viewNode("ops","rollup");
        view.database="warehouse";
        view.kind="materializedView";
        ViewCatalog db;
        db.answer=[](const QString& sql) {
            if (sql=="SELECT current_database()") return rows({{"warehouse"}});
            if (sql.startsWith("SHOW TABLES FROM SCHEMA")) return rows(
                {{"warehouse","ops","rollup","VIEW","MATERIALIZED VIEW","analyst"},
                 {"warehouse","ops","base","TABLE","REGULAR TABLE","analyst"}},
                {"database_name","schema_name","table_name","table_type","table_subtype","owner"});
            if (sql.startsWith("SHOW VIEW")) return rows({{"SELECT k FROM ops.events"}});
            if (sql.contains("FROM pg_catalog.pg_class")) return rows({{41}});
            if (sql.contains("svv_mv_info")) return rows({{"f","t",1,300,"t"}},
                {"is_stale","autorefresh","state","autorefresh_interval","has_default_autorefresh_interval"});
            return QueryResult{};
        };
        const auto definition=readSourceDefinition(db,profile,view,cancellation());
        QCOMPARE(definition.node.tableProperties.value("refreshMode").toString(),QString("YES"));
        QVERIFY(definition.creationContext.value("readOnlyDefinition").toBool());
        QCOMPARE(materializedViewRefreshSql(profile,definition.node),
            QString(R"(REFRESH MATERIALIZED VIEW "ops"."rollup")"));
        QCOMPARE(catalogObjectChangeSql(profile,definition.node,CatalogObjectChange::SetMaterializedViewRefreshMode,"NO"),
            QString(R"(ALTER MATERIALIZED VIEW "ops"."rollup" AUTO REFRESH NO)"));
        using Change=CatalogObjectChange;
        QCOMPARE(definition.node.tableProperties.value("refreshInterval").toString(),QString("DEFAULT"));
        QCOMPARE(catalogObjectChangeSql(profile,definition.node,Change::SetMaterializedViewRefreshInterval,"86400"),
            QString(R"(ALTER MATERIALIZED VIEW "ops"."rollup" AUTO REFRESH YES INTERVAL 86400)"));
        QCOMPARE(catalogObjectChangeSql(profile,definition.node,Change::SetMaterializedViewRefreshInterval,"DEFAULT"),
            QString(R"(ALTER MATERIALIZED VIEW "ops"."rollup" AUTO REFRESH YES)"));
        QVERIFY_EXCEPTION_THROWN(catalogObjectChangeSql(profile,definition.node,Change::SetMaterializedViewRefreshInterval,"59"),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(catalogObjectChangeSql(profile,view,Change::SetMaterializedViewRefreshInterval,"3600"),
            std::runtime_error);
        view.database="different_database";
        QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db,profile,view,cancellation()),std::runtime_error);
    }
    void xuguViewDefinitionAndCompileUseNativeCatalog() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::XuguDb;
        auto view=viewNode("OPS","REPORT");
        ViewCatalog db;
        const auto ddl=QString("CREATE VIEW OPS.REPORT AS SELECT ID FROM OPS.EVENTS WITH READ ONLY;");
        db.answer=[&](const QString& sql) {
            if (sql.contains("FROM ALL_VIEWS")) return rows({{42,ddl,1,1,0,"", "2026-12-06"}});
            return QueryResult{};
        };
        const auto definition=readSourceDefinition(db,profile,view,cancellation());
        QCOMPARE(definition.sql,ddl);
        QCOMPARE(definition.node.key,QString("42"));
        QCOMPARE(db.bindings,QVector<QVariant>({"OPS","REPORT"}));
        QCOMPARE(catalogObjectChangeSql(profile,view,CatalogObjectChange::Compile),
            QString(R"(ALTER VIEW "OPS"."REPORT" RECOMPILE)"));
        view.key="43";
        QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db,profile,view,cancellation()),std::runtime_error);
    }
    void oscarMaterializedCatalogAndNativeRefreshUseExactIdentity() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Oscar;
        auto node=viewNode("OPS","DAILY");
        node.kind="materializedView";
        node.key="42";
        ViewCatalog db;
        db.answer=[](const QString& sql) -> QueryResult {
            if (sql.startsWith("SELECT MVIEWNAME,MVIEWOID")) return rows({{"DAILY",42,"D",true}});
            if (sql.startsWith("SELECT MVIEWOID, REFRESHMODE")) return rows({{42,"D",true,"2026-01-01",QVariant{}}});
            if (sql.contains("SYS_GET_VIEWDEF")) return rows({{"SELECT ID FROM EVENTS"}});
            return {};
        };
        const auto folder=loadOscarMaterializedViews(db,node,cancellation());
        QCOMPARE(folder.nodes.size(),1);
        QCOMPARE(folder.nodes.front().key,QString("42"));
        const auto definition=readSourceDefinition(db,profile,node,cancellation());
        QCOMPARE(definition.sql,QString("SELECT ID FROM EVENTS"));
        QCOMPARE(oscarMaterializedViewRefreshSql(profile,node),
            QString(R"NDG(CALL "PUBLIC"."DBMS_MVIEW"."REFRESH"('"OPS"."DAILY"', 'C'))NDG"));
        QCOMPARE(catalogObjectChangeSql(profile,node,CatalogObjectChange::SetMaterializedViewRewrite,"N"),
            QString(R"(ALTER MATERIALIZED VIEW "OPS"."DAILY" DISABLE QUERY REWRITE)"));
        QVERIFY_EXCEPTION_THROWN(catalogObjectChangeSql(profile,node,CatalogObjectChange::SetMaterializedViewRewrite,"Y"),std::runtime_error);
        node.key="43";
        QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db,profile,node,cancellation()),std::runtime_error);
    }
    void oscarMaterializedDefinitionRebuildKeepsOptionsAndRollsBack() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Oscar;
        auto node = viewNode("OPS", "DAILY");
        node.database = "OWNED";
        node.kind = "materializedView";
        node.key = "42";
        const auto cancel = cancellation();
        ViewCatalog db;
        bool created = false;
        bool dependency = false;
        bool privileged = false;
        bool transactionalDdl = true;
        db.metadata = [&](JdbcMetadata type, const QString&, const QString&) {
            return type == JdbcMetadata::TransactionalDdl ?
                rows({{transactionalDdl ? "true" : "false"}}) : QueryResult{};
        };
        db.answer = [&](const QString& sql) -> QueryResult {
            if (sql.startsWith("SELECT MVIEWOID, REFRESHMODE"))
                return rows({{created ? 43 : 42, "D", true, "2026-01-01", QVariant{}, "C", "2026-01-01"}});
            if (sql.startsWith("SELECT CURRENT_DATABASE(), CURRENT_USER_ID()"))
                return rows({{"OWNED", 7, 7, "DATA", !privileged}});
            if (sql.startsWith("SELECT ATTNAME FROM INFO_SCHEM.V_SYS_ATTRIBUTE"))
                return rows({{"ID"}});
            if (sql.contains("SYS_GET_VIEWDEF"))
                return rows({{created ? "SELECT ID + 1 AS ID FROM SRC" : "SELECT ID FROM SRC"}});
            if (sql.startsWith("DROP MATERIALIZED VIEW") && dependency) {
                QueryResult result;
                result.error = "dependent view";
                return result;
            }
            if (sql.startsWith("CREATE MATERIALIZED VIEW"))
                created = true;
            return {};
        };
        const auto before = readOscarView(db,profile,node,cancel);
        QVERIFY(!before.creationContext.value("readOnlyDefinition").toBool());
        QVERIFY(before.sql.contains("\"DAILY\" (\"ID\")"));
        QVERIFY(before.sql.contains("TABLESPACE \"DATA\" BUILD IMMEDIATE REFRESH COMPLETE ON DEMAND ENABLE QUERY REWRITE"));
        auto update = before.sql;
        update.replace("SELECT ID FROM SRC","SELECT ID + 1 AS ID FROM SRC");
        db.statements.clear();
        auto alteredOptions = update;
        alteredOptions.replace("ENABLE QUERY REWRITE","DISABLE QUERY REWRITE");
        const auto refused = replaceOscarMaterializedView(db,profile,before,node,alteredOptions,cancel);
        QVERIFY(!refused.applied);
        QVERIFY(db.statements.isEmpty());
        transactionalDdl = false;
        QVERIFY(!replaceOscarMaterializedView(db,profile,before,node,update,cancel).applied);
        QVERIFY(db.statements.isEmpty());
        transactionalDdl = true;

        dependency = true;
        const auto failed = replaceOscarMaterializedView(db,profile,before,node,update,cancel);
        QVERIFY(!failed.applied);
        QVERIFY(failed.rolledBack);
        QCOMPARE(db.statements.back(), QString("ROLLBACK"));
        QVERIFY(!created);
        db.statements.clear();
        privileged = true;
        const auto stale = replaceOscarMaterializedView(db,profile,before,node,update,cancel);
        QVERIFY(!stale.applied);
        QVERIFY(stale.rolledBack);
        QVERIFY(!db.statements.contains("DROP MATERIALIZED VIEW \"OPS\".\"DAILY\" RESTRICT"));

        privileged = dependency = false;
        db.statements.clear();
        const auto saved = replaceOscarMaterializedView(db,profile,before,node,update,cancel);
        QVERIFY2(saved.applied,qPrintable(saved.error));
        QCOMPARE(saved.definition.node.key, QString("43"));
        QCOMPARE(saved.definition.sql, update);
        QCOMPARE(db.statements.front(), QString("BEGIN"));
        QCOMPARE(db.statements[1], QString("SET TRANSACTION ISOLATION LEVEL SERIALIZABLE"));
        QCOMPARE(db.statements.back(), QString("COMMIT"));
    }
    void sunDbKeepsViewColumnAliasesAndRejectsChangingIdentity() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::SunDb;
        const auto view=viewNode("OPS","EVENT_REPORT");
        ViewCatalog db;
        int reads=0;
        bool identityChanges=false;
        db.answer=[&](const QString& sql) -> QueryResult {
            if (sql.contains("DICTIONARY_SCHEMA.ALL_OBJECTS"))
                return rows({{41,"2026-01-01","2026-01-02 "+QString::number(identityChanges ? ++reads : 1)}});
            if (sql.contains("INFORMATION_SCHEMA.VIEWS")) return rows({{"SELECT ID FROM EVENTS",true}});
            return {};
        };
        db.metadata=[](JdbcMetadata type,const QString& schema,const QString& name) -> QueryResult {
            if (type!=JdbcMetadata::Columns || schema!="OPS" || name!="EVENT_REPORT") return {};
            return rows({{"OPS","REPORT_ID","INTEGER",4,0}},
                        {"TABLE_SCHEM","COLUMN_NAME","TYPE_NAME","DATA_TYPE","NULLABLE"});
        };
        QVERIFY(nodeActions(view,false,profile.driver).contains(NodeAction::EditSource));
        const auto definition=readSourceDefinition(db,profile,view,cancellation());
        QCOMPARE(definition.sql,QString("CREATE VIEW \"OPS\".\"EVENT_REPORT\" (\"REPORT_ID\") AS\nSELECT ID FROM EVENTS;"));
        QCOMPARE(sourceDropSql(profile,view),QString("DROP VIEW \"OPS\".\"EVENT_REPORT\""));
        identityChanges=true;
        QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db,profile,view,cancellation()),std::runtime_error);
    }
    void gbase8sMaterializedCatalogAndOracleTriggerRespectMode() {
        ConnectionProfile p;
        p.driver=DatabaseKind::GBase8s;
        p.jdbcConnectionUrl="jdbc:gbasedbt-sqli://localhost:9088/lab:GBASEDBTSERVER=lab;SQLMODE=oracle";
        auto mv=viewNode("app","report");
        mv.database="lab";
        mv.kind="materializedView";
        auto native=informixObjectProfile(p,mv);
        QVERIFY(native.jdbcConnectionUrl.endsWith("SQLMODE=GBASE;DELIMIDENT=Y"));
        QVERIFY(gbase8sOracleMode(p));
        QVERIFY(gbase8sOracleMode(informixObjectProfile(p,mv,InformixSqlMode::Configured)));
        QVERIFY(!gbase8sOracleMode(native));
        QVERIFY(nodeActions("materializedView",true,p.driver).contains(NodeAction::EditSource));
        QCOMPARE(materializedViewRefreshSql(p,mv),QString("REFRESH MATERIALIZED VIEW \"app\".\"report\""));
        ViewCatalog db;
        db.answer=[](const QString& sql) -> QueryResult {
            if (sql.startsWith("SELECT DBINFO")) return rows({{"lab"}});
            if (sql.startsWith("SELECT t.tabname")) return rows({{"report",116}});
            if (sql.contains("SELECT tabid,version")) return rows({{116,27}});
            if (sql.contains("FROM sysviews")) return rows({{1,"create materialized view app.report build immediate "},
                {2,"refresh complete on demand as select id from source_table"}});
            return {};
        };
        auto folder=mv;
        folder.kind="materializedViews";
        auto list=loadCatalog(db,p,folder,cancellation());
        QCOMPARE(list.nodes.size(),1);
        QVERIFY(db.statements.back().contains("CREATE MATERIALIZED VIEW %"));
        auto definition=readSourceDefinition(db,p,list.nodes[0],cancellation());
        QVERIFY(definition.sql.startsWith("create materialized view"));
        auto plain=mv;
        plain.kind="view";
        QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db,p,plain,cancellation()),std::runtime_error);

        auto trigger=mv;
        trigger.kind="trigger";
        trigger.object=trigger.name="audit";
        trigger.tableProperties["triggerTable"]="events";
        auto sql=sourceTemplate(p,trigger);
        QVERIFY(gbase8sOracleTrigger(sql));
        QVERIFY(gbase8sOracleTriggerSql(p,trigger,sql,true).startsWith("CREATE OR REPLACE TRIGGER"));
        QVERIFY_EXCEPTION_THROWN(gbase8sOracleTriggerSql(p,trigger,sql+" DROP TABLE events;",false),std::runtime_error);
        sql.replace("events","other_events");
        QVERIFY_EXCEPTION_THROWN(gbase8sOracleTriggerSql(p,trigger,sql,true),std::runtime_error);
    }
    void informixUsesCatalogBoundOwnersAndCompleteSourceFragments() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Informix;
        profile.jdbcConnectionUrl="jdbc:informix-sqli://localhost:9088/lab:INFORMIXSERVER=lab;DELIMIDENT=n";
        auto view=viewNode("owner","report");
        view.database="lab";
        view.key="109";
        QCOMPARE(informixObjectProfile(profile,view).jdbcConnectionUrl,
                 QString("jdbc:informix-sqli://localhost:9088/lab:INFORMIXSERVER=lab;DELIMIDENT=Y"));
        QVERIFY(profile.jdbcConnectionUrl.endsWith("DELIMIDENT=n"));
        QCOMPARE(informixPageClause(80,21),QString("SKIP 80 FIRST 21 "));
        QVERIFY_EXCEPTION_THROWN(informixPageClause(-1,21),std::runtime_error);
        ViewCatalog database;
        database.answer=[](const QString& sql) -> QueryResult {
            if (sql.startsWith("SELECT DBINFO")) return rows({{"lab"}});
            if (sql.contains("FROM systables WHERE owner")) return rows({{109,31}});
            if (sql.contains("FROM sysviews")) return rows({{0,"CREATE VIEW owner."},{1,"report AS SELECT 1 FROM seed"}});
            return {};
        };
        auto source=readSourceDefinition(database,profile,view,cancellation());
        QCOMPARE(source.sql,QString("CREATE VIEW owner.report AS SELECT 1 FROM seed"));
        QCOMPARE(source.node.key,QString("109"));
        auto other=view;
        other.database="other";
        QVERIFY_EXCEPTION_THROWN(readSourceDefinition(database,profile,other,cancellation()),std::runtime_error);
        view.key="110";
        QVERIFY_EXCEPTION_THROWN(readSourceDefinition(database,profile,view,cancellation()),std::runtime_error);

        auto trigger=view;
        trigger.kind="trigger";
        trigger.name=trigger.object="log_change";
        trigger.key="300";
        trigger.tableProperties["triggerTable"]="app_table";
        trigger.tableProperties["triggerTableOwner"]="app";
        QVERIFY(nodeActions("triggers",true,profile.driver).contains(NodeAction::NewSource));
        QVERIFY(nodeActions("trigger",true,profile.driver).contains(NodeAction::EditSource));
        QVERIFY(sourceTemplate(profile,trigger).contains("INSERT ON \"app\".\"app_table\""));
        database.answer=[](const QString& sql) -> QueryResult {
            if (sql.startsWith("SELECT DBINFO")) return rows({{"lab"}});
            if (sql.contains("FROM systriggers")) return rows({{300,"app","app_table",200,"E"}});
            if (sql.contains("datakey='D'")) return rows({{1,"CREATE TRIGGER owner.log_change INSERT ON app.app_table"}});
            if (sql.contains("datakey='A'")) return rows({{1,"AFTER (EXECUTE PROCEDURE audit_insert())"}});
            return {};
        };
        source=readSourceDefinition(database,profile,trigger,cancellation());
        QVERIFY(source.sql.endsWith("AFTER (EXECUTE PROCEDURE audit_insert())"));
        QCOMPARE(source.node.tableProperties["triggerTable"].toString(),QString("app_table"));

        CatalogNode sequence;
        sequence.kind="sequence";
        sequence.schema="owner";
        sequence.object="serial";
        sequence.database="lab";
        QCOMPARE(sequenceRenameSql(profile,sequence,"renamed"),QString("RENAME SEQUENCE \"owner\".\"serial\" TO \"renamed\""));
        QVERIFY(!supportsSequenceCascade(profile.driver));
    }
    void menusFollowCapabilities() {
        for(auto kind:{DatabaseKind::SQLite, DatabaseKind::MySQL, DatabaseKind::MariaDB,
                      DatabaseKind::TiDB, DatabaseKind::OceanBase, DatabaseKind::PolarDbMySql,
                      DatabaseKind::PostgreSQL, DatabaseKind::PolarDbPostgres, DatabaseKind::TimescaleDb,
                      DatabaseKind::CockroachDb, DatabaseKind::YugabyteDb, DatabaseKind::Kingbase,
                      DatabaseKind::UxDb, DatabaseKind::GaussDb, DatabaseKind::OpenGauss,
                      DatabaseKind::Oracle, DatabaseKind::OceanBaseOracle, DatabaseKind::SQLServer,
                      DatabaseKind::H2, DatabaseKind::Db2, DatabaseKind::DuckDb, DatabaseKind::Dameng,
                      DatabaseKind::CustomMySql, DatabaseKind::Dolt, DatabaseKind::GreatSql, DatabaseKind::GoldenDb,
                      DatabaseKind::TdSql, DatabaseKind::PolarDbX, DatabaseKind::PolarDbXStandard,
                      DatabaseKind::CustomPostgres, DatabaseKind::Doltgres, DatabaseKind::Cloudberry,
                      DatabaseKind::OpenTenBase, DatabaseKind::HighGo, DatabaseKind::Vastbase,
                      DatabaseKind::GBase8c, DatabaseKind::IvorySql, DatabaseKind::MogDb,
                      DatabaseKind::ClickHouse, DatabaseKind::Doris, DatabaseKind::StarRocks,
                      DatabaseKind::SelectDb, DatabaseKind::Trino, DatabaseKind::PrestoSql, DatabaseKind::Databend}) {
            QVERIFY2(supportsSourceDesign(kind,"view"),qPrintable(databaseKindKey(kind)));
            const auto actions=nodeActions("view",true,kind);
            for(auto action:{NodeAction::Preview,NodeAction::NewQuery,NodeAction::EditSource,
                             NodeAction::NewSource,NodeAction::DropSource,NodeAction::ObjectProperties})
                QVERIFY(actions.contains(action));
            QVERIFY(!actions.contains(NodeAction::EditConnection));
            QVERIFY(nodeActions("views",true,kind).contains(NodeAction::NewSource));
            QVERIFY(nodeActions("schema",true,kind).contains(NodeAction::NewSourceList));
        }
        for(auto kind:{DatabaseKind::Redis,DatabaseKind::MongoDb,DatabaseKind::Unknown})
            QVERIFY(!supportsSourceDesign(kind,"view"));
        QVERIFY(nodeActions("view",true,DatabaseKind::MySQL).contains(NodeAction::RenameObject));
        for(auto k:{DatabaseKind::GreatSql,DatabaseKind::PolarDbXStandard,DatabaseKind::Cloudberry,DatabaseKind::IvorySql})
            QVERIFY(nodeActions("view",true,k).contains(NodeAction::RenameObject));
        for(auto kind:{DatabaseKind::SQLite,DatabaseKind::MySQL,DatabaseKind::PostgreSQL,DatabaseKind::Oracle,DatabaseKind::SQLServer})
            QVERIFY(nodeActions("view",true,kind).contains(NodeAction::GenerateSql));
    }
    void objectRenameUsesTheSameDialectForAvailabilityAndPreview() {
        auto node = viewNode("owned.schema", "old.view");
        node.database = "owned.db";
        ConnectionProfile profile;
        using Change = CatalogObjectChange;
        const auto sql = [&](const QString& name) { return catalogObjectChangeSql(profile, node, Change::Rename, name); };
        profile.driver = DatabaseKind::GreatSql;
        QVERIFY(nodeActions(node, true, profile.driver).contains(NodeAction::RenameObject));
        QCOMPARE(sql("new`view"), QString("RENAME TABLE `owned.db`.`old.view` TO `owned.db`.`new``view`"));
        profile.driver = DatabaseKind::Oracle;
        QVERIFY(nodeActions(node, true, profile.driver).contains(NodeAction::RenameObject));
        QCOMPARE(sql("new\"view"), QString("RENAME \"old.view\" TO \"new\"\"view\""));
        profile.driver = DatabaseKind::PostgreSQL;
        QCOMPARE(sql("new.view"), QString("ALTER VIEW \"owned.schema\".\"old.view\" RENAME TO \"new.view\""));
        profile.driver = DatabaseKind::ClickHouse;
        QVERIFY(!nodeActions(node, true, profile.driver).contains(NodeAction::RenameObject));
        QVERIFY_EXCEPTION_THROWN(sql("new.view"), std::runtime_error);
        node.key = "07189160-216c-4444-a37b-d061a23c18f7";
        node.detail = "View";
        QVERIFY(nodeActions(node, true, profile.driver).contains(NodeAction::RenameObject));
        QVERIFY(sql("new.view").startsWith("RENAME TABLE"));
        node.detail = "WindowView";
        QVERIFY(!nodeActions(node, true, profile.driver).contains(NodeAction::RenameObject));
        QVERIFY_EXCEPTION_THROWN(sql("new.view"), std::runtime_error);
        profile.driver = DatabaseKind::SQLServer;
        node.tableProperties["sqlServerIndexed"] = true;
        node.key="37";
        QVERIFY(nodeActions(node, true, profile.driver).contains(NodeAction::RenameObject));
        QVERIFY(nodeActions(node, true, profile.driver).contains(NodeAction::EditSource));
    }
    void ivorySqlPreservesForceViewSourceAndItsCreationMode() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::IvorySql;
        auto node=viewNode("Case_Schema","VIEW_1");
        ViewCatalog db;
        db.answer=[](const QString& sql) {
            if (sql.contains("pg_force_view")) return rows({{"i"}});
            return rows({{"CREATE FORCE VIEW \"Case_Schema\".\"view_1\" AS SELECT mixed FROM missing_table"}});
        };
        const auto definition=readSourceDefinition(db,profile,node,cancellation());
        QVERIFY(definition.sql.startsWith("CREATE FORCE VIEW U&\"Case_Schema\".U&\"VIEW_1\""));
        QCOMPARE(definition.creationContext["ivoryForceViewMode"].toString(),QString("interchange"));
        QCOMPARE(db.bindings,QVector<QVariant>({"Case_Schema","VIEW_1"}));
        QCOMPARE(catalogObjectChangeSql(profile,node,CatalogObjectChange::Compile),
                 QString("ALTER VIEW U&\"Case_Schema\".U&\"VIEW_1\" COMPILE"));
    }
    void oracleMaterializedViewDistinguishesFullDdlFromQueryText() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Oracle;
        auto node = viewNode("Owner Name", "Cached Report");
        node.kind = "materializedView";
        ViewCatalog db;
        const QString ddl = "CREATE MATERIALIZED VIEW \"Owner Name\".\"Cached Report\" "
                            "BUILD DEFERRED REFRESH COMPLETE ON DEMAND AS SELECT 1 FROM dual";
        db.answer = [&](const QString&) { return rows({{ddl}}); };
        const auto token = cancellation();
        QCOMPARE(readSourceDefinition(db, profile, node, token).sql, ddl);
        QCOMPARE(db.bindings, (QVector<QVariant>{node.object, node.schema}));
        QVERIFY(db.statements.constLast().contains("SYS.DBMS_METADATA.GET_DDL"));
        bool truncatedQuery = false;
        db.answer = [&](const QString& sql) {
            if (sql.contains("GET_DDL")) {
                QueryResult result;
                result.error = "ORA-31603";
                return result;
            }
            if (sql.contains("REFRESH_METHOD")) return rows({{"COMPLETE", "DEMAND", "N", "UNUSABLE", ""}});
            if (!sql.contains("SELECT query FROM all_mviews")) return QueryResult{};
            auto result = rows({{"SELECT 1 FROM dual"}});
            result.cellTruncated = truncatedQuery;
            return result;
        };
        const auto details = readCatalogObjectDetails(db, profile, node, token);
        QVERIFY(details.incompleteDefinition);
        QCOMPARE(details.sql, QString("SELECT 1 FROM dual"));
        QVERIFY(details.warning.contains("ORA-31603"));
        truncatedQuery = true;
        QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db, profile, node, token), std::runtime_error);
    }
    void oracleMaterializedViewChangesUseNativeClauses() {
        using Change = CatalogObjectChange;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Oracle;
        auto node = viewNode("Owner", "Daily Summary");
        node.kind = "materializedView";
        const auto changes = materializedViewSettings(profile.driver);
        QVERIFY(changes.contains(Change::SetMaterializedViewLogging));
        QVERIFY(changes.contains(Change::SetMaterializedViewParallel));
        QVERIFY(changes.contains(Change::SetMaterializedViewComment));
        const QString prefix = "ALTER MATERIALIZED VIEW \"Owner\".\"Daily Summary\"";
        QCOMPARE(catalogObjectChangeSql(profile, node, Change::SetMaterializedViewLogging, "nologging"),
                 prefix + " NOLOGGING");
        QCOMPARE(catalogObjectChangeSql(profile, node, Change::SetMaterializedViewParallel, "8"),
                 prefix + " PARALLEL 8");
        QCOMPARE(catalogObjectChangeSql(profile, node, Change::SetMaterializedViewParallel, "1"),
                 prefix + " NOPARALLEL");
        QCOMPARE(catalogObjectChangeSql(profile, node, Change::SetMaterializedViewComment, "Owner's summary"),
                 QString("COMMENT ON MATERIALIZED VIEW \"Owner\".\"Daily Summary\" IS 'Owner''s summary'"));
        QVERIFY_EXCEPTION_THROWN(
            catalogObjectChangeSql(profile, node, Change::SetMaterializedViewParallel, "0"),
            std::runtime_error);
    }
    void oracleRoutineInputsUseTheirOwnFormalParameters() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Oracle;
        profile.version = DatabaseVersion::Oracle19;
        SourceDefinition routine;
        routine.node = viewNode("Owner", "Dispatch");
        routine.node.kind = "procedure";
        const auto parameter = [](const QString& name, const QString& type, bool defaulted = false) {
            CatalogNode node;
            node.name = name;
            node.detail = type;
            node.tableProperties["defaulted"] = defaulted;
            return node;
        };
        routine.parameters = {parameter("P_OPTION", "IN NUMBER", true),
            parameter("P_OUT", "OUT NUMBER"), parameter("P_NULL_WORD", "IN VARCHAR2"),
            parameter("P_FLAG", "IN/OUT PL/SQL BOOLEAN"), parameter("P_ROWS", "OUT REF CURSOR")};
        const auto call = oracleRoutineCallSql(profile, routine, {{0, "DEFAULT"}, {2, "'NULL'"}, {3, "TRUE"}});
        QVERIFY(!call.contains("\"P_OPTION\" =>"));
        QVERIFY(call.contains("v_p2 NUMBER := NULL"));
        QVERIFY(call.contains("v_p3 VARCHAR2(32767) := 'NULL'"));
        QVERIFY(call.contains("\"P_OUT\" => v_p2, \"P_NULL_WORD\" => v_p3, \"P_FLAG\" => v_p4"));
        QVERIFY(call.contains("v_p4_text := CASE WHEN v_p4"));
        QVERIFY(call.contains("IF v_p5%ISOPEN THEN SYS.DBMS_SQL.RETURN_RESULT(v_p5)"));
        QVERIFY_EXCEPTION_THROWN(oracleRoutineCallSql(profile, routine, {{1, "5"}}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(oracleRoutineCallSql(profile, routine, {{2, "'x'; NULL"}}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(oracleRoutineCallSql(profile, routine, {{2, "DEFAULT"}}), std::runtime_error);
        routine.node.kind = "function";
        routine.parameters = {parameter("RETURN", "RETURN NUMBER"), parameter("P_IN", "IN NUMBER")};
        const auto function = oracleRoutineCallSql(profile, routine, {{1, "123"}});
        QVERIFY(function.contains("v_result := \"Owner\".\"Dispatch\"(\"P_IN\" => v_p1);"));
        QVERIFY(function.contains("OPEN v_output FOR SELECT v_result AS result"));
    }
    void oceanBaseObjectChangesUseTheVendorSyntax() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::OceanBaseOracle;
        using Change = CatalogObjectChange;
        auto node = viewNode("Owner", "Report");
        QVERIFY(nodeActions(node, true, profile.driver).contains(NodeAction::RenameObject));
        QCOMPARE(catalogObjectChangeSql(profile, node, Change::Rename, "New Report"),
            QString("RENAME \"Report\" TO \"New Report\""));
        QVERIFY(!supportsObjectCascade(profile.driver, "view"));
        node.kind = "sequence";
        QCOMPARE(catalogObjectChangeSql(profile, node, Change::Rename, "New Report"),
            QString("RENAME \"Report\" TO \"New Report\""));
        QVERIFY(!supportsObjectCascade(profile.driver, "sequence"));
        node.kind = "table";
        QCOMPARE(catalogObjectChangeSql(profile, node, Change::DropCascade),
            QString("DROP TABLE \"Owner\".\"Report\" CASCADE CONSTRAINTS"));
        node.kind = "materializedView";
        QVERIFY(supportsSourceDesign(profile.driver, node.kind));
        QVERIFY(materializedViewRefreshSql(profile, node).contains("DBMS_MVIEW.REFRESH(list =>"));
        QCOMPARE(catalogObjectChangeSql(profile, node, Change::SetMaterializedViewParallel, "2"),
            QString("ALTER MATERIALIZED VIEW \"Owner\".\"Report\" PARALLEL 2"));
        QCOMPARE(catalogObjectChangeSql(profile, node, Change::SetMaterializedViewNestedRefresh, "CONSISTENT"),
            QString("ALTER MATERIALIZED VIEW \"Owner\".\"Report\" REFRESH CONSISTENT"));
        ViewCatalog db;
        const auto ddl = sourceTemplate(profile, node);
        db.answer = [&](const QString& statement) {
            return statement.count('?') == 2 ? rows({{ddl}}) : QueryResult{};
        };
        const auto definition = readSourceDefinition(db, profile, node, cancellation());
        QCOMPARE(definition.sql, ddl);
        QCOMPARE(db.bindings, (QVector<QVariant>{"Report", "Owner"}));
    }
    void oceanBaseMySqlMaterializedViewsUseTenantCatalogAndNativeCommands() {
        using Change = CatalogObjectChange;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::OceanBase;
        profile.database = "sample";
        auto node = viewNode({}, "mv1");
        node.database = profile.database;
        auto ordinary = node;
        node.kind = "materializedView";
        ViewCatalog db;
        db.version = "5.7.25-OceanBase_CE-v4.4.2.2";
        auto definition = QString("CREATE MATERIALIZED VIEW `sample`.`mv1` REFRESH COMPLETE ON DEMAND AS SELECT 1");
        db.answer = [&](const QString& sql) {
            if (sql.contains("WHERE 1=0")) return rows({},{"MVIEW_NAME"});
            return rows({{"mv1",definition}},{"View","Create View"});
        };
        const auto cancel = cancellation();
        QVERIFY(oceanBaseMySqlMaterializedViewsAvailable(db,cancel));
        QCOMPARE(readSourceDefinition(db,profile,node,cancel).sql,definition);
        QCOMPARE(db.statements.last(),QString("SHOW CREATE TABLE `sample`.`mv1`"));
        QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db,profile,ordinary,cancel),std::runtime_error);
        QCOMPARE(catalogObjectChangeSql(profile,node,Change::Drop),QString("DROP MATERIALIZED VIEW `sample`.`mv1`"));
        QCOMPARE(catalogObjectChangeSql(profile,node,Change::RefreshMaterializedView),
                 QString("CALL DBMS_MVIEW.REFRESH(CONVERT(X'6d7631' USING utf8mb4))"));
        QCOMPARE(catalogObjectChangeSql(profile,node,Change::SetMaterializedViewParallel,"2"),
                 QString("ALTER MATERIALIZED VIEW `sample`.`mv1` PARALLEL 2"));
        QCOMPARE(catalogObjectChangeSql(profile,ordinary,Change::Compile),
                 QString("ALTER VIEW `sample`.`mv1` COMPILE"));
        QCOMPARE(catalogObjectChangeSql(profile,node,Change::Rename,"mv2"),
                 QString("RENAME TABLE `sample`.`mv1` TO `sample`.`mv2`"));
        db.version = "5.7.25-OceanBase_CE-v4.2.5.0";
        QVERIFY(!oceanBaseMySqlMaterializedViewsAvailable(db,cancel));
    }
    void polarDbMySqlUsesKernelVersionAndNativeMaterializedViewStatements() {
        using Change = CatalogObjectChange;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::PolarDbMySql;
        profile.database = "data";
        auto node = viewNode({}, "mv");
        node.database = profile.database;
        node.kind = "materializedView";
        ViewCatalog db;
        db.version = "8.0.13";
        QString kernel = "8.0.1.1.50";
        QString ddl = "CREATE MATERIALIZED VIEW `data`.`mv` REFRESH COMPLETE ON DEMAND AS SELECT 1";
        db.answer = [&](const QString& sql) {
            if (sql == "SHOW VARIABLES LIKE 'polardb_version'") return rows({{"polardb_version",kernel}});
            if (sql.contains("mysql.view_materialized_info")) throw std::runtime_error("catalog grant denied");
            if (sql.contains("information_schema.views")) return rows({{"mv"}},{"TABLE_NAME"});
            if (sql.startsWith("SHOW CREATE VIEW ")) return rows({{"mv",ddl}},{"View","Create View"});
            throw std::runtime_error("Unexpected SQL in offline PolarDB catalog fixture");
        };
        const auto cancel = cancellation();
        QVERIFY(!polarDbMySqlMaterializedViewsAvailable(db,cancel));
        kernel = "8.0.1.1.51";
        QVERIFY(polarDbMySqlMaterializedViewsAvailable(db,cancel));
        kernel = "8.0.2.2.30";
        QVERIFY(!polarDbMySqlMaterializedViewsAvailable(db,cancel));
        kernel = "8.0.2.2.31.1";
        QVERIFY(polarDbMySqlMaterializedViewsAvailable(db,cancel));
        QCOMPARE(readSourceDefinition(db,profile,node,cancel).sql,ddl);
        QCOMPARE(db.statements.last(),QString("SHOW CREATE VIEW `data`.`mv`"));
        auto folder = node;
        folder.kind = "materializedViews";
        const auto catalog = loadCatalog(db,profile,folder,cancel);
        QVERIFY2(catalog.error.isEmpty(),qPrintable(catalog.error));
        QCOMPARE(catalog.nodes.size(),1);
        QCOMPARE(catalog.nodes.front().kind,QString("materializedView"));
        QCOMPARE(catalogObjectChangeSql(profile,node,Change::Drop),QString("DROP MATERIALIZED VIEW `data`.`mv`"));
        QCOMPARE(catalogObjectChangeSql(profile,node,Change::RefreshMaterializedView),QString("REFRESH MATERIALIZED VIEW `data`.`mv`"));
        QCOMPARE(catalogObjectChangeSql(profile,node,Change::SetMaterializedViewTaskState,"STOP"),
                 QString("STOP MATERIALIZED VIEW TASK FOR TABLE `data`.`mv`"));
        QCOMPARE(catalogObjectChangeSql(profile,node,Change::SetMaterializedViewTaskState,"RESTART"),
                 QString("RESTART MATERIALIZED VIEW TASK FOR TABLE `data`.`mv`"));
        QVERIFY_EXCEPTION_THROWN(catalogObjectChangeSql(profile,node,Change::SetMaterializedViewTaskState,"ALL"),std::runtime_error);
        ddl = "CREATE VIEW `data`.`mv` AS SELECT 1";
        QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db,profile,node,cancel),std::runtime_error);
    }
    void polarDbXSeparatesMaterializedStorageAndSchedulesItsRefresh() {
        using Change = CatalogObjectChange;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::PolarDbX;
        profile.database = "owned";
        ViewCatalog db;
        db.answer = [&](const QString& sql) {
            if (sql == "SHOW FULL TABLES FROM `owned`")
                return rows({{"base","BASE TABLE"},{"report","BASE TABLE"},{"report_Materialized","VIEW"},
                             {"normal","VIEW"}},{"Tables_in_owned","Table_type"});
            if (sql == "SHOW CREATE VIEW `owned`.`report_Materialized`")
                return rows({{"report_Materialized","CREATE VIEW `report_Materialized` AS SELECT id FROM base"}},
                            {"View","Create View"});
            throw std::runtime_error("Unexpected SQL in offline PolarDB-X fixture");
        };
        auto node = viewNode({}, "report");
        node.database = profile.database;
        node.kind = "materializedView";
        const auto cancel = cancellation();
        QCOMPARE(readSourceDefinition(db,profile,node,cancel).sql,
                 QString("CREATE MATERIALIZED VIEW `owned`.`report` AS SELECT id FROM base"));
        const auto catalog = readPolarDbXRelations(db,profile.database,cancel);
        QCOMPARE(catalog.rows.size(),3);
        QCOMPARE(catalog.rows.at(1).value(1).toString(),QString("materializedView"));
        QCOMPARE(catalog.rows.last().value(1).toString(),QString("view"));
        QCOMPARE(catalogObjectChangeSql(profile,node,Change::RefreshMaterializedView),
                 QString("REFRESH MATERIALIZED VIEW `owned`.`report`"));
        QCOMPARE(catalogObjectChangeSql(profile,node,Change::CreateMaterializedViewSchedule,"0 0 3 * * ?"),
                 QString("CREATE SCHEDULE FOR REFRESH_MATERIALIZED_VIEW ON `owned`.`report` CRON '0 0 3 * * ?'"));
        QCOMPARE(catalogObjectChangeSql(profile,node,Change::SetMaterializedViewTaskState,"PAUSE:17"),
                 QString("PAUSE SCHEDULE 17"));
        QVERIFY_EXCEPTION_THROWN(catalogObjectChangeSql(profile,node,Change::SetMaterializedViewTaskState,"PAUSE:0"),std::runtime_error);
        node.object = "base";
        QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db,profile,node,cancel),std::runtime_error);
    }
    void greatSqlUsesItsNativeMaterializedViewCatalog() {
        using Change = CatalogObjectChange;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::GreatSql;
        profile.database = "owned";
        ViewCatalog db;
        const QString ddl = "CREATE MATERIALIZED VIEW \"report\" BUILD DEFERRED REFRESH COMPLETE ON DEMAND AS SELECT id FROM items";
        db.answer = [&](const QString& query) {
            if (query.startsWith("SELECT VIEW_SCHEMA,VIEW_NAME"))
                return rows({}, {"VIEW_SCHEMA","VIEW_NAME"});
            if (query.startsWith("SELECT VIEW_NAME, CASE FLUSH_MODE"))
                return rows({{"report","COMPLETE"}},{"VIEW_NAME","FLUSH_MODE"});
            if (query.startsWith("SELECT * FROM information_schema.tables")) {
                if (!query.contains("NOT EXISTS (SELECT 1 FROM information_schema.MATERIALIZED_VIEWS"))
                    throw std::runtime_error("Ordinary table listing includes materialized storage");
                return rows({{"items","InnoDB"}},{"TABLE_NAME","ENGINE"});
            }
            if (query.startsWith("SHOW CREATE MATERIALIZED VIEW "))
                return rows({{"report",ddl}},{"Materialized View","Create Materialized View"});
            throw std::runtime_error("Unexpected SQL in GreatSQL materialized view fixture");
        };
        auto node = viewNode({},"report");
        node.database = profile.database;
        node.kind = "materializedView";
        const auto cancel = cancellation();
        QVERIFY(greatSqlMaterializedViewsAvailable(db,cancel));
        const auto definition = readSourceDefinition(db,profile,node,cancel);
        QCOMPARE(definition.sql,ddl);
        QVERIFY(definition.creationContext["readOnlyDefinition"].toBool());
        QCOMPARE(rewriteSourceTarget(ddl,profile,node),QString("CREATE MATERIALIZED VIEW `owned`.`report` BUILD DEFERRED "
                                                               "REFRESH COMPLETE ON DEMAND AS SELECT id FROM items"));
        auto folder = node;
        folder.kind = "materializedViews";
        const auto views = loadCatalog(db,profile,folder,cancel);
        QVERIFY2(views.error.isEmpty(),qPrintable(views.error));
        QCOMPARE(views.nodes.size(),1);
        QCOMPARE(views.nodes.front().kind,QString("materializedView"));
        folder.kind = "tables";
        const auto tables = loadCatalog(db,profile,folder,cancel);
        QVERIFY2(tables.error.isEmpty(),qPrintable(tables.error));
        QCOMPARE(tables.nodes.size(),1);
        QCOMPARE(tables.nodes.front().object,QString("items"));
        QCOMPARE(catalogObjectChangeSql(profile,node,Change::SetMaterializedViewComment,"owner's report"),
                 QString("ALTER TABLE `owned`.`report` COMMENT='owner''s report'"));
        QCOMPARE(catalogObjectChangeSql(profile,node,Change::Drop),QString("DROP MATERIALIZED VIEW `owned`.`report`"));
        QVERIFY(!supportsMaterializedViewRefresh(profile.driver));
    }
    void oceanBasePrimaryKeyReplacementUsesOneNativeOperation() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::OceanBaseOracle;
        TableDefinition original;
        original.exists = true;
        original.node = viewNode("Owner", "Report");
        original.node.kind = "table";
        TableColumn oldKey, newKey;
        oldKey.name = oldKey.originalName = "OLD_ID";
        oldKey.type = newKey.type = "NUMBER";
        oldKey.primaryKey = 1;
        newKey.name = newKey.originalName = "NEW_ID";
        original.columns = {oldKey, newKey};

        auto edit = original;
        edit.columns.removeFirst();
        edit.columns[0].primaryKey = 1;
        QCOMPARE(tableChangeSql(profile, original, edit),
            (QStringList{"ALTER TABLE \"Owner\".\"Report\" MODIFY PRIMARY KEY (\"NEW_ID\")",
                         "ALTER TABLE \"Owner\".\"Report\" DROP COLUMN \"OLD_ID\""}));
        edit = original;
        edit.columns[0].primaryKey = 0;
        QCOMPARE(tableChangeSql(profile, original, edit),
            (QStringList{"ALTER TABLE \"Owner\".\"Report\" DROP PRIMARY KEY"}));
    }
    void aliasCatalogAndDefinitionsUseTheViewDialect() {
        for(auto k:{DatabaseKind::GreatSql,DatabaseKind::Dolt,DatabaseKind::TdSql,
                    DatabaseKind::GoldenDb,DatabaseKind::PolarDbX,DatabaseKind::PolarDbXStandard,
                    DatabaseKind::CustomMySql,DatabaseKind::SelectDb}) {
            ConnectionProfile p;p.driver=k;p.database="wrong_default";
            auto n=viewNode({},"quoted.view");n.database="owned.db";ViewCatalog db;
            const auto ddl="CREATE VIEW `owned.db`.`quoted.view` AS SELECT 1 AS id";
            db.answer=[&](const QString& q){
                if(q.startsWith("SHOW CREATE"))return rows({{n.object,ddl,"utf8mb4","utf8mb4_bin"}},
                    {"View","Create View","character_set_client","collation_connection"});
                return rows({{n.object,"VIEW"}});
            };
            QCOMPARE(tableQualifiedName(p,n),QString("`owned.db`.`quoted.view`"));
            QCOMPARE(readSourceDefinition(db,p,n,cancellation()).sql,ddl);
            QVERIFY(db.statements.last().contains("`owned.db`.`quoted.view`"));
            auto folder=n;folder.kind="views";
            const auto catalog=loadCatalog(db,p,folder,cancellation());
            QVERIFY2(catalog.error.isEmpty(),qPrintable(catalog.error));QCOMPARE(catalog.nodes.size(),1);
            QCOMPARE(catalog.nodes[0].object,n.object);QCOMPARE(catalog.nodes[0].database,n.database);
            QVERIFY(nodeActions("database",true,k).contains(NodeAction::NewSourceList));
        }
        for(auto k:{DatabaseKind::CustomPostgres,DatabaseKind::Doltgres,DatabaseKind::Cloudberry,
                    DatabaseKind::OpenTenBase,DatabaseKind::HighGo,DatabaseKind::Vastbase,
                    DatabaseKind::GBase8c,DatabaseKind::IvorySql,DatabaseKind::MogDb}) {
            ConnectionProfile p;p.driver=k;auto n=viewNode("owned.schema","quoted.view");ViewCatalog db;
            db.answer=[](const QString& q){
                if(q.contains("unnest"))return rows({{"security_barrier=true"}});
                if(q.contains("pg_attribute"))return rows({{"column.alias"}});
                return rows({{"SELECT 1 AS original"}});
            };
            const auto d=readSourceDefinition(db,p,n,cancellation());
            const auto expected=k==DatabaseKind::IvorySql
                ? QString("U&\"owned.schema\".U&\"quoted.view\" (U&\"column.alias\") WITH (security_barrier=true)")
                : QString("\"owned.schema\".\"quoted.view\" (\"column.alias\") WITH (security_barrier=true)");
            QVERIFY2(d.sql.contains(expected),qPrintable(d.sql));
            QVERIFY(db.statements.first().contains("pg_get_viewdef"));
        }
    }
    void analyticalDefinitionsAreFullAndSpecialViewsAreProtected() {
        for(auto k:{DatabaseKind::ClickHouse,DatabaseKind::Doris,DatabaseKind::StarRocks,
                    DatabaseKind::SelectDb,DatabaseKind::Trino,DatabaseKind::PrestoSql,DatabaseKind::Databend}) {
            ConnectionProfile p;p.driver=k;auto n=viewNode({},"view_owned");n.database="owned";
            if(isTrinoFamily(k))n.schema="app";
            auto ddl=sourceTemplate(p,n);
            if(k==DatabaseKind::Databend)ddl.replace("SELECT 1 AS id;","SELECT * FROM (SELECT 1 AS original) v(renamed);");
            ViewCatalog db;bool truncated=false,special=false;
            db.answer=[&](const QString&){
                const auto sql=special?QString("CREATE MATERIALIZED VIEW owned.view_owned AS SELECT 1"):ddl;
                auto r=(isAnalyticalMySql(viewSqlKind(k)) || k==DatabaseKind::Databend)?
                    rows({{n.object,sql}},{"View",k==DatabaseKind::Databend?"Create Table":"Create View"}):rows({{sql}});
                r.cellTruncated=truncated;return r;
            };
            const auto definition=readSourceDefinition(db,p,n,cancellation());
            QCOMPARE(definition.sql,ddl);
            QVERIFY(db.statements.first().startsWith((k==DatabaseKind::ClickHouse || k==DatabaseKind::Databend)?"SHOW CREATE TABLE":"SHOW CREATE VIEW"));
            truncated=true;QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db,p,n,cancellation()),std::runtime_error);
            truncated=false;special=true;QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db,p,n,cancellation()),std::runtime_error);
        }
        auto n=viewNode();n.detail="MaterializedView";
        auto actions=nodeActions(n,true,DatabaseKind::ClickHouse);
        QVERIFY(actions.contains(NodeAction::Preview));QVERIFY(!actions.contains(NodeAction::EditSource));
        QVERIFY(!actions.contains(NodeAction::DropSource));
        ConnectionProfile p;p.driver=DatabaseKind::ClickHouse;
        QVERIFY_EXCEPTION_THROWN(catalogObjectChangeSql(p,n,CatalogObjectChange::Drop),std::runtime_error);
        ViewCatalog special;const auto ddl=QString("CREATE MATERIALIZED VIEW main.view_owned ENGINE=Memory AS SELECT 1");
        special.answer=[&](const QString&){return rows({{ddl}});};
        const auto details=readCatalogObjectDetails(special,p,n,cancellation());
        QVERIFY(details.error.isEmpty());QCOMPARE(details.sql,ddl);
    }
    void threePartIdentityCannotEscapeSelectedCatalog() {
        ConnectionProfile p;p.driver=DatabaseKind::Trino;p.host="127.0.0.1";p.port=1;
        auto n=viewNode("own.schema","quoted.view");n.database="own.catalog";
        const auto rewritten=rewriteSourceTarget("CREATE VIEW old_catalog.old_schema.old_view SECURITY INVOKER AS SELECT 'old_catalog.old_schema.old_view' AS id",p,n);
        QVERIFY(rewritten.startsWith("CREATE VIEW \"own.catalog\".\"own.schema\".\"quoted.view\" SECURITY INVOKER"));
        QVERIFY(rewritten.contains("SELECT 'old_catalog.old_schema.old_view'"));
        SourceDefinition fresh;fresh.node=n;
        const auto bad=applySourceChanges(p,fresh,n,"CREATE VIEW other.\"own.schema\".\"quoted.view\" AS SELECT 1",false,cancellation());
        QVERIFY(bad.error.contains("名称"));QVERIFY(!bad.applied);
        const auto conditional=applySourceChanges(p,fresh,n,"CREATE VIEW IF NOT EXISTS \"own.catalog\".\"own.schema\".\"quoted.view\" AS SELECT 1",false,cancellation());
        QVERIFY(conditional.error.contains("IF NOT EXISTS"));
    }
    void analyticalAlterPreservesViewOptionsAndColumnComments() {
        for(auto k:{DatabaseKind::Doris,DatabaseKind::StarRocks,DatabaseKind::SelectDb}) {
            ConnectionProfile p;p.driver=k;
            const auto baseline=QString("CREATE VIEW `owned`.`v` (`c` COMMENT 'column') COMMENT 'view' SECURITY INVOKER AS SELECT 1");
            auto next=baseline;next.replace("SELECT 1","SELECT 8");next.replace("SECURITY INVOKER","security invoker");
            const auto alter=viewAlterStatement(p,next,baseline);
            QVERIFY(alter.startsWith("ALTER VIEW"));QVERIFY(alter.contains("`c` COMMENT 'column'"));
            QVERIFY(!alter.contains("COMMENT 'view'"));QVERIFY(!alter.contains("SECURITY"));QVERIFY(alter.contains("SELECT 8"));
            next.replace("COMMENT 'view'","COMMENT 'changed'");
            QVERIFY_EXCEPTION_THROWN(viewAlterStatement(p,next,baseline),std::runtime_error);
        }
    }
    void dremioResolvesCatalogFoldersAndPreservesQuotedTarget() {
        ConnectionProfile profile; profile.driver=DatabaseKind::Dremio;
        ViewCatalog db;
        db.answer=[](const QString& sql) {
            if (sql.startsWith("SELECT SCHEMA_NAME"))
                return rows({{"lake"},{"lake.country.example"}});
            if (sql.contains("FROM sys.\"tables\""))
                return rows({{"sales","[lake, country.example, sales]"}});
            if (sql.contains("FROM sys.views"))
                return rows({{"report","[lake, country.example, report]"}});
            if (sql.contains("FROM INFORMATION_SCHEMA.\"TABLES\"") && sql.contains("'lake.country.example'"))
                return rows({{"sales","TABLE"},{"report","VIEW"}});
            if (sql==R"(SHOW CREATE VIEW "lake"."country.example"."report")") {
                auto result=rows({{"lake.country.example.report","CREATE VIEW report AS SELECT 1 AS id"}});
                result.columns={"path","sql_definition"};
                return result;
            }
            QueryResult error; error.error="unexpected query"; return error;
        };
        const auto root=loadCatalog(db,profile,{},cancellation());
        QCOMPARE(root.nodes.size(),3);
        auto folder=root.nodes.at(1);
        QCOMPARE(folder.name,QString("lake.country.example"));
        QCOMPARE(folder.schema,QString(R"("lake"."country.example")"));
        folder.kind="views";
        const auto views=loadCatalog(db,profile,folder,cancellation());
        QCOMPARE(views.nodes.size(),1);
        const auto view=views.nodes.front();
        const auto definition=readSourceDefinition(db,profile,view,cancellation());
        QCOMPARE(definition.sql,QString("CREATE VIEW report AS SELECT 1 AS id"));
        QCOMPARE(sourceDropSql(profile,view),QString(R"(DROP VIEW "lake"."country.example"."report")"));
        auto ambiguous=view;
        ambiguous.schema="lake.country.example";
        QVERIFY_EXCEPTION_THROWN(viewQualifiedName(profile,ambiguous),std::runtime_error);
    }
    void dremioIcebergPrimaryKeysAreReadAndChangedInOneStatement() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Dremio;
        auto node=viewNode("lake","sales");
        node.kind="table";
        ViewCatalog db;
        const auto property=QString(R"json("EAAAAAgACAAAAAQAAAAAAAwAAAAIAAAAAAAAAAIAAAAYAAAAJAAAAAYACAAEAAAAAAAAAAAAAAAQAAAAFAAAAAAAAAAAAAAAIAAAABQAAAACAAAASUQAAAAAAAAAAAAABQAAAGxhYmVsAAAAAAAAAA==")json");
        auto stored=property;
        db.answer=[&](const QString& sql) {
            if (sql.startsWith("DESCRIBE TABLE")) return rows({{"id","INT","YES",10,0},{"label","VARCHAR","YES",0,0}},
                {"COLUMN_NAME","DATA_TYPE","IS_NULLABLE","NUMERIC_PRECISION","NUMERIC_SCALE"});
            if (sql.startsWith("SHOW TBLPROPERTIES")) return (stored.isEmpty()
                ? rows({},{"TABLE_PROPERTY_NAME","TABLE_PROPERTY_VALUE"})
                : rows({{"dremio.primary_key",stored}},{"TABLE_PROPERTY_NAME","TABLE_PROPERTY_VALUE"}));
            QueryResult unsupported;
            unsupported.error="SHOW CREATE requires a versioned catalog";
            return unsupported;
        };
        const auto token=cancellation();
        const auto original=readTableDefinition(db,profile,node,token);
        QCOMPARE(original.columns[0].primaryKey,1);
        QCOMPARE(original.columns[1].primaryKey,2);
        QVERIFY(original.columns[0].nullable);
        auto folder=node;
        folder.kind="primaryKeys";
        const auto directory=loadCatalog(db,profile,folder,token);
        QCOMPARE(directory.nodes.size(),1);
        QCOMPARE(directory.nodes.front().detail,QString("id, label"));
        auto reordered=original;
        reordered.columns[0].primaryKey=2;
        reordered.columns[1].primaryKey=1;
        QCOMPARE(tableChangeSql(profile,original,reordered),
                 QStringList({R"(ALTER TABLE "lake"."sales" ADD PRIMARY KEY ("label", "id"))"}));
        auto removed=original;
        removed.columns[0].primaryKey=removed.columns[1].primaryKey=0;
        QCOMPARE(tableChangeSql(profile,original,removed),
                 QStringList({R"(ALTER TABLE "lake"."sales" DROP PRIMARY KEY)"}));
        stored.clear();
        const auto without=readTableDefinition(db,profile,node,token);
        auto added=without;
        added.columns[0].primaryKey=1;
        QCOMPARE(tableChangeSql(profile,without,added),
                 QStringList({R"(ALTER TABLE "lake"."sales" ADD PRIMARY KEY ("id"))"}));
        added.columns[1].name="changed";
        QVERIFY_EXCEPTION_THROWN(tableChangeSql(profile,without,added),std::runtime_error);
        stored=QString(R"json("AAAA")json");
        QVERIFY_EXCEPTION_THROWN(readTableDefinition(db,profile,node,token),std::runtime_error);
    }
    void dremioFieldChangesCommitIndependently() {
        ConnectionProfile profile; profile.driver=DatabaseKind::Dremio;
        TableDefinition input;
        input.node=viewNode("lake","sales");
        input.node.kind="table";
        TableColumn id; id.name="id"; id.type="INT"; id.nullable=false; input.columns<<id;
        QCOMPARE(tableChangeSql(profile,{},input),QStringList{R"(CREATE TABLE "lake"."sales" ("id" INT NOT NULL))"});
        auto prior=input;
        prior.exists=true; prior.columns.first().originalName="id";
        input=prior;
        input.columns.first().name="sale_id";
        input.columns.first().type="BIGINT";
        QCOMPARE(tableChangeSql(profile,prior,input),
                 QStringList{R"(ALTER TABLE "lake"."sales" CHANGE COLUMN "id" "sale_id" BIGINT)"});
        TableColumn status; status.name="status"; status.type="VARCHAR"; input.columns<<status;
        QVERIFY_EXCEPTION_THROWN(tableChangeSql(profile,prior,input),std::runtime_error);
    }
    void prestoSql350UsesRestrictedNamespaceDropAndStartsNewMaterializationRevision() {
        ConnectionProfile p;p.driver=DatabaseKind::PrestoSql;p.database="lake.data";
        NamespaceDraft draft;draft.kind=NamespaceKind::Schema;draft.name="owned.schema";
        QCOMPARE(namespaceSql(p,draft),QString(R"(CREATE SCHEMA "lake.data"."owned.schema";)"));
        QCOMPARE(dropNamespaceSql(p,draft.kind,draft.name),QString(R"(DROP SCHEMA "lake.data"."owned.schema" RESTRICT;)"));
        QVERIFY_EXCEPTION_THROWN(dropNamespaceSql(p,draft.kind,draft.name,true),std::runtime_error);
        auto n=viewNode("owned.schema","by_day");n.kind="materializedView";n.database=p.database;
        const auto actions=nodeActions(n,true,p.driver);
        QVERIFY(actions.contains(NodeAction::DropSource));
        QVERIFY(actions.contains(NodeAction::RefreshMaterializedView));
        QVERIFY(actions.contains(NodeAction::EditSource));
        ViewCatalog catalog;
        catalog.answer=[](const QString& statement) {
            if (statement.startsWith("SHOW CREATE MATERIALIZED VIEW"))
                return rows({{"CREATE MATERIALIZED VIEW by_day AS SELECT 1"}});
            QueryResult error;error.error="unexpected query";return error;
        };
        const auto definition=readSourceDefinition(catalog,p,n,cancellation());
        QVERIFY(definition.creationContext.value("readOnlyDefinition").toBool());
        const auto revision=materializedViewRevisionDraft(p,definition,"BY_DAY_NEXT");
        QVERIFY(!revision.exists);
        QCOMPARE(revision.node.object,QString("by_day_next"));
        QCOMPARE(revision.sql,QString(R"(CREATE MATERIALIZED VIEW "lake.data"."owned.schema"."by_day_next" AS SELECT 1)"));
        QVERIFY_EXCEPTION_THROWN(materializedViewRevisionDraft(p,definition,"BY_DAY"),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(materializedViewRevisionDraft(p,definition,"st_00000000000000000000000000000000"),
            std::runtime_error);
        auto different=definition;
        different.sql.replace("by_day","another");
        QVERIFY_EXCEPTION_THROWN(materializedViewRevisionDraft(p,different,"by_day_next"),std::runtime_error);
        auto invalid=definition;
        invalid.sql+="; DROP TABLE x;";
        QVERIFY_EXCEPTION_THROWN(materializedViewRevisionDraft(p,invalid,"by_day_next"),std::runtime_error);
        p.readOnly=true;
        QVERIFY_EXCEPTION_THROWN(materializedViewRevisionDraft(p,definition,"by_day_next"),std::runtime_error);
    }
    void materializedRefreshIsIndependentFromDirectoryRefresh() {
        auto n=viewNode("quoted.schema","view's.name");n.kind="materializedView";n.database="owned.catalog";
        for(auto k:{DatabaseKind::PostgreSQL,DatabaseKind::PolarDbPostgres,DatabaseKind::TimescaleDb,DatabaseKind::Oracle,DatabaseKind::Trino}) {
            ConnectionProfile p;p.driver=k;
            const auto sql=catalogObjectChangeSql(p,n,CatalogObjectChange::RefreshMaterializedView);
            QVERIFY(sql.contains(k==DatabaseKind::Oracle?"DBMS_MVIEW.REFRESH":"REFRESH MATERIALIZED VIEW"));
            if(k==DatabaseKind::Oracle)QVERIFY(sql.contains("view''s.name"));
            if(k==DatabaseKind::Trino)QVERIFY(sql.contains("\"owned.catalog\".\"quoted.schema\""));
            const auto actions=nodeActions(n,true,k);
            QVERIFY(actions.contains(NodeAction::Refresh));QVERIFY(actions.contains(NodeAction::RefreshMaterializedView));
            QCOMPARE(actions.contains(NodeAction::EditSource), usesPostgresCatalogDdl(k) || k==DatabaseKind::Trino);
            QVERIFY(actions.contains(NodeAction::DropSource));
            p.readOnly=true;QVERIFY_EXCEPTION_THROWN(materializedViewRefreshSql(p,n),std::runtime_error);
            p.readOnly=false;p.http.enabled=true;QVERIFY_EXCEPTION_THROWN(materializedViewRefreshSql(p,n),std::runtime_error);
        }
        QVERIFY(!nodeActions(n,true,DatabaseKind::SQLite).contains(NodeAction::RefreshMaterializedView));
    }
    void gbase8aMaterializedViewsUseExactVirtualClusterAndNativeCommands() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::GBase8a;
        CatalogNode parent;
        parent.kind="database";
        parent.name=parent.database="SALES";
        ViewCatalog db;
        bool enabled=true;
        db.answer=[&](const QString& sql) {
            if (sql.startsWith("SHOW GLOBAL VARIABLES"))
                return rows({{"gcluster_enable_mview",enabled?"1":"0"}});
            if (sql=="SELECT COALESCE(VC(),'')") return rows({{"vc-123"}});
            if (sql=="SELECT VC()") return rows({{"vc-123"}});
            if (sql=="SHOW VCS") return rows({{"vc-123","analytics"}});
            if (sql.contains("FROM gclusterdb.view_status"))
                return rows({{19,"ROLLUP","COMPLETE","DEMAND"}});
            if (sql.startsWith("SHOW CREATE VIEW"))
                return rows({{"ROLLUP",R"(CREATE MATERIALIZED VIEW `SALES`.`ROLLUP` REFRESH COMPLETE ON DEMAND AS SELECT id FROM sales.transactions)"}},
                            {"View","Create View"});
            if (sql.contains("FROM information_schema.tables"))
                return rows({{"ROLLUP","VIEW"},{"REPORT","VIEW"}});
            return QueryResult{};
        };
        const auto folders=loadCatalog(db,profile,parent,cancellation());
        QVERIFY(std::any_of(folders.nodes.cbegin(),folders.nodes.cend(),[](const auto& item) {
            return item.kind=="materializedViews";
        }));
        parent.kind="materializedViews";
        const auto catalog=loadCatalog(db,profile,parent,cancellation());
        QCOMPARE(catalog.nodes.size(),1);
        QCOMPARE(db.bindings,QVector<QVariant>({"vc-123","SALES"}));
        const auto node=catalog.nodes.front();
        QCOMPARE(node.key,QString("19"));
        const auto definition=readSourceDefinition(db,profile,node,cancellation());
        QCOMPARE(definition.node.tableProperties.value("gbaseMaterializedRefreshTime").toString(),QString("DEMAND"));
        QCOMPARE(catalogObjectChangeSql(profile,node,CatalogObjectChange::RefreshMaterializedView),
            QString("REFRESH VIEW `SALES`.`ROLLUP`"));
        QCOMPARE(catalogObjectChangeSql(profile,node,CatalogObjectChange::Drop),
            QString("DROP VIEW `SALES`.`ROLLUP`"));
        QVERIFY(sourceTemplate(profile,node).contains("REFRESH COMPLETE ON DEMAND"));
        const auto draft=materializedViewRevisionDraft(profile,definition,"ROLLUP_NEW");
        QVERIFY(draft.sql.startsWith("CREATE MATERIALIZED VIEW `SALES`.`ROLLUP_NEW`"));
        QCOMPARE(draft.node.tableProperties.value("gbaseMaterializedClusterId").toString(),QString("vc-123"));
        auto stale=node;
        stale.key="42";
        QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db,profile,stale,cancellation()),std::runtime_error);
        stale=node;
        stale.tableProperties["gbaseMaterializedClusterId"]="vc-456";
        QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db,profile,stale,cancellation()),std::runtime_error);
        parent.kind="views";
        QCOMPARE(loadCatalog(db,profile,parent,cancellation()).nodes.front().object,QString("REPORT"));
        enabled=false;
        QVERIFY_EXCEPTION_THROWN(verifyGbaseMaterializedScope(db,node,cancellation()),std::runtime_error);
    }
    void h2MaterializedCatalogHidesBackingTablesAndUsesNativeScript() {
        ConnectionProfile p; p.driver=DatabaseKind::H2; p.database="mem:fixture";
        ViewCatalog db;
        db.version="2.5.252 (2026-09-23)";
        db.answer=[](const QString& sql) {
            if (sql.startsWith("SELECT TABLE_NAME,TABLE_TYPE,TABLE_CLASS"))
                return rows({{"readings","BASE TABLE","org.h2.mvstore.db.MVTable","raw"},
                             {"rollup","VIEW","org.h2.table.MaterializedView","daily"},
                             {"rollup$1","BASE TABLE","org.h2.mvstore.db.MVTable",""},
                             {"other$1","BASE TABLE","org.h2.mvstore.db.MVTable",""}});
            if (sql==R"(SCRIPT NODATA NOPASSWORDS NOSETTINGS NOVERSION SCHEMA "owned")")
                return rows({{"CREATE USER IF NOT EXISTS A PASSWORD '' ADMIN;"},
                             {R"(CREATE FORCE MATERIALIZED VIEW "owned"."rollup" AS SELECT 1 AS ID;)"},
                             {R"(CREATE TABLE "owned"."rollup$1"(ID INTEGER);)"}});
            if (sql==R"(SELECT * FROM "owned"."rollup" FETCH FIRST 0 ROWS ONLY)") {
                QueryResult r; r.columns={"ID"};r.columnTypes={"INTEGER"};return r;
            }
            QueryResult result;result.error="unexpected query: "+sql;return result;
        };
        CatalogNode folder;folder.kind="tables";folder.schema="owned";
        const auto tables=loadCatalog(db,p,folder,cancellation());
        QCOMPARE(tables.nodes.size(),2);
        QCOMPARE(tables.nodes.last().object,QString("other$1"));
        folder.kind="views";
        QVERIFY(loadCatalog(db,p,folder,cancellation()).nodes.isEmpty());
        folder.kind="materializedViews";
        const auto listed=loadCatalog(db,p,folder,cancellation());
        QCOMPARE(listed.nodes.size(),1);
        const auto view=listed.nodes.front();
        const auto d=readSourceDefinition(db,p,view,cancellation());
        QCOMPARE(d.sql,QString(R"(CREATE MATERIALIZED VIEW "owned"."rollup" AS SELECT 1 AS ID;)"));
        QVERIFY(d.creationContext.value("readOnlyDefinition").toBool());
        QCOMPARE(readTableDefinition(db,p,view,cancellation(),false).columns.front().name,QString("ID"));
        QVERIFY(nodeActions(view,true,p.driver).contains(NodeAction::EditSource));
        const auto revision=materializedViewRevisionDraft(p,d,"ROLLOUT");
        QVERIFY(!revision.exists);
        QCOMPARE(revision.sql,QString(R"(CREATE MATERIALIZED VIEW "owned"."ROLLOUT" AS SELECT 1 AS ID;)"));
        QVERIFY_EXCEPTION_THROWN(materializedViewRevisionDraft(p,d,"rollup"),std::runtime_error);
        QCOMPARE(materializedViewRefreshSql(p,view),QString(R"(REFRESH MATERIALIZED VIEW "owned"."rollup")"));
        const auto ordinary=viewNode("owned","normal");
        QCOMPARE(catalogObjectChangeSql(p,ordinary,CatalogObjectChange::Compile),QString(R"(ALTER VIEW "owned"."normal" RECOMPILE)"));
        QCOMPARE(catalogObjectChangeSql(p,ordinary,CatalogObjectChange::DropCascade),QString(R"(DROP VIEW "owned"."normal" CASCADE)"));
        p.database="fixture-file";
        const auto fileDefinition=readSourceDefinition(db,p,view,cancellation());
        QVERIFY(!fileDefinition.creationContext.value("h2MaterializedRevisionAvailable").toBool());
        QVERIFY_EXCEPTION_THROWN(materializedViewRevisionDraft(p,fileDefinition,"ROLLOUT"),std::runtime_error);
        p.database="mem:fixture";
        db.version="2.3.232 (2024-08-11)";
        const auto legacyDefinition=readSourceDefinition(db,p,view,cancellation());
        QCOMPARE(legacyDefinition.sql,d.sql);
        QVERIFY(!legacyDefinition.creationContext.value("h2MaterializedRevisionAvailable").toBool());
        QVERIFY_EXCEPTION_THROWN(materializedViewRevisionDraft(p,legacyDefinition,"ROLLOUT"),std::runtime_error);
        db.version="2.1.214";
        QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db,p,view,cancellation()),std::runtime_error);
        p.driver=DatabaseKind::H2Legacy;
        const auto groups=loadCatalog(db,p,viewNode("owned",{}),cancellation());
        QVERIFY(!supportsSourceDesign(p.driver,"materializedView"));
        QVERIFY(!supportsMaterializedViewRefresh(p.driver));
        QVERIFY(supportsSourceDesign(p.driver,"procedure"));
        QCOMPARE(accountEngine(p.driver),AccountEngine::H2);
        QCOMPARE(catalogObjectChangeSql(p,ordinary,CatalogObjectChange::Compile),QString(R"(ALTER VIEW "owned"."normal" RECOMPILE)"));
    }
    void h2DefinitionPreservesColumnAliasesAndRejectsTruncation() {
        ConnectionProfile p; p.driver=DatabaseKind::H2;
        auto n=viewNode("PUBLIC","VIEW_OWNED"); ViewCatalog db;
        bool truncated=false;
        db.answer=[&](const QString& sql) {
            if(sql.contains("INFORMATION_SCHEMA.COLUMNS")) {
                auto r=rows({{"RENAMED"}});r.truncated=truncated;return r;
            }
            return rows({{"SELECT 1 AS ORIGINAL"}});
        };
        auto d=readSourceDefinition(db,p,n,cancellation());
        QVERIFY(d.sql.contains("(\"RENAMED\") AS\nSELECT 1 AS ORIGINAL"));
        QVERIFY(d.sql.contains("\"PUBLIC\".\"VIEW_OWNED\""));
        truncated=true;
        QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db,p,n,cancellation()),std::runtime_error);
    }
    void postgresCompatibleDefinitionsPreserveOptionsAndColumns() {
        for(auto kind:{DatabaseKind::PostgreSQL,DatabaseKind::Kingbase,DatabaseKind::UxDb,
                      DatabaseKind::GaussDb,DatabaseKind::OpenGauss,DatabaseKind::YugabyteDb}) {
            ConnectionProfile p;p.driver=kind;auto n=viewNode("public");ViewCatalog db;
            QString option="security_barrier=true";
            const QString attributes=kind==DatabaseKind::Kingbase ? "sys_catalog.sys_attribute" :
                kind==DatabaseKind::UxDb ? "ux_catalog.ux_attribute" : "pg_attribute";
            db.answer=[&](const QString& sql){
                if(sql.contains("unnest"))return rows({{option}});
                if(sql.contains(attributes))return rows({{"alias"}});
                return rows({{"SELECT 1 AS original;"}});
            };
            auto d=readSourceDefinition(db,p,n,cancellation());
            QVERIFY(d.sql.contains("(\"alias\") WITH (security_barrier=true)"));
            option="unknown_option=true";
            QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db,p,n,cancellation()),std::runtime_error);
        }
    }
    void mysqlViewRetainsSecurityAndCharacterContext() {
        ConnectionProfile p;p.driver=DatabaseKind::MySQL;auto n=viewNode();n.database="owned";
        ViewCatalog db;const QString sql="CREATE ALGORITHM=MERGE DEFINER=`owner`@`localhost` SQL SECURITY INVOKER VIEW `owned`.`view_owned` AS SELECT 1 AS id";
        db.answer=[&](const QString&){return rows({{"view_owned",sql,"utf8mb4","utf8mb4_bin"}},
            {"View","Create View","character_set_client","collation_connection"});};
        const auto d=readSourceDefinition(db,p,n,cancellation());QCOMPARE(d.sql,sql);
        QCOMPARE(d.creationContext["character_set_client"].toString(),QString("utf8mb4"));
        QCOMPARE(d.creationContext["collation_connection"].toString(),QString("utf8mb4_bin"));
    }
    void fullDefinitionSourcesAndSqlServerSessionOptions() {
        auto n=viewNode("app");ViewCatalog db;
        const QString sql="CREATE VIEW app.view_owned AS SELECT 1 AS id";
        db.answer=[&](const QString& query){
            if(query.contains("sys.sql_modules"))return rows({{false,true,0,37}},{"uses_ansi_nulls","uses_quoted_identifier","has_indexes","object_id"});
            if(query.startsWith("SHOW CREATE"))return rows({{"view_owned",sql}},{"view_name","create_statement"});
            return rows({{sql}});
        };
        for(auto kind:{DatabaseKind::Db2,DatabaseKind::Dameng,DatabaseKind::DuckDb,DatabaseKind::CockroachDb,DatabaseKind::SQLServer}) {
            ConnectionProfile p;p.driver=kind;
            auto d=readSourceDefinition(db,p,n,cancellation());QCOMPARE(d.sql,sql);
            if(kind==DatabaseKind::SQLServer) {
                QVERIFY(!d.creationContext["ansiNulls"].toBool());
                QVERIFY(d.creationContext["quotedIdentifier"].toBool());
            }
        }
        QVERIFY(db.statements.join('\n').contains("SYSCAT.VIEWS"));
        QVERIFY(db.statements.join('\n').contains("DBMS_METADATA.GET_DDL('VIEW'"));
    }
    void postgresMaterializedViewEditReplaysMetadataOrRollsBack() {
        ViewCatalog fixture;
        fixture.version="16.4";
        auto node=viewNode("reporting","summary");
        node.kind="materializedView";
        node.database="sample";
        node.key="25";
        bool rebuilt=false, blockDrop=false, rolledBack=false;
        fixture.answer=[&](const QString& sql) {
            if (sql.startsWith("SELECT pg_catalog.current_database(),n.nspname,c.relname,c.oid"))
                return rows({{"sample","reporting","summary",rebuilt?"26":"25",rebuilt?"SELECT 2 AS id;":"SELECT 1 AS id;",
                              "reports","t","heap","fast","A report","f","8"}});
            if (sql.startsWith("SELECT a.attname,pg_catalog.col_description")) return rows({{"id","Report ID","f"}});
            if (sql.startsWith("SELECT opt.option_name")) return rows({{"fillfactor","85"}});
            if (sql.startsWith("SELECT i.relname,pg_catalog.pg_get_indexdef"))
                return rows({{"summary_idx","CREATE UNIQUE INDEX summary_idx ON reporting.summary USING btree (id)",
                              "t","t","f","Unique ID","f","index storage"}});
            if (sql.startsWith("SELECT a.grantee::text"))
                return rows({{"8","reports","SELECT","f","8"},{"9","reader","SELECT","f","8"}});
            if (sql.startsWith("DROP MATERIALIZED VIEW") && blockDrop)
                throw std::runtime_error("Other objects depend on the materialized view");
            if (sql.startsWith("CREATE MATERIALIZED VIEW")) rebuilt=true;
            if (sql=="ROLLBACK") { rebuilt=false; rolledBack=true; }
            return QueryResult{};
        };
        ConnectionProfile p;
        p.driver=DatabaseKind::PostgreSQL;
        p.database=node.database;
        const auto cancel=cancellation();
        const auto before=readSourceDefinition(fixture,p,node,cancel);
        QVERIFY(before.sql.contains(R"sql(TABLESPACE "fast" AS)sql"));
        QVERIFY(before.sql.contains(R"sql("fillfactor" = E'85')sql"));
        const auto script=postgresMaterializedViewScript(before);
        QVERIFY(script.contains(R"sql(COMMENT ON INDEX "reporting"."summary_idx")sql"));
        QVERIFY(script.contains(R"sql(ALTER INDEX "reporting"."summary_idx" SET TABLESPACE "index storage")sql"));
        QVERIFY(script.contains(R"sql(GRANT SELECT ON TABLE "reporting"."summary" TO "reader")sql"));
        auto updated=before.sql;
        updated.replace("SELECT 1","SELECT 2");
        blockDrop=true;
        const auto failure=replacePostgresMaterializedView(fixture,p,before,node,updated,cancel);
        QVERIFY(failure.rolledBack);
        QVERIFY(rolledBack);
        QVERIFY(!rebuilt);
        blockDrop=false;
        const auto success=replacePostgresMaterializedView(fixture,p,before,node,updated,cancel);
        QVERIFY2(success.applied,qPrintable(success.error));
        QCOMPARE(success.definition.node.key,QString("26"));
        QVERIFY(fixture.statements.contains(R"sql(ALTER INDEX "reporting"."summary_idx" SET TABLESPACE "index storage")sql"));
        QCOMPARE(fixture.statements.last(),QString("COMMIT"));
    }
    void customJdbcPostgresMaterializedViewsBindAndPreserveCatalogIdentity() {
        using K=DatabaseKind;
        const auto makeNode=[](const QString& product) {
            auto node=viewNode("reporting","summary");
            node.kind="materializedView";
            node.database="sample";
            node.tableProperties["jdbcViewProduct"]=product;
            node.tableProperties["jdbcViewVersion"]="16.3";
            return node;
        };
        for (const auto driver:{K::CustomJdbc,K::JdbcX}) {
            ConnectionProfile profile;
            profile.driver=driver;
            auto node=makeNode("PostgreSQL");
            QCOMPARE(genericJdbcViewDialect(node),K::PostgreSQL);
            QVERIFY(nodeActions(node,true,driver).contains(NodeAction::EditSource));
            QVERIFY(nodeActions(node,true,driver).contains(NodeAction::DropSource));
            auto folder=node;
            folder.kind="materializedViews";
            QVERIFY(nodeActions(folder,true,driver).contains(NodeAction::NewSource));
            QCOMPARE(genericJdbcViewSaveSql(node,sourceTemplate(profile,node),false),
                "CREATE MATERIALIZED VIEW \"reporting\".\"summary\" AS\nSELECT 1 AS id;");
            QCOMPARE(sourceDropSql(profile,node),"DROP MATERIALIZED VIEW \"reporting\".\"summary\" RESTRICT");

            bool rebuilt=false, rejectDrop=true, boundIdentity=false;
            ViewCatalog fixture;
            fixture.answer=[&](const QString& statement) {
                if (statement.startsWith("SELECT pg_catalog.current_database()")) {
                    boundIdentity=statement.contains("n.nspname=? AND c.relname=?") &&
                        fixture.bindings==QVector<QVariant>{"reporting","summary"};
                    return rows({{"sample","reporting","summary",rebuilt?"26":"25",
                                  rebuilt?"SELECT 2 AS id;":"SELECT 1 AS id;","reports",true,
                                  "heap","fast","note",false,"8"}});
                }
                if (statement.startsWith("SELECT a.attname,pg_catalog.col_description"))
                    return rows({{"id",{},false}});
                if (statement.startsWith("SELECT a.grantee::text"))
                    return rows({{"8","reports","SELECT",false,"8"}});
                if (statement.startsWith("DROP MATERIALIZED VIEW") && rejectDrop) {
                    QueryResult denied;
                    denied.error="dependent view";
                    return denied;
                }
                if (statement.startsWith("CREATE MATERIALIZED VIEW")) rebuilt=true;
                return QueryResult{};
            };
            const auto token=cancellation();
            const auto before=readPostgresMaterializedView(fixture,profile,node,token);
            QVERIFY(boundIdentity);
            auto sql=before.sql;
            sql.replace("SELECT 1","SELECT 2");
            sql=genericJdbcViewSaveSql(before.node,sql,true);
            const auto failed=replacePostgresMaterializedView(fixture,profile,before,before.node,sql,token);
            QVERIFY(failed.rolledBack);
            QVERIFY(!rebuilt);
            rejectDrop=false;
            const auto saved=replacePostgresMaterializedView(fixture,profile,before,before.node,sql,token);
            QVERIFY2(saved.applied,qPrintable(saved.error));
            QCOMPARE(saved.definition.node.key,"26");
            QCOMPARE(fixture.statements.constLast(),"COMMIT");
            QVERIFY(!nodeActions(makeNode("H2"),true,driver).contains(NodeAction::EditSource));
        }
    }

    void cloudberryMaterializedViewKeepsIncrementalPlacement() {
        auto node=viewNode("reporting","summary");
        node.kind="materializedView";
        node.database="sample";
        node.key="25";
        ConnectionProfile p;
        p.driver=DatabaseKind::Cloudberry;
        p.database=node.database;
        ViewCatalog db;
        bool rebuilt=false, changedPlacement=true;
        db.answer=[&](const QString& statement) {
            if (statement.startsWith("SELECT pg_catalog.current_database(),n.nspname,c.relname,c.oid"))
                return rows({{"sample","reporting","summary",rebuilt?"26":"25","SELECT 1 AS id;",
                              "reports","t","heap","fast",{},"f","8",
                              rebuilt && changedPlacement ? "DISTRIBUTED RANDOMLY" : "DISTRIBUTED BY (id)",
                              true,false,"p"}});
            if (statement.startsWith("SELECT a.attname,pg_catalog.col_description"))
                return rows({{"id",{},"f"}});
            if (statement.startsWith("CREATE INCREMENTAL MATERIALIZED VIEW")) rebuilt=true;
            if (statement=="ROLLBACK") rebuilt=false;
            return QueryResult{};
        };
        const auto before=readPostgresMaterializedView(db,p,node,cancellation());
        QVERIFY(before.sql.startsWith("CREATE INCREMENTAL MATERIALIZED VIEW "));
        QVERIFY(before.sql.endsWith("WITH DATA\nDISTRIBUTED BY (id);"));
        const auto wrong=replacePostgresMaterializedView(db,p,before,node,before.sql,cancellation());
        QVERIFY(wrong.rolledBack);
        QVERIFY(!rebuilt);
        changedPlacement=false;
        const auto right=replacePostgresMaterializedView(db,p,before,node,before.sql,cancellation());
        QVERIFY2(right.applied,qPrintable(right.error));
        QCOMPARE(right.definition.node.key,QString("26"));
    }
    void sqlServerIndexedDefinitionRetainsIndexPlacementAndNativeOptions() {
        auto node = viewNode("dbo", "indexed");
        node.key = "37";
        node.tableProperties["sqlServerIndexed"] = true;
        ViewCatalog fixture;
        fixture.version = "16.00.1000";
        fixture.answer = [&](const QString& sql) {
            if (sql.contains("sys.sql_modules"))
                return rows({{true,true,1,37}});
            if (sql.startsWith("SELECT i.index_id,d.name")) {
                if (!sql.contains("i.optimize_for_sequential_key") || !sql.contains("p.xml_compression"))
                    throw std::runtime_error("SQL Server version-specific catalog fields missing");
                return rows({{1,"view storage","FG","PAGE",1,1,0},{2,"view storage","FG","NONE",0,0,0}});
            }
            if (sql.startsWith("SELECT i.index_id,i.name,i.type"))
                return rows({{1,"ix_key",1,true,false,false,false,{},false,false,80,1,false,false,"key",false,true,true},
                             {2,"ix_other",2,false,false,false,false,{},true,false,0,1,true,false,"other",false,true,true}});
            return rows({{"CREATE VIEW [dbo].[indexed] WITH SCHEMABINDING AS SELECT id AS [key] FROM [dbo].[items]"}});
        };
        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLServer;
        const auto definition = readSourceDefinition(fixture,profile,node,cancellation());
        QVERIFY(!definition.creationContext.value("readOnlyDefinition").toBool());
        const auto indexes = definition.creationContext.value("sqlServerViewIndexes").toArray();
        QCOMPARE(indexes.size(),3);
        QVERIFY(indexes.first().toString().contains("DATA_COMPRESSION = PAGE"));
        QVERIFY(indexes.first().toString().contains("OPTIMIZE_FOR_SEQUENTIAL_KEY = ON"));
        QVERIFY(indexes.first().toString().endsWith("ON [view storage];"));
        QCOMPARE(indexes.last().toString(),QString("ALTER INDEX [ix_other] ON [dbo].[indexed] DISABLE;"));
    }
    void sqliteCrudConflictAndTargetValidation() {
        QTemporaryDir own;ConnectionProfile p;p.database=ensureDemoDatabase(own.path());
        const auto cancel=cancellation();auto n=viewNode();auto db=connectDatabase(p);
        auto result=applySourceChanges(p,{},n,"CREATE VIEW view_owned(alias) AS SELECT 1",false,cancel);
        QVERIFY2(result.applied,qPrintable(result.error));QVERIFY(result.refreshError.isEmpty());
        const auto before=result.definition;
        // Creation must not replace an already existing view, even with OR REPLACE.
        result=applySourceChanges(p,{},n,"CREATE OR REPLACE VIEW view_owned AS SELECT 9",false,cancel);
        QVERIFY(!result.applied);
        result=applySourceChanges(p,{},n,"CREATE VIEW IF NOT EXISTS view_owned AS SELECT 9",false,cancel);
        QVERIFY(!result.applied);
        auto wrong=n;wrong.object=wrong.name="other_owned";
        result=applySourceChanges(p,before,wrong,"CREATE VIEW other_owned AS SELECT 9",false,cancel);
        QVERIFY(!result.applied);
        result=applySourceChanges(p,before,n,"CREATE VIEW temp.view_owned AS SELECT 9",false,cancel);
        QVERIFY(!result.applied);
        result=applySourceChanges(p,before,n,"CREATE VIEW view_owned AS SELECT 9; DROP TABLE orders;",false,cancel);
        QVERIFY(!result.applied);
        result=applySourceChanges(p,before,n,"CREATE VIEW view_owned AS SELECT FROM bad",false,cancel);
        QVERIFY(!result.applied);QVERIFY(result.rolledBack);
        QCOMPARE(db->execute("SELECT alias FROM main.view_owned",{},cancel).rows[0][0].toInt(),1);
        result=applySourceChanges(p,before,n,"CREATE VIEW view_owned(alias) AS SELECT 2",false,cancel);
        QVERIFY2(result.applied,qPrintable(result.error));
        const auto latest=result.definition;
        result=applySourceChanges(p,before,n,"CREATE VIEW view_owned(alias) AS SELECT 3",false,cancel);
        QVERIFY(!result.applied);QVERIFY(result.error.contains("其他会话"));
        result=applySourceChanges(p,latest,n,{},true,cancel);
        QVERIFY2(result.deleted,qPrintable(result.error));
        QVERIFY(db->execute("SELECT * FROM main.view_owned",{},cancel).rows.isEmpty());
    }
    void duckDbOwnFileCrud() {
#ifndef NAVIDOG_VIEW_DUCKDB
        QSKIP("DuckDB SDK unavailable");
#else
        QTemporaryDir own;ConnectionProfile p;p.driver=DatabaseKind::DuckDb;p.tls=false;
        p.database=own.filePath("views.duckdb");duckdb_database fixture=nullptr;
        QCOMPARE(duckdb_open(p.database.toUtf8().constData(),&fixture),DuckDBSuccess);duckdb_close(&fixture);
        const auto n=viewNode("main","Mixed_View_Owned");const auto cancel=cancellation();
        auto result=applySourceChanges(p,{},n,sourceTemplate(p,n),false,cancel);
        QVERIFY2(result.applied,qPrintable(result.error));QVERIFY2(result.refreshError.isEmpty(),qPrintable(result.refreshError));
        auto before=result.definition;
        result=applySourceChanges(p,before,n,"CREATE VIEW Mixed_View_Owned AS SELECT 7 AS id",false,cancel);
        QVERIFY2(result.applied,qPrintable(result.error));
        auto db=connectDatabase(p);const auto selected=db->execute("SELECT id FROM main.Mixed_View_Owned",{},cancel);
        QVERIFY2(selected.error.isEmpty(),qPrintable(selected.error));QCOMPARE(selected.rows.size(),1);
        QCOMPARE(selected.rows[0][0].toInt(),7);
        before=result.definition;
        result=applySourceChanges(p,before,n,"CREATE VIEW Mixed_View_Owned AS SELECT FROM invalid_owned",false,cancel);
        QVERIFY(!result.applied);QVERIFY(result.rolledBack);
        QCOMPARE(db->execute("SELECT id FROM main.Mixed_View_Owned",{},cancel).rows[0][0].toInt(),7);
        result=applySourceChanges(p,before,n,{},true,cancel);QVERIFY2(result.deleted,qPrintable(result.error));
#endif
    }
};
QTEST_GUILESS_MAIN(ViewTest)
#include "view_test.moc"
