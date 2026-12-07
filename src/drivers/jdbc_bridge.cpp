#include "navidog/access.hpp"
#include "jdbc_bridge.hpp"
#include "navidog/driver_packages.hpp"
#include "navidog/namespace_design.hpp"
#include <QCoreApplication>
#include <QDataStream>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QThread>
#include <QtEndian>
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <map>
#include <limits>
#include <mutex>

namespace navidog {
namespace {
constexpr quint32 maxFrame = 64 * 1024 * 1024;
constexpr int maxColumns = 4096;
enum class Operation : quint8 { Cancel, Open, Close, Query, AutoCommit, Commit, Rollback, Tables, Metadata, DamengPlanText, IrisSource, Db2SchemaDdl, Db2DropSchema, RoutineCall, YashanDebug, Db2TableDdl, SetSchema, Page, Serializable, QueryWarnings };

[[noreturn]] void fail(const QString& message) {
    throw std::runtime_error(message.toStdString());
}
struct Bundle {
    QString java, bridge, compilerJar;
    QStringList vmOptions;
    bool ignoreSpannerEmulator = false;
    QStringList runtimeOptions;
    QProcessEnvironment environment;
};
Bundle jdbcBundle(const QString &customJava = {}) {
    const auto base = QCoreApplication::applicationDirPath();
#if defined(Q_OS_MACOS)
    const auto installed = base + "/../Resources/jdbc";
#elif defined(Q_OS_WIN)
    const auto installed = base + "/jdbc";
#else
    const auto installed = base + "/../lib/navidog/jdbc";
#endif
    const auto preference = javaRuntimePreference();
    Bundle unavailable;
    for (const auto& path : {installed, base + "/jdbc", base + "/../jdbc"}) {
        const QDir root(path);
#ifdef Q_OS_WIN
        const auto bundledJava = root.filePath("runtime/bin/java.exe");
#else
        const auto bundledJava = root.filePath("runtime/bin/java");
#endif
        const auto bridge = root.filePath("navidog-jdbc-bridge.jar");
        if (!QFileInfo(bridge).isFile()) continue;
        unavailable.bridge = QFileInfo(bridge).absoluteFilePath();
        const QFileInfo overrideJava(customJava);
        const auto java = customJava.isEmpty()
            ? javaRuntimeExecutable(preference, bundledJava)
            : (overrideJava.isAbsolute() && overrideJava.isFile() && overrideJava.isExecutable()
                ? overrideJava.absoluteFilePath() : QString{});
        if (!java.isEmpty()) {
            Bundle bundle{java, unavailable.bridge};
            const auto settings = javaLaunchSettings();
            bundle.runtimeOptions = javaLaunchVmOptions(settings);
            bundle.environment = javaLaunchEnvironment(settings);
            return bundle;
        }
    }
    return unavailable;
}
Bundle requiredJdbcBundle(const QString& customJava = {}) {
    auto bundle = jdbcBundle(customJava);
    if (bundle.bridge.isEmpty())
        fail("此构建未包含 JDBC 连接组件");
    if (bundle.java.isEmpty())
        fail(customJava.isEmpty() ? "请在「工具 → 驱动与运行时」选择并保存可用的 Java 运行时"
                                  : "此连接选择的 Java 运行时不可用");
    return bundle;
}
void configure(QDataStream& stream) {
    stream.setVersion(QDataStream::Qt_5_15);
}
struct Reply {
    QByteArray payload;
    bool done = false;
};
struct JdbcReply {
    QByteArray payload;
    bool cancelled = false;
};

// A single I/O thread owns the child process. Query workers can wait independently,
// and the child runs requests from different JDBC sessions concurrently.
class Bridge final : private QThread {
public:
    explicit Bridge(Bundle bundle) : bundle_(std::move(bundle)) { start(); }
    ~Bridge() override {
        stopping_ = true;
        wait();
    }
    bool healthy() const { return !stopping_ && !failed_; }
    bool matches(const Bundle& other) const {
        return bundle_.java == other.java && bundle_.bridge == other.bridge &&
               bundle_.compilerJar == other.compilerJar && bundle_.vmOptions == other.vmOptions &&
               bundle_.runtimeOptions == other.runtimeOptions && bundle_.environment == other.environment &&
               bundle_.ignoreSpannerEmulator == other.ignoreSpannerEmulator;
    }

