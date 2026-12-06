#include "frontends.hpp"

#include <algorithm>
#include <limits>
#include <set>

namespace navidog::sql::compiler {
namespace {

const BasicColumnSpec<std::string, std::vector<std::string>> *columnNamed(
    const ModelDdl &ddl, std::string_view name) {
  const auto field = std::find_if(ddl.definitions.begin(), ddl.definitions.end(),
      [&](const auto &column) { return column.name == name; });
  return field == ddl.definitions.end() ? nullptr : &*field;
}

} // namespace

ExprId TimesTenParser::pageBound() {
  if (current().kind == TokenKind::Parameter) {
    const auto param = take();
    return node({ExprKind::Parameter, param.range, param.value, {}, {}});
  }
  const auto token = current();
  const auto value = ddlUnsignedInteger();
  if (!value || value > std::numeric_limits<std::int32_t>::max())
    fail("TimesTen row position must be a positive INTEGER", DiagnosticCode::InvalidQueryShape);
  return node({ExprKind::Number, token.range, token.value, {}, {}});
}

void TimesTenParser::selectBeforeQuantifier(SelectStatement &query) {
  if (at("FIRST")) {
    const auto lookahead = tokens_.at(cursor_ + 1).kind;
    if (lookahead != TokenKind::Parameter && lookahead != TokenKind::Number && !at("-", 1)) return;
    take();
    query.limit.count = pageBound();
    query.limit.syntax = LimitSyntax::TimesTenFirst;
  } else if (at("ROWS")) {
    const auto lookahead = tokens_.at(cursor_ + 1).kind;
    if (lookahead != TokenKind::Parameter && lookahead != TokenKind::Number && !at("-", 1)) return;
    const auto begin = take().range.begin;
    const auto first = pageBound();
    expect("TO");
    const auto last = pageBound();
    query.limit.syntax = LimitSyntax::TimesTenRows;
    query.limit.rowNumberRange = RowNumberRange{first, last, {begin, previous().range.end}};
  }
}

bool TimesTenParser::customAliasBoundary() const {
  return at("AGING") || at("DISTRIBUTE") || (at("UNIQUE") && at("HASH", 1));
}

TimesTenAgingPeriod TimesTenParser::period() {
  const auto begin = current().range.begin;
  TimesTenAgingPeriod value;
  value.amount = ddlUnsignedInteger();
  if (!value.amount)
    fail("TimesTen AGING periods must be positive", DiagnosticCode::InvalidQueryShape);
  if (eat("SECOND") || eat("SECONDS")) value.unit = IntervalUnit::Second;
  else if (eat("MINUTE") || eat("MINUTES")) value.unit = IntervalUnit::Minute;
  else if (eat("HOUR") || eat("HOURS")) value.unit = IntervalUnit::Hour;
  else if (eat("DAY") || eat("DAYS")) value.unit = IntervalUnit::Day;
  else fail("TimesTen AGING requires SECOND, MINUTE, HOUR or DAY units");
  value.origin = {begin, previous().range.end};
  return value;
}

bool TimesTenParser::createDialectDdl(Statement &statement, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  if (ddl.name.size() > 2 || ddl.orReplace || ddl.ifNotExists || ddl.unique)
    fail("TimesTen CREATE TABLE accepts an optional owner and a table name");
  const bool scaleout = context_.options.extension == SqlExtension::TimesTenScaleout;
  if (eat("(")) {
    do {
      if (ddl.columns.size() + ddl.definitions.size() + ddl.constraints.size() >=
          std::min<std::size_t>(1000, context_.options.limits.columnsPerQuery))
        fail("TimesTen table element count exceeds the analysis limit", DiagnosticCode::ResourceLimit);
      if (constraintStart()) ddl.constraints.push_back(constraintSpec());
      else if (at(",", 1) || at(")", 1)) ddl.columns.push_back(namePart());
      else ddl.definitions.push_back(columnSpec());
    } while (eat(","));
    expect(")");
  }
  auto &options = ddl.timesTenTable.emplace();
  options.origin.begin = ddl.name.front().range.begin;
  if (eat("UNIQUE")) {
    expect("HASH");
    expect("ON");
    columnList(options.hashColumns);
    expect("PAGES");
    expect("=");
    options.hashPages = ddlUnsignedInteger();
    if (!*options.hashPages)
      fail("TimesTen hash index pages must be positive", DiagnosticCode::InvalidQueryShape);
  }
  if (eat("AGING")) {
    if (scaleout || ddl.temporary)
      fail("TimesTen AGING requires a permanent Classic table", DiagnosticCode::InvalidQueryShape);
    auto &aging = options.aging.emplace();
    if (!eat("LRU")) {
      expect("USE");
      aging.column = namePart();
      expect("LIFETIME");
      aging.lifetime = period();
      if (eat("CYCLE")) aging.cycle = period();
    }
    if (eat("OFF")) aging.enabled = false;
    else eat("ON");
  }
  if (eat("DISTRIBUTE")) {
    if (!scaleout || ddl.temporary)
      fail("TimesTen DISTRIBUTE BY requires a permanent Scaleout table", DiagnosticCode::InvalidQueryShape);
    expect("BY");
    if (eat("HASH")) {
      options.distribution = TimesTenDistribution::Hash;
      if (at("(")) columnList(options.distributionColumns);
    } else if (eat("REFERENCE")) {
      options.distribution = TimesTenDistribution::Reference;
      if (eat("(")) {
        options.foreignKey = namePart();
        expect(")");
      }
    } else {
      expect("DUPLICATE");
      options.distribution = TimesTenDistribution::Duplicate;
    }
  }
  if (ddl.temporary) {
    ddl.onCommit = "DELETE ROWS";
    if (eat("ON")) {
      expect("COMMIT");
      if (eat("PRESERVE")) ddl.onCommit = "PRESERVE ROWS";
      else expect("DELETE");
      expect("ROWS");
    }
  }
  if (eat("AS")) {
    if (ddl.temporary)
      fail("TimesTen global temporary tables cannot use AS SELECT", DiagnosticCode::InvalidQueryShape);
    if (!ddl.definitions.empty())
      fail("TimesTen CREATE TABLE AS SELECT uses column names without declarations");
    auto query = select(false, true);
    if (!query.orderBy.empty() || !query.rowLocks.empty() || query.setOperation)
      fail("TimesTen CTAS SELECT does not allow ORDER BY, row locks or set operations");
    statement.source = storeQuery(std::move(query));
  } else if (ddl.definitions.empty() || !ddl.columns.empty()) {
    fail("TimesTen CREATE TABLE requires typed columns or AS SELECT");
  }
  options.origin.end = previous().range.end;
  return true;
}

void validateTimesTen(Compilation &c, const ModelStatement &statement) {
  for (std::size_t i = statement.id - 1; i < c.model.queries.size(); ++i) {
    checkStop(c);
    const auto &query = c.model.at(i);
    if (query.limitSyntax == LimitSyntax::TimesTenFirst && query.id != statement.id && query.id != statement.source)
      c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(query.limit).origin,
               "TimesTen FIRST is only available on the outer query");
  }
  if (!statement.ddl || !statement.ddl->timesTenTable) return;
  const auto &ddl = *statement.ddl;
  const auto &options = *ddl.timesTenTable;
  const auto report = [&](DiagnosticCode code, std::string message) {
    c.report(code, options.origin, std::move(message));
  };
  const auto keyColumns = [&](const auto &columns) {
    std::set<std::string> names;
    for (const auto &column : columns) {
      checkStop(c);
      if (!names.insert(column).second)
        report(DiagnosticCode::InvalidQueryShape, "duplicate TimesTen key column: " + column);
      if (!ddl.definitions.empty() && !columnNamed(ddl, column))
        report(DiagnosticCode::UnknownColumn, "TimesTen key column is not in the table: " + column);
    }
    return names;
  };
  if (!options.hashColumns.empty()) {
    const auto hash = keyColumns(options.hashColumns);
    std::set<std::string> primary;
    std::size_t definitions = 0;
    for (const auto &constraint : ddl.constraints)
      if (constraint.kind == ConstraintKind::PrimaryKey) {
        ++definitions;
        primary.insert(constraint.columns.begin(), constraint.columns.end());
      }
    for (const auto &column : ddl.definitions)
      for (const auto &constraint : column.constraints)
        if (constraint.kind == ConstraintKind::PrimaryKey) {
          ++definitions;
          primary.insert(column.name);
        }
    if (definitions != 1 || hash != primary)
      report(DiagnosticCode::InvalidQueryShape,
             "TimesTen UNIQUE HASH ON must match the table's primary key columns");
  }
  if (options.distribution == TimesTenDistribution::Hash)
    keyColumns(options.distributionColumns);
  if (options.distribution == TimesTenDistribution::Reference) {
    std::size_t matches = 0;
    for (const auto &constraint : ddl.constraints)
      if (constraint.kind == ConstraintKind::ForeignKey && (!options.foreignKey || constraint.name == options.foreignKey)) ++matches;
    for (const auto &column : ddl.definitions)
      for (const auto &constraint : column.constraints)
        if (constraint.kind == ConstraintKind::ForeignKey && (!options.foreignKey || constraint.name == options.foreignKey)) ++matches;
    if (matches != 1)
      report(DiagnosticCode::InvalidQueryShape, "TimesTen DISTRIBUTE BY REFERENCE requires an unambiguous foreign key");
  }
  if (options.aging && options.aging->column) {
    const auto *column = columnNamed(ddl, *options.aging->column);
    if (!column) {
      if (!ddl.definitions.empty())
        report(DiagnosticCode::UnknownColumn, "TimesTen AGING column is not in the table: " + *options.aging->column);
      return;
    }
    const auto type = resolveDeclaredType(column->type, c.model.sourceProfile());
    bool notNull = column->nullable == false;
    for (const auto &constraint : column->constraints)
      notNull |= constraint.kind == ConstraintKind::PrimaryKey;
    for (const auto &constraint : ddl.constraints)
      if (constraint.kind == ConstraintKind::PrimaryKey)
        notNull |= std::find(constraint.columns.begin(), constraint.columns.end(), column->name) != constraint.columns.end();
    if (!notNull || (type.type.family != TypeFamily::Timestamp && type.type.family != TypeFamily::Date))
      report(DiagnosticCode::InvalidQueryShape, "TimesTen time-based aging requires a NOT NULL DATE or TIMESTAMP column");
  }
}

} // namespace navidog::sql::compiler
