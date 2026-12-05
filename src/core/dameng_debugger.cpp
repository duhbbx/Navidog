#include "dameng_debugger.hpp"
#include "navidog/sql.hpp"
#include "navidog/ssh_tunnel.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <algorithm>

namespace navidog {
namespace {
constexpr auto manual = "https://eco.dameng.com/document/dm/zh-cn/pm/dm8_sql-debug.html";
constexpr auto maxOutput = 256 * 1024;
constexpr auto driver = DatabaseKind::Dameng;
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QString executable() {
    if (const auto path = QStandardPaths::findExecutable("dmdbg"); !path.isEmpty()) return path;
    const auto home = qEnvironmentVariable("DM_HOME");
    if (home.isEmpty()) return {};
#ifdef Q_OS_WIN
    const auto filename = "bin/dmdbg.exe";
#else
    const auto filename = "bin/dmdbg";
#endif
    const QFileInfo candidate(QDir(home).absoluteFilePath(filename));
    return candidate.isFile() && candidate.isExecutable() ? candidate.absoluteFilePath() : QString{};
}

QString nameForCommand(const QString& name) {
    static const QRegularExpression valid(R"(\A[\p{L}_][\p{L}\p{N}_$#]*\z)");
    if (!valid.match(name).hasMatch() || name.size() > 128)
        fail("dmdbg 断点需要可用的 Schema 和例程名称。");
    return name;
}

QString invocationText(QString sql) {
    sql = sql.trimmed();
    if (sql.endsWith("\n/")) sql.chop(2);
    sql = sql.trimmed();
    const auto bytes = sql.toUtf8();
    if (bytes.isEmpty() || bytes.size() > maxOutput || bytes.contains('\0')) fail("请填写有效的单条调试调用。");
    const std::string_view source(bytes.constData(), bytes.size());
    const auto statements = sql::splitStatements(source, sql::Dialect::Oracle);
    if (statements.size() != 1) fail("dmdbg 每次只能调试一条语句或一个程序块。");
    const auto lexed = sql::lex(source, sql::Dialect::Oracle);
    const auto word = std::find_if(lexed.tokens.cbegin(), lexed.tokens.cend(),
        [](const auto& token) { return token.kind != sql::TokenKind::Comment; });
    if (word == lexed.tokens.cend() || !lexed.diagnostics.empty())
        fail("无法识别调试调用。");
    const auto first = bytes.mid(word->begin,word->end-word->begin).toUpper();
    if (first != "CALL" && first != "BEGIN" && first != "DECLARE")
        fail("请使用 CALL 或匿名程序块调试达梦例程。");
    if (!sql.endsWith(';')) sql += ';';
    if (first != "CALL") sql += "\n/";
    return sql;
}

QString breakpointName(const DebugBreakpoint& point, const SourceDefinition& definition) {
    const auto root = definition.node;
    const auto schema = point.schema.isEmpty() ? root.schema : point.schema;
    const auto name = point.routine.isEmpty() ? root.object : point.routine;
    return nameForCommand(schema) + "." + nameForCommand(name);
}

bool serverError(const QString& text) {
    static const QRegularExpression pattern(
        R"((?:^|\n)\s*(?:\[-\d+\]|ERROR(?:\s|:)|Error Code|No line|No method|Unknown command|语法分析出错|登录失败))",
        QRegularExpression::CaseInsensitiveOption);
    return pattern.match(text).hasMatch();
}
}

struct DamengDebugger::Impl {
    explicit Impl(ConnectionProfile value) : profile(std::move(value)) {}
    ConnectionProfile profile;
    std::unique_ptr<SshTunnel> tunnel;
    QProcess process;
    QByteArray pending;
    DebugCapabilities capabilities;
    DebugStart request;
    DebugSnapshot reply;
    Cancellation target;
    QVector<DebugBreakpoint> installed;
    QMap<QString,QString> installedIds;
    QStringList watches;
    int frame = 0;
    bool promptReady = false;
    bool executionStarted = false;
    bool paused = false;

