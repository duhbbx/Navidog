#pragma once
#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {
std::string_view postgresPrivilegeName(PgPrivilege);
std::string_view postgresPrivilegeObjectName(PgPrivilegeObject, bool allInSchema = false);
std::string_view postgresPrivilegeOptionName(PgPrivilegeOption);
std::string_view postgresRoleReferenceName(PgRoleReferenceKind);
std::shared_ptr<const BasicPgPrivilegeChange<std::string, std::vector<std::string>>>
lowerPostgresPrivilege(const Compilation &, const BasicPgPrivilegeChange<NamePart, QualifiedName> &);
void validatePostgresPrivilege(Compilation &, const ModelStatement &, const CatalogSnapshot *);
} // namespace quesail::sql::compiler
