#include "mysql_routine_debugger.hpp"
#include "navidog/database_sql.hpp"
#include "navidog/sql.hpp"
#include "navidog/sql/compiler/conversion.hpp"
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QUuid>
#include <algorithm>
#include <chrono>
#include <future>
#include <thread>

namespace navidog {
namespace {
namespace compiler = sql::compiler;
using Kind = compiler::ProceduralKind;
constexpr int maxSourceBytes = 256 * 1024;
constexpr int maxCompiledBytes = 1024 * 1024;
constexpr int maxPoints = 512;
constexpr int maxVariables = 48;
constexpr int maxValueBytes = 128;
constexpr int maxEventBytes = 16 * 1024;
constexpr int maxRunMilliseconds = 60000;

[[noreturn]] void fail(const QString &message) {
    throw std::runtime_error(message.toStdString());
}

QString text(std::string_view s) {
    return QString::fromUtf8(s.data(), static_cast<int>(s.size()));
}

QString quote(const QString &name) {
    return quoteIdentifier(name, DatabaseKind::MySQL);
}

QString valueSql(const QVariant &value) {
    if (!value.isValid())
        return "NULL";
    const auto bytes = value.toString().toUtf8();
    if (bytes.size() > 4096)
        fail("单个调试参数最多 4 KB。");
    return "CONVERT(X'" + QString::fromLatin1(bytes.toHex()) +
           "' USING utf8mb4)";
}

QueryResult run(Database &db, const QString &statement,
                const Cancellation &cancel,
                QueryLimits limits = {1, maxEventBytes + 1024, maxEventBytes}) {
    if (cancel->load())
        fail("调试操作已停止。");
    auto result = db.executeDefinition(statement, limits, cancel);
    if (result.cancelled)
        fail("调试操作已停止。");
    if (!result.error.isEmpty())
        fail(result.error);
    return result;
}

const QVector<QVariant> firstRow(const QueryResult &result) {
    if (result.rows.size() != 1 || result.truncated || result.cellTruncated)
        fail("测试库未返回完整的调试状态。");
    return result.rows.front();
}

struct Capture {
    DebugVariable variable;
    bool binary;
};

struct Point {
    int line;
    QVector<Capture> captures;
};

struct Plan {
    QString definition;
    QVector<Point> points;
    int parameters = 0;
    bool function = false;
};

class Instrumentation {
  public:
    Instrumentation(const DebugStart &start, QString procedure, QString hook, DatabaseKind driver,
                    const Cancellation &cancel)
        : source_(start.definition.sql.toUtf8()),
          procedure_(std::move(procedure)), hook_(std::move(hook)) {
        if (source_.isEmpty() || source_.size() > maxSourceBytes)
            fail("请读取完整的例程定义（上限 256 KB）。");
        const auto modes = start.definition.sqlMode.split(',');
        compiler::LanguageOptions options;
        const bool maria = driver == DatabaseKind::MariaDB;
        if (maria && modes.contains("ORACLE"))
            fail("MariaDB 测试副本目前支持 SQL/PSM 例程。Oracle 模式可使用辅助调试。");
        options.mysqlAnsiQuotes = modes.contains("ANSI_QUOTES");
        options.mysqlNoBackslashEscapes =
            modes.contains("NO_BACKSLASH_ESCAPES");
        options.mysqlPipesAsConcat = modes.contains("PIPES_AS_CONCAT");
        options.mysqlIgnoreSpace = modes.contains("IGNORE_SPACE");
        options.shouldStop = [cancel] { return cancel->load(); };
        // The lightweight lexer is used only for detecting constructs whose
        // semantics are affected by instrumentation. Insertion offsets come
        // from the dialect compiler, never from splitting on semicolons.
        if (options.mysqlAnsiQuotes || options.mysqlNoBackslashEscapes)
            fail("测试副本暂不支持 ANSI_QUOTES 或 NO_BACKSLASH_ESCAPES 例程。");
        const std::string source(source_.constData(),
                                 static_cast<size_t>(source_.size()));
        for (const auto &token : sql::lex(source, sql::Dialect::MySQL).tokens) {
            const auto spelling = text(std::string_view(source).substr(
                token.begin, token.end - token.begin));
            if (token.kind == sql::TokenKind::Comment &&
                spelling.startsWith("/*!"))
                reject(token.begin, "MySQL 可执行注释");
            if (token.kind == sql::TokenKind::Word &&
                unsupportedFunctions().contains(spelling.toUpper()))
                reject(token.begin, spelling);
        }
        auto compiled =
            compiler::compileRoutine(maria ? compiler::Dialect::MariaDB : compiler::Dialect::MySQL, source, options);
        if (!compiled.ok()) {
            if (cancel->load())
                fail("调试操作已停止。");
            if (!compiled.diagnostics.empty()) {
                const auto &diagnostic = compiled.diagnostics.front();
                reject(diagnostic.range.begin, text(diagnostic.message));
            }
            fail("无法分析 MySQL 例程定义。");
        }
        ast_ = std::move(compiled.ast);
        if (ast_.mySqlTrigger || ast_.mysqlEvent || ast_.parameters.size() > maxVariables ||
            ast_.function != (start.definition.node.kind == "function"))
            fail("测试副本支持最多 48 个参数的 MySQL 存储函数和存储过程。");
        if (ast_.function) {
            // Names must not shadow any local variable or source label.
            const auto folded = QString::fromUtf8(source_).toCaseFolded();
            for (int i = 0; i <= maxPoints; ++i) {
                returnValue_ = "nd_dbg_ret" + QString::number(i);
                returnBlock_ = "nd_dbg_end" + QString::number(i);
                if (!folded.contains(returnValue_) && !folded.contains(returnBlock_)) break;
                if (i == maxPoints) fail("无法分配例程测试副本的内部名称。");
            }
        }
    }

