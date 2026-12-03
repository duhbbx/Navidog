#pragma once

#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {
void validateOracleIndex(Compilation &, const ModelStatement &);
}
