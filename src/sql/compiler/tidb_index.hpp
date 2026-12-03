#pragma once

#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {

inline bool tiDbIndexComparison(std::string_view op) {
  return op == "=" || op == "<>" || op == "!=" || op == "<" || op == ">" || op == "<=" || op == ">=";
}
inline bool tiDbIndexLiteral(ExprKind kind) {
  return kind == ExprKind::Number || kind == ExprKind::String || kind == ExprKind::Boolean ||
         kind == ExprKind::BinaryLiteral;
}
struct TiDbIndexPredicateParts {
  ExprId column, literal; // Null tests have no comparison literal.
};

template<class Lookup>
std::optional<TiDbIndexPredicateParts> tiDbIndexPredicateParts(ExprId root, Lookup lookup) {
  const auto &predicate = lookup(root);
  if (predicate.kind == ExprKind::IsNull && predicate.operands.size() == 1 &&
      (predicate.value == "IS NULL" || predicate.value == "IS NOT NULL") &&
      lookup(predicate.operands[0]).kind == ExprKind::Name)
    return TiDbIndexPredicateParts{predicate.operands[0], 0};
  if (predicate.kind != ExprKind::Binary || predicate.operands.size() != 2 || !tiDbIndexComparison(predicate.value))
    return {};
  const auto left = predicate.operands[0], right = predicate.operands[1];
  if (lookup(left).kind == ExprKind::Name && tiDbIndexLiteral(lookup(right).kind))
    return TiDbIndexPredicateParts{left, right};
  if (lookup(right).kind == ExprKind::Name && tiDbIndexLiteral(lookup(left).kind))
    return TiDbIndexPredicateParts{right, left};
  return {};
}

void validateTiDbIndexPredicates(Compilation &);

} // namespace navidog::sql::compiler