    Plan build() {
        const auto &root = ast_.nodes.at(ast_.body);
        visit(ast_.body, false);
        if (points_.isEmpty())
            fail("例程没有可设置断点的语句。");

        QStringList parameters;
        for (auto id : ast_.parameters)
            parameters << slice(ast_.symbols.at(id).origin).trimmed();
        if (ast_.function) {
            const auto type = slice(ast_.result.origin).trimmed();
            if (type.isEmpty() || type.contains(';')) fail("未能读取完整的函数返回类型。");
            parameters << "OUT " + quote(returnValue_) + " " + type;
        }
        auto body =
            source_.mid(static_cast<int>(root.origin.begin),
                        static_cast<int>(root.origin.end - root.origin.begin));
        std::stable_sort(edits_.begin(), edits_.end(), [](const auto& a, const auto& b) {
            return a.begin < b.begin;
        });
        for (auto it = edits_.crbegin(); it != edits_.crend(); ++it)
            body.replace(static_cast<int>(it->begin - root.origin.begin),
                         static_cast<int>(it->end - it->begin), it->text);
        const auto rootText = slice(root.origin);
        // Single-statement procedures have a synthetic block in the AST.
        const bool compound =
            rootText.startsWith("BEGIN", Qt::CaseInsensitive) ||
            !ast_.scopes.at(root.scope).label.empty();
        if (ast_.function)
            body = quote(returnBlock_).toUtf8() + ": BEGIN\n" + body +
                   (body.trimmed().endsWith(';') ? "\n" : ";\n") +
                   "SIGNAL SQLSTATE '2F005' SET MESSAGE_TEXT='Stored function ended without RETURN';\nEND " +
                   quote(returnBlock_).toUtf8();
        else if (!compound)
            body = "BEGIN\n" + body +
                   (body.trimmed().endsWith(';') ? "\nEND" : ";\nEND");
        auto definition = "CREATE PROCEDURE " + procedure_ + "(" +
                          parameters.join(", ") + ") SQL SECURITY INVOKER\n" +
                          QString::fromUtf8(body);
        if (definition.toUtf8().size() > maxCompiledBytes)
            fail("测试副本 SQL 超过 1 MB。");
        return {std::move(definition), std::move(points_),
                static_cast<int>(ast_.parameters.size()), ast_.function};
    }

