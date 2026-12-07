#pragma once

#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {
std::shared_ptr<const ModelPgPublication> lowerPgPublication(Compilation &, const PgPublicationSyntax &,
    const NameResolutionContext &, const CatalogSnapshot *,
    const std::function<QueryId(const Statement &)> &bindPredicate);
}
