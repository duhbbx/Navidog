#include "tidb_index.hpp"
#include "parser.hpp"

#include <charconv>

namespace quesail::sql::compiler {
namespace {

bool integerLiteral(const ModelExpression &literal) {
  if (literal.kind == ExprKind::Boolean) return true;
  if (literal.kind != ExprKind::Number) return false;
  const auto end = literal.value.data() + literal.value.size();
  std::uint64_t integer = 0;
  const auto parsed = std::from_chars(literal.value.data(), end, integer);
  return parsed.ptr == end && parsed.ec == std::errc{};
}

bool compatibleLiteral(const SqlType &column, const ModelExpression &literal) {
  switch (column.family) {
  case TypeFamily::Boolean:
  case TypeFamily::Integer: return integerLiteral(literal);
  case TypeFamily::Decimal:
  case TypeFamily::Floating: return literal.kind == ExprKind::Number && !integerLiteral(literal);
  case TypeFamily::Character:
  case TypeFamily::VarCharacter:
  case TypeFamily::String:
    return literal.kind == ExprKind::String || literal.kind == ExprKind::BinaryLiteral;
  case TypeFamily::Bytes:
  case TypeFamily::Binary:
  case TypeFamily::VarBinary:
    return literal.kind == ExprKind::BinaryLiteral || literal.kind == ExprKind::String;
  case TypeFamily::Date:
  case TypeFamily::Time:
  case TypeFamily::Timestamp: return literal.kind == ExprKind::String;
  default: return true;
  }
}

} // namespace

void validateTiDbIndexPredicates(Compilation &c) {
  for (const auto &q : c.model.queries) {
    if (!q.ddl) continue;
    const auto lookup = [&](ExprId id) -> const ModelExpression & { return q.expressions.at(id); };
    const auto validate = [&](ExprId predicate) {
      if (!predicate) return;
      checkStop(c);
      const auto parts = tiDbIndexPredicateParts(predicate, lookup);
      if (!parts || !parts->literal) return;
      const auto &column = lookup(parts->column);
      const auto &literal = lookup(parts->literal);
      const auto &type = c.model.types.get(column.sqlType);
      if (column.binding && !compatibleLiteral(type, literal))
        c.report(DiagnosticCode::InvalidQueryShape, literal.origin,
                 "TiDB partial index literal is incompatible with the declared column type");
    };
    const auto &ddl = *q.ddl;
    validate(ddl.predicate);
    for (const auto &index : ddl.tableIndexes)
      validate(index.predicate);
    for (const auto &action : ddl.actions)
      if (action.index && !action.indexCreationSkipped) validate(action.index->predicate);
  }
}

} // namespace quesail::sql::compiler