  private:
    QByteArray source_;
    QString procedure_, hook_, returnValue_, returnBlock_;
    compiler::RoutineAst ast_;
    QVector<Point> points_;
    struct Edit { std::size_t begin, end; QByteArray text; };
    std::vector<Edit> edits_;

    static const QSet<QString> &unsupportedFunctions() {
        static const QSet<QString> functions = {
            "ROW_COUNT",     "FOUND_ROWS",        "SQL_CALC_FOUND_ROWS",
            "WARNING_COUNT", "ERROR_COUNT",       "GET_LOCK",
            "RELEASE_LOCK",  "RELEASE_ALL_LOCKS", "IS_FREE_LOCK",
            "IS_USED_LOCK"};
        return functions;
    }
    QString slice(compiler::SourceRange range) const {
        return QString::fromUtf8(source_.constData() + range.begin,
                                 static_cast<int>(range.end - range.begin));
    }
    int line(std::size_t offset) const {
        const auto end =
            source_.cbegin() +
            std::min(offset, static_cast<std::size_t>(source_.size()));
        return 1 + static_cast<int>(std::count(source_.cbegin(), end, '\n'));
    }
    [[noreturn]] void reject(std::size_t offset, const QString &reason) const {
        fail(QString("第 %1 行暂不能生成测试副本：%2")
                 .arg(line(offset))
                 .arg(reason));
    }

    void point(const compiler::ProceduralAstNode &node) {
        if (points_.size() >= maxPoints)
            fail("测试副本最多支持 512 个可执行位置。");
        Point entry{line(node.origin.begin), {}};
        QSet<QString> captured;
        QStringList values;
        for (auto scope = node.scope; scope;
             scope = ast_.scopes.at(scope).parent) {
            for (auto id : ast_.scopes.at(scope).symbols) {
                const auto &symbol = ast_.symbols.at(id);
                const bool parameter =
                    symbol.kind == compiler::SymbolKind::Parameter ||
                    symbol.kind == compiler::SymbolKind::OutputParameter;
                if ((!parameter &&
                     symbol.kind != compiler::SymbolKind::Variable) ||
                    symbol.origin.begin > node.origin.begin)
                    continue;
                auto name = text(symbol.name);
                if (captured.contains(name.toCaseFolded()))
                    continue;
                captured.insert(name.toCaseFolded());
                if (entry.captures.size() >= maxVariables)
                    reject(node.origin.begin, "当前作用域超过 48 个变量");
                DebugVariable variable;
                variable.name = name;
                variable.type = slice(symbol.type.origin);
                variable.parameter = parameter;
                const auto type = variable.type.toUpper();
                const bool binary =
                    type.contains("BINARY") || type.contains("BLOB") ||
                    type.startsWith("BIT") || type.startsWith("GEOMETRY");
                entry.captures.push_back({std::move(variable), binary});
                const auto bytes =
                    binary ? "CAST(" + quote(name) + " AS BINARY)"
                           : "CONVERT(" + quote(name) + " USING utf8mb4)";
                const auto encoded = "TO_BASE64(LEFT(CAST(" + bytes +
                                     " AS BINARY)," +
                                     QString::number(maxValueBytes) + "))";
                values << "JSON_ARRAY(" + encoded + ", OCTET_LENGTH(" + bytes +
                              ")>" + QString::number(maxValueBytes) + ")";
            }
        }
        points_ << std::move(entry);
        const auto call = "CALL " + hook_ + "(" +
                          QString::number(points_.size()) + ", JSON_ARRAY(" +
                          values.join(",") + ")); ";
        edits_.push_back({node.origin.begin, node.origin.begin, call.toUtf8()});
    }

