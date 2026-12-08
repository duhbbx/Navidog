#pragma once
#include "agent_access.hpp"
#include "ai_completion.hpp"
#include "ai_skills.hpp"
#include <QSet>

class QThread;

namespace quesail {

class AiAgent final : public QObject {
    Q_OBJECT
public:
    using SqlCompletion = std::function<void(const AgentToolResult &, bool dispatched)>;
    using SqlExecution = std::function<void(const QString &, SqlCompletion)>;
    static constexpr auto executeSqlTool = "quesail_execute_sql";

    explicit AiAgent(QObject *parent = nullptr);
    ~AiAgent() override;
    bool active() const;
    void start(const QString &workspace, const AgentScope &scope, const AiModelRequest &model,
               const QJsonArray &messages, int rounds = 8, const QVector<AiSkill> &skills = {},
               std::optional<ConnectionProfile> runtime = {}, bool requestWriteReview = false,
               SqlExecution executeSql = {});
    void cancel();

signals:
    void retryScheduled(int attempt, int delayMs);
    void answerDelta(const QString &text);
    void toolProgress(const QString &text);
    void answerReset();
    void completed(const QString &answer);
    void failed(const QString &message);
    void toolFinished(const QString &name, const QJsonObject &result);
    void stepStarted(int step, int maximum, bool contextTrimmed);
    void tokensUsed(qint64 input, qint64 output, bool estimated);

private:
    void receive(const QJsonObject &message);
    void sendNext(bool trimmed = false);
    void compactToolExchange(qsizetype start, qsizetype end);
    bool compactRejectedSqlAttempts(bool keepLatest);
    void appendToolResult(const QString &id, const QString &name, const AgentToolResult &result,
                          bool countsTowardErrorLimit = true);
    void fail(const QString &message);
    void finish();
    AiCompletion *client_;
    QThread *worker_ = nullptr;
    QString workspace_;
    AgentScope scope_;
    AiModelRequest model_;
    QJsonArray messages_, tools_;
    QJsonArray toolMemory_;
    QJsonObject executionMemory_;
    QVector<AiSkill> skills_;
    std::optional<ConnectionProfile> runtime_;
    QSet<QString> loadedSkills_;
    Cancellation cancellation_;
    QSet<QString> seenCalls_;
    QHash<QByteArray, int> repeatedCalls_;
    SqlExecution executeSql_;
    QString pendingSqlCall_;
    QString rolledBackSql_;
    quint64 generation_ = 0;
    qint64 inputTokens_ = 0, outputTokens_ = 0;
    int estimatedInput_ = 0;
    bool estimatedUsage_ = false;
    int originalMessages_ = 0;
    int maxRounds_ = 0;
    int roundsLeft_ = 0;
    int consecutiveErrors_ = 0;
    bool sqlDispatched_ = false;
    bool active_ = false;
    bool requestWriteReview_ = false;
    bool reviewSubmitted_ = false;
};

}
