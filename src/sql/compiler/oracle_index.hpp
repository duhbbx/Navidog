#pragma once

#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {
void validateOracleIndex(Compilation &, const ModelStatement &);
}
