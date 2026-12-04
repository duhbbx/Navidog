#pragma once
#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {
bool mySqlPrivilegeName(std::string_view);
std::shared_ptr<const BasicMySqlPrivilegeChange<std::string, std::vector<std::string>>>
lowerMySqlPrivilege(const Compilation &, const BasicMySqlPrivilegeChange<NamePart, QualifiedName> &);
void validateMySqlPrivilege(Compilation &, const ModelStatement &, const CatalogSnapshot *);
} // namespace navidog::sql::compiler