    void visit(std::uint32_t id, bool branch) {
        const auto &node = ast_.nodes.at(id);
        switch (node.kind) {
        case Kind::Block:
        case Kind::Declare:
        case Kind::CaseWhen:
            break;
        case Kind::If:
            // ELSEIF is part of the enclosing IF grammar. Its branch
            // statements are instrumented independently.
            if (!branch)
                point(node);
            break;
        case Kind::Case:
        case Kind::While:
        case Kind::Repeat:
        case Kind::Loop:
        case Kind::Assign:
        case Kind::Exit:
        case Kind::Continue:
        case Kind::MySqlSignal:
            point(node);
            break;
        case Kind::MySqlSetAssignments:
            if (std::any_of(node.children.begin(), node.children.end(), [&](auto child) {
                    return ast_.nodes.at(child).kind != Kind::Assign;
                }))
                reject(node.origin.begin, "调试器暂不支持写入会话变量");
            point(node);
            return;
        case Kind::Return:
            if (!ast_.function || node.expression.end <= node.expression.begin)
                reject(node.origin.begin, "无法确定函数返回表达式");
            point(node);
            edits_.push_back({node.origin.begin, node.expression.end,
                ("SET " + quote(returnValue_) + " = " + slice(node.expression) +
                    "; LEAVE " + quote(returnBlock_)).toUtf8()});
            return;
        case Kind::Sql: {
            static const QRegularExpression allowed(
                "^\\s*(SELECT|INSERT|UPDATE|DELETE|WITH|REPLACE)\\b",
                QRegularExpression::CaseInsensitiveOption);
            const auto statement = slice(node.origin);
            if (!allowed.match(statement).hasMatch())
                reject(node.origin.begin,
                       "当前版本支持查询和常规 DML，事务控制、DDL、动态 SQL "
                       "和子过程调用暂不支持");
            static const QRegularExpression external(
                "\\b(?:OUTFILE|DUMPFILE)\\b",
                QRegularExpression::CaseInsensitiveOption);
            if (external.match(statement).hasMatch())
                reject(node.origin.begin, "写入服务器文件");
            point(node);
            break;
        }
        default:
            reject(node.origin.begin,
                   "该例程语句暂不支持（含游标、异常处理和诊断区操作）");
        }
        for (auto child : node.children) {
            // SIGNAL owns expressions with separate nodes, not statements.
            if (node.kind != Kind::MySqlSignal)
                visit(child, false);
        }
        for (auto child : node.otherwise) {
            const auto &alternative = ast_.nodes.at(child);
            visit(child, node.kind == Kind::If &&
                             alternative.kind == Kind::If &&
                             slice(alternative.origin)
                                 .startsWith("ELSEIF", Qt::CaseInsensitive));
        }
    }
};

QString helperSql(const QString &name, const QString &mailbox) {
    // NOW() can be fixed for the duration of CALL. Counting quiet polls
    // against a heartbeat serial also works on servers with sysdate-is-now.
    return "CREATE PROCEDURE " + name +
           "(IN point_no INT, IN snapshot_bytes VARBINARY(16384)) SQL SECURITY "
           "INVOKER\n"
           "BEGIN\n"
           "  DECLARE seen BIGINT DEFAULT -1;\n"
           "  DECLARE pulse BIGINT;\n"
           "  DECLARE quiet_checks INT DEFAULT 0;\n"
           "  DECLARE released, end_run BOOLEAN DEFAULT FALSE;\n"
           "  UPDATE " +
           mailbox +
           " SET event_id=event_id+1, point=point_no, payload=snapshot_bytes;\n"
           "  debug_wait: LOOP\n"
           "    SELECT heartbeat, acknowledged=event_id, stopped INTO pulse, "
           "released, end_run FROM " +
           mailbox +
           ";\n"
           "    IF released OR end_run OR quiet_checks>=2250 THEN LEAVE "
           "debug_wait; END IF;\n"
           "    SET quiet_checks=IF(pulse=seen, quiet_checks+1, 0), "
           "seen=pulse;\n"
           "    DO SLEEP(0.02);\n"
           "  END LOOP;\n"
           "  IF NOT released OR end_run THEN\n"
           "    SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT='Navidog test debug "
           "paused without a controller';\n"
           "  END IF;\n"
           "END";
}
} // namespace

struct MySqlRoutineDebugger::Impl {
    ConnectionProfile profile;
    DebugSession::Factory factory;
    std::unique_ptr<Database> control;
    DebugSnapshot snapshot;
    QVector<DebugBreakpoint> breakpoints;
    Plan plan;
    QString copy, hook, mailbox, serverUuid;
    bool ready = false, hasMailbox = false, hasHook = false, hasCopy = false;
    qlonglong event = 0;
    unsigned long long targetId = 0;
    Cancellation targetCancel;
    std::thread target;
    struct Execution { QString error, output; };
    std::future<Execution> result;

