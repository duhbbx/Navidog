#include "frontends.hpp"

#include <algorithm>
#include <set>

namespace navidog::sql::compiler {
namespace {
auto editLayout(DdlSyntax &ddl) {
  return ddl.singleStoreLayout ? std::make_shared<BasicSingleStoreLayout<NamePart>>(*ddl.singleStoreLayout)
                               : std::make_shared<BasicSingleStoreLayout<NamePart>>();
}
} // namespace

void SingleStoreParser::tableStorePrefix(DdlSyntax &ddl) {
  if (!at("ROWSTORE") && !at("REFERENCE")) return;
  auto layout = editLayout(ddl);
  layout->prefix.begin = current().range.begin;
  layout->rowstore = eat("ROWSTORE");
  if (ddl.temporary) fail("SingleStore table storage must precede TEMPORARY");
  layout->reference = eat("REFERENCE");
  if (layout->rowstore && !layout->reference) {
    if (eat("GLOBAL")) {
      expect("TEMPORARY");
      ddl.temporary = ddl.globalTemporary = true;
    } else {
      ddl.temporary = eat("TEMPORARY");
    }
  }
  if (!at("TABLE")) fail("SingleStore table storage and placement require TABLE");
  layout->prefix.end = previous().range.end;
  ddl.singleStoreLayout = std::move(layout);
}

BasicSingleStoreKey<NamePart> SingleStoreParser::distributionKey(bool shard, std::size_t begin) {
  BasicSingleStoreKey<NamePart> key;
  if (!at("(") && !at("USING")) key.name = namePart();
  const auto readMethod = [&] {
    if (!shard || key.method) fail("unexpected SingleStore key USING clause");
    if (eat("HASH")) key.method = TableIndexMethod::Hash;
    else if (eat("BTREE")) key.method = TableIndexMethod::Btree;
    else fail("expected HASH or BTREE for the SingleStore shard key");
  };
  if (eat("USING")) readMethod();
  expect("(");
  if (!at(")")) do {
    syntaxNode();
    if (key.columns.size() >= context_.options.limits.columnsPerQuery)
      fail("SingleStore key column limit exceeded", DiagnosticCode::ResourceLimit);
    const auto column = namePart();
    key.columns.push_back(column);
    key.columnOrigins.push_back(column.range);
    if (!shard) {
      if (eat("DESC")) key.descending.push_back(true);
      else if (eat("ASC")) key.descending.push_back(false);
      else key.descending.emplace_back();
    }
  } while (eat(","));
  expect(")");
  if (eat("USING")) readMethod();
  if (shard) key.metadataOnly = eat("METADATA_ONLY");
  key.origin = {begin, previous().range.end};
  return key;
}

bool SingleStoreParser::customTableElement(DdlSyntax &ddl) {
  const bool namedShard = at("CONSTRAINT") &&
      ((at("SHARD", 1) && at("KEY", 2)) || (at("SHARD", 2) && at("KEY", 3)));
  const bool shard = namedShard || (at("SHARD") && at("KEY", 1));
  const bool sort = at("SORT") && at("KEY", 1);
  const bool group = at("COLUMN") && at("GROUP", 1);
  if (!shard && !sort && !group) return false;
  auto layout = editLayout(ddl);
  const auto begin = take().range.begin;
  if (group) {
    if (layout->columnGroup) fail("duplicate SingleStore COLUMN GROUP");
    expect("GROUP");
    if (!at("(")) layout->columnGroupName = namePart();
    expect("(");
    expect("*");
    expect(")");
    layout->columnGroup = SourceRange{begin, previous().range.end};
  } else {
    auto &key = shard ? layout->shard : layout->sort;
    if (key) fail(shard ? "duplicate SingleStore SHARD KEY" : "duplicate SingleStore SORT KEY");
    std::optional<NamePart> constraint;
    if (namedShard) {
      if (!at("SHARD")) constraint = namePart();
      expect("SHARD");
    }
    expect("KEY");
    key = distributionKey(shard, begin);
    if (constraint && key->name) fail("SingleStore shard key name is specified twice");
    if (constraint) key->name = constraint;
  }
  ddl.singleStoreLayout = std::move(layout);
  return true;
}

bool SingleStoreParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  using Option = SingleStoreTableOptionKind;
  std::optional<Option> option;
  if (at("AUTOSTATS_CARDINALITY_MODE")) option = Option::Cardinality;
  else if (at("AUTOSTATS_HISTOGRAM_MODE")) option = Option::Histogram;
  else if (at("AUTOSTATS_SAMPLING")) option = Option::Sampling;
  else if (at("SQL_MODE")) option = Option::SqlMode;
  if (!option) return false;
  const auto keyword = take();
  auto layout = editLayout(ddl);
  if (std::any_of(layout->options.begin(), layout->options.end(),
                  [&](const auto &item) { return item.kind == *option; }))
    fail("duplicate SingleStore table option: " + keyword.value);
  expect("=");
  if (*option == Option::SqlMode && current().kind != TokenKind::String)
    fail("SingleStore SQL_MODE requires a string");
  if (current().kind != TokenKind::Word && current().kind != TokenKind::String)
    fail("expected a SingleStore table option value");
  const auto value = take();
  layout->options.push_back({*option, value.value, {keyword.range.begin, value.range.end}});
  ddl.singleStoreLayout = std::move(layout);
  return true;
}

