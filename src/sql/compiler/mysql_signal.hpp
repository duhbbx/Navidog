#pragma once
#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {
void validateMySqlSignal(Compilation &, const ModelStatement &);
} // namespace navidog::sql::compiler
