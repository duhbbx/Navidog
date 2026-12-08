#pragma once
#include "quesail/ai_completion.hpp"
#include <QSet>

namespace quesail {
QJsonObject aiProviderBody(const AiModelRequest &model, const QJsonArray &messages, const QJsonArray &tools);
QJsonObject aiProviderReply(AiApi api, const QJsonObject &reply);

class AiStreamReply final {
public:
    explicit AiStreamReply(AiApi api) : api_(api) {}
    QString append(const QByteArray &chunk);
    QString finish();
    QJsonObject message() const;
    const QString &error() const { return error_; }

private:
    QString event(const QByteArray &payload, const QByteArray &eventType);
    QString chatEvent(const QJsonObject &value);
    QString responsesEvent(const QString &type, const QJsonObject &value);
    QString anthropicEvent(const QString &type, const QJsonObject &value);

    AiApi api_;
    QByteArray buffer_, payload_, eventType_;
    QString text_, error_;
    QJsonObject finalResponse_, usage_;
    QMap<int, QJsonObject> items_;
    QMap<int, QString> partialInputs_;
    QSet<int> openBlocks_;
    bool done_ = false;
};
}
