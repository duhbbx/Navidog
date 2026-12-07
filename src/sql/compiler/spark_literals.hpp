#pragma once

#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {

std::size_t sparkNumericSuffix(std::string_view tail, bool integral, bool hive);
TypeResolution sparkNumericType(std::string_view spelling, bool hive);

} // namespace quesail::sql::compiler
