#include "frontends.hpp"

#include <charconv>
#include <unordered_set>

namespace navidog::sql::compiler {
namespace {
using Granularity = DruidGranularitySyntax;
using Overwrite = DruidOverwriteMode;

std::string_view canonicalGranularity(std::string_view value, Granularity syntax) {
  using Match = std::pair<std::string_view, std::string_view>;
  constexpr Match choices[]{
      {"ALL", "ALL"}, {"ALL TIME", "ALL"}, {"SECOND", "PT1S"}, {"MINUTE", "PT1M"},
      {"FIVE_MINUTE", "PT5M"}, {"TEN_MINUTE", "PT10M"}, {"FIFTEEN_MINUTE", "PT15M"},
      {"THIRTY_MINUTE", "PT30M"}, {"HOUR", "PT1H"}, {"SIX_HOUR", "PT6H"}, {"EIGHT_HOUR", "PT8H"},
      {"DAY", "P1D"}, {"WEEK", "P1W"}, {"MONTH", "P1M"}, {"QUARTER", "P3M"}, {"YEAR", "P1Y"}, {"NONE", "NONE"}};
  for (const auto &[name, period] : choices) {
    if (syntax == Granularity::Floor && (name == "ALL" || name == "ALL TIME" || name == "NONE" ||
        name.find('_') != std::string_view::npos)) continue;
    if (syntax == Granularity::TimeFloor && (period == "NONE" || period == "ALL")) continue;
    if ((syntax != Granularity::TimeFloor && value == name) ||
        (syntax != Granularity::Floor && value == period))
      return period;
  }
  return {};
}

bool timestampLiteral(const ModelExpression &expression) {
  return expression.kind == ExprKind::TypedLiteral && expression.castType &&
      expression.castType->name.size() == 1 && asciiUpper(expression.castType->name.front()) == "TIMESTAMP";
}

bool timestampColumn(const ModelExpression &expression) {
  return expression.kind == ExprKind::Name && expression.name.size() == 1 && expression.name.front() == "__time";
}
} // namespace

std::optional<Statement> DruidParser::dialectStatement() {
  if (eat("EXPLAIN")) {
    expect("PLAN");
    expect("FOR");
    Statement result;
    result.kind = StatementKind::Explain;
    result.source = storeQuery(at("INSERT") || at("REPLACE") ? ingestionStatement() : select(true));
    return result;
  }
  if (at("INSERT") || at("REPLACE")) return ingestionStatement();
  return {};
}

Statement DruidParser::ingestionStatement() {
  Statement result;
  result.kind = StatementKind::Insert;
  result.insertSource = InsertSource::Query;
  auto &load = result.druidIngestion.emplace();
  const bool replace = eat("REPLACE");
  if (!replace) expect("INSERT");
  load.origin.begin = previous().range.begin;
  expect("INTO");
  const auto destination = current().range.begin;
  auto &target = result.target.emplace();
  target.name = referencedName(NameCompletionKind::Table);
  target.range = {destination, previous().range.end};
  if (target.name.size() > 2 ||
      (target.name.size() == 2 && context_.ast.identifier(target.name.front().identifier) != "druid"))
    fail("Druid ingestion destinations belong to the druid schema");
  if (replace) {
    result.replaceExisting = true;
    const auto begin = current().range.begin;
    expect("OVERWRITE");
    if (eat("ALL")) load.overwrite = Overwrite::All;
    else {
      expect("WHERE");
      load.overwrite = Overwrite::Filter;
      load.overwriteWhere = expression();
      requireScalar(load.overwriteWhere);
    }
    load.overwriteOrigin = {begin, previous().range.end};
  }
  if (!at("SELECT") && !at("WITH") && !at("("))
    fail("Druid ingestion requires a SELECT query");
  result.source = storeQuery(select(false, true));
  partitionGranularity(load);
  if (eat("CLUSTERED")) {
    const auto begin = previous().range.begin;
    expect("BY");
    do {
      if (load.clusteredBy.size() >= context_.options.limits.columnsPerQuery)
        fail("Druid clustering key count exceeds the column limit", DiagnosticCode::ResourceLimit);
      auto &entry = load.clusteredBy.emplace_back();
      entry.expression = expression();
      requireScalar(entry.expression);
      entry.descending = eat("DESC");
      if (!entry.descending) entry.explicitAscending = eat("ASC");
    } while (eat(","));
    load.clusterOrigin = {begin, previous().range.end};
  }
  load.origin.end = previous().range.end;
  result.range = load.origin;
  return result;
}

void DruidParser::partitionGranularity(DruidIngestion &load) {
  const auto begin = current().range.begin;
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"PARTITIONED BY"};
  expect("PARTITIONED");
  expect("BY");
  if (completionNameAhead())
    nameCompletionProbe_->keywords = {"ALL", "HOUR", "DAY", "MONTH", "YEAR", "FLOOR", "TIME_FLOOR"};
  std::string value;
  if (eat("ALL")) {
    eat("TIME");
    value = "ALL";
  } else if (at("FLOOR") || at("TIME_FLOOR")) {
    const bool dateFloor = eat("FLOOR");
    if (!dateFloor) expect("TIME_FLOOR");
    load.granularitySyntax = dateFloor ? Granularity::Floor : Granularity::TimeFloor;
    expect("(");
    const auto column = namePart(true);
    if (context_.ast.identifier(column.identifier) != "__time") {
      if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
        analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, column.range,
                                        "Druid partition granularity must use __time"});
    }
    if (dateFloor) {
      expect("TO");
      const auto unit = namePart(true);
      value = asciiUpper(context_.ast.identifier(unit.identifier));
    } else {
      expect(",");
      if (current().kind != TokenKind::String)
        fail("Druid TIME_FLOOR requires an ISO period literal");
      value = asciiUpper(take().value);
    }
    expect(")");
  } else if (current().kind == TokenKind::String) {
    load.granularitySyntax = Granularity::Literal;
    value = asciiUpper(take().value);
  } else {
    const auto granularity = namePart(true);
    value = asciiUpper(context_.ast.identifier(granularity.identifier));
  }
  const auto normalized = canonicalGranularity(value, load.granularitySyntax);
  if (normalized.empty() && (load.granularitySyntax == Granularity::Floor ||
                             load.granularitySyntax == Granularity::TimeFloor)) {
    if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
      analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, {begin, previous().range.end},
                                      "unsupported Druid FLOOR or TIME_FLOOR partition granularity"});
  }
  load.granularity = normalized.empty() ? std::move(value) : std::string(normalized);
  load.partitionOrigin = {begin, previous().range.end};
}