    QString hidden(QString text) const {
        if (!profile.password.isEmpty()) text.replace(profile.password, QStringLiteral("[已隐藏]"));
        return text.left(maxOutput);
    }

    void append(const QString& value) {
        if (!value.isEmpty()) reply.output = (reply.output + value + '\n').right(maxOutput);
    }

    QString receive(const QRegularExpression& end, const Cancellation& cancel, int timeoutMs) {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < timeoutMs) {
            if ((cancel && cancel->load()) || (target && target->load())) fail("调试已停止。");
            pending += process.readAll();
            if (pending.size() > maxOutput) fail("dmdbg 单次输出超过缓存上限。");
            const auto text = QString::fromLocal8Bit(pending);
            const auto match = end.match(text);
            if (match.hasMatch()) {
                pending.clear();
                return hidden(text.left(match.capturedStart()).trimmed());
            }
            if (process.state() == QProcess::NotRunning)
                fail("dmdbg 已退出。" + hidden(text));
            process.waitForReadyRead(60);
        }
        fail("等待 dmdbg 响应超时。");
    }

    void send(const QString& text) {
        const auto data = (text + '\n').toLocal8Bit();
        if (process.state() != QProcess::Running || process.write(data) != data.size())
            fail("无法向 dmdbg 写入命令。");
    }

    static const QRegularExpression& prompt() {
        static const QRegularExpression pattern(R"((?:\A|\n)\s*DBG>\s*\z)");
        return pattern;
    }

    QString command(const QString& text, const Cancellation& cancel, int timeoutMs = 8000) {
        if (!promptReady) fail("dmdbg 尚未就绪。");
        promptReady = false;
        send(text);
        auto response = receive(prompt(),cancel,timeoutMs);
        promptReady = true;
        return response;
    }

    void open(const Cancellation& cancel) {
        const auto path = executable();
        if (path.isEmpty()) fail("未找到官方 dmdbg 可执行文件。");
        QString server = profile.host;
        int port = profile.port;
        if (profile.ssh.enabled) {
            tunnel = openSshTunnel(profile);
            server = "127.0.0.1";
            port = tunnel->port();
        }
        if (server.contains(':') && !server.startsWith('[')) server = "[" + server + "]";
        server += ":" + QString::number(port);
        if (!QRegularExpression(R"(\A[A-Za-z0-9._:\[\]-]+\z)").match(server).hasMatch() ||
            port < 1 || port > 65535) fail("dmdbg 服务器地址或端口无效。");
        for (const auto& value : {profile.user,profile.password})
            if (value.contains('\n') || value.contains('\r') || value.contains(QChar::Null))
                fail("dmdbg 交互登录要求用户名和密码不含换行或空字符。");
        process.setProcessChannelMode(QProcess::MergedChannels);
        process.start(path,QStringList{});
        if (!process.waitForStarted(5000)) fail("无法启动 dmdbg：" + process.errorString());
        const auto waitFor = [&](const QString& label) {
            const QRegularExpression requested("(?:" + label + R"()\s*[:：]\s*\z)",
                                              QRegularExpression::CaseInsensitiveOption);
            const auto response = receive(requested,cancel,10000);
            if (serverError(response)) fail("dmdbg 登录失败。");
        };
        receive(prompt(),cancel,8000);
        send("LOGIN");
        waitFor("server|服务器"); send(server);
        waitFor("user name|username|用户名"); send(profile.user);
        waitFor("password|密码"); send(profile.password);
        waitFor("ssl path|ssl 路径"); send({});
        waitFor("ssl password|ssl 密码"); send({});
        const auto result = receive(prompt(),cancel,15000);
        if (serverError(result) || !QRegularExpression("login time|登录|normal open|普通打开",
                QRegularExpression::CaseInsensitiveOption).match(result).hasMatch())
            fail("dmdbg 登录未得到成功确认。请核对凭据和服务端调试配置。");
        promptReady = true;
    }

