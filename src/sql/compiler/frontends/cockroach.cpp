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
} // namespace navidog::sql::compiler
