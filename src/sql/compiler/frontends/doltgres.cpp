#include "frontends.hpp"

namespace navidog::sql::compiler {
bool DoltgresParser::sessionStatementAhead() const {
  if (at("SHOW") && (at("TABLES", 1) || (at("CREATE", 1) && at("TABLE", 2)))) return false;
  return PostgreSQLParser::sessionStatementAhead();
}

DoltTableRevision DoltgresParser::revision() {
  const auto begin = current().range.begin;
  expect("AS");
  expect("OF");
  const bool explicitTime = eat("SYSTEM");
  if (explicitTime) expect("TIME");
  const auto &token = current();
  const bool temporal = at("TIMESTAMP") || at("DATE") || at("CURRENT_TIMESTAMP") ||
                        at("CURRENT_DATE") || at("LOCALTIMESTAMP");
  const bool function = (token.kind == TokenKind::Word || token.kind == TokenKind::Identifier) && at("(", 1);
  if (token.kind != TokenKind::String && !temporal && !function)
    fail("Doltgres AS OF requires a revision string or a temporal expression");
  const auto value = expression();
  requireScalar(value);
  return {value, {begin, previous().range.end}, false, explicitTime};
}

void DoltgresParser::tableRevision(TableSource &source, bool readable) {
  if (!at("AS") || !at("OF", 1)) return;
  if (!readable) fail("Doltgres history is read-only", DiagnosticCode::InvalidQueryShape);
  source.doltRevision = revision();
}

Statement DoltgresParser::inspectionStatement() {
  const bool describe = at("DESCRIBE") || at("DESC");
  const bool tableList = at("SHOW") && at("TABLES", 1);
  const bool definition = at("SHOW") && at("CREATE", 1) && at("TABLE", 2);
  if (!describe && !tableList && !definition) return PostgreSQLParser::inspectionStatement();
  Statement query;
  query.kind = StatementKind::Inspect;
  auto &inspection = query.inspection.emplace();
  take();
  if (describe) {
    inspection.kind = InspectionKind::Describe;
    inspection.target = referencedName(NameCompletionKind::Table);
    if (at("AS") && at("OF", 1)) inspection.doltRevision = revision();
  } else if (tableList) {
    expect("TABLES");
    inspection.kind = InspectionKind::Tables;
  } else {
    expect("CREATE");
    expect("TABLE");
    inspection.kind = InspectionKind::CreateDefinition;
    inspection.target = referencedName(NameCompletionKind::Table);
  }
  return query;
}
} // namespace navidog::sql::compiler