    void shutdown() {
        target.reset();
        if (process.state() != QProcess::NotRunning) {
            if (promptReady) {
                try {
                    if (paused) command("KILL",cancellation(),1200);
                    if (executionStarted) {
                        const auto prepared = command("SQL ROLLBACK;",cancellation(),1200);
                        if (!serverError(prepared)) command("R",cancellation(),1200);
                    }
                    send("Q");
                    process.waitForFinished(1000);
                } catch (...) {}
            }
            if (process.state() != QProcess::NotRunning) {
                process.kill();
                process.waitForFinished(2000);
            }
        }
        pending.clear();
        tunnel.reset();
        promptReady = false;
        paused = false;
        executionStarted = false;
        installed.clear();
        installedIds.clear();
        frame = 0;
    }

    void setBreakpoints(const QVector<DebugBreakpoint>& requested, const Cancellation& cancel) {
        if (requested.size() > 64) fail("dmdbg 最多设置 64 个断点。");
        const auto keyFor = [&](const DebugBreakpoint& point) {
            if (point.line < 1 || point.line > 1000000)
                fail("dmdbg 断点行号不在有效范围。");
            return breakpointName(point,request.definition) + ":" + QString::number(point.line);
        };
        QSet<QString> current;
        for (const auto& point : requested) {
            if (point.enabled) {
                if (!point.condition.isEmpty() || point.hitCount)
                    fail("dmdbg 支持行断点。请清除断点条件和命中次数。");
                current.insert(keyFor(point));
            }
        }
        for (const auto& point : std::as_const(installed)) {
            const auto key = keyFor(point);
            if (current.contains(key)) continue;
            if (!installedIds.contains(key)) fail("断点等待编译加载，结束后可重新设置。");
            const auto result = command("D " + installedIds.take(key),cancel);
            if (serverError(result)) fail(result);
        }
        QVector<DebugBreakpoint> next;
        static const QRegularExpression breakpoint(R"(Breakpoint\s+(\d+)\s+at\b)",
                                                   QRegularExpression::CaseInsensitiveOption);
        for (const auto& point : requested) {
            if (!point.enabled) continue;
            const auto key = keyFor(point);
            if (std::none_of(installed.cbegin(),installed.cend(),[&](const auto& old){return keyFor(old)==key;})) {
                const auto result = command("B " + key,cancel);
                const auto id = breakpoint.match(result);
                if (id.hasMatch()) installedIds.insert(key,id.captured(1));
                else if (!result.contains("future load method",Qt::CaseInsensitive))
                    fail(result.isEmpty() ? "dmdbg 未确认断点。" : result);
            }
            next << point;
        }
        installed = std::move(next);
    }

    DebugVariable variable(const DebugVariable& entry, const Cancellation& cancel) {
        auto next = entry;
        // Restrict PRINT to names, record members and array positions.
        static const QRegularExpression pattern(R"(\A[\p{L}_][\p{L}\p{N}_$#]*(?:\.[\p{L}_][\p{L}\p{N}_$#]*|\[\d{1,9}\])*\z)");
        if (!pattern.match(next.name).hasMatch() || next.name.size() > 256) {
            next.error = "请输入变量名、成员路径或数组下标。";
            return next;
        }
        const auto result = command("P " + next.name,cancel);
        static const QRegularExpression printed(R"((?:\A|\n)\$\d+\s*=\s*([\s\S]*)\z)");
        const auto match = printed.match(result);
        if (match.hasMatch()) {
            next.value = match.captured(1).left(4096);
            next.isNull = next.value == "NULL";
        } else next.error = result.isEmpty() ? "变量在当前帧不可见。" : result.left(4096);
        return next;
    }

