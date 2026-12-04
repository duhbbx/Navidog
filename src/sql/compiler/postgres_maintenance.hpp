#pragma once

#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {
std::optional<std::uint64_t> parsePgWalPosition(std::string_view);
std::string pgWalPositionText(std::uint64_t);
std::optional<int> parsePgDurationMilliseconds(const std::string &);
std::shared_ptr<const ModelPgRepack> lowerPgRepack(Compilation &, const PgRepackSyntax &,
    const NameResolutionContext &, const CatalogSnapshot *);
std::shared_ptr<const ModelPgReindex> lowerPgReindex(Compilation &, const PgReindexSyntax &,
    const NameResolutionContext &, const CatalogSnapshot *);
}
