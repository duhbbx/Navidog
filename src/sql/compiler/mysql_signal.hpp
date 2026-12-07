#pragma once
#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {
void validateMySqlSignal(Compilation &, const ModelStatement &);
} // namespace quesail::sql::compiler
