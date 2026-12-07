#include "frontends.hpp"

#include <array>
#include <charconv>

namespace quesail::sql::compiler {
bool YashanParser::tableLayout(DdlSyntax &ddl, bool altering) {
  if (ddl.object != ObjectKind::Table) return false;
  const bool creation = !altering && (at("ORGANIZATION") || (at("ORDER") && at("BY", 1)));
  const bool maintenance = (at("ENABLE") || at("DISABLE")) &&
      (at("TRANSFORM", 1) || at("COMPACT", 1) || at("BUILD", 1) || at("MCOL", 1));
  if (!creation && !maintenance) return false;
  if (!ddl.yashanTable) ddl.yashanTable.emplace();
  auto &layout = *ddl.yashanTable;
  if (eat("ORGANIZATION")) {
    if (layout.organization) fail("duplicate YashanDB table organization");
    if (eat("HEAP")) layout.organization = YashanTableOrganization::Heap;
    else if (eat("TAC")) layout.organization = YashanTableOrganization::Tac;
    else if (eat("LSC")) layout.organization = YashanTableOrganization::Lsc;
    else fail("expected a YashanDB table organization");
    layout.organizationOrigin = previous().range;
    return true;
  }
  if (eat("ORDER")) {
    if (!layout.sortColumns.empty()) fail("duplicate YashanDB table sort definition");
    const auto begin = previous().range.begin;
    expect("BY");
    columnList(layout.sortColumns);
    for (const auto &key : layout.sortColumns) layout.sortColumnOrigins.push_back(key.range);
    while (at("ASC") || at("DESC") || at("NULLS")) {
      if (eat("NULLS")) {
        if (layout.sortNullsFirst) fail("duplicate NULLS option in YashanDB table sort");
        if (eat("FIRST")) layout.sortNullsFirst = true;
        else {
          expect("LAST");
          layout.sortNullsFirst = false;
        }
      } else {
        if (layout.sortDescending) fail("duplicate direction in YashanDB table sort");
        layout.sortDescending = eat("DESC");
        if (!*layout.sortDescending) expect("ASC");
      }
    }
    layout.sortScol = eat("SCOL");
    layout.sortOrigin = {begin, previous().range.end};
    return true;
  }
  const auto clause = take();
  const bool enable = asciiUpper(clause.value) == "ENABLE";
  std::array<bool, 4> seen{};
  const auto add = [&](YashanMaintenance kind, SourceRange origin) {
    const auto index = static_cast<std::size_t>(kind);
    if (seen[index]) fail("duplicate action in YashanDB maintenance clause");
    seen[index] = true;
    syntaxNode();
    layout.maintenance.push_back({kind, enable, origin});
  };
  if (eat("MCOL")) {
    add(YashanMaintenance::Mcol, previous().range);
    return true;
  }
  while (at("TRANSFORM") || at("COMPACT") || at("BUILD")) {
    const auto begin = current().range.begin;
    if (eat("TRANSFORM")) add(YashanMaintenance::Transform, previous().range);
    else if (eat("COMPACT")) add(YashanMaintenance::Compact, previous().range);
    else {
      expect("BUILD");
      expect("AC");
      add(YashanMaintenance::BuildAc, {begin, previous().range.end});
    }
  }
  return true;
}

bool YashanParser::customTableOption(DdlSyntax &ddl) {
  return tableLayout(ddl, false);
}

bool YashanParser::alterDialectDdl(Statement &, DdlSyntax &ddl) {
  return tableLayout(ddl, true);
}

void KwDbParser::tableStorePrefix(DdlSyntax &ddl) {
  if (at("TS") && at("DATABASE", 1)) ddl.kwDbTimeSeriesDatabase.emplace().origin = take().range;
}

bool KwDbParser::createDialectNamespace(DdlSyntax &ddl) {
  if (!ddl.kwDbTimeSeriesDatabase) return false;
  if (ddl.orReplace || ddl.unique || ddl.temporary || ddl.unlogged)
    fail("invalid KWDB time-series database modifier");
  ddl.name.push_back(namePart());
  auto &database = *ddl.kwDbTimeSeriesDatabase;
  if (eat("RETENTIONS")) database.retention = retention();
  if (eat("PARTITION")) {
    expect("INTERVAL");
    database.partitionInterval = retention();
    if (!database.partitionInterval->amount)
      fail("KWDB time partition interval must be positive", DiagnosticCode::InvalidQueryShape);
  }
  if (eat("COMMENT")) {
    eat("=");
    if (current().kind != TokenKind::String) fail("KWDB database comment requires a string");
    ddl.tableComment = take().value;
  }
  database.origin.end = previous().range.end;
  return true;
}

KwDbRetention KwDbParser::retention() {
  const auto token = current();
  if (token.kind != TokenKind::Duration && token.kind != TokenKind::Number)
    fail("KWDB RETENTIONS requires an integer and a unit");
  const auto suffix = token.value.find_first_not_of("0123456789");
  const auto digits = token.value.substr(0, suffix);
  std::uint64_t amount = 0;
  const auto end = digits.data() + digits.size();
  const auto parsed = std::from_chars(digits.data(), end, amount);
  if (parsed.ec != std::errc{} || parsed.ptr != end)
    fail("invalid KWDB retention amount", DiagnosticCode::InvalidQueryShape);
  take();
  std::string unit;
  if (suffix != std::string_view::npos) unit = asciiUpper(std::string_view(token.value).substr(suffix));
  else {
    if (current().kind != TokenKind::Word) fail("expected a KWDB retention unit");
    unit = asciiUpper(current().value);
    take();
  }
  using Unit = KwDbRetentionUnit;
  const auto parsedUnit = [&] {
    if (unit == "S" || unit == "SECOND") return Unit::Second;
    if (unit == "M" || unit == "MINUTE") return Unit::Minute;
    if (unit == "H" || unit == "HOUR") return Unit::Hour;
    if (unit == "D" || unit == "DAY") return Unit::Day;
    if (unit == "W" || unit == "WEEK") return Unit::Week;
    if (unit == "MON" || unit == "MONTH") return Unit::Month;
    if (unit == "Y" || unit == "YEAR") return Unit::Year;
    fail("unknown KWDB retention unit", DiagnosticCode::InvalidQueryShape);
  }();
  return {amount, parsedUnit, {token.range.begin, previous().range.end}};
}

bool KwDbParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table ||
      !(at("TAGS") || at("ATTRIBUTES") || (at("PRIMARY") && (at("TAGS", 1) || at("ATTRIBUTES", 1))))) return false;
  if (ddl.kwDbTimeSeriesTable) fail("duplicate or misplaced KWDB tag clause");
  const auto begin = current().range.begin;
  auto &table = ddl.kwDbTimeSeriesTable.emplace();
  if (!eat("TAGS")) expect("ATTRIBUTES");
  expect("(");
  do {
    if (table.tags.size() >= context_.options.limits.columnsPerQuery)
      fail("KWDB tag declaration exceeds the column limit", DiagnosticCode::ResourceLimit);
    table.tags.push_back(columnSpec());
  } while (eat(","));
  expect(")");
  expect("PRIMARY");
  if (!eat("TAGS")) expect("ATTRIBUTES");
  columnList(table.primaryTags);
  for (const auto &tag : table.primaryTags) table.primaryTagOrigins.push_back(tag.range);
  if (eat("RETENTIONS")) table.retention = retention();
  if (eat("COMMENT")) {
    eat("=");
    if (current().kind != TokenKind::String) fail("KWDB table comment requires a string");
    ddl.tableComment = take().value;
  }
  if (eat("WITH")) {
    expect("HASH");
    expect("(");
    const auto size = ddlUnsignedInteger();
    if (!size || size > 50000) fail("KWDB hash size must be from 1 to 50000", DiagnosticCode::InvalidQueryShape);
    table.hashSize = size;
    expect(")");
  }
  table.origin = {begin, previous().range.end};
  return true;
}
} // namespace quesail::sql::compiler
