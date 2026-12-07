#pragma once

#include "navidog/types.hpp"

#include <QJsonObject>
#include <QUrl>

namespace navidog {

struct SqsMessageCommand {
    enum class Operation { Publish, Preview, Subscribe };
    Operation operation=Operation::Preview;
    QUrl queue;
    QJsonObject request;
    QString messageId;
    int wait=0;
};

QUrl sqsQueueUrl(const ConnectionProfile&,const QString& url);
SqsMessageCommand parseSqsMessageCommand(const ConnectionProfile&,const QJsonObject&,QueryLimits);

}
