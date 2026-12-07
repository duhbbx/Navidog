#include "mysql_file_transfer.hpp"
#include "mysql_variables.hpp"
#include "parser.hpp"
#include <charconv>

namespace quesail::sql::compiler {
std::string_view mySqlFileDelimiterName(MySqlFileDelimiterKind kind) {
  switch (kind) {
  case MySqlFileDelimiterKind::FieldTerminated:
  case MySqlFileDelimiterKind::LineTerminated: return "TERMINATED BY";
  case MySqlFileDelimiterKind::FieldEnclosed: return "ENCLOSED BY";
  case MySqlFileDelimiterKind::FieldOptionallyEnclosed: return "OPTIONALLY ENCLOSED BY";
  case MySqlFileDelimiterKind::FieldEscaped: return "ESCAPED BY";
  case MySqlFileDelimiterKind::LineStarting: return "STARTING BY";
  }
  return {};
}
bool mySqlLineDelimiter(MySqlFileDelimiterKind kind) {
  return kind == MySqlFileDelimiterKind::LineStarting || kind == MySqlFileDelimiterKind::LineTerminated;
}
MySqlFileFormat Parser::mysqlFileFormat() {
  using Kind = MySqlFileDelimiterKind;
  MySqlFileFormat format;
  if (eat("CHARACTER")) {
    expect("SET");
    if (at("DEFAULT") || (current().kind != TokenKind::Word &&
        current().kind != TokenKind::Identifier && current().kind != TokenKind::String))
      fail("expected a named MySQL file character set");
    format.characterSet = take().value;
  }
  const auto delimiter = [&](Kind kind, std::size_t begin) {
    if (format.delimiters.size() >= context_.options.limits.columnsPerQuery)
      fail("MySQL file delimiters exceed the list limit", DiagnosticCode::ResourceLimit);
    expect("BY");
    if (current().kind != TokenKind::String) fail("expected a MySQL file delimiter string");
    if ((kind == Kind::FieldEscaped || kind == Kind::FieldEnclosed || kind == Kind::FieldOptionallyEnclosed) &&
        current().value.size() > 1)
      fail("file enclosure and escape characters must have at most one byte", DiagnosticCode::InvalidQueryShape);
    auto value = take();
    format.delimiters.push_back({kind, std::move(value.value), {begin, value.range.end}});
  };
  if (eat("FIELDS") || eat("COLUMNS")) {
    do {
      const auto begin = current().range.begin;
      if (eat("TERMINATED")) delimiter(Kind::FieldTerminated, begin);
      else if (eat("ESCAPED")) delimiter(Kind::FieldEscaped, begin);
      else {
        const bool optional = eat("OPTIONALLY");
        expect("ENCLOSED");
        delimiter(optional ? Kind::FieldOptionallyEnclosed : Kind::FieldEnclosed, begin);
      }
    } while (at("TERMINATED") || at("ESCAPED") || at("OPTIONALLY") || at("ENCLOSED"));
  }
  if (eat("LINES")) {
    do {
      const auto begin = current().range.begin;
      if (eat("STARTING")) delimiter(Kind::LineStarting, begin);
      else {
        expect("TERMINATED");
        delimiter(Kind::LineTerminated, begin);
      }
    } while (at("STARTING") || at("TERMINATED"));
  }
  return format;
}
bool Parser::mysqlFileOutputAhead() const {
  return context_.dialect == Dialect::MySQL && context_.options.extension == SqlExtension::None &&
      at("INTO") && (at("OUTFILE", 1) || at("DUMPFILE", 1));
}
bool Parser::mySqlSelectIntoAhead() const {
  return context_.dialect == Dialect::MySQL && context_.options.extension == SqlExtension::None && at("INTO");
}
MySqlIntoPlacement Parser::mySqlSelectDestination(SelectStatement &query, MySqlIntoPlacement placement) {
  if (query.mysqlSelectInto || query.mysqlFileOutput)
    fail("a result can have only one INTO destination", DiagnosticCode::InvalidQueryShape);
  if ((query.valuesQuery || query.tableQuery != TableQuerySyntax::None) &&
      !context_.options.mySqlAtLeast(8, 0, 19))
    fail("MySQL TABLE and VALUES require MySQL 8.0.19 or later", DiagnosticCode::UnsupportedVersion);
  if (mysqlFileOutputAhead()) {
    mysqlSelectFileOutput(query, placement);
    return query.mysqlFileOutput->placement;
  }
  auto into = std::make_shared<MySqlSelectInto>();
  into->origin.begin = take().range.begin;
  do {
    if (into->targets.size() >= context_.options.limits.columnsPerQuery)
      fail("SELECT INTO target count exceeds the column limit", DiagnosticCode::ResourceLimit);
    if (completionNameAhead()) nameCompletionProbe_->mySqlSelectIntoTarget = true;
    syntaxNode();
    MySqlSelectInto::Target target;
    target.origin = current().range;
    if (current().kind == TokenKind::Variable && isCanonicalMySqlUserVariable(current().value)) {
      target.userVariable = true;
      target.name = take().value;
    } else {
      const auto name = namePart();
      target.name = canonicalIdentifier(context_.dialect, context_.ast.identifier(name.identifier), name.quoted);
    }
    into->targets.push_back(std::move(target));
  } while (eat(","));
  if (placement == MySqlIntoPlacement::Trailing && (at("FOR") || at("LOCK")))
    placement = MySqlIntoPlacement::BeforeLock;
  into->placement = placement;
  into->origin.end = previous().range.end;
  query.mysqlSelectInto = std::move(into);
  return placement;
}
void Parser::mysqlSelectFileOutput(SelectStatement &query, MySqlFileOutputPlacement placement) {
  if (query.mysqlFileOutput) fail("SELECT accepts only one file output clause");
  auto output = std::make_shared<MySqlFileOutput>();
  output->placement = placement;
  output->origin.begin = current().range.begin;
  expect("INTO");
  output->dumpFile = eat("DUMPFILE");
  if (!output->dumpFile) expect("OUTFILE");
  if (current().kind != TokenKind::String)
    fail("SELECT INTO file output requires a string path");
  output->filePath = take().value;
  if (!output->dumpFile) output->format = mysqlFileFormat();
  if (placement == MySqlFileOutputPlacement::Trailing && (at("FOR") || at("LOCK")))
    output->placement = MySqlFileOutputPlacement::BeforeLock;
  output->origin.end = previous().range.end;
  query.mysqlFileOutput = std::move(output);
}
Statement Parser::mysqlLoadStatement() {
  expect("LOAD");
  expect("DATA");
  Statement statement;
  statement.kind = StatementKind::MySqlLoadData;
  auto load = std::make_shared<MySqlLoadData>();
  if (eat("LOW_PRIORITY")) load->priority = MySqlLoadPriority::Low;
  else if (eat("CONCURRENT")) load->priority = MySqlLoadPriority::Concurrent;
  load->local = eat("LOCAL");
  expect("INFILE");
  if (current().kind != TokenKind::String) fail("LOAD DATA INFILE requires a string path");
  auto path = take();
  load->filePath = std::move(path.value);
  load->fileOrigin = path.range;
  if (eat("REPLACE")) load->duplicates = MySqlLoadDuplicates::Replace;
  else if (eat("IGNORE")) load->duplicates = MySqlLoadDuplicates::Ignore;
  expect("INTO");
  expect("TABLE");
  auto &target = statement.target.emplace();
  target.range.begin = current().range.begin;
  target.name = referencedName(NameCompletionKind::Table);
  if (target.name.size() > 2) fail("LOAD DATA uses a table name with an optional database");
  mysqlPartitionSelection(target);
  target.range.end = previous().range.end;
  load->format = mysqlFileFormat();
  if (eat("IGNORE")) {
    std::uint64_t count = 0;
    const auto &token = current();
    const auto end = token.value.data() + token.value.size();
    const auto result = std::from_chars(token.value.data(), end, count);
    if (token.kind != TokenKind::Number || result.ec != std::errc{} || result.ptr != end)
      fail("LOAD DATA IGNORE requires an unsigned row count");
    take();
    if (!eat("ROWS")) expect("LINES");
    load->skipRows = count;
  }
  if (eat("(")) {
    auto &fields = load->inputFields.emplace();
    if (!eat(")")) {
      do {
        if (fields.size() >= context_.options.limits.columnsPerQuery)
          fail("LOAD DATA input fields exceed the list limit", DiagnosticCode::ResourceLimit);
        MySqlLoadField field;
        if (current().kind == TokenKind::Variable) {
          if (current().value.size() < 2 || current().value[1] == '@')
            fail("LOAD DATA input fields require a column or user variable");
          field.userVariable = take().value;
        } else {
          noteTableColumn(target.name);
          field.column = statement.columns.size();
          statement.columns.push_back(namePart());
        }
        fields.push_back(std::move(field));
      } while (eat(","));
      expect(")");
    }
  }
  if (eat("SET")) assignments(statement.assignments, false, &target);
  statement.mysqlLoadData = std::move(load);
  return statement;
}
} // namespace quesail::sql::compiler
