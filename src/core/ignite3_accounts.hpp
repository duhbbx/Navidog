#pragma once

#include "navidog/server_accounts.hpp"

namespace navidog {
ServerAccountCatalog ignite3AccountCatalog(const QJsonValue& providers,const QString& currentUser);
QJsonObject ignite3AccountPatch(const ServerAccountChange&,bool preview);
}
