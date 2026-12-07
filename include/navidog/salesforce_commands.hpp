#pragma once

#include "navidog/catalog.hpp"

#include <QJsonObject>

namespace navidog {

QByteArray salesforceApiPath(const QString& detectedVersion);
QByteArray salesforceQueryPath(const QByteArray& api,const QString& soql,bool tooling=false,bool includeDeleted=false);
QByteArray salesforceNextPath(const QByteArray& api,const QString& locator,bool tooling=false);
QByteArray salesforceDescribePath(const QByteArray& api,const QString& object,bool tooling=false);
QString salesforcePreviewCommand(const CatalogNode& node);

}
