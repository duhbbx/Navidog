#include "frontends.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"

namespace quesail::sql::compiler {
OceanBaseParser::OceanBaseParser(Compilation &c) : MySQLParser(c) {}

Parser::DdlGrammar OceanBaseParser::ddlGrammar() const {
  auto grammar = MySQLParser::ddlGrammar();
  grammar.oceanbase = true;
  return grammar;
}

Statement OceanBaseParser::inspectionStatement() {
  if (at("SHOW") && at("RECYCLEBIN", 1)) {
    take(); take();
    Statement statement;
    statement.kind = StatementKind::Inspect;
    statement.inspection.emplace().kind = InspectionKind::OceanBaseRecycleBin;
    return statement;
  }
  const bool list = at("SHOW") && at("TABLEGROUPS", 1);
  const bool definition = at("SHOW") && at("CREATE", 1) && at("TABLEGROUP", 2);
  if ((!list && !definition) ||
      !hasFeatureGrammar({context_.dialect, context_.options.extension}, SqlFeature::OceanBaseShowTableGroups))
    return MySQLParser::inspectionStatement();
  Statement statement;
  statement.kind = StatementKind::Inspect;
  auto &inspection = statement.inspection.emplace();
  expect("SHOW");
  if (list) {
    expect("TABLEGROUPS");
    inspection.kind = InspectionKind::TableGroups;
  } else {
    expect("CREATE");
    expect("TABLEGROUP");
    inspection.kind = InspectionKind::CreateDefinition;
    inspection.object = InspectionObject::TableGroup;
    noteReferencedName(NameCompletionKind::OceanBaseTableGroup);
    inspection.target = {namePart()};
  }
  return statement;
}

std::string_view oceanBaseExplainModeName(OceanBaseExplainMode mode) {
  using Mode = OceanBaseExplainMode;
  switch (mode) {
  case Mode::Default: return "";
  case Mode::Basic: return "BASIC";
  case Mode::Extended: return "EXTENDED";
  case Mode::ExtendedNoAddress: return "EXTENDED_NOADDR";
  case Mode::Outline: return "OUTLINE";
  case Mode::Partitions: return "PARTITIONS";
  case Mode::Traditional: return "FORMAT = TRADITIONAL";
  case Mode::Json: return "FORMAT = JSON";
  }
  return {};
}

std::string_view oceanBaseExplainPrettyName(OceanBaseExplainPretty pretty) {
  using Style = OceanBaseExplainPretty;
  switch (pretty) {
  case Style::Default: return "";
  case Style::Pretty: return "PRETTY";
  case Style::Color: return "PRETTY_COLOR";
  }
  return {};
}

bool OceanBaseParser::dialectExplainAhead() const { return oceanBaseExplainAhead(); }
bool OceanBaseOracleParser::dialectExplainAhead() const { return oceanBaseExplainAhead(); }

bool Parser::oceanBaseExplainAhead() const {
  if (!at("EXPLAIN") && !at("DESCRIBE") && !at("DESC")) return false;
  if (context_.options.extension == SqlExtension::OceanBaseOracle && at("EXPLAIN")) return true;
  for (const auto *word : {"SELECT", "WITH", "INSERT", "UPDATE", "DELETE", "REPLACE", "MERGE", "(",
                           "INTO", "SET", "BASIC", "EXTENDED", "EXTENDED_NOADDR", "OUTLINE",
                           "PARTITIONS", "FORMAT", "PRETTY", "PRETTY_COLOR"})
    if (at(word, 1)) return true;
  return cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::End;
}

Parser::DmlGrammar OceanBaseOracleParser::dmlGrammar() const {
  auto grammar = OracleParser::dmlGrammar();
  grammar.updateFrom = false;
  return grammar;
}

bool OceanBaseOracleParser::alterDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object == ObjectKind::TableGroup && eat("ADD")) {
    if (ddl.name.size() != 1) fail("TABLEGROUP names are unqualified");
    eat("TABLE");
    do {
      syntaxNode();
      const auto begin = current().range.begin;
      auto table = referencedName(NameCompletionKind::Table);
      if (table.size() > 2) fail("a table group member allows at most one schema qualifier");
      ddl.oceanBaseTableGroupMembers.push_back({std::move(table), {begin, previous().range.end}});
    } while (eat(","));
    return true;
  }
  if (ddl.object == ObjectKind::Table && at("DROP") &&
      (at("(", 1) || (at("COLUMN", 1) && at("(", 2)))) {
    expect("DROP");
    eat("COLUMN");
    expect("(");
    do {
      syntaxNode();
      const auto begin = current().range.begin;
      noteTableColumn(ddl.name);
      BasicAlterAction<NamePart, QualifiedName> column;
      column.kind = AlterKind::DropColumn;
      column.name = namePart();
      column.origin = {begin, previous().range.end};
      ddl.actions.push_back(std::move(column));
    } while (eat(","));
    expect(")");
    return true;
  }
  return false;
}

