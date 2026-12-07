#pragma once
#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {
bool sqlServerSystemRegister(std::string_view);
std::string_view sqlServerScalarOperatorName(SqlServerScalarOperator);
std::optional<SqlServerScalarOperator> sqlServerScalarOperator(std::string_view);
std::optional<std::size_t> sqlServerScalarIndex(const NameResolutionContext &, std::string_view);
bool sqlServerScalarNameEquals(const NameResolutionContext &, std::string_view, std::string_view);
} // namespace quesail::sql::compiler
