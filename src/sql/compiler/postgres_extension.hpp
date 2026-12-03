#pragma once
#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {
bool postgresExtensionMembershipOnly(PgExtensionAction);
void validatePostgresExtension(Compilation &, const ModelStatement &, const CatalogSnapshot *);
} // namespace navidog::sql::compiler
