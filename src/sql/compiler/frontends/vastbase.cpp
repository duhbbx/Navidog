#include "frontends.hpp"
#include <unordered_set>

namespace quesail::sql::compiler {

bool VastbaseParser::customTableElement(DdlSyntax &ddl) {
  if (!at("PARTIAL") || !at("CLUSTER", 1)) return false;
  auto &layout = ddl.vastbaseLayout ? *ddl.vastbaseLayout : ddl.vastbaseLayout.emplace();
  if (!layout.clusterKey.empty()) fail("duplicate Vastbase PARTIAL CLUSTER KEY");
  layout.clusterOrigin.begin = take().range.begin;
  expect("CLUSTER");
  expect("KEY");
  expect("(");
  do {
    if (layout.clusterKey.size() >= context_.options.limits.columnsPerQuery)
      fail("Vastbase cluster key exceeds the column count limit", DiagnosticCode::ResourceLimit);
    const auto key = namePart();
    layout.clusterKey.push_back(key);
    layout.clusterKeyOrigins.push_back(key.range);
  } while (eat(","));
  expect(")");
  layout.clusterOrigin.end = previous().range.end;
  return true;
}

bool VastbaseParser::customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &column) {
  using Compression = VastbaseColumnCompression;
  const auto set = [&](Compression mode) {
    if (column.vastbaseCompression) fail("duplicate Vastbase column compression");
    column.vastbaseCompression = mode;
    return true;
  };
  if (eat("DELTA")) return set(Compression::Delta);
  if (eat("PREFIX")) return set(Compression::Prefix);
  if (eat("DICTIONARY")) return set(Compression::Dictionary);
  if (eat("NUMSTR")) return set(Compression::Numstr);
  if (eat("NOCOMPRESS")) return set(Compression::None);
  return false;
}

bool VastbaseParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  const bool parameters = at("WITH") && at("(", 1);
  if (!parameters && !at("COMPRESS") && !at("NOCOMPRESS")) return false;
  auto &layout = ddl.vastbaseLayout ? *ddl.vastbaseLayout : ddl.vastbaseLayout.emplace();
  if (!parameters) {
    if (layout.compressed) fail("duplicate Vastbase table compression option");
    layout.compressed = eat("COMPRESS");
    if (!*layout.compressed) expect("NOCOMPRESS");
    return true;
  }
  if (!layout.parameters.empty()) fail("duplicate Vastbase WITH storage options");
  expect("WITH");
  expect("(");
  do {
    if (layout.parameters.size() >= context_.options.limits.columnsPerQuery)
      fail("Vastbase storage parameters exceed the list limit", DiagnosticCode::ResourceLimit);
    const auto name = namePart(true);
    const auto option = asciiUpper(context_.ast.identifier(name.identifier));
    expect("=");
    const auto kind = current().kind;
    if (kind != TokenKind::Word && kind != TokenKind::Identifier && kind != TokenKind::String && kind != TokenKind::Number)
      fail("expected a Vastbase storage parameter value");
    const auto value = take();
    layout.parameters.push_back({option, value.kind, value.value, {name.range.begin, value.range.end}});
    if (option == "ORIENTATION") {
      const auto orientation = asciiUpper(value.value);
      if (orientation == "ROW") layout.orientation = TableStorageOrientation::Row;
      else if (orientation == "COLUMN") layout.orientation = TableStorageOrientation::Column;
    }
  } while (eat(","));
  expect(")");
  return true;
}

void validateVastbaseLayouts(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (!query.ddl || !query.ddl->vastbaseLayout) continue;
    const auto &ddl = *query.ddl;
    const auto &layout = *ddl.vastbaseLayout;
    const bool columnStore = layout.orientation == TableStorageOrientation::Column;
    std::unordered_set<std::string_view> options;
    for (const auto &option : layout.parameters) {
      checkStop(c);
      if (!options.insert(option.name).second)
        c.report(DiagnosticCode::InvalidQueryShape, option.origin, "duplicate Vastbase storage parameter: " + option.name);
      if (option.name == "ORIENTATION") {
        const auto value = asciiUpper(option.value);
        if (value != "ROW" && value != "COLUMN")
          c.report(DiagnosticCode::InvalidQueryShape, option.origin, "Vastbase ORIENTATION must be ROW or COLUMN");
      }
    }
    if (!layout.clusterKey.empty() && !columnStore)
      c.report(DiagnosticCode::InvalidQueryShape, layout.clusterOrigin,
               "Vastbase PARTIAL CLUSTER KEY requires ORIENTATION = COLUMN");
    if (columnStore) {
      for (const auto &constraint : ddl.constraints) {
        checkStop(c);
        c.report(DiagnosticCode::InvalidQueryShape, constraint.origin,
                 "Vastbase column stores support PARTIAL CLUSTER KEY as the table-level constraint");
      }
    }
    std::unordered_set<std::string_view> columns, keys;
    for (const auto &column : ddl.definitions) columns.insert(column.name);
    for (std::size_t i = 0; i < layout.clusterKey.size(); ++i) {
      checkStop(c);
      const auto &column = layout.clusterKey[i];
      const auto source = layout.clusterKeyOrigins[i];
      if (!columns.count(column)) c.report(DiagnosticCode::UnknownColumn, source, "unknown Vastbase cluster key column: " + column);
      if (!keys.insert(column).second) c.report(DiagnosticCode::InvalidQueryShape, source, "duplicate Vastbase cluster key column: " + column);
    }
  }
}
} // namespace quesail::sql::compiler
