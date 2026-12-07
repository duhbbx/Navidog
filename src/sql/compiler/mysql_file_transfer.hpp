#pragma once
#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {
std::string_view mySqlFileDelimiterName(MySqlFileDelimiterKind);
bool mySqlLineDelimiter(MySqlFileDelimiterKind);
} // namespace quesail::sql::compiler
