#pragma once
#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {
std::string_view sqlServerIndexActionName(SqlServerIndexAction);
std::string_view sqlServerIndexOptionName(SqlServerIndexOptionKind);
std::string_view sqlServerIndexCompressionName(SqlServerIndexCompression);
std::string_view sqlServerIndexWaitAbortName(SqlServerIndexWaitAbort);
} // namespace quesail::sql::compiler
