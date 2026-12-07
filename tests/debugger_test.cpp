#include "quesail/debugger.hpp"
#include "../src/core/intersystems_debugger.hpp"
#include "quesail/jdbc_routine_call.hpp"
#include "quesail/redshift_routines.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include <QJsonDocument>
#include <QFile>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QScopeGuard>
#include <QtTest>
#include <chrono>
#include <future>
#include <mutex>
#include <thread>
using namespace quesail;
namespace {
QueryResult rows(std::initializer_list<QVector<QVariant>> data) {
    QueryResult r;
    for (const auto &row : data)
        r.rows << row;
    return r;
}
class MySqlDebugDatabase final : public Database {
    QStringList& calls_;
    std::mutex& mutex_;
    bool maria_;
public:
    MySqlDebugDatabase(QStringList& calls, std::mutex& mutex, bool maria)
        : calls_(calls), mutex_(mutex), maria_(maria) {}
    QueryResult execute(const QString& sql, QueryLimits, const Cancellation&) override {
        std::lock_guard lock(mutex_);
        calls_ << sql;
        const auto identity = maria_ ? "CONCAT_WS('/',@@hostname,@@port,@@server_id)" : "@@server_uuid";
        if (sql == QString("SELECT DATABASE(), ") + identity) return rows({{"debug_test","fixture-uuid"}});
        if (sql == QString("SELECT CONNECTION_ID(), ") + identity) return rows({{101,"fixture-uuid"}});
        if (sql.startsWith("SELECT event_id, point, payload")) return rows({{0,0,QByteArray{}}});
        if (sql == "SELECT @nd_dbg_return") return rows({{"42.25"}});
        return {};
    }
    QStringList tables() override { return {}; }
    QString serverVersion() override { return maria_ ? "5.5.5-11.4.9-MariaDB" : "8.4.7"; }
};

class YashanDebugDatabase final : public Database {
    QVector<JdbcDebugRequest>& calls_;
public:
    explicit YashanDebugDatabase(QVector<JdbcDebugRequest>& calls) : calls_(calls) {}
    QueryResult execute(const QString& sql, QueryLimits, const Cancellation&) override {
        if (sql == "ALTER SESSION SET CURRENT_SCHEMA = \"APP\"") return {};
        throw std::runtime_error("Unexpected statement in offline Yashan debugger test");
    }
    QueryResult executeBound(const QString& sql, const QVector<QVariant>& bindings, QueryLimits,
                             const Cancellation&) override {
        if (!sql.contains("ALL_SOURCE") || bindings != QVector<QVariant>{"APP","F"})
            throw std::runtime_error("Unexpected metadata scope");
        return rows({{41, 2, "APP", "F", "FUNCTION F RETURN NUMBER AS\nBEGIN\n  RETURN 2;\nEND;", 0}});
    }
    QueryResult transaction(TransactionAction, const Cancellation&) override { return {}; }
    JdbcDebugState jdbcDebug(const JdbcDebugRequest& request, const Cancellation&) override {
        calls_ << request;
        if (request.action == JdbcDebugAction::Inspect || request.action == JdbcDebugAction::Stop ||
            request.action == JdbcDebugAction::Continue) return {};
        return {true,41,0,3,{{"APP","F",3,1}},{{"local","INTEGER","2",false}}};
    }
    QStringList tables() override { return {}; }
    QString serverVersion() override { return "Yashan 23.5 offline fixture"; }
};
class SunDbTraceDatabase final : public Database {
  public:
    QStringList calls;
    int traces = 1;
    bool callFails = false;
    bool badStatus = false;
    QueryResult execute(const QString&, QueryLimits, const Cancellation&) override {
        throw std::runtime_error("trace must use JDBC callable statements");
    }
    QueryResult executeJdbcCall(const QString& sql, const QVector<JdbcCallParameter>& parameters,
                                QueryLimits limits, const Cancellation&, bool collectWarnings) override {
        if (collectWarnings) throw std::runtime_error("SUNDB uses its output package");
        calls << sql;
        if (sql == "{? = CALL \"PUBLIC\".\"TRACE_FN\"()}") {
            if (parameters.size() != 1 || !parameters.front().output)
                throw std::runtime_error("function result must be bound");
            if (callFails)
                throw std::runtime_error("SUNDB routine failed");
            return rows({{42}});
        }
        if (sql == "{CALL DBMS_OUTPUT.GET_LINE(?, ?)}") {
            if (parameters.size() != 2 || parameters[0].type != 12 || parameters[1].type != 4 ||
                limits.maxRows != 1 || !parameters[0].output || !parameters[1].output)
                throw std::runtime_error("malformed trace parameter");
            return badStatus ? rows({{"line",8}}) : traces-- > 0 ? rows({{"line",0}}) : rows({{QVariant{},1}});
        }
        if (sql == "{CALL DBMS_OUTPUT.ENABLE(20000)}" || sql == "{CALL DBMS_OUTPUT.DISABLE()}")
            return {};
        throw std::runtime_error("unexpected callable statement");
    }
    QStringList tables() override { return {}; }
    QString serverVersion() override { return "SUNDB 5 fixture"; }
};
class RedshiftTraceDatabase final : public Database {
  public:
    QStringList statements;
    QString group;
    bool failed = false;
    bool ambiguous = false;
    bool called = false;
    const QString uuid = "c82e6da7-c4ef-43a3-808d-321434a8c4e6";

    QueryResult execute(const QString& sql, QueryLimits limits, const Cancellation& cancel) override {
        return executeBound(sql,{},limits,cancel);
    }
    QueryResult executeBound(const QString& sql, const QVector<QVariant>& bindings,
                             QueryLimits limits, const Cancellation&) override {
        statements << sql;
        if (sql.startsWith("SET query_group TO")) {
            group = sql.section('\'',1,1);
            if (group.size()!=28) throw std::runtime_error("query group exceeds Redshift label limit");
        } else if (sql == "SELECT pg_catalog.pg_backend_pid()") return rows({{21}});
        else if (sql.startsWith("SELECT \"ops\".") || sql.startsWith("CALL \"ops\".")) {
            if (called || bindings != QVector<QVariant>{QString("5")})
                throw std::runtime_error("routine called more than once or with incorrect binding");
            called = true;
            if (failed) throw std::runtime_error("fixture CALL failure");
            return rows({{42}});
        } else if (sql.contains("sys_query_history")) {
            if (bindings != QVector<QVariant>{21,"warehouse",group,failed ? "CALL \"ops\".\"test\"(" :
                "SELECT \"ops\".\"test\"("})
                throw std::runtime_error("query diagnostics narrowed to the wrong invocation");
            auto result = rows({{71,uuid,failed ? "failed" : "success",512,12,500,failed ? "fixture CALL failure" : ""}});
            if (ambiguous) result.rows << result.rows.front();
            return result;
        } else if (sql.contains("sys_procedure_messages")) {
            if (bindings.size()!=2 || bindings.front().toLongLong()!=71 || bindings.back()!=uuid || limits.maxRows!=501)
                throw std::runtime_error("messages must belong to the exact procedure query");
            return rows({{"NOTICE",7,"p_value = 5"}});
        }
        return {};
    }
    QStringList tables() override { return {}; }
    QString serverVersion() override { return "Redshift trace fixture"; }
};
struct Probe {
    QStringList calls;
    int continues = 0;
    bool nullCondition = false;
    bool failAdvance = false;
    bool denied = false;
};
class DebugDatabase final : public Database {
    std::shared_ptr<Probe> p_;

