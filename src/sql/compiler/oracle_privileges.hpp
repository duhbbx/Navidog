#pragma once
#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {
std::string_view oraclePrivilegeTargetName(OraclePrivilegeTarget);
std::string_view oraclePrivilegeDelegationName(OraclePrivilegeDelegation);
bool oraclePrivilegeKeyword(std::string_view, std::optional<OraclePrivilegeTarget>);
std::shared_ptr<const BasicOraclePrivilegeChange<std::string, std::vector<std::string>>>
lowerOraclePrivilege(const Compilation &, const BasicOraclePrivilegeChange<NamePart, QualifiedName> &);
void validateOraclePrivilege(Compilation &, const ModelStatement &, const CatalogSnapshot *);
} // namespace quesail::sql::compiler
