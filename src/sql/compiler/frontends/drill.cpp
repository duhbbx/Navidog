#include "frontends.hpp"
#include "navidog/sql/compiler/dialect_features.hpp"

#include <set>

namespace navidog::sql::compiler {

const char *drillQuoteName(DrillIdentifierQuote mode) {
  switch (mode) {
  case DrillIdentifierQuote::Backtick: return "backtick";
  case DrillIdentifierQuote::DoubleQuote: return "double-quote";
  case DrillIdentifierQuote::Bracket: return "bracket";
  }
  return "unknown";
}

std::optional<ParsedDrillQuotingChange> parseDrillQuotingChange(
    Compilation &c, const std::vector<Token> &tokens, std::size_t begin, std::size_t end) {
  auto index = begin;
  const auto peek = [&]() -> const Token * {
    while (index < end && tokens[index].kind == TokenKind::Comment) {
      if ((index & 255u) == 0) checkStop(c);
      ++index;
    }
    return index < end ? &tokens[index] : nullptr;
  };
  const auto consume = [&](TokenKind kind, std::string_view spelling) {
    const auto *token = peek();
    if (!token || token->kind != kind ||
        (kind == TokenKind::Word ? asciiUpper(token->value) != spelling : token->value != spelling))
      return false;
    ++index;
    return true;
  };
  const auto *start = peek();
  if (!start || start->kind != TokenKind::Word) return {};
  ParsedDrillQuotingChange result;
  if (consume(TokenKind::Word, "ALTER")) {
    result.command.system = consume(TokenKind::Word, "SYSTEM");
    if (!result.command.system && !consume(TokenKind::Word, "SESSION")) return {};
  }
  const bool reset = consume(TokenKind::Word, "RESET");
  if (!reset && !consume(TokenKind::Word, "SET")) return {};
  const auto *parameter = peek();
  if (!parameter) return {};
  if (parameter->kind == TokenKind::Identifier &&
      asciiUpper(parameter->value) == "PLANNER.PARSER.QUOTING_IDENTIFIERS") {
    ++index;
  } else if (!consume(TokenKind::Word, "PLANNER") || !consume(TokenKind::Symbol, ".") ||
             !consume(TokenKind::Word, "PARSER") || !consume(TokenKind::Symbol, ".") ||
             !consume(TokenKind::Word, "QUOTING_IDENTIFIERS")) return {};

  result.command.origin = {start->range.begin, tokens[index - 1].range.end};
  const auto stop = [&](DiagnosticCode code, std::string message, SourceRange range) {
    result.error = Diagnostic{code, range, std::move(message)};
    return result;
  };
  const auto errorRange = [&] {
    if (const auto *token = peek()) return token->range;
    const auto finish = tokens[index - 1].range.end;
    return SourceRange{finish, finish};
  };
  if (featureStatus(c.dialect, c.options, SqlFeature::DrillQuotingOptions) != FeatureStatus::Available)
    return stop(DiagnosticCode::UnsupportedVersion, "identifier quote options require Apache Drill 1.11 or later", parameter->range);
  if (!reset) {
    if (!consume(TokenKind::Symbol, "="))
      return stop(DiagnosticCode::ExpectedToken, "expected '=' after the Apache Drill quote option", errorRange());
    const auto *value = peek();
    if (!value || value->kind != TokenKind::String)
      return stop(DiagnosticCode::ExpectedToken, "expected a quoted Apache Drill identifier delimiter", errorRange());
    if (value->value == "`") result.command.value = DrillIdentifierQuote::Backtick;
    else if (value->value == "\"") result.command.value = DrillIdentifierQuote::DoubleQuote;
    else if (value->value == "[") result.command.value = DrillIdentifierQuote::Bracket;
    else return stop(DiagnosticCode::InvalidQueryShape,
                     "Apache Drill identifier delimiters are a backtick, double quote or left bracket", value->range);
    result.command.origin.end = value->range.end;
    ++index;
  }
  const auto *tail = peek();
  if (tail && tail->kind != TokenKind::End && !(tail->kind == TokenKind::Symbol && tail->value == ";"))
    return stop(DiagnosticCode::ExpectedToken, "unexpected token after the Apache Drill quote option", tail->range);
  result.next = index;
  return result;
}

void DrillParser::pagination(SelectStatement &query) { limitOffset(query, false, false); }

bool DrillParser::createDialectDdl(Statement &statement, DdlSyntax &ddl) {
  if (ddl.object == ObjectKind::Index || ddl.object == ObjectKind::Sequence)
    fail("Apache Drill does not define standalone indexes or sequences");
  if (ddl.object != ObjectKind::Table) return false;
  if (ddl.orReplace || ddl.unlogged || ddl.globalTemporary || ddl.name.size() > 3)
    fail("expected a Drill table or a storage plugin, workspace and table name");
  auto &table = ddl.drillTable.emplace();
  if (at("(")) columnList(ddl.columns);
  if (eat("PARTITION")) {
    expect("BY");
    columnList(table.partitions);
    for (const auto &column : table.partitions) table.partitionOrigins.push_back(column.range);
  }
  expect("AS");
  statement.source = storeQuery(select(false, true));
  return true;
}

std::optional<Statement> DrillParser::dialectStatement() {
  if (auto quoting = parseDrillQuotingChange(context_, tokens_, cursor_, tokens_.size())) {
    if (quoting->error) {
      const auto &error = *quoting->error;
      context_.report(error.code, error.range, error.message);
      throw ParseFailure{};
    }
    cursor_ = quoting->next;
    Statement result;
    result.kind = StatementKind::DrillCommand;
    auto &command = result.drillCommand.emplace();
    command.kind = DrillCommandKind::Quoting;
    command.origin = quoting->command.origin;
    command.quoting = std::move(quoting->command);
    return result;
  }
  if (!at("USE") && !(at("SHOW") && (at("FILES", 1) || at("TABLES", 1) || at("SCHEMAS", 1) || at("DATABASES", 1))))
    return {};
  Statement result;
  result.kind = StatementKind::DrillCommand;
  auto &command = result.drillCommand.emplace();
  command.origin.begin = current().range.begin;
  if (eat("USE")) {
    command.kind = DrillCommandKind::Use;
    command.workspace = qualifiedName();
  } else {
    expect("SHOW");
    if (eat("FILES")) command.kind = DrillCommandKind::ShowFiles;
    else if (eat("TABLES")) command.kind = DrillCommandKind::ShowTables;
    else {
      if (!eat("SCHEMAS")) expect("DATABASES");
      command.kind = DrillCommandKind::ShowSchemas;
    }
    if (command.kind != DrillCommandKind::ShowSchemas && (eat("IN") || eat("FROM")))
      command.workspace = qualifiedName();
    if (command.kind == DrillCommandKind::ShowFiles && (at("LIKE") || at("WHERE")))
      fail("Apache Drill SHOW FILES does not accept a filter");
    if (eat("LIKE")) {
      if (current().kind != TokenKind::String) fail("expected a Drill SHOW LIKE pattern string");
      command.pattern = take().value;
    } else if (eat("WHERE")) {
      result.where = expression();
      requireScalar(result.where);
    }
  }
  if (command.kind == DrillCommandKind::ShowSchemas && (at("FROM") || at("IN")))
    fail("SHOW SCHEMAS and SHOW DATABASES do not select a workspace");
  if (command.workspace.size() > 2)
    fail("expected an Apache Drill storage plugin or plugin.workspace");
  command.origin.end = previous().range.end;
  return result;
}

ExprId DrillParser::postfix(ExprId base) {
  if (!at("[")) return base;
  const auto begin = context_.ast.expression(base).range.begin;
  Expr access{ExprKind::Subscript, {begin, begin}, {}, {}, {base}};
  while (at("[") || at(".")) {
    if (access.value.size() >= context_.options.limits.nesting)
      fail("Drill field access nesting limit exceeded", DiagnosticCode::ResourceLimit);
    if (eat(".")) {
      const auto field = namePart();
      access.operands.push_back(node({ExprKind::String, field.range, context_.ast.identifier(field.identifier), {}, {}}));
    } else {
      expect("[");
      const auto begin = current().range.begin;
      const bool negative = eat("-");
      const auto token = current();
      if (token.kind != TokenKind::Number && (negative || token.kind != TokenKind::String))
        fail("Drill subscripts require a nonnegative integer or a string field key");
      const auto kind = token.kind == TokenKind::String ? ExprKind::String : ExprKind::Number;
      take();
      access.operands.push_back(node({kind, {begin, token.range.end}, negative ? "-" + token.value : token.value, {}, {}}));
      expect("]");
    }
    access.value.push_back(static_cast<char>(SubscriptKind::Index));
  }
  access.range.end = previous().range.end;
  return node(std::move(access));
}

bool DrillParser::customAliasBoundary() const { return at("PARTITION"); }

void DrillParser::validateDialectStatement(const Statement &statement) {
  if (statement.kind == StatementKind::Update || statement.kind == StatementKind::Delete ||
      statement.kind == StatementKind::Merge || statement.kind == StatementKind::Truncate)
    fail("this data modification statement is unavailable in Apache Drill");
}

TableDefinition drillCommandOutput(DrillCommandKind kind) {
  TableDefinition definition;
  definition.name = "__drill_inspection";
  if (kind == DrillCommandKind::Quoting)
    definition.columns = {{"ok", ValueType::Boolean}, {"summary", ValueType::String}};
  if (kind == DrillCommandKind::ShowSchemas) definition.columns = {{"SCHEMA_NAME", ValueType::String}};
  if (kind == DrillCommandKind::ShowTables) {
    definition.columns = {{"TABLE_SCHEMA", ValueType::String}, {"TABLE_NAME", ValueType::String},
        {"TABLE_CATALOG", ValueType::String, {}, false, true}, {"TABLE_TYPE", ValueType::String, {}, false, true},
        {"TABLE_SOURCE", ValueType::String, {}, false, true}, {"LOCATION", ValueType::String, {}, false, true},
        {"NUM_ROWS", ValueType::Integer, {}, false, true}, {"LAST_MODIFIED_TIME", ValueType::Unknown, {}, false, true}};
  }
  if (kind == DrillCommandKind::ShowFiles)
    definition.columns = {{"name", ValueType::String}, {"isDirectory", ValueType::Boolean},
        {"isFile", ValueType::Boolean}, {"length", ValueType::Integer}, {"owner", ValueType::String},
        {"group", ValueType::String}, {"permissions", ValueType::String}, {"accessTime", ValueType::Unknown},
        {"modificationTime", ValueType::Unknown}};
  return definition;
}

void validateDrillCtas(Compilation &c, const ModelStatement &query, const TableDefinition &shape) {
  const auto &ddl = *query.ddl;
  const auto &table = *ddl.drillTable;
  std::set<std::string> aliases;
  for (const auto &column : ddl.columns) {
    checkStop(c);
    if (!aliases.insert(asciiUpper(column)).second)
      c.report(DiagnosticCode::DuplicateAlias, query.origin, "duplicate Drill CTAS output name: " + column);
  }
  if (ddl.columns.empty())
    for (const auto &column : shape.columns)
      if (!column.name.empty() && !aliases.insert(asciiUpper(column.name)).second)
        c.report(DiagnosticCode::DuplicateAlias, query.origin, "ambiguous Drill CTAS output name: " + column.name);
  for (std::size_t i = 0; i < table.partitions.size(); ++i) {
    checkStop(c);
    const auto &column = table.partitions[i];
    const auto key = asciiUpper(column);
    const auto origin = table.partitionOrigins[i];
    if ((!ddl.columns.empty() || shape.complete) && !aliases.count(key))
      c.report(DiagnosticCode::UnknownColumn, origin, "Drill PARTITION BY column is absent from the query output: " + column);
  }
}
} // namespace navidog::sql::compiler
