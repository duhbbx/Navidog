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