void DruidParser::pagination(SelectStatement &query) {
  if (at("FETCH") || (at("OFFSET") && (at("ROW", 2) || at("ROWS", 2)))) offsetFetch(query, false);
  else limitOffset(query, false, true);
}

bool DruidParser::customAliasBoundary() const {
  return (at("PARTITIONED") || at("CLUSTERED")) && at("BY", 1);
}

void DruidParser::validateDialectStatement(const Statement &statement) {
  if (statement.kind != StatementKind::Select && statement.kind != StatementKind::Explain && !statement.druidIngestion)
    fail("Druid executes SELECT, EXPLAIN and SQL ingestion statements in this grammar", DiagnosticCode::UnsupportedSyntax);
}

void validateDruidIngestion(Compilation &c, const ModelStatement &query, const ModelStatement &input,
                            const TableDefinition &output) {
  const auto &load = *query.druidIngestion;
  const auto error = [&](SourceRange where, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, where, std::move(message));
  };
  if (canonicalGranularity(load.granularity, Granularity::Identifier).empty())
    error(load.partitionOrigin, "unsupported Druid time partition granularity");
  if (load.granularitySyntax == Granularity::Literal && c.options.nativeProductVersion &&
      !c.options.nativeProductVersion->couldMeet(26))
    c.report(DiagnosticCode::UnsupportedVersion, load.partitionOrigin, "Druid requires version 26 for a literal partition granularity");
  if (load.granularity != "ALL" && (input.limit || input.offset))
    error(load.partitionOrigin, "Druid outer LIMIT and OFFSET require PARTITIONED BY ALL");
  if (!input.orderBy.empty())
    error(input.origin, "Druid ingestion uses CLUSTERED BY for the output sort order");

  std::unordered_set<std::string_view> names;
  bool time = false;
  for (const auto &column : output.columns) {
    checkStop(c);
    if (!column.name.empty() && !names.insert(column.name).second)
      c.report(DiagnosticCode::DuplicateAlias, input.origin, "duplicate Druid ingestion output column: " + column.name);
    time |= column.name == "__time";
  }
  if (load.granularity != "ALL" && output.complete && !time)
    error(input.origin, "Druid time-partitioned ingestion must project __time");

  for (const auto &key : load.clusteredBy) {
    checkStop(c);
    const auto &expression = query.expressions.at(key.expression);
    if (key.descending) error(expression.origin, "Druid CLUSTERED BY only accepts ascending order");
    if (expression.kind == ExprKind::Number) {
      std::size_t ordinal = 0;
      const auto *end = expression.value.data() + expression.value.size();
      const auto parsed = std::from_chars(expression.value.data(), end, ordinal);
      if (!ordinal || parsed.ec != std::errc{} || parsed.ptr != end ||
          (output.arityKnown && ordinal > output.columns.size()))
        error(expression.origin, "Druid clustering ordinal is outside the query output");
    } else if (expression.kind == ExprKind::Name && expression.name.size() == 1 &&
               output.complete && !names.count(expression.name.front())) {
      c.report(DiagnosticCode::UnknownColumn, expression.origin, "unknown Druid clustering column: " + expression.name.front());
    }
  }

  if (!load.overwriteWhere) return;
  std::vector<ExprId> search{load.overwriteWhere};
  while (!search.empty()) {
    checkStop(c);
    const auto id = search.back();
    search.pop_back();
    const auto &expr = query.expressions.at(id);
    const auto operation = asciiUpper(expr.value);
    if ((expr.kind == ExprKind::Binary && (operation == "AND" || operation == "OR")) ||
        (expr.kind == ExprKind::Unary && operation == "NOT")) {
      search.insert(search.end(), expr.operands.begin(), expr.operands.end());
      continue;
    }
    if (expr.kind == ExprKind::Binary && expr.operands.size() == 2 &&
        (operation == "<" || operation == "<=" || operation == ">" || operation == ">=")) {
      const auto &left = query.expressions.at(expr.operands[0]);
      const auto &right = query.expressions.at(expr.operands[1]);
      if (timestampColumn(left) && timestampLiteral(right)) continue;
    }
    if (expr.kind == ExprKind::Between && expr.operands.size() == 3 &&
        timestampColumn(query.expressions.at(expr.operands[0])) &&
        timestampLiteral(query.expressions.at(expr.operands[1])) &&
        timestampLiteral(query.expressions.at(expr.operands[2]))) continue;
    error(expr.origin, "Druid OVERWRITE WHERE compares __time against TIMESTAMP literals");
  }
}
} // namespace navidog::sql::compiler
