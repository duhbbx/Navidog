#pragma once

#include "navidog/types.hpp"

#include <QJsonObject>

namespace navidog {

struct RabbitMqMessageCommand {
    enum class Operation { Preview, Publish, Subscribe };
    Operation operation=Operation::Preview;
    QByteArray path;
    QJsonObject body;
    QString vhost, name, key;
    QByteArray streamOffset;
    int count=10, seconds=5;
};

bool rabbitMqStreamAvailable();
RabbitMqMessageCommand parseRabbitMqMessageCommand(bool readOnly,const QJsonObject&,QueryLimits);

}
