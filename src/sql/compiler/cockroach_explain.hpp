#pragma once

#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {
std::string_view cockroachExplainModeName(CockroachExplainMode);
std::vector<std::string_view> cockroachExplainFlagNames(const CockroachExplain &);
std::string_view cockroachExplainError(const CockroachExplain &);
} // namespace quesail::sql::compiler
