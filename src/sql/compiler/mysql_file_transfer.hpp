#pragma once
#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {
std::string_view mySqlFileDelimiterName(MySqlFileDelimiterKind);
bool mySqlLineDelimiter(MySqlFileDelimiterKind);
} // namespace navidog::sql::compiler
