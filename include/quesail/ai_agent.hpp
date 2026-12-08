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
    explicit AiAgent(QObject *parent = nullptr);
    ~AiAgent() override;
    bool active() const;
    void start(const QString &workspace, const AgentScope &scope, const AiModelRequest &model,
               const QJsonArray &messages, int rounds = 8, const QVector<AiSkill> &skills = {}, std::optional<ConnectionProfile> runtime = {}, bool requestWriteReview = false);
    void cancel();

signals:
    void retryScheduled(int attempt, int delayMs);
    void answerDelta(const QString &text);
    void answerReset();
    void completed(const QString &answer);
    void failed(const QString &message);
    void toolFinished(const QString &name, const QJsonObject &result);

private:
    void receive(const QJsonObject &message);
    void finish();
    AiCompletion *client_;
    QThread *worker_ = nullptr;
    QString workspace_;
    AgentScope scope_;
    AiModelRequest model_;
    QJsonArray messages_, tools_;
    QVector<AiSkill> skills_;
    std::optional<ConnectionProfile> runtime_;
    QSet<QString> loadedSkills_;
    Cancellation cancellation_;
    QSet<QString> seenCalls_;
    int roundsLeft_ = 0;
    bool active_ = false;
    bool requestWriteReview_ = false;
    bool reviewSubmitted_ = false;
};

}
