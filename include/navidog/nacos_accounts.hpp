#pragma once

#include "navidog/nacos_commands.hpp"
#include "navidog/server_accounts.hpp"

namespace navidog {

QJsonObject nacosAccountCommand(const ConnectionProfile&, const ServerAccountChange&);
NacosRequest nacosAccountRequest(const ConnectionProfile&, const QJsonObject&, const QString& password = {});
QueryResult decodeNacosAccounts(const NacosRequest&, int, const QByteArray&, QueryLimits, const Cancellation&);

}
