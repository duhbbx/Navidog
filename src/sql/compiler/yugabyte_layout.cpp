#include "parser.hpp"

#include <charconv>
#include <unordered_map>
#include <unordered_set>

namespace navidog::sql::compiler {
namespace {
using BoundKind = YugabyteSplitBoundKind;
using Order = YugabyteIndexOrder;

std::optional<std::int64_t> integer(std::string_view text) {
  const auto first = text.find_first_not_of(" \t\r\n\f\v");
  if (first == std::string_view::npos) return {};
  const auto last = text.find_last_not_of(" \t\r\n\f\v");
  text = text.substr(first, last - first + 1);
  if (text.front() == '+') {
    text.remove_prefix(1);
    if (text.empty() || text.front() == '-') return {};
  }
  const auto end = text.data() + text.size();
  std::int64_t value = 0;
  const auto converted = std::from_chars(text.data(), end, value);
  if (converted.ec == std::errc{} && converted.ptr == end) return value;
  return {};
}

std::optional<std::int64_t> integerBound(const ModelStatement &q, ExprId id) {
  const auto &expression = q.expressions.at(id);
  if (expression.kind == ExprKind::Number || expression.kind == ExprKind::String)
    return integer(expression.value);
  if (expression.kind != ExprKind::Unary || expression.operands.size() != 1 ||
      (expression.value != "-" && expression.value != "+")) return {};
  const auto &operand = q.expressions.at(expression.operands.front());
  if (operand.kind != ExprKind::Number) return {};
  return integer(expression.value + operand.value);
}

std::optional<int> compareBound(const ModelStatement &q,
                                const YugabyteSplitBound &a, const YugabyteSplitBound &b,
                                bool numeric, bool descending) {
  const auto rank = [](BoundKind kind) {
    return kind == BoundKind::Minimum ? 0 : kind == BoundKind::Maximum ? 2 : 1;
  };
  if (a.kind != BoundKind::Expression || b.kind != BoundKind::Expression)
    return rank(a.kind) - rank(b.kind);
  if (numeric) {
    const auto left = integerBound(q, a.expression);
    const auto right = integerBound(q, b.expression);
    if (left && right) {
      const int order = (*left > *right) - (*left < *right);
      return descending ? -order : order;
    }
  }
  const auto &left = q.expressions.at(a.expression);
  const auto &right = q.expressions.at(b.expression);
  if ((left.kind == ExprKind::Number || left.kind == ExprKind::String) &&
      left.kind == right.kind && left.value == right.value)
    return 0;
  // Text ordering depends on the server collation. Casts and complex
  // expressions may also need server evaluation before comparison.
  return {};
}
} // namespace

void validateYugabyteTableLayout(Compilation &c, const ModelStatement &q) {
  if (q.kind != StatementKind::Create || !q.ddl || q.ddl->object != ObjectKind::Table)
    return;
  const auto &ddl = *q.ddl;
  const auto *primary = ddl.yugabyteTablePrimaryKey();
  const bool range = ddl.yugabyteTableHasRangePrefix();
  const auto invalid = [&](SourceRange origin, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, origin, std::move(message));
  };
  if (primary) {
    std::unordered_set<std::string_view> names;
    for (std::size_t i = 0; i < primary->columns.size(); ++i) {
      const auto *part = primary->yugabyteKeyOrder.empty() ? nullptr : &primary->yugabyteKeyOrder[i];
      if (!names.insert(primary->columns[i]).second)
        invalid(part ? part->origin : primary->origin,
                "duplicate primary key column: " + primary->columns[i]);
      if (part && part->order == Order::Hash && i >= std::max<std::size_t>(
              1, primary->yugabyteKeyOrder.front().hashGroupSize))
        invalid(part->origin, range ? "a HASH key cannot follow a range key" :
            "YugabyteDB composite hash keys must use a single leading group");
    }
  }
  // YugabyteDB parses and ignores split options on temporary tables.
  if (ddl.temporary) return;
  if (ddl.tabletCount && range)
    invalid(ddl.yugabyteSplitOrigin, "SPLIT INTO requires a hash-sharded YugabyteDB table");
  if (ddl.yugabyteSplitPoints.empty()) return;
  if (!range) {
    invalid(ddl.yugabyteSplitOrigin, "SPLIT AT VALUES requires an explicit range primary key");
    return;
  }
  const auto width = primary->columns.size();
  using Column = BasicColumnSpec<std::string, std::vector<std::string>>;
  std::unordered_map<std::string_view, const Column *> definitions;
  for (const auto &column : ddl.definitions) definitions.emplace(column.name, &column);
  std::vector<int> integerBits(width);
  for (std::size_t i = 0; i < width; ++i) {
    const auto at = definitions.find(primary->columns[i]);
    if (at == definitions.end()) continue;
    const auto type = resolveDeclaredType(at->second->type, c.dialect).type;
    if (type.family == TypeFamily::Integer && !type.arrayDimensions)
      integerBits[i] = type.bits.value_or(64);
  }
  const YugabyteSplitBound minimum{BoundKind::Minimum, 0, {}};
  const YugabyteSplitPoint *previous = nullptr;
  for (const auto &point : ddl.yugabyteSplitPoints) {
    checkStop(c);
    bool valid = point.bounds.size() <= width;
    if (!valid) invalid(point.origin, "a split point cannot contain more values than primary key columns");
    for (std::size_t i = 0; i < point.bounds.size() && i < width; ++i) {
      const auto &bound = point.bounds[i];
      if (!bound.expression) continue;
      const auto &value = q.expressions.at(bound.expression);
      if (value.kind == ExprKind::Null) {
        invalid(bound.origin, "NULL is not allowed in a YugabyteDB range split point");
        valid = false;
      }
      if (const int bits = integerBits[i]; bits > 0) {
        const auto parsed = integerBound(q, bound.expression);
        if (!parsed && value.kind == ExprKind::String) {
          invalid(bound.origin, "quoted split value cannot be read as an integer");
          valid = false;
        } else if (parsed && bits < 64) {
          const auto limit = std::int64_t{1} << (bits - 1);
          if (*parsed < -limit || *parsed >= limit) {
            invalid(bound.origin, "split value is outside the primary key column's integer range");
            valid = false;
          }
        }
      }
    }
    if (previous && valid) {
      std::optional<int> order = 0;
      for (std::size_t i = 0; i < width && order && *order == 0; ++i) {
        const auto &left = i < previous->bounds.size() ? previous->bounds[i] : minimum;
        const auto &right = i < point.bounds.size() ? point.bounds[i] : minimum;
        order = compareBound(q, left, right, integerBits[i] != 0, primary->yugabyteKeyOrder[i].order == Order::Descending);
      }
      if (order && *order >= 0)
        invalid(point.origin, *order == 0 ? "duplicate YugabyteDB table split point" :
            "split points must follow the declared primary key ordering");
    }
    previous = valid ? &point : nullptr;
  }
}
} // namespace navidog::sql::compiler
