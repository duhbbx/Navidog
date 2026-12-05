#include "frontends.hpp"
#include <algorithm>
#include <charconv>
#include <cctype>
#include <set>

namespace navidog::sql::compiler {
namespace {
std::string_view trim(std::string_view value) {
  while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front()))) value.remove_prefix(1);
  while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) value.remove_suffix(1);
  return value;
}

std::vector<std::string> splitRowKey(std::string_view value) {
  std::vector<std::string> keys;
  for (;;) {
    const auto comma = value.find(',');
    auto column = trim(value.substr(0, comma));
    if (column.size() >= 2 && column.front() == '`' && column.back() == '`') {
      column.remove_prefix(1);
      column.remove_suffix(1);
    }
    keys.emplace_back(column);
    if (comma == std::string_view::npos) return keys;
    value.remove_prefix(comma + 1);
  }
}

bool transactionalOrc(std::string_view format) {
  return format == "ORC_TRANSACTION" || format == "TORC";
}
} // namespace

void TranswarpParser::tableStorePrefix(DdlSyntax &ddl) {
  if (!at("EXTERNAL") || !at("TABLE", 1)) return;
  const auto token = take();
  auto &layout = ddl.transwarpLayout.emplace();
  layout.external = true;
  layout.origin = token.range;
}

bool TranswarpParser::alterDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || !(at("ADD") || at("DROP")) || !at("SECONDARY", 1) || !at("INDEX", 2))
    return false;
  auto &index = ddl.transwarpSecondaryIndex.emplace();
  index.origin.begin = current().range.begin;
  index.add = eat("ADD");
  if (!index.add) expect("DROP");
  expect("SECONDARY");
  expect("INDEX");
  expect("(");
  index.column = namePart();
  expect(")");
  index.origin.end = previous().range.end;
  return true;
}

bool TranswarpParser::customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &column) {
  if (!eat("COMMENT")) return false;
  if (current().kind != TokenKind::String) fail("Transwarp column comment requires a string literal");
  column.comment = take().value;
  return true;
}

bool TranswarpParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table ||
      !(at("STORED") || at("CLUSTERED") || at("PARTITIONED") || at("TBLPROPERTIES") || at("LOCATION") || at("COMMENT")))
    return false;
  const auto begin = current().range.begin;
  if (!ddl.transwarpLayout) {
    ddl.transwarpLayout.emplace();
    ddl.transwarpLayout->origin.begin = begin;
  }
  auto &layout = *ddl.transwarpLayout;
  if (eat("STORED")) {
    if (layout.format) fail("duplicate Transwarp table format");
    expect("AS");
    if (current().kind != TokenKind::Word) fail("expected a Transwarp storage format");
    auto format = asciiUpper(take().value);
    if (format != "HOLODESK" && format != "TEXTFILE" && format != "ORC" && format != "PARQUET" &&
        format != "SEQUENCEFILE" && format != "RCFILE" && format != "CSVFILE" && format != "JSON" &&
        !transactionalOrc(format))
      fail("unsupported Transwarp storage format: " + format, DiagnosticCode::UnsupportedSyntax);
    layout.format = std::move(format);
  } else if (eat("CLUSTERED")) {
    if (!layout.bucketColumns.empty()) fail("duplicate Transwarp CLUSTERED BY clause");
    expect("BY");
    expect("(");
    do {
      if (layout.bucketColumns.size() >= context_.options.limits.columnsPerQuery)
        fail("Transwarp bucket key exceeds the column limit", DiagnosticCode::ResourceLimit);
      layout.bucketColumns.push_back(namePart());
      layout.bucketColumnOrigins.push_back(layout.bucketColumns.back().range);
    } while (eat(","));
    expect(")");
    if (eat("SORTED")) {
      expect("BY");
      expect("(");
      do {
        if (layout.order.size() >= context_.options.limits.columnsPerQuery)
          fail("Transwarp sorted key count exceeds the limit", DiagnosticCode::ResourceLimit);
        auto &order = layout.order.emplace_back();
        order.column = namePart();
        order.origin.begin = order.column.range.begin;
        order.descending = eat("DESC");
        if (!order.descending) eat("ASC");
        order.origin.end = previous().range.end;
      } while (eat(","));
      expect(")");
    }
    if (eat("INTO")) {
      layout.bucketCount = ddlUnsignedInteger();
      expect("BUCKETS");
    }
  } else if (eat("PARTITIONED")) {
    if (!layout.partitionColumns.empty()) fail("duplicate Transwarp PARTITIONED BY clause");
    expect("BY");
    expect("(");
    do {
      if (layout.partitionColumns.size() >= context_.options.limits.columnsPerQuery)
        fail("Transwarp partition column count exceeds the limit", DiagnosticCode::ResourceLimit);
      layout.partitionColumns.push_back(columnSpec());
    } while (eat(","));
    expect(")");
  } else if (eat("TBLPROPERTIES")) {
    if (!layout.properties.empty()) fail("duplicate Transwarp TBLPROPERTIES clause");
    expect("(");
    do {
      if (layout.properties.size() >= context_.options.limits.columnsPerQuery)
        fail("Transwarp table property count exceeds the limit", DiagnosticCode::ResourceLimit);
      if (current().kind != TokenKind::String) fail("Transwarp table property names must be quoted");
      const auto key = take();
      expect("=");
      if (current().kind != TokenKind::String) fail("Transwarp table property values must be quoted");
      auto value = take();
      if (key.value == "holodesk.rowkey") {
        const auto count = std::count(value.value.begin(), value.value.end(), ',');
        if (static_cast<std::size_t>(count) >= context_.options.limits.columnsPerQuery)
          fail("Transwarp rowkey exceeds the column limit", DiagnosticCode::ResourceLimit);
        layout.rowKey = splitRowKey(value.value);
      }
      layout.properties.push_back({key.value, std::move(value.value), {key.range.begin, value.range.end}});
    } while (eat(","));
    expect(")");
  } else if (eat("LOCATION")) {
    if (layout.location) fail("duplicate Transwarp external table location");
    if (current().kind != TokenKind::String) fail("Transwarp LOCATION requires a string literal");
    layout.location = take().value;
  } else {
    expect("COMMENT");
    if (ddl.tableComment) fail("duplicate Transwarp table comment");
    if (current().kind != TokenKind::String) fail("Transwarp table comment requires a string literal");
    ddl.tableComment = take().value;
  }
  layout.origin.end = previous().range.end;
  return true;
}

