#include "frontends.hpp"
#include <algorithm>

namespace navidog::sql::compiler {

Parser::DmlGrammar RedshiftParser::dmlGrammar() const {
  auto grammar = PostgreSQLParser::dmlGrammar();
  grammar.conflict = false;
  grammar.returning = false;
  return grammar;
}

void RedshiftParser::selectBeforeQuantifier(SelectStatement &query) {
  if (!eat("TOP")) return;
  if (current().kind != TokenKind::Number || current().value.find_first_not_of('0') == std::string::npos)
    fail("Redshift TOP requires a positive integer");
  query.limit.count = limitValue();
  query.limit.syntax = LimitSyntax::Top;
}

void RedshiftParser::queryTail(SelectStatement &query) {
  if (query.limit.syntax == LimitSyntax::Top && at("LIMIT"))
    fail("Redshift TOP cannot share a SELECT with LIMIT", DiagnosticCode::InvalidQueryShape);
  if (at("LIMIT")) limitOffset(query, false, true);
  else if (eat("OFFSET")) {
    query.limit.offset = limitValue();
    if (query.limit.syntax == LimitSyntax::None) query.limit.syntax = LimitSyntax::LimitOffset;
  }
}

bool RedshiftParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table ||
      !(at("DISTSTYLE") || at("DISTKEY") || at("SORTKEY") || at("COMPOUND") ||
        at("INTERLEAVED") || at("BACKUP") || at("ENCODE"))) return false;
  const auto begin = current().range.begin;
  // Options are parsed once and the resulting syntax payload is immutable.
  auto layout = ddl.redshiftLayout ? std::make_shared<BasicRedshiftLayout<NamePart>>(*ddl.redshiftLayout)
                                  : std::make_shared<BasicRedshiftLayout<NamePart>>();
  if (!ddl.redshiftLayout) layout->origin.begin = begin;
  if (eat("DISTSTYLE")) {
    if (layout->distribution) fail("duplicate Redshift DISTSTYLE clause");
    if (eat("AUTO")) layout->distribution = RedshiftDistribution::Auto;
    else if (eat("EVEN")) layout->distribution = RedshiftDistribution::Even;
    else if (eat("KEY")) layout->distribution = RedshiftDistribution::Key;
    else {
      expect("ALL");
      layout->distribution = RedshiftDistribution::All;
    }
  } else if (eat("DISTKEY")) {
    if (layout->distributionKey) fail("duplicate Redshift DISTKEY clause");
    expect("(");
    layout->distributionKey = namePart();
    expect(")");
  } else if (eat("BACKUP")) {
    if (layout->backup) fail("duplicate Redshift BACKUP clause");
    layout->backup = eat("YES");
    if (!*layout->backup) expect("NO");
  } else if (eat("ENCODE")) {
    if (layout->automaticEncoding) fail("duplicate Redshift ENCODE AUTO clause");
    expect("AUTO");
    layout->automaticEncoding = true;
  } else {
    if (layout->sortStyle) fail("duplicate Redshift SORTKEY clause");
    const bool compound = eat("COMPOUND");
    const bool interleaved = !compound && eat("INTERLEAVED");
    expect("SORTKEY");
    if (!compound && !interleaved && eat("AUTO")) layout->sortStyle = RedshiftSortStyle::Auto;
    else {
      layout->sortStyle = interleaved ? RedshiftSortStyle::Interleaved : RedshiftSortStyle::Compound;
      columnList(layout->sortKeys);
    }
  }
  layout->origin.end = previous().range.end;
  ddl.redshiftLayout = std::move(layout);
  return true;
}

void RedshiftParser::validateDialectStatement(const Statement &statement) {
  if (statement.kind != StatementKind::Create || !statement.ddl) return;
  if (statement.ddl->unlogged)
    fail("Redshift does not support UNLOGGED tables", DiagnosticCode::UnsupportedSyntax);
}

Parser::DmlGrammar SnowflakeParser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.updateFrom = true;
  grammar.deleteUsing = true;
  return grammar;
}

void SnowflakeParser::selectPrefix(SelectStatement &query) {
  if (!eat("TOP")) return;
  if (current().kind != TokenKind::Number) fail("Snowflake TOP requires a nonnegative integer");
  query.limit.count = limitValue();
  query.limit.syntax = LimitSyntax::Top;
}

void SnowflakeParser::pagination(SelectStatement &query) {
  if (query.limit.syntax == LimitSyntax::Top && (at("LIMIT") || at("OFFSET") || at("FETCH")))
    fail("Snowflake TOP cannot share a SELECT with LIMIT, OFFSET or FETCH", DiagnosticCode::InvalidQueryShape);
  if (!at("OFFSET") && !at("FETCH")) {
    limitOffset(query, false, false);
    return;
  }
  if (eat("OFFSET")) {
    query.limit.offset = limitValue();
    if (!eat("ROW")) eat("ROWS");
  }
  expect("FETCH");
  if (!eat("FIRST")) eat("NEXT");
  query.limit.count = limitValue();
  if (!eat("ROW")) eat("ROWS");
  eat("ONLY");
  query.limit.syntax = LimitSyntax::Fetch;
}