  public:
    explicit DebugDatabase(std::shared_ptr<Probe> p) : p_(std::move(p)) {}
    QueryResult execute(const QString &sql, QueryLimits,
                        const Cancellation &) override {
        p_->calls << sql;
        if (sql.contains("pg_extension"))
            return rows({{"debug_api"}});
        if (sql.startsWith("SHOW shared"))
            return rows({{"plugin_debugger"}});
        if (sql.contains("l.lanname"))
            return p_->denied ? rows({{"plpgsql", "f", "f"}})
                              : rows({{"plpgsql", true, true}});
        if (sql.contains("pg_stat_activity"))
            return rows({{2, 100}});
        if (sql.contains("pldbg_get_proxy_info"))
            return rows({{"PostgreSQL"}});
        if (sql.contains("pldbg_create_listener"))
            return rows({{7}});
        if (sql.contains("pldbg_set_global_breakpoint"))
            return rows({{true}});
        if (sql.contains("pldbg_wait_for_target"))
            return rows({{4242}});
        if (sql.contains("pldbg_") && !sql.contains("(7") &&
            !sql.contains("get_proxy_info") && !sql.contains("create_listener"))
            throw std::runtime_error("PID used instead of listener handle");
        if (sql.contains("pldbg_wait_for_breakpoint"))
            return rows({{101, 4, "demo"}});
        if (sql.contains("pldbg_select_frame"))
            return rows({{101, 4, "demo"}});
        if (sql.contains("pldbg_get_stack"))
            return rows(
                {{0, "demo", 101, 4, "p_value=2"}, {1, "caller", 102, 7, ""}});
        if (sql.contains("pldbg_get_source"))
            return rows({{"\nDECLARE x integer;\nBEGIN\n x := 2;\nEND;"}});
        if (sql.contains("pldbg_get_variables"))
            return rows(
                {{"x", "L", "integer", 2}, {"p_value", "A", "integer", 2}});
        if (sql.contains("pldbg_set_breakpoint") ||
            sql.contains("pldbg_drop_breakpoint") ||
            sql.contains("pldbg_abort_target"))
            return rows({{true}});
        if (sql.contains("pldbg_continue") || sql.contains("pldbg_step")) {
            if (p_->failAdvance) {
                QueryResult r;
                r.error = "runtime failure";
                return r;
            }
            ++p_->continues;
            return p_->continues < 3
                       ? rows({{101, 4, "demo"}})
                       : rows({{QVariant{}, QVariant{}, QVariant{}}});
        }
        if (sql.startsWith("SELECT (CASE"))
            return rows({{p_->nullCondition ? 0 : 1}});
        return {};
    }
    QStringList tables() override { return {}; }
    QString serverVersion() override { return "test"; }
};
struct NativeProbe {
    std::mutex callsMutex;
    QStringList calls;
    bool oracle = true;
    bool badAttach = false;
    bool startupRace = false;
    int attachAttempts = 0;
    bool missingEndEvent = false, targetError = false;
    std::atomic_bool targetFinished{false};
};
class NativeDebugDatabase final : public Database {
    std::shared_ptr<NativeProbe> p_;

