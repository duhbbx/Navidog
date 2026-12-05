#pragma once

#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {

std::size_t sparkNumericSuffix(std::string_view tail, bool integral, bool hive);
TypeResolution sparkNumericType(std::string_view spelling, bool hive);

} // namespace navidog::sql::compiler
