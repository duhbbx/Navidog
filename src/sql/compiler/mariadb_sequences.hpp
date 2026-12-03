#pragma once

#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {
void validateMariaDbSequenceOptions(Compilation &, const ModelStatement &);
SqlType mariaDbSequenceResultType(const LanguageOptions &, std::optional<bool> storageUnsigned = {});
}
