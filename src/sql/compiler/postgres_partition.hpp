#pragma once

#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {
void validatePgPartition(Compilation &, const ModelStatement &);
void validatePgPartitionLink(Compilation &, const ModelStatement &, const CatalogSnapshot *);
}