    JdbcReply request(Operation operation, qint32 session, const QByteArray& data,
                      int timeout, const Cancellation& token, int cancelGraceMs) {
        std::unique_lock lock(mutex_);
        if (!healthy())
            fail(error_.isEmpty() ? QString("JDBC 辅助进程已断开") : error_);
        if (token && token->load())
            return {{}, true};
        if (data.size() > maxFrame - 9)
            fail("JDBC 请求超过大小上限");
        const auto id = nextId_++;
        const auto reply = std::make_shared<Reply>();
        pending_.emplace(id, reply);
        enqueue(id, operation, session, data);
        QElapsedTimer elapsed;
        elapsed.start();
        qint64 cancelledAt = -1;
        // Db2 must obtain and clean the vendor export token before acknowledging cancellation.
        const auto cancellationGrace = operation == Operation::Db2SchemaDdl ? timeout : cancelGraceMs;
        while (!reply->done && healthy()) {
            const auto now = elapsed.elapsed();
            if (cancelledAt < 0 && token && token->load()) {
                cancelledAt = now;
                enqueue(id, Operation::Cancel, session, {});
            }
            if ((cancelledAt >= 0 && now - cancelledAt > cancellationGrace) ||
                (cancelledAt < 0 && timeout > 0 && now > timeout)) {
                disconnectLocked(cancelledAt >= 0 ? "JDBC 查询取消超时，辅助进程已断开"
                                                    : "JDBC 操作超时，辅助进程已断开");
                break;
            }
            ready_.wait_for(lock, std::chrono::milliseconds(25));
        }
        pending_.erase(id);
        if (cancelledAt >= 0 || (token && token->load()))
            return {{}, true};
        if (!reply->done)
            fail(error_.isEmpty() ? QString("JDBC 辅助进程已断开") : error_);
        return {std::move(reply->payload), false};
    }

private:
    void enqueue(quint32 id, Operation operation, qint32 session, const QByteArray& data) {
        QByteArray frame;
        QDataStream out(&frame, QIODevice::WriteOnly);
        configure(out);
        out << quint32(9 + data.size()) << id << quint8(operation) << session;
        frame.append(data);
        outgoing_.push_back(std::move(frame));
    }
    void disconnectLocked(const QString& error) {
        failed_ = true;
        error_ = error;
        ready_.notify_all();
    }
    void run() override {
        QProcess process;
        process.setProgram(bundle_.java);
        process.setArguments(bundle_.runtimeOptions + bundle_.vmOptions + QStringList{"-cp",
            bundle_.compilerJar.isEmpty()?bundle_.bridge:bundle_.bridge+QDir::listSeparator()+bundle_.compilerJar,
            "app.navidog.jdbc.Bridge"});
        auto environment = bundle_.environment;
        if (bundle_.ignoreSpannerEmulator) environment.remove("SPANNER_EMULATOR_HOST");
        process.setProcessEnvironment(environment);
        process.setProcessChannelMode(QProcess::SeparateChannels);
        process.start();
        if (!process.waitForStarted(4000)) {
            std::lock_guard lock(mutex_);
            disconnectLocked("无法启动 Java 辅助进程，请在驱动管理中检查运行时路径、启动参数和环境配置。");
            return;
        }
        QByteArray incoming, sending;
        qsizetype sent = 0;
        while (healthy() && process.state() != QProcess::NotRunning) {
            if (sending.isEmpty()) {
                std::lock_guard lock(mutex_);
                if (!outgoing_.empty()) {
                    sending = std::move(outgoing_.front());
                    outgoing_.pop_front();
                    sent = 0;
                }
            }
            if (!sending.isEmpty() && process.bytesToWrite() < 64 * 1024) {
                const auto written = process.write(sending.constData() + sent,
                    qMin<qsizetype>(64 * 1024, sending.size() - sent));
                if (written < 0)
                    break;
                sent += written;
                if (sent == sending.size())
                    sending.clear();
            }
            process.waitForReadyRead(sending.isEmpty() ? 15 : 1);
            incoming += process.readAllStandardOutput();
            process.readAllStandardError();
            while (incoming.size() >= 4) {
                const auto size = qFromBigEndian<quint32>(incoming.constData());
                if (size < 5 || size > maxFrame) {
                    std::lock_guard lock(mutex_);
                    disconnectLocked("JDBC 辅助进程返回了无效消息");
                    break;
                }
                if (incoming.size() < 4 + qsizetype(size))
                    break;
                const auto id = qFromBigEndian<quint32>(incoming.constData() + 4);
                auto payload = incoming.mid(8, size - 4);
                incoming.remove(0, size + 4);
                std::lock_guard lock(mutex_);
                auto found = pending_.find(id);
                if (found != pending_.end()) {
                    found->second->payload = std::move(payload);
                    found->second->done = true;
                    ready_.notify_all();
                }
            }
        }
        if (process.state() != QProcess::NotRunning) {
            process.closeWriteChannel();
            if (!process.waitForFinished(400)) {
                process.kill();
                process.waitForFinished(1000);
            }
        }
        std::lock_guard lock(mutex_);
        if (!failed_)
            disconnectLocked(QString("Java 辅助进程已退出（退出码 %1），请检查驱动管理中的启动配置。")
                                 .arg(process.exitCode()));
    }

