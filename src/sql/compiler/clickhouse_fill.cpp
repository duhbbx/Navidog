#include "parser.hpp"
#include <algorithm>
#include <charconv>
#include <set>
#include <tuple>

namespace quesail::sql::compiler {
void Parser::clickHouseOrderFill(OrderItem &order) {
  const auto offer = [&](std::string_view keyword) {
    if (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset) {
      nameCompletionProbe_->keywords.emplace_back(keyword);
      nameCompletionProbe_->keywordPunctuation = true;
    }
  };
  offer("WITH FILL");
  if (!eat("WITH")) return;
  auto fill = std::make_shared<ClickHouseOrderFill>();
  fill->origin.begin = previous().range.begin;
  offer("FILL");
  expect("FILL");
  fill->fillKeyword = previous().range;
  const auto bound = [&](std::string_view keyword, SourceRange &origin) {
    if (!eat(keyword)) return ExprId{};
    origin = previous().range;
    const auto value = expression();
    requireScalar(value);
    return value;
  };
  offer("FROM");
  fill->from = bound("FROM", fill->fromKeyword);
  offer("TO");
  fill->to = bound("TO", fill->toKeyword);
  offer("STEP");
  fill->step = bound("STEP", fill->stepKeyword);
  if (!fill->from) offer("STALENESS");
  fill->staleness = bound("STALENESS", fill->stalenessKeyword);
  if (at("FROM") || at("TO") || at("STEP") || at("STALENESS"))
    fail("WITH FILL options must be written once in FROM, TO, STEP, STALENESS order");
  fill->origin.end = previous().range.end;
  order.clickHouseFill = std::move(fill);
}

void Parser::clickHouseInterpolate(Statement &statement) {
  const bool hasFill = std::any_of(statement.orderBy.begin(), statement.orderBy.end(),
                                   [](const auto &item) { return bool(item.clickHouseFill); });
  const auto atProbe = [&] {
    return nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset;
  };
  if (hasFill && atProbe()) {
    nameCompletionProbe_->keywords.insert(nameCompletionProbe_->keywords.end(), {"INTERPOLATE", "LIMIT", "OFFSET"});
    nameCompletionProbe_->keywordPunctuation = true;
  }
  if (!eat("INTERPOLATE")) return;
  if (!hasFill) fail("INTERPOLATE requires ORDER BY WITH FILL");
  auto interpolation = std::make_shared<ClickHouseInterpolation>();
  interpolation->origin.begin = previous().range.begin;
  interpolation->explicitList = eat("(");
  if (interpolation->explicitList && !eat(")")) {
    do {
      syntaxNode();
      if (atProbe()) {
        nameCompletionProbe_->clickHouseInterpolationTarget = true;
        nameCompletionProbe_->keywordPunctuation = true;
      }
      const auto column = namePart();
      auto &item = interpolation->items.emplace_back();
      item.target = node({ExprKind::Name, column.range, {}, {column}, {}});
      if (atProbe()) nameCompletionProbe_->keywords.emplace_back("AS");
      if (eat("AS")) {
        item.expression = expression();
        requireScalar(item.expression);
      }
      item.origin = {column.range.begin, previous().range.end};
    } while (eat(","));
    expect(")");
  }
  interpolation->origin.end = previous().range.end;
  statement.clickHouseInterpolation = std::move(interpolation);
}

namespace {
ExprId aliasTarget(const ModelStatement &query, ExprId id) {
  for (std::size_t i = 0; id && i < query.projections.size(); ++i) {
    const auto &expression = query.expressions.at(id);
    if (!expression.outputColumn || *expression.outputColumn >= query.projections.size()) break;
    const auto target = query.projections[*expression.outputColumn].expression;
    if (!target || target == id) break;
    id = target;
  }
  return id;
}
const ModelExpression &numericLiteral(const ModelStatement &query, ExprId id, int &sign,
                                      bool allowInterval) {
  id = aliasTarget(query, id);
  for (std::size_t path = 0; id && path < query.expressions.size(); ++path) {
    const auto &expression = query.expressions.at(id);
    if (allowInterval && expression.kind == ExprKind::Interval && expression.operands.size() == 1) {
      id = aliasTarget(query, expression.operands.front());
      continue;
    }
    if (expression.kind != ExprKind::Unary || expression.operands.size() != 1 ||
        (expression.value != "+" && expression.value != "-")) break;
    if (expression.value == "-") sign = -sign;
    id = aliasTarget(query, expression.operands.front());
  }
  return query.expressions.at(id);
}
std::optional<int> numberSign(const ModelStatement &query, ExprId id) {
  if (!id) return {};
  int sign = 1;
  const auto &literal = numericLiteral(query, id, sign, true);
  if (literal.kind != ExprKind::Number) return {};
  const auto mantissa = std::string_view(literal.value).substr(0, literal.value.find_first_of("eE"));
  return mantissa.find_first_not_of("0.") == std::string_view::npos ? 0 : sign;
}
std::optional<std::int64_t> integerBound(const ModelStatement &query, ExprId id) {
  if (!id) return {};
  int sign = 1;
  const auto &literal = numericLiteral(query, id, sign, false);
  if (literal.kind != ExprKind::Number) return {};
  const auto spelling = sign < 0 ? "-" + literal.value : literal.value;
  std::int64_t value = 0;
  const auto end = spelling.data() + spelling.size();
  const auto parsed = std::from_chars(spelling.data(), end, value);
  return parsed.ec == std::errc{} && parsed.ptr == end ? std::optional<std::int64_t>(value) : std::nullopt;
}
auto bindingKey(const ColumnBinding &binding) {
  return std::make_tuple(binding.scope, binding.table, binding.column);
}
} // namespace

void validateClickHouseFill(Compilation &compilation, const ModelStatement &query) {
  const auto error = [&](ExprId id, const char *message) {
    compilation.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(id).origin, message);
  };
  std::set<ExprId> filledExpressions;
  std::set<std::vector<std::string>> filledNames, unboundFilledNames;
  std::set<std::tuple<QueryId, std::size_t, std::size_t>> filledBindings;
  for (const auto &order : query.orderBy) {
    if (!order.clickHouseFill) continue;
    if (query.clickHouseInterpolation) {
      const auto id = aliasTarget(query, order.expression);
      const auto &key = query.expressions.at(id);
      filledExpressions.insert(id);
      if (key.kind == ExprKind::Name) {
        filledNames.insert(key.name);
        if (!key.binding) unboundFilledNames.insert(key.name);
      }
      if (key.binding) filledBindings.insert(bindingKey(*key.binding));
    }
    checkStop(compilation);
    const auto &fill = *order.clickHouseFill;
    if (fill.from && fill.staleness)
      error(fill.staleness, "WITH FILL FROM cannot be combined with STALENESS");
    const int direction = order.descending ? -1 : 1;
    if (const auto sign = numberSign(query, fill.step); sign && *sign != direction)
      error(fill.step, "WITH FILL STEP must be nonzero and match sort direction");
    if (const auto sign = numberSign(query, fill.staleness); sign && *sign && *sign != direction)
      error(fill.staleness, "WITH FILL STALENESS must match sort direction");
    const auto from = integerBound(query, fill.from);
    const auto to = integerBound(query, fill.to);
    if (from && to && (order.descending ? *to > *from : *to < *from))
      error(fill.to, "WITH FILL TO precedes FROM in this sort direction");
    for (const auto bound : {fill.from, fill.to, fill.step, fill.staleness}) {
      if (!bound) continue;
      std::set<ExprId> visited;
      std::vector<ExprId> work{bound};
      while (!work.empty()) {
        checkStop(compilation);
        const auto id = aliasTarget(query, work.back());
        work.pop_back();
        if (!id || !visited.insert(id).second) continue;
        const auto &expression = query.expressions.at(id);
        if (expression.binding || !expression.coalescedBindings.empty()) {
          error(bound, "WITH FILL bounds must be constant expressions");
          break;
        }
        work.insert(work.end(), expression.operands.begin(), expression.operands.end());
      }
      const auto &literal = query.expressions.at(aliasTarget(query, bound));
      if (literal.kind == ExprKind::Null || literal.kind == ExprKind::String)
        error(bound, "WITH FILL bounds require numeric or temporal expressions");
    }
  }
  if (!query.clickHouseInterpolation) return;
  std::set<std::vector<std::string>> targets;
  for (const auto &item : query.clickHouseInterpolation->items) {
    checkStop(compilation);
    if (!targets.insert(query.expressions.at(item.target).name).second)
      error(item.target, "INTERPOLATE target appears more than once");
    const auto id = aliasTarget(query, item.target);
    const auto &target = query.expressions.at(id);
    const auto &names = target.binding ? unboundFilledNames : filledNames;
    if (filledExpressions.count(id) || (target.binding && filledBindings.count(bindingKey(*target.binding))) ||
        (target.kind == ExprKind::Name && names.count(target.name)))
      error(item.target, "cannot interpolate a sort key that uses WITH FILL");
  }
}
} // namespace quesail::sql::compiler
