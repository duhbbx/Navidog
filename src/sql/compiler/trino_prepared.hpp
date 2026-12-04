#pragma once

#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {

struct TrinoImmediateAnalysis {
  std::size_t argumentCount = 0;
  bool preservesScope = false;
};

std::optional<TrinoImmediateAnalysis> analyzeTrinoImmediate(
    Compilation &, const ModelExpression &literal);

} // namespace navidog::sql::compiler
