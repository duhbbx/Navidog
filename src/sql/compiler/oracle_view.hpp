#pragma once

#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {
void retainOracleViewBindingDiagnostics(Compilation &, ModelDdl &, std::size_t first);
void validateOracleViewSource(Compilation &, const ModelDdl &, const ModelStatement &);
void validateOracleViewWrite(Compilation &, const ModelStatement &);
}
