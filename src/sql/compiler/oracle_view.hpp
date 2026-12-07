#pragma once

#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {
void retainOracleViewBindingDiagnostics(Compilation &, ModelDdl &, std::size_t first);
void validateOracleViewSource(Compilation &, const ModelDdl &, const ModelStatement &);
void validateOracleViewWrite(Compilation &, const ModelStatement &);
}
