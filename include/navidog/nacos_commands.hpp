#pragma once

#include "navidog/catalog.hpp"
#include <QJsonObject>

namespace navidog {

struct NacosRequest {
    QByteArray method, path, body, expectedMd5;
    QString operation, namespaceId, group, dataId, historyId;
    int page = 0;
    bool writes = false;
};

bool isNacosMutation(const QString&);
NacosRequest nacosRequest(const ConnectionProfile&, const QJsonObject&);
QueryResult decodeNacos(const NacosRequest&, int status, const QByteArray&, QueryLimits, const Cancellation&);
QJsonObject nacosNodeCommand(const CatalogNode&);
CatalogResult nacosCatalog(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);

}
