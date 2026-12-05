#pragma once
#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {
bool mysqlNdbEngine(std::string_view name);
void validateMySqlNdbDdl(Compilation &, ModelStatement &, const CatalogSnapshot &);
} // namespace navidog::sql::compiler
