#include "frontends.hpp"

namespace navidog::sql::compiler {

Parser::DmlGrammar TrinoParser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.defaultValues = false;
  grammar.defaultExpression = false;
  grammar.leadingWith = false;
  return grammar;
}

std::pair<std::string, int> TrinoParser::binaryOperator() const {
  if (at("||")) return {"CONCAT", 70};
  if (at("%")) return {"%", 90};
  return Parser::binaryOperator();
}

void TrinoParser::pagination(SelectStatement &query) {
  const auto offer = [&](std::initializer_list<const char *> keywords) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(keywords.begin(), keywords.end());
  };
  if (query.limit.syntax != LimitSyntax::None && (at("OFFSET") || at("LIMIT") || at("FETCH")))
    fail("a second row limit requires an outer Trino query");
  offer({"OFFSET", "LIMIT", "FETCH FIRST", "FETCH NEXT"});
  if (eat("OFFSET")) {
    query.limit.offset = limitValue();
    query.limit.syntax = LimitSyntax::Fetch;
    if (!eat("ROW")) eat("ROWS");
    offer({"LIMIT", "FETCH FIRST", "FETCH NEXT"});
  }
  if (eat("LIMIT")) {
    offer({"ALL"});
    if (!eat("ALL")) query.limit.count = limitValue();
    query.limit.syntax = LimitSyntax::LimitOffset;
    if (at("OFFSET")) fail("Trino OFFSET must precede LIMIT");
  } else {
    offsetFetch(query, false);
  }
}

bool TrinoParser::specializedTypeArguments(BasicTypeSpec<QualifiedName> &type) {
  if (type.name.size() != 1 || type.name.front().quoted ||
      asciiUpper(context_.ast.identifier(type.name.front().identifier)) != "ARRAY")
    return false;
  const auto begin = type.origin.begin;
  expect("(");
  std::size_t dimensions = 1;
  while (at("ARRAY") && at("(", 1)) {
    if (++dimensions > 32 || dimensions > context_.options.limits.nesting)
      fail("Trino ARRAY type nesting limit exceeded", DiagnosticCode::ResourceLimit);
    take();
    take();
  }
  auto element = typeSpec();
  for (std::size_t i = 0; i < dimensions; ++i) expect(")");
  element.arrayDimensions += static_cast<int>(dimensions);
  element.origin.begin = begin;
  type = std::move(element);
  return true;
}

ExprId TrinoParser::postfix(ExprId base) {
  std::size_t depth = 0;
  while (eat("[")) {
    if (++depth >= context_.options.limits.nesting)
      fail("Trino subscript nesting limit exceeded", DiagnosticCode::ResourceLimit);
    const auto begin = context_.ast.expression(base).range.begin;
    const auto index = expression();
    requireScalar(index);
    expect("]");
    base = node({ExprKind::Subscript, {begin, previous().range.end},
                 std::string(1, static_cast<char>(SubscriptKind::Index)), {}, {base, index}});
  }
  return base;
}

} // namespace navidog::sql::compiler
