#pragma once
#include "database.hpp"
#include "source_design.hpp"
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <functional>

namespace quesail {
constexpr bool supportsMySqlTestCopy(DatabaseKind kind) {
    return usesStandardMySqlDialect(kind) || kind == DatabaseKind::MariaDB;
}
constexpr bool supportsSplFileTrace(DatabaseKind kind) {
    return kind == DatabaseKind::Informix || kind == DatabaseKind::GBase8s;
}
constexpr bool supportsJdbcRoutineTrace(DatabaseKind kind) {
    return kind == DatabaseKind::SunDb || kind == DatabaseKind::XuguDb ||
        kind == DatabaseKind::Redshift || kind == DatabaseKind::Trino;
}
bool canInsertRoutineTrace(DatabaseKind, const SourceDefinition&);
constexpr bool supportsAssistedRoutineDebug(DatabaseKind kind) {
    return supportsSplFileTrace(kind) || supportsJdbcRoutineTrace(kind) ||
        supportsMySqlTestCopy(kind) || kind == DatabaseKind::OceanBase ||
        kind == DatabaseKind::PolarDbMySql || kind == DatabaseKind::PolarDbX || kind == DatabaseKind::PolarDbXStandard ||
        kind == DatabaseKind::GreatSql || kind == DatabaseKind::Dolt || kind == DatabaseKind::GoldenDb;
}
bool canTraceSplDefinition(const SourceDefinition &);
QString splTraceStartSql(const QString &serverPath);
enum class DebugLevel { Interactive, Limited, Assisted };
enum class DebugBackend {
    None,
    Postgres,
    Oracle,
    OpenGauss,
    MySqlTestCopy,
    SqlServerExternal,
    Dameng,
    YashanDb,
    InterSystems
};
enum class DebugState {
    Idle,
    Checking,
    Ready,
    Starting,
    Waiting,
    Running,
    Paused,
    Finished,
    Stopped,
    Error
};
enum class DebugCommand { Continue, StepInto, StepOver, StepOut };
struct DebugCheck {
    QString name, guidance, link;
    bool passed = false;
    bool required = true;
};
struct DebugCapabilities {
    DebugLevel level = DebugLevel::Assisted;
    DebugBackend backend = DebugBackend::None;
    QString summary, apiSchema, apiFunctionPrefix;
    QVector<DebugCheck> checks;
    bool ready = false, context = false;
};
struct DebugBreakpoint {
    QString routine, schema, key, condition;
    int line = 1, hitCount = 0, hits = 0;
    bool enabled = true;
};
struct DebugVariable {
    QString name, type, value, error;
    bool parameter = false, changed = false, isNull = false, stale = false;
    QVector<DebugVariable> children;
};
struct DebugFrame {
    int index = 0, line = 0;
    QString routine, schema, key, arguments;
    int engineFrame = 0;
};
struct DebugSnapshot {
    DebugState state = DebugState::Idle;
    QVector<DebugVariable> variables, watches;
    QVector<DebugFrame> frames;
    QSet<int> executableLines;
    QString source, sourceKey, routine, schema, error, output;
    int line = 0, selectedFrame = 0;
};
struct DebugStart {
    SourceDefinition definition;
    // The user explicitly reviews this invocation before executing it.
    QString invocation;
    QVector<QVariant> mysqlArguments;
    QVector<QVariant> objectScriptArguments;
    bool inContext = false;
    QString attachId, attachNode;
    int attachPort = 0, targetPid = 0;
};
QString interSystemsDebugInvocation(const SourceDefinition&, const QVector<QVariant>&);
DebugCapabilities debugCapabilities(DatabaseKind,
                                    const QString &serverVersion = {});
DebugCapabilities inspectDebugEnvironment(Database &, const ConnectionProfile &,
                                          const CatalogNode &,
                                          const Cancellation &);
QString debugLevelName(DebugLevel);
QString debugStateName(DebugState);
QJsonObject debugBreakpointJson(const DebugBreakpoint &);
DebugBreakpoint debugBreakpointFromJson(const QJsonObject &);
// Bounded lexical declaration discovery, not a procedure-language parser.
QVector<DebugVariable>
discoverDebugVariables(const QString &, DatabaseKind, int cursorLine,
                       const QVector<CatalogNode> &parameters = {});
QString debugOutputSql(DatabaseKind, const QStringList &variables,
                       bool functionBody = false);
QString debugLogTableSql(DatabaseKind, const QString &schema = {});
QString debugLogInsertSql(DatabaseKind, const QString &runId,
                          const QString &routine, const QStringList &variables,
                          const QString &schema = {});
QString debugTraceSql(DatabaseKind, const QString &runId,
                      const QString &variable = {}, const QString &schema = {});
QString debugContextText(const DebugStart &, const DebugSnapshot &);

// Debug JDBC sessions use dedicated helper processes so cancellation cannot
// disconnect ordinary query tabs that share the normal JDBC bridge.
std::unique_ptr<Database> connectDebugDatabase(const ConnectionProfile &);

// Thread-affine synchronous protocol engine. Construct, use and destroy on a
// dedicated worker. Target execution has its own thread and driver connection.
class DebugSession {
  public:
    using Factory =
        std::function<std::unique_ptr<Database>(const ConnectionProfile &)>;
    explicit DebugSession(ConnectionProfile, Factory = {});
    ~DebugSession();
    DebugSession(const DebugSession &) = delete;
    DebugSession &operator=(const DebugSession &) = delete;
    DebugCapabilities inspect(const CatalogNode &, const Cancellation &,
                              bool mysqlTestCopy = false);
    DebugSnapshot start(const DebugStart &, QVector<DebugBreakpoint>,
                        QStringList, const Cancellation &,
                        const Cancellation &targetCancel);
    DebugSnapshot advance(DebugCommand, const Cancellation &);
    DebugSnapshot refresh(int frame, QVector<DebugBreakpoint>, QStringList,
                          const Cancellation &);
    DebugSnapshot stop();
    std::optional<DebugSnapshot> heartbeat();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace quesail
Q_DECLARE_METATYPE(quesail::DebugSnapshot)
Q_DECLARE_METATYPE(quesail::DebugCapabilities)
