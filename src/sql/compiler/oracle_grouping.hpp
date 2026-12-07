#pragma once

#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {
bool oracleGroupingNumericLiteral(const ModelStatement &, ExprId);
// Empty means an expression that Oracle treats as a grouping value. A
// position outside the representable range returns SIZE_MAX.
std::optional<std::size_t> oracleGroupingPosition(const ModelStatement &, ExprId);
void resolveOracleGroupingAll(Compilation &, ModelStatement &);
} // namespace quesail::sql::compiler