Statement Parser::oceanBaseExplain() {
  const bool explainKeyword = eat("EXPLAIN");
  if (!explainKeyword && !eat("DESC")) expect("DESCRIBE");
  Statement result;
  result.kind = StatementKind::Explain;
  auto &command = result.oceanBaseExplain.emplace();
  const auto oracleMode = context_.options.extension == SqlExtension::OceanBaseOracle;
  command.origin.begin = previous().range.begin;
  const auto offer = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };

  offer({"BASIC", "EXTENDED", "EXTENDED_NOADDR", "OUTLINE", "PARTITIONS", "FORMAT", "PRETTY",
         "PRETTY_COLOR", "SELECT", "WITH", "INSERT INTO", "UPDATE", "DELETE FROM"});
  if (explainKeyword && completionNameAhead()) {
    auto &words = nameCompletionProbe_->keywords;
    words.insert(words.begin(), {"INTO", "SET STATEMENT_ID"});
  }
  if (explainKeyword && eat("INTO")) {
    command.into = referencedName(NameCompletionKind::Relation);
    if (command.into.size() > 2) fail("OceanBase EXPLAIN INTO expects a table in the session database");
  }
  if (explainKeyword && eat("SET")) {
    offer({"STATEMENT_ID"});
    expect("STATEMENT_ID");
    expect("=");
    if (current().kind != TokenKind::String) fail("EXPLAIN STATEMENT_ID requires a string literal");
    command.statementId = take().value;
  }
  using Mode = OceanBaseExplainMode;
  if (eat("FORMAT")) {
    expect("=");
    offer({"TRADITIONAL", "JSON"});
    if (eat("TRADITIONAL")) command.mode = Mode::Traditional;
    else {
      expect("JSON");
      command.mode = Mode::Json;
    }
  } else {
    for (const auto mode : {Mode::Basic, Mode::Extended, Mode::ExtendedNoAddress, Mode::Outline, Mode::Partitions})
      if (eat(oceanBaseExplainModeName(mode))) {
        command.mode = mode;
        break;
      }
  }
  if (eat("PRETTY")) command.pretty = OceanBaseExplainPretty::Pretty;
  else if (eat("PRETTY_COLOR")) command.pretty = OceanBaseExplainPretty::Color;
  command.origin.end = previous().range.end;

  if (completionNameAhead()) {
    auto &words = nameCompletionProbe_->keywords;
    words.insert(words.end(), {"SELECT", "WITH", "INSERT INTO", "UPDATE", "DELETE FROM"});
    words.emplace_back(oracleMode ? "MERGE INTO" : "REPLACE INTO");
  }
  const bool replacement = !oracleMode && at("REPLACE");
  if (!queryAhead() && !at("INSERT") && !at("UPDATE") && !at("DELETE") &&
      !(oracleMode && at("MERGE")) && !replacement)
    fail("OceanBase EXPLAIN expects a query or DML supported by the selected tenant mode");
  auto source = statement();
  if (source.kind != StatementKind::Select && source.kind != StatementKind::Insert &&
      source.kind != StatementKind::Update && source.kind != StatementKind::Delete &&
      !(oracleMode && source.kind == StatementKind::Merge))
    fail("OceanBase EXPLAIN cannot plan this statement");
  result.source = storeQuery(std::move(source));
  return result;
}

} // namespace quesail::sql::compiler
