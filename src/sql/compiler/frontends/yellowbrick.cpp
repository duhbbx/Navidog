#include "frontends.hpp"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace navidog::sql::compiler {

bool YellowbrickParser::customAliasBoundary() const {
  return at("DISTRIBUTE") || at("DATA") || (at("NO") && at("DATA", 1)) ||
      ((at("SORT") || at("CLUSTER")) && at("ON", 1)) || (at("PARTITION") && at("BY", 1));
}

bool YellowbrickParser::bareProjectionAliasToken() const {
  return !customAliasBoundary() && !at("ADVANCED") && PostgreSQLParser::bareProjectionAliasToken();
}

bool YellowbrickParser::ctasColumnListAhead() const {
  if (!at("(")) return false;
  for (std::size_t ahead = 1; cursor_ + ahead < tokens_.size(); ahead += 2) {
    if ((ahead & 255u) == 1) checkStop(context_);
    const auto kind = tokens_[cursor_ + ahead].kind;
    if (kind != TokenKind::Word && kind != TokenKind::Identifier) return false;
    if (at(",", ahead + 1)) continue;
    return at(")", ahead + 1) && (at("AS", ahead + 2) || (at("ON", ahead + 2) && at("COMMIT", ahead + 3)));
  }
  return false;
}

void YellowbrickParser::onCommit(DdlSyntax &ddl) {
  if (!eat("ON")) return;
  expect("COMMIT");
  if (!ddl.temporary) fail("Yellowbrick ON COMMIT requires a temporary table");
  if (eat("DROP")) {
    ddl.onCommit = "DROP";
  } else {
    if (eat("DELETE")) ddl.onCommit = "DELETE ROWS";
    else {
      expect("PRESERVE");
      ddl.onCommit = "PRESERVE ROWS";
    }
    expect("ROWS");
  }
}

void YellowbrickParser::tableLayout(BasicYellowbrickLayout<NamePart> &layout) {
  if (eat("DISTRIBUTE")) {
    layout.distributionOrigin.begin = previous().range.begin;
    const bool on = eat("ON");
    if (at("RANDOM") || at("REPLICATE")) {
      const auto &version = context_.options.nativeProductVersion;
      if (on && version && !version->couldMeet(5, 2, 30))
        fail("Yellowbrick DISTRIBUTE ON RANDOM or REPLICATE requires release 5.2.30",
             DiagnosticCode::UnsupportedVersion);
      layout.placement = eat("RANDOM") ? MppPlacement::Random : MppPlacement::Replicated;
      if (layout.placement == MppPlacement::Replicated) expect("REPLICATE");
    } else {
      if (!on) fail("Yellowbrick hash distribution requires DISTRIBUTE ON (column)");
      layout.placement = MppPlacement::Hash;
      expect("(");
      layout.distributionColumn = namePart();
      expect(")");
    }
    layout.distributionOrigin.end = previous().range.end;
  }
  if (at("SORT") || at("CLUSTER")) {
    layout.clustered = at("CLUSTER");
    layout.orderOrigin.begin = take().range.begin;
    expect("ON");
    expect("(");
    do {
      if (layout.orderColumns.size() == (layout.clustered ? 4u : 1u))
        fail("Yellowbrick permits one sort column or up to four clustering columns");
      layout.orderColumns.push_back(namePart());
    } while (eat(","));
    expect(")");
    layout.orderOrigin.end = previous().range.end;
  }
  if (at("DISTRIBUTE") || at("SORT") || at("CLUSTER"))
    fail("Yellowbrick requires one distribution clause followed by SORT ON or CLUSTER ON");
}

bool YellowbrickParser::createDialectDdl(Statement &statement, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  if (ddl.orReplace || ddl.unlogged || ddl.unique || ddl.name.size() > 3)
    fail("invalid Yellowbrick CREATE TABLE modifier or name");
  if (ddl.temporary && ddl.name.size() != 1)
    fail("Yellowbrick temporary table names cannot be schema-qualified");

  auto layout = std::make_shared<BasicYellowbrickLayout<NamePart>>();
  const bool columnNames = ctasColumnListAhead();
  bool definitions = false;
  if (columnNames) {
    columnList(ddl.columns);
  } else if (eat("(")) {
    definitions = true;
    if (!at(")")) do {
      if (constraintStart()) {
        ddl.constraints.push_back(constraintSpec());
      } else {
        if (ddl.definitions.size() >= std::min<std::size_t>(2000, context_.options.limits.columnsPerQuery))
          fail("Yellowbrick CREATE TABLE column limit exceeded", DiagnosticCode::ResourceLimit);
        ddl.definitions.push_back(columnSpec());
      }
    } while (eat(","));
    expect(")");
  }
  onCommit(ddl);
  if (definitions) {
    if (at("AS")) fail("Yellowbrick CTAS takes column names instead of typed definitions");
  } else {
    expect("AS");
    statement.source = storeQuery(select(false, true));
    const bool with = eat("WITH");
    if (eat("NO")) {
      expect("DATA");
      layout->withData = false;
      ddl.withNoData = true;
    } else if (eat("DATA")) {
      layout->withData = true;
    } else if (with && !customAliasBoundary()) {
      fail("expected a Yellowbrick CTAS option after WITH");
    }
  }
  tableLayout(*layout);
  tablePartitions(*layout);
  ddl.yellowbrickLayout = std::move(layout);
  return true;
}

