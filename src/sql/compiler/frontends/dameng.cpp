#include "frontends.hpp"

namespace navidog::sql::compiler {

Parser::DmlGrammar DamengParser::dmlGrammar() const {
  auto grammar = OracleParser::dmlGrammar();
  grammar.multiValues = true;
  grammar.updateFrom = false;
  return grammar;
}

ExprId DamengParser::limitValue() {
  if (!eat("(")) return Parser::limitValue();
  const auto value = expression();
  requireScalar(value);
  expect(")");
  return value;
}

void DamengParser::selectPrefix(SelectStatement &query) {
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"TOP", "DISTINCT", "UNIQUE"};
  if (!eat("TOP")) return;
  query.limit.syntax = LimitSyntax::Top;
  query.limit.count = limitValue();
  if (eat("PERCENT")) query.limit.unit = RowLimitUnit::Percent;
  if (eat("WITH")) {
    expect("TIES");
    query.limit.withTies = true;
  }
}

void DamengParser::beforeSelectOrder(SelectStatement &query) {
  if (at("LIMIT")) pagination(query);
}

void DamengParser::queryTail(SelectStatement &query) {
  if (at("FOR")) {
    lockingRead(query);
    pagination(query);
  } else {
    Parser::queryTail(query);
  }
}

void DamengParser::pagination(SelectStatement &query) {
  if (query.limit.syntax != LimitSyntax::None && (at("LIMIT") || at("OFFSET") || at("FETCH")))
    fail("DM8 allows only one row-limiting clause per query");
  if (at("LIMIT")) {
    limitOffset(query, true, false);
  } else if (eat("OFFSET")) {
    // DM8 recognizes both OFFSET n LIMIT m and the standard OFFSET n ROWS.
    query.limit.offset = limitValue();
    if (eat("LIMIT")) {
      query.limit.count = limitValue();
      query.limit.syntax = LimitSyntax::LimitOffset;
    } else {
      if (!eat("ROW")) expect("ROWS");
      query.limit.syntax = LimitSyntax::Fetch;
      OracleParser::pagination(query);
    }
  } else if (at("FETCH")) {
    OracleParser::pagination(query);
  }
}

} // namespace navidog::sql::compiler
