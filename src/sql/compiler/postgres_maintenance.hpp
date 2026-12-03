#pragma once

#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {
std::shared_ptr<const ModelPgRepack> lowerPgRepack(Compilation &, const PgRepackSyntax &,
    const NameResolutionContext &, const CatalogSnapshot *);
std::shared_ptr<const ModelPgReindex> lowerPgReindex(Compilation &, const PgReindexSyntax &,
    const NameResolutionContext &, const CatalogSnapshot *);
}
