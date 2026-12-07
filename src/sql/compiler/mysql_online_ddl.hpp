#pragma once

#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {

std::string_view mysqlAlterAlgorithmName(MySqlAlterAlgorithm);
std::string_view mysqlAlterLockName(MySqlAlterLock);
std::optional<Diagnostic> mysqlAlterDirectiveError(Dialect, const LanguageOptions &,
    const std::vector<MySqlAlterDirective> &);
std::optional<Diagnostic> tiDbIndexAlgorithmError(const ModelDdl &);

} // namespace quesail::sql::compiler
