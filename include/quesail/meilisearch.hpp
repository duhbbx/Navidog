#pragma once

#include <QJsonObject>
#include <optional>

namespace quesail {
struct MeiliIndexChange {
    QByteArray method, path;
    QString name, identity;
    std::optional<QJsonObject> body;
};

struct MeiliTask {
    quint32 uid = 0;
    QString status, type, index, reason;
    bool pending() const;
    bool changesIndex() const;
};

QByteArray meiliIndexPath(const QString& uid);
QString meiliIndexIdentity(const QString& uid, const QJsonObject& definition);
MeiliIndexChange meiliIndexChange(bool readOnly, const QJsonObject& command);
QJsonObject meiliSearchBody(const QJsonObject& command, int maximumRows, int& visibleRows);
quint32 meiliTaskUid(const QJsonValue& value);
MeiliTask meiliTask(const QJsonObject& response, bool submitted);
}