  public:
    explicit NativeDebugDatabase(std::shared_ptr<NativeProbe> p)
        : p_(std::move(p)) {}
    QueryResult execute(const QString &sql, QueryLimits,
                        const Cancellation &cancel) override {
        {
            std::lock_guard<std::mutex> lock(p_->callsMutex);
            p_->calls << sql;
        }
        if (sql == "OWNED_WAIT") {
            const auto until =
                std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (!cancel->load() && std::chrono::steady_clock::now() < until)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            QueryResult result;
            result.cancelled = cancel->load();
            return result;
        }
        if (sql == "OWNED_DEBUG_SQL") {
            const auto until =
                std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (!p_->targetFinished.load() && !cancel->load() &&
                   std::chrono::steady_clock::now() < until)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            QueryResult result;
            if (p_->targetError)
                result.error = "owned runtime failure";
            return result;
        }
        if (p_->missingEndEvent && (sql.contains("DBMS_DEBUG.CONTINUE") ||
                                    sql.contains("dbe_pldebugger.continue"))) {
            p_->targetFinished.store(true);
            const auto until =
                std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (!cancel->load() && std::chrono::steady_clock::now() < until)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            QueryResult result;
            result.cancelled = cancel->load();
            return result;
        }
        if (p_->oracle) {
            if (sql.contains("INITIALIZE"))
                return rows({{"owned-debug-id"}});
            if (sql.contains("session_privs"))
                return rows(
                    {{"DEBUG CONNECT SESSION"}, {"DEBUG ANY PROCEDURE"}});
            if (sql.contains("all_plsql_object_settings"))
                return rows({{"TRUE"}});
            if (sql.startsWith("SELECT status FROM sys.all_objects"))
                return rows({{"VALID"}});
            if (sql.contains("OPEN c FOR SELECT 1 FROM dual")) {
                QueryResult response, result = rows({{1}});
                result.columns = {"probe"};
                response.moreResults << std::move(result);
                return response;
            }
            if (sql == "SELECT USER FROM dual")
                return rows({{"OWNER"}});
            if (sql.contains("all_tab_privs"))
                return rows({{"DEBUG"}, {"EXECUTE"}});
            if (sql.contains("PROBE_VERSION"))
                return rows({{2, 4}});
            if (sql.contains("product_component_version"))
                return rows({{"19.0.0.0"}});
            if (sql.contains("SET_BREAKPOINT"))
                return rows({{0, 8}});
            if (sql.contains("SYNCHRONIZE"))
                return rows({{0, 4, 0, 1, "OWNER", "demo", 0}});
            if (sql.contains("PRINT_BACKTRACE"))
                return rows({{1}, {"OWNER"}, {"demo"}, {4}});
            if (sql.contains("all_source"))
                return rows({{"PROCEDURE demo IS\n"},
                             {" x NUMBER;\n"},
                             {"BEGIN\n"},
                             {" x := 2;\n"},
                             {"END;\n"}});
            if (sql.contains("GET_VALUE"))
                return rows({{0, "1", 0}});
            if (sql.contains("CONTINUE"))
                return rows({{0, 0, 1, 0, "OWNER", "demo", 0}});
            if (sql.contains("DELETE_BREAKPOINT"))
                return rows({{0}});
        } else {
            if (sql.contains("p.proname FROM pg_proc")) {
                QueryResult r;
                for (const auto &name : QStringList{
                         "turn_on", "attach", "next", "step", "continue",
                         "abort", "info_locals", "backtrace", "info_code",
                         "add_breakpoint", "delete_breakpoint", "finish"})
                    r.rows << QVector<QVariant>{name};
                return r;
            }
            if (sql.contains("pg_roles"))
                return rows({{"t"}});
            if (sql.contains("dbe_pldebugger.turn_on"))
                return rows({{"datanode", 0}});
            if (sql.contains("dbe_pldebugger.attach")) {
                ++p_->attachAttempts;
                if (p_->startupRace && p_->attachAttempts == 1)
                    throw std::runtime_error(
                        "procedure is not running in expected way.");
                if (p_->badAttach)
                    throw std::runtime_error("owned attach failure");
                return rows({{101, "demo", 4, "x := 1"}});
            }
            if (sql.contains("dbe_pldebugger.backtrace"))
                return rows({{0, "demo", 4, "x := 1", 101}});
            if (sql.contains("dbe_pldebugger.info_locals"))
                return rows({{"x", "integer", "1", "", false}});
            if (sql.contains("dbe_pldebugger.info_code"))
                return rows({{1, "BEGIN", false},
                             {2, "", false},
                             {3, "", false},
                             {4, "x := 1;", true},
                             {5, "END;", false}});
            if (sql.contains("dbe_pldebugger.add_breakpoint"))
                return rows({{9}});
            if (sql.contains("dbe_pldebugger.continue") ||
                sql.contains("dbe_pldebugger.finish"))
                return rows({{101, "demo", 0, "[EXECUTION FINISHED]"}});
            if (sql.contains("dbe_pldebugger.abort"))
                return rows({{true}});
        }
        return {};
    }
    QStringList tables() override { return {}; }
    QString serverVersion() override { return "fixture"; }
};
ConnectionProfile pg() {
    ConnectionProfile p;
    p.driver = DatabaseKind::PostgreSQL;
    p.version = DatabaseVersion::Auto;
    p.credentialSource = CredentialSource::Passwordless;
    p.database = "quesail_debugger_test";
    return p;
}
CatalogNode node() {
    CatalogNode n;
    n.kind = "function";
    n.object = n.name = "demo";
    n.schema = "public";
    n.key = "101";
    return n;
}
DebugStart attached() {
    DebugStart s;
    s.definition.node = node();
    s.definition.exists = true;
    s.inContext = true;
    return s;
}
} // namespace
class DebuggerTest : public QObject {
    Q_OBJECT
  private slots:
    void atelierDebugFramesHandleFragmentedAndCombinedPackets() {
        const auto frame=[](QByteArray xml) {
            const auto data=xml.toBase64();
            return QByteArray::number(data.size())+"|"+data;
        };
        const QByteArray init("<init><engine>Atelier</engine></init>");
        const QByteArray value("<response command=\"status\" transaction_id=\"1\" status=\"break\"/>");
        const auto first=frame(init);
        const auto second=frame(value);
        AtelierDebugFrames frames;
        QVERIFY(frames.push(first.left(1)).isEmpty());
        QVERIFY(frames.push(first.mid(1,6)).isEmpty());
        QCOMPARE(frames.push(first.mid(7)+second.left(4)),QVector<QByteArray>{init});
        QCOMPARE(frames.push(second.mid(4)),QVector<QByteArray>{value});
        QCOMPARE(frames.push(first+second),(QVector<QByteArray>{init,value}));
        QVERIFY_EXCEPTION_THROWN(AtelierDebugFrames{}.push("99999999|"),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(AtelierDebugFrames{}.push("-7|"),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(AtelierDebugFrames{}.push("4|####"),std::runtime_error);
    }
    void atelierDebugInvocationKeepsArgumentsInsideSelectedMethod() {
        SourceDefinition source;
        source.creationContext={{"className","App.Example"},{"memberName","Proc"},{"sourceFormat","iris-body"}};
        CatalogNode n;
        n.name="ID";n.detail="IN INTEGER";source.parameters<<n;
        n.name="Value";n.detail="IN VARCHAR";source.parameters<<n;
        n.name="RETURN";n.detail="RETURN INTEGER";source.parameters<<n;
        const auto exact=interSystemsDebugInvocation(source,{"-15.7","x\") do ##class(Other.Target).Method()"});
        QCOMPARE(exact,QString("##class(App.Example).Proc(-15.7,\"x\"\") do ##class(Other.Target).Method()\")"));
        QVERIFY_EXCEPTION_THROWN(interSystemsDebugInvocation(source,{"1"}),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(interSystemsDebugInvocation(source,{"1","bad\ninput"}),std::runtime_error);
        auto invalid=source;
        invalid.creationContext["memberName"]="Proc()";
        QVERIFY_EXCEPTION_THROWN(interSystemsDebugInvocation(invalid,{"1","text"}),std::runtime_error);
        invalid=source;
        invalid.creationContext["sourceFormat"]="iris-query";
        QVERIFY_EXCEPTION_THROWN(interSystemsDebugInvocation(invalid,{"1","text"}),std::runtime_error);
        invalid=source;
        invalid.parameters[0].detail="INOUT INTEGER";
        QVERIFY_EXCEPTION_THROWN(interSystemsDebugInvocation(invalid,{"1","text"}),std::runtime_error);
        if (!interSystemsDebuggerAvailable()) QSKIP("Qt WebSockets unavailable");
        ConnectionProfile p;
        p.driver=DatabaseKind::Cache;
        p.database="OWNED";
        auto factory=[&](const ConnectionProfile&) -> std::unique_ptr<Database> {
            QTest::qFail("Preflight without Atelier must not open JDBC",__FILE__,__LINE__);
            throw std::runtime_error("JDBC must not be opened");
        };
        DebugSession session(p,factory);
        CatalogNode target;
        target.kind="function";target.database="OWNED";target.schema="SQLUser";target.object="App_Example_Proc";
        const auto capabilities=session.inspect(target,cancellation());
        QCOMPARE(capabilities.backend,DebugBackend::InterSystems);
        QVERIFY(!capabilities.ready);
        QVERIFY(capabilities.checks.size()==1 && capabilities.checks[0].guidance.contains("Atelier"));
        QCOMPARE(debugCapabilities(DatabaseKind::Iris).backend,DebugBackend::InterSystems);
    }
    void oscarDebugUsesTheNativeCatalogAndIsolatesTheTarget() {
        class OscarCatalog final : public Database {
        public:
            bool privileged=true;
            QueryResult execute(const QString& sql,QueryLimits,const Cancellation&) override {
                if (sql.contains("JOIN sys_source"))
                    return rows({{"ECHO",1,"CREATE FUNCTION APP.ECHO(P IN INTEGER) RETURN INTEGER "
                        "AS BEGIN RETURN P; END;",10042}});
                if (sql.contains("FROM SYS_PROC p JOIN SYS_LANGUAGE") && sql.contains("p.oid=10042"))
                    return rows({{"ploscar",privileged}});
                if (sql.contains("LOWER(p.proname) LIKE")) {
                    QueryResult result;
                    for (const auto* api:{"pldbg_create_listener","pldbg_set_global_breakpoint",
                            "pldbg_wait_for_target","pldbg_wait_for_breakpoint","pldbg_abort_target",
                            "pldbg_continue","pldbg_step_into","pldbg_step_over","pldbg_get_stack",
                            "pldbg_select_frame","pldbg_get_variables","pldbg_get_source",
                            "pldbg_set_breakpoint","pldbg_drop_breakpoint"})
                        result.rows.append(QVector<QVariant>{"INFO_SCHEM",QString::fromLatin1(api)});
                    return result;
                }
                if (sql=="SELECT CURRENT_SESSION_ID()") return rows({{51}});
                throw std::runtime_error("Unexpected OSCAR debugger query");
            }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return "7.0.8"; }
        } db;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Oscar;
        CatalogNode node;
        node.kind="function";
        node.schema="APP";
        node.object="ECHO";
        const auto ready=inspectDebugEnvironment(db,profile,node,cancellation());
        QCOMPARE(ready.backend,DebugBackend::Postgres);
        QCOMPARE(ready.apiSchema,QString("INFO_SCHEM"));
        QVERIFY(ready.ready);
        QVERIFY(!ready.context);
        db.privileged=false;
        QVERIFY(!inspectDebugEnvironment(db,profile,node,cancellation()).ready);
    }
    void mysqlFunctionTestCopyPreservesReturnAndCleansTemporaryObjects_data() {
        QTest::addColumn<bool>("maria");
        QTest::newRow("mysql8") << false;
        QTest::newRow("mariadb11") << true;
    }
    void mysqlFunctionTestCopyPreservesReturnAndCleansTemporaryObjects() {
        QFETCH(bool, maria);
        ConnectionProfile profile;
        profile.driver = maria ? DatabaseKind::MariaDB : DatabaseKind::MySQL;
        profile.database = "debug_test";
        QStringList calls;
        std::mutex mutex;
        DebugSession session(profile,[&](const auto&) { return std::make_unique<MySqlDebugDatabase>(calls,mutex,maria); });
        CatalogNode node;
        node.kind = "function";
        node.object = "computed";
        node.database = "sample";
        const auto cancel = cancellation();
        QVERIFY(session.inspect(node,cancel,true).ready);
        DebugStart start;
        start.definition.exists = true;
        start.definition.node = node;
        start.definition.sql =
            "CREATE FUNCTION computed(p INT) RETURNS DECIMAL(9,2) DETERMINISTIC\n"
            "BEGIN\n"
            "  IF p < 0 THEN\n"
            "    RETURN 0;\n"
            "  END IF;\n"
            "  RETURN p + 0.25;\n"
            "END";
        start.mysqlArguments << 42;
        const auto result = session.start(start,{}, {},cancel,cancellation());
        QVERIFY2(result.state == DebugState::Finished,qPrintable(result.error));
        QVERIFY(result.output.contains("42.25"));
        const auto copies = calls.filter(QRegularExpression("^CREATE PROCEDURE .+_copy"));
        QCOMPARE(copies.size(),1);
        const auto& copy = copies.front();
        QVERIFY(copy.contains("OUT `nd_dbg_ret0` DECIMAL(9,2)"));
        QVERIFY(copy.contains("SET `nd_dbg_ret0` = 0; LEAVE `nd_dbg_end0`;"));
        QVERIFY(copy.contains("SET `nd_dbg_ret0` = p + 0.25; LEAVE `nd_dbg_end0`;"));
        QVERIFY(copy.contains("SIGNAL SQLSTATE '2F005'"));
        auto controlFlow = copy;
        // The local parser does not implement CONVERT(... USING ...) in the
        // native variable capture. Check the body with capture calls removed.
        controlFlow.remove(QRegularExpression("CALL `debug_test`\\.`nd_dbg_[a-f0-9]+_hook`\\([^;]+; "));
        QVERIFY(controlFlow != copy);
        const auto parsed = sql::compiler::compileRoutine(sql::compiler::Dialect::MySQL, controlFlow.toStdString());
        const auto diagnostic = [&] {
            if (parsed.diagnostics.empty()) return QString{};
            const auto& issue = parsed.diagnostics.front();
            return QString::fromStdString(issue.message) + " near " +
                QString::fromUtf8(controlFlow.toUtf8().mid(issue.range.begin,100));
        };
        QVERIFY2(parsed.ok(),qPrintable(diagnostic()));
        QCOMPARE(calls.filter(QRegularExpression("^DROP PROCEDURE IF EXISTS ")).size(),2);
        QCOMPARE(calls.filter(QRegularExpression("^DROP TABLE IF EXISTS ")).size(),1);
        QVERIFY(calls.contains("ROLLBACK"));
    }
    void capabilityTiers() {
        QCOMPARE(debugCapabilities(DatabaseKind::MySQL).level,
                 DebugLevel::Assisted);
        QCOMPARE(debugCapabilities(DatabaseKind::SQLServer,
                                   "Microsoft Azure SQL Database")
                     .backend,
                 DebugBackend::None);
        QCOMPARE(debugCapabilities(DatabaseKind::SQLServer).backend,
                 DebugBackend::SqlServerExternal);
        QCOMPARE(debugCapabilities(DatabaseKind::PostgreSQL).level,
                 DebugLevel::Limited);
        QCOMPARE(debugCapabilities(DatabaseKind::Oracle).backend,
                 DebugBackend::Oracle);
        QCOMPARE(debugCapabilities(DatabaseKind::OpenGauss).backend,
                 DebugBackend::OpenGauss);
        QVERIFY(!debugCapabilities(DatabaseKind::OceanBaseOracle).ready);
    }
    void yashanUsesNativeJdbcStartAndStepWithScopedBreakpoints() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::YashanDb;
        QVector<JdbcDebugRequest> calls;
        DebugSession session(profile,[&](const auto&) { return std::make_unique<YashanDebugDatabase>(calls); });
        CatalogNode routine;
        routine.kind = "function";
        routine.schema = "APP";
        routine.object = "F";
        routine.key = "41";
        const auto token = cancellation();
        const auto info = session.inspect(routine,token);
        QVERIFY2(info.ready, qPrintable(info.checks.value(0).guidance));
        DebugStart start;
        start.definition.node = routine;
        CatalogNode parameter;
        parameter.name = "RETURN";
        parameter.detail = "RETURN NUMBER";
        start.definition.parameters << parameter;
        start.invocation = jdbcDebugCallSql(profile.driver,start.definition,{});
        const auto first = session.start(start,{{"F","APP","41","",3},{"other","APP","42","",5}},
                                         {"local","other"},token,cancellation());
        QVERIFY2(first.state == DebugState::Paused,qPrintable(first.error));
        QCOMPARE(calls[1].objectId,qint64(41));
        QCOMPARE(calls[1].version,2);
        QCOMPARE(calls[1].lines,(QVector<int>{3}));
        QCOMPARE(first.watches[0].value,QString("2"));
        QVERIFY(!first.watches[1].error.isEmpty());
        const auto step = session.advance(DebugCommand::StepOver,token);
        QCOMPARE(step.state,DebugState::Paused);
        QCOMPARE(calls[2].action,JdbcDebugAction::StepOver);
        QCOMPARE(session.advance(DebugCommand::Continue,token).state,DebugState::Finished);
        QCOMPARE(calls.back().action,JdbcDebugAction::Stop);
    }
    void assistedDoesNotConnect() {
        ConnectionProfile p;
        p.driver = DatabaseKind::MySQL;
        bool connected = false;
        DebugSession session(p, [&](const auto &) -> std::unique_ptr<Database> {
            connected = true;
            throw std::runtime_error("must not connect");
        });
        auto c = session.inspect(node(), cancellation());
        QVERIFY(!connected);
        QVERIFY(!c.ready);
        QVERIFY(!c.checks.isEmpty());
    }
    void damengDmdbgTransportKeepsCredentialsOffTheCommandLine() {
#ifdef Q_OS_WIN
        QSKIP("The disconnected dmdbg fixture uses a POSIX shell.");
#endif
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile fake(dir.filePath("dmdbg"));
        QVERIFY(fake.open(QIODevice::WriteOnly));
        const QByteArray script = R"DMDBG(#!/bin/sh
[ "$#" -eq 0 ] || exit 4
printf 'dmdbg V8\nDBG> '
IFS= read -r command
[ "$command" = LOGIN ] || exit 5
printf 'server:'
IFS= read -r server
printf 'user name:'
IFS= read -r user
printf 'password:'
IFS= read -r secret
printf 'ssl path:'
IFS= read -r ssl
printf 'ssl password:'
IFS= read -r ssl_password
[ "$server" = example.invalid:5236 ] && [ "$user" = APP ] &&
  [ "$secret" = test-debug-credential ] && [ -z "$ssl" ] && [ -z "$ssl_password" ] || exit 6
printf 'login time used:1(ms)\nDBG> '
i=11
rollback=0
while IFS= read -r command; do
  case "$command" in
    'SQL CALL "APP"."RUN_TEST"();') ;;
    'SQL ROLLBACK;') rollback=1 ;;
    'B APP.RUN_TEST:11') printf 'Breakpoint 1 at APP.RUN_TEST, line 11@{NULL;}\n' ;;
    'R') if [ "$rollback" -eq 1 ]; then printf '0 rows affected\n'; else
        printf 'Breakpoint 1, APP.RUN_TEST line: 11@{NULL;}\n'; fi ;;
    'BT') printf '#0 APP.RUN_TEST() line: %s@{NULL;}\n#1 @dbg_main line: 1@{CALL RUN_TEST();}\n' "$i" ;;
    'UP') printf '#1 @dbg_main line: 1@{CALL RUN_TEST();}\n' ;;
    'DOWN') printf '#0 APP.RUN_TEST() line: %s@{NULL;}\n' "$i" ;;
    'P local_value') printf '$1 = 23\n' ;;
    'N') i=12; printf 'APP.RUN_TEST line: 12@{NULL;}\n' ;;
    'C') printf '1 rows affected\n' ;;
    'KILL') ;;
    'Q') exit 0 ;;
    *) printf 'Unknown command\n' ;;
  esac
  printf 'DBG> '
