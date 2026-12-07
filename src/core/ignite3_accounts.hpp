#pragma once

#include "quesail/server_accounts.hpp"

namespace quesail {
ServerAccountCatalog ignite3AccountCatalog(const QJsonValue& providers,const QString& currentUser);
QJsonObject ignite3AccountPatch(const ServerAccountChange&,bool preview);
}