bool YellowbrickParser::specializedTypeArguments(BasicTypeSpec<QualifiedName> &type) {
  if (!at("(") || !at("ANY", 1) || type.name.size() != 1 || type.name.front().quoted) return false;
  const auto name = asciiUpper(context_.ast.identifier(type.name.front().identifier));
  const bool varying = !type.modifiers.empty() && type.modifiers.front() == "VARYING";
  if (name != "VARCHAR" && !((name == "CHAR" || name == "CHARACTER") && varying)) return false;
  expect("(");
  const auto argument = take();
  type.arguments.push_back({argument.kind, argument.value});
  expect(")");
  return true;
}

void YellowbrickParser::customConstraintTail(BasicConstraint<NamePart, QualifiedName> &constraint) {
  if (constraint.kind == ConstraintKind::Check || constraint.deferrable || constraint.initiallyDeferred)
    fail("Yellowbrick supports advisory PRIMARY KEY, FOREIGN KEY and UNIQUE constraints");
  if (constraint.kind == ConstraintKind::PrimaryKey || constraint.kind == ConstraintKind::Unique ||
      constraint.kind == ConstraintKind::ForeignKey)
    constraint.notEnforced = true;
}

void validateYellowbrickLayout(Compilation &c, ModelStatement &query, TableDefinition output) {
  const auto &ddl = *query.ddl;
  const auto &layout = *ddl.yellowbrickLayout;
  if (ddl.name.size() == 3 && !query.context.database.empty() && ddl.name.front() != query.context.database)
    c.report(DiagnosticCode::InvalidQueryShape, query.origin, "Yellowbrick cannot create a table in a different database");

  if (query.source && !ddl.columns.empty()) {
    if (output.arityKnown && ddl.columns.size() != output.columns.size()) {
      c.report(DiagnosticCode::InvalidQueryShape, query.origin, "Yellowbrick CTAS column list does not match the query width");
    } else if (output.arityKnown) {
      for (std::size_t i = 0; i < ddl.columns.size(); ++i) output.columns[i].name = ddl.columns[i];
      output.complete = true;
    }
  }
  std::unordered_map<std::string_view, const ColumnDefinition *> columns;
  for (const auto &column : output.columns) {
    checkStop(c);
    if (!column.name.empty() && !columns.emplace(column.name, &column).second)
      c.report(DiagnosticCode::DuplicateAlias, query.origin, "duplicate Yellowbrick column: " + column.name);
  }
  const auto knownKey = [&](const std::string &name, SourceRange range) -> const SqlType * {
    const auto found = columns.find(name);
    if (found != columns.end()) return found->second->sqlType.get();
    if (output.complete) c.report(DiagnosticCode::UnknownColumn, range, "unknown Yellowbrick layout column: " + name);
    return nullptr;
  };

  if (layout.distributionColumn) {
    const auto *type = knownKey(*layout.distributionColumn, layout.distributionOrigin);
    if (type && type->family == TypeFamily::Floating)
      c.report(DiagnosticCode::InvalidQueryShape, layout.distributionOrigin,
               "Yellowbrick hash distribution cannot use a floating-point column");
  }

  std::unordered_set<std::string_view> seen;
  for (const auto &column : layout.orderColumns) {
    const auto *type = knownKey(column, layout.orderOrigin);
    if (!seen.insert(column).second)
      c.report(DiagnosticCode::DuplicateAlias, layout.orderOrigin, "duplicate Yellowbrick clustering column: " + column);
    if (layout.clustered && type && type->family == TypeFamily::Floating)
      c.report(DiagnosticCode::InvalidQueryShape, layout.orderOrigin,
               "Yellowbrick CLUSTER ON cannot use a floating-point column");
  }
  if (!layout.partitions.empty()) validateYellowbrickPartitions(c, query, output);
  if (query.source) query.derivedTableDefinition = std::make_shared<const TableDefinition>(std::move(output));
}

} // namespace navidog::sql::compiler
