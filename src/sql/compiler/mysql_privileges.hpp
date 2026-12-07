#pragma once
#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {
bool mySqlPrivilegeName(std::string_view);
std::shared_ptr<const BasicMySqlPrivilegeChange<std::string, std::vector<std::string>>>
lowerMySqlPrivilege(const Compilation &, const BasicMySqlPrivilegeChange<NamePart, QualifiedName> &);
void validateMySqlPrivilege(Compilation &, const ModelStatement &, const CatalogSnapshot *);
} // namespace quesail::sql::compiler
