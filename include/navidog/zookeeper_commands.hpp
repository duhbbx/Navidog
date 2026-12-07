#pragma once

#include "navidog/types.hpp"
#include <QJsonObject>

namespace navidog {

struct ZooKeeperAcl {
    QString scheme, identity;
    int permissions = 0;
};

struct ZooKeeperCommand {
    QString operation, path, mode;
    QByteArray data;
    QVector<ZooKeeperAcl> acl;
    int version = 0;
    std::optional<qint64> creationZxid;
    bool writes = false;
    bool nullData = false;
};

bool isZooKeeperMutation(const QString& operation);
bool validZooKeeperPath(const QString& path);
ZooKeeperCommand parseZooKeeperCommand(const ConnectionProfile&, const QString& script);

}
