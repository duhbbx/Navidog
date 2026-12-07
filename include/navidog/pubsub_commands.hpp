#pragma once

#include "navidog/types.hpp"

#include <QJsonObject>

namespace navidog {

struct PubSubCommand {
    enum class Operation { Publish, Pull, Subscribe };
    Operation operation=Operation::Pull;
    QByteArray path;
    QJsonObject body;
    bool ephemeral=false;
    QString filterId, orderingKey;
    int seconds=10, count=10;
};

QByteArray pubSubResourcePath(const ConnectionProfile&,const QString& resource,bool topic);
PubSubCommand parsePubSubCommand(const ConnectionProfile&,const QJsonObject&,QueryLimits);

}
