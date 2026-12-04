#include "parser.hpp"

#include <unordered_set>

namespace navidog::sql::compiler {

void Parser::duckDbCreateMacro(Statement &statement, DdlSyntax &ddl) {
  auto macro = std::make_shared<BasicDuckDbMacro<NamePart, QualifiedName>>();
  ddl.object = ObjectKind::Macro;
  ddl.temporary = eat("TEMPORARY") || eat("TEMP");
  macro->functionKeyword = eat("FUNCTION");
  if (!macro->functionKeyword) expect("MACRO");
  ifNotExists(ddl);
  ddl.name = qualifiedName();
  if (ddl.name.size() > 3) fail("a DuckDB macro accepts at most two name qualifiers");
  if (ddl.temporary && ddl.name.size() == 3 &&
      asciiUpper(context_.ast.identifier(ddl.name.front().identifier)) != "TEMP")
    fail("a temporary DuckDB macro can only use the temp catalog");
  expect("(");
  bool optionalParameter = false;
  std::unordered_set<std::string> declared;
  if (!eat(")")) {
    do {
      syntaxNode();
      if (macro->parameters.size() >= context_.options.limits.columnsPerQuery)
        fail("macro parameter limit exceeded", DiagnosticCode::ResourceLimit);
      auto &parameter = macro->parameters.emplace_back();
      parameter.name = namePart();
      parameter.origin = parameter.name.range;
      if (!declared.insert(asciiUpper(context_.ast.identifier(parameter.name.identifier))).second)
        fail("duplicate DuckDB macro parameter", DiagnosticCode::InvalidQueryShape);
      if (!at(":=") && !at(",") && !at(")")) parameter.type = typeSpec();
      if (eat(":=")) {
        optionalParameter = true;
        parameter.defaultValue = expression();
        requireScalar(parameter.defaultValue);
      } else if (optionalParameter) {
        fail("a required macro parameter cannot follow one with a default");
      }
      parameter.origin.end = previous().range.end;
    } while (eat(","));
    expect(")");
  }
  expect("AS");
  if (nameCompletionProbe_ && nameCompletionProbe_->offset >= previous().range.end) {
    for (const auto &parameter : macro->parameters)
      nameCompletionProbe_->duckDbMacroParameters.push_back(
          context_.ast.identifier(parameter.name.identifier));
  }
  macro->table = eat("TABLE");
  if (macro->table) {
    const bool parenthesized = eat("(");
    auto query = select(parenthesized, true);
    if (parenthesized) expect(")");
    statement.source = storeQuery(std::move(query));
  } else {
    Statement expressionBody;
    expressionBody.kind = StatementKind::Select;
    const auto begin = current().range.begin;
    auto &projection = expressionBody.projections.emplace_back();
    projection.expression = expression();
    requireScalar(projection.expression);
    expressionBody.range = {begin, previous().range.end};
    statement.source = storeQuery(std::move(expressionBody));
  }
  if (at(",")) fail("overloaded DuckDB macro definitions require a separate signature model",
                    DiagnosticCode::UnsupportedSyntax);
  ddl.duckDbMacro = std::move(macro);
}

void Parser::duckDbDropMacro(DdlSyntax &ddl) {
  auto macro = std::make_shared<BasicDuckDbMacro<NamePart, QualifiedName>>();
  ddl.object = ObjectKind::Macro;
  macro->functionKeyword = eat("FUNCTION");
  if (!macro->functionKeyword) {
    expect("MACRO");
    macro->table = eat("TABLE");
  }
  ifExists(ddl);
  if (macro->table && completionNameAhead()) nameCompletionProbe_->duckDbDropTableMacro = true;
  ddl.name = referencedName(NameCompletionKind::FunctionObject);
  if (ddl.name.size() > 3) fail("a DuckDB macro accepts at most two name qualifiers");
  ddl.names = {ddl.name};
  if (eat("CASCADE")) ddl.dropBehavior = DropBehavior::Cascade;
  else if (eat("RESTRICT")) ddl.dropBehavior = DropBehavior::Restrict;
  ddl.duckDbMacro = std::move(macro);
}

} // namespace navidog::sql::compiler
