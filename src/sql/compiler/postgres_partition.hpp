#pragma once

#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {
void validatePgPartition(Compilation &, const ModelStatement &);
void validatePgPartitionLink(Compilation &, const ModelStatement &, const CatalogSnapshot *);
}
