#pragma once

#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {
std::shared_ptr<const TableDefinition> oracleIteratorDeclaredRecord(const NameResolutionContext &,
    const BasicTypeSpec<std::vector<std::string>> &);
bool oracleIterationStepIsNonPositive(const ModelStatement &, ExprId, const SqlType *);
void validateOracleAssociativeIteration(Compilation &, const ModelStatement &, const ModelExpression &,
                                        const SqlType *indexType = nullptr);
}
