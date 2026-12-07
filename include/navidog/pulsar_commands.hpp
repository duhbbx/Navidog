#pragma once

#include "navidog/catalog.hpp"

#include <QJsonObject>

namespace navidog {

struct PulsarCommand {
    enum class Operation { Tenants, Namespaces, Topics, Stats, Subscriptions, Partitions, Read, Publish };
    Operation operation = Operation::Tenants;
    QString tenant, nameSpace, domain, topic, key, subscription;
    QByteArray httpPath, socketPath, payload;
    QString start = "earliest";
    int seconds = 5;
    std::optional<int> partition;
    bool keySpecified = false;
};

PulsarCommand parsePulsarCommand(const ConnectionProfile&, const QJsonObject&);
QString pulsarPreviewSql(const CatalogNode&);
bool pulsarMessageTransportAvailable();

}
