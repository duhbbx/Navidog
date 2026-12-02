#include "parser.hpp"

namespace navidog::sql::compiler {
void Parser::postgresCteTraversal(CommonTableExpression &cte) {
  if (context_.dialect != Dialect::PostgreSQL || context_.options.extension != SqlExtension::None ||
      (!at("SEARCH") && !at("CYCLE"))) return;
  if (!context_.options.postgresAtLeast(14))
    fail("recursive CTE SEARCH and CYCLE require PostgreSQL 14 or later", DiagnosticCode::UnsupportedVersion);
  const auto readKeys = [&]() {
    std::vector<NamePart> keys;
    do {
      if (keys.size() >= context_.options.limits.columnsPerQuery)
        fail("recursive CTE key count limit exceeded", DiagnosticCode::ResourceLimit);
      syntaxNode();
      keys.push_back(namePart());
    } while (eat(","));
    return keys;
  };
  if (eat("SEARCH")) {
    const auto begin = previous().range.begin;
    const auto order = eat("DEPTH") ? CteSearchOrder::DepthFirst : CteSearchOrder::BreadthFirst;
    if (order == CteSearchOrder::BreadthFirst) expect("BREADTH");
    expect("FIRST");
    expect("BY");
    auto keys = readKeys();
    expect("SET");
    const auto sequence = namePart();
    cte.search = BasicCteSearch<NamePart>{order, std::move(keys), sequence, {begin, previous().range.end}};
  }
  if (eat("CYCLE")) {
    const auto begin = previous().range.begin;
    auto keys = readKeys();
    expect("SET");
    const auto mark = namePart();
    ExprId marked = 0, normal = 0;
    if (eat("TO")) {
      const auto constant = [&]() -> ExprId {
        if (typedLiteralAhead() || intervalAhead() || at("NULL") || at("TRUE") || at("FALSE") ||
            current().kind == TokenKind::Number || current().kind == TokenKind::String)
          return primary();
        fail("CYCLE mark values require a PostgreSQL literal constant");
      };
      marked = constant();
      expect("DEFAULT");
      normal = constant();
    }
    expect("USING");
    const auto path = namePart();
    cte.cycle = BasicCteCycle<NamePart>{std::move(keys), mark, path, marked, normal, {begin, previous().range.end}};
  }
}
}
