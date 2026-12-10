#include "sqlite_fixture.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/standard_routines.hpp"
#include "quesail/databend_routines.hpp"
#include "quesail/ivorysql_identifiers.hpp"
#include "quesail/package_design.hpp"
#include "quesail/routine_design.hpp"
#include "quesail/jdbc_routine_call.hpp"
#include "quesail/vendor_routines.hpp"
#include "quesail/redshift_routines.hpp"
#include "quesail/iris_sources.hpp"
#include "../src/core/intersystems_atelier.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include "quesail/object_management.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/query_service.hpp"
#include <QSignalSpy>
#include "jdbc_bridge.hpp"
#include <QTemporaryDir>
#include <QTest>
#include <QFileInfo>
#include <algorithm>
#ifdef QUESAIL_ROUTINE_DUCKDB
#include <duckdb.h>
#endif
using namespace quesail;
namespace {
ConnectionProfile profile(DatabaseKind k) {
    ConnectionProfile p;p.driver=k;p.database="app";p.tls=false;return p;
}
CatalogNode node(QString kind="function") {
    CatalogNode n;n.kind=kind;n.name=n.object="owned_routine";n.schema="owned";n.database="app";return n;
}
class MetadataDatabase final:public Database {
public:
    QVector<QueryResult> replies;
    QStringList queries;
    QStringList querySchemas;
    QVector<JdbcMetadata> metadataRequests;
    QVector<QVariant> lastBindings;
    void setQuerySchema(const QString& schema,const Cancellation&) override { querySchemas<<schema; }
    QueryResult execute(const QString& sql,QueryLimits,const Cancellation&) override {
        queries<<sql;
        if(replies.isEmpty()){QueryResult r;r.error="unexpected query";return r;}
        auto r=replies.takeFirst();return r;
    }
    QueryResult executeBound(const QString& sql,const QVector<QVariant>& values,QueryLimits limits,
                             const Cancellation& cancel) override {
        lastBindings=values;
        return execute(sql,limits,cancel);
    }
    QueryResult jdbcMetadata(JdbcMetadata kind,const QString&,const QString&,QueryLimits,const Cancellation&) override {
        metadataRequests<<kind;
        if(replies.isEmpty()){QueryResult r;r.error="unexpected metadata request";return r;}
        return replies.takeFirst();
    }
    QStringList tables() override{return {};}
    QString serverVersion() override{return "LI-V5.0.4";}
};
QueryResult rows(std::initializer_list<QVector<QVariant>> values, const QStringList& columns = {}) {
    QueryResult r;r.columns=columns;for(const auto& row:values)r.rows<<row;return r;
}
ConnectionProfile disposableProfile() {
    if(qEnvironmentVariable("QUESAIL_ROUTINE_FIXTURE")!="disposable")
        throw std::runtime_error("Routine integration tests require a newly created disposable fixture");
    ConnectionProfile p;
    p.driver=databaseKindFromKey(qEnvironmentVariable("QUESAIL_ROUTINE_KIND"));
    p.host="127.0.0.1";p.port=qEnvironmentVariableIntValue("QUESAIL_ROUTINE_PORT");
    p.database=qEnvironmentVariable("QUESAIL_ROUTINE_DATABASE");
    p.user=qEnvironmentVariable("QUESAIL_ROUTINE_USER");p.password=qEnvironmentVariable("QUESAIL_ROUTINE_PASSWORD");
    p.jdbcDriverJar=qEnvironmentVariable("QUESAIL_ROUTINE_JAR");p.jdbcDriverClass=qEnvironmentVariable("QUESAIL_ROUTINE_CLASS");p.jdbcConnectionUrl=qEnvironmentVariable("QUESAIL_ROUTINE_URL");
    if(p.driver==DatabaseKind::Spanner)p.credentialSource=CredentialSource::Passwordless;
    p.tls=p.driver==DatabaseKind::MySQL || p.driver==DatabaseKind::GreatSql || p.driver==DatabaseKind::PolarDbXStandard;p.advanced.connectTimeout=5;
    return p;
}
QString namespaceFor(const ConnectionProfile& p) {
    const auto k=routineSqlKind(p.driver);
    if(k==DatabaseKind::MySQL || isMySqlFamily(k))return {};
    if(k==DatabaseKind::Oracle || k==DatabaseKind::OceanBaseOracle || k==DatabaseKind::Oscar || k==DatabaseKind::XuguDb)return p.user.toUpper();
    if(k==DatabaseKind::GBase8s || k==DatabaseKind::Informix)return p.user;
    if(k==DatabaseKind::Firebird || k==DatabaseKind::ClickHouse || k==DatabaseKind::Databend)return {};
    if(k==DatabaseKind::Iris)return "SQLUser";
    return "owned_routines";
}
QString ownedName(const ConnectionProfile& p,QString name) {
    const auto k=routineSqlKind(p.driver);
    return usesOracleSql(k) || k==DatabaseKind::Oscar || k==DatabaseKind::XuguDb || k==DatabaseKind::Firebird || k==DatabaseKind::Db2 ? name.toUpper():name;
}
QString target(const ConnectionProfile& p,QString schema,QString name) {
    const auto k=routineSqlKind(p.driver);
    if(k==DatabaseKind::MySQL || isMySqlFamily(k))schema=p.database;
    if(k==DatabaseKind::ClickHouse || k==DatabaseKind::Databend || k==DatabaseKind::GBase8s || k==DatabaseKind::Informix)schema.clear();
    if(k==DatabaseKind::Databend)return name;
    if(k==DatabaseKind::Trino)return quoteIdentifier(p.database,k)+"."+quoteIdentifier(schema,k)+"."+quoteIdentifier(name,k);
    if(p.driver==DatabaseKind::IvorySql)return (schema.isEmpty()?QString{}:quoteIdentifier(ivorySqlIdentifierCase(schema),k)+".")+quoteIdentifier(ivorySqlIdentifierCase(name),k);
    return (schema.isEmpty()?QString{}:quoteIdentifier(schema,k)+".")+quoteIdentifier(name,k);
}
}
class RoutineTest final:public QObject {
    Q_OBJECT
private slots:
    void hanaTriggersExposeCompleteSourceAndScopedStateChanges() {
        auto p=profile(DatabaseKind::SapHana);auto n=node("trigger");n.schema="OWNED";n.name=n.object="OWNED_TRIGGER";n.key="OWNED_TABLE";
        QVERIFY(supportsSourceDesign(p.driver,"trigger"));QVERIFY(supportsTriggerState(p.driver));
        const auto ddl=QString("CREATE TRIGGER \"OWNED\".\"OWNED_TRIGGER\" BEFORE INSERT ON \"DATA\".\"OWNED_TABLE\" REFERENCING NEW ROW nr FOR EACH ROW BEGIN DECLARE x INTEGER; x := :nr.n; END");
        MetadataDatabase db;db.replies<<rows({{ddl,"DATA","OWNED_TABLE","42","TRUE","FALSE"}});
        const auto definition=readSourceDefinition(db,p,n,cancellation());QCOMPARE(definition.sql,ddl);
        QVERIFY_EXCEPTION_THROWN(sourceCallSql(p,definition),std::runtime_error);
        QCOMPARE(definition.node.tableProperties.value("triggerOid").toString(),QString("42"));QVERIFY(!definition.creationContext.value("enabled").toBool());
        QCOMPARE(triggerStateSql(p,definition,false),QString("ALTER TABLE \"DATA\".\"OWNED_TABLE\" DISABLE TRIGGER \"OWNED_TRIGGER\""));
        QCOMPARE(triggerStateSql(p,definition,true),QString("ALTER TABLE \"DATA\".\"OWNED_TABLE\" ENABLE TRIGGER \"OWNED_TRIGGER\""));
        QVERIFY(rewriteSourceTarget(ddl,p,n).contains(":nr.n"));
        QVERIFY_EXCEPTION_THROWN(rewriteSourceTarget(ddl+"; DROP TABLE unrelated;",p,n),std::runtime_error);
        db.replies<<rows({{ddl,"DATA","OWNED_TABLE","43","TRUE","TRUE"}});
        QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db,p,definition.node,cancellation()),std::runtime_error);
        auto folder=n;folder.kind="triggers";folder.object.clear();db.replies<<rows({{"OWNED_TRIGGER","OWNED_TABLE","OWNED","D"}});
        const auto list=loadCatalog(db,p,folder,cancellation());QVERIFY2(list.error.isEmpty(),qPrintable(list.error));QCOMPARE(list.nodes.size(),1);
        QCOMPARE(list.nodes[0].schema,QString("OWNED"));QCOMPARE(list.nodes[0].key,QString("OWNED_TABLE"));QVERIFY(list.nodes[0].detail.contains("已禁用"));
        QVERIFY(nodeActions("trigger",true,p.driver).contains(NodeAction::EnableTrigger));QVERIFY(!supportsObjectCompile(p.driver,"trigger"));
    }
    void domesticRoutinesReadNativeSourcesAndPreserveOverloadIdentity() {
        for(const auto k:{DatabaseKind::SunDb,DatabaseKind::Oscar,DatabaseKind::Inceptor,DatabaseKind::ArgoDb}) {
            auto p=profile(k);auto n=node();n.name=n.object=k==DatabaseKind::SunDb || k==DatabaseKind::Oscar?"OWNED_FUNCTION":"owned_function";
            const auto ddl=sourceTemplate(p,n);QVERIFY(supportsSourceDesign(k,"function"));QVERIFY(supportsSourceDesign(k,"procedure"));
            MetadataDatabase db;const auto raw=k==DatabaseKind::SunDb?ddl.mid(7):ddl;
            db.replies<< (k==DatabaseKind::Oscar?rows({{n.object,1,raw,42}}):rows({{raw}}));
            const auto definition=readSourceDefinition(db,p,n,cancellation());QCOMPARE(definition.parameters.size(),2);
            const auto call=sourceCallSql(p,definition);QVERIFY2(call.contains("CAST(NULL AS INTEGER)"),qPrintable(call));
            const auto edit=vendorRoutineChangeSql(p,definition,definition.node,definition.sql,false);QVERIFY(edit.startsWith("CREATE OR REPLACE"));
            QVERIFY_EXCEPTION_THROWN(vendorRoutineChangeSql(p,definition,definition.node,definition.sql+"\nDROP TABLE unrelated;",false),std::runtime_error);
            auto folder=n;folder.kind="functions";db.replies<<(k==DatabaseKind::Oscar?rows({{n.object,42,5,0,"INTEGER",QVariant{},QVariant{},QVariant{}},{n.object,42,1,1,"INTEGER",QVariant{},QVariant{},QVariant{}}}):rows({{raw}}));
            const auto catalog=loadCatalog(db,p,folder,cancellation());QVERIFY2(catalog.error.isEmpty(),qPrintable(catalog.error));QCOMPARE(catalog.nodes.size(),1);
            if(k==DatabaseKind::Oscar) {
                QVERIFY(db.queries[0].contains("s.oid=p.oid"));
                QCOMPARE(definition.creationContext.value("oscarOid").toString(),QString("42"));
            }
            if(k==DatabaseKind::SunDb){QVERIFY(db.queries[0].contains("INFORMATION_SCHEMA.ROUTINES"));QCOMPARE(catalogObjectChangeSql(p,n,CatalogObjectChange::Compile),QString("ALTER FUNCTION \"owned\".\"OWNED_FUNCTION\" COMPILE"));}
            if(k==DatabaseKind::Inceptor || k==DatabaseKind::ArgoDb){QVERIFY(db.queries[0].contains("system.functions_v"));QCOMPARE(catalog.nodes[0].key,QString("(INTEGER)"));
                auto mismatch=definition.node;mismatch.key="(VARCHAR(12))";db.replies<<rows({{ddl}});QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db,p,mismatch,cancellation()),std::runtime_error);
                auto changed=definition.sql;changed.replace("p_value IN INTEGER","p_value IN BIGINT");QVERIFY_EXCEPTION_THROWN(vendorRoutineChangeSql(p,definition,definition.node,changed,false),std::runtime_error);
            }
            QVERIFY(nodeActions("functions",true,k).contains(NodeAction::NewSource));
        }
    }
    void xuguReadsExactNativeTriggerAndBuildsRoutineCall() {
        auto p=profile(DatabaseKind::XuguDb);
        auto n=node("trigger");
        n.schema="OPS";
        n.object=n.name="LOG_WRITE";
        const auto ddl=QString("CREATE TRIGGER OPS.LOG_WRITE BEFORE INSERT ON OPS.EVENTS FOR EACH ROW BEGIN NULL; END;");
        MetadataDatabase db;
        db.replies << rows({{ddl,91,"EVENTS","OPS",0,1,"2026-12-06"}});
        const auto trigger=readSourceDefinition(db,p,n,cancellation());
        QCOMPARE(trigger.sql,ddl);
        QCOMPARE(trigger.node.key,QString("EVENTS"));
        QVERIFY(!trigger.creationContext.value("enabled").toBool());
        QVERIFY(db.queries.first().contains("t.DB_ID=CURRENT_DB_ID"));
        QCOMPARE(catalogObjectChangeSql(p,trigger.node,CatalogObjectChange::Compile),
            QString(R"(ALTER TRIGGER "OPS"."LOG_WRITE" RECOMPILE)"));
        QCOMPARE(triggerStateSql(p,trigger,true),QString(R"(ALTER TRIGGER "OPS"."LOG_WRITE" ENABLE)"));
        db.replies << rows({{ddl,92,"EVENTS","OPS",0,1,"2026-12-06"}});
        QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db,p,trigger.node,cancellation()),std::runtime_error);
        auto proc=node("procedure");
        proc.schema="OPS";
        proc.object=proc.name="READ_EVENT";
        proc.tableProperties["packageName"]="API";
        SourceDefinition definition;
        definition.node=proc;
        definition.exists=true;
        auto output=proc;
        output.name="TOTAL";
        output.detail="OUT INTEGER";
        definition.parameters={output};
        const auto call=jdbcRoutineCall(p.driver,definition,{});
        QCOMPARE(call.sql,QString(R"(CALL "OPS"."API"."READ_EVENT"(?))"));
        QVERIFY(call.parameters.front().output);
    }
    void oscarBodySourceUsesNativeParametersDefaultsAndAuthority() {
        auto p=profile(DatabaseKind::Oscar);auto n=node();n.schema="SYSDBA";n.object=n.name="OWNED_FUNCTION";
        MetadataDatabase db;db.replies<<rows({{n.object,1," BEGIN RETURN P_VALUE; END;",42}})
            <<rows({{42,1,true,"v",false,false,0,1,1,"VALID"}})
            <<rows({{"retval",5,0,"integer",QVariant{},true,QVariant{},QVariant{},QVariant{}},{"P_VALUE",1,1,"integer","7",true,QVariant{},QVariant{},QVariant{}}});
        const auto d=readSourceDefinition(db,p,n,cancellation());QVERIFY(d.sql.contains("\"P_VALUE\" IN integer DEFAULT CAST('7' AS integer)"));QVERIFY(d.sql.contains("AUTHID DEFINER"));
        QCOMPARE(d.creationContext["oscarOid"].toString(),QString("42"));QCOMPARE(d.parameters.size(),2);
        QCOMPARE(sourceDropSql(p,d.node),QString("DROP FUNCTION \"SYSDBA\".\"OWNED_FUNCTION\"(integer)"));
        auto changed=d.sql;changed.replace(" IN integer"," IN bigint");QVERIFY_EXCEPTION_THROWN(vendorRoutineChangeSql(p,d,d.node,changed,false),std::runtime_error);
        changed=d.sql;changed.replace(" IN integer"," OUT integer");QVERIFY_EXCEPTION_THROWN(vendorRoutineChangeSql(p,d,d.node,changed,false),std::runtime_error);
        QVERIFY(db.queries[1].contains("sys_proc"));QVERIFY(db.queries[2].contains("sys_proc_params"));
        QVERIFY(supportsObjectCompile(p.driver,"function"));QVERIFY(!supportsObjectCompile(p.driver,"trigger"));
    }
    void oscarOverloadsKeepNativeIdentityAndSignature() {
        auto p=profile(DatabaseKind::Oscar);auto n=node();n.schema="OWNED";n.object=n.name="OWNED_FUNCTION";n.key="(INTEGER)";
        MetadataDatabase db;db.replies<<rows({{n.object,1,"BEGIN RETURN P_VALUE; END;",42},{n.object,1,"BEGIN RETURN P_VALUE+LENGTH(P_TEXT); END;",43}})
            <<rows({{42,1,true,"v",false,false,0,1,1}})<<rows({{"retval",5,0,"integer",QVariant{},true,QVariant{},QVariant{},QVariant{}},{"P_VALUE",1,1,"integer",QVariant{},true,QVariant{},QVariant{},QVariant{}}})
            <<rows({{43,1,true,"v",false,false,0,2,1}})<<rows({{"retval",5,0,"integer",QVariant{},true,QVariant{},QVariant{},QVariant{}},{"P_VALUE",1,1,"integer",QVariant{},true,QVariant{},QVariant{},QVariant{}},{"P_TEXT",1,2,"character varying(20)",QVariant{},true,QVariant{},QVariant{},QVariant{}}});
        const auto replies=db.replies;const auto d=readSourceDefinition(db,p,n,cancellation());QCOMPARE(d.creationContext["oscarOid"].toString(),QString("42"));QCOMPARE(d.node.key,QString("(integer)"));
        QCOMPARE(d.node.tableProperties.value("routineOverloads").toInt(),2);QVERIFY(!d.sql.contains("P_TEXT"));
        QVERIFY(!nodeActions(d.node,true,p.driver).contains(NodeAction::CompileObject));
        QVERIFY_EXCEPTION_THROWN(catalogObjectChangeSql(p,d.node,CatalogObjectChange::Compile),std::runtime_error);
        db.replies=replies;n.key="(INTEGER,VARCHAR(20))";const auto other=readSourceDefinition(db,p,n,cancellation());QCOMPARE(other.creationContext["oscarOid"].toString(),QString("43"));QVERIFY(other.sql.contains("P_TEXT"));
        QVERIFY(db.queries[0].contains("ns.nspname='OWNED'"));QVERIFY(db.queries[0].contains("s.oid=p.oid"));
    }
    void oscarTriggersRebuildFullSourceWithoutMetadataGetDdl() {
        auto p=profile(DatabaseKind::Oscar);auto n=node("trigger");n.schema="OWNED";n.object=n.name="OWNED_TRIGGER";
        MetadataDatabase db;db.replies<<rows({{"\"OWNED\".\"OWNED_TRIGGER\" BEFORE INSERT ON \"DATA\".\"OWNED_TABLE\" FOR EACH ROW","BEGIN :NEW.N := :NEW.N+1; END;","DATA","OWNED_TABLE","DISABLED","BEFORE EACH ROW","INSERT","REFERENCING NEW AS NEW OLD AS OLD","NEW.N IS NOT NULL"}});
        const auto d=readSourceDefinition(db,p,n,cancellation());QVERIFY(d.sql.contains("WHEN (NEW.N IS NOT NULL)"));QVERIFY(d.sql.contains("REFERENCING NEW AS NEW OLD AS OLD\nFOR EACH ROW"));QVERIFY(d.sql.contains(":NEW.N+1"));QCOMPARE(d.node.key,QString("OWNED_TABLE"));QVERIFY(!d.creationContext["enabled"].toBool());
        QVERIFY(!db.queries[0].contains("DBMS_METADATA"));QVERIFY(supportsSourceDesign(p.driver,"trigger"));QVERIFY(nodeActions("trigger",true,p.driver).contains(NodeAction::EnableTrigger));
    }
    void oscarOpaqueTriggerConditionsCannotOverwriteServerDefinition() {
        auto p=profile(DatabaseKind::Oscar);auto n=node("trigger");n.schema="OWNED";n.object=n.name="OWNED_TRIGGER";MetadataDatabase db;
        db.replies<<rows({{"OWNED_TRIGGER BEFORE INSERT ON OWNED_TABLE FOR EACH ROW","BEGIN NULL; END;","OWNED","OWNED_TABLE","ENABLED","BEFORE EACH ROW","INSERT","REFERENCING NEW AS NEW OLD AS OLD","{ EXPR :typeOid 16 }"}});
        const auto d=readSourceDefinition(db,p,n,cancellation());QVERIFY(d.creationContext["readOnlyDefinition"].toBool());QVERIFY(!d.sql.startsWith("CREATE"));QVERIFY(d.sql.contains("BEGIN NULL; END;"));
        const auto rejected=applySourceChanges(p,d,d.node,"CREATE TRIGGER incomplete",false,cancellation());QVERIFY(!rejected.applied);QVERIFY(!rejected.partial);QVERIFY(rejected.error.contains("WHEN"));
    }
    void greatSqlReadsTriggerStatusAndUsesItsDatabaseScope() {
        auto p = profile(DatabaseKind::GreatSql);
        p.database = "owned";
        auto n = node("trigger");
        n.database = p.database;
        n.object = n.name = "report_log";
        MetadataDatabase db;
        const QString ddl = "CREATE TRIGGER \"report_log\" BEFORE INSERT ON \"reports\" FOR EACH ROW BEGIN SET @seen=1; END";
        db.replies << rows({{"report_log","ORACLE",ddl,"DISABLED"}},
                          {"Trigger","sql_mode","SQL Original Statement","Status"})
                   << rows({{"ACTION_ORDER"}})
                   << rows({{"reports","BEFORE","INSERT","utf8mb4_bin","utf8mb4","report_log",0}});
        const auto d = readSourceDefinition(db,p,n,cancellation());
        QCOMPARE(d.sql,ddl);
        QCOMPARE(d.node.key,QString("reports"));
        QVERIFY(d.creationContext["enabled"].isBool());
        QVERIFY(!d.creationContext["enabled"].toBool());
        QVERIFY(d.creationContext["readOnlyDefinition"].toBool());
        QCOMPARE(triggerStateSql(p,d,true),QString("ALTER TRIGGER `owned`.`report_log` ENABLE"));
        QVERIFY(nodeActions(n,true,p.driver).contains(NodeAction::DisableTrigger));
    }
    void newerProtocolPresetsHaveCompleteRoutineEntryPoints() {
        for(const auto k:{DatabaseKind::IvorySql,DatabaseKind::MogDb,DatabaseKind::PolarDbX,DatabaseKind::PolarDbXStandard}){
            auto p=profile(k);for(const auto& kind:QStringList{"function","procedure"}){
                auto n=node(kind);QVERIFY2(supportsSourceDesign(k,kind),qPrintable(databaseKindName(k)+" "+kind));
                const auto ddl=sourceTemplate(p,n);QVERIFY(ddl.contains(kind.toUpper()));
                QVERIFY(nodeActions(kind+"s",true,k).contains(NodeAction::NewSource));QVERIFY(nodeActions(kind,true,k).contains(NodeAction::EditSource));
            }
        }
        QVERIFY(usesGaussRoutines(DatabaseKind::MogDb));QCOMPARE(routineSqlKind(DatabaseKind::IvorySql),DatabaseKind::PostgreSQL);QCOMPARE(routineSqlKind(DatabaseKind::PolarDbXStandard),DatabaseKind::PolarDbXStandard);
    }
    void databendCodeStringsAndQuotedTenantKeysRemainIntact() {
        const std::string script="CREATE PROCEDURE `owned;proc`(x Int32) RETURNS Int32 LANGUAGE SQL AS $$ BEGIN RETURN x; END; $$; SELECT 1;";
        const auto spans=sql::splitStatements(script,sql::Dialect::Databend);QCOMPARE(spans.size(),std::size_t(2));
        const auto tokens=sql::lex(script,sql::Dialect::Databend);QVERIFY(tokens.diagnostics.empty());QVERIFY(std::any_of(tokens.tokens.begin(),tokens.tokens.end(),[](const auto& token){return token.kind==sql::TokenKind::Identifier;}));
        auto p=profile(DatabaseKind::Databend);auto n=node();n.object=n.name="`owned;fn`";n.key="owned-created";MetadataDatabase db;
        db.replies<<rows({{n.object,false,"owned comment",R"({"parameters":["p_value"]})","SQL","(p_value) -> p_value + 1",n.key,"owned-updated"}});
        const auto d=readSourceDefinition(db,p,n,cancellation());QCOMPARE(d.parameters.size(),1);QVERIFY(d.sql.contains("CREATE FUNCTION `owned;fn` AS"));QVERIFY(!d.sql.contains("```"));
        QCOMPARE(sourceCallSql(p,d),QString("SELECT `owned;fn`(NULL);"));QCOMPARE(sourceDropSql(p,d.node),QString("DROP FUNCTION `owned;fn`"));
        QVERIFY_EXCEPTION_THROWN(rewriteDatabendRoutine(d.sql+" DROP TABLE unrelated;",n),std::runtime_error);
        n.object="another_name";QVERIFY(rewriteDatabendRoutine(d.sql,n).contains("CREATE FUNCTION another_name AS"));
        const auto ddl=sourceTemplate(p,node("procedure"));QVERIFY(ddl.contains("$$"));std::string error;QVERIFY2(sql::isSingleStatement(ddl.toStdString(),sql::Dialect::Databend,error),error.c_str());
    }
    void ivorySqlCatalogNamesPreserveExactCaseInEachSessionMode() {
        auto p=profile(DatabaseKind::IvorySql);auto n=node();n.key="42";n.detail="integer";n.tableProperties["ivoryCaseSwitch"]=true;
        QCOMPARE(ivorySqlIdentifierCase("Mixed_Name"),QString("Mixed_Name"));QCOMPARE(ivorySqlIdentifierCase("lower_name"),QString("LOWER_NAME"));QCOMPARE(ivorySqlIdentifierCase("UPPER_NAME"),QString("upper_name"));
        QCOMPARE(sourceDropSql(p,n),QString("DROP FUNCTION U&\"owned\".U&\"owned_routine\"(integer)"));
        QCOMPARE(catalogObjectChangeSql(p,n,CatalogObjectChange::Rename,"renamed_function"),QString("ALTER FUNCTION U&\"owned\".U&\"owned_routine\"(integer) RENAME TO U&\"renamed_function\""));
        n.tableProperties["ivoryCaseSwitch"]=false;QCOMPARE(sourceDropSql(p,n),QString("DROP FUNCTION U&\"owned\".U&\"owned_routine\"(integer)"));
        MetadataDatabase db;db.replies<<rows({{"oracle","on","interchange"}})<<rows({{"oracle","off","interchange"}});QVERIFY(ivorySqlInterchangesCase(db,cancellation()));QVERIFY(!ivorySqlInterchangesCase(db,cancellation()));
    }
    void everyManagedRoutineAndTriggerHasMatchingNavigationActions() {
        for(int value=int(DatabaseKind::SQLite);value<=int(DatabaseKind::Derby);++value) {
            const auto k=static_cast<DatabaseKind>(value);
            for(const auto& kind:QStringList{"function","procedure","trigger"}) {
                const auto actions=nodeActions(kind,true,k);
                const auto folder=nodeActions(kind+"s",true,k);
                const auto label=databaseKindName(k)+" "+kind;
                if(supportsSourceDesign(k,kind)) {
                    for(auto action:{NodeAction::EditSource,NodeAction::NewSource,NodeAction::DropSource,NodeAction::ObjectProperties})
                        QVERIFY2(actions.contains(action),qPrintable(label));
                    QVERIFY2(folder.contains(NodeAction::NewSource),qPrintable(label));
                    QCOMPARE(actions.contains(NodeAction::CompileObject),supportsObjectCompile(k,kind));
                } else {
                    QVERIFY2(!actions.contains(NodeAction::NewSource),qPrintable(label));
                    QVERIFY2(!folder.contains(NodeAction::NewSource),qPrintable(label));
                }
                QVERIFY2(!actions.contains(NodeAction::EditConnection),qPrintable(label));
                QVERIFY2(!actions.contains(NodeAction::DeleteConnection),qPrintable(label));
            }
        }
    }
    void standardRoutinesPreserveSpecificIdentityAndValidateSingleDefinition() {
        const auto c=cancellation();auto p=profile(DatabaseKind::HsqlDb);auto n=node();n.schema="PUBLIC";n.object=n.name="OWNED_FUNCTION";n.key="SPECIFIC_42";
        const auto ddl=sourceTemplate(p,n);MetadataDatabase db;db.replies<<rows({{n.key,n.object,ddl,"SQL"}});
        const auto d=readSourceDefinition(db,p,n,c);QCOMPARE(d.node.key,n.key);QCOMPARE(d.parameters.size(),2);
        auto edit=d.sql;edit.replace("RETURN p_value","RETURN p_value+1");
        QVERIFY(standardRoutineChangeSql(p,d,n,edit,false).startsWith("ALTER SPECIFIC ROUTINE \"PUBLIC\".\"SPECIFIC_42\" RETURN"));
        QCOMPARE(sourceDropSql(p,d.node),QString("DROP SPECIFIC ROUTINE \"PUBLIC\".\"SPECIFIC_42\" RESTRICT"));
        QVERIFY_EXCEPTION_THROWN(standardRoutineChangeSql(p,d,n,edit+"; DROP TABLE unrelated",false),std::runtime_error);
        edit=d.sql;edit.replace("IN p_value INTEGER","IN p_value BIGINT");QVERIFY_EXCEPTION_THROWN(standardRoutineChangeSql(p,d,n,edit,false),std::runtime_error);
        p.driver=DatabaseKind::Derby;n.schema="APP";n.key="owned-alias-id";
        db.replies<<rows({{n.key,n.object,"SPECIFIC_42","java.lang.Math","abs(P_VALUE INTEGER) RETURNS INTEGER LANGUAGE JAVA PARAMETER STYLE JAVA NO SQL","APP"}});
        const auto java=readSourceDefinition(db,p,n,c);QVERIFY(java.sql.contains("EXTERNAL NAME 'java.lang.Math.abs'"));QCOMPARE(java.parameters.size(),2);
        QCOMPARE(sourceCallSql(p,java),QString("VALUES \"APP\".\"OWNED_FUNCTION\"(CAST(NULL AS INTEGER));"));
        db.replies<<rows({{n.key,"DIFFERENT_OBJECT","SPECIFIC_42","java.lang.Math","abs(P_VALUE INTEGER) RETURNS INTEGER LANGUAGE JAVA","APP"}});
        QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db,p,n,c),std::runtime_error);
    }
    void informixSourceChunksAndNativeIdsProtectOverloads() {
        for(const auto k:{DatabaseKind::Informix,DatabaseKind::GBase8s}){
            auto p=profile(k);auto n=node();n.schema="owner";n.key="42";const auto ddl=sourceTemplate(p,n);const auto split=ddl.indexOf("RETURN p_value");QVERIFY(split>0);
            auto metadata=rows({{42,n.object,"owner ","owned_specific ",2,"O",1}});
            MetadataDatabase db;db.replies<<metadata<<rows({{"owner"}})<<rows({{0,ddl.left(split)},{1,ddl.mid(split)+QChar(0)}})<<rows({});
            const auto d=readSourceDefinition(db,p,n,cancellation());QCOMPARE(d.sql,ddl);QCOMPARE(d.parameters.size(),2);QCOMPARE(d.creationContext["owner"].toString(),QString("owner"));
            QCOMPARE(sourceDropSql(p,d.node),QString("DROP SPECIFIC FUNCTION \"owned_specific\""));QVERIFY(sourceCallSql(p,d).startsWith("EXECUTE FUNCTION"));
            QVERIFY_EXCEPTION_THROWN(vendorRoutineChangeSql(p,d,n,ddl+" DROP TABLE unrelated;",false),std::runtime_error);
            db.replies<<metadata<<rows({{"owner"}})<<rows({{0,ddl.left(split)},{2,ddl.mid(split)}});
            QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db,p,n,cancellation()),std::runtime_error);
            auto legacy=ddl;legacy.replace("CREATE FUNCTION","CREATE PROCEDURE");legacy.replace("END FUNCTION","END PROCEDURE");
            db.replies<<metadata<<rows({{"owner"}})<<rows({{0,legacy}})<<rows({});const auto old=readSourceDefinition(db,p,n,cancellation());QCOMPARE(old.node.kind,QString("function"));QCOMPARE(old.creationContext["informixSourceKind"].toString(),QString("procedure"));
        }
    }
    void xuguSourceUsesNativeIdAndBooleanPipelineFlag() {
        auto p=profile(DatabaseKind::XuguDb);auto n=node();n.schema="OWNER";n.object=n.name="OWNED_FUNCTION";n.key="42";MetadataDatabase db;
        db.replies<<rows({{sourceTemplate(p,n),42,"T","PLSQL","F","owned comment"}});
        const auto d=readSourceDefinition(db,p,n,cancellation());QVERIFY(!d.creationContext["tableFunction"].toBool());QVERIFY(!sourceCallSql(p,d).contains("TABLE("));
        QCOMPARE(d.creationContext["comment"].toString(),QString("owned comment"));QVERIFY(db.queries[0].contains("p.PROC_ID='42'"));QVERIFY(db.queries[0].contains("p.DB_ID=CURRENT_DB_ID"));
        auto edit=d.sql;edit.replace("IN INTEGER","IN BIGINT");QVERIFY_EXCEPTION_THROWN(vendorRoutineChangeSql(p,d,n,edit,false),std::runtime_error);
        QVERIFY(catalogObjectChangeSql(p,n,CatalogObjectChange::Compile).endsWith(" RECOMPILE"));
    }
    void supportedMenusAndSqlKeepObjectIdentity() {
        for(auto k:{DatabaseKind::TiDB,DatabaseKind::TdSql,DatabaseKind::Dolt,DatabaseKind::MySQL,DatabaseKind::SQLite}) {
            MetadataDatabase db;auto p=profile(k);CatalogNode database;database.kind="database";database.database="app";
            const auto catalog=loadCatalog(db,p,database,cancellation());
            QVERIFY2(catalog.error.isEmpty(),qPrintable(catalog.error));
            const auto contains=[&](const QString& kind){return std::any_of(catalog.nodes.cbegin(),catalog.nodes.cend(),[&](const auto& n){return n.kind==kind;});};
            QCOMPARE(contains("functions"),k==DatabaseKind::SQLite || supportsRoutineDesign(k,"function"));
            QCOMPARE(contains("procedures"),supportsRoutineDesign(k,"procedure"));
        }
        for(auto k:{DatabaseKind::PostgreSQL,DatabaseKind::TimescaleDb,DatabaseKind::YugabyteDb,
            DatabaseKind::Kingbase,DatabaseKind::UxDb,DatabaseKind::HighGo,DatabaseKind::GreatSql,
            DatabaseKind::PolarDbX,DatabaseKind::Oracle,DatabaseKind::OceanBaseOracle,DatabaseKind::Dameng,
            DatabaseKind::Db2,DatabaseKind::H2,DatabaseKind::Firebird}) {
            QVERIFY2(supportsSourceDesign(k,"function"),qPrintable(databaseKindName(k)));
            const auto actions=nodeActions("function",true,k);
            for(auto action:{NodeAction::EditSource,NodeAction::NewSource,NodeAction::DropSource,
                NodeAction::Definition,NodeAction::ObjectProperties,NodeAction::Refresh})QVERIFY(actions.contains(action));
            QVERIFY(!actions.contains(NodeAction::EditConnection));
            QVERIFY(nodeActions("functions",true,k).contains(NodeAction::NewSource));
        }
        QVERIFY(!supportsSourceDesign(DatabaseKind::TiDB,"function"));
        QVERIFY(!supportsSourceDesign(DatabaseKind::Dolt,"function"));
        QVERIFY(supportsSourceDesign(DatabaseKind::Dolt,"procedure"));
        QVERIFY(!supportsSourceDesign(DatabaseKind::TdSql,"procedure"));
        QVERIFY(!supportsSourceDesign(DatabaseKind::TdSql,"trigger"));
        QVERIFY(!supportsSourceDesign(DatabaseKind::PolarDbX,"trigger"));
        QVERIFY_EXCEPTION_THROWN(sourceTemplate(profile(DatabaseKind::Dolt),node()),std::runtime_error);
        QVERIFY(!applySourceChanges(profile(DatabaseKind::Dolt),{},node(),"CREATE FUNCTION f() RETURNS INT RETURN 1",false,cancellation()).error.isEmpty());
        QVERIFY(!supportsSourceDesign(DatabaseKind::TiDB,"procedure"));
        QVERIFY(supportsSourceDesign(DatabaseKind::H2,"procedure"));
        auto h2Procedure=node();
        h2Procedure.kind="procedure";
        const auto h2Profile=profile(DatabaseKind::H2);
        QVERIFY(sourceTemplate(h2Profile,h2Procedure).contains("void quesailProcedure()"));
        SourceDefinition h2Definition;
        h2Definition.node=h2Procedure;
        QCOMPARE(sourceCallSql(h2Profile,h2Definition),QString(R"(CALL "owned"."owned_routine"();)"));
        auto n=node();n.key="123";n.detail="integer";
        QCOMPARE(sourceDropSql(profile(DatabaseKind::TimescaleDb),n),
            QString("DROP FUNCTION \"owned\".\"owned_routine\"(integer)"));
        auto db2=profile(DatabaseKind::Db2);n.key="EXACT_123";
        QCOMPARE(sourceDropSql(db2,n),QString("DROP SPECIFIC FUNCTION \"owned\".\"EXACT_123\""));
        n.key.clear();QVERIFY_EXCEPTION_THROWN(sourceDropSql(db2,n),std::runtime_error);
        auto readonly=profile(DatabaseKind::H2);readonly.readOnly=true;
        QVERIFY(!applySourceChanges(readonly,{},n,sourceTemplate(readonly,n),false,cancellation()).error.isEmpty());
        auto dm=profile(DatabaseKind::Dameng);
        QVERIFY(supportsObjectCompile(dm.driver,n.kind));
        QVERIFY(catalogObjectChangeSql(dm,n,CatalogObjectChange::Compile).endsWith(" COMPILE"));
    }
    void sqliteRegisteredFunctionsExposeExactReadOnlyProperties() {
        QTemporaryDir temp;QVERIFY(temp.isValid());auto p=profile(DatabaseKind::SQLite);p.database=quesail::test::sqliteFixture(temp.path());
        auto db=connectDatabase(p);CatalogNode folder;folder.kind="functions";folder.database=p.database;const auto c=cancellation();
        const auto list=loadCatalog(*db,p,folder,c);QVERIFY2(list.error.isEmpty(),qPrintable(list.error));
        const auto found=std::find_if(list.nodes.cbegin(),list.nodes.cend(),[](const auto& n){return n.object=="abs" && n.tableProperties.value("argumentCount").toInt()==1;});
        QVERIFY(found!=list.nodes.cend());QCOMPARE(catalogNodeLabel(*found),QString("abs(1)"));
        const auto actions=nodeActions(found->kind,true,p.driver);QVERIFY(actions.contains(NodeAction::ObjectProperties));
        QVERIFY(!actions.contains(NodeAction::EditSource));QVERIFY(!actions.contains(NodeAction::DropSource));
        const auto details=readCatalogObjectDetails(*db,p,*found,c);QVERIFY2(details.error.isEmpty(),qPrintable(details.error));
        QVERIFY(details.properties.size()>=10);QVERIFY(details.warning.contains("注册"));
        auto stale=*found;stale.tableProperties["argumentCount"]=100000;
        QVERIFY(readCatalogObjectDetails(*db,p,stale,c).warning.contains("刷新"));
    }
    void db2CatalogPreservesOverloadsAndDropsOneSpecificName() {
        MetadataDatabase db;auto p=profile(DatabaseKind::Db2);CatalogNode folder;folder.kind="functions";folder.schema="owned";
        db.replies<<rows({{"f","specific_1","first"},{"f","specific_2","second"}});
        const auto r=loadCatalog(db,p,folder,cancellation());
        QCOMPARE(r.nodes.size(),2);QCOMPARE(r.nodes[0].object,QString("f"));
        QVERIFY(r.nodes[0].key!=r.nodes[1].key);
        QCOMPARE(catalogNodeLabel(r.nodes[0]),QString("f · specific_1"));
        QVERIFY(catalogNodeLabel(r.nodes[0])!=catalogNodeLabel(r.nodes[1]));
        QVERIFY(sourceDropSql(p,r.nodes[0]).contains("\"specific_1\""));
        QVERIFY(!sourceDropSql(p,r.nodes[0]).contains("\"specific_2\""));
    }
    void db2ReadsFullDefinitionAndCreationContext() {
        MetadataDatabase db;auto p=profile(DatabaseKind::Db2);auto n=node();n.key="specific_1";
        db.replies<<rows({{"CREATE FUNCTION \"owned\".\"owned_routine\"(p INTEGER) RETURNS INTEGER LANGUAGE SQL RETURN p",
            "SQL","original_schema","\"SYSIBM\",\"owned\"","Y","created","altered"}})
            <<rows({{"p","P","INTEGER",4,0},{QVariant(),"R","DECIMAL",20,4}});
        const auto d=readSourceDefinition(db,p,n,cancellation());
        QVERIFY(d.exists);QCOMPARE(d.parameters.size(),2);
        QCOMPARE(d.creationContext["qualifier"].toString(),QString("original_schema"));
        QCOMPARE(d.parameters[1].detail,QString("RETURN DECIMAL(20,4)"));
        QVERIFY(db.queries[0].contains("SPECIFICNAME='specific_1'"));
    }
    void db2RevalidationKeepsExactRoutineIdentityAndReturnsCatalogErrors() {
        const auto p = profile(DatabaseKind::Db2);
        auto n = node();
        n.key = "OVERLOAD'2";
        const auto sql = catalogObjectChangeSql(p,n,CatalogObjectChange::Compile);
        QCOMPARE(sql,QString("CALL SYSPROC.ADMIN_REVALIDATE_DB_OBJECTS('SPECIFIC', 'owned', 'OVERLOAD''2')"));
        MetadataDatabase db;
        db.replies << rows({{"N","original"}}) << QueryResult{} << rows({{"Y","original"}}) << QueryResult{};
        const auto good = revalidateDb2Object(db,p,n,cancellation());
        QVERIFY2(good.applied,qPrintable(good.error));
        QCOMPARE(db.queries[1],sql);
        QVERIFY(db.queries[0].contains("ROUTINEMODULEID IS NULL"));
        QVERIFY(db.queries[3].contains("OBJECTNAME='OVERLOAD''2' AND OBJECTTYPE='F'"));
        db.queries.clear();
        db.replies << rows({{"N","original"}}) << QueryResult{} << rows({{"N","original"}})
                   << rows({{n.key,"42704",3,"dependency is missing"}});
        const auto bad = revalidateDb2Object(db,p,n,cancellation());
        QVERIFY(!bad.applied && bad.diagnostics.contains("dependency is missing"));
        db.queries.clear();
        db.replies << rows({{"X","original"}});
        QVERIFY(!revalidateDb2Object(db,p,n,cancellation()).applied);
        QCOMPARE(db.queries.size(),1);
    }
    void sunDbUsesCallableStatementForScalarAndPackageOutputs() {
        SourceDefinition source;
        source.node=node("procedure");
        source.node.schema="OPS";
        source.node.object="CALCULATE";
        source.node.tableProperties["packageName"]="METRICS";
        source.exists=true;
        auto input=source.node;
        input.name="START";
        input.detail="IN NATIVE_INTEGER";
        auto output=source.node;
        output.name="TOTAL";
        output.detail="OUT NUMBER";
        source.parameters={input,output};
        const auto call=jdbcRoutineCall(DatabaseKind::SunDb,source,{{0,{JdbcRoutineArgumentMode::Value,"123"}}});
        QCOMPARE(call.sql,QString(R"({CALL "OPS"."METRICS"."CALCULATE"(?, ?)})"));
        QCOMPARE(call.parameters.size(),2);
        QCOMPARE(call.parameters[0].value.toString(),QString("123"));
        QVERIFY(call.parameters[1].output && !call.parameters[1].input);
    }
    void db2CallsTypedFunctionsAndPublicModuleProcedures() {
        auto n = node();
        n.key = "FN_TEXT";
        n.tableProperties["packageName"] = "Api";
        SourceDefinition routine;
        routine.node = n;
        routine.exists = true;
        routine.creationContext["db2FunctionType"] = "T";
        routine.creationContext["db2ParameterCount"] = 1;
        auto input = n;
        input.name = "value";
        input.detail = "IN VARCHAR(30)";
        auto column = n;
        column.name = "result_col";
        column.detail = "RETURN INTEGER";
        routine.parameters = {input,column};
        const QHash<int,JdbcRoutineArgument> args{{0,{JdbcRoutineArgumentMode::Value,"quoted ' payload"}}};
        const auto function = jdbcRoutineCall(DatabaseKind::Db2,routine,args);
        QCOMPARE(function.sql,QString(R"(SELECT * FROM TABLE("owned"."Api"."owned_routine"(CAST(? AS VARCHAR(30)))) AS NDG_ROUTINE_RESULT)"));
        QCOMPARE(function.parameters.size(),1);
        QCOMPARE(function.parameters.front().value.toString(),QString("quoted ' payload"));
        routine.node.kind = "procedure";
        routine.parameters[1].detail = "OUT INTEGER";
        routine.creationContext["db2ParameterCount"] = 2;
        const auto procedure = jdbcRoutineCall(DatabaseKind::Db2,routine,args);
        QCOMPARE(procedure.sql,QString(R"(CALL "owned"."Api"."owned_routine"(?, ?))"));
        QVERIFY(procedure.parameters[1].output && !procedure.parameters[1].input);
        routine.creationContext["db2MemberUnimplemented"] = true;
        QVERIFY_EXCEPTION_THROWN(jdbcRoutineCall(DatabaseKind::Db2,routine,args),std::runtime_error);
    }
    void db2EditsRetainGeneratedSpecificName() {
        auto p=profile(DatabaseKind::Db2);auto n=node();n.key="SQL_GENERATED_123";
        const auto sql=sourceTemplate(p,n);const auto edit=preserveDb2SpecificName(sql,n);
        QVERIFY(edit.contains("SPECIFIC \"owned\".\"SQL_GENERATED_123\"\nLANGUAGE SQL"));
        QCOMPARE(preserveDb2SpecificName(edit,n),edit);
        QVERIFY_EXCEPTION_THROWN(preserveDb2SpecificName(QString(edit).replace("SQL_GENERATED_123","OTHER_ID"),n),std::runtime_error);
    }
    void jdbcRoutineNavigationAndPropertiesPreserveSpecificNames() {
        MetadataDatabase db;auto p=profile(DatabaseKind::Teradata);
        CatalogNode folder;folder.kind="functions";folder.schema="owned";
        auto routines=rows({{"overloaded","specific_1","first"},{"overloaded","specific_2","second"}});
        routines.columns={"FUNCTION_NAME","SPECIFIC_NAME","REMARKS"};
        db.replies<<routines;
        const auto list=loadCatalog(db,p,folder,cancellation());
        QCOMPARE(list.nodes.size(),2);QVERIFY(list.nodes[0].expandable);
        QCOMPARE(list.nodes[0].name,QString("overloaded"));
        QCOMPARE(list.nodes[0].key,QString("specific_1"));
        auto params=rows({{"specific_1","p",1,"INTEGER",1},{"specific_2","other",1,"VARCHAR",1}});
        params.columns={"SPECIFIC_NAME","COLUMN_NAME","COLUMN_TYPE","TYPE_NAME","ORDINAL_POSITION"};
        auto n=list.nodes[0];
        db.replies<<routines<<params;
        const auto details=readCatalogObjectDetails(db,p,n,cancellation());
        QVERIFY2(details.error.isEmpty(),qPrintable(details.error));
        QVERIFY(std::any_of(details.properties.cbegin(),details.properties.cend(),[](const auto& field){return field.first=="p" && field.second=="IN INTEGER";}));
        QVERIFY(std::none_of(details.properties.cbegin(),details.properties.cend(),[](const auto& field){return field.first=="other";}));
        QCOMPARE(db.metadataRequests.last(),JdbcMetadata::FunctionColumns);
        const auto actions=nodeActions(n,true,p.driver);
        QVERIFY(actions.contains(NodeAction::ObjectProperties));
        QVERIFY(!actions.contains(NodeAction::NewSource));
    }
    void specializedTemplatesRenameOnlyTheHeader() {
        for(auto k:{DatabaseKind::H2,DatabaseKind::Db2,DatabaseKind::Firebird}) {
            auto p=profile(k);auto n=node();
            auto sql=sourceTemplate(p,n);sql+="\n-- owned_routine is documented here";
            n.object="renamed\"object";
            const auto renamed=rewriteSourceTarget(sql,p,n);
            QVERIFY(renamed.contains("\"renamed\"\"object\""));
            QVERIFY(renamed.endsWith("-- owned_routine is documented here"));
        }
    }
    void snowflakeRoutineIdentityAndGrantCopyArePreserved() {
        auto p=profile(DatabaseKind::Snowflake);p.database="APP";
        auto n=node();n.database="APP";n.schema="OWNED";n.name=n.object="COMPUTE";n.key="(NUMBER, VARCHAR)";
        SourceDefinition before;before.node=n;before.exists=true;
        const auto sql="CREATE FUNCTION \"APP\".\"OWNED\".\"COMPUTE\"(value NUMBER,label VARCHAR) RETURNS NUMBER LANGUAGE SQL AS $$ value $$;";
        const auto changed=vendorRoutineChangeSql(p,before,n,sql,false);
        QVERIFY(changed.startsWith("CREATE OR REPLACE"));
        QVERIFY(changed.contains("COPY GRANTS\nAS $$"));
        QCOMPARE(sourceDropSql(p,n),QString("DROP FUNCTION \"APP\".\"OWNED\".\"COMPUTE\"(NUMBER, VARCHAR)"));
        auto wrong=n;wrong.key="(NUMBER); DROP TABLE anything; SELECT (1)";
        QVERIFY_EXCEPTION_THROWN(sourceDropSql(p,wrong),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(vendorRoutineChangeSql(p,before,n,QString(sql).replace("label VARCHAR","label BOOLEAN"),false),std::runtime_error);
        n.kind="procedure";n.key="(NUMBER)";before.node=n;
        const auto procedure=vendorRoutineChangeSql(p,before,n,vendorRoutineTemplate(p,n),false);
        QVERIFY(procedure.contains("EXECUTE AS CALLER"));
        QVERIFY(!procedure.contains("EXECUTE COPY"));
        QVERIFY(procedure.contains("COPY GRANTS\nAS $$"));
        MetadataDatabase db;CatalogNode folder;folder.kind="functions";folder.database="APP";folder.schema="OWNED";
        db.replies<<rows({{"COMPUTE","(VALUE NUMBER(10, 2), LABEL VARCHAR)","comment"}});
        const auto list=loadCatalog(db,p,folder,cancellation());
        QCOMPARE(list.nodes[0].key,QString("(NUMBER, VARCHAR)"));
        QCOMPARE(list.nodes[0].name,QString("COMPUTE"));
    }
    void bigQueryDefinitionsUseDatasetScopeAndRejectExtraStatements() {
        auto p=profile(DatabaseKind::BigQuery);auto n=node("procedure");
        const auto sql=vendorRoutineTemplate(p,n);
        const auto changed=vendorRoutineChangeSql(p,{},n,sql,false);
        QVERIFY(changed.contains(QString(QChar(96))+"app.owned.owned_routine"+QChar(96)));
        auto nested=sql;nested.replace("SELECT p_value AS result;","IF p_value>0 THEN\n BEGIN\n SELECT CASE WHEN p_value>1 THEN 1 ELSE 0 END AS result;\n END;\n END IF;");
        QVERIFY(!vendorRoutineChangeSql(p,{},n,nested,false).isEmpty());
        QVERIFY_EXCEPTION_THROWN(vendorRoutineChangeSql(p,{},n,sql+"\nDROP TABLE unrelated;",false),std::runtime_error);
        n.kind="function";
        const auto js=QString("CREATE FUNCTION ")+QChar(96)+"app.owned.owned_routine"+QChar(96)+"(p_value INT64) RETURNS INT64 LANGUAGE js AS '''return p_value;''';";
        QVERIFY(vendorRoutineChangeSql(p,{},n,js,false).contains("'''return p_value;'''"));
        QVERIFY(!vendorRoutineChangeSql(p,{},n,"-- ''' comment\n"+js,false).isEmpty());
        const auto ordinary=QString("CREATE FUNCTION ")+QChar(96)+"app.owned.owned_routine"+QChar(96)+"(p_value INT64) RETURNS STRING AS (\"''' in an ordinary string\");";
        QVERIFY(!vendorRoutineChangeSql(p,{},n,ordinary,false).isEmpty());
        auto labeled=sql;labeled.replace("\nBEGIN","\nowned_block: BEGIN");labeled.replace("\nEND;","\nEND owned_block;");
        n.kind="procedure";QVERIFY(!vendorRoutineChangeSql(p,{},n,labeled,false).isEmpty());n.kind="function";
        MetadataDatabase db;
        db.replies<<rows({{sourceTemplate(p,n),"FUNCTION","SQL",QVariant(),"YES","created","altered"}})
            <<rows({{"p_value","IN","INT64","NO"},{QVariant(),QVariant(),"INT64","YES"}});
        const auto d=readSourceDefinition(db,p,n,cancellation());
        QCOMPARE(d.parameters.size(),2);
        QCOMPARE(db.querySchemas,QStringList{QStringLiteral("owned")});
        QVERIFY(db.queries[0].contains("`app`.`owned`.INFORMATION_SCHEMA.ROUTINES"));
        QVERIFY(db.queries[1].contains("specific_name='owned_routine'"));
    }
    void hanaRoutineEditsUseAlterAndKeepExecutionSettings() {
        auto p=profile(DatabaseKind::SapHana);auto n=node();n.name=n.object="OWNED_FUNCTION";
        SourceDefinition before;before.exists=true;before.node=n;before.node.key="123";
        auto sql=sourceTemplate(p,n);sql.replace("SQL SECURITY INVOKER","SQL SECURITY INVOKER\nDEFAULT SCHEMA \"other_schema\"");
        const auto changed=vendorRoutineChangeSql(p,before,n,sql,false);
        QVERIFY(changed.startsWith("ALTER FUNCTION"));
        QVERIFY(changed.contains("SQL SECURITY INVOKER"));QVERIFY(changed.contains("DEFAULT SCHEMA \"other_schema\""));
        MetadataDatabase db;db.replies<<rows({{sql,"123","TRUE","INVOKER","other_schema"}})
            <<rows({{"P_VALUE","IN","INTEGER",4,0}});
        const auto d=readSourceDefinition(db,p,n,cancellation());
        QCOMPARE(d.node.key,QString("123"));QCOMPARE(d.creationContext["defaultSchema"].toString(),QString("other_schema"));
        QVERIFY(db.queries[0].contains("SYS.FUNCTIONS"));
    }
    void spannerFunctionsUseOfficialDatabaseDdlAndKeepRemoteOptions() {
        auto p=profile(DatabaseKind::Spanner);p.database="projects/owned/instances/owned/databases/owned";
        auto n=node();n.schema="owned";n.database=p.database;
        QVERIFY(supportsSourceDesign(p.driver,"function"));QVERIFY(!supportsSourceDesign(p.driver,"procedure"));QVERIFY(!supportsSourceDesign(p.driver,"trigger"));
        QVERIFY(!supportsSourceDesign(DatabaseKind::SpannerPostgres,"function"));
        const QString sql="CREATE FUNCTION `owned.owned_routine`(value INT64) RETURNS INT64 NOT DETERMINISTIC LANGUAGE REMOTE OPTIONS(endpoint='https://owned.invalid/function', max_batching_rows=20)";
        MetadataDatabase db;db.replies<<rows({{"CREATE TABLE unrelated(id INT64) PRIMARY KEY(id)"},{sql}});
        const auto d=readSourceDefinition(db,p,n,cancellation());QCOMPARE(d.sql,sql);QCOMPARE(d.parameters.size(),1);
        QCOMPARE(db.metadataRequests,QVector<JdbcMetadata>{JdbcMetadata::SpannerDatabaseDdl});
        const auto changed=vendorRoutineChangeSql(p,d,n,d.sql,false);
        QVERIFY(changed.startsWith("CREATE OR REPLACE FUNCTION `owned`.`owned_routine`"));QVERIFY(changed.contains("max_batching_rows=20"));QVERIFY(changed.contains("NOT DETERMINISTIC"));
        QVERIFY_EXCEPTION_THROWN(vendorRoutineChangeSql(p,d,n,sql+"; DROP TABLE unrelated",false),std::runtime_error);
        db.replies<<rows({{sql}});db.replies[0].truncated=true;
        QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db,p,n,cancellation()),std::runtime_error);
    }
    void irisNewDefinitionsKeepOneObjectAndItsScope() {
        auto p=profile(DatabaseKind::Iris);auto n=node();n.schema="SQLUser";
        const auto sql=sourceTemplate(p,n);QCOMPARE(irisSourceCreateSql(p,n,sql),sql);
        QVERIFY(!irisSourceCreateSql(p,n,"-- { ignored }\n"+sql).isEmpty());
        QVERIFY(!irisSourceCreateSql(p,n,QString(sql).replace("QUIT pvalue","SET value=\"}\"\n    QUIT pvalue")).isEmpty());
        QVERIFY(!irisSourceCreateSql(p,n,QString(sql).replace("QUIT pvalue","&sql(SELECT '}' FROM SQLUser.OwnedTable)\n    QUIT pvalue")).isEmpty());
        QVERIFY(!irisSourceCreateSql(p,n,QString(sql).replace("pvalue INTEGER","pvalue VARCHAR(20) DEFAULT '{'")).isEmpty());
        QVERIFY_EXCEPTION_THROWN(irisSourceCreateSql(p,n,sql+"\nDROP TABLE unrelated"),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(irisSourceCreateSql(p,n,QString(sql).replace("CREATE FUNCTION","CREATE OR REPLACE FUNCTION")),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(irisSourceCreateSql(p,n,QString(sql).replace("LANGUAGE OBJECTSCRIPT","FOR Other.Class LANGUAGE OBJECTSCRIPT")),std::runtime_error);
        auto wrong=n;wrong.schema="other";QVERIFY_EXCEPTION_THROWN(irisSourceCreateSql(p,wrong,sql),std::runtime_error);
        n.kind="trigger";n.key="owned_table";const auto trigger=sourceTemplate(p,n);
        QVERIFY(!irisSourceCreateSql(p,n,trigger).isEmpty());
        QVERIFY_EXCEPTION_THROWN(irisSourceCreateSql(p,n,QString(trigger).replace("\"owned_table\"","\"other_table\"")),std::runtime_error);
        QVERIFY(nodeActions("trigger",true,p.driver).contains(NodeAction::CompileObject));
        QCOMPARE(nodeActions("function",true,p.driver).contains(NodeAction::DebugSource),
                 debugCapabilities(p.driver).backend==DebugBackend::InterSystems);
    }
    void cacheAtelierEditsOneVersionedClassMemberAndReportsCompileErrors() {
        auto p=profile(DatabaseKind::Cache);
        p.interSystemsAtelierPort=57772;
        p.interSystemsAtelierTls=false;
        ConnectionProfile restored=profile(DatabaseKind::Cache);
        readConnectionOptions(restored,connectionOptionsJson(p));
        QCOMPARE(restored.interSystemsAtelierPort,57772);
        QVERIFY(!restored.interSystemsAtelierTls);
        readConnectionOptions(restored,{});
        QCOMPARE(restored.interSystemsAtelierPort,0);
        QVERIFY(restored.interSystemsAtelierTls);
        for (const auto& kind:QStringList{"function","procedure","trigger"})
            QVERIFY(nodeActions(kind,true,p.driver).contains(NodeAction::CompileObject));

        SourceDefinition source;
        source.node=node();
        source.sql="  QUIT 1\n";
        source.creationContext={{"className","Owned.Échantillon"},{"memberName","Example"},
            {"classCreated","68900,12345.2"},{"classChanged","68901,54321.3"}};
        const auto expected=cacheAtelierMember(source);
        const QString prefix=R"XML(<?xml version="1.0" encoding="UTF-8"?>
<Export generator="Cache" version="25">
<Class name="Owned.Échantillon">
<TimeCreated>68900,12345.2</TimeCreated>
<TimeChanged>68901,54321.3</TimeChanged>
<Method name="Example"><Language>objectscript</Language><Implementation>)XML";
        const QString suffix=R"XML(</Implementation></Method>
<Method name="Other"><Implementation><![CDATA[  QUIT -1]]></Implementation></Method>
<Storage name="Default"><Type>%Library.CacheStorage</Type></Storage>
</Class>
</Export>)XML";
        const QString xml=prefix+"<![CDATA[\n  QUIT 1\n]]>"+suffix;
        QCOMPARE(atelierClassMemberXml(xml,expected),QString("\n  QUIT 1\n"));
        const QString replacement=QString::fromUtf8("  QUIT \"<é]]>🚀&>\"\n");
        const auto modified=atelierClassMemberXml(xml,expected,replacement);
        QVERIFY(modified.startsWith(prefix));
        QVERIFY(modified.endsWith(suffix));
        auto updated=expected;
        updated.body=replacement;
        QCOMPARE(atelierClassMemberXml(modified,updated),replacement);
        auto stale=expected;
        stale.changed="68901,54321.2";
        QVERIFY_EXCEPTION_THROWN(atelierClassMemberXml(xml,stale),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(atelierClassMemberXml(xml,expected,QString(" ")),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(atelierClassMemberXml(QString(xml).replace("68901,54321.3","68901,0"),expected),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(atelierClassMemberXml(QString(xml).replace("name=\"Other\"","name=\"Example\""),expected),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(atelierClassMemberXml(QString(xml).replace("</Export>","<Class name=\"Extra\"/></Export>"),expected),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(atelierClassMemberXml(QString(xml).replace("<Export","<!DOCTYPE Export [<!ENTITY x '</Class>'>]>\n<Export"),expected),std::runtime_error);
        for (const auto& type:QStringList{"Trigger","Query"}) {
            auto member=expected;
            member.category=type;
            member.bodyElement=type=="Trigger"?"Code":"SqlQuery";
            auto xmlMember=xml;
            xmlMember.replace("<Method name=\"Example\"","<"+member.category+" name=\"Example\"");
            xmlMember.replace("</Implementation></Method>\n<Method","</"+member.bodyElement+"></"+member.category+">\n<Method");
            xmlMember.replace("</Language><Implementation>","</Language><"+member.bodyElement+">");
            QVERIFY(atelierClassMemberXml(xmlMember,member,replacement).contains("<"+member.bodyElement+">"));
        }

        struct Message { QByteArray method,path,payload; native::HttpHeaders headers; };
        QVector<Message> calls;
        QVector<native::HttpResponse> replies;
        const auto encoded=[](const QJsonObject& result) {
            return QJsonDocument(QJsonObject{
                {"status",QJsonObject{{"errors",QJsonArray{}},{"summary",""}}},{"result",result}}).toJson();
        };
        const auto doc=QJsonObject{{"name",expected.document},{"status",""},{"enc",false},
            {"content",QJsonArray::fromStringList(xml.split('\n'))}};
        replies << native::HttpResponse{200,encoded(doc),{{"ETag","2026-12-07 09:04:03.012"}}}
                << native::HttpResponse{200,encoded(doc),{}}
                << native::HttpResponse{200,encoded({{"content",QJsonArray{QJsonObject{
                    {"name",expected.document},{"status",""}}}}}),{}}
                << native::HttpResponse{409,{},{}}
                << native::HttpResponse{200,encoded({{"content",QJsonArray{QJsonObject{
                    {"name",expected.document},{"status","ERROR #5001: invalid member"}}}}}),{}};
        const AtelierRequest request=[&](const auto& method,const auto& path,const auto& payload,
                                         const auto& headers,const auto&) {
            calls<<Message{method,path,payload,headers};
            if(replies.isEmpty()) throw std::runtime_error("unexpected request");
            return replies.takeFirst();
        };
        const auto cancel=cancellation();
        const auto baseline=readAtelierClass(request,"TEST-NS",expected,cancel);
        QCOMPARE(baseline.xml,xml);
        writeAtelierClass(request,"TEST-NS",expected,baseline,modified,cancel);
        compileAtelierClass(request,"TEST-NS",expected,cancel);
        QCOMPARE(calls[0].method,QByteArray("GET"));
        QCOMPARE(calls[0].path,QByteArray("/api/atelier/v2/TEST-NS/doc/Owned.%C3%89chantillon.cls?format=xml"));
        QCOMPARE(calls[1].method,QByteArray("PUT"));
        QCOMPARE(calls[1].headers.value(1).first,QByteArray("If-None-Match"));
        QCOMPARE(calls[1].headers.value(1).second,baseline.version);
        QCOMPARE(QJsonDocument::fromJson(calls[1].payload).object().value("content").toArray(),
                 QJsonArray::fromStringList(modified.split('\n')));
        QCOMPARE(calls[2].method,QByteArray("POST"));
        QCOMPARE(calls[2].path,QByteArray("/api/atelier/v1/TEST-NS/action/compile?flags=ckl&source=0"));
        QCOMPARE(QJsonDocument::fromJson(calls[2].payload).array(),QJsonArray{expected.document});
        QVERIFY_EXCEPTION_THROWN(writeAtelierClass(request,"TEST-NS",expected,baseline,modified,cancel),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(compileAtelierClass(request,"TEST-NS",expected,cancel),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(readAtelierClass(request,"%SYS",expected,cancel),std::runtime_error);
        QCOMPARE(calls.size(),5);
    }
    void trinoSelectsExactOverloadAndPreservesCompoundDefinition() {
        auto p=profile(DatabaseKind::Trino);p.database="memory";auto n=node();n.database="memory";n.key="(integer)";
        MetadataDatabase db;auto folder=n;folder.kind="functions";
        db.replies<<rows({{"owned_routine","integer","integer","scalar",true,"owned"},{"owned_routine","bigint","bigint","scalar",true,"other"}});
        const auto list=loadCatalog(db,p,folder,cancellation());QCOMPARE(list.nodes.size(),2);QVERIFY(list.nodes[0].key!=list.nodes[1].key);
        const auto sql=sourceTemplate(p,n);auto other=sql;other.replace("integer","bigint");
        db.replies<<rows({{other},{sql}});const auto d=readSourceDefinition(db,p,n,cancellation());QCOMPARE(d.sql,sql);QCOMPARE(d.parameters.size(),1);
        QVERIFY(sourceCallSql(p,d).contains("CAST(NULL AS integer)"));
        const auto call=jdbcRoutineCall(p.driver,d,{{0,{JdbcRoutineArgumentMode::Value,"5"}}});
        QCOMPARE(call.sql,QString(R"(SELECT "memory"."owned"."owned_routine"(CAST(? AS integer)) AS RESULT)"));
        const auto validation=trinoRoutineValidationSql(d);
        QVERIFY(validation.startsWith(R"(EXPLAIN (TYPE VALIDATE) WITH FUNCTION "owned_routine")"));
        QVERIFY(validation.endsWith(R"(SELECT "owned_routine"(CAST(NULL AS integer)))"));
        QCOMPARE(sourceDropSql(p,n),QString("DROP FUNCTION \"memory\".\"owned\".\"owned_routine\"(integer)"));
        auto compound=sql;compound.replace("RETURN p_value;","BEGIN\n IF p_value>0 THEN\n RETURN CASE WHEN p_value>1 THEN p_value ELSE 1 END;\n END IF;\n RETURN 0;\nEND;");
        QVERIFY(!vendorRoutineChangeSql(p,d,n,compound,false).isEmpty());
        auto compoundDefinition=d;
        compoundDefinition.sql=QString(compound).replace("BEGIN","SECURITY DEFINER\nBEGIN");
        const auto compoundCheck=trinoRoutineValidationSql(compoundDefinition);
        QVERIFY(compoundCheck.contains("BEGIN\n IF"));
        QVERIFY(!compoundCheck.contains("SECURITY DEFINER"));
        QVERIFY(compoundCheck.contains("END\nSELECT"));
        QVERIFY_EXCEPTION_THROWN(vendorRoutineChangeSql(p,d,n,compound+"\nDROP TABLE unrelated;",false),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(vendorRoutineChangeSql(p,d,n,other,false),std::runtime_error);
        const auto python=QString(sql).replace("RETURN p_value;","LANGUAGE PYTHON AS $$\n# body;\nreturn p_value\n$$;");
        QVERIFY(!vendorRoutineChangeSql(p,d,n,python,false).isEmpty());
    }
    void trinoDraftTrialKeepsDefinitionLocalAndPreservesCallDiagnostics() {
        auto profileValue=profile(DatabaseKind::Trino);
        auto definition=SourceDefinition{};
        definition.exists=true;
        definition.node=node();
        definition.node.key="(integer)";
        definition.sql=QStringLiteral(
            "CREATE FUNCTION app.owned.owned_routine(p_value integer) RETURNS integer\n"
            "SECURITY DEFINER\nBEGIN RETURN p_value * 7; END; -- local note");
        CatalogNode parameter;
        parameter.name="p_value";
        parameter.detail="IN integer";
        definition.parameters.append(parameter);
        auto input=QHash<int,JdbcRoutineArgument>{{0,{JdbcRoutineArgumentMode::Value,"5"}}};
        const auto call=jdbcRoutineCall(profileValue.driver,definition,input);
        const auto trial=trinoRoutineTrialSql(definition);
        QVERIFY(trial.startsWith(R"(WITH FUNCTION "quesail_preview_function"(p_value integer))"));
        QVERIFY(trial.contains("RETURN p_value * 7;"));
        QVERIFY(!trial.contains("SECURITY DEFINER"));
        QVERIFY(trial.endsWith(R"(SELECT "quesail_preview_function"(CAST(? AS integer)) AS RESULT)"));

        MetadataDatabase database;
        database.replies << rows({{35}},{"RESULT"});
        const auto result=executeTrinoRoutineTrial(database,definition,call,cancellation());
        QCOMPARE(database.queries,QStringList{trial});
        QCOMPARE(database.lastBindings,QVector<QVariant>{"5"});
        QCOMPARE(result.rows,rows({{35}}).rows);
        QCOMPARE(result.moreResults.size(),1);
        QCOMPARE(result.moreResults.front().rows.front().value(1).toString(),QString("(integer)"));

        QueryResult error;
        error.error="division by zero";
        database.replies << error;
        const auto failed=executeTrinoRoutineTrial(database,definition,call,cancellation());
        QCOMPARE(failed.error,error.error);
        QCOMPARE(failed.moreResults.size(),1);

        for (const auto& bad:QStringList{
                definition.sql+"\nDROP TABLE t",
                QString(definition.sql).replace("app.owned","other.owned"),
                QString(definition.sql).replace("p_value * 7","?"),
                QString(definition.sql).replace("p_value integer","p_value bigint"),
                QString(definition.sql).replace("p_value * 7","quesail_preview_function(p_value)")}) {
            auto invalid=definition;
            invalid.sql=bad;
            QVERIFY_EXCEPTION_THROWN(trinoRoutineTrialSql(invalid),std::runtime_error);
        }
    }
    void redshiftCatalogAndDefinitionPreserveOverloadIdentity() {
        auto p=profile(DatabaseKind::Redshift);MetadataDatabase db;auto folder=node();folder.kind="functions";
        db.replies<<rows({{folder.database}})
            <<rows({{"overloaded","123",2,"sql"},{"overloaded","124",1,"sql"}})
            <<rows({{"123",1,"integer"},{"123",2,"character varying"},{"124",1,"boolean"}});
        const auto list=loadCatalog(db,p,folder,cancellation());QVERIFY2(list.error.isEmpty(),qPrintable(list.error));QCOMPARE(list.nodes.size(),2);
        QCOMPARE(sourceDropSql(p,list.nodes[0]),QString("DROP FUNCTION \"owned\".\"overloaded\"(integer, character varying)"));
        QVERIFY(sourceDropSql(p,list.nodes[1]).contains("(boolean)"));
        db.replies<<rows({{folder.database}})
            <<rows({{"SELECT $1 + length($2)","sql","integer","s","owner"}})
            <<rows({{QVariant(),"i","integer"},{QVariant(),"i","character varying"}});
        const auto d=readSourceDefinition(db,p,list.nodes[0],cancellation());
        QCOMPARE(d.parameters.size(),3);QVERIFY(d.sql.contains("STABLE"));QVERIFY(d.sql.contains("SELECT $1 + length($2)"));
        QVERIFY(d.sql.contains("(integer, character varying)"));
        const auto call=sourceCallSql(p,d);QVERIFY(call.contains("CAST(NULL AS integer)"));QVERIFY(call.contains("CAST(NULL AS character varying)"));
        QVERIFY(!db.queries.join(' ').contains("pg_get_functiondef"));
    }
    void redshiftProcedureUsesCompleteShowDefinitionAndTypedInputCalls() {
        auto p=profile(DatabaseKind::Redshift);auto n=node("procedure");n.key="123";MetadataDatabase db;
        const auto sql="CREATE OR REPLACE PROCEDURE owned.owned_routine(IN p integer, INOUT r integer, OUT result integer) NONATOMIC AS $$ BEGIN r:=p; result:=p; END; $$ LANGUAGE plpgsql SECURITY INVOKER;";
        db.replies<<rows({{n.database}})
            <<rows({{"body","plpgsql","void","v","owner"}})
            <<rows({{"p","i","integer"},{"r","b","integer"},{"result","o","integer"}})<<rows({{sql}});
        const auto d=readSourceDefinition(db,p,n,cancellation());QCOMPARE(d.sql,QString(sql));QVERIFY(db.queries.last().contains("SHOW PROCEDURE"));
        QCOMPARE(d.node.detail,QString("integer, integer"));
        const auto bound=jdbcRoutineCall(p.driver,d,{{0,{JdbcRoutineArgumentMode::Value,"5"}}});
        QCOMPARE(bound.sql,QString(R"(CALL "owned"."owned_routine"(CAST(? AS INTEGER), CAST(? AS INTEGER)))"));
        QCOMPARE(bound.parameters.size(),2);
        QCOMPARE(bound.parameters.front().value.toString(),QString("5"));
        const auto call=sourceCallSql(p,d);
        QCOMPARE(call.count("CAST(NULL AS integer)"),2);QVERIFY(!call.contains("result OUT"));
        auto changed=redshiftRoutineChangeSql(d.sql,p,n,true);QVERIFY(changed.contains("NONATOMIC"));QVERIFY(changed.contains("SECURITY INVOKER"));
        QVERIFY_EXCEPTION_THROWN(redshiftRoutineChangeSql(d.sql+"\nDROP TABLE other;",p,n,true),std::runtime_error);
        auto f=node();QVERIFY(!redshiftRoutineChangeSql(sourceTemplate(p,f),p,f,false).isEmpty());
        QVERIFY_EXCEPTION_THROWN(redshiftRoutineChangeSql(QString(sourceTemplate(p,f)).replace("LANGUAGE sql","LANGUAGE plpythonu"),p,f,false),std::runtime_error);
    }
    void h2AliasLifecycleAndFailedCompilationRestoresDefinition_data() {
        QTest::addColumn<QString>("jar");QTest::addColumn<bool>("legacy");
        QTest::newRow("h2-current")<<qEnvironmentVariable("QUESAIL_ROUTINE_H2_JAR")<<false;
        const auto jar=qEnvironmentVariable("QUESAIL_ROUTINE_H2_LEGACY_JAR");
        if(!jar.isEmpty())QTest::newRow("h2-2.1-manual-jdbc")<<jar<<true;
    }
    void h2AliasLifecycleAndFailedCompilationRestoresDefinition() {
#ifndef QUESAIL_ROUTINE_JDBC
        QSKIP("JDBC support is disabled");
#else
        QFETCH(QString,jar);QFETCH(bool,legacy);
        if(jar.isEmpty())QSKIP("Set QUESAIL_ROUTINE_H2_JAR to test an owned temporary H2 database");
        QTemporaryDir temp;QVERIFY(temp.isValid());
        auto p=profile(legacy?DatabaseKind::H2Legacy:DatabaseKind::H2);p.h2File=true;p.user="sa";p.database=temp.filePath("routines.mv.db");
        p.jdbcDriverJar=jar;p.credentialSource=CredentialSource::Passwordless;
        if(legacy){p.jdbcDriverClass="org.h2.Driver";p.jdbcConnectionUrl="jdbc:h2:file:"+temp.filePath("routines")+";IFEXISTS=TRUE;AUTO_SERVER=TRUE";}
        auto n=node();n.schema="PUBLIC";n.name=n.object="OWNED_ROUTINE";
        const auto token=cancellation();
        try {
            JdbcConnectionSpec setup{jar,"org.h2.Driver","jdbc:h2:file:"+temp.filePath("routines"),{{"user","sa"}},sql::Dialect::PostgreSQL,5,5};
            auto created=connectJdbc(setup);created.reset();
            auto result=applySourceChanges(p,{},n,sourceTemplate(p,n),false,token);
            QVERIFY2(result.applied,qPrintable(result.error));QVERIFY2(result.refreshError.isEmpty(),qPrintable(result.refreshError));
            auto db=connectDatabase(p);
            auto call=db->execute("SELECT PUBLIC.OWNED_ROUTINE(5)",{},token);
            QVERIFY2(call.error.isEmpty(),qPrintable(call.error));QCOMPARE(call.rows[0][0].toInt(),5);
            CatalogNode folder;folder.kind="functions";folder.schema="PUBLIC";
            auto list=loadCatalog(*db,p,folder,token);QVERIFY2(list.error.isEmpty(),qPrintable(list.error));QCOMPARE(list.nodes.size(),1);
            auto before=result.definition;auto changed=before.sql;changed.replace("return value;","return value+7;");
            result=applySourceChanges(p,before,n,changed,false,token);
            QVERIFY2(result.applied,qPrintable(result.error));QVERIFY2(result.refreshError.isEmpty(),qPrintable(result.refreshError));
            QCOMPARE(db->execute("SELECT PUBLIC.OWNED_ROUTINE(5)",{},token).rows[0][0].toInt(),12);
            before=result.definition;changed=before.sql;changed.replace("return value+7;","return missingValue;");
            result=applySourceChanges(p,before,n,changed,false,token);
            QVERIFY(!result.applied);QVERIFY2(result.restored,qPrintable(result.error+"\n"+result.warning));
            QCOMPARE(readSourceDefinition(*db,p,n,token).sql,before.sql);
            auto removed=changeCatalogObject(p,n,CatalogObjectChange::Drop,token);
            QVERIFY2(removed.applied,qPrintable(removed.error));QCOMPARE(loadCatalog(*db,p,folder,token).nodes.size(),0);
            auto alias=n;alias.name=alias.object="OWNED_OVERLOAD";
            auto createdAlias=db->execute("CREATE ALIAS PUBLIC.OWNED_OVERLOAD FOR 'java.lang.Integer.toString'",{},token);
            QVERIFY2(createdAlias.error.isEmpty(),qPrintable(createdAlias.error));
            const auto overloads=readSourceDefinition(*db,p,alias,token);QCOMPARE(overloads.creationContext.value("overloads").toInt(),2);
            QCOMPARE(loadCatalog(*db,p,folder,token).nodes.size(),1);
            QVERIFY_EXCEPTION_THROWN(sourceCallSql(p,overloads),std::runtime_error);
            const auto rewritten=applySourceChanges(p,overloads,alias,overloads.sql+"\n-- owned alias edit",false,token);
            QVERIFY2(rewritten.applied,qPrintable(rewritten.error));
            const auto called=db->execute("SELECT PUBLIC.OWNED_OVERLOAD(5),PUBLIC.OWNED_OVERLOAD(15,16)",{},token);
            QVERIFY2(called.error.isEmpty(),qPrintable(called.error));QCOMPARE(called.rows[0][0].toString(),QString("5"));QCOMPARE(called.rows[0][1].toString(),QString("f"));
            QVERIFY(changeCatalogObject(p,alias,CatalogObjectChange::Drop,token).applied);
            QVERIFY2(supportsSourceDesign(p.driver,"trigger"),"Both H2 transports must expose trigger design");
            auto table=db->execute("CREATE TABLE PUBLIC.OWNED_TRIGGER_TARGET(N INT)",{},token);QVERIFY2(table.error.isEmpty(),qPrintable(table.error));
            auto trigger=n;trigger.kind="trigger";trigger.object=trigger.name="OWNED_TRIGGER";trigger.key="OWNED_TRIGGER_TARGET";
            auto triggerSql=sourceTemplate(p,trigger);triggerSql.replace("throws java.sql.SQLException {","throws java.sql.SQLException { newRow[0]=((Number)newRow[0]).intValue()+1;");
            auto saved=applySourceChanges(p,{},trigger,triggerSql,false,token);QVERIFY2(saved.applied,qPrintable(saved.error));QVERIFY2(saved.refreshError.isEmpty(),qPrintable(saved.refreshError));
            auto insert=db->execute("INSERT INTO PUBLIC.OWNED_TRIGGER_TARGET VALUES(5)",{},token);QVERIFY2(insert.error.isEmpty(),qPrintable(insert.error));
            QCOMPARE(db->execute("SELECT N FROM PUBLIC.OWNED_TRIGGER_TARGET",{},token).rows[0][0].toInt(),6);
            auto triggerFolder=trigger;triggerFolder.kind="triggers";triggerFolder.object.clear();triggerFolder.key.clear();
            const auto triggerList=loadCatalog(*db,p,triggerFolder,token);QVERIFY2(triggerList.error.isEmpty(),qPrintable(triggerList.error));QCOMPARE(triggerList.nodes.size(),1);
            auto triggerEdit=saved.definition.sql;triggerEdit.replace("intValue()+1","intValue()+2");
            saved=applySourceChanges(p,saved.definition,trigger,triggerEdit,false,token);QVERIFY2(saved.applied,qPrintable(saved.error));
            auto broken=saved.definition.sql;broken.replace("intValue()+2","missingOwnedMethod()");
            const auto rejected=applySourceChanges(p,saved.definition,trigger,broken,false,token);QVERIFY(!rejected.applied);QVERIFY2(rejected.restored,qPrintable(rejected.error+rejected.warning));
            QCOMPARE(readSourceDefinition(*db,p,trigger,token).sql,saved.definition.sql);
            QVERIFY(changeCatalogObject(p,trigger,CatalogObjectChange::Drop,token).applied);
            QCOMPARE(loadCatalog(*db,p,triggerFolder,token).nodes.size(),0);

        } catch(const std::exception& e){QFAIL(e.what());}
#endif
    }
    void duckDbMacrosPreserveDefaultsTypesOverloadsAndTableResults() {
#ifndef QUESAIL_ROUTINE_DUCKDB
        QSKIP("DuckDB support is disabled");
#else
        QTemporaryDir temp;QVERIFY(temp.isValid());const auto path=temp.filePath("macros.duckdb");
        duckdb_database handle=nullptr;
        duckdb_config config=nullptr;QCOMPARE(duckdb_create_config(&config),DuckDBSuccess);
        QCOMPARE(duckdb_set_config(config,"storage_compatibility_version","v1.4.0"),DuckDBSuccess);
        QCOMPARE(duckdb_open_ext(path.toUtf8().constData(),&handle,config,nullptr),DuckDBSuccess);
        duckdb_destroy_config(&config);duckdb_close(&handle);
        auto p=profile(DatabaseKind::DuckDb);p.database=path;
        const auto c=cancellation();
        try {
            auto db=connectDatabase(p);
            auto r=db->execute("CREATE SCHEMA owned",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));
            for(const auto& sql:QStringList{
                "CREATE MACRO owned.defaults(x INTEGER,y := 5) AS x+y",
                "CREATE MACRO owned.overloaded(x) AS x+1,(x,y) AS x+y",
                "CREATE MACRO owned.table_result(x) AS TABLE SELECT x AS n"}) {
                r=db->execute(sql,{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));
            }
            CatalogNode folder;folder.kind="functions";folder.schema="owned";folder.database=path;
            const auto list=loadCatalog(*db,p,folder,c);QCOMPARE(list.nodes.size(),3);
            for(auto n:list.nodes) {
                const auto before=readSourceDefinition(*db,p,n,c);
                QVERIFY2(!before.sql.isEmpty(),qPrintable(n.name));
                if(n.object=="defaults"){QVERIFY(before.sql.contains(":="));QVERIFY(before.sql.contains("INTEGER"));}
                if(n.object=="overloaded")QCOMPARE(before.creationContext["overloads"].toInt(),2);
                auto changed=before.sql;
                if(n.object=="defaults")changed.replace("(x + y)","(x + y + 7)");
                else if(n.object=="overloaded")changed.replace("(x + 1)","(x + 2)");
                else changed.replace("SELECT x AS n","SELECT x+7 AS n");
                const auto saved=applySourceChanges(p,before,n,changed,false,c);
                QVERIFY2(saved.applied,qPrintable(saved.error));QVERIFY2(saved.refreshError.isEmpty(),qPrintable(saved.refreshError));
                if(n.object=="defaults")QCOMPARE(db->execute("SELECT owned.defaults(2)",{},c).rows[0][0].toInt(),14);
                if(n.object=="overloaded") {
                    QCOMPARE(db->execute("SELECT owned.overloaded(2)",{},c).rows[0][0].toInt(),4);
                    QCOMPARE(db->execute("SELECT owned.overloaded(2,3)",{},c).rows[0][0].toInt(),5);
                }
                if(n.object=="table_result") {
                    QCOMPARE(db->execute("SELECT * FROM owned.table_result(2)",{},c).rows[0][0].toInt(),9);
                    QVERIFY(sourceCallSql(p,saved.definition).startsWith("SELECT * FROM "));
                }
                const auto removed=changeCatalogObject(p,saved.definition.node,CatalogObjectChange::Drop,c);
                QVERIFY2(removed.applied,qPrintable(removed.error));
            }
            QCOMPARE(loadCatalog(*db,p,folder,c).nodes.size(),0);
        }catch(const std::exception& e){QFAIL(e.what());}
#endif
    }
    void disposableServerProbe() {
        if(qEnvironmentVariable("QUESAIL_ROUTINE_FIXTURE").isEmpty())QSKIP("No disposable server requested");
        try {
            const auto p=disposableProfile();auto db=connectDatabase(p);
            const auto query=p.driver==DatabaseKind::Firebird?"SELECT 1 FROM RDB$DATABASE":
                usesOracleSql(routineSqlKind(p.driver))?"SELECT 1 FROM dual":p.driver==DatabaseKind::Db2?"VALUES 1":"SELECT 1";
            const auto r=db->execute(query,{},cancellation());QVERIFY2(r.error.isEmpty(),qPrintable(r.error));
        }catch(const std::exception& e){QFAIL(e.what());}
    }
    void disposableServerPackageLifecycle() {
        if(qEnvironmentVariable("QUESAIL_ROUTINE_FIXTURE").isEmpty())QSKIP("No disposable server requested");
        const auto p=disposableProfile();if(!supportsPackages(p.driver))QSKIP("No native packages");
        try {
            const auto c=cancellation();auto db=connectDatabase(p);auto n=node("packageSpec");n.schema=namespaceFor(p);n.database=p.database;n.object=n.name="OWNED_PACKAGE";
            const auto name=target(p,n.schema,n.object);const bool fb=p.driver==DatabaseKind::Firebird;
            const auto header="CREATE PACKAGE "+name+(fb?" AS BEGIN FUNCTION owned_function(p_value INTEGER) RETURNS INTEGER; PROCEDURE owned_procedure(p_value INTEGER); END":" AS FUNCTION owned_function(p_value IN INTEGER) RETURN INTEGER; PROCEDURE owned_procedure(p_value IN INTEGER); END;");
            const auto implementation="CREATE PACKAGE BODY "+name+(fb?" AS BEGIN FUNCTION owned_function(p_value INTEGER) RETURNS INTEGER AS BEGIN RETURN p_value; END PROCEDURE owned_procedure(p_value INTEGER) AS BEGIN END END":" AS FUNCTION owned_function(p_value IN INTEGER) RETURN INTEGER IS BEGIN RETURN p_value; END; PROCEDURE owned_procedure(p_value IN INTEGER) IS BEGIN NULL; END; END;");
            auto result=applySourceChanges(p,{},n,header,false,c);
            QVERIFY2(result.applied,qPrintable("Create package: "+result.error));QVERIFY2(result.refreshError.isEmpty(),qPrintable(result.refreshError));
            auto spec=result.definition;
            auto body=n;body.kind="packageBody";result=applySourceChanges(p,{},body,implementation,false,c);
            QVERIFY2(result.applied,qPrintable("Create body: "+result.error));QVERIFY2(result.refreshError.isEmpty(),qPrintable(result.refreshError));
            auto original=result.definition;SourceDefinition memberDefinition;
            auto container=n;container.kind="package";const auto entries=loadCatalog(*db,p,container,c);QVERIFY2(entries.error.isEmpty(),qPrintable(entries.error));QCOMPARE(entries.nodes.size(),4);
            for(const auto& entry:entries.nodes) {
                if(!isPackageMember(entry))continue;
                const auto actions=nodeActions(entry,true,p.driver);QVERIFY(!actions.contains(NodeAction::DropSource));QVERIFY(!actions.contains(NodeAction::NewSource));QVERIFY(!actions.contains(NodeAction::DebugSource));
                const auto d=readSourceDefinition(*db,p,entry,c);if(entry.kind=="function")memberDefinition=d;QVERIFY(!d.parameters.isEmpty());QVERIFY(d.sql.contains("PACKAGE BODY",Qt::CaseInsensitive));
                const auto call=sourceCallSql(p,d);QVERIFY2(call.contains("\"OWNED_PACKAGE\".\""+entry.object+"\""),qPrintable(call));
                const auto details=readCatalogObjectDetails(*db,p,entry,c);QVERIFY2(!details.sql.isEmpty(),qPrintable(details.warning));
                if(p.driver==DatabaseKind::Oracle){const auto compiled=changeCatalogObject(p,entry,CatalogObjectChange::Compile,c);QVERIFY2(compiled.applied && compiled.error.isEmpty(),qPrintable(compiled.error+compiled.diagnostics));}
            }
            QVERIFY(!memberDefinition.sql.isEmpty());auto changed=memberDefinition.sql;changed.replace("RETURN p_value;","RETURN p_value+7;");
            result=applySourceChanges(p,memberDefinition,memberDefinition.node,changed,false,c);QVERIFY2(result.applied,qPrintable("Edit package body: "+result.error));
            const auto edited=readSourceDefinition(*db,p,body,c);
            auto query="SELECT "+target(p,n.schema,n.object)+".\"OWNED_FUNCTION\"(5)"+(p.driver==DatabaseKind::Oracle?" FROM dual":" FROM RDB$DATABASE");
            auto execution=db->execute(query,{},c);QVERIFY2(execution.error.isEmpty(),qPrintable(execution.error));QCOMPARE(execution.rows[0][0].toInt(),12);
            const auto stale=applySourceChanges(p,original,body,original.sql,false,c);QVERIFY(!stale.applied);QVERIFY(!stale.partial);
            const auto editedMember=readSourceDefinition(*db,p,memberDefinition.node,c);auto invalid=editedMember.sql;invalid.replace("RETURN p_value+7;","RETURN missing_owned_identifier;");db.reset();
            const auto bad=applySourceChanges(p,editedMember,editedMember.node,invalid,false,c);QVERIFY(!bad.applied);QVERIFY2(bad.rolledBack || bad.restored,qPrintable(bad.error+bad.warning));
            db=connectDatabase(p);execution=db->execute(query,{},c);QVERIFY2(execution.error.isEmpty(),qPrintable(execution.error));QCOMPARE(execution.rows[0][0].toInt(),12);
            const auto fresh=readSourceDefinition(*db,p,body,c);db.reset();result=applySourceChanges(p,fresh,body,{},true,c);QVERIFY2(result.deleted,qPrintable(result.error));
            db=connectDatabase(p);spec=readSourceDefinition(*db,p,n,c);db.reset();result=applySourceChanges(p,spec,n,{},true,c);QVERIFY2(result.deleted,qPrintable(result.error));
            auto folder=n;folder.kind="packages";folder.object.clear();db=connectDatabase(p);const auto final=loadCatalog(*db,p,folder,c);QVERIFY2(final.error.isEmpty(),qPrintable(final.error));QVERIFY(final.nodes.isEmpty());
        }catch(const std::exception& e){QFAIL(e.what());}
    }
    void ownedStandardRoutineLifecycle() {
        if(qEnvironmentVariable("QUESAIL_ROUTINE_STANDARD_OWNED")!="1")QSKIP("Start a newly owned HyperSQL / Derby network fixture");
        auto p=profile(databaseKindFromKey(qEnvironmentVariable("QUESAIL_ROUTINE_STANDARD_KIND")));p.user=p.driver==DatabaseKind::Derby?"APP":"SA";p.password=qEnvironmentVariable("QUESAIL_ROUTINE_STANDARD_PASSWORD");
        p.jdbcDriverJar=qEnvironmentVariable("QUESAIL_ROUTINE_STANDARD_JAR");p.jdbcDriverClass=qEnvironmentVariable("QUESAIL_ROUTINE_STANDARD_CLASS");p.jdbcConnectionUrl=qEnvironmentVariable("QUESAIL_ROUTINE_STANDARD_URL");
        p.advanced.connectTimeout=5;const auto c=cancellation();auto n=node();n.database=p.database;n.schema=p.driver==DatabaseKind::Derby?"APP":"PUBLIC";n.object=n.name="OWNED_NATIVE_FUNCTION";
        QString phase="create function";try{
            auto result=applySourceChanges(p,{},n,sourceTemplate(p,n),false,c);QVERIFY2(result.applied,qPrintable(result.error));QVERIFY2(result.refreshError.isEmpty(),qPrintable(result.refreshError));n=result.definition.node;
            phase="list and grant function";auto db=connectDatabase(p);auto before=result.definition;QVERIFY(!before.node.key.isEmpty());QVERIFY(!before.parameters.isEmpty());auto folder=n;folder.kind="functions";folder.object.clear();const auto listed=loadCatalog(*db,p,folder,c);QVERIFY2(listed.error.isEmpty(),qPrintable(listed.error));QCOMPARE(listed.nodes.size(),1);
            const auto name=target(p,n.schema,n.object);auto r=db->execute("GRANT EXECUTE ON FUNCTION "+name+" TO PUBLIC",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));
            auto changed=before.sql;if(p.driver==DatabaseKind::Derby)changed.replace("java.lang.Math.abs","java.lang.Math.negateExact");else changed.replace(QRegularExpression("RETURN\\s+P_VALUE",QRegularExpression::CaseInsensitiveOption),"RETURN P_VALUE+7");QVERIFY(changed!=before.sql);
            phase="edit function";result=applySourceChanges(p,before,n,changed,false,c);QVERIFY2(result.applied,qPrintable(result.error));QVERIFY2(result.refreshError.isEmpty(),qPrintable(result.refreshError));n=result.definition.node;
            phase="invoke function";r=db->execute("VALUES "+name+"(5)",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));QCOMPARE(r.rows[0][0].toInt(),p.driver==DatabaseKind::Derby?-5:12);
            if(p.driver==DatabaseKind::Derby){const auto grant=db->execute("SELECT COUNT(*) FROM SYS.SYSROUTINEPERMS WHERE ALIASID='"+n.key+"' AND GRANTEE='PUBLIC'",{},c);QVERIFY2(grant.error.isEmpty(),qPrintable(grant.error));QCOMPARE(grant.rows[0][0].toInt(),1);}
            phase="invalid edit and rollback";auto invalid=result.definition.sql;if(p.driver==DatabaseKind::Derby)invalid.replace("RETURNS INTEGER","RETURNS MISSING_OWNED_TYPE");else invalid.replace("P_VALUE+7","missing_owned_identifier");QVERIFY(invalid!=result.definition.sql);
            const auto rejected=applySourceChanges(p,result.definition,n,invalid,false,c);QVERIFY(!rejected.applied);if(p.driver==DatabaseKind::Derby)QVERIFY2(rejected.rolledBack,qPrintable(rejected.error));
            QCOMPARE(readSourceDefinition(*db,p,n,c).sql,result.definition.sql);const auto stale=applySourceChanges(p,before,before.node,changed,false,c);QVERIFY(!stale.applied);
            phase="delete function";auto dropped=changeCatalogObject(p,n,CatalogObjectChange::Drop,c);QVERIFY2(dropped.applied,qPrintable(dropped.error));
            phase="create procedure";n.kind="procedure";n.object=n.name="OWNED_NATIVE_PROCEDURE";n.key.clear();result=applySourceChanges(p,{},n,sourceTemplate(p,n),false,c);QVERIFY2(result.applied,qPrintable(result.error));n=result.definition.node;
            phase="invoke procedure";const auto call=sourceCallSql(p,result.definition);const auto callSource=call.toUtf8().toStdString();const auto callSpans=sql::splitStatements(callSource,scriptDialect(p.driver));QCOMPARE(callSpans.size(),size_t(1));const auto callStatement=sql::statementSource(callSource,callSpans.front(),scriptDialect(p.driver));r=db->execute(QString::fromUtf8(callStatement.data(),callStatement.size()),{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error+"\n"+call));
            phase="edit procedure";changed=result.definition.sql;if(p.driver==DatabaseKind::Derby)changed.replace("java.lang.System.gc","java.lang.Thread.yield");else changed.replace("V_VALUE=P_VALUE","V_VALUE=P_VALUE+7");QVERIFY(changed!=result.definition.sql);
            before=result.definition;result=applySourceChanges(p,before,n,changed,false,c);QVERIFY2(result.applied,qPrintable(result.error));dropped=changeCatalogObject(p,result.definition.node,CatalogObjectChange::Drop,c);QVERIFY2(dropped.applied,qPrintable(dropped.error));
            phase="output parameters";if(p.driver==DatabaseKind::HsqlDb){
                n.object=n.name="OWNED_OUTPUTS";n.key.clear();const auto ddl="CREATE PROCEDURE "+target(p,n.schema,n.object)+"(IN p_value INTEGER,OUT p_result INTEGER) BEGIN ATOMIC SET p_result=p_value; END";
                result=applySourceChanges(p,{},n,ddl,false,c);QVERIFY2(result.applied,qPrintable(result.error));const auto sql=sourceCallSql(p,result.definition);const auto bytes=sql.toUtf8();const auto source=bytes.toStdString();
                for(auto span:sql::splitStatements(source,scriptDialect(p.driver))){const auto text=sql::statementSource(source,span,scriptDialect(p.driver));r=db->execute(QString::fromUtf8(text.data(),text.size()),{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error+"\n"+QString::fromUtf8(text.data(),text.size())));}
                dropped=changeCatalogObject(p,result.definition.node,CatalogObjectChange::Drop,c);QVERIFY2(dropped.applied,qPrintable(dropped.error));
            }
        }catch(const std::exception& e){QFAIL(qPrintable(phase+": "+QString::fromUtf8(e.what())));}
    }
    void disposableOscarDefaultsAndOutputParameters() {
        if(qEnvironmentVariable("QUESAIL_ROUTINE_FIXTURE").isEmpty())QSKIP("No disposable server requested");
        const auto p=disposableProfile();if(p.driver!=DatabaseKind::Oscar)QSKIP("OSCAR fixture only");
        try{
            const auto c=cancellation();auto db=connectDatabase(p);auto n=node();n.database=p.database;n.schema=p.user.toUpper();n.object=n.name="OWNED_NATIVE_DEFAULTS";
            const auto name=target(p,n.schema,n.object);
            auto result=applySourceChanges(p,{},n,"CREATE FUNCTION "+name+"(p_value IN INTEGER DEFAULT 7,p_text IN VARCHAR(20) DEFAULT 'owned') RETURN INTEGER AUTHID CURRENT_USER AS BEGIN RETURN p_value+LENGTH(p_text); END;",false,c);
            QVERIFY2(result.applied,qPrintable(result.error));QVERIFY2(result.refreshError.isEmpty(),qPrintable(result.refreshError));
            const auto before=result.definition;QVERIFY(before.sql.contains("AUTHID CURRENT_USER"));
            auto grant=db->executeDefinition("GRANT EXECUTE ON FUNCTION "+name+"(INTEGER,VARCHAR) TO PUBLIC",{},c);QVERIFY2(grant.error.isEmpty(),qPrintable(grant.error));
            const auto aclSql="SELECT p.proacl FROM sys_proc p JOIN sys_namespace ns ON ns.oid=p.pronamespace WHERE ns.nspname='SYSDBA' AND p.proname='OWNED_NATIVE_DEFAULTS'";
            const auto acl=db->execute(aclSql,{},c);QVERIFY2(acl.error.isEmpty(),qPrintable(acl.error));QVERIFY(!acl.rows[0][0].toString().isEmpty());QVERIFY(before.sql.contains("CAST('owned' AS character varying(20))"));
            auto r=db->execute("SELECT "+name+"() FROM dual",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));QCOMPARE(r.rows[0][0].toInt(),12);
            auto changed=before.sql;changed.replace("RETURN p_value+LENGTH(p_text);","RETURN p_value+LENGTH(p_text)+1;");QVERIFY(changed!=before.sql);
            result=applySourceChanges(p,before,n,changed,false,c);QVERIFY2(result.applied,qPrintable(result.error));QVERIFY2(result.refreshError.isEmpty(),qPrintable(result.refreshError));
            r=db->execute("SELECT "+name+"() FROM dual",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));QCOMPARE(r.rows[0][0].toInt(),13);QCOMPARE(db->execute(aclSql,{},c).rows[0][0].toString(),acl.rows[0][0].toString());
            auto removed=applySourceChanges(p,result.definition,n,{},true,c);QVERIFY2(removed.deleted,qPrintable(removed.error));
            n.object=n.name="OWNED_NATIVE_NULL_DEFAULT";const auto nullName=target(p,n.schema,n.object);
            result=applySourceChanges(p,{},n,"CREATE FUNCTION "+nullName+"(p_value IN INTEGER DEFAULT NULL) RETURN INTEGER AS BEGIN RETURN COALESCE(p_value,7); END;",false,c);
            QVERIFY2(result.applied,qPrintable(result.error));QVERIFY2(result.refreshError.isEmpty(),qPrintable(result.refreshError));QVERIFY(result.definition.sql.contains("DEFAULT NULL"));
            r=db->execute("SELECT "+nullName+"() FROM dual",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));QCOMPARE(r.rows[0][0].toInt(),7);
            auto nullEdit=result.definition.sql;nullEdit.replace("COALESCE(p_value,7)","COALESCE(p_value,8)");
            result=applySourceChanges(p,result.definition,n,nullEdit,false,c);QVERIFY2(result.applied,qPrintable(result.error));QVERIFY2(result.refreshError.isEmpty(),qPrintable(result.refreshError));
            r=db->execute("SELECT "+nullName+"() FROM dual",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));QCOMPARE(r.rows[0][0].toInt(),8);
            removed=applySourceChanges(p,result.definition,n,{},true,c);QVERIFY2(removed.deleted,qPrintable(removed.error));
            n.object=n.name="OWNED_NATIVE_OVERLOAD";const auto overloadName=target(p,n.schema,n.object);
            result=applySourceChanges(p,{},n,"CREATE FUNCTION "+overloadName+"(p_value IN INTEGER) RETURN INTEGER AS BEGIN RETURN p_value+1; END;",false,c);
            QVERIFY2(result.applied,qPrintable(result.error));QVERIFY2(result.refreshError.isEmpty(),qPrintable(result.refreshError));
            auto second=applySourceChanges(p,{},n,"CREATE FUNCTION "+overloadName+"(p_value IN INTEGER,p_other IN INTEGER) RETURN INTEGER AS BEGIN RETURN p_value+p_other+10; END;",false,c);
            QVERIFY2(second.applied,qPrintable(second.error));QVERIFY2(second.refreshError.isEmpty(),qPrintable(second.refreshError));
            auto folder=n;folder.kind="functions";folder.object.clear();const auto listed=loadCatalog(*db,p,folder,c);QVERIFY2(listed.error.isEmpty(),qPrintable(listed.error));int overloadCount=0;
            for(const auto& entry:listed.nodes)if(entry.object==n.object){++overloadCount;QCOMPARE(entry.tableProperties.value("routineOverloads").toInt(),2);}
            QCOMPARE(overloadCount,2);n.key="(INTEGER)";const auto selected=readSourceDefinition(*db,p,n,c);QVERIFY(!selected.sql.contains("P_OTHER"));
            auto overloadEdit=selected.sql;overloadEdit.replace("p_value+1;","p_value+2;");QVERIFY(overloadEdit!=selected.sql);
            result=applySourceChanges(p,selected,selected.node,overloadEdit,false,c);QVERIFY2(result.applied,qPrintable(result.error));QVERIFY2(result.refreshError.isEmpty(),qPrintable(result.refreshError));
            r=db->execute("SELECT "+overloadName+"(5),"+overloadName+"(5,6) FROM dual",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));QCOMPARE(r.rows[0][0].toInt(),7);QCOMPARE(r.rows[0][1].toInt(),21);
            removed=applySourceChanges(p,result.definition,result.definition.node,{},true,c);QVERIFY2(removed.deleted,qPrintable(removed.error));
            n.key="(INTEGER,INTEGER)";const auto remaining=readSourceDefinition(*db,p,n,c);QVERIFY(remaining.sql.contains("P_OTHER"));
            removed=applySourceChanges(p,remaining,remaining.node,{},true,c);QVERIFY2(removed.deleted,qPrintable(removed.error));n.key.clear();
            n.kind="procedure";n.object=n.name="OWNED_NATIVE_OUTPUTS";const auto proc=target(p,n.schema,n.object);
            result=applySourceChanges(p,{},n,"CREATE PROCEDURE "+proc+"(p_input IN INTEGER,p_output OUT INTEGER,p_both IN OUT INTEGER) AUTHID DEFINER AS BEGIN p_output:=p_input; p_both:=p_both+1; END;",false,c);
            QVERIFY2(result.applied,qPrintable(result.error));QVERIFY2(result.refreshError.isEmpty(),qPrintable(result.refreshError));QCOMPARE(result.definition.parameters.size(),3);
            QVERIFY(result.definition.sql.contains(" OUT integer"));QVERIFY(result.definition.sql.contains(" IN OUT integer"));
            auto call=sourceCallSql(p,result.definition).trimmed();if(call.endsWith("\n/"))call.chop(2);
            r=db->executeDefinition(call,{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error+"\n"+call));
            auto edit=result.definition.sql;edit.replace("p_both+1;","p_both+2;");QVERIFY(edit!=result.definition.sql);
            const auto edited=applySourceChanges(p,result.definition,n,edit,false,c);QVERIFY2(edited.applied,qPrintable(edited.error));QVERIFY2(edited.refreshError.isEmpty(),qPrintable(edited.refreshError));
            removed=applySourceChanges(p,edited.definition,n,{},true,c);QVERIFY2(removed.deleted,qPrintable(removed.error));
        }catch(const std::exception& e){QFAIL(e.what());}
    }
    void disposableXuguLargeDefinitionRoundTrip() {
        if(qEnvironmentVariable("QUESAIL_ROUTINE_FIXTURE").isEmpty())QSKIP("No disposable server requested");
        const auto p=disposableProfile();if(p.driver!=DatabaseKind::XuguDb)QSKIP("XuguDB fixture only");
        try{
            const auto c=cancellation();auto n=node();n.database=p.database;n.schema=p.user.toUpper();n.object=n.name="OWNED_LARGE_DEFINITION";
            auto sql=sourceTemplate(p,n);const auto comment="/* "+QString("owned 中文完整源码 ").repeated(4000)+" */\n    ";sql.replace("RETURN p_value;",comment+"RETURN p_value;");
            auto created=applySourceChanges(p,{},n,sql,false,c);QVERIFY2(created.applied,qPrintable(created.error));QVERIFY2(created.refreshError.isEmpty(),qPrintable(created.refreshError));QVERIFY(created.definition.sql.contains(comment));
            auto edited=created.definition.sql;edited.replace("RETURN p_value;","RETURN p_value+7;");const auto saved=applySourceChanges(p,created.definition,created.definition.node,edited,false,c);QVERIFY2(saved.applied,qPrintable(saved.error));QVERIFY2(saved.refreshError.isEmpty(),qPrintable(saved.refreshError));QVERIFY(saved.definition.sql.contains(comment));
            const auto removed=changeCatalogObject(p,saved.definition.node,CatalogObjectChange::Drop,c);QVERIFY2(removed.applied,qPrintable(removed.error));
        }catch(const std::exception& e){QFAIL(e.what());}
    }
    void disposableIvoryCaseModesCannotRetargetDeletion() {
        if(qEnvironmentVariable("QUESAIL_ROUTINE_FIXTURE").isEmpty())QSKIP("No disposable server requested");
        const auto p=disposableProfile();if(p.driver!=DatabaseKind::IvorySql)QSKIP("IvorySQL fixture only");
        try{
            const auto c=cancellation();auto n=node();n.database=p.database;n.schema="owned_routines";n.object=n.name="owned_case_guard";
            auto lower=applySourceChanges(p,{},n,sourceTemplate(p,n),false,c);QVERIFY2(lower.applied,qPrintable(lower.error));
            n.object=n.name="OWNED_CASE_GUARD";auto upper=applySourceChanges(p,{},n,sourceTemplate(p,n),false,c);QVERIFY2(upper.applied,qPrintable(upper.error));QVERIFY(lower.definition.node.key!=upper.definition.node.key);
            auto changed=p;changed.advanced.initialSql="SET ivorysql.enable_case_switch=off";
            const auto refused=applySourceChanges(changed,lower.definition,lower.definition.node,{},true,c);QVERIFY(!refused.applied);QVERIFY(refused.error.contains("其他会话"));
            const auto dropped=changeCatalogObject(changed,lower.definition.node,CatalogObjectChange::Drop,c);QVERIFY2(dropped.applied,qPrintable(dropped.error));
            auto db=connectDatabase(changed);const auto remaining=readSourceDefinition(*db,changed,upper.definition.node,c);QVERIFY(remaining.exists);QVERIFY(!remaining.creationContext["ivoryCaseSwitch"].toBool());
            const auto removed=applySourceChanges(changed,remaining,remaining.node,{},true,c);QVERIFY2(removed.deleted,qPrintable(removed.error));
        }catch(const std::exception& e){QFAIL(e.what());}
    }
    void disposableDatabendRoutinesPreserveGrantsTagsAndOverloads() {
        if(qEnvironmentVariable("QUESAIL_ROUTINE_FIXTURE").isEmpty())QSKIP("No disposable server requested");
        const auto p=disposableProfile();if(p.driver!=DatabaseKind::Databend)QSKIP("Databend fixture only");
        try{
            const auto c=cancellation();auto db=connectDatabase(p);auto n=node("procedure");n.database=p.database;n.schema.clear();n.object=n.name="owned_access_proc";
            auto created=applySourceChanges(p,{},n,sourceTemplate(p,n),false,c);QVERIFY2(created.applied,qPrintable(created.error));auto first=created.definition;
            auto overload=sourceTemplate(p,n);overload.replace("Int32","Int64");auto second=applySourceChanges(p,{},n,overload,false,c);QVERIFY2(second.applied,qPrintable(second.error));QVERIFY(first.node.key!=second.definition.node.key);
            auto r=db->execute("CREATE ROLE owned_proc_reader",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));
            r=db->execute("GRANT ACCESS PROCEDURE ON PROCEDURE owned_access_proc(Int32) TO ROLE owned_proc_reader",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));
            r=db->execute("CREATE TAG owned_proc_tag",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));
            r=db->execute("ALTER PROCEDURE owned_access_proc(Int32) SET TAG owned_proc_tag='owned value'",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));
            r=db->execute("CREATE ROLE owned_proc_owner",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));
            r=db->execute("GRANT OWNERSHIP ON PROCEDURE owned_access_proc(Int32) TO ROLE owned_proc_owner",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));
            auto edited=first.sql;edited.replace("RETURN p_value;","RETURN p_value+7;");QVERIFY(edited!=first.sql);
            const auto saved=applySourceChanges(p,first,first.node,edited,false,c);QVERIFY2(saved.applied,qPrintable(saved.error+"\n"+saved.warning));QVERIFY(first.node.key!=saved.definition.node.key);
            r=db->execute("CALL PROCEDURE owned_access_proc(CAST(5 AS Int32))",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));QCOMPARE(r.rows[0][0].toInt(),12);
            r=db->execute("CALL PROCEDURE owned_access_proc(CAST(5 AS Int64))",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));QCOMPARE(r.rows[0][0].toInt(),5);
            r=db->execute("SHOW GRANTS ON PROCEDURE owned_access_proc(Int32)",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));QVERIFY(std::any_of(r.rows.begin(),r.rows.end(),[](const auto& row){return row[0].toString()=="ACCESS PROCEDURE" && row[4].toString()=="owned_proc_reader";}));
            QVERIFY(std::any_of(r.rows.begin(),r.rows.end(),[](const auto& row){return row[0].toString()=="OWNERSHIP" && row[4].toString()=="owned_proc_owner";}));
            r=db->execute("SELECT tag_value FROM TAG_REFERENCES('owned_access_proc(Int32)','PROCEDURE') WHERE tag_name='owned_proc_tag'",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));QCOMPARE(r.rows.size(),1);QCOMPARE(r.rows[0][0].toString(),QString("owned value"));
            auto invalid=saved.definition.sql;invalid.replace("LANGUAGE SQL","LANGUAGE missing_owned_language");const auto failed=applySourceChanges(p,saved.definition,saved.definition.node,invalid,false,c);QVERIFY(!failed.applied);QVERIFY2(failed.restored,qPrintable(failed.error+"\n"+failed.warning));
            const auto current=readSourceDefinition(*db,p,saved.definition.node,c);QCOMPARE(current.sql,saved.definition.sql);
            const auto stale=changeCatalogObject(p,first.node,CatalogObjectChange::Drop,c);QVERIFY(!stale.applied);
            for(const auto& d:{current,second.definition}){const auto removed=changeCatalogObject(p,d.node,CatalogObjectChange::Drop,c);QVERIFY2(removed.applied,qPrintable(removed.error));}
            n.object=n.name="owned_alias_proc";const auto alias=applySourceChanges(p,{},n,"CREATE PROCEDURE owned_alias_proc(p_text VARCHAR(20)) RETURNS STRING LANGUAGE SQL AS $$ BEGIN RETURN p_text; END; $$",false,c);QVERIFY2(alias.applied,qPrintable(alias.error));QCOMPARE(alias.definition.node.tableProperties["databendSignature"].toString(),QString("(String)"));
            const auto aliasRemoved=changeCatalogObject(p,alias.definition.node,CatalogObjectChange::Drop,c);QVERIFY2(aliasRemoved.applied,qPrintable(aliasRemoved.error));
            n.kind="function";n.object=n.name="`owned;quoted_fn`";const auto quoted=applySourceChanges(p,{},n,sourceTemplate(p,n),false,c);QVERIFY2(quoted.applied,qPrintable(quoted.error));QCOMPARE(quoted.definition.node.object,n.object);
            auto call=sourceCallSql(p,quoted.definition);call.replace("NULL","5");r=db->execute(call,{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));QCOMPARE(r.rows[0][0].toInt(),5);
            const auto removed=changeCatalogObject(p,quoted.definition.node,CatalogObjectChange::Drop,c);QVERIFY2(removed.applied,qPrintable(removed.error));
        }catch(const std::exception& e){QFAIL(e.what());}
    }
    void disposableInformixRoutineFailures() {
        if(qEnvironmentVariable("QUESAIL_ROUTINE_FIXTURE").isEmpty())QSKIP("No disposable server requested");
        const auto p=disposableProfile();if(p.driver!=DatabaseKind::GBase8s && p.driver!=DatabaseKind::Informix)QSKIP("SPL fixture only");
        try{
            const auto c=cancellation();auto db=connectDatabase(p);auto n=node();n.schema=p.user;n.database=p.database;n.object=n.name="owned_routine_recovery";
            auto original=sourceTemplate(p,n);const auto unicodeComment="-- owned "+QString("中文例程分片验证").repeated(40)+"\n    ";original.replace("RETURN p_value;",unicodeComment+"RETURN p_value;");
            auto result=applySourceChanges(p,{},n,original,false,c);QVERIFY2(result.applied,qPrintable(result.error));auto before=result.definition;n=before.node;QVERIFY(before.sql.contains(unicodeComment));
            const auto grant=db->execute("GRANT EXECUTE ON FUNCTION "+target(p,n.schema,n.object)+"(INTEGER) TO PUBLIC WITH GRANT OPTION",{},c);QVERIFY2(grant.error.isEmpty(),qPrintable(grant.error));
            auto invalid=before.sql;invalid.replace("RETURN p_value;","RETURN p_value+;");QVERIFY(invalid!=before.sql);
            const auto failed=applySourceChanges(p,before,n,invalid,false,c);QVERIFY(!failed.applied);QVERIFY2(failed.rolledBack || failed.restored,qPrintable(failed.error+"\n"+failed.warning));
            auto current=n;current.key.clear();current.tableProperties["routineIdentitySignature"]="(INTEGER)";const auto restored=readSourceDefinition(*db,p,current,c);auto restoredSql=restored.sql;restoredSql.replace("CREATE OR REPLACE","CREATE");QCOMPARE(restoredSql,before.sql);
            const auto permissions=db->execute("SELECT procauth FROM sysprocauth WHERE procid="+restored.node.key+" AND grantee='public'",{},c);QVERIFY2(permissions.error.isEmpty(),qPrintable(permissions.error));QCOMPARE(permissions.rows.size(),1);QCOMPARE(permissions.rows[0][0].toString().trimmed(),QString("E"));
            const auto called=db->execute("SELECT "+target(p,n.schema,n.object)+"(5) FROM systables WHERE tabid=1",{},c);QVERIFY2(called.error.isEmpty(),qPrintable(called.error));QCOMPARE(called.rows[0][0].toInt(),5);
            const auto deleted=changeCatalogObject(p,restored.node,CatalogObjectChange::Drop,c);QVERIFY2(deleted.applied,qPrintable(deleted.error));
        }catch(const std::exception& e){QFAIL(e.what());}
    }
    void disposableServerRoutineLifecycle() {
        if(qEnvironmentVariable("QUESAIL_ROUTINE_FIXTURE").isEmpty())QSKIP("No disposable server requested");
        try {
            const auto p=disposableProfile();const auto k=routineSqlKind(p.driver);const auto c=cancellation();
            auto db=connectDatabase(p);const auto schema=namespaceFor(p);
            qInfo().noquote()<<databaseKindName(p.driver)<<"disposable fixture:"<<db->serverVersion();
            if(schema=="owned_routines") {
                const auto r=db->execute("CREATE SCHEMA "+(k==DatabaseKind::Trino?quoteIdentifier(p.database,k)+".":QString{})+quoteIdentifier(p.driver==DatabaseKind::IvorySql?ivorySqlIdentifierCase(schema):schema,k),{},c);
                QVERIFY2(r.error.isEmpty(),qPrintable(r.error));
            }
            CatalogNode scope;scope.kind=(p.driver==DatabaseKind::ClickHouse || p.driver==DatabaseKind::Databend)?"connection":schema.isEmpty()?"database":"schema";
            scope.database=p.database;scope.schema=schema;scope.name=schema.isEmpty()?p.database:schema;
            const auto directories=loadCatalog(*db,p,scope,c);QVERIFY2(directories.error.isEmpty(),qPrintable(directories.error));
            for(const auto& kind:QStringList{"function","procedure","trigger"})if(supportsSourceDesign(p.driver,kind))
                QVERIFY2(std::any_of(directories.nodes.cbegin(),directories.nodes.cend(),[&](const auto& entry){return entry.kind==kind+"s";}),qPrintable(databaseKindName(p.driver)+" has no "+kind+" directory"));
            for(const auto kind:{QString("function"),QString("procedure")}) {
                if(!supportsSourceDesign(p.driver,kind))continue;
                auto n=node(kind);n.schema=schema;n.database=p.database;n.name=n.object=ownedName(p,"routine_"+kind);
                auto result=applySourceChanges(p,{},n,sourceTemplate(p,n),false,c);
                QVERIFY2(result.applied,qPrintable(databaseKindName(p.driver)+" "+kind+" create: "+result.error));
                QVERIFY2(result.refreshError.isEmpty(),qPrintable(result.refreshError));n=result.definition.node;
                const auto before=result.definition;
                const bool grantFixture=isMySqlFamily(k) && p.driver!=DatabaseKind::Dolt && kind=="function";
                if(grantFixture) {
                    auto grant=db->execute("CREATE USER 'quesail_owned_reader'@'%' IDENTIFIED BY '"+p.password+"'",{},c);QVERIFY2(grant.error.isEmpty(),qPrintable(grant.error));
                    grant=db->execute("GRANT EXECUTE ON FUNCTION "+target(p,schema,n.object)+" TO 'quesail_owned_reader'@'%' WITH GRANT OPTION",{},c);QVERIFY2(grant.error.isEmpty(),qPrintable(grant.error));
                }
                QVERIFY(!before.sql.isEmpty());QVERIFY(!before.parameters.isEmpty());
                auto folder=n;folder.kind=kind=="function"?"functions":"procedures";folder.object.clear();folder.key.clear();
                const auto list=loadCatalog(*db,p,folder,c);
                QVERIFY2(list.error.isEmpty(),qPrintable(list.error));
                const auto found=std::find_if(list.nodes.cbegin(),list.nodes.cend(),[&](const auto& entry){return entry.object==n.object && entry.key==n.key;});
                QVERIFY2(found!=list.nodes.cend(),"Created routine is missing from its object directory");
                auto changed=before.sql;
                if(kind=="function"){changed.replace("RETURN p_value;","RETURN p_value+7;");changed.replace("QUIT pvalue","QUIT pvalue+7");changed.replace("RETURN @p_value;","RETURN @p_value+7;");if(k==DatabaseKind::Trino || k==DatabaseKind::Db2){changed=before.sql;changed.replace("RETURN p_value", "RETURN p_value+7");}if(k==DatabaseKind::ClickHouse || k==DatabaseKind::Databend)changed.replace("-> p_value", "-> p_value+7");}
                else {if(k==DatabaseKind::Databend)changed.replace("RETURN p_value;","RETURN p_value+7;");changed.replace("value: %","edited value: %");changed.replace("SELECT p_value AS result", "SELECT p_value+7 AS result");changed.replace("SELECT @p_value AS result", "SELECT @p_value+7 AS result");changed.replace("NULL;", "NULL; NULL;");changed.replace("result_value=p_value;","result_value=p_value+7;");changed.replace("SET v_value=p_value;","SET v_value=p_value+7;");changed.replace("LET v_value=p_value;","LET v_value=p_value+7;");}
                if(k==DatabaseKind::Spanner)changed.replace(QRegularExpression("(AS\\s*\\(\\s*)p_value(\\s*\\))",QRegularExpression::CaseInsensitiveOption),"\\1p_value+7\\2");
                if(p.driver==DatabaseKind::YugabyteDb && kind=="function")changed.replace(QRegularExpression("p_value\\s+integer\\b",QRegularExpression::CaseInsensitiveOption),"p_value integer DEFAULT (8 + 0)");
                if(changed==before.sql)changed+=k==DatabaseKind::Iris?"\n    // owned edit":"\n-- owned edit";
                result=applySourceChanges(p,before,n,changed,false,c);
                QVERIFY2(result.applied,qPrintable(kind+" edit: "+result.error+"\n"+changed));
                QVERIFY2(result.refreshError.isEmpty(),qPrintable(result.refreshError));
                n=result.definition.node;
                if(kind=="function") {
                    auto sql="SELECT "+target(p,schema,n.object)+"(5)";
                    if(usesOracleSql(k) || k==DatabaseKind::Oscar || k==DatabaseKind::XuguDb)sql+=" FROM dual";
                    else if(k==DatabaseKind::GBase8s || k==DatabaseKind::Informix)sql+=" FROM systables WHERE tabid=1";
                    else if(k==DatabaseKind::Firebird)sql+=" FROM RDB$DATABASE";
                    else if(k==DatabaseKind::Db2)sql="VALUES "+target(p,schema,n.object)+"(5)";
                    auto r=db->execute(sql,{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));
                    QCOMPARE(r.rows.value(0).value(0).toInt(),12);
                    if(p.driver==DatabaseKind::YugabyteDb) {
                        const auto withDefault=db->execute("SELECT "+target(p,schema,n.object)+"()",{},c);
                        QVERIFY2(withDefault.error.isEmpty(),qPrintable(withDefault.error));QCOMPARE(withDefault.rows[0][0].toInt(),15);
                    }
                }
                const auto details=readCatalogObjectDetails(*db,p,n,c);
                QVERIFY2(!details.sql.isEmpty(),qPrintable(details.error+"\n"+details.warning));
                if(supportsObjectCompile(p.driver,kind)) {
                    const auto compiled=changeCatalogObject(p,n,CatalogObjectChange::Compile,c);
                    QVERIFY2(compiled.applied && compiled.error.isEmpty(),qPrintable(compiled.error+"\n"+compiled.diagnostics));
                }
                if(kind=="function" && (p.driver==DatabaseKind::Oracle || p.driver==DatabaseKind::Dameng || p.driver==DatabaseKind::Oscar || p.driver==DatabaseKind::XuguDb)) {
                    auto invalidNode=n;invalidNode.object=invalidNode.name=ownedName(p,"owned_invalid_function");invalidNode.key.clear();
                    auto invalidSql=sourceTemplate(p,invalidNode);invalidSql.replace("RETURN p_value;","RETURN missing_owned_identifier;");
                    const auto bad=applySourceChanges(p,{},invalidNode,invalidSql,false,c);
                    const auto after=loadCatalog(*db,p,folder,c);QVERIFY2(after.error.isEmpty(),qPrintable(after.error));
                    const auto invalidObject=std::find_if(after.nodes.cbegin(),after.nodes.cend(),[&](const auto& entry){return entry.object==invalidNode.object;});
                    if(invalidObject!=after.nodes.cend()) {
                        QVERIFY2(bad.applied? !bad.warning.isEmpty():bad.partial,qPrintable("Invalid stored definition needs a warning or reload notice: "+bad.error));
                        const auto compiled=changeCatalogObject(p,*invalidObject,CatalogObjectChange::Compile,c);
                        QVERIFY2(!compiled.error.isEmpty(),"Invalid function compilation must report an error");
                        const auto dropped=changeCatalogObject(p,*invalidObject,CatalogObjectChange::Drop,c);
                        QVERIFY2(dropped.applied,qPrintable(dropped.error));
                    } else QVERIFY2(!bad.error.isEmpty(),"Rejected compilation must report a server error");
                }
                if(grantFixture) {
                    auto reader=p;reader.user=p.driver==DatabaseKind::OceanBase?"quesail_owned_reader@test":"quesail_owned_reader";auto granted=connectDatabase(reader);
                    auto check=granted->execute("SELECT "+target(p,schema,n.object)+"(5)",{},c);QVERIFY2(check.error.isEmpty(),qPrintable(check.error));QCOMPARE(check.rows[0][0].toInt(),12);
                    const auto edited=result.definition;auto invalid=edited.sql;invalid.replace(QRegularExpression("RETURN\\s+[^;]+;",QRegularExpression::CaseInsensitiveOption),"RETURN ;");QVERIFY(invalid!=edited.sql);
                    const auto failed=applySourceChanges(p,edited,n,invalid,false,c);
                    QVERIFY(!failed.applied);QVERIFY2(failed.restored,qPrintable(failed.error+"\n"+failed.warning));
                    check=granted->execute("SELECT "+target(p,schema,n.object)+"(5)",{},c);QVERIFY2(check.error.isEmpty(),qPrintable(check.error));QCOMPARE(check.rows[0][0].toInt(),12);
                    const auto privileges=db->execute("SELECT Proc_priv FROM mysql.procs_priv WHERE User='quesail_owned_reader' AND Db='"+p.database+"' AND Routine_name='"+n.object+"'",{},c);
                    QVERIFY2(privileges.error.isEmpty(),qPrintable(privileges.error));QVERIFY(privileges.rows[0][0].toString().contains("Grant",Qt::CaseInsensitive));
                }
                if(kind=="function" && (usesNativePostgres(k) || k==DatabaseKind::Db2)) {
                    const auto edited=result.definition;auto signatureChange=edited.sql;
                    signatureChange.replace(QRegularExpression("(\"?p_value\"?\\s+(?:IN\\s+)?)(?:\"?[A-Za-z_]+\"?\\.)?\"?(?:integer|int4|int8|int|bigint)\\b\"?",QRegularExpression::CaseInsensitiveOption),"\\1numeric");
                    QVERIFY2(signatureChange!=edited.sql,qPrintable(edited.sql.left(512)));const auto rejected=applySourceChanges(p,edited,n,signatureChange,false,c);
                    QVERIFY(!rejected.applied);QVERIFY2(p.driver==DatabaseKind::YugabyteDb ? (!rejected.partial && rejected.error.contains("定义未提交")) : rejected.rolledBack,qPrintable(rejected.error));
                    const auto unchanged=loadCatalog(*db,p,folder,c);QVERIFY2(unchanged.error.isEmpty(),qPrintable(unchanged.error));
                    QCOMPARE(std::count_if(unchanged.nodes.cbegin(),unchanged.nodes.cend(),[&](const auto& entry){return entry.object==n.object;}),1);
                    const auto unchangedDefinition=readSourceDefinition(*db,p,n,c);
                    QCOMPARE(routineInputTypeSignature(unchangedDefinition.parameters),routineInputTypeSignature(edited.parameters));
                }
                const auto stale=applySourceChanges(p,before,n,changed,false,c);
                QVERIFY(!stale.applied);QVERIFY2(stale.error.contains("其他会话") || ((k==DatabaseKind::GBase8s || k==DatabaseKind::Informix || k==DatabaseKind::Databend) && stale.error.contains("ID")),qPrintable(stale.error));
                if(k==DatabaseKind::Firebird)db.reset();
                const auto removed=changeCatalogObject(p,n,CatalogObjectChange::Drop,c);
                if(!db)db=connectDatabase(p);
                QVERIFY2(removed.applied,qPrintable(removed.error));
                const auto after=loadCatalog(*db,p,folder,c);
                QVERIFY(std::none_of(after.nodes.cbegin(),after.nodes.cend(),[&](const auto& entry){return entry.object==n.object && entry.key==n.key;}));
            }
        }catch(const std::exception& e){QFAIL(e.what());}
    }
    void disposableFirebirdServicePreservesTransactionsAndReleasesIdleAttachments() {
        if(qEnvironmentVariable("QUESAIL_ROUTINE_FIXTURE").isEmpty())QSKIP("No disposable server requested");
        auto p=disposableProfile();if(p.driver!=DatabaseKind::Firebird)QSKIP("Firebird attachment behavior only");
        p.id="owned-firebird-service";
        auto n=node();n.schema.clear();n.database=p.database;n.name=n.object="OWNED_SERVICE_FUNCTION";
        auto created=applySourceChanges(p,{},n,sourceTemplate(p,n),false,cancellation());
        QVERIFY2(created.applied && created.refreshError.isEmpty(),qPrintable(created.error+created.refreshError));
        QueryService service;QSignalSpy queries(&service,&QueryService::completed),saves(&service,&QueryService::sourceDesignCompleted);
        const auto query="SELECT OWNED_SERVICE_FUNCTION(5) FROM RDB$DATABASE";
        QVERIFY(service.run(p,query));QTRY_COMPARE_WITH_TIMEOUT(queries.count(),1,10000);
        QVERIFY2(queries[0][0].value<QueryOutcome>().result.error.isEmpty(),qPrintable(queries[0][0].value<QueryOutcome>().result.error));
        auto changed=created.definition.sql;changed.replace("RETURN p_value;","RETURN p_value+7;");
        QVERIFY(service.saveSource(p,created.definition,n,changed,false,"idle-save"));QTRY_COMPARE_WITH_TIMEOUT(saves.count(),1,10000);
        auto saved=saves[0][1].value<SourceDesignResult>();QVERIFY2(saved.applied,qPrintable(saved.error));
        QueryExecutionOptions manual;manual.sessionId="manual";manual.autoCommit=false;
        QVERIFY(service.run(p,query,{},manual));QTRY_COMPARE_WITH_TIMEOUT(queries.count(),2,10000);
        const auto active=queries[1][0].value<QueryOutcome>();QCOMPARE(active.transactionState,TransactionState::Active);
        QCOMPARE(active.result.rows[0][0].toInt(),12);
        changed=saved.definition.sql;changed.replace("p_value+7","p_value+8");
        QVERIFY(service.saveSource(p,saved.definition,n,changed,false,"active-save"));QTRY_COMPARE_WITH_TIMEOUT(saves.count(),2,10000);
        const auto refused=saves[1][1].value<SourceDesignResult>();QVERIFY(!refused.applied);QVERIFY2(refused.error.contains("事务"),qPrintable(refused.error));
        manual.transaction=TransactionAction::Rollback;
        QVERIFY(service.run(p,{}, {},manual));QTRY_COMPARE_WITH_TIMEOUT(queries.count(),3,10000);
        QVERIFY2(queries[2][0].value<QueryOutcome>().result.error.isEmpty(),qPrintable(queries[2][0].value<QueryOutcome>().result.error));
        QVERIFY(service.saveSource(p,saved.definition,n,changed,false,"after-rollback"));QTRY_COMPARE_WITH_TIMEOUT(saves.count(),3,10000);
        saved=saves[2][1].value<SourceDesignResult>();QVERIFY2(saved.applied,qPrintable(saved.error));
        QVERIFY(service.run(p,query));QTRY_COMPARE_WITH_TIMEOUT(queries.count(),4,10000);
        QCOMPARE(queries[3][0].value<QueryOutcome>().result.rows[0][0].toInt(),13);
        // A context variable must survive a refused edit, including when another
        // idle tab would otherwise have been released earlier in preparation.
        QVERIFY(service.run(p,"SELECT RDB$SET_CONTEXT('USER_SESSION','OWNED_CONTEXT','kept') FROM RDB$DATABASE"));QTRY_COMPARE_WITH_TIMEOUT(queries.count(),5,10000);
        QVERIFY(service.saveSource(p,saved.definition,n,changed+"\n-- refused context edit",false,"context-save"));QTRY_COMPARE_WITH_TIMEOUT(saves.count(),4,10000);
        QVERIFY2(saves[3][1].value<SourceDesignResult>().error.contains("上下文"),qPrintable(saves[3][1].value<SourceDesignResult>().error));
        QVERIFY(service.run(p,"SELECT RDB$GET_CONTEXT('USER_SESSION','OWNED_CONTEXT') FROM RDB$DATABASE"));QTRY_COMPARE_WITH_TIMEOUT(queries.count(),6,10000);
        QCOMPARE(queries[5][0].value<QueryOutcome>().result.rows[0][0].toString(),QString("kept"));
        QVERIFY(service.run(p,"SELECT RDB$SET_CONTEXT('USER_SESSION','OWNED_CONTEXT',NULL) FROM RDB$DATABASE"));QTRY_COMPARE_WITH_TIMEOUT(queries.count(),7,10000);
        // PRESERVE ROWS data belongs to the attachment, even with no transaction.
        {auto setup=connectDatabase(p);const auto r=setup->execute("CREATE GLOBAL TEMPORARY TABLE OWNED_SESSION_ROWS(n INTEGER) ON COMMIT PRESERVE ROWS",{},cancellation());QVERIFY2(r.error.isEmpty(),qPrintable(r.error));}
        QVERIFY(service.run(p,"INSERT INTO OWNED_SESSION_ROWS VALUES(42)"));QTRY_COMPARE_WITH_TIMEOUT(queries.count(),8,10000);
        QVERIFY2(queries[7][0].value<QueryOutcome>().result.error.isEmpty(),qPrintable(queries[7][0].value<QueryOutcome>().result.error));
        QVERIFY(service.saveSource(p,saved.definition,n,changed+"\n-- refused temporary-data edit",false,"temporary-save"));QTRY_COMPARE_WITH_TIMEOUT(saves.count(),5,10000);
        QVERIFY2(saves[4][1].value<SourceDesignResult>().error.contains("临时表"),qPrintable(saves[4][1].value<SourceDesignResult>().error));
        QVERIFY(service.run(p,"SELECT n FROM OWNED_SESSION_ROWS"));QTRY_COMPARE_WITH_TIMEOUT(queries.count(),9,10000);
        QCOMPARE(queries[8][0].value<QueryOutcome>().result.rows[0][0].toInt(),42);
        service.disconnectProfile(p.id);QTRY_VERIFY_WITH_TIMEOUT(!service.isConnected(p.id),10000);
        QSignalSpy drops(&service,&QueryService::objectChangeCompleted);
        QVERIFY(service.changeObject(p,n,CatalogObjectChange::Drop,"owned-drop"));QTRY_COMPARE_WITH_TIMEOUT(drops.count(),1,10000);
        const auto dropped=drops[0][1].value<CatalogObjectChangeResult>();QVERIFY2(dropped.applied,qPrintable(dropped.error));
    }
    void disposableIrisEditsPreserveAttributesGrantsAndQueryMembers() {
        if(qEnvironmentVariable("QUESAIL_ROUTINE_FIXTURE").isEmpty())QSKIP("No disposable server requested");
        const auto p=disposableProfile();if(p.driver!=DatabaseKind::Iris)QSKIP("IRIS class source behavior only");
        try {
            const auto c=cancellation();auto db=connectDatabase(p);auto n=node();n.schema="SQLUser";n.database=p.database;n.name=n.object="OwnedGuardFunction";
            auto sql=sourceTemplate(p,n);sql.replace("pvalue INTEGER)","pvalue INTEGER DEFAULT 3)");sql.replace("LANGUAGE OBJECTSCRIPT","FINAL\nLANGUAGE OBJECTSCRIPT");
            auto saved=applySourceChanges(p,{},n,sql,false,c);QVERIFY2(saved.applied && saved.refreshError.isEmpty(),qPrintable(saved.error+saved.refreshError));
            n=saved.definition.node;const auto className=saved.definition.creationContext["className"].toString();
            const auto metadataSql="SELECT FormalSpec,ReturnType,ReturnTypeParams,\"Final\",SqlName,SqlProc FROM %Dictionary.MethodDefinition WHERE parent='"+className+"'";
            const auto attributes=db->execute(metadataSql,{},c);QVERIFY2(attributes.error.isEmpty(),qPrintable(attributes.error));QCOMPARE(attributes.rows.size(),1);
            auto r=db->execute("CREATE USER quesail_owned_reader IDENTIFIED BY '"+p.password+"'",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));
            r=db->execute("GRANT EXECUTE ON SQLUser.OwnedGuardFunction TO quesail_owned_reader",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));
            auto readerProfile=p;readerProfile.user="quesail_owned_reader";auto reader=connectDatabase(readerProfile);
            auto body=saved.definition.sql;body.replace("QUIT pvalue","QUIT pvalue+7");
            saved=applySourceChanges(p,saved.definition,n,body,false,c);QVERIFY2(saved.applied,qPrintable(saved.error));
            QCOMPARE(db->execute(metadataSql,{},c).rows,attributes.rows);
            r=reader->execute("SELECT SQLUser.OwnedGuardFunction()",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));QCOMPARE(r.rows[0][0].toInt(),10);
            const auto failed=applySourceChanges(p,saved.definition,n,"\n    invalid_owned_command (\n",false,c);
            QVERIFY(!failed.applied);QVERIFY2(failed.restored,qPrintable(failed.error+failed.warning));QVERIFY(!failed.partial);
            QCOMPARE(readSourceDefinition(*db,p,n,c).sql,saved.definition.sql);QCOMPARE(db->execute(metadataSql,{},c).rows,attributes.rows);
            r=reader->execute("SELECT SQLUser.OwnedGuardFunction()",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));QCOMPARE(r.rows[0][0].toInt(),10);
            auto query=node("procedure");query.schema="SQLUser";query.database=p.database;query.name=query.object="OwnedQuery";
            r=db->executeDefinition("CREATE PROCEDURE SQLUser.OwnedQuery(pvalue INTEGER) LANGUAGE SQL BEGIN SELECT :pvalue; END",{},c);
            QVERIFY2(r.error.isEmpty(),qPrintable(r.error));const auto definition=readSourceDefinition(*db,p,query,c);
            QCOMPARE(definition.creationContext["sourceFormat"].toString(),QString("iris-query"));QVERIFY(!definition.creationContext["readOnlyDefinition"].toBool());
            const auto edited=applySourceChanges(p,definition,definition.node,"SELECT :pvalue+7",false,c);QVERIFY2(edited.applied,qPrintable(edited.error));
            r=db->execute("CALL SQLUser.OwnedQuery(5)",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));QCOMPARE(r.rows[0][0].toInt(),12);
            const auto rejected=applySourceChanges(p,edited.definition,edited.definition.node,"SELECT missing_owned_column FROM missing_owned_table",false,c);
            QVERIFY(!rejected.applied);QVERIFY2(rejected.restored,qPrintable(rejected.error+rejected.warning));
            r=db->execute("CALL SQLUser.OwnedQuery(5)",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));QCOMPARE(r.rows[0][0].toInt(),12);
            QVERIFY(changeCatalogObject(p,n,CatalogObjectChange::Drop,c).applied);QVERIFY(changeCatalogObject(p,edited.definition.node,CatalogObjectChange::Drop,c).applied);
        }catch(const std::exception& e){QFAIL(e.what());}
    }
    void disposableServerTriggerLifecycle() {
        if(qEnvironmentVariable("QUESAIL_ROUTINE_FIXTURE").isEmpty())QSKIP("No disposable server requested");
        try {
            const auto p=disposableProfile();const auto k=routineSqlKind(p.driver);const auto c=cancellation();
            if(!supportsSourceDesign(p.driver,"trigger"))QSKIP("This engine has no supported DML triggers");
            auto db=connectDatabase(p);const auto schema=namespaceFor(p);
            const auto table=ownedName(p,"trigger_target"),log=ownedName(p,"trigger_log");
            const auto qualifiedTable=target(p,schema,table),qualifiedLog=target(p,schema,log);
            auto r=db->execute("CREATE TABLE "+qualifiedTable+"(n INTEGER)",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));
            r=db->execute("CREATE TABLE "+qualifiedLog+"(n INTEGER)",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));
            auto n=node("trigger");n.schema=schema;n.database=p.database;n.key=table;n.name=n.object=ownedName(p,"owned_trigger");
            auto sql=sourceTemplate(p,n);
            if(p.driver==DatabaseKind::Oscar)sql.replace("FOR EACH ROW","REFERENCING NEW AS NEW OLD AS OLD\nFOR EACH ROW");
            if(usesPostgresTriggers(p.driver))sql.replace("RETURN NEW;","INSERT INTO "+qualifiedLog+" VALUES("+(p.driver==DatabaseKind::CockroachDb?QString("(NEW).n"):QString("NEW.n"))+"); RETURN NEW;");
            else if(k==DatabaseKind::MySQL || isMySqlFamily(k))sql.replace("SET @quesail_trigger_seen = 1;","INSERT INTO "+qualifiedLog+" VALUES(NEW.n);");
            else if(usesOracleTriggers(p.driver))sql.replace("NULL;","INSERT INTO "+qualifiedLog+" VALUES("+QString(":NEW.n")+");");
            else if(k==DatabaseKind::SQLServer)sql.replace("-- 使用 inserted / deleted 逻辑表处理所有受影响的行","INSERT INTO "+qualifiedLog+" SELECT n FROM inserted;");
            else if(k==DatabaseKind::Db2)sql.replace("SET v_value = v_value;","INSERT INTO "+qualifiedLog+" VALUES(new_row.n);");
            else if(k==DatabaseKind::Firebird)sql.replace("-- 在这里编写 NEW / OLD 触发逻辑","INSERT INTO "+qualifiedLog+" VALUES(NEW.n);");
            else if(k==DatabaseKind::Iris)sql.replace("QUIT","&sql(INSERT INTO "+qualifiedLog+" VALUES(:{n}))");
            auto saved=applySourceChanges(p,{},n,sql,false,c);
            QVERIFY2(saved.applied,qPrintable(saved.error));QVERIFY2(saved.refreshError.isEmpty(),qPrintable(saved.refreshError));
            n=saved.definition.node;
            r=db->execute("INSERT INTO "+qualifiedTable+" VALUES(5)",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));
            QCOMPARE(db->execute("SELECT n FROM "+qualifiedLog,{},c).rows.value(0).value(0).toInt(),5);
            if(supportsTriggerState(p.driver)) {
                if(k==DatabaseKind::Firebird)db.reset();
                const auto disabled=changeCatalogObject(p,n,CatalogObjectChange::DisableTrigger,c);
                if(!db)db=connectDatabase(p);
                QVERIFY2(disabled.applied,qPrintable(disabled.error));
                const auto before=readSourceDefinition(*db,p,n,c);QVERIFY(!before.creationContext["enabled"].toBool());
                if(k==DatabaseKind::Firebird)db.reset();
                saved=applySourceChanges(p,before,n,before.sql+(k==DatabaseKind::Iris?"\n    // owned trigger edit":"\n-- owned trigger edit"),false,c);
                if(!db)db=connectDatabase(p);
                QVERIFY2(saved.applied,qPrintable(saved.error+"\n"+before.sql));QVERIFY(!saved.definition.creationContext["enabled"].toBool());
                r=db->execute("INSERT INTO "+qualifiedTable+" VALUES(6)",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));
                QCOMPARE(db->execute("SELECT COUNT(*) FROM "+qualifiedLog,{},c).rows.value(0).value(0).toInt(),1);
                if(k==DatabaseKind::Firebird)db.reset();
                const auto enabled=changeCatalogObject(p,n,CatalogObjectChange::EnableTrigger,c);
                if(!db)db=connectDatabase(p);
                QVERIFY2(enabled.applied,qPrintable(enabled.error));

            }
            if(!supportsTriggerState(p.driver)) {
                const auto before=readSourceDefinition(*db,p,n,c);
                saved=applySourceChanges(p,before,n,before.sql+(k==DatabaseKind::Iris?"\n    // owned trigger edit":"\n-- owned trigger edit"),false,c);
                QVERIFY2(saved.applied,qPrintable(saved.error));QVERIFY2(saved.refreshError.isEmpty(),qPrintable(saved.refreshError));
                r=db->execute("INSERT INTO "+qualifiedTable+" VALUES(6)",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));
                QCOMPARE(db->execute("SELECT COUNT(*) FROM "+qualifiedLog,{},c).rows.value(0).value(0).toInt(),2);
            }
            if(p.driver==DatabaseKind::CockroachDb || p.driver==DatabaseKind::Doltgres || p.driver==DatabaseKind::YugabyteDb) {
                const auto before=readSourceDefinition(*db,p,n,c);auto invalid=before.sql;
                invalid.replace(QRegularExpression("(EXECUTE\\s+(?:FUNCTION|PROCEDURE)\\s+)[^()]+\\(",QRegularExpression::CaseInsensitiveOption),"\\1missing_owned_function(");
                QVERIFY(invalid!=before.sql);const auto failed=applySourceChanges(p,before,n,invalid,false,c);
                QVERIFY(!failed.applied);QVERIFY2(failed.restored || failed.rolledBack,qPrintable(failed.error+"\n"+failed.warning));QVERIFY(!failed.partial);
                r=db->execute("INSERT INTO "+qualifiedTable+" VALUES(7)",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));
                QCOMPARE(db->execute("SELECT COUNT(*) FROM "+qualifiedLog,{},c).rows.value(0).value(0).toInt(),supportsTriggerState(p.driver)?2:3);
                const auto countSql="SELECT count(*) FROM pg_proc p JOIN pg_namespace s ON s.oid=p.pronamespace WHERE s.nspname='"+schema+"'";
                const auto countBefore=db->execute(countSql,{},c).rows[0][0].toInt();
                auto draft=n;draft.object=draft.name="failed_owned_trigger";draft.key="missing_owned_table";
                const auto notCreated=applySourceChanges(p,{},draft,sourceTemplate(p,draft),false,c);
                QVERIFY(!notCreated.applied);QVERIFY2(!notCreated.partial,qPrintable(notCreated.error+"\n"+notCreated.warning));
                QCOMPARE(db->execute(countSql,{},c).rows[0][0].toInt(),countBefore);
            }
            if(p.driver==DatabaseKind::Oscar){
                const auto scopedTable=target(p,schema,"OWNED_COLUMN_TARGET");auto scoped=n;scoped.object=scoped.name="OWNED_COLUMN_TRIGGER";scoped.key="OWNED_COLUMN_TARGET";
                r=db->execute("CREATE TABLE "+scopedTable+"(n INTEGER,m INTEGER)",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));r=db->execute("INSERT INTO "+scopedTable+" VALUES(0,0)",{},c);QVERIFY(r.error.isEmpty());
                auto ddl=sourceTemplate(p,scoped);ddl.replace("INSERT ON","UPDATE OF n ON");ddl.replace("NULL;","INSERT INTO "+qualifiedLog+" VALUES(:NEW.n);");
                auto created=applySourceChanges(p,{},scoped,ddl,false,c);QVERIFY2(created.applied,qPrintable(created.error));QVERIFY2(created.refreshError.isEmpty(),qPrintable(created.refreshError));QVERIFY(created.definition.sql.contains("UPDATE OF \"N\""));
                auto edited=applySourceChanges(p,created.definition,scoped,created.definition.sql+"\n-- scoped edit",false,c);QVERIFY2(edited.applied,qPrintable(edited.error));
                const int count=db->execute("SELECT COUNT(*) FROM "+qualifiedLog,{},c).rows[0][0].toInt();r=db->execute("UPDATE "+scopedTable+" SET m=1",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));QCOMPARE(db->execute("SELECT COUNT(*) FROM "+qualifiedLog,{},c).rows[0][0].toInt(),count);
                r=db->execute("UPDATE "+scopedTable+" SET n=1",{},c);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));QCOMPARE(db->execute("SELECT COUNT(*) FROM "+qualifiedLog,{},c).rows[0][0].toInt(),count+1);
                const auto deleted=applySourceChanges(p,edited.definition,scoped,{},true,c);QVERIFY2(deleted.deleted,qPrintable(deleted.error));
            }
            if(p.driver==DatabaseKind::Oscar){
                auto conditional=n;conditional.object=conditional.name="OWNED_CONDITIONAL_TRIGGER";auto ddl=sourceTemplate(p,conditional);ddl.replace("FOR EACH ROW","FOR EACH ROW\nWHEN (NEW.n>0)");
                const auto created=applySourceChanges(p,{},conditional,ddl,false,c);QVERIFY2(created.applied,qPrintable(created.error));QVERIFY2(created.refreshError.isEmpty(),qPrintable(created.refreshError));
                QVERIFY(created.definition.creationContext["readOnlyDefinition"].toBool());QVERIFY(!created.warning.isEmpty());QVERIFY(!created.definition.sql.startsWith("CREATE"));
                const auto rejected=applySourceChanges(p,created.definition,conditional,created.definition.sql+"\n-- edit",false,c);QVERIFY(!rejected.applied);QVERIFY(!rejected.partial);
                QVERIFY2(changeCatalogObject(p,conditional,CatalogObjectChange::DisableTrigger,c).applied,"conditional trigger state remains available");
                const auto latest=readSourceDefinition(*db,p,conditional,c);const auto deleted=applySourceChanges(p,latest,conditional,{},true,c);QVERIFY2(deleted.deleted,qPrintable(deleted.error));
            }
            auto folder=n;folder.kind="triggers";folder.object.clear();folder.key.clear();
            const auto list=loadCatalog(*db,p,folder,c);QVERIFY2(list.error.isEmpty(),qPrintable(list.error));
            QVERIFY(std::any_of(list.nodes.cbegin(),list.nodes.cend(),[&](const auto& entry){return entry.object==n.object && entry.key==n.key;}));
            const auto details=readCatalogObjectDetails(*db,p,n,c);QVERIFY2(!details.sql.isEmpty(),qPrintable(details.warning));
            if(k==DatabaseKind::Firebird)db.reset();
            const auto removed=changeCatalogObject(p,n,CatalogObjectChange::Drop,c);QVERIFY2(removed.applied,qPrintable(removed.error));
        }catch(const std::exception& e){QFAIL(e.what());}
    }
};
QTEST_GUILESS_MAIN(RoutineTest)
#include "routine_test.moc"
