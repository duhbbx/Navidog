#include "frontends.hpp"

namespace navidog::sql::compiler {

Parser::DmlGrammar FirebirdParser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.returning = true;
  grammar.multiValues = false;
  grammar.leadingWith = false;
  grammar.qualifiedAssignment = true;
  return grammar;
}

bool FirebirdParser::nameToken() const {
  return at("FIRST") || at("SKIP") || Parser::nameToken();
}

ExprId FirebirdParser::firstSkipValue() {
  if (!eat("(")) return limitValue();
  const auto value = expression();
  requireScalar(value);
  expect(")");
  return value;
}

bool FirebirdParser::firstSkipBoundAhead() const {
  const auto kind = tokens_.at(cursor_ + 1).kind;
  return at("(", 1) || kind == TokenKind::Number || kind == TokenKind::Parameter;
}

void FirebirdParser::selectBeforeQuantifier(SelectStatement &query) {
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"FIRST", "SKIP", "DISTINCT"};
  if (at("FIRST") && firstSkipBoundAhead()) {
    take();
    query.limit.count = firstSkipValue();
  }
  if (completionNameAhead() && query.limit.count) nameCompletionProbe_->keywords = {"SKIP", "DISTINCT"};
  if (at("SKIP") && firstSkipBoundAhead()) {
    take();
    query.limit.offset = firstSkipValue();
  }
  if (query.limit.count || query.limit.offset) query.limit.syntax = LimitSyntax::FirebirdFirstSkip;
}

void FirebirdParser::selectPrefix(SelectStatement &query) {
  // FIRST and SKIP can also be ordinary column names. Parentheses may
  // introduce a call when the row-limit position has already passed.
  if ((at("FIRST") || at("SKIP")) && !at("(", 1) && firstSkipBoundAhead() &&
      (query.distinct || query.limit.syntax == LimitSyntax::FirebirdFirstSkip))
    fail("FIRST and SKIP must precede the Firebird SELECT quantifier");
}

void FirebirdParser::rowsClause(Statement &statement) {
  if (!eat("ROWS")) return;
  const auto begin = previous().range.begin;
  const auto first = expression();
  requireScalar(first);
  statement.limit.syntax = LimitSyntax::FirebirdRows;
  if (!eat("TO")) {
    statement.limit.count = first;
    return;
  }
  const auto last = expression();
  requireScalar(last);
  statement.limit.rowNumberRange = RowNumberRange{first, last, {begin, previous().range.end}};
}

void FirebirdParser::pagination(SelectStatement &query) {
  if (at("LIMIT")) fail("Firebird pagination uses FIRST/SKIP, ROWS or OFFSET/FETCH");
  if (query.limit.syntax != LimitSyntax::None && (at("ROWS") || at("OFFSET") || at("FETCH")))
    fail("FIRST/SKIP cannot be combined with ROWS or OFFSET/FETCH");
  rowsClause(query);
  if (query.limit.syntax == LimitSyntax::FirebirdRows) {
    if (at("OFFSET") || at("FETCH")) fail("ROWS cannot be combined with OFFSET/FETCH");
    return;
  }
  offsetFetch(query, false);
  if (query.limit.withTies) fail("Firebird FETCH only supports ROWS ONLY");
}

void FirebirdParser::beforeWriteReturning(Statement &statement) {
  orderBy(statement);
  rowsClause(statement);
}

std::pair<std::string, int> FirebirdParser::binaryOperator() const {
  if (at("||")) return {"CONCAT", 100};
  return Parser::binaryOperator();
}

} // namespace navidog::sql::compiler
