#pragma once

#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {
std::shared_ptr<const ModelPgPublication> lowerPgPublication(Compilation &, const PgPublicationSyntax &,
    const NameResolutionContext &, const CatalogSnapshot *,
    const std::function<QueryId(const Statement &)> &bindPredicate);
}
