#pragma once

#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {
std::shared_ptr<const TableDefinition> oracleIteratorDeclaredRecord(const NameResolutionContext &,
    const BasicTypeSpec<std::vector<std::string>> &);
std::vector<Diagnostic> oracleIteratorLiteralDiagnostics(const ModelExpression &, std::size_t binds,
    std::optional<std::size_t> expectedWidth, const LanguageOptions &, const CatalogSnapshot *, NameResolutionContext);
std::vector<Diagnostic> oracleAssociativeIteratorLiteralDiagnostics(const Compilation &, const CatalogSnapshot *);
inline bool isOracleIteratorQuerySource(const ModelExpression &source) {
  return source.kind == ExprKind::OracleIteratorQuery || source.kind == ExprKind::OracleIteratorDynamicQuery ||
      source.kind == ExprKind::OracleIteratorCursor;
}
bool oracleIterationStepIsNonPositive(const ModelStatement &, ExprId, const SqlType *);
void validateOracleAssociativeIteration(Compilation &, const ModelStatement &, const ModelExpression &,
                                        const SqlType *indexType = nullptr);
}
