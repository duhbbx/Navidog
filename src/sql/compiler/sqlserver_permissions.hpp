#pragma once

#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {
std::string_view sqlServerSecurableName(SqlServerSecurable);
bool sqlServerPermissionPhrase(std::string_view);
std::shared_ptr<const ModelSqlServerPermission> lowerSqlServerPermissions(
    Compilation &, const SqlServerPermissionSyntax &);
void validateSqlServerPermissions(Compilation &, const ModelStatement &, const CatalogSnapshot *);
}
