#include "navidog/query_parameters.hpp"
#include "navidog/debugger.hpp"
#include "navidog/object_management.hpp"
#include "navidog/oracle_schema_export.hpp"
#include "navidog/sql_file_task.hpp"
#include "navidog/source_design.hpp"
#include <algorithm>
#include <QtTest>
#include <QProcess>
#include <QFile>
#include <QTemporaryDir>
#include <QTcpServer>
#include <QUuid>
#include <QElapsedTimer>
#include <QDir>
#include "navidog/database.hpp"
#include "navidog/metadata_cache.hpp"
#include "navidog/sql.hpp"
#include "navidog/query_service.hpp"
#include "navidog/query_plan.hpp"
#include "navidog/source_design.hpp"
#include "navidog/table_design.hpp"
#include "navidog/data_edit.hpp"
#include "navidog/namespace_design.hpp"
#include "navidog/sql/compiler/compiler.hpp"
#include "navidog/sql/compiler/completion.hpp"
#include "navidog/sql/compiler/conversion.hpp"
#include "navidog/sql/compiler/formatter.hpp"
#include "navidog/sql/optimizer/optimizer.hpp"
// Starts only a disposable, labelled Oracle container on a random loopback port.
// All passwords are generated in memory and passed over process stdin, never saved.
class OracleTest final:public QObject {
    Q_OBJECT
    QProcess server_;
    QString container_,image_,adminPassword_,bootLog_;
    navidog::ConnectionProfile p_;
    QTemporaryDir networkConfig_;
    bool sqlPlus(const QString& script,int timeout=8000,bool requireReady=false){
        QProcess process;process.start("docker",{"exec","-i",container_,"/bin/bash","-c","exec \"$ORACLE_HOME/bin/sqlplus\" -s / as sysdba"});if(!process.waitForStarted(3000))return false;
        auto bytes=("WHENEVER OSERROR EXIT FAILURE\nWHENEVER SQLERROR EXIT SQL.SQLCODE\nSET ECHO OFF FEEDBACK OFF VERIFY OFF\n"+script+"\nEXIT;\n").toUtf8();process.write(bytes);bytes.fill('\0');process.closeWriteChannel();if(!process.waitForFinished(timeout)){process.kill();process.waitForFinished(1000);return false;}auto output=QString::fromUtf8(process.readAllStandardOutput()+process.readAllStandardError());const bool ok=process.exitStatus()==QProcess::NormalExit && process.exitCode()==0 && (!requireReady || output.contains("NAVIDOG_FIXTURE_READY"));if(!ok && !requireReady){output.replace(adminPassword_,"[redacted]").replace(p_.password,"[redacted]");output.replace(QRegularExpression("(?im)^.*(?:PASSWORD|IDENTIFIED BY).*$"),"[credential output omitted]");if(output.contains("ORA-"))qInfo().noquote()<<output.right(1800);}return ok;
    }
    QString redactedLog(){auto log=bootLog_+QString::fromUtf8(server_.readAllStandardOutput()+server_.readAllStandardError());log.replace(adminPassword_,"[redacted]");log.replace(p_.password,"[redacted]");log.replace(QRegularExpression("(?im)^.*(?:PASSWORD|IDENTIFIED BY).*$"),"[credential output omitted]");return log.right(4000);}
private slots:
    void initTestCase(){
        using namespace navidog;image_=qEnvironmentVariable("NAVIDOG_TEST_ORACLE_IMAGE");if(image_.isEmpty() || !availableDrivers().contains(DatabaseKind::Oracle))QSKIP("Set NAVIDOG_TEST_ORACLE_IMAGE for a disposable Oracle Database Free image");
        auto id=QUuid::createUuid().toString(QUuid::Id128);container_="navidog-owned-oracle-"+id.left(12);adminPassword_="NavidogA9_"+id.left(16);p_.password="NavidogU9_"+QUuid::createUuid().toString(QUuid::Id128).left(16);p_.id=container_;p_.driver=DatabaseKind::Oracle;p_.host="127.0.0.1";p_.user="NAVIDOG_OWNED";p_.database="FREEPDB1";p_.tls=false;p_.oracle.clientDirectory=qEnvironmentVariable("NAVIDOG_TEST_ORACLE_CLIENT_DIR");p_.advanced.connectTimeout=3;p_.advanced.readTimeout=15;
        QTcpServer reserve;QVERIFY(reserve.listen(QHostAddress::LocalHost,0));p_.port=reserve.serverPort();reserve.close();
        QVERIFY(networkConfig_.isValid());
        p_.oracle.configDirectory = networkConfig_.path();
        QFile names(networkConfig_.filePath("tnsnames.ora"));
        QVERIFY(names.open(QIODevice::WriteOnly));
        const auto alias = "NAVIDOG_OWNED_ALIAS=" + navidog::oracleConnectDescriptor(p_).toUtf8() + "\n";
        QCOMPARE(names.write(alias), alias.size());
        names.close();
        const QString startup = image_.startsWith("gvenzl/oracle-free:")
            ? "IFS= read -r ORACLE_PASSWORD; export ORACLE_PASSWORD; exec container-entrypoint.sh"
            : "IFS= read -r ORACLE_PWD; export ORACLE_PWD; exec \"$ORACLE_BASE/$RUN_FILE\"";
        server_.start("docker", {"run", "--rm", "-i", "--name", container_, "--label", "app.navidog.test=true",
            "--memory=4g", "--cpus=2", "--shm-size=1g", "-p", "127.0.0.1:" + QString::number(p_.port) + ":1521",
            "--entrypoint", "/bin/bash", image_, "-c", startup});
        QVERIFY(server_.waitForStarted(5000));
        server_.write(adminPassword_.toUtf8() + "\n");
        server_.closeWriteChannel();
        QElapsedTimer elapsed;elapsed.start();bool ready=false,entrypointReady=false;int announced=0;
        while(elapsed.elapsed()<240000 && server_.state()!=QProcess::NotRunning){
            bootLog_+=QString::fromUtf8(server_.readAllStandardOutput()+server_.readAllStandardError());entrypointReady|=bootLog_.contains("DATABASE IS READY TO USE!");if(bootLog_.size()>32768)bootLog_=bootLog_.right(32768);
            // The PDB can briefly report READ WRITE while the official startup
            // script is still reopening the instance or resetting credentials.
            if(entrypointReady && sqlPlus("ALTER SESSION SET CONTAINER=FREEPDB1;\nSELECT 'NAVIDOG_FIXTURE_READY' FROM v$pdbs WHERE name='FREEPDB1' AND open_mode='READ WRITE';",4000,true)){ready=true;break;}
            if(elapsed.elapsed()/20000>announced){announced=elapsed.elapsed()/20000;qInfo()<<"Waiting for owned Oracle fixture:"<<elapsed.elapsed()/1000<<"s";}QTest::qWait(500);
        }
        if(!ready)qWarning().noquote()<<redactedLog();QVERIFY2(ready,"Owned Oracle container did not become ready");
        QVERIFY2(sqlPlus("ALTER SESSION SET CONTAINER=FREEPDB1;\nCREATE TABLESPACE NAVIDOG_DATA DATAFILE '/opt/oracle/oradata/navidog-owned-data.dbf' SIZE 20M;\nCREATE USER NAVIDOG_OWNED IDENTIFIED BY \""+p_.password+"\";\nGRANT CREATE SESSION, CREATE TABLE, CREATE VIEW, CREATE MATERIALIZED VIEW, CREATE PROCEDURE, CREATE TRIGGER, CREATE SEQUENCE, CREATE USER, UNLIMITED TABLESPACE TO NAVIDOG_OWNED;\nCREATE USER NAVIDOG_NAMESPACE_ADMIN IDENTIFIED BY \""+adminPassword_+"\";\nGRANT CREATE USER, CREATE SESSION TO NAVIDOG_NAMESPACE_ADMIN WITH ADMIN OPTION;\nGRANT SELECT ON SYS.DBA_USERS TO NAVIDOG_NAMESPACE_ADMIN;\nGRANT SELECT ON SYS.DBA_TS_QUOTAS TO NAVIDOG_NAMESPACE_ADMIN;\nGRANT SELECT ON SYS.DBA_TABLESPACES TO NAVIDOG_NAMESPACE_ADMIN;"),"Owned Oracle bootstrap failed");qInfo()<<"Owned Oracle fixture ready";
    }
    void nativeAddressModes() {
        using namespace navidog;
        const auto current = [](Database &db, const QString &field) {
            const auto result = db.execute("SELECT SYS_CONTEXT('USERENV','" + field + "') FROM dual", {}, cancellation());
            if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
            return result.rows.value(0).value(0).toString();
        };
        const auto service = connectDatabase(p_);
        QCOMPARE(current(*service, "CON_NAME"), QString("FREEPDB1"));
        qInfo().noquote() << "Oracle service version" << service->serverVersion();
        auto tns = p_;
        tns.oracle.addressKind = OracleAddressKind::TNS;
        tns.database = "NAVIDOG_OWNED_ALIAS";
        const auto alias = connectDatabase(tns);
        QCOMPARE(current(*alias, "CON_NAME"), QString("FREEPDB1"));
        auto sid = p_;
        sid.oracle.addressKind = OracleAddressKind::SID;
        sid.database = "FREE";
        sid.user = "C##NAVIDOG_SID";
        sid.password = "NavidogS9_" + QUuid::createUuid().toString(QUuid::Id128).left(16);
        QVERIFY(sqlPlus("CREATE USER C##NAVIDOG_SID IDENTIFIED BY \"" + sid.password +
                        "\" CONTAINER=ALL;\nGRANT CREATE SESSION TO C##NAVIDOG_SID CONTAINER=ALL;"));
        const auto instance = connectDatabase(sid);
        QCOMPARE(current(*instance, "INSTANCE_NAME"), QString("FREE"));
        QCOMPARE(current(*instance, "CON_NAME"), QString("CDB$ROOT"));
    }
    void debuggerInteractiveRoutine() {
        using namespace navidog;
        QVERIFY(sqlPlus("ALTER SESSION SET CONTAINER=FREEPDB1;\nGRANT DEBUG CONNECT SESSION, DEBUG ANY PROCEDURE TO NAVIDOG_OWNED;"));
        try{
            auto db=connectDatabase(p_);const auto token=cancellation();
            auto exec=[&](const QString& sql){auto result=db->executeDefinition(sql,{},token);if(!result.error.isEmpty())throw std::runtime_error(result.error.toStdString());return result;};
            exec("CREATE OR REPLACE FUNCTION NAVIDOG_DEBUG_TEST(p_value NUMBER) RETURN NUMBER IS\n v_total NUMBER := 0;\nBEGIN\n v_total := p_value + 1;\n RETURN v_total;\nEND;");
            exec("ALTER FUNCTION NAVIDOG_DEBUG_TEST COMPILE DEBUG");
            CatalogNode node;node.kind="function";node.object=node.name="NAVIDOG_DEBUG_TEST";node.schema=p_.user;node.database=p_.database;
            DebugSession session(p_);auto caps=session.inspect(node,token);for(const auto& check:caps.checks)if(check.required && !check.passed)qWarning()<<check.name<<check.guidance;QVERIFY(caps.ready);
            const auto definition=readSourceDefinition(*db,p_,node,token);QVERIFY(definition.debugSql.startsWith("FUNCTION",Qt::CaseInsensitive));
            DebugStart start;start.definition=definition;start.invocation=sourceCallSql(p_,definition);start.invocation.replace("NULL","2");
            auto snap=session.start(start,{}, {"P_VALUE","V_TOTAL"},token,cancellation());qInfo()<<"Oracle initial"<<int(snap.state)<<snap.line<<snap.routine<<snap.error;QCOMPARE(snap.state,DebugState::Paused);QVERIFY(snap.source.contains("v_total",Qt::CaseInsensitive));
            bool value=false;for(int i=0;i<12 && snap.state==DebugState::Paused;++i){for(const auto& v:snap.variables)if(v.name.compare("v_total",Qt::CaseInsensitive)==0 && v.value=="3")value=true;snap=session.advance(DebugCommand::StepOver,token);qInfo()<<"Oracle step"<<int(snap.state)<<snap.line<<snap.error;}
            QVERIFY(value);QCOMPARE(snap.state,DebugState::Finished);
            QVERIFY(session.inspect(node,token).ready);snap=session.start(start,{}, {},token,cancellation());QCOMPARE(snap.state,DebugState::Paused);QCOMPARE(session.stop().state,DebugState::Stopped);
            exec("DROP FUNCTION NAVIDOG_DEBUG_TEST");
        }catch(const std::exception& e){QFAIL(e.what());}
    }
    void packageSpecificationNamesRemainVisibleAfterBodyDrop() {
        using namespace navidog;
        using namespace navidog::sql::compiler;
        try {
            auto db = connectDatabase(p_);
            db->setAutoCommit(true);
            const auto token = cancellation();
            const auto run = [&](std::string sql, bool definition = false) {
                if (!definition && !sql.empty() && sql.back() == ';') sql.pop_back();
                const auto text = QString::fromStdString(sql);
                auto result = definition ? db->executeDefinition(text, {}, token)
                                         : db->execute(text, {}, token);
                if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
                return result;
            };
            run("CREATE PACKAGE future_api AS PROCEDURE run_first; "
                "PROCEDURE run_later(p_count NUMBER); FUNCTION get_total RETURN NUMBER; END future_api;", true);
            const std::string body =
                "CREATE PACKAGE BODY future_api AS total NUMBER := 0; "
                "PROCEDURE run_first IS BEGIN run_later(5); END run_first; "
                "PROCEDURE run_later(p_count NUMBER) IS BEGIN total := p_count; END run_later; "
                "FUNCTION get_total RETURN NUMBER AS BEGIN RETURN total; END get_total; END future_api;";
            run(body, true);
            run("BEGIN future_api.run_first; END;", true);
            QCOMPARE(run("SELECT future_api.get_total() FROM dual").rows.front().front().toInt(), 5);
            const auto ora = Dialect::Oracle;
            auto snapshot = std::make_shared<MetadataSnapshot>(collectMetadata(*db, p_, p_.user, token));
            MetadataCatalog catalog(snapshot);
            const NameResolutionContext names{p_.database.toStdString(), p_.user.toStdString(), ora};
            auto edited = body;
            const auto prefix = edited.find("run_later(5)");
            QVERIFY(prefix != std::string::npos);
            edited.erase(prefix + 5, 4);
            const auto completion = completeSql(ora, edited, prefix + 5, &catalog, names);
            QVERIFY(std::any_of(completion.items.begin(), completion.items.end(), [](const auto &item) {
                return item.kind == CompletionKind::Procedure && item.label == "RUN_LATER";
            }));
            const auto drop = convertSql(ora, ora, "DROP PACKAGE BODY future_api;");
            QVERIFY(drop.ok());
            run(drop.sql);
            auto counts = run("SELECT object_type FROM user_objects WHERE object_name='FUTURE_API'");
            QCOMPARE(counts.rows.size(), qsizetype(1));
            QCOMPARE(counts.rows.front().front().toString(), QString("PACKAGE"));
            run("DROP PACKAGE future_api");
        } catch (const std::exception &e) { QFAIL(e.what()); }
    }
    void packageBodyPreservesMemberBindingsAndInitialization() {
        using namespace navidog;
        using namespace navidog::sql::compiler;
        try {
            auto db = connectDatabase(p_);
            db->setAutoCommit(true);
            const auto token = cancellation();
            const auto run = [&](const std::string &sql, bool definition = false) {
                const auto text = QString::fromStdString(sql);
                auto result = definition ? db->executeDefinition(text, {}, token)
                                         : db->execute(text, {}, token);
                if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
                return result;
            };
            run("CREATE TABLE PACKAGE_ITEMS (id NUMBER, quantity NUMBER)");
            run("INSERT INTO PACKAGE_ITEMS VALUES (1, 7)");
            run("CREATE OR REPLACE PACKAGE test_package AS "
                "PROCEDURE refresh_stats(p_key IN NUMBER); FUNCTION get_result RETURN NUMBER; "
                "END test_package;", true);
            const std::string body = R"plsql(
CREATE OR REPLACE PACKAGE BODY test_package AS
  g_multiplier CONSTANT NUMBER := 2;
  g_result NUMBER := 8;
  FUNCTION adjust(p_quantity NUMBER) RETURN NUMBER IS
  BEGIN
    RETURN p_quantity * g_multiplier;
  END adjust;
  PROCEDURE refresh_stats(p_key IN NUMBER) IS
    quantity_found NUMBER;
  BEGIN
    SELECT p.quantity INTO quantity_found FROM package_items p WHERE p.id = p_key;
    g_result := adjust(quantity_found);
  END refresh_stats;
  FUNCTION get_result RETURN NUMBER AS
  BEGIN
    RETURN g_result;
  END get_result;
BEGIN
  g_result := g_result + 1;
END test_package;
)plsql";
            auto snapshot = std::make_shared<MetadataSnapshot>(collectMetadata(*db, p_, p_.user, token));
            MetadataCatalog catalog(snapshot);
            const auto ora = Dialect::Oracle;
            const NameResolutionContext names{p_.database.toStdString(), p_.user.toStdString(), ora};
            const auto routine = compileRoutine(ora, body, {}, &catalog, names);
            QVERIFY2(routine.ok(), routine.diagnostics.empty() ? "missing package IR" : routine.diagnostics.front().message.c_str());
            QVERIFY(routine.ast.oraclePackageBody && routine.ast.oraclePackageBody->initialization);
            QCOMPARE(routine.ast.oraclePackageBody->declarations.size(), std::size_t(5));
            const auto formatted = formatSql(ora, body);
            QVERIFY2(formatted.ok(), formatted.diagnostics.empty() ? "" : formatted.diagnostics.front().message.c_str());
            ConversionOptions options;
            options.catalog = &catalog;
            options.names = names;
            const auto emitted = convertSql(ora, ora, body, options);
            QVERIFY2(emitted.ok(), emitted.diagnostics.empty() ? "" : emitted.diagnostics.front().message.c_str());
            for (const auto &variant : {body, formatted.sql, emitted.sql}) {
                const auto spans = sql::splitStatements(variant, sql::Dialect::Oracle);
                QCOMPARE(spans.size(), std::size_t(1));
                run(std::string(sql::statementSource(variant, spans.front(), sql::Dialect::Oracle)), true);
                const auto errors = run("SELECT text FROM user_errors WHERE name='TEST_PACKAGE' "
                                        "AND type='PACKAGE BODY' AND attribute='ERROR' ORDER BY sequence");
                if (!errors.rows.empty()) {
                    QStringList messages;
                    for (const auto &row : errors.rows) messages << row[0].toString();
                    QFAIL(qPrintable(messages.join(" ")));
                }
                QCOMPARE(run("SELECT test_package.get_result() FROM dual").rows.front().front().toInt(), 9);
                run("BEGIN test_package.refresh_stats(1); END;", true);
                QCOMPARE(run("SELECT test_package.get_result() FROM dual").rows.front().front().toInt(), 14);
                run("BEGIN DBMS_SESSION.RESET_PACKAGE; END;", true);
            }
            run("DROP PACKAGE test_package");
            run("DROP TABLE PACKAGE_ITEMS PURGE");
        } catch (const std::exception &e) { QFAIL(e.what()); }
    }
    void nativeTableLockModesSurviveFormattingAndGeneration() {
        using namespace navidog;
        using namespace navidog::sql::compiler;
        try {
            auto holder = connectDatabase(p_);
            auto contender = connectDatabase(p_);
            const auto token = cancellation();
            const auto run = [&](Database &db, std::string sql) {
                if (!sql.empty() && sql.back() == ';') sql.pop_back();
                const auto out = db.execute(QString::fromStdString(sql), {}, token);
                if (!out.error.isEmpty()) throw std::runtime_error(out.error.toStdString());
            };
            run(*holder, "CREATE TABLE LOCK_SAMPLE_OWNED(id NUMBER) PARTITION BY RANGE(id) "
                         "(PARTITION p1 VALUES LESS THAN (10), PARTITION p2 VALUES LESS THAN (MAXVALUE))");
            holder->setAutoCommit(false);
            contender->setAutoCommit(false);
            const auto ora = Dialect::Oracle;
            const std::string source = "LOCK TABLE LOCK_SAMPLE_OWNED PARTITION (p1) IN EXCLUSIVE MODE WAIT 0;";
            const auto native = formatSql(ora, source);
            const auto regenerated = convertSql(ora, ora, source);
            QVERIFY2(native.ok(), native.diagnostics.empty() ? "" : native.diagnostics.front().message.c_str());
            QVERIFY2(regenerated.ok(), regenerated.diagnostics.empty() ? "" : regenerated.diagnostics.front().message.c_str());
            for (const auto &sql : {source, native.sql, regenerated.sql}) {
                run(*holder, sql);
                QString blocked;
                try {
                    blocked = contender->execute(
                        "LOCK TABLE LOCK_SAMPLE_OWNED PARTITION (p1) IN EXCLUSIVE MODE NOWAIT", {}, token).error;
                } catch (const std::runtime_error &error) {
                    blocked = QString::fromUtf8(error.what());
                }
                QVERIFY2(blocked.contains("ORA-00054"), qPrintable(blocked));
                auto rolledBack = holder->transaction(navidog::TransactionAction::Rollback, token);
                QVERIFY2(rolledBack.error.isEmpty(), qPrintable(rolledBack.error));
                run(*contender, "LOCK TABLE LOCK_SAMPLE_OWNED PARTITION (p1) IN EXCLUSIVE MODE NOWAIT");
                rolledBack = contender->transaction(navidog::TransactionAction::Rollback, token);
                QVERIFY2(rolledBack.error.isEmpty(), qPrintable(rolledBack.error));
            }
            run(*holder, "DROP TABLE LOCK_SAMPLE_OWNED PURGE");
        } catch (const std::exception &e) { QFAIL(e.what()); }
    }
    void anchoredTypesKeepFieldCompletionAndRoutineResults() {
        using namespace navidog;
        using namespace navidog::sql::compiler;
        try {
            auto db = connectDatabase(p_);
            const auto token = cancellation();
            db->setAutoCommit(true);
            const auto run = [&](const std::string &sql, bool definition = false) {
                const auto text = QString::fromStdString(sql);
                const auto result = definition ? db->executeDefinition(text, {}, token)
                                               : db->execute(text, {}, token);
                if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
                return result;
            };
            run("CREATE TABLE ANCHOR_TYPES_OWNED(id NUMBER, note VARCHAR2(30))");
            run("INSERT INTO ANCHOR_TYPES_OWNED VALUES(7, 'demo')");
            const auto metadata = std::make_shared<MetadataSnapshot>(collectMetadata(*db, p_, p_.user, token));
            const MetadataCatalog catalog(metadata);
            const auto dialect = Dialect::Oracle;
            const NameResolutionContext names{p_.database.toStdString(), p_.user.toStdString(), dialect};
            const std::string source =
                "CREATE OR REPLACE FUNCTION anchor_lookup_owned(p ANCHOR_TYPES_OWNED.id%TYPE) "
                "RETURN ANCHOR_TYPES_OWNED.note%TYPE AS saved ANCHOR_TYPES_OWNED%ROWTYPE; "
                "lookup_id ANCHOR_TYPES_OWNED.id%TYPE; copied lookup_id%TYPE; BEGIN lookup_id := p; copied := lookup_id; "
                "SELECT * INTO saved FROM ANCHOR_TYPES_OWNED WHERE id=copied; "
                "saved.note := upper(saved.note); RETURN saved.note; END;";
            const auto compiled = compileRoutine(dialect, source, {}, &catalog, names);
            QVERIFY2(compiled.ok(), compiled.diagnostics.empty() ? "routine parse failed" : compiled.diagnostics.front().message.c_str());
            const auto formatted = formatSql(dialect, source);
            QVERIFY(formatted.ok());
            ConversionOptions options;
            options.catalog = &catalog;
            options.names = names;
            const auto generated = convertSql(dialect, dialect, source, options);
            QVERIFY2(generated.ok(), generated.diagnostics.empty() ? "routine emission failed" : generated.diagnostics.front().message.c_str());
            std::size_t version = 0;
            for (const auto &variant : {source, formatted.sql, generated.sql}) {
                const auto statements = sql::splitStatements(variant, sql::Dialect::Oracle);
                QCOMPARE(statements.size(), std::size_t(1));
                run(std::string(sql::statementSource(variant, statements.front(), sql::Dialect::Oracle)), true);
                const auto errors = run("SELECT text FROM user_errors WHERE name='ANCHOR_LOOKUP_OWNED' "
                                        "AND attribute='ERROR' ORDER BY sequence");
                if (!errors.rows.empty()) {
                    QStringList messages;
                    for (const auto &row : errors.rows) messages << row[0].toString();
                    const auto report = QString("variant %1: ").arg(version) + messages.join(" ");
                    QFAIL(qPrintable(report));
                }
                ++version;
                const auto actual = run("SELECT ANCHOR_LOOKUP_OWNED(7) FROM DUAL");
                QCOMPARE(actual.rows[0][0].toString(), QString("DEMO"));
            }
            const auto field = completeSql(dialect, source, source.find("saved.note") + 8, &catalog, names);
            QVERIFY(std::any_of(field.items.begin(), field.items.end(), [](const auto &item) {
                return item.kind == CompletionKind::Column && item.label == "NOTE";
            }));
            const std::string comment = "COMMENT ON COLUMN ANCHOR_TYPES_OWNED.note IS 'owner''s note'";
            const auto emittedComment = convertSql(dialect, dialect, comment, options);
            const auto formattedComment = formatSql(dialect, comment);
            QVERIFY(emittedComment.ok() && formattedComment.ok());
            for (const auto &variant : {comment, formattedComment.sql, emittedComment.sql}) {
                run(variant);
                const auto remarks = run("SELECT comments FROM user_col_comments "
                                         "WHERE table_name='ANCHOR_TYPES_OWNED' AND column_name='NOTE'");
                QCOMPARE(remarks.rows[0][0].toString(), QString("owner's note"));
            }
            const auto drop = convertSql(dialect, dialect, "DROP FUNCTION ANCHOR_LOOKUP_OWNED", options);
            QVERIFY(drop.ok());
            run(drop.sql);
            QCOMPARE(run("SELECT COUNT(*) FROM user_objects WHERE object_name='ANCHOR_LOOKUP_OWNED'")
                         .rows[0][0].toInt(), 0);
            run("DROP TABLE ANCHOR_TYPES_OWNED");
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }
    void packagedRoutinesUseNativeSignaturesAndQualifiedScopes() {
        using namespace navidog;
        using namespace navidog::sql::compiler;
        try {
            auto db = connectDatabase(p_);
            auto token = cancellation();
            db->setAutoCommit(true);
            const auto run = [&](const std::string &statement) {
                const auto text = QString::fromStdString(statement);
                const auto result = sql::isCompoundDefinition(statement, sql::Dialect::Oracle)
                    ? db->executeDefinition(text, {}, token) : db->execute(text, {}, token);
                if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
                return result;
            };
            run("CREATE TABLE PACKAGE_EVENTS_OWNED(amount NUMBER, note VARCHAR2(30))");
            run("CREATE PACKAGE PACKAGE_API_OWNED AS PROCEDURE PING; "
                "PROCEDURE ADD_VALUE(amount NUMBER, note VARCHAR2 DEFAULT 'ok'); "
                "PROCEDURE ADD_VALUE(message VARCHAR2); "
                "FUNCTION PLUS_ONE(value NUMBER) RETURN NUMBER; END PACKAGE_API_OWNED;");
            run("CREATE PACKAGE BODY PACKAGE_API_OWNED AS "
                "PROCEDURE PING IS BEGIN NULL; END; "
                "PROCEDURE ADD_VALUE(amount NUMBER, note VARCHAR2 DEFAULT 'ok') IS "
                "BEGIN INSERT INTO PACKAGE_EVENTS_OWNED VALUES(amount,note); END; "
                "PROCEDURE ADD_VALUE(message VARCHAR2) IS "
                "BEGIN INSERT INTO PACKAGE_EVENTS_OWNED VALUES(0,message); END; "
                "FUNCTION PLUS_ONE(value NUMBER) RETURN NUMBER IS BEGIN RETURN value+1; END; "
                "END PACKAGE_API_OWNED;");
            const auto current = collectMetadata(*db, p_, p_.user, token);
            QTemporaryDir dir;
            MetadataStore store(dir.filePath("oracle-meta.sqlite"));
            store.replace(current);
            const auto loaded = store.load(current.key);
            QVERIFY(loaded && loaded->identity == current.identity && !loaded->verified);
            auto verified = std::make_shared<MetadataSnapshot>(*loaded);
            verified->verified = true;
            const MetadataCatalog catalog(verified);
            const NameResolutionContext names{p_.database.toStdString(), p_.user.toStdString(), Dialect::Oracle};
            const auto overloads = catalog.findRoutines(names, {"PACKAGE_API_OWNED", "ADD_VALUE"}, true);
            QCOMPARE(overloads.size(), std::size_t(2));
            QVERIFY(std::any_of(overloads.begin(), overloads.end(), [](const auto &item) {
                return item.packageName == "PACKAGE_API_OWNED" && item.parameters &&
                       item.parameters->size() == 2 && item.parameters->back().hasDefault;
            }));
            QVERIFY(catalog.findRoutines(names, {"ADD_VALUE"}, true).empty());
            const auto member = catalog.findRoutines(names,
                {p_.user.toStdString(), "PACKAGE_API_OWNED", "PLUS_ONE"}, false);
            QCOMPARE(member.size(), std::size_t(1));
            QVERIFY(member.front().parameters && member.front().parameters->front().name == "VALUE");
            const std::string partial = "BEGIN PACKAGE_API_OWNED.ADD_VAL; END;";
            const auto suggestions = completeSql(Dialect::Oracle, partial, partial.find("ADD_VAL") + 7,
                                                 &catalog, names);
            QVERIFY(std::any_of(suggestions.items.begin(), suggestions.items.end(), [](const auto &item) {
                return item.kind == CompletionKind::Procedure && item.label == "ADD_VALUE";
            }));
            const std::string original = "BEGIN PACKAGE_API_OWNED.PING;\n"
                "PACKAGE_API_OWNED.ADD_VALUE(amount => PACKAGE_API_OWNED.PLUS_ONE(value => 41)); END;";
            QVERIFY(checkSqlScript(Dialect::Oracle, original, {}, &catalog, names).ok());
            const auto bad = checkSqlScript(Dialect::Oracle,
                "BEGIN PACKAGE_API_OWNED.ADD_VALUE(unknown_argument => 3); END;", {}, &catalog, names);
            QVERIFY(std::any_of(bad.diagnostics.begin(), bad.diagnostics.end(), [](const auto &entry) {
                return entry.code == DiagnosticCode::RoutineArgumentName;
            }));
            ConversionOptions conversion;
            conversion.names = names;
            conversion.catalog = &catalog;
            const auto generated = convertSql(Dialect::Oracle, Dialect::Oracle, original, conversion);
            const auto formatted = formatSql(Dialect::Oracle, original);
            QVERIFY(generated.ok() && formatted.ok());
            for (const auto &script : {original, generated.sql, formatted.sql}) {
                const auto statements = sql::splitStatements(script, sql::Dialect::Oracle);
                QCOMPARE(statements.size(), std::size_t(1));
                run(std::string(sql::statementSource(script, statements.front(), sql::Dialect::Oracle)));
            }
            const auto rows = run("SELECT amount,note FROM PACKAGE_EVENTS_OWNED");
            QCOMPARE(rows.rows.size(), 3);
            for (const auto &row : rows.rows) {
                QCOMPARE(row.at(0).toInt(), 42);
                QCOMPARE(row.at(1).toString(), QString("ok"));
            }
            run("DROP PACKAGE PACKAGE_API_OWNED");
            run("DROP TABLE PACKAGE_EVENTS_OWNED PURGE");
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }
    void ownedSchemaSqlExport() {
        using namespace navidog;
        auto profile = p_;
        profile.user = "NAVIDOG_SCHEMA_EXPORT";
        profile.advanced.readTimeout = 75;
        profile.password = "NdOracle_" + QUuid::createUuid().toString(QUuid::Id128).left(18);
        QVERIFY2(sqlPlus("ALTER SESSION SET CONTAINER=FREEPDB1;\nCREATE USER " + profile.user +
            " IDENTIFIED BY \"" + profile.password + "\";\nGRANT CREATE SESSION,CREATE TABLE,CREATE VIEW,CREATE PROCEDURE,"
            "CREATE TRIGGER,CREATE SEQUENCE,CREATE SYNONYM,CREATE MATERIALIZED VIEW,UNLIMITED TABLESPACE TO " +
            profile.user + ';'), "Could not prepare the owned source schema");
        const auto dropOwnedSchema = qScopeGuard([&] {
            sqlPlus("ALTER SESSION SET CONTAINER=FREEPDB1;\nDROP USER " + profile.user + " CASCADE;");
        });
        try {
            auto db = connectDatabase(profile);
            const auto token = cancellation();
            const auto run = [&](const QString& statement) {
                const auto result = db->executeDefinition(statement, {}, token);
                if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
                return result;
            };
            run("CREATE TABLE PARENT_T (ID NUMBER CONSTRAINT PK_EXPORT_PARENT PRIMARY KEY, LABEL VARCHAR2(30))");
            run("CREATE TABLE CHILD_T (ID NUMBER PRIMARY KEY, PID NUMBER NOT NULL, CALCULATED NUMBER GENERATED ALWAYS AS (PID*2),"
                "CONSTRAINT FK_EXPORT_PARENT FOREIGN KEY(PID) REFERENCES PARENT_T(ID))");
            run("CREATE INDEX IX_EXPORT_LABEL ON PARENT_T(UPPER(LABEL))");
            run("CREATE SEQUENCE VALUE_SEQ START WITH 23 INCREMENT BY 4");
            run("CREATE PACKAGE EXPORT_PKG AS FUNCTION PLUS_ONE(N NUMBER) RETURN NUMBER; END EXPORT_PKG;");
            run("CREATE PACKAGE BODY EXPORT_PKG AS FUNCTION PLUS_ONE(N NUMBER) RETURN NUMBER IS "
                "BEGIN RETURN N+1; END PLUS_ONE; END EXPORT_PKG;");
            run("CREATE VIEW EXPORT_V AS SELECT ID,EXPORT_PKG.PLUS_ONE(ID) SCORE FROM PARENT_T");
            run("CREATE MATERIALIZED VIEW SNAPSHOT_V BUILD IMMEDIATE REFRESH COMPLETE ON DEMAND AS SELECT ID,LABEL FROM PARENT_T");
            run("CREATE SYNONYM EXPORT_NAME FOR " + profile.user + ".PARENT_T");
            run("CREATE TRIGGER EXPORT_TRG BEFORE INSERT ON PARENT_T FOR EACH ROW BEGIN :NEW.LABEL:='trigger'; END;");
            run("ALTER TRIGGER EXPORT_TRG DISABLE");
            run("COMMENT ON TABLE PARENT_T IS 'source''s Chinese 说明'");
            run("COMMENT ON COLUMN CHILD_T.PID IS 'parent reference'");
            run("INSERT INTO PARENT_T VALUES(1,'source data')");
            const CatalogNode schema{"schema", profile.user, profile.database, profile.user};
            QVERIFY(supportsSqlFileTasks(profile.driver));
            QTemporaryDir exportFolder;
            QVERIFY(exportFolder.isValid());
            const auto output = exportFolder.filePath("oracle-structure.sql");
            const auto exportError = exportOracleSchemaSql(profile, schema, output, {token, {}});
            QVERIFY2(exportError.isEmpty(), qPrintable(exportError));
            QFile scriptFile(output);
            QVERIFY(scriptFile.open(QIODevice::ReadOnly));
            const auto script = scriptFile.readAll();
            QVERIFY(script.contains("MATERIALIZED VIEW"));
            QVERIFY(script.contains("PACKAGE BODY"));
            QVERIFY(script.contains("FK_EXPORT_PARENT"));
            QVERIFY(script.contains("source''s Chinese"));
            QVERIFY(!script.contains("source data"));
            QVERIFY(!script.contains(profile.password.toUtf8()));
            QVERIFY(!exportOracleSchemaSql(profile, schema, output, {token, {}}).isEmpty());
            const auto stopped = cancellation();
            stopped->store(true);
            const auto incomplete = exportFolder.filePath("incomplete.sql");
            QVERIFY(!exportOracleSchemaSql(profile, schema, incomplete, {stopped, {}}).isEmpty());
            QVERIFY(!QFileInfo::exists(incomplete));
            for (const QString& drop : QStringList{"DROP SYNONYM EXPORT_NAME", "DROP MATERIALIZED VIEW SNAPSHOT_V",
                                       "DROP VIEW EXPORT_V", "DROP PACKAGE EXPORT_PKG", "DROP SEQUENCE VALUE_SEQ",
                                       "DROP TABLE CHILD_T PURGE", "DROP TABLE PARENT_T PURGE"})
                run(drop);
            const auto replay = executeSqlFileTask(profile, SqlFileTask{{output}}, {token, {}});
            QVERIFY2(replay.error.isEmpty(), qPrintable(replay.error));
            QCOMPARE(run("SELECT COUNT(*) FROM PARENT_T").rows[0][0].toInt(), 0);
            QCOMPARE(run("SELECT COMMENTS FROM USER_TAB_COMMENTS WHERE TABLE_NAME='PARENT_T'").rows[0][0].toString(),
                     QString("source's Chinese 说明"));
            QCOMPARE(run("SELECT STATUS FROM USER_TRIGGERS WHERE TRIGGER_NAME='EXPORT_TRG'").rows[0][0].toString(),
                     QString("DISABLED"));
            QCOMPARE(run("SELECT COUNT(*) FROM USER_INDEXES WHERE INDEX_NAME='IX_EXPORT_LABEL'").rows[0][0].toInt(), 1);
            QCOMPARE(run("SELECT COUNT(*) FROM USER_MVIEWS WHERE MVIEW_NAME='SNAPSHOT_V'").rows[0][0].toInt(), 1);
            QCOMPARE(run("SELECT COUNT(*) FROM USER_CONSTRAINTS WHERE CONSTRAINT_NAME='FK_EXPORT_PARENT'").rows[0][0].toInt(), 1);
            run("INSERT INTO EXPORT_NAME VALUES(7,'restored')");
            QCOMPARE(run("SELECT SCORE FROM EXPORT_V").rows[0][0].toInt(), 8);
            QCOMPARE(run("SELECT VALUE_SEQ.NEXTVAL FROM dual").rows[0][0].toInt(), 23);
        } catch (const std::exception& error) {
            QFAIL(error.what());
        }
    }

    void navigationCompileReportsOracleStatusAndErrors() {
        using namespace navidog;
        auto db = connectDatabase(p_);
        auto token = cancellation();
        CatalogNode routine{"function", "COMPILATION_OWNED", p_.database, p_.user, "COMPILATION_OWNED"};
        const auto good = applySourceChanges(p_, {}, routine, sourceTemplate(p_, routine), false, token);
        QVERIFY2(good.applied && good.refreshError.isEmpty(), qPrintable(good.error + good.refreshError));
        const auto compiled = changeCatalogObject(p_, routine, CatalogObjectChange::Compile, token);
        QVERIFY2(compiled.applied && compiled.error.isEmpty(), qPrintable(compiled.error + compiled.diagnostics));
        const auto details = readCatalogObjectDetails(*db, p_, routine, token);
        QVERIFY2(details.warning.isEmpty(), qPrintable(details.warning));
        QVERIFY(details.sql.contains("COMPILATION_OWNED"));
        QVERIFY(details.properties.contains(qMakePair(QString("状态"), QString("VALID"))));

        auto broken = routine;
        broken.object = broken.name = "INVALID_ROUTINE_OWNED";
        const auto bad = applySourceChanges(p_, {}, broken,
            "CREATE FUNCTION " + tableQualifiedName(p_, broken) +
            " RETURN NUMBER AS BEGIN RETURN missing_variable_owned; END;", false, token);
        QVERIFY2(bad.applied, qPrintable(bad.error));
        const auto diagnosed = changeCatalogObject(p_, broken, CatalogObjectChange::Compile, token);
        QVERIFY(!diagnosed.error.isEmpty());
        QVERIFY2(diagnosed.diagnostics.contains("PLS-"), qPrintable(diagnosed.error + diagnosed.diagnostics));
        const auto removed = changeCatalogObject(p_, broken, CatalogObjectChange::Drop, token);
        QVERIFY2(removed.applied, qPrintable(removed.error));
    }
    void navigationMaterializedViewAndCascadeConstraints() {
        using namespace navidog;
        auto db = connectDatabase(p_);
        auto token = cancellation();
        const auto execute = [&](const QString& text) { return db->execute(text, {}, token); };
        QVERIFY(execute("CREATE TABLE NAVIGATION_PARENT_OWNED(id NUMBER PRIMARY KEY)").error.isEmpty());
        QVERIFY(execute("CREATE TABLE NAVIGATION_CHILD_OWNED(id NUMBER REFERENCES NAVIGATION_PARENT_OWNED(id))").error.isEmpty());
        CatalogNode mat{"materializedView", "NAVIGATION_MV_OWNED", p_.database, p_.user, "NAVIGATION_MV_OWNED"};
        const auto created = applySourceChanges(p_, {}, mat, "CREATE MATERIALIZED VIEW " +
            tableQualifiedName(p_, mat) + " AS SELECT id FROM NAVIGATION_PARENT_OWNED", false, token);
        QVERIFY2(created.applied && created.refreshError.isEmpty(), qPrintable(created.error + created.refreshError));
        const auto recompiled = changeCatalogObject(p_, mat, CatalogObjectChange::Compile, token);
        QVERIFY2(recompiled.applied && recompiled.error.isEmpty(), qPrintable(recompiled.error));
        const auto props = readCatalogObjectDetails(*db, p_, mat, token);
        QVERIFY(props.sql.contains("CREATE MATERIALIZED VIEW"));
        auto folder = mat;
        folder.kind = "materializedViews";
        const auto objects = loadCatalog(*db, p_, folder, token);
        QVERIFY(std::any_of(objects.nodes.cbegin(), objects.nodes.cend(), [&](const auto& item) {
            return item.object == mat.object;
        }));
        QVERIFY(changeCatalogObject(p_, mat, CatalogObjectChange::Drop, token).applied);

        TableTask drop;
        drop.node = {"table", "NAVIGATION_PARENT_OWNED", p_.database, p_.user, "NAVIGATION_PARENT_OWNED"};
        drop.action = TableAction::Drop;
        QVERIFY(!runTableTask(p_, drop, token).applied);
        drop.cascade = true;
        QVERIFY(tableTaskSql(p_, drop).endsWith("CASCADE CONSTRAINTS"));
        const auto result = runTableTask(p_, drop, token);
        QVERIFY2(result.applied, qPrintable(result.error));
        QVERIFY(execute("INSERT INTO NAVIGATION_CHILD_OWNED VALUES(1)").error.isEmpty());
        QVERIFY(execute("DROP TABLE NAVIGATION_CHILD_OWNED PURGE").error.isEmpty());
    }
    void editorParametersBindOracleNamesAndPlSqlInputs() {
        using namespace navidog;
        auto db = connectDatabase(p_);
        auto token = cancellation();
        const auto setup = db->execute("CREATE TABLE BINDING_FIXTURE(A NUMBER, B NUMBER)", {}, token);
        QVERIFY2(setup.error.isEmpty(), qPrintable(setup.error));
        const QString sql =
            "BEGIN INSERT INTO BINDING_FIXTURE(A,B) VALUES(:qty,:QTY); END;\n/\n"
            "SELECT A,B,q'[not :a parameter]' FROM BINDING_FIXTURE WHERE A=:qty";
        const auto plan = inspectQueryParameters(p_.driver, sql, p_.database, p_.user);
        QCOMPARE(plan.parameters.size(), 1);
        QCOMPARE(plan.parameters.front().locations.size(), 3);
        QueryExecutionOptions options;
        options.sessionId = "owned-oracle-bindings";
        options.bindings = bindQueryParameters(plan, {qlonglong(49)});
        QueryService service;
        QSignalSpy completed(&service, &QueryService::completed);
        QVERIFY(service.run(p_, sql, {}, options));
        QVERIFY(completed.wait(10000));
        const auto result = qvariant_cast<QueryOutcome>(completed.takeFirst()[0]).result;
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QCOMPARE(result.rows.size(), 1);
        QCOMPARE(result.rows[0][0].toInt(), 49);
        QCOMPARE(result.rows[0][1].toInt(), 49);
        QCOMPARE(result.rows[0][2].toString(), QString("not :a parameter"));
    }
    void rowPatternMatchesPreserveNativeRowsAndTypes(){try{
        using namespace navidog;
        using namespace navidog::sql::compiler;
        using namespace navidog::sql::optimizer;
        auto db=connectDatabase(p_);
        auto token=cancellation();
        db->setAutoCommit(true);
        const auto run=[&](const std::string &sql) {
            const auto output=db->execute(QString::fromStdString(sql),{},token);
            if (!output.error.isEmpty()) throw std::runtime_error(output.error.toStdString());
            return output;
        };
        run("CREATE TABLE ROW_PATTERN_OWNED (ID NUMBER(9) PRIMARY KEY, G NUMBER(9), V NUMBER(9))");
        run("INSERT ALL INTO ROW_PATTERN_OWNED VALUES (1,1,7) INTO ROW_PATTERN_OWNED VALUES (2,1,8) "
            "INTO ROW_PATTERN_OWNED VALUES (3,1,NULL) INTO ROW_PATTERN_OWNED VALUES (4,1,9) "
            "INTO ROW_PATTERN_OWNED VALUES (5,1,-1) INTO ROW_PATTERN_OWNED VALUES (6,2,5) "
            "INTO ROW_PATTERN_OWNED VALUES (7,2,7) INTO ROW_PATTERN_OWNED VALUES (8,2,4) "
            "INTO ROW_PATTERN_OWNED VALUES (9,2,-1) SELECT 1 FROM dual");
        NameResolutionContext names{p_.database.toStdString(),p_.user.toStdString(),Dialect::Oracle};
        MemoryCatalog catalog;
        navidog::sql::compiler::TableDefinition table;
        table.database=names.database;
        table.schema=names.schema;
        table.name="ROW_PATTERN_OWNED";
        const auto type=std::make_shared<const SqlType>(categoryType(ValueType::Decimal));
        table.columns={{"ID",ValueType::Decimal,type,true},{"G",ValueType::Decimal,type},{"V",ValueType::Decimal,type}};
        catalog.tables.push_back(std::move(table));
        const std::string query="SELECT m.g,m.n FROM ROW_PATTERN_OWNED MATCH_RECOGNIZE ("
            "PARTITION BY g ORDER BY id MEASURES COUNT(*) AS n ONE ROW PER MATCH "
            "AFTER MATCH SKIP PAST LAST ROW PATTERN (A+) DEFINE A AS A.v > 0) m ORDER BY 1,2";
        const auto model=compile(names.dialect,query,{},&catalog,names);
        QVERIFY2(model->ok(),model->diagnostics.empty()?query.c_str():model->diagnostics.front().message.c_str());
        MemoryStatistics statistics;
        TableStatistics measured;
        measured.database=names.database;
        measured.schema=names.schema;
        measured.name="ROW_PATTERN_OWNED";
        measured.rows=9;
        statistics.tables.push_back(std::move(measured));
        const auto optimized=optimize(model->model,&statistics);
        QVERIFY2(optimized.ok(),optimized.diagnostics.empty()?"missing Match plan":optimized.diagnostics.front().message.c_str());
        QVERIFY(std::any_of(optimized.statistics.begin(),optimized.statistics.end(),[](const auto &entry) {
            return entry.name=="ROW_PATTERN_OWNED" && entry.rows==9;
        }));
        QVERIFY(std::any_of(optimized.best.nodes.begin(),optimized.best.nodes.end(),[](const auto &node) {
            return node.kind==PhysicalKind::Match;
        }));
        const auto generated=generateSql(model->model,names.dialect);
        QVERIFY2(generated.ok(),generated.diagnostics.empty()?query.c_str():generated.diagnostics.front().message.c_str());
        auto emitted=generated.sql;
        if (!emitted.empty() && emitted.back()==';') emitted.pop_back();
        const auto native=run(query),roundTrip=run(emitted);
        QCOMPARE(roundTrip.rows,native.rows);
        QCOMPARE(roundTrip.columns,native.columns);
        QCOMPARE(roundTrip.columnTypes,native.columnTypes);
        QCOMPARE(native.rows.size(),qsizetype(3));
        QCOMPARE(native.rows[0][1].toInt(),1);
        QCOMPARE(native.rows[1][1].toInt(),2);
        QCOMPARE(native.rows[2][1].toInt(),3);
        auto invalid=query;
        invalid.replace(invalid.find("A.v"),3,"B.v");
        QVERIFY(!compile(names.dialect,invalid,{},&catalog,names)->ok());
        run("DROP TABLE ROW_PATTERN_OWNED PURGE");
    }catch(const std::exception &e){QFAIL(e.what());}}
    void querySchemaContextChangesNameResolutionWithoutChangingLogin(){try{
        using namespace navidog;auto db=connectDatabase(p_);auto setup=db->execute("CREATE TABLE QUERY_CTX_TX(n NUMBER)",{},cancellation());QVERIFY2(setup.error.isEmpty(),qPrintable(setup.error));QueryService service;QSignalSpy done(&service,&QueryService::completed);QueryExecutionOptions options;options.sessionId="owned-oracle-context";options.schema="NAVIDOG_NAMESPACE_ADMIN";auto run=[&](QString sql){if(!service.run(p_,sql,{},options) || !done.wait(10000))throw std::runtime_error("Oracle context query timed out");return qvariant_cast<QueryOutcome>(done.takeFirst()[0]);};
        auto result=run("SELECT SYS_CONTEXT('USERENV','CURRENT_SCHEMA'),USER FROM dual");QVERIFY2(result.result.error.isEmpty(),qPrintable(result.result.error));QCOMPARE(result.result.rows[0][0].toString(),QString("NAVIDOG_NAMESPACE_ADMIN"));QCOMPARE(result.result.rows[0][1].toString(),p_.user);options.autoCommit=false;result=run("INSERT INTO NAVIDOG_OWNED.QUERY_CTX_TX VALUES(1)");QVERIFY2(result.result.error.isEmpty(),qPrintable(result.result.error));QCOMPARE(result.transactionState,TransactionState::Active);options.schema=p_.user;result=run("SELECT 1 FROM dual");QVERIFY(result.result.error.contains("先提交"));QCOMPARE(result.transactionState,TransactionState::Active);options.schema="NAVIDOG_NAMESPACE_ADMIN";options.transaction=TransactionAction::Rollback;result=run({});QCOMPARE(result.transactionState,TransactionState::Idle);options.autoCommit=true;options.transaction=TransactionAction::None;options.schema=p_.user;result=run("SELECT SYS_CONTEXT('USERENV','CURRENT_SCHEMA') FROM dual");QVERIFY2(result.result.error.isEmpty(),qPrintable(result.result.error));QCOMPARE(result.result.rows[0][0].toString(),p_.user);options.schema.clear();result=run("SELECT SYS_CONTEXT('USERENV','CURRENT_SCHEMA') FROM dual");QVERIFY2(result.result.error.isEmpty(),qPrintable(result.result.error));QCOMPARE(result.result.rows[0][0].toString(),p_.user);
    }catch(const std::exception& e){QFAIL(e.what());}}
    void createUsersWithQuotasAndReportPartialGrants(){try{
        using namespace navidog;auto admin=p_;admin.id+="-admin";admin.user="NAVIDOG_NAMESPACE_ADMIN";admin.password=adminPassword_;auto token=cancellation();
        auto options=loadNamespaceOptions(admin,NamespaceKind::Schema,token);QVERIFY2(options.error.isEmpty(),qPrintable(options.error));QVERIFY2(options.tablespaces.contains("NAVIDOG_DATA"),qPrintable("Visible permanent tablespaces: "+options.tablespaces.join(", ")));QVERIFY(options.temporaryTablespaces.contains("TEMP"));
        NamespaceDraft d;d.kind=NamespaceKind::Schema;d.name="USER_CREATED_OWNED";d.password="N9_"+QUuid::createUuid().toString(QUuid::Id128).left(16);d.defaultTablespace="NAVIDOG_DATA";d.temporaryTablespace="TEMP";d.quotaMiB=5;
        auto result=createNamespace(admin,d,token);QVERIFY2(result.applied,qPrintable(result.error));QVERIFY(!result.partial);auto user=p_;user.id+="-created";user.user=d.name;user.password=d.password;auto login=connectDatabase(user);QCOMPARE(login->execute("SELECT USER FROM dual",{},token).rows[0][0].toString(),d.name);login.reset();
        auto db=connectDatabase(admin);auto row=db->executeBound("SELECT default_tablespace,temporary_tablespace,account_status FROM dba_users WHERE username=:1",{d.name},{},token).rows[0];QCOMPARE(row[0].toString(),QString("NAVIDOG_DATA"));QCOMPARE(row[1].toString(),QString("TEMP"));QCOMPARE(row[2].toString(),QString("OPEN"));QCOMPARE(db->executeBound("SELECT max_bytes FROM dba_ts_quotas WHERE username=:1 AND tablespace_name='NAVIDOG_DATA'",{d.name},{},token).rows[0][0].toLongLong(),5LL*1024*1024);
        result=createNamespace(admin,d,token);QVERIFY(!result.applied);QVERIFY(!result.partial);QVERIFY(!result.error.contains(d.password));
        d.name="USER_LOCKED_OWNED";d.grantSession=false;d.accountLocked=true;result=createNamespace(admin,d,token);QVERIFY2(result.applied,qPrintable(result.error));QCOMPARE(db->executeBound("SELECT account_status FROM dba_users WHERE username=:1",{d.name},{},token).rows[0][0].toString(),QString("LOCKED"));
        // This fixture may CREATE USER but has no ADMIN OPTION for CREATE SESSION.
        d.name="USER_PARTIAL_OWNED";d.grantSession=true;result=createNamespace(p_,d,token);QVERIFY(!result.applied);QVERIFY(result.partial);QVERIFY(result.error.contains("用户已创建"));QVERIFY(!result.error.contains(d.password));QCOMPARE(db->executeBound("SELECT count(*) FROM all_users WHERE username=:1",{d.name},{},token).rows[0][0].toInt(),1);
    }catch(const std::exception& e){QFAIL(e.what());}}
    void namespaceDropPreservesNonemptyOracleSchemas(){try {
        using namespace navidog;
        QVERIFY(sqlPlus("ALTER SESSION SET CONTAINER=FREEPDB1;\n"
                        "GRANT DROP USER TO NAVIDOG_NAMESPACE_ADMIN;\n"
                        "CREATE USER NAVIDOG_DROP_CASE NO AUTHENTICATION;\n"
                        "CREATE TABLE NAVIDOG_DROP_CASE.retained(id NUMBER);"));
        auto admin=p_;
        admin.id+="-drop";
        admin.user="NAVIDOG_NAMESPACE_ADMIN";
        admin.password=adminPassword_;
        const QString schema="NAVIDOG_DROP_CASE";
        const auto preview=dropNamespaceSql(admin,NamespaceKind::Schema,schema);
        QCOMPARE(preview,QString("DROP USER \"NAVIDOG_DROP_CASE\";"));

        QueryService service;
        QSignalSpy done(&service,&QueryService::namespaceCompleted);
        auto request=[&](const QString &id) {
            if (!service.dropNamespace(admin,NamespaceKind::Schema,schema,id) || !done.wait(10000))
                throw std::runtime_error("Oracle fixture: namespace operation timed out");
            return done.takeFirst().at(1).value<NamespaceResult>();
        };
        const auto refused=request("owned-drop-nonempty");
        QVERIFY(!refused.applied);
        QVERIFY2(refused.error.contains("ORA-01922"),qPrintable(refused.error));
        QVERIFY(sqlPlus("ALTER SESSION SET CONTAINER=FREEPDB1;\n"
                        "SELECT COUNT(*) FROM NAVIDOG_DROP_CASE.retained;\n"
                        "DROP TABLE NAVIDOG_DROP_CASE.retained PURGE;"));
        const auto removed=request("owned-drop-empty");
        QVERIFY2(removed.applied,qPrintable(removed.error));
        const auto token=cancellation();
        auto database=connectDatabase(admin);
        const auto users=database->executeBound("SELECT COUNT(*) FROM all_users WHERE username=:1",
                                                {schema},{},token);
        QVERIFY2(users.error.isEmpty(),qPrintable(users.error));
        QCOMPARE(users.rows.front().front().toInt(),0);
    }catch(const std::exception &e){QFAIL(e.what());}}
    void nativeParametersAndTransactions(){try{
        using namespace navidog;auto db=connectDatabase(p_);auto token=cancellation();auto r=db->executeBound("SELECT :1 AS txt,:2 AS binary_value,:3 AS null_value FROM dual",{QString("中文 ' 参数"),QByteArray::fromHex("0001ff"),QVariant{}},{},token);QCOMPARE(r.rows[0][0].toString(),QString("中文 ' 参数"));QCOMPARE(r.rows[0][1].toByteArray(),QByteArray::fromHex("0001ff"));QVERIFY(!r.rows[0][2].isValid());
        db->execute("CREATE TABLE ROW_OWNED(ID NUMBER PRIMARY KEY,LABEL VARCHAR2(200),PAYLOAD BLOB,NOTE CLOB)",{},token);r=db->executeBound("INSERT INTO ROW_OWNED(ID,LABEL,PAYLOAD,NOTE) VALUES(:1,:2,:3,:4)",{1,QString("typed ' \\ value"),QByteArray::fromHex("00ff"),QString("长文本")},{},token);QCOMPARE(r.affectedRows,1);QCOMPARE(db->transactionState(),TransactionState::Active);db->transaction(TransactionAction::Rollback,token);QCOMPARE(db->execute("SELECT count(*) FROM ROW_OWNED",{},token).rows[0][0].toInt(),0);
        db->setAutoCommit(true);r=db->executeBound("INSERT INTO ROW_OWNED(ID,LABEL) VALUES(:1,:2)",{1,"committed"},{},token);QCOMPARE(r.affectedRows,1);auto other=connectDatabase(p_);QCOMPARE(other->execute("SELECT count(*) FROM ROW_OWNED",{},token).rows[0][0].toInt(),1);
    }catch(const std::exception& e){QFAIL(e.what());}}
    void queryTypesAreNativeAndAvailableWithoutRows(){try{
        auto db=navidog::connectDatabase(p_);auto result=db->execute("SELECT CAST(NULL AS VARCHAR2(13 CHAR)),CAST(NULL AS NUMBER(8,2)),CAST(NULL AS RAW(4)) FROM dual WHERE 1=0",{},navidog::cancellation());QVERIFY(result.rows.isEmpty());QCOMPARE(result.columnTypes,QStringList({"VARCHAR2(13)","NUMBER(8,2)","RAW(4)"}));
    }catch(const std::exception& e){QFAIL(e.what());}}
    void editableDataPagesPreserveDatesLobsAndRollbackConflicts(){try{
        using namespace navidog;auto profile=p_;profile.advanced.initialSql="ALTER SESSION SET NLS_DATE_FORMAT='YYYY'; ALTER SESSION SET NLS_TIMESTAMP_FORMAT='YYYY';";auto db=connectDatabase(profile);auto token=cancellation();db->setAutoCommit(true);
        db->execute("CREATE TABLE DATA_OWNED(ID NUMBER GENERATED ALWAYS AS IDENTITY PRIMARY KEY,LABEL VARCHAR2(100) UNIQUE,NOTE CLOB,PAYLOAD BLOB,HAPPENED DATE,STAMP TIMESTAMP(9),CALCULATED NUMBER GENERATED ALWAYS AS (ID+10) VIRTUAL)",{},token);
        DataPageRequest request;request.node.kind="table";request.node.schema=profile.user;request.node.object=request.node.name="DATA_OWNED";request.pageSize=1;
        auto page=readDataPage(profile,request,token);QVERIFY2(page.error.isEmpty(),qPrintable(page.error));QVERIFY(page.editable);QVERIFY(!page.schema.columns[0].protectedReason.isEmpty());QVERIFY(!page.schema.columns[6].protectedReason.isEmpty());
        DataRowChange insert;insert.state=DataRowState::Inserted;insert.values.resize(7);insert.values[1]="first";insert.values[2]=QString("中文备注");insert.values[3]=QByteArray::fromHex("00ff");insert.values[4]="2024-05-06 12:34:56";insert.values[5]="2024-05-06 12:34:56.123456789";insert.touched={1,2,3,4,5};
        auto saved=commitDataChanges(profile,page.schema,{insert},token);QVERIFY2(saved.error.isEmpty(),qPrintable(saved.error));QCOMPARE(saved.inserted,1);
        page=readDataPage(profile,request,token);QVERIFY2(page.error.isEmpty(),qPrintable(page.error));QCOMPARE(page.result.rows[0][2].toString(),QString("中文备注"));QCOMPARE(page.result.rows[0][3].toByteArray(),QByteArray::fromHex("00ff"));QCOMPARE(page.result.rows[0][4].toString(),QString("2024-05-06 12:34:56"));QCOMPARE(page.result.rows[0][5].toString(),QString("2024-05-06 12:34:56.123456789"));
        auto first=page.result.rows[0];insert.values[1]="second";saved=commitDataChanges(profile,page.schema,{insert},token);QVERIFY2(saved.error.isEmpty(),qPrintable(saved.error));request.afterKey={first[0]};page=readDataPage(profile,request,token);QVERIFY2(page.error.isEmpty(),qPrintable(page.error));QVERIFY(page.keyset);QCOMPARE(page.result.rows[0][1].toString(),QString("second"));
        request.afterKey.clear();request.offset=1;page=readDataPage(profile,request,token);QVERIFY2(page.error.isEmpty(),qPrintable(page.error));QCOMPARE(page.result.columns.size(),7);QCOMPARE(page.result.rows[0][1].toString(),QString("second"));
        request.offset=0;request.filter=DataFilter::Contains;request.filterColumn=1;request.filterValue="fir";page=readDataPage(profile,request,token);QVERIFY2(page.error.isEmpty(),qPrintable(page.error));QCOMPARE(page.result.rows.size(),1);
        request.filter=DataFilter::None;page=readDataPage(profile,request,token);DataRowChange change;change.state=DataRowState::Modified;change.original=change.values=page.result.rows[0];change.values[1]="updated";change.touched={1};saved=commitDataChanges(profile,page.schema,{change},token);QVERIFY2(saved.error.isEmpty(),qPrintable(saved.error));QCOMPARE(saved.updated,1);
        saved=commitDataChanges(profile,page.schema,{change},token);QVERIFY(saved.error.contains("其他会话"));QVERIFY(saved.rolledBack);
        page=readDataPage(profile,request,token);change.original=change.values=page.result.rows[0];change.values[1]="must rollback";insert.values[1]="second";saved=commitDataChanges(profile,page.schema,{change,insert},token);QVERIFY(!saved.error.isEmpty());QVERIFY(saved.rolledBack);page=readDataPage(profile,request,token);QCOMPARE(page.result.rows[0][1].toString(),QString("updated"));
        auto locker=connectDatabase(profile);locker->execute("SELECT ID FROM DATA_OWNED WHERE LABEL='updated' FOR UPDATE",{},token);change.original=change.values=page.result.rows[0];change.values[1]="locked";QElapsedTimer timer;timer.start();saved=commitDataChanges(profile,page.schema,{change},token);QVERIFY(!saved.error.isEmpty());QVERIFY(saved.rolledBack);QVERIFY(timer.elapsed()<3000);locker->transaction(TransactionAction::Rollback,token);
        change.state=DataRowState::Deleted;change.touched.clear();saved=commitDataChanges(profile,page.schema,{change},token);QVERIFY2(saved.error.isEmpty(),qPrintable(saved.error));QCOMPARE(saved.deleted,1);
        DataRowChange defaults;defaults.state=DataRowState::Inserted;defaults.values.resize(7);saved=commitDataChanges(profile,page.schema,{defaults},token);QVERIFY2(saved.error.isEmpty(),qPrintable(saved.error));QCOMPARE(saved.inserted,1);
    }catch(const std::exception& e){QFAIL(e.what());}}
    void tableDesignerAndMetadata(){try{
        using namespace navidog;CatalogNode node;node.kind="table";node.schema=p_.user;node.object=node.name="DESIGN_OWNED";TableDefinition empty,d;d.node=node;TableColumn id;id.name="ID";id.type="NUMBER";id.primaryKey=1;id.nullable=false;d.columns<<id;TableColumn value;value.name="LABEL";value.type="VARCHAR2(50)";value.comment="说明";d.columns<<value;d.comment="自有测试表";TableObject index;index.name="DESIGN_IDX_OWNED";index.expression="LABEL";d.objects<<index;TableObject check;check.kind=TableObjectKind::Check;check.name="DESIGN_CHECK_OWNED";check.expression="ID>0";d.objects<<check;
        auto result=applyTableChanges(p_,empty,d,cancellation());QVERIFY2(result.error.isEmpty(),qPrintable(result.error));QVERIFY2(result.refreshError.isEmpty(),qPrintable(result.refreshError));QCOMPARE(result.definition.columns.size(),2);QCOMPARE(result.definition.comment,d.comment);auto before=result.definition;auto after=before;TableColumn extra;extra.name="NOTE";extra.type="VARCHAR2(100)";after.columns<<extra;result=applyTableChanges(p_,before,after,cancellation());QVERIFY2(result.error.isEmpty(),qPrintable(result.error));QCOMPARE(result.definition.columns.size(),3);
    }catch(const std::exception& e){QFAIL(e.what());}}
    void routineDefinitionCompilationAndImplicitOutputs(){try{
        using namespace navidog;CatalogNode node;node.kind="function";node.schema=p_.user;node.object=node.name="FUNCTION_OWNED";SourceDefinition empty;auto result=applySourceChanges(p_,empty,node,sourceTemplate(p_,node),false,cancellation());QVERIFY2(result.applied,qPrintable(result.error));QVERIFY2(result.refreshError.isEmpty(),qPrintable(result.refreshError));QVERIFY2(result.warning.isEmpty(),qPrintable(result.warning));auto db=connectDatabase(p_);QCOMPARE(db->execute("SELECT FUNCTION_OWNED(8) FROM dual",{},cancellation()).rows[0][0].toInt(),8);
        auto before=result.definition;auto sql=before.sql;sql.replace("RETURN p_value;","RETURN p_value+1;");result=applySourceChanges(p_,before,node,sql,false,cancellation());QVERIFY2(result.applied,qPrintable(result.error));QVERIFY2(result.warning.isEmpty(),qPrintable(result.warning));QCOMPARE(db->execute("SELECT FUNCTION_OWNED(8) FROM dual",{},cancellation()).rows[0][0].toInt(),9);
        node.kind="procedure";node.object=node.name="OUTPUT_OWNED";auto create="CREATE PROCEDURE "+quoteIdentifier(p_.user,p_.driver)+".OUTPUT_OWNED(P_INPUT IN NUMBER,P_OUTPUT OUT NUMBER) AS BEGIN P_OUTPUT:=NVL(P_INPUT,0)+1; END;";result=applySourceChanges(p_,empty,node,create,false,cancellation());QVERIFY2(result.applied,qPrintable(result.error));QVERIFY2(result.warning.isEmpty(),qPrintable(result.warning));auto call=sourceCallSql(p_,result.definition);QueryService service;QSignalSpy done(&service,&QueryService::completed);QVERIFY(service.run(p_,call));QVERIFY(done.wait(5000));auto outcome=qvariant_cast<QueryOutcome>(done.takeFirst()[0]);QVERIFY2(outcome.result.error.isEmpty(),qPrintable(outcome.result.error));QVERIFY(outcome.results.size()>=2);QCOMPARE(outcome.results[1].rows[0][0].toInt(),1);
    }catch(const std::exception& e){QFAIL(e.what());}}
    void explainPreservesOriginalTransactionsAndNeverRunsDelete(){try{
        using namespace navidog;auto db=connectDatabase(p_);auto token=cancellation();db->setAutoCommit(true);db->execute("CREATE TABLE PLAN_OWNED(ID NUMBER PRIMARY KEY)",{},token);db->execute("INSERT INTO PLAN_OWNED VALUES(1)",{},token);
        QueryService service;QSignalSpy done(&service,&QueryService::completed);QueryExecutionOptions options;options.sessionId="owned-plan-transaction";options.autoCommit=false;auto run=[&](QString text){if(!service.run(p_,text,{},options) || !done.wait(5000))throw std::runtime_error("plan test timed out");return qvariant_cast<QueryOutcome>(done.takeFirst()[0]);};
        auto result=run("INSERT INTO PLAN_OWNED VALUES(2)");QVERIFY2(result.result.error.isEmpty(),qPrintable(result.result.error));QCOMPARE(result.transactionState,TransactionState::Active);options.explain=true;result=run("DELETE FROM PLAN_OWNED WHERE ID=1");QVERIFY(result.explained);QVERIFY2(result.result.error.isEmpty(),qPrintable(result.result.error));QVERIFY(!result.result.rows.isEmpty());QCOMPARE(result.transactionState,TransactionState::Active);QCOMPARE(db->execute("SELECT count(*) FROM PLAN_OWNED",{},token).rows[0][0].toInt(),1);
        options.explain=false;options.transaction=TransactionAction::Rollback;result=run({});QCOMPARE(result.transactionState,TransactionState::Idle);QCOMPARE(db->execute("SELECT count(*) FROM PLAN_OWNED",{},token).rows[0][0].toInt(),1);
    }catch(const std::exception& e){QFAIL(e.what());}}
    void parallelQueriesUseThreadOwnedOciSessions(){try{
        using namespace navidog;QueryService service;QSignalSpy done(&service,&QueryService::completed);QueryExecutionOptions first,second;first.sessionId="owned-oracle-slow";second.sessionId="owned-oracle-other";
        QVERIFY(service.run(p_,"BEGIN DBMS_SESSION.SLEEP(20); END;\n/",{},first));QVERIFY(service.run(p_,"BEGIN DBMS_SESSION.SLEEP(0.3); END;\n/\nSELECT 53 FROM dual;",{},second));
        QTimer::singleShot(100,&service,[&]{service.cancelQuery(p_.id,p_.database,first.sessionId);});QTRY_COMPARE_WITH_TIMEOUT(done.count(),2,10000);bool stopped=false,success=false;for(auto event:done){auto result=qvariant_cast<QueryOutcome>(event[0]);if(result.sessionId==first.sessionId){QVERIFY(result.result.cancelled);QVERIFY(result.sessionClosed);stopped=true;}else{QVERIFY2(result.result.error.isEmpty(),qPrintable(result.result.error));QVERIFY(!result.result.cancelled);QCOMPARE(result.result.rows[0][0].toInt(),53);success=true;}}QVERIFY(stopped && success);QCOMPARE(service.sessionCount(),1);
    }catch(const std::exception& e){QFAIL(e.what());}}
    void queryCancellationUsesOciBreak(){try{
        using namespace navidog;QueryService service;QSignalSpy done(&service,&QueryService::completed);
        // Establish the session first, so this exercises OCI cancellation during
        // execution rather than merely cancelling a cold connection attempt.
        QVERIFY(service.run(p_,"SELECT 1 FROM dual"));QVERIFY(done.wait(10000));auto warm=qvariant_cast<QueryOutcome>(done.takeFirst()[0]);QVERIFY2(warm.result.error.isEmpty(),qPrintable(warm.result.error));
        QElapsedTimer elapsed;elapsed.start();QVERIFY(service.run(p_,"BEGIN DBMS_SESSION.SLEEP(30); END;\n/"));QTimer::singleShot(100,&service,&QueryService::cancel);QVERIFY(done.wait(10000));auto outcome=qvariant_cast<QueryOutcome>(done.takeFirst()[0]);QVERIFY(outcome.result.cancelled);QVERIFY(outcome.sessionClosed);QCOMPARE(service.sessionCount(),0);QVERIFY(elapsed.elapsed()<10000);
    }catch(const std::exception& e){QFAIL(e.what());}}
    void cleanupTestCase(){if(container_.isEmpty())return;QProcess remove;remove.start("docker",{"rm","-f",container_});if(!remove.waitForFinished(15000)){remove.kill();remove.waitForFinished(1000);}if(server_.state()!=QProcess::NotRunning && !server_.waitForFinished(3000)){server_.kill();server_.waitForFinished(1000);}adminPassword_.fill(QChar(0));p_.password.fill(QChar(0));}
};
QTEST_GUILESS_MAIN(OracleTest)
#include "oracle_test.moc"