bool SingleStoreParser::customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &column) {
  if (!eat("SERIES")) return false;
  if (column.singleStoreSeriesTimestamp) fail("duplicate SingleStore SERIES TIMESTAMP");
  const auto begin = previous().range.begin;
  expect("TIMESTAMP");
  column.singleStoreSeriesTimestamp = SourceRange{begin, previous().range.end};
  return true;
}

void validateSingleStoreLayouts(Compilation &c) {
  using Names = std::set<std::string>;
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (!query.ddl || query.ddl->object != ObjectKind::Table) continue;
    const auto &ddl = *query.ddl;
    std::optional<SourceRange> series;
    const auto validateSeries = [&](const auto &column) {
      if (!column.singleStoreSeriesTimestamp) return;
      const auto origin = *column.singleStoreSeriesTimestamp;
      if (series) c.report(DiagnosticCode::InvalidQueryShape, origin, "only one SingleStore SERIES TIMESTAMP is allowed");
      series = origin;
      const auto type = resolveDeclaredType(column.type, c.model.sourceProfile(), TypeUse::Declaration).type;
      if (type.family != TypeFamily::Date && type.family != TypeFamily::Time && type.family != TypeFamily::Timestamp)
        c.report(DiagnosticCode::InvalidQueryShape, origin, "SERIES TIMESTAMP requires DATE, TIME, DATETIME or TIMESTAMP");
    };
    for (const auto &column : ddl.definitions) validateSeries(column);
    for (const auto &action : ddl.actions)
      if (action.column) validateSeries(*action.column);
    if (query.kind != StatementKind::Create || !ddl.singleStoreLayout) continue;
    const auto &layout = *ddl.singleStoreLayout;
    for (const auto &option : layout.options) {
      const auto value = asciiUpper(option.value);
      using Kind = SingleStoreTableOptionKind;
      const bool valid = option.kind == Kind::Cardinality ?
          value == "INCREMENTAL" || value == "PERIODIC" || value == "OFF" :
          option.kind == Kind::Histogram ? value == "CREATE" || value == "UPDATE" || value == "OFF" :
          option.kind == Kind::Sampling ? value == "ON" || value == "OFF" : true;
      if (!valid)
        c.report(DiagnosticCode::InvalidQueryShape, option.origin, "invalid SingleStore automatic statistics option");
    }
    if (layout.rowstore && layout.sort)
      c.report(DiagnosticCode::InvalidQueryShape, layout.sort->origin, "SingleStore rowstore tables cannot have a SORT KEY");
    if (layout.rowstore && layout.columnGroup)
      c.report(DiagnosticCode::InvalidQueryShape, *layout.columnGroup, "SingleStore column groups require a columnstore table");
    if (layout.reference && layout.shard && !layout.shard->columns.empty())
      c.report(DiagnosticCode::InvalidQueryShape, layout.shard->origin, "SingleStore reference tables cannot have a shard key");
    if ((layout.rowstore || layout.reference) && !ddl.likeTable.empty())
      c.report(DiagnosticCode::InvalidQueryShape, layout.prefix, "SingleStore CREATE TABLE LIKE cannot specify ROWSTORE or REFERENCE");
    Names columns;
    for (const auto &column : ddl.definitions) columns.insert(asciiUpper(column.name));
    const auto bind = [&](const auto &key) {
      Names seen;
      if (!key) return seen;
      for (std::size_t i = 0; i < key->columns.size(); ++i) {
        checkStop(c);
        const auto &name = key->columns[i];
        const auto origin = key->columnOrigins[i];
        if (!seen.insert(asciiUpper(name)).second)
          c.report(DiagnosticCode::DuplicateAlias, origin, "duplicate SingleStore key column: " + name);
        if (!query.source && !columns.count(asciiUpper(name)))
          c.report(DiagnosticCode::UnknownColumn, origin, "unknown SingleStore key column: " + name);
      }
      return seen;
    };
    const auto shard = bind(layout.shard);
    bind(layout.sort);
    if (shard.empty()) continue;
    const auto containsShard = [&](const Names &names, SourceRange origin) {
      if (!std::includes(names.begin(), names.end(), shard.begin(), shard.end()))
        c.report(DiagnosticCode::InvalidQueryShape, origin,
                 "SingleStore primary and unique keys must contain all shard key columns");
    };
    const auto checkConstraint = [&](const auto &constraint) {
      if (constraint.kind != ConstraintKind::PrimaryKey && constraint.kind != ConstraintKind::Unique) return;
      Names names;
      for (const auto &name : constraint.columns) names.insert(asciiUpper(name));
      containsShard(names, constraint.origin);
    };
    for (const auto &constraint : ddl.constraints) checkConstraint(constraint);
    for (const auto &column : ddl.definitions)
      for (const auto &constraint : column.constraints) checkConstraint(constraint);
    for (const auto &index : ddl.tableIndexes) {
      if (!index.unique) continue;
      Names names;
      for (const auto &key : index.keys) {
        const auto &expression = query.expressions.at(key.expression);
        if (expression.kind == ExprKind::Name && expression.name.size() == 1)
          names.insert(asciiUpper(expression.name.front()));
      }
      containsShard(names, index.origin);
    }
  }
}

} // namespace navidog::sql::compiler
