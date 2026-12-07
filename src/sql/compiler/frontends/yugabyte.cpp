#include "frontends.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"

namespace quesail::sql::compiler {
bool YugabyteParser::dialectExplainAhead() const {
  return at("EXPLAIN") && hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::YugabyteExplain);
}
Statement YugabyteParser::dialectExplain() {
  return postgresExplain();
}
} // namespace quesail::sql::compiler