    void stale() {
        for (auto &variable : snapshot.variables)
            variable.stale = true;
    }

    void cleanup(bool abort) {
        auto bestEffort = [this](const QString &sql) {
            try {
                run(*control, sql, cancellation());
                return true;
            } catch (...) {
                return false;
            }
        };
        if (abort && target.joinable()) {
            if (control && control->healthy()) {
                bestEffort("UPDATE " + mailbox + " SET stopped=1");
                if (targetId)
                    bestEffort("KILL QUERY " + QString::number(targetId));
            }
            targetCancel->store(true);
        }
        if (target.joinable())
            target.join();
        targetId = 0;
        auto drop = [&](bool &created, const QString &sql) {
            if (created && control && bestEffort(sql))
                created = false;
        };
        if ((!control || !control->healthy()) &&
            (hasCopy || hasHook || hasMailbox)) {
            control.reset();
            try {
                auto next = factory(profile);
                const auto identity = firstRow(
                    run(*next, "SELECT " + mySqlServerIdentityExpression(profile.driver), cancellation()));
                if (identity.value(0).toString() == serverUuid) {
                    run(*next, "SET SESSION lock_wait_timeout=3",
                        cancellation());
                    control = std::move(next);
                }
            } catch (...) {
            }
        }
        drop(hasCopy, "DROP PROCEDURE IF EXISTS " + copy);
        drop(hasHook, "DROP PROCEDURE IF EXISTS " + hook);
        drop(hasMailbox, "DROP TABLE IF EXISTS " + mailbox);
        if (hasCopy || hasHook || hasMailbox) {
            snapshot.output = "清理测试副本失败，请在测试库清理以下对象：";
            if (hasCopy)
                snapshot.output += "\nDROP PROCEDURE IF EXISTS " + copy + ";";
            if (hasHook)
                snapshot.output += "\nDROP PROCEDURE IF EXISTS " + hook + ";";
            if (hasMailbox)
                snapshot.output += "\nDROP TABLE IF EXISTS " + mailbox + ";";
        } else {
            snapshot.output.clear();
        }
        control.reset();
        ready = false;
    }

    DebugSnapshot failure(const QString &error) {
        snapshot.state = DebugState::Error;
        snapshot.error = error;
        stale();
        cleanup(true);
        return snapshot;
    }

    void resume(const Cancellation &cancel) {
        run(*control,
            "UPDATE " + mailbox + " SET acknowledged=" +
                QString::number(event) + ", heartbeat=heartbeat+1",
            cancel);
    }

    void capture(int point, const QByteArray &payload) {
        if (point < 1 || point > plan.points.size())
            fail("测试副本返回了无效的暂停位置。");
        const auto &where = plan.points[point - 1];
        const auto json = QJsonDocument::fromJson(payload);
        if (!json.isArray() || json.array().size() != where.captures.size())
            fail("测试副本返回了无效的变量快照。");
        const auto old = std::move(snapshot.variables);
        snapshot.variables.clear();
        for (int j = 0; j < where.captures.size(); ++j) {
            const auto &capture = where.captures[j];
            auto variable = capture.variable;
            const auto item = json.array().at(j).toArray();
            variable.isNull = item.at(0).isNull();
            if (!variable.isNull) {
                const auto bytes =
                    QByteArray::fromBase64(item.at(0).toString().toLatin1());
                variable.value = capture.binary
                                     ? "0x" + QString::fromLatin1(bytes.toHex())
                                     : QString::fromUtf8(bytes);
                if (item.at(1).toInt() != 0 || item.at(1).toBool())
                    variable.value += "…";
            }
            const auto prior =
                std::find_if(old.cbegin(), old.cend(), [&](const auto &before) {
                    return before.name == variable.name &&
                           before.type == variable.type;
                });
            variable.changed =
                prior != old.cend() && (prior->isNull != variable.isNull ||
                                        prior->value != variable.value);
            snapshot.variables << std::move(variable);
        }
        snapshot.line = where.line;
        snapshot.state = DebugState::Paused;
    }