    Bundle bundle_;
    std::atomic_bool stopping_{false}, failed_{false};
    std::mutex mutex_;
    std::condition_variable ready_;
    QString error_;
    quint32 nextId_ = 1;
    std::map<quint32, std::shared_ptr<Reply>> pending_;
    std::deque<QByteArray> outgoing_;
};

std::shared_ptr<Bridge> sharedBridge() {
    static std::mutex mutex;
    static std::weak_ptr<Bridge> cached;
    std::lock_guard lock(mutex);
    auto bundle = requiredJdbcBundle();
    auto active = cached.lock();
    if (!active || !active->healthy() || !active->matches(bundle)) {
        active = std::make_shared<Bridge>(std::move(bundle));
        cached = active;
    }
    return active;
}

// H2's source compiler loads org.h2.api.Trigger through the system loader.
// Keep each H2 version in its own helper JVM, with that jar on both the Java
// compiler and runtime classpaths; other vendors retain their isolated loaders.
std::shared_ptr<Bridge> bridgeForConnection(const JdbcConnectionSpec& spec) {
    if (!spec.javaExecutable.isEmpty()) {
        auto bundle = requiredJdbcBundle(spec.javaExecutable);
        const auto java = QFileInfo(spec.javaExecutable).canonicalFilePath();
        QFile release(QDir(QFileInfo(java).absolutePath()).absoluteFilePath("../release"));
        if (java.isEmpty() || !release.open(QIODevice::ReadOnly) || release.size() > 65536)
            fail("自选 JDBC 运行时需要完整的 Java 17 JRE");
        const auto properties = release.readAll().split('\n');
        const auto java17 = std::any_of(properties.cbegin(),properties.cend(),[](const QByteArray &property) {
            return property.startsWith("JAVA_VERSION=\"17.") || property == "JAVA_VERSION=\"17\"";
        });
        if (!java17) fail("自选 JDBC 运行时需要 Java 17");
        bundle.vmOptions = spec.vmOptions;
        return std::make_shared<Bridge>(std::move(bundle));
    }
    if (spec.driverClass == "org.apache.ignite.IgniteJdbcThinDriver") {
        auto bundle=requiredJdbcBundle();
        bundle.vmOptions={"--add-opens=java.base/java.nio=ALL-UNNAMED"};
        return std::make_shared<Bridge>(std::move(bundle));
    }
    if (spec.driverClass == "com.google.cloud.spanner.jdbc.JdbcDriver") {
        auto bundle = requiredJdbcBundle();
        bundle.ignoreSpannerEmulator = true;
        return std::make_shared<Bridge>(std::move(bundle));
    }
    if (spec.driverClass != "org.h2.Driver")
        return spec.isolatedProcess ? std::make_shared<Bridge>(requiredJdbcBundle()) : sharedBridge();
    auto bundle = requiredJdbcBundle();
    bundle.compilerJar = QFileInfo(spec.driverJar).canonicalFilePath();
    if (bundle.compilerJar.isEmpty() || bundle.compilerJar.contains(QDir::listSeparator()))
        fail("H2 驱动路径无效或含 Java 类路径分隔符");
    if (spec.isolatedProcess) return std::make_shared<Bridge>(std::move(bundle));
    static std::mutex mutex;
    static std::map<std::pair<QString, QString>,std::weak_ptr<Bridge>> helpers;
    std::lock_guard lock(mutex);
    for (auto it=helpers.begin();it!=helpers.end();)
        if(it->second.expired())it=helpers.erase(it);else ++it;
    auto& cached=helpers[{bundle.java, bundle.compilerJar}];
    auto active=cached.lock();
    if(!active || !active->healthy() || !active->matches(bundle)){
        if(helpers.size()>16)fail("已达到 H2 驱动版本数量上限");
        active=std::make_shared<Bridge>(std::move(bundle));cached=active;
    }
    return active;
}

class JdbcDatabase final : public Database {
public:
    explicit JdbcDatabase(const JdbcConnectionSpec& spec)
        : bridge_(bridgeForConnection(spec)), dialect_(spec.scriptDialect), readTimeout_(spec.readTimeout),
          accessReadOnly_(spec.verification==JdbcTransportVerification::AccessReadOnly),
          supportsTransactions_(spec.supportsTransactions && !accessReadOnly_),
          cypher_(spec.driverClass=="org.neo4j.jdbc.Neo4jDriver"),
          dameng_(spec.driverClass=="dm.jdbc.driver.DmDriver"),
          yashan_(spec.driverClass=="com.yashandb.jdbc.Driver"),
          xugu_(spec.driverClass=="com.xugu.cloudjdbc.Driver"),
          psm_(spec.driverClass=="csii.sundb.jdbc.SundbDriver" || spec.driverClass=="sunje.goldilocks.jdbc.GoldilocksDriver" ||
               spec.driverClass=="com.oscar.Driver"),
          isolated_(spec.isolatedProcess),
          db2_(spec.driverClass=="com.ibm.db2.jcc.DB2Driver"), hsql_(spec.url.startsWith("jdbc:hsqldb:",Qt::CaseInsensitive)), cancelGraceMs_(spec.cancelGraceMs), genericJdbc_(spec.genericJdbc) {
        QByteArray data;
        QDataStream out(&data, QIODevice::WriteOnly);
        configure(out);
        out << spec.driverJar << spec.driverClass << spec.url << quint32(spec.properties.size());
        for (auto it = spec.properties.cbegin(); it != spec.properties.cend(); ++it)
            out << it.key() << it.value();
        out << quint8(spec.verification) << spec.expectedProduct;
        exchange(Operation::Open, data, (spec.connectTimeout + 5) * 1000, {}, [&](QDataStream& in) {
            in >> session_ >> version_ >> product_;
            if (session_ <= 0 || version_.isEmpty())
                fail("JDBC 辅助进程未返回有效的会话信息");
        });
        if (genericJdbc_) {
            if (product_.compare("PostgreSQL",Qt::CaseInsensitive)==0)
                dialect_=sql::Dialect::PostgreSQL;
            // A generic driver supplies transaction capabilities through JDBC itself.
            try {
                const auto advertised=jdbcMetadata(JdbcMetadata::TransactionSupport,{}, {},{1,2048,128},cancellation());
                supportsTransactions_=advertised.error.isEmpty() && !advertised.cancelled &&
                    !advertised.truncated && advertised.rows.value(0).value(0).toString()=="true";
            } catch (const std::exception&) {
                if (!healthy()) throw;
            }
        }
    }
    ~JdbcDatabase() override {
        if (healthy()) {
            try { exchange(Operation::Close, {}, 3000, {}, [](QDataStream&) {}); }
            catch (...) {}
        }
    }
    bool healthy() const override { return !broken_ && bridge_->healthy(); }
    QString serverVersion() override { return version_; }
    void setJdbcSerializable(const Cancellation& token) override {
        if (!genericJdbc_ || !supportsTransactions_ || !autoCommit_)
            fail("无法为此 JDBC 会话启用可串行化事务。");
        if (!exchange(Operation::Serializable,{},10000,token,[](QDataStream&) {}))
            fail("JDBC 事务设置已停止。");
    }
    void setQuerySchema(const QString& schema,const Cancellation& token) override {
        QByteArray data;
        QDataStream out(&data,QIODevice::WriteOnly);
        configure(out);
        // Ignite JDBC expects an SQL-style quoted name. Generic JDBC follows the JDBC name contract.
        out<<(genericJdbc_ ? schema : '"' + schema + '"');
        if (!exchange(Operation::SetSchema,data,10000,token,[](QDataStream&) {}))
            fail("JDBC Schema 切换已取消。");
    }
    TransactionState transactionState() const override {
        if (!supportsTransactions_) return TransactionState::Unavailable;
        if (!healthy())
            return TransactionState::Unknown;
        return active_ ? TransactionState::Active : TransactionState::Idle;
    }
    void setAutoCommit(bool enabled) override {
        if (!supportsTransactions_ || enabled == autoCommit_ || (enabled && active_))
            return;
        setDriverAutoCommit(enabled);
    }
    QueryResult transaction(TransactionAction action, const Cancellation& token) override {
        QueryResult result;
        if (token && token->load()) {
            result.cancelled = true;
            return result;
        }
        if (!supportsTransactions_) {
            result.error = accessReadOnly_ ? "Access 连接使用只读浏览" : "此 JDBC 连接不支持交互式事务";
            return result;
        }
        if (action == TransactionAction::Begin) {
            if (autoCommit_)
                setDriverAutoCommit(false);
            active_ = true;
        } else if (action != TransactionAction::None && !autoCommit_) {
            result.cancelled = !exchange(action == TransactionAction::Commit ? Operation::Commit : Operation::Rollback,
                {}, 0, token, [](QDataStream&) {});
            if (!result.cancelled)
                active_ = false;
        }
        return result;
    }
    QueryResult execute(const QString& query, QueryLimits limits, const Cancellation& token) override {
        return executeBound(query, {}, limits, token);
    }
    QueryResult executeBound(const QString& query, const QVector<QVariant>& parameters,
                             QueryLimits limits, const Cancellation& token) override {
        return executeQuery(query, parameters, limits, token, Operation::Query);
    }
    QueryResult executeJdbcPage(const QString& sql, const QVector<QVariant>& args, int offset,
                                QueryLimits limits, const Cancellation& token) override {
        if (!genericJdbc_ || offset<0 || offset>1000000 || !sql.startsWith("SELECT "))
            fail("此请求不支持通用 JDBC 分页。");
        return executeQuery(sql,args,limits,token,Operation::Page,offset);
    }
    QueryResult executeJdbcCall(const QString& sql, const QVector<JdbcCallParameter>& args,
                                QueryLimits limits, const Cancellation& token, bool collectWarnings) override {
        if ((!dameng_ && !yashan_ && !db2_ && !psm_ && !xugu_) || !autoCommit_)
            fail("例程调用需要独立的 JDBC 会话。");
        if (collectWarnings && (!xugu_ || !isolated_))
            fail("虚谷会话跟踪需要独立的 JDBC 会话。");
        if (sql.isEmpty() || sql.size() > 65536 || sql.contains(QChar::Null) || args.size() > 256 ||
            limits.maxRows < 1 || limits.maxRows > 100000 || limits.maxBytes < 128 ||
            limits.maxCellBytes < 1 || limits.maxCellBytes > 1048576)
            fail("例程参数或结果缓存超出限制。");
        QByteArray data;
        QDataStream out(&data, QIODevice::WriteOnly);
        configure(out);
        out << sql << qint32(limits.maxRows) << qint32(qMin<qint64>(limits.maxBytes, 48 * 1024 * 1024))
            << qint32(limits.maxCellBytes) << qint32(readTimeout_) << quint32(args.size());
        for (const auto& arg : args) {
            const bool hasValue = arg.value.isValid() && !arg.value.isNull();
            out << arg.name << arg.typeName << qint32(arg.type) << arg.input << arg.output << hasValue;
            if (hasValue) {
                const auto binary = arg.value.userType() == QMetaType::QByteArray;
                out << binary;
                if (binary) out << arg.value.toByteArray();
                else out << arg.value.toString();
            }
            if (data.size() > maxFrame - 9) fail("例程参数超过大小上限。");
        }
        out << collectWarnings;
        QueryResult result;
        result.cancelled = !exchange(Operation::RoutineCall, data, readTimeout_ > 0 ? (readTimeout_ + 4) * 1000 : 0,
            token, [&](QDataStream& in) {
                if (collectWarnings) in >> result.error;
                readResult(in, result, limits.maxRows);
            });
        return result;
    }
    QueryResult executeJdbcWithWarnings(const QString& query,const QVector<QVariant>& args,QueryLimits limits,
                                       const Cancellation& cancel) override {
        if (!genericJdbc_ || !autoCommit_ || product_.compare("PostgreSQL",Qt::CaseInsensitive)!=0)
            fail("跟踪例程需要独立的 PostgreSQL JDBC 会话。");
        return executeQuery(query,args,limits,cancel,Operation::QueryWarnings);
    }
    JdbcDebugState jdbcDebug(const JdbcDebugRequest& request, const Cancellation& token) override {
        if (!yashan_ || !isolated_) fail("崖山调试需要独立的 JDBC 会话。");
        if (request.invocation.toUtf8().size() > 256 * 1024 || request.lines.size() > 512)
            fail("例程调用或断点超过调试上限。");
        QByteArray data;
        QDataStream out(&data, QIODevice::WriteOnly);
        configure(out);
        out << quint8(request.action) << request.invocation << request.objectId
            << qint32(request.subprogramId) << qint32(request.version) << qint32(request.lines.size());
        for (int line : request.lines) out << qint32(line);
        JdbcDebugState state;
        const auto command = request.action == JdbcDebugAction::Start ||
            (request.action >= JdbcDebugAction::Continue && request.action <= JdbcDebugAction::StepOut);
        const bool completed = exchange(Operation::YashanDebug, data, command ? 0 : 10000, token, [&](QDataStream& in) {
            qint32 subprogram = 0, line = 0, count = 0;
            in >> state.active >> state.objectId >> subprogram >> line >> count;
            state.subprogramId = subprogram;
            state.line = line;
            if (count < 0 || count > 128) fail("JDBC 调试器返回无效的调用栈。");
            for (int i = 0; i < count; ++i) {
                QString owner, method;
                qint32 frameLine = 0, block = 0;
                in >> owner >> method >> frameLine >> block;
                state.frames << QVector<QVariant>{owner, method, frameLine, block};
            }
            in >> count;
            if (count < 0 || count > 512) fail("JDBC 调试器返回无效的变量列表。");
            for (int i = 0; i < count; ++i) {
                QString name, type, value;
                bool isNull = false;
                in >> name >> type >> value >> isNull;
                state.variables << QVector<QVariant>{name, type, value, isNull};
            }
        });
        if (!completed) fail("调试已停止。");
        return state;
    }
    QueryResult readPreparedPlan(const QString &sql, QueryLimits limits, const Cancellation &token) override {
        if (!dameng_) return Database::readPreparedPlan(sql, limits, token);
        return executeQuery("EXPLAIN " + sql, {}, limits, token, Operation::DamengPlanText);
    }

private:
    QueryResult executeQuery(const QString &query, const QVector<QVariant> &parameters,
                             QueryLimits limits, const Cancellation &token, Operation operation, int offset=0) {
        if (limits.maxRows < 1 || limits.maxRows > 100000 || limits.maxBytes < 128 ||
            limits.maxCellBytes < 1 || limits.maxCellBytes > 1048576)
            fail("JDBC 结果缓存限制无效");
        if (query.size() > 16 * 1024 * 1024 || query.contains(QChar(0)) || parameters.size() > 65535)
            fail("JDBC SQL 或参数超出限制");
        const auto bytes = query.toUtf8();
        const std::string_view source(bytes.constData(), size_t(bytes.size()));
        std::string error;
        const bool trinoInline=definitionMode_ && dialect_==sql::Dialect::Trino &&
            (query.startsWith("EXPLAIN (TYPE VALIDATE) WITH FUNCTION ",Qt::CaseInsensitive) ||
             (isolated_ && query.startsWith("WITH FUNCTION \"navidog_preview_function\"",Qt::CaseInsensitive)));
        if (!cypher_ && !trinoInline && !(definitionMode_ && (sql::isCompoundDefinition(source, dialect_) || sql::isPackageDefinition(source, sql::Dialect::Oracle))) &&
            !sql::isSingleStatement(source, dialect_, error))
            fail(QString::fromStdString(error));
        if (accessReadOnly_ && !accessReadOnlyStatement(query))
            fail("Access 只读连接支持 SELECT 或 TRANSFORM 查询。");
        if (operation == Operation::Query && dameng_) {
            const auto firstByte = source.find_first_not_of(" \t\r\n");
            if (firstByte != std::string_view::npos) {
                const auto leading = source.substr(firstByte);
                const bool possibleExplain = leading[0] == 'E' || leading[0] == 'e' ||
                    leading.substr(0, 2) == "--" || leading.substr(0, 2) == "/*";
                if (possibleExplain) {
                    const auto lexed = sql::lex(source, dialect_);
                    auto token = std::find_if(lexed.tokens.begin(), lexed.tokens.end(),
                        [](const auto &item) { return item.kind != sql::TokenKind::Comment; });
                    if (token != lexed.tokens.end() && token->kind == sql::TokenKind::Word &&
                        bytes.mid(token->begin, token->end - token->begin).toUpper() == "EXPLAIN") {
                        do { ++token; } while (token != lexed.tokens.end() && token->kind == sql::TokenKind::Comment);
                        if (token != lexed.tokens.end()) {
                            const auto form = bytes.mid(token->begin, token->end - token->begin).toUpper();
                            if (form != "FOR" && form != "AS") operation = Operation::DamengPlanText;
                        }
                    }
                }
            }
        }
        QByteArray data;
        QDataStream out(&data, QIODevice::WriteOnly);
        configure(out);
        // Db2/JCC 4.33 can treat a leading newline in a PL/SQL body as an
        // empty statement (SQL0198N). Preserve all content inside the definition.
        auto submitted=db2_ && definitionMode_?query.trimmed():query;
        if (dialect_==sql::Dialect::Trino) {
            const auto lexed=sql::lex(source,dialect_);
            const auto last=std::find_if(lexed.tokens.rbegin(),lexed.tokens.rend(),
                [](const auto& token) { return token.kind!=sql::TokenKind::Comment; });
            if (last!=lexed.tokens.rend() && last->kind==sql::TokenKind::Symbol &&
                source.substr(last->begin,last->end-last->begin)==";") {
                auto statement=bytes;
                statement.remove(last->begin,last->end-last->begin);
                submitted=QString::fromUtf8(statement);
            }
        }
        if(hsql_){
            const auto lexed=sql::lex(source,dialect_);QVector<sql::Token> tokens;
            for(auto token:lexed.tokens)if(token.kind!=sql::TokenKind::Comment)tokens<<token;
            if(!tokens.isEmpty() && tokens[0].kind==sql::TokenKind::Word && bytes.mid(tokens[0].begin,tokens[0].end-tokens[0].begin).compare("DECLARE",Qt::CaseInsensitive)==0 && bytes.mid(tokens.last().begin,tokens.last().end-tokens.last().begin)!=";")submitted+="\n;";
        }
        out << submitted << qint32(limits.maxRows) << qint32(qMin<qint64>(limits.maxBytes, 48 * 1024 * 1024))
            << qint32(limits.maxCellBytes) << qint32(readTimeout_) << quint32(parameters.size());
        if (operation==Operation::Page) out<<qint32(offset);
        for (const auto& param : parameters) {
            if (param.userType()==qMetaTypeId<JdbcTypedParameter>()) {
                if (!genericJdbc_) fail("带类型的绑定参数仅用于通用 JDBC。");
                const auto typed=param.value<JdbcTypedParameter>();
                out<<quint8(9)<<qint32(typed.type);
                if (typed.value.isNull()) out<<quint8(0);
                else if (typed.value.userType()==QMetaType::QByteArray) out<<quint8(2)<<typed.value.toByteArray();
                else out<<quint8(1)<<typed.value.toString();
            } else if (!param.isValid() || param.isNull()) {
                out << quint8(0);
            } else if (param.userType() == qMetaTypeId<OracleInput>()) {
                const auto input = param.value<OracleInput>();
                if (input.kind == OracleInputKind::Number)
                    out << quint8(6) << input.bytes;
                else if (input.kind == OracleInputKind::Blob)
                    out << quint8(7) << input.bytes;
                else
                    out << quint8(8) << QString::fromUtf8(input.bytes);
            } else if (param.userType() == QMetaType::QByteArray) {
                out << quint8(2) << param.toByteArray();
            } else if (param.userType() == QMetaType::Bool) {
                out << quint8(3) << param.toBool();
            } else if (param.userType() == QMetaType::Int || param.userType() == QMetaType::LongLong ||
                       param.userType() == QMetaType::UInt ||
                       (param.userType() == QMetaType::ULongLong && param.toULongLong() <= quint64(std::numeric_limits<qint64>::max()))) {
                out << quint8(4) << param.toLongLong();
            } else if (param.userType() == QMetaType::Double || param.userType() == QMetaType::Float) {
                out << quint8(5) << param.toDouble();
            } else {
                out << quint8(1) << param.toString();
            }
            if (data.size() > maxFrame - 9)
                fail("JDBC 参数超过大小上限");
        }
        QueryResult result;
        result.cancelled = !exchange(operation, data, readTimeout_ > 0 ? (readTimeout_ + 4) * 1000 : 0,
            token, [&](QDataStream& in) {
                if (operation==Operation::QueryWarnings) in >> result.error;
                readResult(in, result, limits.maxRows);
            });
        if (genericJdbc_ && !result.cancelled) {
            result.jdbcProduct=product_;
            for (auto& part:result.moreResults) part.jdbcProduct=product_;
        }
        if (!result.cancelled && !autoCommit_) {
            const auto tokens = sql::lex(source, dialect_);
            QString first;
            for (const auto& token : tokens.tokens) {
                if (token.kind != sql::TokenKind::Comment) {
                    first = QString::fromUtf8(bytes.mid(token.begin, token.end - token.begin)).toUpper();
                    break;
                }
            }
            if (first == "ROLLBACK") {
                const auto text = query.trimmed().simplified().toUpper();
                if (!text.startsWith("ROLLBACK TO") && !text.startsWith("ROLLBACK WORK TO"))
                    active_ = false;
            } else {
                active_ = first != "COMMIT";
            }
        }
        return result;
    }

public:
    NamespaceResult dropDb2Schema(const QString& schema, const Cancellation& token) override {
        if (!db2_ || !autoCommit_ || schema.isEmpty() || schema.toUtf8().size() > 128)
            fail("Db2 Schema 删除需要独立的 JDBC 会话及有效名称。");
        NamespaceResult result;
        if (token->load()) {
            result.cancelled = true;
            return result;
        }
        QByteArray data;
        QDataStream out(&data, QIODevice::WriteOnly);
        configure(out);
        out << schema;
        try {
            if (!exchange(Operation::Db2DropSchema, data, 300000, token, [&](QDataStream& in) {
                in >> result.applied >> result.partial >> result.error;
            })) {
                result.cancelled = true;
                result.partial = true;
                result.error = "操作已停止，请刷新 Db2 目录核对实际删除结果。";
            }
        } catch (const std::exception& error) {
            result.error = QString::fromUtf8(error.what());
            result.partial = true;
        }
        return result;
    }
    QString readDb2SchemaDdl(const QString& schema, const Cancellation& token) override {
        return db2Ddl(schema,{},token);
    }
    QString readDb2TableDdl(const QString& schema, const QString& table, const Cancellation& token) override {
        if (table.isEmpty() || table.toUtf8().size() > 128) fail("请选择有效的 Db2 表名称。");
        return db2Ddl(schema,table,token);
    }
    QString db2Ddl(const QString& schema, const QString& table, const Cancellation& token) {
        if (!db2_ || !autoCommit_ || schema.isEmpty() || schema.toUtf8().size() > 128)
            fail("Db2 Schema 结构导出需要独立的 JDBC 会话及有效名称。");
        QByteArray data;
        QDataStream out(&data, QIODevice::WriteOnly);
        configure(out);
        out << schema;
        if (!table.isEmpty()) out << table;
        QString ddl;
        if (!exchange(table.isEmpty() ? Operation::Db2SchemaDdl : Operation::Db2TableDdl,
                      data, 300000, token, [&](QDataStream& in) { in >> ddl; }))
            fail("操作已停止。");
        return ddl;
    }
    QueryResult irisSource(const IrisSourceRequest& request,const Cancellation& token) override {
        if(request.className.isEmpty() || request.className.size()>1024 || request.memberName.isEmpty() ||
           request.memberName.size()>1024 || request.body.contains(QChar(0)) || request.expectedBody.contains(QChar(0)) ||
           request.body.toUtf8().size()>1048576 || request.expectedBody.toUtf8().size()>1048576)
            fail("IRIS 源码请求超出限制");
        QByteArray data;QDataStream out(&data,QIODevice::WriteOnly);configure(out);
        out<<quint8(request.action)<<request.className<<request.memberName<<request.expectedBody<<request.body;
        QueryResult result;
        result.cancelled=!exchange(Operation::IrisSource,data,readTimeout_>0?(readTimeout_+4)*1000:0,token,
            [&](QDataStream& in){readResult(in,result,1);});
        return result;
    }
    QueryResult jdbcMetadata(JdbcMetadata kind, const QString& schema, const QString& object,
                             QueryLimits limits, const Cancellation& token) override {
        if (limits.maxRows < 1 || limits.maxRows > 100000 || limits.maxBytes < 128 ||
            limits.maxCellBytes < 1 || limits.maxCellBytes > 1048576)
            fail("JDBC 元数据缓存限制无效");
        QByteArray data;
        QDataStream out(&data, QIODevice::WriteOnly);
        configure(out);
        out << quint8(kind) << schema << object << qint32(limits.maxRows)
            << qint32(qMin<qint64>(limits.maxBytes, 48 * 1024 * 1024)) << qint32(limits.maxCellBytes);
        QueryResult result;
        result.cancelled = !exchange(Operation::Metadata, data, readTimeout_ > 0 ? (readTimeout_ + 4) * 1000 : 0,
            token, [&](QDataStream& in) { readResult(in, result, limits.maxRows); });
        return result;
    }
    QStringList tables() override {
        QStringList names;
        exchange(Operation::Tables, {}, 10000, {}, [&](QDataStream& in) {
            qint32 count = 0;
            in >> count;
            if (count < 0 || count > 10000)
                fail("JDBC 返回的表数量无效");
            for (int i = 0; i < count; ++i) {
                QString name;
                in >> name;
                names << name;
            }
        });
        return names;
    }

private:
    template <typename Decode>
    bool exchange(Operation operation, const QByteArray& data, int timeout, const Cancellation& token, Decode decode) {
        if (!healthy())
            fail("JDBC 会话已断开");
        auto reply = bridge_->request(operation, session_, data, timeout, token, cancelGraceMs_);
        if (reply.cancelled)
            return false;
        QDataStream in(reply.payload);
        configure(in);
        quint8 status = 0;
        in >> status;
        if (status == 1 || status == 2) {
            QString message;
            in >> message;
            broken_ = status == 2;
            if (!message.isEmpty() && in.status() == QDataStream::Ok)
                fail(message);
        } else if (status == 3 && in.atEnd()) {
            return false;
        } else if (status == 0) {
            decode(in);
            if (in.status() == QDataStream::Ok && in.atEnd())
                return true;
        }
        broken_ = true;
        fail("JDBC 辅助进程响应格式无效");
    }
    void setDriverAutoCommit(bool enabled) {
        QByteArray data;
        data.append(enabled ? char(1) : char(0));
        exchange(Operation::AutoCommit, data, 0, {}, [](QDataStream&) {});
        autoCommit_ = enabled;
    }
    static void readResult(QDataStream& in, QueryResult& result, int maxRows) {
        auto readOne = [&in, maxRows](QueryResult& part) {
            qint32 columns = 0, rows = 0;
            in >> columns;
            if (columns < 0 || columns > maxColumns)
                fail("JDBC 结果列数无效");
            for (int i = 0; i < columns; ++i) {
                QString label, type;
                in >> label >> type;
                part.columns << label;
                part.columnTypes << type;
            }
            in >> rows;
            if (rows < 0 || rows > maxRows || (columns == 0 && rows > 0))
                fail("JDBC 结果行数无效");
            part.rows.reserve(rows);
            for (int i = 0; i < rows; ++i) {
                QVector<QVariant> row;
                row.reserve(columns);
                for (int j = 0; j < columns; ++j) {
                    quint8 tag = 0;
                    in >> tag;
                    switch (tag) {
                    case 0: row << QVariant{}; break;
                    case 1: { QString value; in >> value; row << value; break; }
                    case 2: { QByteArray value; in >> value; row << value; break; }
                    default: fail("JDBC 结果字段类型无效");
                    }
                }
                if (in.status() != QDataStream::Ok)
                    fail("JDBC 结果数据不完整");
                part.rows << std::move(row);
            }
            in >> part.affectedRows >> part.cachedBytes >> part.truncated >> part.cellTruncated;
        };
        qint32 count = 0;
        in >> count;
        if (count < 1 || count > 64)
            fail("JDBC 结果集数量无效");
        readOne(result);
        for (int i = 1; i < count; ++i) {
            QueryResult part;
            readOne(part);
            result.moreResults << std::move(part);
        }
    }

    std::shared_ptr<Bridge> bridge_;
    sql::Dialect dialect_;
    int readTimeout_;
    qint32 session_ = 0;
    QString version_, product_;
    const bool accessReadOnly_;
    bool supportsTransactions_;
    const bool cypher_, dameng_, yashan_, xugu_, psm_, isolated_, db2_, hsql_;
    const int cancelGraceMs_;
    const bool genericJdbc_;
    bool autoCommit_ = true, active_ = false, broken_ = false;
};
}

bool bundledJdbcAvailable() { return !jdbcBundle().java.isEmpty(); }

std::unique_ptr<Database> connectJdbc(const JdbcConnectionSpec& spec) {
    return std::make_unique<JdbcDatabase>(spec);
}
}
