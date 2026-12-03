#pragma once

#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {

std::string_view mysqlAlterAlgorithmName(MySqlAlterAlgorithm);
std::string_view mysqlAlterLockName(MySqlAlterLock);
std::optional<Diagnostic> mysqlAlterDirectiveError(Dialect, const LanguageOptions &,
    const std::vector<MySqlAlterDirective> &);
std::optional<Diagnostic> tiDbIndexAlgorithmError(const ModelDdl &);

} // namespace navidog::sql::compiler
