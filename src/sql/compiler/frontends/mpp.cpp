#include "frontends.hpp"

namespace navidog::sql::compiler {
namespace {
BasicMppTableLayout<NamePart> &mppLayout(DdlSyntax &ddl, std::size_t start) {
  if (!ddl.mppLayout) {
    ddl.mppLayout.emplace();
    ddl.mppLayout->origin.begin = start;
  }
  return *ddl.mppLayout;
}
}

bool InformixParser::nameToken() const {
  if (at("FIRST") || at("SKIP") || at("LIMIT")) {
    if (cursor_ + 1 >= tokens_.size()) return true;
    const auto following = tokens_[cursor_ + 1].kind;
    return following != TokenKind::Number && following != TokenKind::Parameter;
  }
  return Parser::nameToken();
}

void InformixParser::selectBeforeQuantifier(SelectStatement &query) {
  const auto bound = [&](std::size_t offset) {
    if (cursor_ + offset >= tokens_.size()) return false;
    const auto kind = tokens_[cursor_ + offset].kind;
    return kind == TokenKind::Number || kind == TokenKind::Parameter;
  };
  if (at("SKIP") && bound(1)) {
    take();
    query.limit.offset = limitValue();
    query.limit.syntax = LimitSyntax::InformixProjection;
  }
  if ((at("FIRST") || at("LIMIT")) && bound(1)) {
    take();
    query.limit.count = limitValue();
    query.limit.syntax = LimitSyntax::InformixProjection;
  }
}

void InformixParser::pagination(SelectStatement &query) {
  if (!eat("LIMIT")) return;
  if (query.limit.count)
    fail("Informix SELECT already has a row limit", DiagnosticCode::InvalidQueryShape);
  query.limit.count = limitValue();
  if (query.limit.syntax == LimitSyntax::None) query.limit.syntax = LimitSyntax::LimitOffset;
}

bool InformixParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || !at("WITH") || !at("NO", 1) || !at("LOG", 2)) return false;
  if (!ddl.temporary)
    fail("Informix WITH NO LOG requires a temporary table", DiagnosticCode::InvalidQueryShape);
  if (ddl.informixNoLog) fail("duplicate Informix WITH NO LOG");
  const auto begin = take().range.begin;
  expect("NO");
  expect("LOG");
  ddl.informixNoLog = SourceRange{begin, previous().range.end};
  return true;
}

void VerticaParser::pagination(SelectStatement &query) {
  const auto begin = current().range.begin;
  limitOffset(query, false, true);
  if (!eat("OVER")) return;
  if (!query.limit.count || query.limit.offset)
    fail("Vertica LIMIT OVER requires a row count and no OFFSET", DiagnosticCode::InvalidQueryShape);
  GroupedRowLimit grouped;
  grouped.count = query.limit.count;
  expect("(");
  expect("PARTITION");
  expect("BY");
  do {
    if (grouped.keys.size() >= context_.options.limits.columnsPerQuery)
      fail("window partition key limit exceeded", DiagnosticCode::ResourceLimit);
    const auto key = expression();
    requireScalar(key);
    grouped.keys.push_back(key);
  } while (eat(","));
  expect("ORDER");
  expect("BY");
  do {
    if (grouped.order.size() >= context_.options.limits.columnsPerQuery)
      fail("window partition order limit exceeded", DiagnosticCode::ResourceLimit);
    grouped.order.push_back(orderItem());
  } while (eat(","));
  expect(")");
  if (at("OFFSET"))
    fail("Vertica LIMIT OVER does not accept OFFSET", DiagnosticCode::InvalidQueryShape);
  grouped.origin = {begin, previous().range.end};
  query.limitBy = std::move(grouped);
  query.limit = {};
}

bool VerticaParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || !(at("ORDER") || at("SEGMENTED") || at("UNSEGMENTED"))) return false;
  auto &layout = mppLayout(ddl, current().range.begin);
  if (eat("ORDER")) {
    if (!layout.sortColumns.empty()) fail("duplicate Vertica table ORDER BY");
    expect("BY");
    do {
      if (layout.sortColumns.size() >= context_.options.limits.columnsPerQuery)
        fail("table sorting key limit exceeded", DiagnosticCode::ResourceLimit);
      layout.sortColumns.push_back(namePart());
    } while (eat(","));
  } else {
    if (layout.segmentation || layout.replicated) fail("duplicate Vertica segmentation option");
    if (eat("UNSEGMENTED")) {
      layout.replicated = true;
    } else {
      expect("SEGMENTED");
      expect("BY");
      layout.segmentation = expression();
      requireScalar(layout.segmentation);
    }
    expect("ALL");
    expect("NODES");
  }
  layout.origin.end = previous().range.end;
  return true;
}

ExprId VerticaParser::postfix(ExprId value) {
  while (eat("::")) value = castType(value, context_.ast.expression(value).range.begin);
  return Parser::postfix(value);
}

void TeradataParser::selectPrefix(SelectStatement &query) {
  if (!eat("TOP")) return;
  query.limit.count = limitValue();
  if (eat("WITH")) {
    expect("TIES");
    query.limit.withTies = true;
  }
  query.limit.syntax = LimitSyntax::Top;
}

void TeradataParser::tableStorePrefix(DdlSyntax &ddl) {
  if (!at("TABLE", 1)) return;
  if (eat("SET")) ddl.teradataMultiset = false;
  else if (eat("MULTISET")) ddl.teradataMultiset = true;
}

bool TeradataParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table ||
      !((at("PRIMARY") && at("INDEX", 1)) ||
        ((at("NO") || at("UNIQUE")) && at("PRIMARY", 1) && at("INDEX", 2)))) return false;
  auto &layout = mppLayout(ddl, current().range.begin);
  if (layout.primaryIndex) fail("duplicate Teradata primary index clause");
  const bool none = eat("NO");
  const bool unique = !none && eat("UNIQUE");
  expect("PRIMARY");
  expect("INDEX");
  layout.primaryIndex = none ? TeradataPrimaryIndex::None
      : unique ? TeradataPrimaryIndex::Unique : TeradataPrimaryIndex::NonUnique;
  if (!none) {
    if (!at("(")) layout.primaryIndexName = namePart();
    columnList(layout.distributionColumns);
  }
  layout.origin.end = previous().range.end;
  return true;
}

void ExasolParser::pagination(SelectStatement &query) {
  limitOffset(query, true, false);
}

bool ExasolParser::customTableElement(DdlSyntax &ddl) {
  if (!(at("DISTRIBUTE") || at("PARTITION")) || !at("BY", 1)) return false;
  auto &layout = mppLayout(ddl, current().range.begin);
  const bool distribute = eat("DISTRIBUTE");
  if (!distribute) expect("PARTITION");
  expect("BY");
  auto &columns = distribute ? layout.distributionColumns : layout.partitionColumns;
  if (!columns.empty()) fail("duplicate Exasol table placement clause");
  do {
    if (columns.size() >= context_.options.limits.columnsPerQuery)
      fail("table placement key limit exceeded", DiagnosticCode::ResourceLimit);
    columns.push_back(namePart());
    if (!at(",") || (at("DISTRIBUTE", 1) || at("PARTITION", 1))) break;
    take();
  } while (true);
  layout.origin.end = previous().range.end;
  return true;
}

} // namespace navidog::sql::compiler