    DebugSnapshot wait(bool singleStep, const Cancellation &cancel) {
        QElapsedTimer elapsed;
        elapsed.start();
        while (!cancel->load() && elapsed.elapsed() < maxRunMilliseconds) {
            if (result.wait_for(std::chrono::seconds(0)) ==
                std::future_status::ready) {
                const auto finished = result.get();
                snapshot.state =
                    finished.error.isEmpty() ? DebugState::Finished : DebugState::Error;
                snapshot.error = finished.error;
                stale();
                cleanup(false);
                if (!finished.output.isEmpty()) {
                    if (!snapshot.output.isEmpty()) snapshot.output += '\n';
                    snapshot.output += finished.output;
                }
                return snapshot;
            }
            const auto row = firstRow(
                run(*control, "SELECT event_id, point, payload FROM " + mailbox,
                    cancel));
            const auto next = row.value(0).toLongLong();
            if (next > event) {
                event = next;
                const auto point = row.value(1).toInt();
                if (point < 1 || point > plan.points.size())
                    fail("测试副本返回了无效的暂停位置。");
                snapshot.line = plan.points[point - 1].line;
                if (singleStep ||
                    std::any_of(breakpoints.cbegin(), breakpoints.cend(),
                                [&](const auto &b) {
                                    return b.enabled &&
                                           b.line == snapshot.line &&
                                           b.routine == snapshot.routine &&
                                           b.schema == snapshot.schema;
                                })) {
                    capture(point, row.value(2).toByteArray());
                    return snapshot;
                }
                resume(cancel);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
        fail(cancel->load() ? "调试操作已停止。"
                            : "测试副本执行超过 60 秒，已停止。");
    }
};

MySqlRoutineDebugger::MySqlRoutineDebugger(ConnectionProfile profile,
                                           DebugSession::Factory factory)
    : impl_(std::make_unique<Impl>()) {
    profile.advanced.initialSql.clear();
    profile.advanced.readTimeout = 8;
    impl_->profile = std::move(profile);
    impl_->factory = std::move(factory);
}

MySqlRoutineDebugger::~MySqlRoutineDebugger() {
    try {
        impl_->cleanup(true);
    } catch (...) {
    }
}

DebugCapabilities MySqlRoutineDebugger::inspect(const CatalogNode &node,
                                                const Cancellation &cancel) {
    auto &d = *impl_;
    DebugCapabilities capabilities;
    capabilities.level = DebugLevel::Limited;
    capabilities.backend = DebugBackend::MySqlTestCopy;
    const bool maria = d.profile.driver == DatabaseKind::MariaDB;
    const QString product = maria ? "MariaDB" : "MySQL";
    capabilities.summary =
        product + " 测试副本调试 · " + d.profile.name + " / " + d.profile.database;
    const QSet<QString> systemDatabases = {"mysql", "sys", "information_schema",
                                           "performance_schema"};
    const bool eligible =
        !systemDatabases.contains(d.profile.database.toLower()) &&
        isRoutineObject(node.kind) && (usesStandardMySqlDialect(d.profile.driver) || maria) &&
        !d.profile.database.trimmed().isEmpty() && !d.profile.readOnly &&
        !d.profile.http.enabled;
    capabilities.checks.push_back(
        {"测试库连接",
         eligible ? "例程将复制到所选测试库。"
                  : "请选择可写的 " + product + " 测试库直连或 SSH 连接。",
         {},
         eligible});
    if (!eligible)
        return capabilities;
    try {
        d.control = d.factory(d.profile);
        const auto version = d.control->serverVersion();
        const auto major =
            QRegularExpression("^(\\d+)\\.").match(version).captured(1).toInt();
        if (maria) {
            const auto number = mariaDbVersionNumbers(version);
            if (!number || *number < std::make_pair(10,6))
                fail("测试副本需要 MariaDB 10.6 或更高版本。");
        } else if (major < 8 || version.contains("MariaDB", Qt::CaseInsensitive) ||
                   version.contains("TiDB", Qt::CaseInsensitive)) {
            fail("测试副本需要 MySQL 8.0 或更高版本。");
        }
        auto facts = firstRow(
            run(*d.control, "SELECT DATABASE(), " + mySqlServerIdentityExpression(d.profile.driver), cancel));
        if (facts.value(0).toString() != d.profile.database ||
            facts.value(1).toString().isEmpty())
            fail("连接未进入指定测试库。");
        d.serverUuid = facts.value(1).toString();
        d.ready = capabilities.ready = true;
        capabilities.checks.push_back(
            {"服务器版本和会话", version + " · 已连接指定测试库。", {}, true});
        capabilities.checks.push_back(
            {"临时对象权限",
             "启动时需在测试库创建和删除调试表及过程。",
             {},
             true,
             false});
    } catch (const std::exception &e) {
        capabilities.checks.push_back(
            {"测试库环境", QString::fromUtf8(e.what()), {}, false});
    }
    return capabilities;
}

DebugSnapshot MySqlRoutineDebugger::start(const DebugStart &start,
                                          QVector<DebugBreakpoint> points,
                                          const Cancellation &cancel,
                                          const Cancellation &targetCancel) {
    auto &d = *impl_;
    if (!d.ready || !d.control || d.target.joinable() || d.hasCopy ||
        d.hasHook || d.hasMailbox)
        fail("请先重新检查测试库，确保上次测试副本已清理。");
    d.snapshot = {};
    d.snapshot.source = start.definition.sql;
    d.snapshot.routine = start.definition.node.object;
    d.snapshot.schema = start.definition.node.schema;
    d.snapshot.sourceKey = start.definition.node.key;
    d.breakpoints = std::move(points);
    d.targetCancel = targetCancel;
    d.event = 0;
    try {
        if (start.inContext || !start.definition.exists || !isRoutineObject(start.definition.node.kind))
            fail("请选择已保存的 MySQL 例程进行测试副本调试。");
        const auto prefix = quote(d.profile.database) + ".";
        const auto unique =
            "nd_dbg_" + QUuid::createUuid().toString(QUuid::Id128);
        d.copy = prefix + quote(unique + "_copy");
        d.hook = prefix + quote(unique + "_hook");
        d.mailbox = prefix + quote(unique + "_state");
        d.plan = Instrumentation(start, d.copy, d.hook, d.profile.driver, cancel).build();
        for (const auto &point : d.plan.points)
            d.snapshot.executableLines.insert(point.line);
        if (d.plan.parameters != start.mysqlArguments.size())
            fail("参数数目与源码不一致，请重新读取例程。");
        for (const auto &b : d.breakpoints)
            if (b.enabled && b.routine == d.snapshot.routine &&
                b.schema == d.snapshot.schema &&
                std::none_of(d.plan.points.cbegin(), d.plan.points.cend(),
                             [&](const auto &p) { return p.line == b.line; }))
                fail(QString("第 %1 行没有可暂停的语句。请移动或禁用该断点。")
                         .arg(b.line));

        const auto mode = start.definition.sqlMode;
        if (!QRegularExpression("^[A-Z0-9_,]*$").match(mode).hasMatch())
            fail("无法复用原例程的 SQL 模式。");
        run(*d.control, "SET SESSION sql_mode='" + mode + "'", cancel);
        run(*d.control, "SET SESSION lock_wait_timeout=3", cancel);
        run(*d.control,
            "CREATE TABLE " + d.mailbox +
                " ("
                "event_id BIGINT NOT NULL, acknowledged BIGINT NOT NULL, point "
                "INT NOT NULL, "
                "payload VARBINARY(16384), stopped TINYINT NOT NULL, heartbeat "
                "BIGINT NOT NULL"
                ") ENGINE=MEMORY",
            cancel);
        d.hasMailbox = true;
        run(*d.control, "INSERT INTO " + d.mailbox + " VALUES (0,0,0,NULL,0,0)",
            cancel);
        run(*d.control, helperSql(d.hook, d.mailbox), cancel);
        d.hasHook = true;
        run(*d.control, d.plan.definition, cancel);
        d.hasCopy = true;

        QStringList args, setup;
        for (int i = 0; i < start.mysqlArguments.size(); ++i) {
            const auto name = "@nd_dbg_parameter_" + QString::number(i);
            args << name;
            setup << "SET " + name + "=" + valueSql(start.mysqlArguments.at(i));
        }
        const bool function = d.plan.function;
        if (function)
            args << "@nd_dbg_return";
        const auto invocation = "CALL " + d.copy + "(" + args.join(",") + ")";
        std::promise<unsigned long long> connected;
        auto id = connected.get_future();
        std::promise<Impl::Execution> finished;
        d.result = finished.get_future();
        auto targetProfile = d.profile;
        targetProfile.advanced.readTimeout = 0;
        d.target = std::thread([factory = d.factory, profile = targetProfile,
                                serverUuid = d.serverUuid, setup, invocation, function,
                                targetCancel, connected = std::move(connected),
                                finished = std::move(finished)]() mutable {
            bool announced = false;
            try {
                auto db = factory(profile);
                const auto info =
                    firstRow(run(*db, "SELECT CONNECTION_ID(), " + mySqlServerIdentityExpression(profile.driver),
                                 targetCancel));
                if (info.value(1).toString() != serverUuid)
                    fail("控制连接和目标连接被路由到不同实例。");
                const auto number = info.value(0).toULongLong();
                if (!number)
                    fail("无法取得测试连接 ID。");
                connected.set_value(number);
                announced = true;
                for (const auto &sql : setup)
                    run(*db, sql, targetCancel);
                run(*db, "START TRANSACTION", targetCancel);
                run(*db, invocation, targetCancel, {60, 256 * 1024, 4096});
                QString output;
                if (function) {
                    const auto result = run(*db,"SELECT @nd_dbg_return",targetCancel,{1,8192,4096});
                    const auto value = result.rows.value(0).value(0);
                    output = "函数返回值 " + (value.isNull() ? QString("NULL") :
                        value.userType() == QMetaType::QByteArray ?
                            "0x" + QString::fromLatin1(value.toByteArray().toHex()) : value.toString());
                    if (result.cellTruncated) output += "（已截断）";
                }
                run(*db, "ROLLBACK", targetCancel);
                finished.set_value({{},std::move(output)});
            } catch (const std::exception &e) {
                if (!announced)
                    connected.set_exception(std::current_exception());
                finished.set_value({QString::fromUtf8(e.what()),{}});
            }
        });
        d.targetId = id.get();
        return d.wait(true, cancel);
    } catch (const std::exception &e) {
        return d.failure(QString::fromUtf8(e.what()));
    }
}

DebugSnapshot MySqlRoutineDebugger::advance(DebugCommand command,
                                            const Cancellation &cancel) {
    auto &d = *impl_;
    if (d.snapshot.state != DebugState::Paused)
        fail("只有暂停中的测试副本可以继续。");
    if (command != DebugCommand::Continue && command != DebugCommand::StepInto)
        fail("测试副本支持继续和逐语句。");
    try {
        d.resume(cancel);
        return d.wait(command == DebugCommand::StepInto, cancel);
    } catch (const std::exception &e) {
        return d.failure(QString::fromUtf8(e.what()));
    }
}

DebugSnapshot MySqlRoutineDebugger::refresh(QVector<DebugBreakpoint> points) {
    impl_->breakpoints = std::move(points);
    return impl_->snapshot;
}

DebugSnapshot MySqlRoutineDebugger::stop() {
    auto &d = *impl_;
    d.snapshot.state = DebugState::Stopped;
    d.stale();
    d.cleanup(true);
    return d.snapshot;
}

DebugSnapshot MySqlRoutineDebugger::heartbeat() {
    auto &d = *impl_;
    if (d.snapshot.state != DebugState::Paused)
        return d.snapshot;
    try {
        if (d.result.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready)
            return d.wait(true, cancellation());
        run(*d.control, "UPDATE " + d.mailbox + " SET heartbeat=heartbeat+1",
            cancellation());
        return d.snapshot;
    } catch (const std::exception &e) {
        return d.failure(QString::fromUtf8(e.what()));
    }
}
} // namespace navidog