void validateTranswarpLayouts(Compilation &c) {
  const bool argo = c.options.extension == SqlExtension::ArgoDb;
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (!query.ddl || !query.ddl->transwarpLayout) continue;
    const auto &ddl = *query.ddl;
    const auto &layout = *ddl.transwarpLayout;
    using Column = BasicColumnSpec<std::string, std::vector<std::string>>;
    std::map<std::string, const Column *> columns;
    for (const auto &column : ddl.definitions) columns.emplace(asciiUpper(column.name), &column);
    for (const auto &column : layout.partitionColumns)
      if (!columns.emplace(asciiUpper(column.name), &column).second)
        c.report(DiagnosticCode::DuplicateAlias, column.origin, "duplicate Transwarp partition column: " + column.name);
    const auto checkKey = [&](const std::string &name, SourceRange origin, std::set<std::string> &seen) -> const Column * {
      const auto key = asciiUpper(name);
      if (key.empty() || !seen.insert(key).second)
        c.report(DiagnosticCode::InvalidQueryShape, origin, "empty or duplicate Transwarp storage key");
      if (const auto found = columns.find(key); found != columns.end()) return found->second;
      if (!key.empty() && !ddl.definitions.empty())
        c.report(DiagnosticCode::UnknownColumn, origin, "unknown Transwarp storage column: " + name);
      return nullptr;
    };
    std::set<std::string> seen;
    for (std::size_t i = 0; i < layout.bucketColumns.size(); ++i)
      checkKey(layout.bucketColumns[i], layout.bucketColumnOrigins[i], seen);
    seen.clear();
    for (const auto &order : layout.order) checkKey(order.column, order.origin, seen);
    if (layout.bucketCount == 0)
      c.report(DiagnosticCode::InvalidQueryShape, layout.origin, "Transwarp bucket count must be positive");
    if (layout.format && transactionalOrc(*layout.format) && layout.bucketColumns.empty())
      c.report(DiagnosticCode::InvalidQueryShape, layout.origin, "Transwarp transactional ORC tables require bucketing");
    const bool rowFormat = std::any_of(layout.properties.begin(), layout.properties.end(), [](const auto &entry) {
      return entry.name == "holodesk.storage.format" && entry.value == "row";
    });

    std::set<std::string_view> properties;
    for (const auto &property : layout.properties) {
      checkStop(c);
      if (!properties.insert(property.name).second)
        c.report(DiagnosticCode::InvalidQueryShape, property.origin, "duplicate Transwarp table property: " + property.name);
      if (property.name == "argodb.ttl" && argo) {
        std::uint64_t seconds = 0;
        const auto &text = property.value;
        const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), seconds);
        if (error != std::errc{} || end != text.data() + text.size())
          c.report(DiagnosticCode::InvalidQueryShape, property.origin, "ArgoDB TTL requires a nonnegative number of seconds");
      }
      if (property.name != "holodesk.rowkey") continue;
      if (!argo && rowFormat && layout.bucketColumns.size() == 1 && !layout.rowKey.empty() &&
          asciiUpper(layout.rowKey.front()) != asciiUpper(layout.bucketColumns.front()))
        c.report(DiagnosticCode::InvalidQueryShape, property.origin,
                 "Inceptor row-store rowkey must begin with the bucket key");
      if (layout.format && *layout.format != "HOLODESK")
        c.report(DiagnosticCode::InvalidQueryShape, property.origin, "holodesk.rowkey requires the HOLODESK format");
      seen.clear();
      for (const auto &name : layout.rowKey) {
        checkStop(c);
        const auto *column = checkKey(name, property.origin, seen);
        if (!argo && rowFormat && column && !column->type.name.empty()) {
          constexpr std::string_view forbidden[]{"BLOB", "CLOB", "NUMBER", "DECIMAL", "FLOAT",
                                                 "DOUBLE", "DOUBLE PRECISION", "VARCHAR", "VARCHAR2"};
          const auto type = asciiUpper(column->type.name.back());
          if (std::find(std::begin(forbidden), std::end(forbidden), type) != std::end(forbidden))
            c.report(DiagnosticCode::InvalidQueryShape, property.origin,
                     "Inceptor rowkey type is not supported for column: " + name);
        }
      }
    }
  }
}
} // namespace navidog::sql::compiler
