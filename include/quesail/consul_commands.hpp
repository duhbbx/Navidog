#pragma once

#include "quesail/catalog.hpp"
#include <QJsonObject>

namespace quesail {

struct ConsulKvRequest {
    QByteArray method, path, body;
    QString operation, key;
    bool writes = false;
    bool explicitScope = false;
};

bool isConsulKvMutation(const QString& operation);
ConsulKvRequest consulKvRequest(const ConnectionProfile&, const QJsonObject&);
QueryResult decodeConsulKv(const ConsulKvRequest&, int status, const QByteArray&, QueryLimits, const Cancellation&);
QJsonObject consulKvCommand(const CatalogNode&);
CatalogResult consulKvCatalog(Database&, const CatalogNode&, const Cancellation&);

}
