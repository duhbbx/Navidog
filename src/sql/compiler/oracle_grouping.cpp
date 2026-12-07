#include "oracle_grouping.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "parser.hpp"
#include <algorithm>
#include <charconv>
#include <limits>

namespace quesail::sql::compiler {
namespace {
const ModelExpression *groupingLiteral(const ModelStatement &q, ExprId id) {
  const auto &root = q.expressions.at(id);
  const auto &number = root.kind == ExprKind::Unary && root.operands.size() == 1 &&
      (root.value == "+" || root.value == "-") ? q.expressions.at(root.operands.front()) : root;
  return number.kind == ExprKind::Number ? &number : nullptr;
}
} // namespace

bool oracleGroupingNumericLiteral(const ModelStatement &q, ExprId id) {
  return groupingLiteral(q, id) != nullptr;
}

std::optional<std::size_t> oracleGroupingPosition(const ModelStatement &q, ExprId id) {
  const auto *number = groupingLiteral(q, id);
  if (!number || q.expressions.at(id).value == "-") return {};
  constexpr auto outOfRange = std::numeric_limits<std::size_t>::max();
  std::string_view decimal(number->value);
  if (decimal.empty() || decimal.size() > 256) return outOfRange;
  int exponent = 0;
  if (const auto offset = decimal.find_first_of("eE"); offset != std::string_view::npos) {
    auto text = decimal.substr(offset + 1);
    if (!text.empty() && text.front() == '+') text.remove_prefix(1);
    const auto *end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, exponent);
    if (parsed.ec != std::errc{} || parsed.ptr != end || exponent < -1000 || exponent > 1000)
      return outOfRange;
    decimal = decimal.substr(0, offset);
  }
  std::string digits(decimal);
  auto point = decimal.find('.');
  if (point == std::string_view::npos) point = digits.size();
  else digits.erase(point, 1);
  if (digits.empty() || digits.find_first_not_of("0123456789") != std::string::npos) return outOfRange;
  const auto first = digits.find_first_not_of('0');
  if (first == std::string::npos) return 0;
  // Oracle NUMBER can round a long fraction across an integer boundary.
  if (digits.find_last_not_of('0') - first + 1 > 38) return outOfRange;
  const int integralSize = int(point) + exponent - int(first);
  if (integralSize <= 0) return 0;
  if (integralSize > std::numeric_limits<std::size_t>::digits10 + 1) return outOfRange;
  digits.erase(0, first);
  digits.resize(integralSize, '0');
  std::size_t position = 0;
  const auto result = std::from_chars(digits.data(), digits.data() + digits.size(), position);
  return result.ec == std::errc{} ? position : outOfRange;
}

void resolveOracleGroupingAll(Compilation &c, ModelStatement &q) {
  if (!q.groupByAll || c.dialect != Dialect::Oracle) return;
  std::vector<ExprId> keys;
  std::size_t visits = 0;
  const auto maxVisits = std::min<std::size_t>(c.options.limits.nodes, 250000) * 4;
  for (const auto &projection : q.projections) {
    checkStop(c);
    const auto id = projection.expression;
    const auto &root = q.expressions.at(id);
    if (root.kind == ExprKind::Star) return;
    if (root.kind == ExprKind::Number || root.kind == ExprKind::String || root.kind == ExprKind::Null ||
        root.kind == ExprKind::Boolean || root.kind == ExprKind::TypedLiteral || root.kind == ExprKind::Parameter ||
        root.localSymbol || (root.kind == ExprKind::Unary && root.value == "+" && groupingLiteral(q, id)))
      continue;
    bool excluded = false, unknown = false;
    std::vector<ExprId> pending{id};
    while (!pending.empty() && !excluded) {
      if (++visits > maxVisits) {
        c.report(DiagnosticCode::ResourceLimit, root.origin, "Oracle GROUP BY ALL expression limit exceeded");
        return;
      }
      if ((visits & 127u) == 0) checkStop(c);
      const auto ref = pending.back();
      pending.pop_back();
      const auto &value = q.expressions.at(ref);
      excluded = value.query || value.window || value.kind == ExprKind::Window || value.kind == ExprKind::AggregateFilter;
      if (value.kind == ExprKind::Call) {
        const auto kind = callKind(value, Dialect::Oracle);
        const auto native = !value.routineResolved ?
            builtinOperator(Dialect::Oracle, value.name, value.nameQuoted, value.operands.size()) : std::nullopt;
        excluded |= kind == RoutineKind::Aggregate || kind == RoutineKind::Window ||
            (native && (native->name == "GROUPING" || native->name == "GROUPING_ID"));
        unknown |= kind == RoutineKind::Unknown || kind == RoutineKind::TableFunction;
      }
      if (!excluded) pending.insert(pending.end(), value.operands.begin(), value.operands.end());
    }
    if (excluded) continue;
    if (unknown) return;
    keys.push_back(id);
  }
  q.groupBy = std::move(keys);
  q.oracleGroupingKeysResolved = true;
}
} // namespace quesail::sql::compiler
