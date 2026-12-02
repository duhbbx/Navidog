#include "parser.hpp"

namespace navidog::sql::compiler {
TableSource Parser::postgresJsonTableSource() {
  using Site = PostgresJsonCompletion;
  if (!context_.options.postgresAtLeast(17))
    fail("JSON_TABLE requires PostgreSQL 17 or later", DiagnosticCode::UnsupportedVersion);
  auto syntax = std::make_shared<PostgresJsonTableSyntax>();
  const auto function = take();
  expect("(");
  syntax->document = expression();
  requireScalar(syntax->document);
  notePostgresJson(Site::AfterDocument, {"FORMAT JSON"});
  syntax->format = postgresJsonFormat();
  expect(",");
  notePostgresJson(Site::TablePath);
  const auto path = expression();
  const auto &literal = context_.ast.expression(path);
  if (literal.kind != ExprKind::String) {
    context_.report(DiagnosticCode::InvalidQueryShape, literal.range,
                    "PostgreSQL JSON_TABLE row paths must be SQL string constants");
    throw ParseFailure{};
  }
  syntax->path = literal.value;
  notePostgresJson(Site::Clauses, {"AS", "PASSING", "COLUMNS"});
  if (eat("AS")) {
    notePostgresJson(Site::PassingName);
    syntax->pathName = namePart();
    notePostgresJson(Site::Clauses, {"PASSING", "COLUMNS"});
  }
  if (eat("PASSING")) {
    do {
      if (syntax->passing.size() >= context_.options.limits.columnsPerQuery)
        fail("JSON_TABLE PASSING argument limit exceeded", DiagnosticCode::ResourceLimit);
      const auto value = expression();
      requireScalar(value);
      notePostgresJson(Site::Clauses, {"FORMAT JSON", "AS"});
      const auto format = postgresJsonFormat();
      expect("AS");
      notePostgresJson(Site::PassingName);
      syntax->passing.push_back({{namePart(true), format}, value});
    } while (eat(","));
    notePostgresJson(Site::Clauses, {"COLUMNS"});
  }
  std::size_t count = 0;
  syntax->columns = postgresJsonTableColumns(count);
  notePostgresJson(Site::Clauses, {"ERROR ON ERROR", "EMPTY ARRAY ON ERROR"});
  if (postgresJsonBehaviorAhead()) {
    syntax->onError = postgresJsonBehavior();
    expect("ON");
    notePostgresJson(Site::ResponseEvent, {"ERROR"});
    expect("ERROR");
  }
  expect(")");
  if (at("WITH") && at("ORDINALITY", 1))
    fail("use FOR ORDINALITY in JSON_TABLE's COLUMNS list");
  TableSource table;
  table.name = {{context_.ast.intern("json_table"), false, function.range}};
  table.alias = alias(true);
  if (table.alias && at("(")) columnList(table.columnAliases);
  table.postgresJsonTable = std::move(syntax);
  table.range = {function.range.begin, previous().range.end};
  return table;
}

std::vector<BasicPostgresJsonTableColumn<NamePart, QualifiedName>>
Parser::postgresJsonTableColumns(std::size_t &count) {
  using Site = PostgresJsonCompletion;
  using Response = PostgresJsonResponse;
  using Kind = JsonTableColumnKind;
  using Wrapper = PostgresJsonWrapper;
  if (depth_ >= context_.options.limits.nesting)
    fail("JSON_TABLE column nesting exceeds the limit", DiagnosticCode::ResourceLimit);
  struct Depth {
    std::size_t &value;
    explicit Depth(std::size_t &depth) : value(depth) { ++value; }
    ~Depth() { --value; }
  } depth(depth_);
  const auto pathLiteral = [&](bool optionalKeyword = false) {
    if (optionalKeyword) notePostgresJson(Site::TablePath, {"PATH"});
    else notePostgresJson(Site::TablePath);
    if (current().kind != TokenKind::String) fail("JSON_TABLE column and nested paths require a SQL string literal");
    return take().value;
  };
  expect("COLUMNS");
  expect("(");
  std::vector<BasicPostgresJsonTableColumn<NamePart, QualifiedName>> columns;
  do {
    if (++count > context_.options.limits.columnsPerQuery)
      fail("JSON_TABLE column count exceeds the limit", DiagnosticCode::ResourceLimit);
    syntaxNode();
    auto &column = columns.emplace_back();
    column.origin.begin = current().range.begin;
    notePostgresJson(Site::TableColumn, {"NESTED PATH"});
    if (at("NESTED") && (at("PATH", 1) ||
        tokens_.at(std::min(cursor_ + 1, tokens_.size() - 1)).kind == TokenKind::String ||
        (nameCompletionProbe_ && tokens_.at(std::min(cursor_ + 1, tokens_.size() - 1)).range.begin ==
                                nameCompletionProbe_->offset))) {
      take();
      column.kind = Kind::Nested;
      const bool hasPath = eat("PATH");
      column.path = pathLiteral(!hasPath);
      notePostgresJson(Site::Clauses, {"AS", "COLUMNS"});
      if (eat("AS")) {
        notePostgresJson(Site::PassingName);
        column.pathName = namePart();
        notePostgresJson(Site::Clauses, {"COLUMNS"});
      }
      column.children = postgresJsonTableColumns(count);
    } else {
      column.name = namePart();
      notePostgresJson(Site::TableColumnType, {"FOR ORDINALITY"});
      if (eat("FOR")) {
        notePostgresJson(Site::Clauses, {"ORDINALITY"});
        expect("ORDINALITY");
        column.kind = Kind::Ordinality;
      } else {
        column.type = typeSpec();
        notePostgresJson(Site::Clauses, {"EXISTS", "FORMAT JSON", "PATH", "WITH CONDITIONAL WRAPPER",
                                        "WITHOUT WRAPPER", "KEEP QUOTES", "OMIT QUOTES",
                                        "NULL ON EMPTY", "ERROR ON ERROR"});
        column.kind = eat("EXISTS") ? Kind::Exists : Kind::Path;
        const bool exists = column.kind == Kind::Exists;
        if (!exists) column.format = postgresJsonFormat();
        if (exists) notePostgresJson(Site::Clauses, {"PATH", "ERROR ON ERROR", "TRUE ON ERROR",
                                                      "FALSE ON ERROR", "UNKNOWN ON ERROR"});
        if (eat("PATH")) column.path = pathLiteral();
        if (!exists) {
          if (column.path || column.format != PostgresJsonFormat::Default)
            notePostgresJson(Site::Clauses, {"WITH CONDITIONAL WRAPPER", "WITH UNCONDITIONAL WRAPPER",
                                            "WITHOUT WRAPPER", "KEEP QUOTES", "OMIT QUOTES",
                                            "NULL ON EMPTY", "ERROR ON ERROR", "DEFAULT"});
          column.wrapper = postgresJsonWrapper();
          if (column.wrapper == Wrapper::Without)
            notePostgresJson(Site::Clauses, {"KEEP QUOTES", "OMIT QUOTES", "NULL ON EMPTY", "ERROR ON ERROR", "DEFAULT"});
          column.quotes = postgresJsonQuotes();
        } else if (column.path) {
          notePostgresJson(Site::Clauses, {"ERROR ON ERROR", "TRUE ON ERROR", "FALSE ON ERROR", "UNKNOWN ON ERROR"});
        }
        while (postgresJsonBehaviorAhead()) {
          auto behavior = postgresJsonBehavior();
          expect("ON");
          if (!exists && column.onEmpty.response == Response::Unspecified &&
              column.onError.response == Response::Unspecified)
            notePostgresJson(Site::ResponseEvent, {"EMPTY", "ERROR"});
          else
            notePostgresJson(Site::ResponseEvent, {"ERROR"});
          if (!exists && eat("EMPTY")) {
            if (column.onEmpty.response != Response::Unspecified || column.onError.response != Response::Unspecified)
              fail("JSON_TABLE ON EMPTY must appear once before ON ERROR");
            column.onEmpty = behavior;
            notePostgresJson(Site::Clauses, {"NULL ON ERROR", "ERROR ON ERROR", "DEFAULT"});
          } else {
            expect("ERROR");
            if (column.onError.response != Response::Unspecified)
              fail("JSON_TABLE ON ERROR may appear only once");
            column.onError = behavior;
          }
        }
      }
    }
    column.origin.end = previous().range.end;
  } while (eat(","));
  expect(")");
  return columns;
}
} // namespace navidog::sql::compiler
