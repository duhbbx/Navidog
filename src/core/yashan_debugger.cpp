#include "yashan_debugger.hpp"

#include "navidog/namespace_design.hpp"
#include "navidog/query_context.hpp"
#include "navidog/sql.hpp"

#include <algorithm>

namespace navidog {
namespace {
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QueryResult read(Database& db, const QString& sql, const QVector<QVariant>& bindings, const Cancellation& cancel) {
    auto result = db.executeBound(sql, bindings, {2, 2 * 1024 * 1024, 1024 * 1024}, cancel);
    if (cancel->load() || result.cancelled) fail("调试已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.rows.size() > 1 || result.truncated || result.cellTruncated) fail("崖山调试对象目录不完整。");
    return result;
}

constexpr auto sourceFields = "s.OBJ#,s.VERSION,s.OWNER,s.NAME,s.TEXT";
}

YashanDebugger::YashanDebugger(ConnectionProfile profile, DebugSession::Factory factory)
    : profile_(std::move(profile)), factory_(std::move(factory)) {
    profile_.advanced.initialSql.clear();
}
YashanDebugger::Source YashanDebugger::readSource(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    const auto kind = node.kind == "function" ? "('FUNCTION','UDF')" : "('PROCEDURE')";
    const auto result = read(db, QString("SELECT ") + sourceFields + ",p.SUBPROGRAM_ID "
        "FROM SYS.ALL_SOURCE s JOIN SYS.ALL_PROCEDURES p ON p.OBJECT_ID=s.OBJ# "
        "WHERE s.OWNER=? AND s.NAME=? AND s.TYPE IN " + kind +
        " AND p.PROCEDURE_NAME IS NULL",
        {node.schema, node.object}, cancel);
    if (result.rows.size() != 1) fail("无法读取崖山例程源码及其版本。");
    const auto& row = result.rows.front();
    bool valid = false;
    Source source;
    source.id = row.value(0).toLongLong(&valid);
    if (!valid || source.id <= 0) fail("例程没有有效的调试对象 ID。");
    source.version = row.value(1).toInt(&valid);
    if (!valid || source.version < 0) fail("例程没有有效的调试源码版本。");
    source.schema = row.value(2).toString();
    source.name = row.value(3).toString();
    source.text = row.value(4).toString();
    source.subprogram = row.value(5).toInt();
    if (source.text.trimmed().isEmpty() || source.schema != node.schema || source.name != node.object ||
        (!node.key.isEmpty() && QString::number(source.id) != node.key))
        fail("例程已变化或完整源码不可见，请重新打开对象。");
    return source;
}
DebugCapabilities YashanDebugger::inspect(const CatalogNode& node, const Cancellation& cancel) {
    auto capabilities = debugCapabilities(profile_.driver, profile_.serverVersion);
    ready_ = false;
    try {
        if (profile_.readOnly || profile_.http.enabled || node.schema.isEmpty() || node.object.isEmpty() ||
            protectedSchema(profile_.driver, node.schema) || (node.kind != "function" && node.kind != "procedure"))
            fail("请选择可访问的崖山用户例程，使用支持调试的 JDBC 连接。");
        catalog_ = factory_(profile_);
        target_ = readSource(*catalog_, node, cancel);
        node_ = node;
        session_ = factory_(profile_);
        JdbcDebugRequest request;
        session_->jdbcDebug(request, cancel);
        capabilities.checks << DebugCheck{"JDBC 调试和例程目录", "已读取可调试对象 ID、源码版本和驱动接口。", {}, true};
        capabilities.level = DebugLevel::Interactive;
        capabilities.ready = ready_ = true;
    } catch (const std::exception& error) {
        capabilities.checks << DebugCheck{"JDBC 调试和例程目录", QString::fromUtf8(error.what()), {}, false};
        close();
    }
    return capabilities;
}
QVector<int> YashanDebugger::lines(const QVector<DebugBreakpoint>& breakpoints) const {
    if (breakpoints.size() > 512) fail("最多支持 512 个断点。");
    QSet<int> selected;
    for (const auto& b : breakpoints)
        if (b.enabled && b.line > 0 && b.schema == target_.schema && b.routine == target_.name)
            selected.insert(b.line);
    auto ordered = selected.values();
    std::sort(ordered.begin(), ordered.end());
    return ordered.toVector();
}
DebugSnapshot YashanDebugger::start(const DebugStart& start, const QVector<DebugBreakpoint>& breakpoints,
                                    const QStringList& expressions, const Cancellation& cancel) {
    snapshot_ = {};
    try {
        if (!ready_ || !session_ || !catalog_ || start.inContext || start.definition.node.schema != node_.schema ||
            start.definition.node.object != node_.object || start.definition.node.kind != node_.kind)
            fail("请先检查此例程的 JDBC 调试环境。");
        invocation_ = start.invocation.trimmed();
        if (invocation_.endsWith('/')) invocation_.chop(1);
        if (invocation_.trimmed().isEmpty() || invocation_.toUtf8().size() > 256 * 1024 || invocation_.contains(QChar::Null))
            fail("请输入完整的崖山匿名调用块。");
        const auto invocationText = invocation_.toUtf8();
        const auto lexed = sql::lex(invocationText.toStdString(), sql::Dialect::Oracle);
        const auto first = std::find_if(lexed.tokens.cbegin(), lexed.tokens.cend(), [](const auto& token) {
            return token.kind != sql::TokenKind::Comment;
        });
        if (!lexed.diagnostics.empty() || first == lexed.tokens.cend())
            fail("请输入单个崖山匿名调用块。");
        const auto opening = invocationText.mid(first->begin, first->end-first->begin).toUpper();
        if (opening != "BEGIN" && opening != "DECLARE")
            fail("崖山调试调用需要 BEGIN 或 DECLARE 匿名块。");
        const auto current = readSource(*catalog_, node_, cancel);
        if (current.id != target_.id || current.version != target_.version || current.subprogram != target_.subprogram)
            fail("例程已变化，请刷新源码并重新检查调试环境。");
        sources_.clear();
        sources_.insert(current.id, current);
        lines_ = lines(breakpoints);
        expressions_ = expressions.mid(0, 128);
        frame_ = 0;
        applyQuerySchema(*session_, profile_, node_.schema, cancel);
        const auto begin = session_->transaction(TransactionAction::Begin, cancel);
        if (begin.cancelled || cancel->load()) fail("调试已停止。");
        if (!begin.error.isEmpty()) fail(begin.error);
        return update(JdbcDebugAction::Start, cancel);
    } catch (const std::exception& error) {
        close();
        snapshot_.state = cancel->load() ? DebugState::Stopped : DebugState::Error;
        if (!cancel->load()) snapshot_.error = QString::fromUtf8(error.what());
        return snapshot_;
    }
}
DebugSnapshot YashanDebugger::advance(DebugCommand command, const Cancellation& cancel) {
    switch (command) {
    case DebugCommand::Continue: return update(JdbcDebugAction::Continue, cancel);
    case DebugCommand::StepInto: return update(JdbcDebugAction::StepInto, cancel);
    case DebugCommand::StepOver: return update(JdbcDebugAction::StepOver, cancel);
    case DebugCommand::StepOut: return update(JdbcDebugAction::StepOut, cancel);
    }
    return snapshot_;
}
DebugSnapshot YashanDebugger::refresh(int frame, const QVector<DebugBreakpoint>& breakpoints,
                                      const QStringList& expressions, const Cancellation& cancel) {
    if (snapshot_.state != DebugState::Paused) return snapshot_;
    lines_ = lines(breakpoints);
    expressions_ = expressions.mid(0, 128);
    frame_ = std::max(0, frame);
    return update(JdbcDebugAction::Refresh, cancel);
}
DebugSnapshot YashanDebugger::update(JdbcDebugAction action, const Cancellation& cancel) {
    if (!session_) return snapshot_;
    try {
        JdbcDebugRequest request{action, action == JdbcDebugAction::Start ? invocation_ : QString{},
                                 target_.id, target_.subprogram, target_.version, lines_};
        const auto state = session_->jdbcDebug(request, cancel);
        snapshot_ = {};
        if (!state.active) {
            close();
            snapshot_.state = DebugState::Finished;
            return snapshot_;
        }
        snapshot_.state = DebugState::Paused;
        snapshot_.line = state.line;
        auto source = sources_.value(state.objectId);
        if (source.text.isEmpty() && state.objectId > 0 && sources_.size() < 128) {
            try {
                const auto result = read(*catalog_, QString("SELECT ") + sourceFields +
                    " FROM SYS.ALL_SOURCE s WHERE s.OBJ#=? AND s.TYPE IN ('FUNCTION','UDF','PROCEDURE','PACKAGE BODY')",
                    {state.objectId}, cancel);
                if (!result.rows.isEmpty()) {
                    const auto& row = result.rows.front();
                    source = {row.value(0).toLongLong(), 0, row.value(1).toInt(), row.value(2).toString(),
                              row.value(3).toString(), row.value(4).toString()};
                    sources_.insert(state.objectId, source);
                }
            } catch (const std::exception&) {
                if (cancel->load()) throw;
            }
        }
        snapshot_.routine = source.name;
        snapshot_.schema = source.schema;
        snapshot_.sourceKey = QString::number(state.objectId);
        snapshot_.source = state.objectId <= 0 ? invocation_ : source.text;
        for (const auto& row : state.frames) {
            DebugFrame frame;
            frame.index = snapshot_.frames.size();
            frame.engineFrame = row.value(3).toInt();
            frame.routine = row.value(1).toString();
            frame.schema = frame.index == 0 ? source.schema : QString{};
            frame.key = frame.index == 0 ? snapshot_.sourceKey : QString{};
            frame.line = row.value(2).toInt();
            frame.arguments = row.value(0).toString();
            if (frame.index == 0 && !source.name.isEmpty()) frame.routine = source.name;
            snapshot_.frames << frame;
        }
        if (snapshot_.frames.isEmpty())
            snapshot_.frames << DebugFrame{0, state.line, source.name, source.schema, snapshot_.sourceKey, {}, 0};
        snapshot_.selectedFrame = std::min(frame_, int(snapshot_.frames.size()) - 1);
        if (!snapshot_.selectedFrame)
            for (const auto& row : state.variables) {
                DebugVariable variable;
                variable.name = row.value(0).toString();
                variable.type = row.value(1).toString();
                variable.value = row.value(2).toString();
                variable.isNull = row.value(3).toBool();
                snapshot_.variables << variable;
            }
        for (const auto& expression : expressions_) {
            const auto variable = std::find_if(snapshot_.variables.cbegin(), snapshot_.variables.cend(), [&](const auto& value) {
                return value.name.compare(expression.trimmed(), Qt::CaseInsensitive) == 0;
            });
            if (variable != snapshot_.variables.cend()) snapshot_.watches << *variable;
            else {
                DebugVariable unavailable;
                unavailable.name = expression;
                unavailable.error = snapshot_.selectedFrame ? "只能检查当前帧变量" : "当前帧无此变量";
                snapshot_.watches << unavailable;
            }
        }
    } catch (const std::exception& error) {
        close();
        snapshot_.state = cancel->load() ? DebugState::Stopped : DebugState::Error;
        if (!cancel->load()) snapshot_.error = QString::fromUtf8(error.what());
    }
    return snapshot_;
}
void YashanDebugger::close() {
    if (session_ && session_->healthy()) {
        const auto cancel = cancellation();
        try {
            JdbcDebugRequest request;
            request.action = JdbcDebugAction::Stop;
            session_->jdbcDebug(request, cancel);
        } catch (const std::exception&) {}
    }
    session_.reset();
    catalog_.reset();
    ready_ = false;
}
DebugSnapshot YashanDebugger::stop() {
    close();
    snapshot_ = {};
    snapshot_.state = DebugState::Stopped;
    return snapshot_;
}

}
