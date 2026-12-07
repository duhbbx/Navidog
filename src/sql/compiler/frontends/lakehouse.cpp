#include "frontends.hpp"
#include <limits>

namespace quesail::sql::compiler {
namespace {
BasicLakehouseLayout<NamePart> &layoutFor(DdlSyntax &ddl, std::size_t start) {
  if (!ddl.lakehouseLayout) {
    ddl.lakehouseLayout.emplace();
    ddl.lakehouseLayout->origin.begin = start;
  }
  return *ddl.lakehouseLayout;
}
}

Parser::DmlGrammar ImpalaParser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.defaultValues = false;
  return grammar;
}

void ImpalaParser::pagination(SelectStatement &query) {
  limitOffset(query, false, false);
  if (query.limit.offset && query.orderBy.empty())
    fail("Impala OFFSET requires ORDER BY", DiagnosticCode::InvalidQueryShape);
}

bool ImpalaParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table ||
      !(at("PARTITIONED") || at("SORT") || at("STORED") || at("LOCATION") || at("COMMENT")))
    return false;
  auto &layout = layoutFor(ddl, current().range.begin);
  if (eat("PARTITIONED")) {
    if (!layout.partitions.empty()) fail("duplicate Impala PARTITIONED BY");
    expect("BY");
    expect("(");
    const bool typed = !ddl.definitions.empty();
    do {
      if (layout.partitions.size() >= context_.options.limits.columnsPerQuery)
        fail("partition column limit exceeded", DiagnosticCode::ResourceLimit);
      const auto begin = current().range.begin;
      NamePart column;
      if (typed) {
        auto definition = columnSpec();
        column = definition.name;
        ddl.definitions.push_back(std::move(definition));
      } else {
        column = namePart();
      }
      layout.partitions.push_back({column, LakehouseTransform::Identity, {}, {begin, previous().range.end}});
    } while (eat(","));
    expect(")");
  } else if (eat("SORT")) {
    if (!layout.localSort.empty()) fail("duplicate Impala SORT BY");
    expect("BY");
    columnList(layout.localSort);
  } else if (eat("STORED")) {
    if (!layout.fileFormat.empty()) fail("duplicate Impala storage format");
    expect("AS");
    if (!at("PARQUET") && !at("TEXTFILE") && !at("ORC") && !at("AVRO") &&
        !at("SEQUENCEFILE") && !at("RCFILE"))
      fail("Impala storage format is outside this frontend's supported subset", DiagnosticCode::UnsupportedSyntax);
    layout.fileFormat = asciiUpper(take().value);
  } else {
    const bool location = eat("LOCATION");
    if (!location) expect("COMMENT");
    auto &target = location ? layout.location : ddl.tableComment;
    if (target) fail("duplicate Impala table option");
    if (current().kind != TokenKind::String) fail("Impala table option requires a string");
    target = take().value;
  }
  layout.origin.end = previous().range.end;
  return true;
}

Parser::DmlGrammar DremioParser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.defaultValues = false;
  grammar.updateFrom = true;
  return grammar;
}

void DremioParser::pagination(SelectStatement &query) {
  limitOffset(query, false, false);
}

bool DremioParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || (!at("PARTITION") && !at("LOCALSORT"))) return false;
  auto &layout = layoutFor(ddl, current().range.begin);
  if (eat("LOCALSORT")) {
    if (!layout.localSort.empty()) fail("duplicate Dremio LOCALSORT BY");
    expect("BY");
    columnList(layout.localSort);
  } else {
    if (!layout.partitions.empty()) fail("duplicate Dremio PARTITION BY");
    expect("PARTITION");
    expect("BY");
    expect("(");
    do {
      if (layout.partitions.size() >= context_.options.limits.columnsPerQuery)
        fail("partition transform limit exceeded", DiagnosticCode::ResourceLimit);
      const auto begin = current().range.begin;
      using Transform = LakehouseTransform;
      auto transform = Transform::Identity;
      std::optional<std::uint32_t> size;
      if (at("(", 1) && current().kind == TokenKind::Word) {
        if (eat("YEAR")) transform = Transform::Year;
        else if (eat("MONTH")) transform = Transform::Month;
        else if (eat("DAY")) transform = Transform::Day;
        else if (eat("HOUR")) transform = Transform::Hour;
        else if (eat("BUCKET")) transform = Transform::Bucket;
        else if (eat("TRUNCATE")) transform = Transform::Truncate;
        else fail("unknown Dremio partition transform");
        expect("(");
        if (transform == Transform::Bucket || transform == Transform::Truncate) {
          const auto argument = ddlUnsignedInteger();
          if (argument == 0 || argument > std::numeric_limits<std::int32_t>::max())
            fail("Dremio partition transform size must be a positive INT", DiagnosticCode::InvalidQueryShape);
          size = static_cast<std::uint32_t>(argument);
          expect(",");
        }
      }
      const auto column = namePart();
      if (transform != Transform::Identity) expect(")");
      layout.partitions.push_back({column, transform, size, {begin, previous().range.end}});
    } while (eat(","));
    expect(")");
  }
  layout.origin.end = previous().range.end;
  return true;
}

Parser::DmlGrammar DatabendParser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.defaultValues = false;
  return grammar;
}

void DatabendParser::pagination(SelectStatement &query) {
  limitOffset(query, true, false);
}

bool DatabendParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table ||
      !(at("ENGINE") || (at("PARTITION") && at("BY", 1)) || (at("CLUSTER") && at("BY", 1)))) return false;
  if (eat("ENGINE")) {
    if (!ddl.engine.empty()) fail("duplicate Databend ENGINE");
    expect("=");
    if (!at("FUSE") && !at("MEMORY") && !at("NULL"))
      fail("Databend table engine is outside this frontend's supported subset", DiagnosticCode::UnsupportedSyntax);
    ddl.engine = asciiUpper(take().value);
    return true;
  }
  auto &layout = layoutFor(ddl, current().range.begin);
  const bool clustering = eat("CLUSTER");
  if (!clustering) expect("PARTITION");
  auto &keys = clustering ? layout.clustering : layout.partitionExpressions;
  if (!keys.empty()) fail("duplicate Databend table layout clause");
  expect("BY");
  if (clustering) {
    const bool hilbert = eat("HILBERT");
    if (!hilbert) eat("LINEAR");
    layout.clusteringMethod = hilbert ? LakehouseClustering::Hilbert : LakehouseClustering::Linear;
  }
  expect("(");
  do {
    if (keys.size() >= context_.options.limits.columnsPerQuery)
      fail("Databend table layout key limit exceeded", DiagnosticCode::ResourceLimit);
    const auto key = expression();
    requireScalar(key);
    keys.push_back(key);
  } while (eat(","));
  expect(")");
  layout.origin.end = previous().range.end;
  return true;
}

ExprId DatabendParser::postfix(ExprId base) {
  while (eat("::")) base = castType(base, context_.ast.expression(base).range.begin);
  return base;
}

} // namespace quesail::sql::compiler
