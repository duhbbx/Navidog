#pragma once

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QUrl>

class QNetworkAccessManager;
class QNetworkReply;

namespace quesail {

QUrl aiCompletionEndpoint(const QString &input);
QString aiSqlDraft(const QString &answer);
QJsonArray aiAssistantMessages(const QJsonObject &request);

class AiCompletion final : public QObject {
    Q_OBJECT
public:
    explicit AiCompletion(QObject *parent = nullptr);
    void send(const QUrl &endpoint, const QString &model, const QByteArray &key, const QJsonArray &messages);
    void cancel();
    bool active() const;

signals:
    void completed(const QString &answer);
    void failed(const QString &message);

private:
    QNetworkAccessManager *manager_;
    QPointer<QNetworkReply> pending_;
};

}
