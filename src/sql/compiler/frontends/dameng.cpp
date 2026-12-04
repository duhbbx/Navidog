#include "frontends.hpp"

namespace navidog::sql::compiler {

bool DamengParser::sessionStatementAhead() const {
  return at("SET") && at("IDENTITY_INSERT", 1);
}

Statement DamengParser::sessionStatement() {
  const auto begin = current().range.begin;
  expect("SET");
  expect("IDENTITY_INSERT");
  Statement statement;
  statement.kind = StatementKind::DamengIdentityInsert;
  auto &setting = statement.damengIdentityInsert.emplace();
  setting.table = referencedName(NameCompletionKind::Table);
  if (setting.table.size() > 2)
    fail("Dameng IDENTITY_INSERT expects [schema.]table");
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"ON", "OFF"};
  setting.enabled = eat("ON");
  if (!setting.enabled) {
    expect("OFF");
    if (at("WITH")) fail("WITH REPLACE NULL requires IDENTITY_INSERT ON");
  }
  if (setting.enabled) {
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"WITH REPLACE NULL"};
    if (eat("WITH")) {
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"REPLACE NULL"};
      expect("REPLACE");
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"NULL"};
      expect("NULL");
      setting.replaceNull = true;
    }
  }
  setting.origin = {begin, previous().range.end};
  return statement;
}

bool DamengParser::alterDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  if (completionNameAhead()) nameCompletionProbe_->keywords.push_back("AUTO_INCREMENT");
  return damengAutoIncrementOption(ddl);
}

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
  if (completionNameAhead()) {
    auto &choices = nameCompletionProbe_->expressionKeywords;
    choices = query.distinct ? std::vector<std::string>{"TOP"} :
                               std::vector<std::string>{"TOP", "DISTINCT", "UNIQUE"};
  }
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
  if (at("FOR")) fail("DM8 allows only one FOR clause per query");
}

void DamengParser::lockingRead(SelectStatement &query) {
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"FOR READ ONLY", "FOR UPDATE"};
  if (nameCompletionProbe_ && at("FOR") && cursor_ + 1 < tokens_.size() &&
      tokens_[cursor_ + 1].range.begin == nameCompletionProbe_->offset)
    nameCompletionProbe_->keywords = {"READ ONLY", "UPDATE"};
  if (!at("FOR") || !at("READ", 1)) {
    OracleParser::lockingRead(query);
    return;
  }
  const auto begin = take().range.begin;
  expect("READ");
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"ONLY"};
  expect("ONLY");
  query.damengReadOnly = SourceRange{begin, previous().range.end};
}

Statement DamengParser::dialectExplain() {
  expect("EXPLAIN");
  Statement result;
  result.kind = StatementKind::Explain;
  auto &explain = result.damengExplain.emplace();
  explain.origin.begin = previous().range.begin;
  if (completionNameAhead())
    nameCompletionProbe_->keywords = {"AS", "FOR", "SELECT", "WITH", "INSERT INTO", "UPDATE", "DELETE FROM", "MERGE INTO"};
  if (eat("AS")) {
    explain.planName = namePart();
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"FOR"};
    expect("FOR");
    explain.structured = true;
  } else {
    explain.structured = eat("FOR");
  }
  if (explain.structured && completionNameAhead())
    nameCompletionProbe_->keywords = {"SELECT", "WITH", "INSERT INTO", "UPDATE", "DELETE FROM"};
  explain.origin.end = previous().range.end;
  if (!queryAhead() && !at("UPDATE") && !at("INSERT") && !at("DELETE") && !at("MERGE"))
    fail("Dameng EXPLAIN expects SELECT, INSERT, UPDATE, DELETE or MERGE");
  auto target = statement();
  if (target.kind != StatementKind::Select && target.kind != StatementKind::Insert &&
      target.kind != StatementKind::Update && target.kind != StatementKind::Delete &&
      target.kind != StatementKind::Merge)
    fail("Dameng EXPLAIN cannot plan this statement");
  result.source = storeQuery(std::move(target));
  return result;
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
