#pragma once
#include <QJsonObject>
#include <QList>
#include <QString>

namespace navidog {
struct DynamoKey {
    QString name, type;
};
struct DynamoTable {
    QString name, identity, arn, status;
    QList<DynamoKey> keys;
};
struct DynamoRequest {
    QByteArray action;
    QJsonObject body;
};
QString dynamoTableName(const QString&);
DynamoTable dynamoTable(const QString& name, const QJsonObject& description);
QJsonObject dynamoKey(const DynamoTable&, const QJsonObject&, bool exact = true);
QJsonObject dynamoDocument(const QJsonObject&);
bool dynamoWrites(const QString& operation);
DynamoRequest dynamoRequest(const QJsonObject&, int maxRows, bool readOnly, const DynamoTable& = {});
}
