#pragma once

#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {

struct TrinoImmediateAnalysis {
  std::size_t argumentCount = 0;
  bool preservesScope = false;
};

std::optional<TrinoImmediateAnalysis> analyzeTrinoImmediate(
    Compilation &, const ModelExpression &literal);

} // namespace quesail::sql::compiler
