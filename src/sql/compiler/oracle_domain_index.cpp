#include "parser.hpp"
#include <charconv>

namespace navidog::sql::compiler {
void Parser::oracleDomainIndex(DdlSyntax &ddl) {
  using Index = BasicOracleDomainIndex<NamePart, QualifiedName>;
  auto index = std::make_shared<Index>();
  index->origin.begin = current().range.begin;
  const auto choices = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  const auto typeSite = [&] {
    if (completionNameAhead()) nameCompletionProbe_->oracleDomainIndexType = true;
  };
  const auto parameters = [&] {
    expect("(");
    if (current().kind != TokenKind::String) fail("Oracle domain index PARAMETERS requires a string literal");
    auto value = take().value;
    expect(")");
    return value;
  };
  const auto column = [&] {
    if (completionNameAhead()) {
      auto &site = *nameCompletionProbe_;
      site.kind = NameCompletionKind::TableColumn;
      for (const auto &part : ddl.indexedTable)
        site.columnTable.push_back(canonicalIdentifier(context_.dialect,
            context_.ast.identifier(part.identifier), part.quoted));
      site.columnAlias = site.columnTable.back();
    }
    const auto part = namePart();
    return node({ExprKind::Name, part.range, {}, {part}, {}});
  };
  expect("INDEXTYPE");
  choices({"IS"});
  expect("IS");
  typeSite();
  index->type.push_back(namePart());
  if (eat(".")) {
    typeSite();
    index->type.push_back(namePart());
  }
  choices({"ONLINE", "FILTER BY", "ORDER BY", "LOCAL", "PARALLEL", "NOPARALLEL", "PARAMETERS", "UNUSABLE"});
  index->online = eat("ONLINE");
  if (eat("FILTER")) {
    expect("BY");
    do {
      if (index->filterColumns.size() >= context_.options.limits.columnsPerQuery)
        fail("Oracle domain filter column limit exceeded", DiagnosticCode::ResourceLimit);
      index->filterColumns.push_back(column());
    } while (eat(","));
  }
  if (eat("ORDER")) {
    expect("BY");
    do {
      if (index->orderColumns.size() >= context_.options.limits.columnsPerQuery)
        fail("Oracle domain order column limit exceeded", DiagnosticCode::ResourceLimit);
      const auto field = column();
      const bool descending = eat("DESC");
      if (!descending) eat("ASC");
      index->orderColumns.push_back({field, descending});
    } while (eat(","));
  }
  if (eat("LOCAL")) {
    index->local = true;
    if (eat("(")) {
      do {
        syntaxNode();
        Index::Partition part;
        part.origin.begin = current().range.begin;
        expect("PARTITION");
        part.name = namePart();
        if (eat("PARAMETERS")) part.parameters = parameters();
        part.origin.end = previous().range.end;
        index->partitions.push_back(std::move(part));
      } while (eat(","));
      expect(")");
    }
  }
  if (eat("NOPARALLEL")) index->parallelism = OracleIndexParallelism::Serial;
  else if (eat("PARALLEL")) {
    index->parallelism = OracleIndexParallelism::DefaultDegree;
    if (current().kind == TokenKind::Number) {
      const auto &value = current().value;
      const auto end = value.data() + value.size();
      const auto parsed = std::from_chars(value.data(), end, index->degree);
      if (parsed.ec != std::errc{} || parsed.ptr != end || index->degree == 0)
        fail("Oracle domain index PARALLEL requires a positive integer degree");
      take();
      index->parallelism = OracleIndexParallelism::ExplicitDegree;
    }
  }
  if (eat("PARAMETERS")) index->parameters = parameters();
  index->unusable = eat("UNUSABLE");
  index->origin.end = previous().range.end;
  ddl.oracleDomainIndex = std::move(index);
}
} // namespace navidog::sql::compiler
