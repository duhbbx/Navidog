#pragma once

#include "navidog/types.hpp"
#include <QJsonObject>

namespace navidog {

enum class EtcdChange { Create, Update, Delete };

struct EtcdMutation {
    EtcdChange change;
    QByteArray key;
    QJsonObject transaction;
};

struct EtcdAccountRequest {
    QByteArray path;
    QJsonObject body;
    QString resultField;
    bool writes = false;
    bool needsPassword = false;
    QByteArray method = "POST";
};

struct EtcdV2KeyRequest {
    QByteArray method, path, body;
    QString key;
    bool directory = false;
};

bool isEtcdMutation(const QString& operation);
QString etcdKeyLabel(const QByteArray& key);
QJsonObject etcdKeySelector(const QByteArray& key);
QByteArray etcdPrefixEnd(QByteArray prefix);
qint64 etcdWireInteger(const QJsonValue&, qint64 fallback = 0);
EtcdMutation etcdV3Mutation(const ConnectionProfile&, const QJsonObject&);
QueryResult decodeEtcdV3Mutation(const EtcdMutation&, const QJsonObject&, QueryLimits);
QByteArray etcdV2Path(const QString& key);
EtcdV2KeyRequest etcdV2Mutation(const ConnectionProfile&, const QJsonObject&);
QueryResult decodeEtcdV2Mutation(const EtcdV2KeyRequest&, const QJsonObject&, QueryLimits);
EtcdAccountRequest etcdV3AccountRequest(const ConnectionProfile&, const QJsonObject&);
QueryResult decodeEtcdV3Account(const EtcdAccountRequest&, const QJsonObject&, QueryLimits);
EtcdAccountRequest etcdV2AccountRequest(const ConnectionProfile&, const QJsonObject&);
QueryResult decodeEtcdV2Account(const EtcdAccountRequest&, const QJsonObject&, QueryLimits);

}
