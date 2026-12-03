#include "frontends.hpp"
#include "navidog/sql/compiler/dialect_features.hpp"

namespace navidog::sql::compiler {
Parser::DmlGrammar CockroachParser::dmlGrammar() const {
  auto grammar = PostgreSQLParser::dmlGrammar();
  const DialectProfile profile{context_.dialect, context_.options.extension};
  grammar.cockroachUpsert = hasFeatureGrammar(profile, SqlFeature::CockroachUpsert);
  grammar.returningNothing = hasFeatureGrammar(profile, SqlFeature::CockroachReturningNothing);
  return grammar;
}
bool CockroachParser::historicalReadAhead() const {
  return at("AS") && at("OF", 1) && at("SYSTEM", 2);
}
void CockroachParser::lockingRead(SelectStatement &query) {
  if (query.systemTime && at("FOR") && !at("READ", 1))
    fail("AS OF SYSTEM TIME is read-only and does not accept locking reads", DiagnosticCode::InvalidQueryShape);
  PostgreSQLParser::lockingRead(query);
}
void CockroachParser::historicalReadClause(SelectStatement &query) {
  if (query.tables.empty() || !historicalReadAhead()) return;
  take();
  take();
  expect("SYSTEM");
  expect("TIME");
  query.systemTime = expression();
  requireScalar(query.systemTime);
}
} // namespace navidog::sql::compiler
