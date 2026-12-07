#pragma once

#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {
std::shared_ptr<const ModelPgSubscription> lowerPgSubscription(Compilation &, const PgSubscriptionSyntax &);
std::optional<bool> pgSubscriptionBoolean(const ModelPgSubscription &, PgSubscriptionOption);
std::optional<std::string_view> pgSubscriptionText(const ModelPgSubscription &, PgSubscriptionOption);
bool pgSubscriptionRefreshes(const ModelPgSubscription &);
TransactionEffect pgSubscriptionEffect(const ModelPgSubscription &);
}
