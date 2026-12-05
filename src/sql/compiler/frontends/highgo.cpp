#include "frontends.hpp"

namespace navidog::sql::compiler {

std::optional<Statement> HighGoMySqlParser::dialectStatement() {
  if (!eat("USE")) return {};
  Statement statement;
  statement.kind = StatementKind::UseSchema;
  const auto schema = referencedName(NameCompletionKind::Schema);
  if (schema.size() != 1) fail("HighGo USE requires one schema name");
  statement.useSchema = schema.front();
  return statement;
}

void HighGoMySqlParser::validateDialectStatement(const Statement &statement) {
  if (statement.kind != StatementKind::Create || !statement.ddl ||
      (statement.ddl->object != ObjectKind::Table && statement.ddl->object != ObjectKind::Index)) return;
  if (const auto &version = context_.options.nativeProductVersion; version && !version->couldMeet(9, 0, 5)) {
    context_.report(DiagnosticCode::UnsupportedVersion, statement.range,
                    "HighGo MySQL-compatible CREATE TABLE and CREATE INDEX require V9.0.5 or later");
    throw ParseFailure{};
  }
}
} // namespace navidog::sql::compiler