done
)DMDBG";
        QCOMPARE(fake.write(script),qint64(script.size()));
        fake.close();
        QVERIFY(fake.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
        const auto previous = qgetenv("PATH");
        const auto restore = qScopeGuard([&]{qputenv("PATH",previous);});
        qputenv("PATH",dir.path().toUtf8() + ":" + previous);
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Dameng;
        profile.host="example.invalid";
        profile.port=5236;
        profile.tls=false;
        profile.user="APP";
        profile.password="test-debug-credential";
        bool connected=false;
        DebugSession session(profile,[&](const auto&)->std::unique_ptr<Database>{
            connected=true;
            throw std::runtime_error("Real database factory must remain unused.");
        });
        DebugStart start;
        auto& node=start.definition.node;
        node.kind="procedure";
        node.name=node.object="RUN_TEST";
        node.schema="APP";
        node.key="77";
        start.definition.exists=true;
        start.definition.sql="CREATE PROCEDURE RUN_TEST AS DECLARE local_value INT; BEGIN NULL; END;";
        start.invocation="CALL \"APP\".\"RUN_TEST\"();";
        const auto check=session.inspect(node,cancellation());
        QCOMPARE(check.backend,DebugBackend::Dameng);
        QVERIFY(check.ready);
        DebugBreakpoint point;
        point.line=11;
        point.routine=node.object;
        point.schema=node.schema;
        const QVector<DebugBreakpoint> points{point};
        auto state=session.start(start,points,{"local_value"},cancellation(),cancellation());
        QVERIFY2(state.state==DebugState::Paused,qPrintable(state.error));
        QCOMPARE(state.line,11);
        QCOMPARE(state.frames.size(),2);
        QCOMPARE(state.watches.front().value,QString("23"));
        const auto outer=session.refresh(1,points,{},cancellation());
        QCOMPARE(outer.selectedFrame,1);
        const auto next=session.advance(DebugCommand::StepOver,cancellation());
        QCOMPARE(next.line,12);
        QCOMPARE(session.advance(DebugCommand::Continue,cancellation()).state,DebugState::Finished);
        QVERIFY(!connected);
    }
    void breakpointRoundTrip() {
        DebugBreakpoint b;
        b.routine = "例程";
        b.schema = "public";
        b.key = "100";
        b.line = 12;
        b.hitCount = 3;
        b.hits = 9;
        b.condition = "x > 1";
        b.enabled = false;
        auto restored = debugBreakpointFromJson(debugBreakpointJson(b));
        QCOMPARE(restored.condition, b.condition);
        QCOMPARE(restored.hitCount, 3);
        QCOMPARE(restored.hits, 0);
        QVERIFY(!restored.enabled);
    }
    void outputAndFunctionLimit() {
        auto sql = debugOutputSql(DatabaseKind::MySQL, {"p_value", "v_total"});
        QVERIFY(sql.contains("SELECT"));
        QVERIFY(sql.contains("v_total;"));
        QVERIFY_EXCEPTION_THROWN(
            debugOutputSql(DatabaseKind::MySQL, {"p_value"}, true),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            debugOutputSql(DatabaseKind::MySQL, {"x; DROP TABLE t"}),
            std::runtime_error);
        QVERIFY(
            debugOutputSql(DatabaseKind::SQLServer, {"@x"}).contains("PRINT"));
    }
    void traceIsolationAndEscaping() {
        auto sql =
            debugTraceSql(DatabaseKind::PostgreSQL, "run'1", "x' OR 1=1 --");
        QVERIFY(sql.contains("run''1"));
        QVERIFY(sql.contains("x'' OR 1=1 --"));
        QVERIFY(sql.contains("ORDER BY id LIMIT 1000"));
        for (auto k : {DatabaseKind::MySQL, DatabaseKind::PostgreSQL,
                       DatabaseKind::Oracle, DatabaseKind::SQLServer}) {
            QVERIFY(debugLogTableSql(k).contains("run_id"));
            QVERIFY(
                debugLogInsertSql(k, "r1", "routine",
                                  {k == DatabaseKind::SQLServer ? "@x" : "x"})
                    .contains("variable_value"));
        }
    }
    void splFileTraceUsesNativeStatements() {
        for (auto kind : {DatabaseKind::Informix, DatabaseKind::GBase8s}) {
            QVERIFY(supportsAssistedRoutineDebug(kind));
            QCOMPARE(debugCapabilities(kind).backend, DebugBackend::None);
            QCOMPARE(debugOutputSql(kind, {"v_total"}, true),
                     QString("TRACE 'v_total=';\nTRACE v_total;\n"));
            QVERIFY_EXCEPTION_THROWN(debugOutputSql(kind, {"@bad"}), std::runtime_error);
            const auto variables = discoverDebugVariables(
                "CREATE FUNCTION bill() RETURNING INT;\nDEFINE v_total DECIMAL(10,2);\n"
                "-- DEFINE hidden INT;\nLET v_total = 2;\nEND FUNCTION;",
                kind, 4);
            QCOMPARE(variables.size(), 1);
            QCOMPARE(variables.front().name, QString("v_total"));
        }
        QCOMPARE(splTraceStartSql("/private/team's trace.log"),
                 QString("SET DEBUG FILE TO '/private/team''s trace.log';\nTRACE ON;\n"));
        QVERIFY_EXCEPTION_THROWN(splTraceStartSql("bad\npath"), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(splTraceStartSql(QString(256, 'x')), std::runtime_error);
        SourceDefinition definition;
        definition.exists = true;
        definition.node.kind = "procedure";
        definition.creationContext["language"] = "SPL";
        QVERIFY(canTraceSplDefinition(definition));
        definition.creationContext["language"] = "PL/SQL";
        QVERIFY(!canTraceSplDefinition(definition));
    }
    void sunDbTraceCapturesOutputOnTheCallingSession() {
        using K = DatabaseKind;
        SourceDefinition definition;
        definition.exists = true;
        definition.node.kind = "function";
        definition.node.schema = "PUBLIC";
        definition.node.object = "TRACE_FN";
        CatalogNode returned;
        returned.name = "RETURN";
        returned.detail = "RETURN INTEGER";
        definition.parameters << returned;
        const auto call = jdbcRoutineCall(K::SunDb, definition, {});
        const auto cancel = cancellation();
        for (bool fails : {false, true}) {
            SunDbTraceDatabase database;
            database.callFails = fails;
            const auto result = executeSunDbRoutineTrace(database, call, cancel);
            QCOMPARE(result.error.isEmpty(), !fails);
            QCOMPARE(result.moreResults.size(), 1);
            QCOMPARE(result.moreResults.front().rows.front().front().toString(), QString("line"));
            QCOMPARE(database.calls, QStringList({"{CALL DBMS_OUTPUT.ENABLE(20000)}",
                call.sql, "{CALL DBMS_OUTPUT.GET_LINE(?, ?)}", "{CALL DBMS_OUTPUT.GET_LINE(?, ?)}",
                "{CALL DBMS_OUTPUT.DISABLE()}"}));
        }
        SunDbTraceDatabase bounded;
        bounded.traces = 501;
        const auto result = executeSunDbRoutineTrace(bounded, call, cancel);
        QVERIFY(result.moreResults.front().truncated);
        QCOMPARE(result.moreResults.front().rows.size(), 500);
        SunDbTraceDatabase invalid;
        invalid.badStatus = true;
        const auto malformed = executeSunDbRoutineTrace(invalid, call, cancel);
        QVERIFY(malformed.moreResults.front().rows.front().front().toString().contains("无效的追踪状态"));
        QVERIFY(debugOutputSql(K::SunDb, {"p_value"}).contains("DBMS_OUTPUT.PUT_LINE"));
    }
    void redshiftTraceKeepsOneCallAndCorrelatesItsServerMessages() {
        using K = DatabaseKind;
        SourceDefinition definition;
        definition.exists = true;
        definition.node.kind = "function";
        definition.node.database = "warehouse";
        definition.node.schema = "ops";
        definition.node.object = "test";
        CatalogNode argument;
        argument.name="p_value";
        argument.detail="IN INTEGER";
        definition.parameters << argument;
        const QHash<int,JdbcRoutineArgument> arguments{{0,{JdbcRoutineArgumentMode::Value,"5"}}};
        const auto token = cancellation();
        for (bool ambiguous : {false,true}) {
            RedshiftTraceDatabase driver;
            driver.ambiguous = ambiguous;
            const auto value = executeRedshiftRoutineTrace(driver,definition,jdbcRoutineCall(K::Redshift,definition,arguments),token);
            QCOMPARE(value.rows.value(0).value(0).toInt(),42);
            QVERIFY(value.error.isEmpty());
            QVERIFY(driver.called);
            QCOMPARE(value.moreResults.size(),1);
            QCOMPARE(value.moreResults.front().rows.value(1).value(0).toString(),ambiguous ? QString("读取诊断") : QString("查询 ID"));
        }
        QVERIFY(!canInsertRoutineTrace(K::Redshift,definition));
        definition.node.kind = "procedure";
        RedshiftTraceDatabase driver;
        driver.failed = true;
        const auto value = executeRedshiftRoutineTrace(driver,definition,jdbcRoutineCall(K::Redshift,definition,arguments),token);
        QCOMPARE(value.error,QString("fixture CALL failure"));
        QCOMPARE(value.moreResults.value(0).rows.last().value(1).toString(),QString("p_value = 5"));
        QVERIFY(driver.statements.contains("RESET query_group"));
        QVERIFY(debugOutputSql(K::Redshift,{"p_value"},false).startsWith("RAISE NOTICE"));
    }
    void discoverySkipsCommentsAndStrings() {
        auto v = discoverDebugVariables(
            "CREATE FUNCTION demo() RETURNS integer AS $$\nDECLARE\n x "
            "integer;\n -- hidden integer;\n y text := 'fake "
            "integer;';\nBEGIN\n x := 2;\nEND; $$;",
            DatabaseKind::PostgreSQL, 7);
        QStringList names;
        for (const auto &item : v)
            names << item.name;
        QVERIFY(names.contains("x"));
        QVERIFY(names.contains("y"));
        QVERIFY(!names.contains("hidden"));
        QVERIFY(!names.contains("fake"));
        QVERIFY(!names.contains("CREATE"));
    }
    void discoveryDropsClosedNestedScopes() {
        const auto sql =
            QString("DECLARE\n outer_value integer;\nBEGIN\n DECLARE\n  "
                    "nested_value text;\n BEGIN\n  nested_value := 'x';\n "
                    "END;\n outer_value := 1;\nEND;");
        auto inner = discoverDebugVariables(sql, DatabaseKind::PostgreSQL, 7);
        QStringList innerNames;
        for (const auto &v : inner)
            innerNames << v.name;
        QVERIFY(innerNames.contains("nested_value"));
        QVERIFY(innerNames.contains("outer_value"));
        auto outer = discoverDebugVariables(sql, DatabaseKind::PostgreSQL, 9);
        QStringList outerNames;
        for (const auto &v : outer)
            outerNames << v.name;
        QVERIFY(!outerNames.contains("nested_value"));
        QVERIFY(outerNames.contains("outer_value"));
    }
    void openGaussWaitsForTheTargetToEnter() {
        ConnectionProfile p;
        p.driver = DatabaseKind::OpenGauss;
        auto probe = std::make_shared<NativeProbe>();
        probe->oracle = false;
        probe->startupRace = true;
        DebugSession session(p, [probe](const auto &) {
            return std::make_unique<NativeDebugDatabase>(probe);
        });
        QVERIFY(session.inspect(node(), cancellation()).ready);
        auto direct = attached();
        direct.inContext = false;
        direct.invocation = "OWNED_WAIT";
        const auto snap =
            session.start(direct, {}, {}, cancellation(), cancellation());
        QCOMPARE(snap.state, DebugState::Paused);
        QVERIFY(probe->attachAttempts >= 2);
        QCOMPARE(session.stop().state, DebugState::Stopped);
    }
    void serverFalsePermissionsRemainFalse() {
        auto probe = std::make_shared<Probe>();
        probe->denied = true;
        DebugSession session(pg(), [probe](const auto &) {
            return std::make_unique<DebugDatabase>(probe);
        });
        const auto caps = session.inspect(node(), cancellation());
        QVERIFY(!caps.ready);
        bool denied = false;
        for (const auto &check : caps.checks)
            if (check.name == "例程执行 / 调试权限")
                denied = !check.passed;
        QVERIFY(denied);
    }
    void cleanupCancellationDoesNotHideAttachFailure() {
        ConnectionProfile p;
        p.driver = DatabaseKind::OpenGauss;
        auto probe = std::make_shared<NativeProbe>();
        probe->oracle = false;
        probe->badAttach = true;
        DebugSession session(p, [probe](const auto &) {
            return std::make_unique<NativeDebugDatabase>(probe);
        });
        QVERIFY(session.inspect(node(), cancellation()).ready);
        auto direct = attached();
        direct.inContext = false;
        direct.invocation = "SELECT demo()";
        const auto snap =
            session.start(direct, {}, {}, cancellation(), cancellation());
        QCOMPARE(snap.state, DebugState::Error);
        QVERIFY(snap.error.contains("owned attach failure"));
    }
    void postgresUsesListenerNotTargetPid() {
        auto probe = std::make_shared<Probe>();
        DebugSession s(pg(), [probe](const auto &) {
            return std::make_unique<DebugDatabase>(probe);
        });
        QVERIFY(s.inspect(node(), cancellation()).ready);
        auto snap =
            s.start(attached(), {}, {"x"}, cancellation(), cancellation());
        QCOMPARE(snap.state, DebugState::Paused);
        QCOMPARE(snap.variables.size(), 2);
        QVERIFY(snap.variables[1].parameter);
        QVERIFY(probe->calls.contains(
            "SELECT * FROM \"debug_api\".pldbg_get_stack(7)"));
        QCOMPARE(snap.watches[0].value, QString("2"));
        auto stop = s.stop();
        QCOMPARE(stop.state, DebugState::Stopped);
        QVERIFY(stop.variables[0].stale);
        QVERIFY_EXCEPTION_THROWN(
            s.advance(DebugCommand::Continue, cancellation()),
            std::runtime_error);
    }
    void hitCountAndFalseConditionAutoContinue() {
        auto probe = std::make_shared<Probe>();
        DebugSession s(pg(), [probe](const auto &) {
            return std::make_unique<DebugDatabase>(probe);
        });
        s.inspect(node(), cancellation());
        DebugBreakpoint b;
        b.routine = "demo";
        b.schema = "public";
        b.key = "101";
        b.line = 4;
        b.hitCount = 3;
        auto snap =
            s.start(attached(), {b}, {}, cancellation(), cancellation());
        QCOMPARE(snap.state, DebugState::Paused);
        QCOMPARE(probe->continues, 2);
        snap = s.advance(DebugCommand::Continue, cancellation());
        QCOMPARE(snap.state, DebugState::Finished);
    }
    void runtimeErrorInvalidatesValues() {
        auto probe = std::make_shared<Probe>();
        DebugSession s(pg(), [probe](const auto &) {
            return std::make_unique<DebugDatabase>(probe);
        });
        s.inspect(node(), cancellation());
        auto snap = s.start(attached(), {}, {}, cancellation(), cancellation());
        QCOMPARE(snap.state, DebugState::Paused);
        probe->failAdvance = true;
        snap = s.advance(DebugCommand::StepOver, cancellation());
        QCOMPARE(snap.state, DebugState::Error);
        QVERIFY(snap.error.contains("runtime failure"));
        QVERIFY(snap.variables[0].stale);
    }
    void oracleProtocolUsesDebugApiAndCleansUp_data() {
        QTest::addColumn<int>("driver");
        QTest::newRow("oracle") << int(DatabaseKind::Oracle);
        QTest::newRow("oceanbase-oracle") << int(DatabaseKind::OceanBaseOracle);
    }
    void oracleProtocolUsesDebugApiAndCleansUp() {
        QFETCH(int, driver);
        ConnectionProfile p;
        p.driver = DatabaseKind(driver);
        auto probe = std::make_shared<NativeProbe>();
        DebugSession session(p, [probe](const auto &) {
            return std::make_unique<NativeDebugDatabase>(probe);
        });
        auto n = node();
        n.schema = "OWNER";
        n.key.clear();
        QVERIFY(session.inspect(n, cancellation()).ready);
        auto start = attached();
        start.definition.node = n;
        start.attachId = "owned-id";
        DebugBreakpoint bp;
        bp.routine = "demo";
        bp.schema = "OWNER";
        bp.line = 4;
        auto snap =
            session.start(start, {bp}, {"x"}, cancellation(), cancellation());
        QCOMPARE(snap.state, DebugState::Paused);
        QCOMPARE(snap.variables.size(), 1);
        QCOMPARE(snap.variables[0].value, QString("1"));
        QVERIFY(snap.source.contains("PROCEDURE demo"));
        snap = session.advance(DebugCommand::StepOut, cancellation());
        QCOMPARE(snap.state, DebugState::Finished);
        bool out = false, detach = false;
        for (const auto &sql : probe->calls) {
            out |= sql.contains("break_any_return");
            detach |= sql.contains("DETACH_SESSION");
        }
        QVERIFY(out);
        QVERIFY(detach);
    }
    void ownedSqlCompletionUnblocksDebugger_data() {
        QTest::addColumn<bool>("oracle");
        QTest::addColumn<bool>("targetError");
        QTest::newRow("oracle finished") << true << false;
        QTest::newRow("oracle error") << true << true;
        QTest::newRow("openGauss finished") << false << false;
        QTest::newRow("openGauss error") << false << true;
    }
    void ownedSqlCompletionUnblocksDebugger() {
        QFETCH(bool, oracle);
        QFETCH(bool, targetError);
        ConnectionProfile p;
        p.driver = oracle ? DatabaseKind::Oracle : DatabaseKind::OpenGauss;
        auto probe = std::make_shared<NativeProbe>();
        probe->oracle = oracle;
        probe->missingEndEvent = true;
        probe->targetError = targetError;
        DebugSession session(p, [probe](const auto &) {
            return std::make_unique<NativeDebugDatabase>(probe);
        });
        auto n = node();
        if (oracle)
            n.schema = "OWNER";
        QVERIFY(session.inspect(n, cancellation()).ready);
        auto start = attached();
        start.inContext = false;
        start.definition.node = n;
        start.invocation = "OWNED_DEBUG_SQL";
        auto snap =
            session.start(start, {}, {}, cancellation(), cancellation());
        QCOMPARE(snap.state, DebugState::Paused);
        QElapsedTimer elapsed;
        elapsed.start();
        snap = session.advance(DebugCommand::Continue, cancellation());
        QVERIFY(elapsed.elapsed() < 2000);
        QCOMPARE(snap.state,
                 targetError ? DebugState::Error : DebugState::Finished);
        if (targetError)
            QVERIFY(snap.error.contains("owned runtime failure"));
    }
    void openGaussUsesItsOwnProtocol() {
        ConnectionProfile p;
        p.driver = DatabaseKind::OpenGauss;
        auto probe = std::make_shared<NativeProbe>();
        probe->oracle = false;
        DebugSession session(p, [probe](const auto &) {
            return std::make_unique<NativeDebugDatabase>(probe);
        });
        QVERIFY(session.inspect(node(), cancellation()).ready);
        auto start = attached();
        start.attachNode = "datanode";
        start.attachPort = 0;
        DebugBreakpoint bp;
        bp.routine = "demo";
        bp.key = "101";
        bp.line = 4;
        auto snap =
            session.start(start, {bp}, {"x"}, cancellation(), cancellation());
        QCOMPARE(snap.state, DebugState::Paused);
        QCOMPARE(snap.line, 4);
        QCOMPARE(snap.variables[0].name, QString("x"));
        snap = session.advance(DebugCommand::StepOut, cancellation());
        QCOMPARE(snap.state, DebugState::Finished);
        bool finish = false;
        for (const auto &sql : probe->calls) {
            QVERIFY(!sql.contains("pldbg_"));
            finish |= sql.contains("dbe_pldebugger.finish");
        }
        QVERIFY(finish);
    }
    void contextIsBoundedAndExplicit() {
        DebugSnapshot snap;
        snap.line = 4;
        snap.state = DebugState::Error;
        snap.error = "runtime failure";
        DebugVariable v;
        v.name = "x";
        v.value = "2";
        v.stale = true;
        snap.variables << v;
        auto start = attached();
        start.invocation = "SELECT demo(2)";
        auto text = debugContextText(start, snap);
        QVERIFY(text.contains("SELECT demo(2)"));
        QVERIFY(text.contains("执行后未更新"));
        QVERIFY(text.contains("runtime failure"));
    }
    void liveOpenGauss() {
        const auto port =
            qEnvironmentVariableIntValue("QUESAIL_DEBUG_OPENGAUSS_PORT");
        if (!port)
            QSKIP("Set QUESAIL_DEBUG_OPENGAUSS_PORT for a disposable owned "
                  "container");
        ConnectionProfile p;
        p.driver = DatabaseKind::OpenGauss;
        p.host = "127.0.0.1";
        p.port = port;
        p.database = "quesail_debugger_test";
        p.user = "quesail_debugger";
        p.password = qEnvironmentVariable("QUESAIL_DEBUG_OPENGAUSS_PASSWORD");
        p.jdbcDriverJar = qEnvironmentVariable("QUESAIL_DEBUG_OPENGAUSS_JAR");
        p.secretsLoaded = true;
        p.tls = false;
        p.advanced.readTimeout = 15;
        try {
            auto db = connectDatabase(p);
            auto token = cancellation();
            auto exec = [&](const QString &sql) {
                auto r = db->executeDefinition(sql, {}, token);
                if (!r.error.isEmpty())
                    throw std::runtime_error(r.error.toStdString());
                return r;
            };
            exec("CREATE OR REPLACE FUNCTION public.quesail_debug_demo(p_value "
                 "integer) RETURNS integer LANGUAGE plpgsql AS $b$\nDECLARE\n "
                 "v_total integer := 0;\nBEGIN\n v_total := p_value + 1;\n "
                 "RETURN v_total;\nEND;\n$b$");
            auto n = node();
            n.object = n.name = "quesail_debug_demo";
            n.key =
                exec("SELECT p.oid::text FROM pg_proc p JOIN pg_namespace n ON "
                     "n.oid=p.pronamespace WHERE "
                     "p.proname='quesail_debug_demo' AND n.nspname='public'")
                    .rows[0][0]
                    .toString();
            DebugSession session(p);
            auto caps = session.inspect(n, token);
            for (const auto &check : caps.checks)
                if (check.required && !check.passed)
                    qWarning() << check.name << check.guidance;
            QVERIFY(caps.ready);
            DebugStart start;
            start.definition.node = n;
            start.definition.exists = true;
            start.invocation = "SELECT public.quesail_debug_demo(2)";
            auto snap = session.start(start, {}, {"p_value", "v_total"}, token,
                                      cancellation());
            qInfo() << "openGauss initial" << int(snap.state) << snap.line
                    << snap.error;
            QCOMPARE(snap.state, DebugState::Paused);
            bool value = false;
            for (int i = 0; i < 12 && snap.state == DebugState::Paused; ++i) {
                for (const auto &v : snap.variables)
                    if (v.name == "v_total" && v.value == "3")
                        value = true;
                snap = session.advance(DebugCommand::StepOver, token);
                qInfo() << "openGauss step" << int(snap.state) << snap.line
                        << snap.error;
            }
            QVERIFY(value);
            QCOMPARE(snap.state, DebugState::Finished);
            qInfo() << "openGauss preparing stop case";
            QVERIFY(session.inspect(n, token).ready);
            qInfo() << "openGauss stop environment ready";
            snap = session.start(start, {}, {}, token, cancellation());
            QCOMPARE(snap.state, DebugState::Paused);
            qInfo() << "openGauss stopping paused target";
            QCOMPARE(session.stop().state, DebugState::Stopped);
            QCOMPARE(exec("SELECT 9").rows[0][0].toInt(), 9);
            exec("DROP FUNCTION public.quesail_debug_demo(integer)");
        } catch (const std::exception &e) {
            QFAIL(e.what());
        }
    }
    void livePostgres() {
        const auto port =
            qEnvironmentVariableIntValue("QUESAIL_DEBUG_TEST_PORT");
        if (!port)
            QSKIP("Run scripts/test-debugger-postgres.sh with an isolated "
                  "PostgreSQL cluster and pldbgapi");
        auto p = pg();
        p.host = "127.0.0.1";
        p.port = port;
        p.user = qEnvironmentVariable("USER");
        p.tls = false;
        p.id = "quesail-debugger-test";
        auto db = connectDatabase(p);
        auto token = cancellation();
        auto exec = [&](const QString &sql) {
            auto r = db->executeDefinition(sql, {}, token);
            if (!r.error.isEmpty())
                qFatal("fixture SQL failed: %s", qPrintable(r.error));
            return r;
        };
        exec("CREATE OR REPLACE FUNCTION public.quesail_debug_child(p_value "
             "integer) RETURNS integer LANGUAGE plpgsql AS $b$\nDECLARE\n "
             "v_child integer;\nBEGIN\n v_child := p_value + 10;\n RETURN "
             "v_child;\nEND;\n$b$");
        exec("CREATE OR REPLACE FUNCTION public.quesail_debug_demo(p_value "
             "integer) RETURNS integer LANGUAGE plpgsql AS $b$\nDECLARE\n "
             "v_total integer := 0;\nBEGIN\n v_total := p_value + 1;\n v_total "
             ":= public.quesail_debug_child(v_total);\n RETURN "
             "v_total;\nEND;\n$b$");
        auto n = node();
        n.object = n.name = "quesail_debug_demo";
        n.key =
            exec(
                "SELECT "
                "'public.quesail_debug_demo(integer)'::regprocedure::oid::text")
                .rows[0][0]
                .toString();
        DebugSession session(p);
        auto caps = session.inspect(n, token);
        for (const auto &check : caps.checks)
            if (check.required && !check.passed)
                qWarning() << check.name << check.guidance;
        QVERIFY(caps.ready);
        DebugStart start;
        start.definition.node = n;
        start.definition.exists = true;
        start.invocation = "SELECT public.quesail_debug_demo(2)";
        auto snap = session.start(start, {}, {"p_value", "v_total + p_value"},
                                  token, cancellation());
        qInfo() << "initial" << int(snap.state) << snap.line << snap.error;
        QCOMPARE(snap.state, DebugState::Paused);
        QVERIFY(snap.source.contains("v_total"));
        QVERIFY(!snap.frames.isEmpty());
        int attempts = 0;
        bool sawValue = false;
        while (snap.state == DebugState::Paused && attempts++ < 20) {
            for (const auto &v : snap.variables)
                if (v.name == "v_total" && v.value == "3")
                    sawValue = true;
            snap = session.advance(DebugCommand::StepInto, token);
            qInfo() << "step" << int(snap.state) << snap.line << snap.routine
                    << snap.error;
        }
        QVERIFY(sawValue);
        QCOMPARE(snap.state, DebugState::Finished);
        exec("CREATE OR REPLACE FUNCTION public.quesail_debug_composite() "
             "RETURNS integer LANGUAGE plpgsql AS $b$\nDECLARE\n v_array "
             "integer[] := ARRAY[1,2,3];\n v_json jsonb := '{\"a\":1}';\n "
             "v_record record;\nBEGIN\n RETURN 1;\nEND;\n$b$");
        auto compositeNode = n;
        compositeNode.object = compositeNode.name = "quesail_debug_composite";
        compositeNode.key =
            exec("SELECT "
                 "'public.quesail_debug_composite()'::regprocedure::oid::text")
                .rows[0][0]
                .toString();
        QVERIFY(session.inspect(compositeNode, token).ready);
        auto composite = start;
        composite.definition.node = compositeNode;
        composite.invocation = "SELECT public.quesail_debug_composite()";
        snap = session.start(composite, {}, {}, token, cancellation());
        QCOMPARE(snap.state, DebugState::Paused);
        bool array = false, json = false, record = false;
        for (const auto &v : snap.variables) {
            if (v.name == "v_array")
                array = v.children.size() == 3;
            if (v.name == "v_json")
                json = v.children.size() == 1;
            if (v.name == "v_record")
                record = !v.error.isEmpty();
        }
        QVERIFY(array);
        QVERIFY(json);
        QVERIFY(record);
        session.stop();
        exec("DROP FUNCTION public.quesail_debug_composite()");
        // Direct stop must terminate a paused target and permit a fresh
        // session.
        QVERIFY(session.inspect(n, token).ready);
        snap = session.start(start, {}, {}, token, cancellation());
        QCOMPARE(snap.state, DebugState::Paused);
        snap = session.stop();
        QCOMPARE(snap.state, DebugState::Stopped);
        // Step over the parent assignment, step into the child, inspect the
        // caller, then step out. Inspection must not move the execution point.
        QVERIFY(session.inspect(n, token).ready);
        snap = session.start(start, {}, {}, token, cancellation());
        QCOMPARE(snap.line, 5);
        snap = session.advance(DebugCommand::StepOver, token);
        QCOMPARE(snap.line, 6);
        snap = session.advance(DebugCommand::StepInto, token);
        QCOMPARE(snap.routine, QString("quesail_debug_child"));
        QVERIFY(snap.frames.size() >= 2);
        auto viewed = session.refresh(1, {}, {"v_total"}, token);
        QCOMPARE(viewed.selectedFrame, 1);
        QVERIFY(viewed.source.contains("v_total"));
        snap = session.advance(DebugCommand::StepOut, token);
        QCOMPARE(snap.state, DebugState::Paused);
        QCOMPARE(snap.routine, QString("quesail_debug_demo"));
        QCOMPARE(snap.line, 7);
        session.stop();
        // A real runtime error must remain an error, even though normal target
        // completion closes the same debugger transport.
        exec("CREATE OR REPLACE FUNCTION public.quesail_debug_fail(p_value "
             "integer) RETURNS integer LANGUAGE plpgsql AS $b$\nBEGIN\n RETURN "
             "1 / p_value;\nEND;\n$b$");
        auto failedNode = n;
        failedNode.object = failedNode.name = "quesail_debug_fail";
        failedNode.key =
            exec(
                "SELECT "
                "'public.quesail_debug_fail(integer)'::regprocedure::oid::text")
                .rows[0][0]
                .toString();
        QVERIFY(session.inspect(failedNode, token).ready);
        auto failing = start;
        failing.definition.node = failedNode;
        failing.invocation = "SELECT public.quesail_debug_fail(0)";
        snap = session.start(failing, {}, {"p_value"}, token, cancellation());
        QCOMPARE(snap.state, DebugState::Paused);
        snap = session.advance(DebugCommand::Continue, token);
        QCOMPARE(snap.state, DebugState::Error);
        QVERIFY(snap.error.contains("division by zero"));
        QVERIFY(snap.variables[0].stale);
        // Repeated breakpoint hits and boolean conditions use actual live
        // values.
        exec(
            "CREATE OR REPLACE FUNCTION public.quesail_debug_loop(p_value "
            "integer) RETURNS integer LANGUAGE plpgsql AS $b$\nDECLARE\n "
            "v_total integer := 0;\nBEGIN\n FOR i IN 1..p_value LOOP\n  "
            "v_total := v_total + i;\n END LOOP;\n RETURN v_total;\nEND;\n$b$");
        auto loopNode = n;
        loopNode.object = loopNode.name = "quesail_debug_loop";
        loopNode.key =
            exec(
                "SELECT "
                "'public.quesail_debug_loop(integer)'::regprocedure::oid::text")
                .rows[0][0]
                .toString();
        QVERIFY(session.inspect(loopNode, token).ready);
        auto loop = start;
        loop.definition.node = loopNode;
        loop.invocation = "SELECT public.quesail_debug_loop(4)";
        DebugBreakpoint bp;
        bp.routine = loopNode.object;
        bp.schema = "public";
        bp.key = loopNode.key;
        bp.line = 6;
        bp.hitCount = 3;
        bp.condition = "i = 3";
        snap =
            session.start(loop, {bp}, {"i", "v_total"}, token, cancellation());
        QCOMPARE(snap.state, DebugState::Paused);
        snap = session.advance(DebugCommand::Continue, token);
        QCOMPARE(snap.state, DebugState::Paused);
        QCOMPARE(snap.line, 6);
        bool third = false;
        for (const auto &v : snap.variables)
            if (v.name == "i")
                third = v.value == "3";
        QVERIFY(third);
        snap = session.advance(DebugCommand::Continue, token);
        QCOMPARE(snap.state, DebugState::Finished);
        // An external invocation is attached via a global entry breakpoint;
        // the caller keeps its own transaction and receives the result.
        QVERIFY(session.inspect(n, token).ready);
        auto external = start;
        external.inContext = true;
        auto caller = std::async(std::launch::async, [p] {
            auto connection = connectDatabase(p);
            auto cancel = cancellation();
            const auto deadline =
                std::chrono::steady_clock::now() + std::chrono::seconds(10);
            bool waiting = false;
            while (std::chrono::steady_clock::now() < deadline) {
                auto r = connection->execute(
                    "SELECT count(*) FROM pg_stat_activity WHERE query LIKE "
                    "'%pldbg_wait_for_target%' AND pid<>pg_backend_pid() AND "
                    "state='active'",
                    {}, cancel);
                if (!r.rows.isEmpty() && r.rows[0][0].toInt() > 0) {
                    waiting = true;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            if (!waiting) {
                QueryResult r;
                r.error = "external debugger did not listen";
                return r;
            }
            return connection->execute("SELECT public.quesail_debug_demo(8)",
                                       {}, cancel);
        });
        snap = session.start(external, {}, {}, token, cancellation());
        QCOMPARE(snap.state, DebugState::Paused);
        snap = session.advance(DebugCommand::Continue, token);
        QCOMPARE(snap.state, DebugState::Finished);
        auto called = caller.get();
        QVERIFY(called.error.isEmpty());
        QCOMPARE(called.rows[0][0].toInt(), 19);
        // A listener with no arriving target must stop promptly on
        // cancellation.
        auto cancelled = cancellation();
        auto waiting = std::async(std::launch::async, [p, n, external,
                                                       cancelled] {
            DebugSession waiter(p);
            waiter.inspect(n, cancelled);
            return waiter.start(external, {}, {}, cancelled, cancellation());
        });
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(5);
        bool listening = false;
        while (std::chrono::steady_clock::now() < deadline) {
            auto activity = exec("SELECT count(*) FROM pg_stat_activity WHERE "
                                 "query LIKE '%pldbg_wait_for_target%' AND "
                                 "pid<>pg_backend_pid() AND state='active'");
            if (activity.rows[0][0].toInt() > 0) {
                listening = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        cancelled->store(true);
        QVERIFY(listening);
        QCOMPARE(waiting.wait_for(std::chrono::seconds(5)),
                 std::future_status::ready);
        auto stopped = waiting.get();
        QCOMPARE(stopped.state, DebugState::Error);
        QVERIFY(!stopped.error.isEmpty());
        exec("DROP FUNCTION public.quesail_debug_loop(integer)");
        exec("DROP FUNCTION public.quesail_debug_fail(integer)");
        exec("DROP FUNCTION public.quesail_debug_demo(integer)");
        exec("DROP FUNCTION public.quesail_debug_child(integer)");
    }
};
QTEST_GUILESS_MAIN(DebuggerTest)
#include "debugger_test.moc"
