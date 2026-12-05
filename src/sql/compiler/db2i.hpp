#pragma once

#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {

void validateDb2iRecordNumbers(Compilation &);
void validateDb2iNames(Compilation &, const DdlSyntax &, const ModelDdl &);

} // namespace navidog::sql::compiler
