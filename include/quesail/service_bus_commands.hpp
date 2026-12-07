#pragma once

#include "quesail/types.hpp"

#include <QJsonObject>

namespace quesail {

bool serviceBusMessageWorkerAvailable();
QJsonObject serviceBusMessageCommand(const ConnectionProfile&,const QJsonObject&,QueryLimits);
QueryResult serviceBusMessageResult(const ConnectionProfile&,QJsonObject,QueryLimits,const Cancellation&);

}