    void collect(int selection, const Cancellation& cancel) {
        const auto trace = command("BT",cancel);
        static const QRegularExpression stack(R"((?:\A|\n)\s*#(\d+)\s+([^\s(]+)([^\r\n]*?)\s+line\s*:?\s*(\d+))",
                                              QRegularExpression::CaseInsensitiveOption);
        auto matches = stack.globalMatch(trace);
        QVector<DebugFrame> frames;
        while (matches.hasNext() && frames.size() < 64) {
            const auto match = matches.next();
            const auto method = match.captured(2);
            const auto root = request.definition.node;
            const auto schema = method.contains('.') ? method.section('.',0,0) : root.schema;
            const auto name = method.section('.',-1);
            const bool same = schema == root.schema && name == root.object;
            frames << DebugFrame{int(frames.size()),match.captured(4).toInt(),name,schema,same?root.key:QString{},
                                 match.captured(3).trimmed(),match.captured(1).toInt()};
        }
        if (frames.isEmpty()) fail("dmdbg 未返回有效调用栈。");
        reply.frames = frames;
        const auto& selected = frames[qBound(0,selection,int(frames.size())-1)];
        while (frame != selected.engineFrame) {
            const auto older = frame < selected.engineFrame;
            const auto moved = command(older ? "UP" : "DOWN",cancel);
            if (serverError(moved) || !stack.match(moved).hasMatch()) fail("dmdbg 无法选择调用栈帧。");
            frame += older ? 1 : -1;
        }
        reply.selectedFrame = selected.index;
        reply.line = selected.line;
        reply.routine = selected.routine;
        reply.schema = selected.schema;
        reply.sourceKey = selected.key;
        const auto& root = request.definition.node;
        const bool same = selected.routine == root.object && selected.schema == root.schema;
        reply.source = same ? (request.definition.debugSql.isEmpty() ? request.definition.sql : request.definition.debugSql) : QString{};
        reply.variables.clear();
        if (same) {
            for (const auto& entry : discoverDebugVariables(reply.source,driver,reply.line,request.definition.parameters)) {
                if (reply.variables.size() >= 32) break;
                reply.variables << variable(entry,cancel);
            }
        }
        reply.watches.clear();
        for (const auto& watch : std::as_const(watches)) {
            DebugVariable entry;
            entry.name = watch;
            reply.watches << variable(entry,cancel);
        }
    }

    DebugSnapshot run(const QString& action, const Cancellation& cancel) {
        executionStarted = true;
        reply.output.clear();
        const auto output = command(action,cancel,60000);
        append(output);
        if (serverError(output)) fail(output);
        static const QRegularExpression location(R"((?:\A|\n)[^\r\n]*\bline\s*:?\s*\d+\s*@\{)",
                                                  QRegularExpression::CaseInsensitiveOption);
        paused = location.match(output).hasMatch();
        frame = 0;
        reply.state = paused ? DebugState::Paused : DebugState::Finished;
        if (paused) collect(0,cancel);
        else shutdown();
        return reply;
    }

    DebugSnapshot failed(const std::exception& error, const Cancellation& cancel) {
        const auto stopped = (target && target->load()) || (cancel && cancel->load());
        reply.state = stopped ? DebugState::Stopped : DebugState::Error;
        if (!stopped) reply.error = hidden(QString::fromUtf8(error.what()));
        shutdown();
        return reply;
    }
};

DamengDebugger::DamengDebugger(ConnectionProfile profile) : impl_(std::make_unique<Impl>(std::move(profile))) {}
DamengDebugger::~DamengDebugger() { impl_->shutdown(); }

DebugCapabilities DamengDebugger::inspect(const CatalogNode& node, const Cancellation& cancel) {
    auto& d = *impl_;
    auto state = debugCapabilities(driver);
    state.checks = {
        {"官方 dmdbg", "将达梦客户端的 bin 加入 PATH，或设置 DM_HOME。",manual,!executable().isEmpty(),true},
        {"例程类型", "请选择无包归属的达梦函数或存储过程。",{},isRoutineObject(node.kind) && !isPackageMember(node),true},
        {"连接权限", "请使用允许执行例程的直连或 SSH。",{},!d.profile.readOnly && !d.profile.http.enabled,true},
        {"传输", "此调试入口需要可由 dmdbg 使用的非 TLS 连接。",manual,!d.profile.tls,true},
        {"服务端调试包", "服务端需已完成 SP_INIT_DBG_SYS(1) 并授予调试权限。",manual,false,false}
    };
    state.ready = !cancel->load() && std::all_of(state.checks.cbegin(),state.checks.cend(),
        [](const auto& check){return !check.required || check.passed;});
    if (state.ready) state.level = DebugLevel::Interactive;
    d.capabilities = state;
    return state;
}

