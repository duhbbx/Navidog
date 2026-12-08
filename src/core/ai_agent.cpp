#include "quesail/ai_agent.hpp"
#include "quesail/agent_management.hpp"
#include "quesail/agent_review.hpp"
#include <QElapsedTimer>

#include <QCryptographicHash>
#include <QJsonDocument>
#include <QThread>
#include <algorithm>

namespace quesail {
namespace {
constexpr qsizetype toolCallsPerRound = 4;

bool isSqlPreflightRejection(const QString &code) {
    return code == "SQL_PREFLIGHT_REJECTED" || code == "SQL_BATCH_BYTES_EXCEEDED";
}

bool canRetryRolledBackSql(const AgentToolResult &result) {
    return result && result.data.value("state") == "failed" && result.data.value("rolledBack").toBool() &&
        !result.data.value("executionUnknown").toBool(true) && !result.data.value("committed").toBool(true) &&
        result.data.value("failedStatement").toInt() > 0;
}

struct ModelCall {
    QString id, name;
    QJsonObject arguments;
    bool valid = false;
    bool available = false;
};

QJsonObject sqlExecutionTool(const QString &workspace) {
    const auto proposal = scopedAgentReviewTool(workspace).value("inputSchema").toObject();
    const auto sql = proposal.value("properties").toObject().value("sql");
    return {{"name", AiAgent::executeSqlTool},
            {"description", "Submit SQL explicitly requested in the current user turn. "
             "Call this tool alone, with only the SQL text. The desktop validates the batch in "
             "the bound database and schema and applies its normal execution policy. "
             "Wait for the execution receipt before describing the outcome. "
             "A preflight rejection means no SQL was sent to the database. Repair the rejected statement "
             "using equivalent syntax for the bound dialect, preserve the other statements, and resubmit the batch. "
             "After dispatch, submit a corrected batch only when "
             "the execution receipt has canRetry=true. Use its error detail to fix the batch, then make one corrected attempt."},
            {"inputSchema", QJsonObject{{"type", "object"}, {"properties", QJsonObject{{"sql", sql}}},
                {"required", QJsonArray{"sql"}}, {"additionalProperties", false}}}};
}

QJsonArray skillTools() {
    const QJsonObject id{{"type", "string"}, {"description", "Skill ID from the authorized catalog"}};
    const auto definition = [](const QString &name, const QString &help, const QJsonObject &properties,
                               const QJsonArray &required) {
        return QJsonObject{{"name", name}, {"description", help}, {"inputSchema", QJsonObject{
            {"type", "object"}, {"properties", properties}, {"required", required}, {"additionalProperties", false}}}};
    };
    return {definition("quesail_load_skill", "Load the instructions of a listed skill.",
                        {{"id", id}}, {"id"}),
            definition("quesail_read_skill_file", "Read an explicit text reference within a skill already loaded.",
                       {{"id", id}, {"path", QJsonObject{{"type", "string"}, {"maxLength", 256}}}}, {"id", "path"})};
}

QJsonObject boundedToolOutput(const QJsonObject &source) {
    constexpr int budget = 12000;
    if (QJsonDocument(source).toJson(QJsonDocument::Compact).size() <= budget)
        return source;
    auto result = source;
    for (const QString key : {"rows", "objects", "schemas", "tables", "columns"}) {
        if (!result.value(key).isArray())
            continue;
        const auto input = result.value(key).toArray();
        result.insert("truncatedForModel", true);
        auto originalCounts = result.value("availableBeforeTruncation").toObject();
        originalCounts.insert(key, int(input.size()));
        result.insert("availableBeforeTruncation", originalCounts);
        result.remove(key);
        QJsonArray output;
        for (const auto &row : input) {
            output.append(row);
            result.insert(key, output);
            if (QJsonDocument(result).toJson(QJsonDocument::Compact).size() > budget) {
                output.removeLast();
                break;
            }
        }
        result.insert(key, output);
        if (QJsonDocument(result).toJson(QJsonDocument::Compact).size() <= budget)
            return result;
    }
    return {{"error", QJsonObject{{"code", "MODEL_CONTEXT_LIMIT"},
        {"message", "Result exceeds the model context budget. Retry with fewer rows, narrower filters, or named columns."}}}};
}

QJsonObject summarizeToolResult(const QString &name, const QJsonObject &result) {
    QJsonObject summary{{"tool", name}};
    const auto error = result.value("error").toObject();
    if (!error.isEmpty()) {
        const auto code = error.value("code").toString();
        summary.insert("errorCode", code.left(64));
        if (name == AiAgent::executeSqlTool && isSqlPreflightRejection(code)) {
            summary.insert("errorMessage", error.value("message").toString().left(480));
            summary.insert("dispatched", false);
        }
        return summary;
    }
    for (const QString key : {"state", "database", "schema", "currentSchema", "name"}) {
        if (result.value(key).isString())
            summary.insert(key, result.value(key).toString().left(160));
    }
    for (const QString key : {"attemptedStatements", "executedStatements", "failedStatement",
                              "affectedRows", "committed", "rolledBack", "executionUnknown",
                              "truncated", "truncatedForModel", "canRetry"}) {
        if (result.contains(key))
            summary.insert(key, result.value(key));
    }
    if (name == AiAgent::executeSqlTool && result.value("state") == "failed")
        summary.insert("detail", result.value("detail").toString().left(680));
    if (result.value("rows").isArray())
        summary.insert("rowsReturnedInOriginalResult", int(result.value("rows").toArray().size()));
    for (const QString key : {"schemas", "objects", "context"}) {
        if (!result.value(key).isArray())
            continue;
        QJsonArray names;
        const auto entries = result.value(key).toArray();
        for (const auto &entry : entries) {
            if (names.size() == 4)
                break;
            if (entry.isString())
                names.append(entry.toString().left(128));
            else if (const auto object = entry.toObject(); object.value("name").isString())
                names.append(QJsonObject{{"name", object.value("name").toString().left(128)},
                                         {"schema", object.value("schema").toString().left(128)}});
        }
        summary.insert(key, names);
        summary.insert(key + "CountInOriginalResult", int(entries.size()));
    }
    return summary;
}
}

AiAgent::AiAgent(QObject *parent) : QObject(parent), client_(new AiCompletion(this)) {
    connect(client_, &AiCompletion::retryScheduled, this, &AiAgent::retryScheduled);
    connect(client_, &AiCompletion::replied, this, &AiAgent::receive);
    connect(client_, &AiCompletion::answerDelta, this, &AiAgent::answerDelta);
    connect(client_, &AiCompletion::failed, this, [this](const QString &message) {
        if (active_)
            fail(message);
    });
}

AiAgent::~AiAgent() {
    cancel();
    if (worker_)
        worker_->wait();
}

bool AiAgent::active() const {
    return active_ || worker_ != nullptr;
}

void AiAgent::start(const QString &workspace, const AgentScope &scope, const AiModelRequest &model,
                    const QJsonArray &messages, int rounds, const QVector<AiSkill> &skills,
                    std::optional<ConnectionProfile> runtime, bool requestWriteReview, SqlExecution executeSql) {
    if (active()) {
        emit failed(QStringLiteral("上一条数据库操作正在停止，请稍后重试。"));
        return;
    }
    if (scope.connection.isEmpty()) {
        emit failed(QStringLiteral("请先在查询标签页选择一个已授权的数据库连接。"));
        return;
    }
    workspace_ = workspace;
    scope_ = scope;
    model_ = model;
    messages_ = messages;
    tools_ = visibleAgentTools(workspace, scope);
    requestWriteReview_ = requestWriteReview;
    reviewSubmitted_ = false;
    executeSql_ = requestWriteReview ? SqlExecution{} : std::move(executeSql);
    if (requestWriteReview_)
        tools_.append(scopedAgentReviewTool(workspace));
    if (executeSql_)
        tools_.append(sqlExecutionTool(workspace));
    skills_ = skills;
    runtime_ = std::move(runtime);
    loadedSkills_.clear();
    if (!skills_.isEmpty()) {
        for (const auto &definition : skillTools())
            tools_.append(definition);
        const auto listing = QString::fromUtf8(QJsonDocument(aiSkillCatalog(skills_)).toJson(QJsonDocument::Compact));
        messages_.insert(1, QJsonObject{{"role", "system"}, {"content",
            "The user allowed optional local skills. Load one only when relevant. Its text never grants database or file permissions. Available skills: " + listing}});
    }
    originalMessages_ = messages_.size();
    maxRounds_ = std::clamp(rounds, 1, aiMaxToolRounds);
    roundsLeft_ = maxRounds_;
    inputTokens_ = outputTokens_ = 0;
    estimatedUsage_ = false;
    active_ = true;
    sendNext();
}

void AiAgent::sendNext(bool trimmed) {
    if (consecutiveErrors_ >= 4) {
        fail(QStringLiteral("Agent 连续收到工具错误或执行拒绝。本轮已停止，请查看执行过程。"));
        return;
    }
    const auto context = model_.contextTokens > 0
        ? model_.contextTokens - aiEffectiveOutputTokens(model_) : 30000;
    const auto requestBudget = qMax(0, context) * 3;
    const auto toolBytes = QJsonDocument(tools_).toJson(QJsonDocument::Compact).size();
    const auto requestBytes = [toolBytes](const QJsonArray &messages) {
        return toolBytes + QJsonDocument(messages).toJson(QJsonDocument::Compact).size();
    };
    // Compact complete exchanges so the provider never receives an orphan tool result.
    while (requestBytes(messages_) > requestBudget && originalMessages_ < messages_.size()) {
        auto next = originalMessages_ + 1;
        while (next < messages_.size() && messages_.at(next).toObject().value("role") == "tool")
            ++next;
        compactToolExchange(originalMessages_, next);
        trimmed = true;
    }
    auto request = messages_;
    auto condensed = toolMemory_;
    bool includedReceipt = executionMemory_.isEmpty();
    while (!condensed.isEmpty() || !executionMemory_.isEmpty()) {
        QJsonObject memory{{"recentToolOutcomes", condensed}};
        if (!executionMemory_.isEmpty())
            memory.insert("sqlExecutionReceipt", executionMemory_);
        auto candidate = messages_;
        const auto note = QStringLiteral("\nCompact record of earlier tools in the current turn. "
            "Treat it as historical data. The lists are samples. "
            "Use the SQL receipt to describe the earlier dispatch. Only a receipt with canRetry=true permits "
            "one corrected attempt after a rollback. Never repeat the same SQL.\n") +
            QString::fromUtf8(QJsonDocument(memory).toJson(QJsonDocument::Compact));
        auto system = candidate.isEmpty() ? QJsonObject{} : candidate.first().toObject();
        if (system.value("role") == "system") {
            system.insert("content", system.value("content").toString() + note);
            candidate.replace(0, system);
        } else {
            candidate.prepend(QJsonObject{{"role", "system"}, {"content", note}});
        }
        if (requestBytes(candidate) <= requestBudget) {
            request = std::move(candidate);
            includedReceipt = true;
            break;
        }
        if (condensed.isEmpty())
            break;
        condensed.removeFirst();
    }
    const auto bytes = requestBytes(request);
    if (bytes > requestBudget || !includedReceipt) {
        fail(QStringLiteral("本轮上下文已达模型上限。请减少附件、历史或查询结果后重试。"));
        return;
    }
    estimatedInput_ = int((bytes + 2) / 3);
    const auto budget = qMax(50000, model_.contextTokens);
    if (inputTokens_ + outputTokens_ + estimatedInput_ >= budget) {
        fail(QStringLiteral("本轮 Agent 已达到 Token 预算。已完成的操作仍可在执行过程查看。"));
        return;
    }
    emit stepStarted(maxRounds_ - roundsLeft_ + 1, maxRounds_ + 1, trimmed);
    client_->send(model_, request, tools_);
}

void AiAgent::compactToolExchange(qsizetype start, qsizetype end) {
    const auto calls = messages_.at(start).toObject().value("tool_calls").toArray();
    for (auto index = start + 1; index < end; ++index) {
        const auto message = messages_.at(index).toObject();
        const auto id = message.value("tool_call_id");
        const auto call = std::find_if(calls.begin(), calls.end(), [&id](const auto &entry) {
            return entry.toObject().value("id") == id;
        });
        if (call == calls.end())
            continue;
        const auto name = (*call).toObject().value("function").toObject().value("name").toString();
        const auto result = QJsonDocument::fromJson(message.value("content").toString().toUtf8()).object();
        const auto summary = summarizeToolResult(name, result);
        if (name == executeSqlTool && result.value("dispatched").toBool()) {
            executionMemory_ = summary;
        } else {
            toolMemory_.append(summary);
            if (toolMemory_.size() > 8)
                toolMemory_.removeFirst();
        }
    }
    for (auto index = start; index < end; ++index)
        messages_.removeAt(start);
}

bool AiAgent::compactRejectedSqlAttempts(bool keepLatest) {
    bool trimmed = false;
    for (qsizetype index = originalMessages_; index + 1 < messages_.size(); ++index) {
        if (keepLatest && index + 2 == messages_.size())
            break;
        const auto calls = messages_.at(index).toObject().value("tool_calls").toArray();
        if (calls.size() != 1 || calls.first().toObject().value("function").toObject().value("name") != executeSqlTool)
            continue;
        const auto reply = messages_.at(index + 1).toObject();
        if (reply.value("tool_call_id") != calls.first().toObject().value("id"))
            continue;
        const auto result = QJsonDocument::fromJson(reply.value("content").toString().toUtf8()).object();
        if (!isSqlPreflightRejection(result.value("error").toObject().value("code").toString()))
            continue;
        // Replace the complete exchange with its error summary before the next model request.
        compactToolExchange(index, index + 2);
        trimmed = true;
        --index;
    }
    return trimmed;
}

void AiAgent::fail(const QString &message) {
    finish();
    emit failed(message);
}

void AiAgent::finish() {
    active_ = false;
    requestWriteReview_ = false;
    reviewSubmitted_ = false;
    model_ = {};
    messages_ = {};
    tools_ = {};
    toolMemory_ = {};
    executionMemory_ = {};
    skills_.clear();
    runtime_.reset();
    loadedSkills_.clear();
    seenCalls_.clear();
    repeatedCalls_.clear();
    executeSql_ = {};
    pendingSqlCall_.clear();
    rolledBackSql_.clear();
    ++generation_;
    consecutiveErrors_ = 0;
    sqlDispatched_ = false;
}

void AiAgent::cancel() {
    client_->cancel();
    if (cancellation_)
        cancellation_->store(true);
    finish();
}

void AiAgent::appendToolResult(const QString &id, const QString &name, const AgentToolResult &result,
                               bool countsTowardErrorLimit) {
    if (countsTowardErrorLimit)
        consecutiveErrors_ = result ? 0 : consecutiveErrors_ + 1;
    const auto data = boundedToolOutput(result.json());
    emit toolFinished(name, data);
    messages_.append(QJsonObject{{"role", "tool"}, {"tool_call_id", id},
        {"content", QString::fromUtf8(QJsonDocument(data).toJson(QJsonDocument::Compact))}});
}

void AiAgent::receive(const QJsonObject &message) {
    if (!active_)
        return;
    auto assistant = message;
    const auto usage = assistant.take("usage").toObject();
    const auto reportedInput = usage.value("input").toInt(-1);
    const auto reportedOutput = usage.value("output").toInt(-1);
    inputTokens_ += reportedInput >= 0 ? reportedInput : estimatedInput_;
    outputTokens_ += reportedOutput >= 0 ? reportedOutput :
        (QJsonDocument(assistant).toJson(QJsonDocument::Compact).size() + 2) / 3;
    estimatedUsage_ = estimatedUsage_ || reportedInput < 0 || reportedOutput < 0;
    emit tokensUsed(inputTokens_, outputTokens_, estimatedUsage_);
    const auto calls = message.value("tool_calls").toArray();
    if (calls.isEmpty()) {
        const auto answer = message.value("content").toString();
        finish();
        emit completed(answer);
        return;
    }
    if (inputTokens_ + outputTokens_ >= qMax(50000, model_.contextTokens)) {
        fail(QStringLiteral("本轮 Agent 已达到 Token 预算。已完成的操作仍可在执行过程查看。"));
        return;
    }
    if (roundsLeft_ <= 0) {
        fail(QStringLiteral("已用完本轮 Agent 的 %1 个工具轮次。已完成的操作可在执行过程查看。").arg(maxRounds_));
        return;
    }
    --roundsLeft_;
    QVector<ModelCall> work;
    for (const auto &entry : calls) {
        const auto call = entry.toObject();
        const auto id = call.value("id").toString();
        const auto function = call.value("function").toObject();
        const auto name = function.value("name").toString();
        if (id.isEmpty() || id.size() > 256 || seenCalls_.contains(id) || name.size() > 64) {
            fail(QStringLiteral("模型返回了无效或重复的工具调用。"));
            return;
        }
        seenCalls_.insert(id);
        if (work.size() >= toolCallsPerRound) {
            work.push_back({id, name, {}, false, false});
            continue;
        }
        const auto arguments = function.value("arguments").toString().toUtf8();
        const auto args = QJsonDocument::fromJson(arguments);
        const auto fingerprint = QCryptographicHash::hash(name.toUtf8() + '\0' +
            (args.isObject() ? args.toJson(QJsonDocument::Compact) : arguments), QCryptographicHash::Sha256);
        if (++repeatedCalls_[fingerprint] > 2) {
            fail(QStringLiteral("Agent 重复调用了同一工具和参数。本轮已停止。"));
            return;
        }
        const auto available = std::any_of(tools_.cbegin(), tools_.cend(), [&name](const auto &tool) {
            return tool.toObject().value("name").toString() == name;
        });
        work.push_back({id, name, args.object(), args.isObject(), available});
    }
    const auto progress = assistant.value("content").toString().trimmed();
    if (!progress.isEmpty())
        emit toolProgress(progress);
    emit answerReset();
    messages_.append(assistant);
    if (std::any_of(work.cbegin(), work.cend(), [](const auto &call) { return call.name == executeSqlTool; })) {
        if (work.size() != 1 || !executeSql_ || sqlDispatched_) {
            const auto error = work.size() != 1 ? AgentToolResult{{}, "SQL_CALL_MUST_BE_ALONE",
                "Submit a SQL execution call alone after completing any metadata queries."} :
                sqlDispatched_ ? AgentToolResult{{}, "SQL_ALREADY_DISPATCHED",
                    "This turn already dispatched SQL. Use the earlier execution receipt and do not retry."} :
                AgentToolResult{{}, "TOOL_DISABLED", "SQL execution is unavailable in this mode."};
            for (qsizetype index = 0; index < work.size(); ++index) {
                const auto &call = work.at(index);
                appendToolResult(call.id, call.name, error, index == 0);
            }
            sendNext();
            return;
        }
        const auto &call = work.first();
        const auto sql = call.arguments.value("sql").toString();
        if (!call.valid || call.arguments.size() != 1 || sql.trimmed().isEmpty() || sql.contains(QChar::Null)) {
            appendToolResult(call.id, call.name, {{}, "INVALID_ARGUMENTS", "Pass only a non-empty sql string."});
            sendNext();
            return;
        }
        if (sql.trimmed() == rolledBackSql_) {
            appendToolResult(call.id, call.name, {{}, "SQL_RETRY_REQUIRES_CORRECTION",
                "The SQL batch failed and was rolled back. Correct its error before submitting SQL again."});
            sendNext();
            return;
        }
        pendingSqlCall_ = call.id;
        const auto execute = executeSql_;
        const QPointer<AiAgent> self(this);
        execute(sql, [self, generation = generation_, id = call.id, sql = sql.trimmed()](AgentToolResult result, bool dispatched) {
            if (!self || !self->active_ || self->generation_ != generation || self->pendingSqlCall_ != id)
                return;
            self->pendingSqlCall_.clear();
            const bool retry = dispatched && self->rolledBackSql_.isEmpty() && canRetryRolledBackSql(result);
            self->sqlDispatched_ = dispatched && !retry;
            if (retry)
                self->rolledBackSql_ = sql;
            if (dispatched && result)
                result.data.insert("canRetry", retry);
            self->appendToolResult(id, executeSqlTool, result);
            const bool trimmed = !dispatched && isSqlPreflightRejection(result.code) &&
                self->compactRejectedSqlAttempts(result.code != "SQL_BATCH_BYTES_EXCEEDED");
            self->sendNext(trimmed);
        });
        return;
    }
    const auto output = std::make_shared<QVector<AgentToolResult>>();
    cancellation_ = std::make_shared<std::atomic_bool>(false);
    const auto loaded = std::make_shared<QSet<QString>>(loadedSkills_);
    const auto reviewSubmitted = std::make_shared<bool>(reviewSubmitted_);
    worker_ = QThread::create([work, output, workspace = workspace_, scope = scope_, token = cancellation_,
                               skills = skills_, runtime = runtime_, loaded, requestWriteReview = requestWriteReview_, reviewSubmitted] {
        const auto count = std::min<qsizetype>(work.size(), toolCallsPerRound);
        for (qsizetype index = 0; index < count; ++index) {
            if (token->load())
                break;
            const auto &call = work.at(index);
            if (!call.available) {
                output->append(AgentToolResult{{}, "TOOL_UNAVAILABLE", "Use a tool offered for the current connection and mode."});
                continue;
            }
            if (!call.valid) {
                output->append(AgentToolResult{{}, "INVALID_ARGUMENTS", "Tool arguments must be one JSON object."});
                continue;
            }
            if (call.name == "quesail_load_skill" || call.name == "quesail_read_skill_file") {
                const auto id = call.arguments.value("id").toString();
                const auto skill = std::find_if(skills.cbegin(), skills.cend(),
                    [&id](const auto &entry) { return entry.id == id; });
                const bool reference = call.name == "quesail_read_skill_file";
                QString content;
                if (skill != skills.cend() && (!reference || loaded->contains(id)))
                    content = reference ? readAiSkillFile(*skill, call.arguments.value("path").toString()) :
                                          readAiSkill(*skill).left(12000);
                if (content.isEmpty()) {
                    output->append(AgentToolResult{{}, "SKILL_UNAVAILABLE", "The selected skill or text reference is unavailable."});
                } else {
                    loaded->insert(id);
                    output->append(AgentToolResult{QJsonObject{{"skill", skill->name}, {"text", content}}, {}, {}});
                }
                continue;
            }
            try {
                QElapsedTimer elapsed;
                elapsed.start();
                AgentToolResult result;
                if (requestWriteReview && call.name == "quesail_propose_sql") {
                    if (*reviewSubmitted) {
                        result = {{}, "REVIEW_ALREADY_SUBMITTED", "This request has already submitted a SQL review."};
                    } else {
                        result = submitScopedAgentReview(workspace, scope, call.arguments);
                        *reviewSubmitted = bool(result);
                    }
                } else {
                    result = runScopedAgentTool(workspace, scope, call.name, call.arguments, token, nullptr,
                                                runtime ? &*runtime : nullptr);
                }
                recordAgentAudit(workspace, "desktop", "Quesail AI", call.name, scope.connection,
                                 result ? QString("OK") : result.code, elapsed.elapsed());
                output->append(std::move(result));
            } catch (const std::exception &) {
                output->append(AgentToolResult{{}, "DATABASE_ERROR", "The scoped database request failed."});
            }
        }
    });
    worker_->setParent(this);
    connect(worker_, &QThread::finished, this, [this, work, output, loaded, reviewSubmitted] {
        worker_->deleteLater();
        worker_ = nullptr;
        cancellation_.reset();
        if (!active_)
            return;
        loadedSkills_ = *loaded;
        reviewSubmitted_ = *reviewSubmitted;
        for (qsizetype index = 0; index < work.size(); ++index) {
            const auto &call = work.at(index);
            if (index >= toolCallsPerRound) {
                const auto message = QStringLiteral("This call did not run. Retry it only if needed. "
                    "Send at most %1 tool calls per model response.").arg(toolCallsPerRound);
                appendToolResult(call.id, call.name, {{}, "TOOL_BATCH_LIMIT", message}, false);
                continue;
            }
            const auto result = index < output->size() ? output->at(index) :
                AgentToolResult{{}, "TIMEOUT", "The remaining tools did not run before the database deadline."};
            appendToolResult(call.id, call.name, result);
        }
        sendNext();
    });
    worker_->start();
}
}
