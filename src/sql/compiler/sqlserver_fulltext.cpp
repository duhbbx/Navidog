#include "parser.hpp"

namespace navidog::sql::compiler {
namespace {
bool localVariable(const Token &token) {
  return (token.kind == TokenKind::Parameter || token.kind == TokenKind::Variable) &&
         token.value.size() > 1 && token.value.front() == '@';
}
bool integerLiteral(const Token &token) {
  if (token.kind != TokenKind::Number || token.value.find_first_not_of("0123456789") != std::string::npos)
    return false;
  const auto first = token.value.find_first_not_of('0');
  if (first == std::string::npos) return true;
  constexpr std::string_view maximum = "2147483647";
  const auto digits = std::string_view(token.value).substr(first);
  return digits.size() < maximum.size() || (digits.size() == maximum.size() && digits <= maximum);
}
}
ExprId Parser::sqlServerFullTextSearchTerm() {
  if (current().kind != TokenKind::String && !localVariable(current()))
    fail("SQL Server full-text search requires a string literal or @variable");
  return primary();
}

ExprId Parser::sqlServerFullTextLanguageTerm() {
  const auto &token = current();
  if (token.kind != TokenKind::String && token.kind != TokenKind::BinaryLiteral &&
      !localVariable(token) && !integerLiteral(token))
    fail("SQL Server full-text LANGUAGE requires a name literal, integer LCID, hexadecimal LCID or @variable");
  return primary();
}

void Parser::sqlServerFullTextTableArguments(SqlServerTableFunctionSyntax &function) {
  using Target = SqlServerFullTextTarget;
  using Site = SqlServerFullTextCompletion;
  auto &spec = function.fullText.emplace();
  spec.relationOrigin.begin = current().range.begin;
  noteReferencedName(NameCompletionKind::Relation);
  do {
    if (spec.relation.size() >= 4) fail("SQL Server full-text source names support at most four name components");
    if (at("."))
      spec.relation.push_back({context_.ast.intern(""), false,
                               {current().range.begin, current().range.begin}});
    else
      spec.relation.push_back(namePart(!spec.relation.empty()));
  } while (eat("."));
  spec.relationOrigin.end = previous().range.end;
  expect(",");

  const auto note = [&](Site site) {
    if (!completionNameAhead()) return;
    auto &probe = *nameCompletionProbe_;
    probe.sqlServerFullText = site;
    probe.sqlServerFullTextTable.clear();
    for (const auto &part : spec.relation)
      probe.sqlServerFullTextTable.push_back(
          canonicalIdentifier(context_.dialect, context_.ast.identifier(part.identifier), part.quoted));
  };
  const auto column = [&](Site site) {
    note(site);
    if (spec.columns.size() >= context_.options.limits.columnsPerQuery)
      fail("SQL Server full-text column limit exceeded", DiagnosticCode::ResourceLimit);
    const auto name = namePart();
    spec.columns.push_back({name, name.range});
  };
  note(Site::Target);
  if (eat("*")) {
    spec.target.target = Target::AllColumns;
  } else if (at("PROPERTY") && at("(", 1)) {
    take();
    expect("(");
    spec.target.target = Target::Property;
    column(Site::PropertyColumn);
    expect(",");
    if (current().kind != TokenKind::String)
      fail("SQL Server full-text property requires a string literal");
    auto property = take();
    const auto raw = context_.source.slice(property.range);
    spec.target.property = SqlServerFullTextProperty{std::move(property.value), property.range,
        !raw.empty() && (raw.front() == 'N' || raw.front() == 'n')};
    expect(")");
  } else if (eat("(")) {
    spec.target.target = Target::Columns;
    do {
      column(Site::Column);
    } while (eat(","));
    expect(")");
  } else {
    column(Site::Target);
  }
  expect(",");
  note(Site::Search);
  function.arguments.push_back(sqlServerFullTextSearchTerm());
  ExprId language = 0, limit = 0;
  while (eat(",")) {
    note(language ? Site::RankLimit : limit ? Site::LanguageKeyword : Site::RankOrLanguage);
    if (eat("LANGUAGE")) {
      if (language) fail("LANGUAGE may appear only once in a ranked full-text search");
      note(Site::LanguageValue);
      language = sqlServerFullTextLanguageTerm();
    } else {
      if (limit || (!integerLiteral(current()) && !localVariable(current())))
        fail("full-text rank limit requires one non-negative integer literal or @variable");
      limit = primary();
    }
  }
  if (language) function.arguments.push_back(language);
  if (limit) function.arguments.push_back(limit);
  spec.language = language != 0;
  spec.limit = limit != 0;
}
std::vector<std::string> sqlServerFullTextCatalogName(std::vector<std::string> relation,
                                                     const NameResolutionContext &names) {
  while (relation.size() > 1 && relation.front().empty()) relation.erase(relation.begin());
  if (relation.size() > 3 || relation.empty()) return {};
  if (relation.size() == 3 && relation[1].empty()) {
    if (names.schema.empty() || asciiUpper(relation[0]) != asciiUpper(names.database)) return {};
    relation[1] = names.schema;
  }
  return relation;
}
} // namespace navidog::sql::compiler