bool SnowflakeParser::contextualIdentifier(std::string_view word) const {
  const auto name = asciiUpper(word);
  return name == "KEY" || name == "VALUE" || name == "INDEX";
}

bool SnowflakeParser::dialectRowSourceAhead() const {
  const auto functionAhead = [&](std::size_t distance) {
    return at("FLATTEN", distance) || (nameCompletionProbe_ && cursor_ + distance < tokens_.size() &&
        tokens_[cursor_ + distance].range.begin == nameCompletionProbe_->offset);
  };
  return (at("TABLE") && at("(", 1) && functionAhead(2)) || (at("LATERAL") && functionAhead(1));
}

TableSource SnowflakeParser::dialectRowSource() {
  TableSource source;
  auto flatten = std::make_shared<SnowflakeFlattenSyntax>();
  source.range.begin = flatten->origin.begin = current().range.begin;
  source.sourceLateralKeyword = eat("LATERAL");
  if (!source.sourceLateralKeyword) {
    expect("TABLE");
    expect("(");
  }
  noteReferencedName(NameCompletionKind::RowFunction);
  const auto name = current().range;
  expect("FLATTEN");
  source.name.push_back({context_.ast.intern("FLATTEN"), false, name});
  expect("(");
  while (!at(")")) {
    if (completionNameAhead()) {
      auto &keywords = nameCompletionProbe_->keywords;
      if (!flatten->input) keywords.emplace_back("INPUT");
      if (!flatten->path) keywords.emplace_back("PATH");
      if (!flatten->outer) keywords.emplace_back("OUTER");
      if (!flatten->recursive) keywords.emplace_back("RECURSIVE");
      if (!flatten->mode) keywords.emplace_back("MODE");
    }
    if (current().kind != TokenKind::Word) fail("expected a named Snowflake FLATTEN argument");
    const auto option = asciiUpper(take().value);
    expect("=>");
    const auto checkDuplicate = [&](bool present) {
      if (present) fail("duplicate Snowflake FLATTEN argument: " + option);
    };
    if (option == "INPUT" || option == "PATH") {
      auto &argument = option == "INPUT" ? flatten->input : flatten->path;
      checkDuplicate(argument != 0);
      argument = expression();
      requireScalar(argument);
    } else if (option == "OUTER" || option == "RECURSIVE") {
      auto &setting = option == "OUTER" ? flatten->outer : flatten->recursive;
      checkDuplicate(setting.has_value());
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"TRUE", "FALSE"};
      if (eat("TRUE")) setting = true;
      else if (eat("FALSE")) setting = false;
      else fail("Snowflake FLATTEN " + option + " requires TRUE or FALSE");
    } else if (option == "MODE") {
      checkDuplicate(flatten->mode.has_value());
      if (current().kind != TokenKind::String) fail("Snowflake FLATTEN MODE requires a string literal");
      const auto mode = asciiUpper(take().value);
      if (mode == "OBJECT") flatten->mode = SnowflakeFlattenMode::Object;
      else if (mode == "ARRAY") flatten->mode = SnowflakeFlattenMode::Array;
      else if (mode == "BOTH") flatten->mode = SnowflakeFlattenMode::Both;
      else fail("Snowflake FLATTEN MODE must be OBJECT, ARRAY or BOTH", DiagnosticCode::InvalidQueryShape);
    } else {
      fail("unknown Snowflake FLATTEN argument: " + option);
    }
    if (!eat(",")) break;
    if (at(")")) fail("expected a Snowflake FLATTEN argument after the comma");
  }
  if (!flatten->input) fail("Snowflake FLATTEN requires INPUT");
  expect(")");
  if (!source.sourceLateralKeyword) expect(")");
  flatten->origin.end = previous().range.end;
  source.alias = alias(true);
  source.range.end = previous().range.end;
  source.snowflakeFlatten = std::move(flatten);
  return source;
}

ExprId SnowflakeParser::postfix(ExprId base) {
  bool path = false;
  for (;;) {
    const auto begin = context_.ast.expression(base).range.begin;
    if (eat("::")) {
      base = castType(base, begin);
      path = false;
    } else if (at(":") || (path && at("."))) {
      const auto op = take().value;
      if (current().kind != TokenKind::Identifier && current().kind != TokenKind::Word)
        fail("expected a Snowflake object key");
      auto key = take();
      context_.identifierRanges.push_back(key.range);
      const auto part = node({ExprKind::String, key.range, std::move(key.value), {}, {}});
      base = node({ExprKind::Subscript, {begin, key.range.end}, op, {}, {base, part}});
      path = true;
    } else if (eat("[")) {
      const auto key = expression();
      requireScalar(key);
      expect("]");
      base = node({ExprKind::Subscript, {begin, previous().range.end}, "[]", {}, {base, key}});
      path = true;
    } else {
      return base;
    }
  }
}

} // namespace navidog::sql::compiler
