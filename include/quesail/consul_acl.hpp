#pragma once

#include "quesail/consul_commands.hpp"

namespace quesail {

bool isConsulAclMutation(const QString&);
QString consulAclResource(const CatalogNode&);
QJsonObject consulAclCommand(const CatalogNode&);
ConsulKvRequest consulAclRequest(const ConnectionProfile&, const QJsonObject&);
QueryResult decodeConsulAcl(const ConsulKvRequest&, int, const QByteArray&, QueryLimits,
                           const Cancellation&, QString* newToken = nullptr);
CatalogResult consulAclCatalog(Database&, const CatalogNode&, const Cancellation&);

}
