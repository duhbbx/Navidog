#pragma once

#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {
std::string_view cockroachExplainModeName(CockroachExplainMode);
std::vector<std::string_view> cockroachExplainFlagNames(const CockroachExplain &);
std::string_view cockroachExplainError(const CockroachExplain &);
} // namespace navidog::sql::compiler
