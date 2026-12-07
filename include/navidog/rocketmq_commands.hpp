#pragma once

#include "navidog/types.hpp"
#include <QJsonObject>

namespace navidog {

struct RocketMqMessageCommand {
    enum class Operation { Publish, Preview, Follow };
    Operation operation=Operation::Preview;
    QString topic, broker, key, tag;
    QByteArray payload;
    int queue=0, count=16, seconds=5;
    qint64 offset=-1;
    bool latest=false;
};

RocketMqMessageCommand parseRocketMqMessageCommand(bool readOnly,const QJsonObject&);

}
