#include "frontends.hpp"
#include <algorithm>

namespace navidog::sql::compiler {
namespace {
bool tableOption(std::string_view key) {
  constexpr std::string_view options[]{
      "TYPE", "ENGINE", "MORPHOLOGY", "MIN_PREFIX_LEN", "MIN_INFIX_LEN", "MIN_WORD_LEN",
      "CHARSET_TABLE", "STOPWORDS", "RT_MEM_LIMIT", "RANKER", "INDEX_EXACT_WORDS", "EXPAND_KEYWORDS",
      "NGRAM_LEN", "NGRAM_CHARS", "DICT", "STORED_FIELDS", "STORED_ONLY_FIELDS"};
  return std::find(std::begin(options), std::end(options), key) != std::end(options);
}
bool rankedMatch(const ModelExpression &value) {
  return value.kind == ExprKind::Call && value.name.size() == 1 &&
         value.value == "MANTICORE_MATCH";
}
} // namespace

bool ManticoreParser::customAliasBoundary() const {
  return at("OPTION");
}

ExprId ManticoreParser::specializedValue() {
  if (!at("MATCH") || !at("(", 1)) return 0;
  const auto token = take();
  expect("(");
  if (current().kind != TokenKind::String) fail("Manticore MATCH requires a full-text query string");
  const auto search = take();
  const auto value = node({ExprKind::String, search.range, search.value, {}, {}});
  expect(")");
  return node({ExprKind::Call, {token.range.begin, previous().range.end}, "MANTICORE_MATCH",
               {{context_.ast.intern("MATCH"), false, token.range}}, {value}});
}

bool ManticoreParser::customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &column) {
  if (!(at("INDEXED") || at("STORED") || at("ATTRIBUTE"))) return false;
  if (column.type.name.size() != 1) return false;
  const auto type = asciiUpper(context_.ast.identifier(column.type.name.front().identifier));
  if (type != "STRING" && type != "TEXT") return false;
  if (!column.manticoreText) column.manticoreText.emplace();
  auto &flags = *column.manticoreText;
  if (eat("INDEXED")) flags.indexed = true;
  else if (eat("STORED")) flags.stored = true;
  else {
    expect("ATTRIBUTE");
    flags.attribute = true;
  }
  return true;
}

bool ManticoreParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || current().kind != TokenKind::Word ||
      !at("=", 1) || !tableOption(asciiUpper(current().value))) return false;
  auto &option = ddl.manticoreTableOptions.emplace_back();
  if (ddl.manticoreTableOptions.size() > context_.options.limits.columnsPerQuery)
    fail("Manticore table option count exceeds the limit", DiagnosticCode::ResourceLimit);
  const auto key = take();
  option.name = asciiUpper(key.value);
  expect("=");
  if (current().kind != TokenKind::String && current().kind != TokenKind::Word &&
      current().kind != TokenKind::Number)
    fail("expected a Manticore table property value");
  option.value = take().value;
  option.origin = {key.range.begin, previous().range.end};
  return true;
}

void ManticoreParser::queryTail(SelectStatement &query) {
  MySQLParser::pagination(query);
  if (!eat("OPTION")) return;
  auto options = std::make_shared<std::vector<BasicManticoreQueryOption<NamePart>>>();
  do {
    if (options->size() >= context_.options.limits.columnsPerQuery)
      fail("Manticore query option count exceeds the limit", DiagnosticCode::ResourceLimit);
    auto &option = options->emplace_back();
    const auto begin = current().range.begin;
    option.name = namePart();
    expect("=");
    if (eat("(")) {
      do {
        if (option.weights.size() >= context_.options.limits.columnsPerQuery)
          fail("Manticore query weights exceed the limit", DiagnosticCode::ResourceLimit);
        const auto key = namePart();
        expect("=");
        option.weights.emplace_back(key, ddlUnsignedInteger());
      } while (eat(","));
      expect(")");
    } else {
      if (current().kind != TokenKind::Word && current().kind != TokenKind::Number &&
          current().kind != TokenKind::String) fail("expected a Manticore query option value");
      option.value = expression();
      requireScalar(option.value);
    }
    option.origin = {begin, previous().range.end};
  } while (eat(","));
  query.manticoreOptions = std::move(options);
}

Statement ManticoreParser::inspectionStatement() {
  if (!at("SHOW") || !(at("META", 1) || at("VERSION", 1))) return MySQLParser::inspectionStatement();
  expect("SHOW");
  Statement query;
  query.kind = StatementKind::Inspect;
  auto &inspection = query.inspection.emplace();
  if (eat("META")) {
    inspection.kind = InspectionKind::ManticoreMeta;
    if (eat("LIKE")) {
      if (current().kind != TokenKind::String) fail("Manticore SHOW META LIKE requires a string literal");
      inspection.pattern = expression();
    }
  } else {
    expect("VERSION");
    inspection.kind = InspectionKind::ManticoreVersion;
  }
  return query;
}

void validateManticore(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (query.ddl) {
      for (const auto &field : query.ddl->definitions) {
        if (field.manticoreText && field.manticoreText->stored && field.manticoreText->attribute)
          c.report(DiagnosticCode::InvalidQueryShape, field.origin, "Manticore stored text cannot also be an attribute");
      }
    }
    if (query.manticoreOptions) {
      const auto &options = *query.manticoreOptions;
      const auto matches = std::find_if(options.rbegin(), options.rend(), [](const auto &option) {
        return asciiUpper(option.name) == "MAX_MATCHES";
      });
      if (matches != options.rend()) {
        const auto &value = query.expressions.at(matches->value);
        if (value.kind != ExprKind::Number || value.value.find_first_not_of("0123456789") != std::string::npos ||
            value.value.find_first_not_of('0') == std::string::npos)
          c.report(DiagnosticCode::InvalidQueryShape, matches->origin, "Manticore MAX_MATCHES requires a positive integer");
      }
    }
    ExprId match = 0;
    for (ExprId id = 1; id < query.expressions.size(); ++id) {
      checkStop(c);
      const auto &value = query.expressions.at(id);
      if (!rankedMatch(value)) continue;
      if (match)
        c.report(DiagnosticCode::InvalidQueryShape, value.origin, "Manticore allows one MATCH per query");
      else match = id;
    }
    if (!match) continue;
    bool withinWhere = false;
    std::vector<ExprId> conditions;
    if (query.where) conditions.push_back(query.where);
    while (!conditions.empty()) {
      const auto id = conditions.back();
      conditions.pop_back();
      const auto &clause = query.expressions.at(id);
      if (id == match) {
        withinWhere = true;
        break;
      }
      if (clause.kind == ExprKind::Binary && clause.value == "AND")
        conditions.insert(conditions.end(), clause.operands.begin(), clause.operands.end());
    }
    if (!withinWhere)
      c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(match).origin,
               "Manticore MATCH must be a WHERE conjunct");
  }
}
} // namespace navidog::sql::compiler
