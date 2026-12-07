#pragma once

#include "navidog/types.hpp"

#include <QJsonObject>

namespace navidog {

struct ArtemisCommand {
    enum class Operation { Queues, Addresses, Consumers, Browse, Publish, Subscribe };
    Operation operation=Operation::Queues;
    QString resource, address, routing, target, filter;
    QString body;
    bool binary=false, durable=true;
    int page=1, count=25, seconds=5;
};

QString artemisBrokerMBean(const QString& broker);
QString artemisAddressMBean(const QString& broker,const QString& address);
QString artemisQueueMBean(const QString& broker,const QString& address,const QString& routing,const QString& name);
ArtemisCommand parseArtemisCommand(bool readOnly,const QJsonObject&,QueryLimits);
bool artemisSubscriptionAvailable();

}
