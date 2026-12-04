#pragma once

#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {
std::shared_ptr<const ModelPgSubscription> lowerPgSubscription(Compilation &, const PgSubscriptionSyntax &);
std::optional<bool> pgSubscriptionBoolean(const ModelPgSubscription &, PgSubscriptionOption);
std::optional<std::string_view> pgSubscriptionText(const ModelPgSubscription &, PgSubscriptionOption);
bool pgSubscriptionRefreshes(const ModelPgSubscription &);
TransactionEffect pgSubscriptionEffect(const ModelPgSubscription &);
}
