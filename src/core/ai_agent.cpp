#include "quesail/ai_agent.hpp"
#include "quesail/agent_management.hpp"
#include "quesail/agent_review.hpp"
#include <QElapsedTimer>

#include <QJsonDocument>
#include <QThread>
#include <algorithm>

namespace quesail {
namespace {
struct ModelCall {
    QString id, name;
    QJsonObject arguments;
    bool valid = false;
};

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

QJsonObject reviewRequestTool() {
    for (const auto &entry : agentReviewTools()) {
        auto tool = entry.toObject();
        if (tool.value("name") != "quesail_propose_sql")
            continue;
        auto schema = tool.value("inputSchema").toObject();
        auto properties = schema.value("properties").toObject();
        for (const QString field : {"connection", "database", "schema"})
            properties.remove(field);
        schema.insert("properties", properties);
        schema.insert("required", QJsonArray{"sql"});
        tool.insert("inputSchema", schema);
        return tool;
    }
    return {};
}

AgentToolResult proposeScopedChange(const QString &workspace, const AgentScope &scope, QJsonObject arguments) {
    if (arguments.contains("connection") || arguments.contains("database") || arguments.contains("schema"))
        return {{}, "SCOPE_DENIED", "The review must use the conversation's database scope."};
    arguments.insert("connection", scope.connection);
    if (!scope.database.isEmpty())
        arguments.insert("database", scope.database);
    if (!scope.schema.isEmpty())
        arguments.insert("schema", scope.schema);
    return runAgentReviewTool(workspace, "quesail_propose_sql", arguments);
}

QJsonObject boundedToolOutput(const QJsonObject &source) {
    constexpr int budget = 12000;
    if (QJsonDocument(source).toJson(QJsonDocument::Compact).size() <= budget)
        return source;
    auto result = source;
    for (const QString key : {"rows", "objects", "columns"}) {
        if (!result.value(key).isArray())
            continue;
        const auto input = result.value(key).toArray();
        result.insert("truncatedForModel", true);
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
}

AiAgent::AiAgent(QObject *parent) : QObject(parent), client_(new AiCompletion(this)) {
    connect(client_, &AiCompletion::retryScheduled, this, &AiAgent::retryScheduled);
    connect(client_, &AiCompletion::replied, this, &AiAgent::receive);
    connect(client_, &AiCompletion::answerDelta, this, &AiAgent::answerDelta);
    connect(client_, &AiCompletion::failed, this, [this](const QString &message) {
        if (active_) {
            finish();
            emit failed(message);
        }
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
                    const QJsonArray &messages, int rounds, const QVector<AiSkill> &skills, std::optional<ConnectionProfile> runtime, bool requestWriteReview) {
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
    if (requestWriteReview_) {
        const auto reviewTool = reviewRequestTool();
        if (!reviewTool.isEmpty())
            tools_.append(reviewTool);
    }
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
    seenCalls_.clear();
    roundsLeft_ = std::clamp(rounds, 1, 16);
    active_ = true;
    client_->send(model_, messages_, tools_);
}

void AiAgent::finish() {
    active_ = false;
    requestWriteReview_ = false;
    reviewSubmitted_ = false;
    model_ = {};
    messages_ = {};
    tools_ = {};
    skills_.clear();
    runtime_.reset();
    loadedSkills_.clear();
    seenCalls_.clear();
}

void AiAgent::cancel() {
    client_->cancel();
    if (cancellation_)
        cancellation_->store(true);
    finish();
}

void AiAgent::receive(const QJsonObject &message) {
    if (!active_)
        return;
    const auto calls = message.value("tool_calls").toArray();
    if (calls.isEmpty()) {
        const auto answer = message.value("content").toString();
        finish();
        emit completed(answer);
        return;
    }
    if (roundsLeft_-- <= 0 || calls.size() > 4 || seenCalls_.size() + calls.size() > 24) {
        finish();
        emit failed(QStringLiteral("达到 Agent 工具调用上限。已完成的查询仍可在执行过程查看。"));
        return;
    }
    QVector<ModelCall> work;
    for (const auto &entry : calls) {
        const auto call = entry.toObject();
        const auto id = call.value("id").toString();
        const auto function = call.value("function").toObject();
        const auto name = function.value("name").toString();
        if (id.isEmpty() || id.size() > 256 || seenCalls_.contains(id) || name.size() > 64) {
            finish();
            emit failed(QStringLiteral("模型返回了无效或重复的工具调用。"));
            return;
        }
        seenCalls_.insert(id);
        const auto args = QJsonDocument::fromJson(function.value("arguments").toString().toUtf8());
        work.push_back({id, name, args.object(), args.isObject()});
    }
    emit answerReset();
    messages_.append(message);
    const auto output = std::make_shared<QVector<AgentToolResult>>();
    cancellation_ = std::make_shared<std::atomic_bool>(false);
    const auto loaded = std::make_shared<QSet<QString>>(loadedSkills_);
    const auto reviewSubmitted = std::make_shared<bool>(reviewSubmitted_);
    worker_ = QThread::create([work, output, workspace = workspace_, scope = scope_, token = cancellation_,
                               skills = skills_, runtime = runtime_, loaded, requestWriteReview = requestWriteReview_, reviewSubmitted] {
        for (const auto &call : work) {
            if (token->load())
                break;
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
                        result = proposeScopedChange(workspace, scope, call.arguments);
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
        for (int index = 0; index < work.size(); ++index) {
            const auto &call = work.at(index);
            const auto result = index < output->size() ? output->at(index) :
                AgentToolResult{{}, "TIMEOUT", "The remaining tools did not run before the database deadline."};
            const auto data = boundedToolOutput(result.json());
            emit toolFinished(call.name, data);
            messages_.append(QJsonObject{{"role", "tool"}, {"tool_call_id", call.id},
                {"content", QString::fromUtf8(QJsonDocument(data).toJson(QJsonDocument::Compact))}});
        }
        client_->send(model_, messages_, tools_);
    });
    worker_->start();
}
}
