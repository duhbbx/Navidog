#pragma once
#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {
std::string_view sqlServerIndexActionName(SqlServerIndexAction);
std::string_view sqlServerIndexOptionName(SqlServerIndexOptionKind);
std::string_view sqlServerIndexCompressionName(SqlServerIndexCompression);
std::string_view sqlServerIndexWaitAbortName(SqlServerIndexWaitAbort);
} // namespace navidog::sql::compiler
