#pragma once

#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {
void validateMariaDbSequenceOptions(Compilation &, const ModelStatement &);
SqlType mariaDbSequenceResultType(const LanguageOptions &, std::optional<bool> storageUnsigned = {});
}