DebugSnapshot DamengDebugger::start(const DebugStart& request, const QVector<DebugBreakpoint>& points,
                                   const QStringList& watches, const Cancellation& cancel, const Cancellation& target) {
    auto& d = *impl_;
    d.reply = {};
    try {
        if (!d.capabilities.ready || request.inContext || !request.definition.exists)
            fail("请先检查 dmdbg 环境，再从已保存例程启动调试。");
        if (watches.size() > 32) fail("dmdbg 最多监视 32 个变量。");
        const auto sql = invocationText(request.invocation);
        d.request = request;
        d.target = target;
        d.watches = watches;
        d.reply.routine = request.definition.node.object;
        d.reply.schema = request.definition.node.schema;
        d.open(cancel);
        const auto prepared = d.command("SQL " + sql,cancel);
        if (serverError(prepared)) fail(prepared);
        auto initial = points;
        // Pausing on entry makes Step Into available before an explicit breakpoint.
        if (std::none_of(initial.cbegin(),initial.cend(),[](const auto& point){return point.enabled;})) {
            const auto entry = d.command("B 1",cancel);
            if (serverError(entry)) fail(entry);
        } else d.setBreakpoints(initial,cancel);
        return d.run("R",cancel);
    } catch (const std::exception& e) { return d.failed(e,cancel); }
}

DebugSnapshot DamengDebugger::advance(DebugCommand action, const Cancellation& cancel) {
    auto& d = *impl_;
    try {
        if (!d.paused) fail("dmdbg 未暂停。");
        if (d.frame != 0) d.collect(0,cancel);
        switch (action) {
        case DebugCommand::Continue: return d.run("C",cancel);
        case DebugCommand::StepInto: return d.run("S",cancel);
        case DebugCommand::StepOver: return d.run("N",cancel);
        case DebugCommand::StepOut: return d.run("F",cancel);
        }
        fail("未知的 dmdbg 命令。");
    } catch (const std::exception& e) { return d.failed(e,cancel); }
}

DebugSnapshot DamengDebugger::refresh(int frame, const QVector<DebugBreakpoint>& points,
                                     const QStringList& watches,const Cancellation& cancel) {
    auto& d = *impl_;
    if (!d.paused) return d.reply;
    d.reply.output.clear();
    try {
        if (watches.size() > 32) fail("dmdbg 最多监视 32 个变量。");
        d.setBreakpoints(points,cancel);
        d.watches = watches;
        d.collect(frame,cancel);
        d.reply.error.clear();
    } catch (const std::exception& e) {
        if (!d.promptReady || cancel->load()) return d.failed(e,cancel);
        d.reply.error = d.hidden(QString::fromUtf8(e.what()));
    }
    return d.reply;
}

DebugSnapshot DamengDebugger::stop() {
    auto& d = *impl_;
    d.shutdown();
    d.reply.output.clear();
    d.reply.state = DebugState::Stopped;
    for (auto& variable : d.reply.variables) variable.stale = true;
    for (auto& watch : d.reply.watches) watch.stale = true;
    return d.reply;
}

std::optional<DebugSnapshot> DamengDebugger::heartbeat() {
    auto& d = *impl_;
    if (!d.paused || d.process.state() != QProcess::NotRunning) return std::nullopt;
    const auto error = std::runtime_error("dmdbg 调试会话已退出。");
    return d.failed(error,cancellation());
}
}
