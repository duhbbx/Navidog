#include "frontends.hpp"
#include "../mysql_ndb.hpp"

#include <algorithm>

namespace navidog::sql::compiler {
bool MySqlNdbParser::alterDialectTableOption(DdlSyntax &ddl) {
  return mysqlEngineOrCommentOption(ddl);
}

void MySqlNdbParser::finishDialectStatement(Statement &statement) {
  if (!statement.ddl || statement.ddl->object != ObjectKind::Table ||
      !mysqlNdbEngine(statement.ddl->engine) ||
      (statement.kind != StatementKind::Create && statement.kind != StatementKind::Alter)) return;
  auto &ddl = *statement.ddl;
  const auto diagnose = [&](SourceRange origin, const char *message) {
    if (message && analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
      analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, origin, message});
  };
  auto [table, problem] = readMySqlNdbTableOptions(ddl.tableComment, ddl.tableCommentOrigin,
      ddl.partition && ddl.partition->method != PartitionMethod::Key);
  ddl.mysqlNdbTable = std::move(table);
  diagnose(ddl.tableCommentOrigin, problem);
  const auto readColumn = [&](auto &column) {
    checkStop(context_);
    if (!column.comment || column.type.name.empty()) return;
    const auto type = context_.ast.identifier(column.type.name.back().identifier);
    auto [blob, error] = readMySqlNdbBlobOptions(*column.comment, column.commentOrigin, type);
    column.mysqlNdbBlob = std::move(blob);
    diagnose(column.commentOrigin, error);
  };
  for (auto &column : ddl.definitions) readColumn(column);
  for (auto &action : ddl.actions)
    if (action.column) readColumn(*action.column);
}
} // namespace navidog::sql::compiler
