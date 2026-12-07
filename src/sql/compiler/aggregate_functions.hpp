#pragma once
#include "quesail/sql/compiler/operator_catalog.hpp"
namespace quesail::sql::compiler {
inline bool builtinAggregate(const ModelExpression &e,Dialect dialect) {
  return callKind(e,dialect)==RoutineKind::Aggregate;
}
} // namespace quesail::sql::compiler
