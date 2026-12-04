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
bool CockroachParser::setTransactionCharacteristicsAhead() const {
  return at("SET") && at("TRANSACTION", 1);
}
void CockroachParser::noteTransactionOptions(const TransactionSyntax &control) {
  if (!completionNameAhead()) return;
  auto &site = *nameCompletionProbe_;
  site.cockroachTransactionOptions = true;
  site.keywords.clear();
  if (control.isolation == TransactionIsolation::Default) site.keywords.emplace_back("ISOLATION LEVEL");
  if (control.access == TransactionAccess::Default) {
    site.keywords.emplace_back("READ ONLY");
    if (!control.cockroachTimestamp) site.keywords.emplace_back("READ WRITE");
  }
  if (control.cockroachPriority == TransactionPriority::Default) site.keywords.emplace_back("PRIORITY");
  if (!control.cockroachTimestamp && control.access != TransactionAccess::ReadWrite)
    site.keywords.emplace_back("AS OF SYSTEM TIME");
}
bool CockroachParser::dialectTransactionCharacteristic(TransactionSyntax &control) {
  if (at("AS")) {
    if (control.cockroachTimestamp)
      fail("AS OF SYSTEM TIME specified more than once");
    control.cockroachSnapshotOrigin.begin = current().range.begin;
    control.cockroachTimestamp = historicalTimestamp();
    control.cockroachSnapshotOrigin.end = previous().range.end;
    return true;
  }
  if (!eat("PRIORITY")) return false;
  if (control.cockroachPriority != TransactionPriority::Default)
    fail("transaction priority specified more than once");
  if (completionNameAhead()) {
    nameCompletionProbe_->cockroachTransactionOptions = true;
    nameCompletionProbe_->keywords = {"LOW", "NORMAL", "HIGH"};
  }
  if (eat("LOW")) control.cockroachPriority = TransactionPriority::Low;
  else if (eat("HIGH")) control.cockroachPriority = TransactionPriority::High;
  else {
    expect("NORMAL");
    control.cockroachPriority = TransactionPriority::Normal;
  }
  return true;
}
ExprId CockroachParser::historicalTimestamp() {
  const auto note = [&](const char *suffix) {
    if (completionNameAhead()) {
      nameCompletionProbe_->cockroachTransactionOptions = true;
      nameCompletionProbe_->keywords = {suffix};
    }
  };
  expect("AS");
  note("OF SYSTEM TIME");
  expect("OF");
  note("SYSTEM TIME");
  expect("SYSTEM");
  note("TIME");
  expect("TIME");
  const auto value = expression();
  requireScalar(value);
  return value;
}
void CockroachParser::historicalReadClause(SelectStatement &query) {
  if (!query.tables.empty() && historicalReadAhead())
    query.systemTime = historicalTimestamp();
}
} // namespace navidog::sql::compiler
