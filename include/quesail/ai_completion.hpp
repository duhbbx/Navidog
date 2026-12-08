#pragma once

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QMap>
#include <QPointer>
#include <QUrl>
#include <functional>

class QNetworkAccessManager;
class QNetworkReply;
class QNetworkRequest;
class QTimer;

namespace quesail {

enum class AiApi { ChatCompletions, OpenAiResponses, AnthropicMessages };
QString aiApiKey(AiApi api);
AiApi aiApiFromKey(const QString &key);
QUrl aiCompletionEndpoint(const QString &input, AiApi api = AiApi::ChatCompletions);
QString aiSqlDraft(const QString &answer, bool requireSingleBlock = false);
QString aiExecutableSql(const QString &answer);
bool isAiReasoningLevel(const QString &level);
QJsonArray aiAssistantMessages(const QJsonObject &request, bool agent = false);

constexpr int aiMaxRequestRetries = 20;
constexpr int aiMaxToolRounds = 500;
constexpr int aiMaxContextTokens = 1000000;
constexpr int aiMinOutputTokens = 256;
constexpr int aiMaxOutputTokens = 1000000;

struct AiModelRequest {
    AiApi api = AiApi::ChatCompletions;
    QUrl endpoint;
    QString model;
    QByteArray key;
    QMap<QByteArray, QByteArray> headers;
    QString reasoning, proxy;
    int maxRetries = 0;
    int contextTokens = 0;
    int outputTokens = 0;
    bool stream = false;
};

int aiEffectiveOutputTokens(const AiModelRequest &model);

class AiCompletion final : public QObject {
    Q_OBJECT
public:
    explicit AiCompletion(QObject *parent = nullptr);
    void send(const QUrl &endpoint, const QString &model, const QByteArray &key, const QJsonArray &messages);
    void send(const AiModelRequest &model, const QJsonArray &messages, const QJsonArray &tools = {});
    void discover(const AiModelRequest &model);
    void cancel();
    bool active() const;

signals:
    void answerDelta(const QString &text);
    void replied(const QJsonObject &message);
    void completed(const QString &answer);
    void modelsReady(const QStringList &models, const QMap<QString, QStringList> &reasoningLevels,
                     const QMap<QString, int> &contextLimits);
    void retryScheduled(int attempt, int delayMs);
    void failed(const QString &message);

private:
    void start(const AiModelRequest &model, const QUrl &url, const QByteArray &body, bool discovery);
    void attempt(const QNetworkRequest &request, const QByteArray &body, AiApi api, bool discovery, int retriesLeft,
                 int retryNumber = 1, bool streaming = false);

    QNetworkAccessManager *manager_;
    QPointer<QNetworkReply> pending_;
    QTimer *retryTimer_;
    std::function<void()> retryAction_;
};

}
