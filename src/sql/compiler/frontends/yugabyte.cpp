#include "frontends.hpp"
#include "navidog/sql/compiler/dialect_features.hpp"

namespace navidog::sql::compiler {
bool YugabyteParser::dialectExplainAhead() const {
  return at("EXPLAIN") && hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::YugabyteExplain);
}
Statement YugabyteParser::dialectExplain() {
  return postgresExplain();
}
} // namespace navidog::sql::compiler
