#pragma once

#include "navidog/types.hpp"

#include <QJsonObject>

namespace navidog {

bool serviceBusMessageWorkerAvailable();
QJsonObject serviceBusMessageCommand(const ConnectionProfile&,const QJsonObject&,QueryLimits);
QueryResult serviceBusMessageResult(const ConnectionProfile&,QJsonObject,QueryLimits,const Cancellation&);

}
