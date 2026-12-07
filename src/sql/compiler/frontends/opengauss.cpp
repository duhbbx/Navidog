#include "frontends.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"

namespace quesail::sql::compiler {
Parser::DmlGrammar OpenGaussParser::dmlGrammar() const {
  auto grammar = PostgreSQLParser::dmlGrammar();
  grammar.openGaussDuplicateKey = featureStatus(context_.dialect, context_.options, SqlFeature::OpenGaussDuplicateKey) ==
                                 FeatureStatus::Available;
  grammar.conflict = featureStatus(context_.dialect, context_.options, SqlFeature::OpenGaussOnConflict) ==
                     FeatureStatus::Available;
  return grammar;
}
} // namespace quesail::sql::compiler
