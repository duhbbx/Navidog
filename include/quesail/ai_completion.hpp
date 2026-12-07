#pragma once

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QMap>
#include <QPointer>
#include <QUrl>

class QNetworkAccessManager;
class QNetworkReply;

namespace quesail {

enum class AiApi { ChatCompletions, OpenAiResponses, AnthropicMessages };
QString aiApiKey(AiApi api);
AiApi aiApiFromKey(const QString &key);
QUrl aiCompletionEndpoint(const QString &input, AiApi api = AiApi::ChatCompletions);
QString aiSqlDraft(const QString &answer);
QJsonArray aiAssistantMessages(const QJsonObject &request, bool agent = false);

struct AiModelRequest {
    AiApi api = AiApi::ChatCompletions;
    QUrl endpoint;
    QString model;
    QByteArray key;
    QMap<QByteArray, QByteArray> headers;
    QString reasoning, proxy;
};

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
    void replied(const QJsonObject &message);
    void completed(const QString &answer);
    void modelsReady(const QStringList &models);
    void failed(const QString &message);

private:
    void start(const AiModelRequest &model, const QUrl &url, const QByteArray &body, bool discovery);

    QNetworkAccessManager *manager_;
    QPointer<QNetworkReply> pending_;
};

}
