#pragma once

#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {
bool oracleIterationStepIsNonPositive(const ModelStatement &, ExprId, const SqlType *);
void validateOracleAssociativeIteration(Compilation &, const ModelStatement &, const ModelExpression &,
                                        const SqlType *indexType = nullptr);
}
