#pragma once

#include "parser.hpp"
#include <array>

namespace navidog::sql::compiler {
struct SqlServerHierarchyMethod {
  std::string_view name;
  bool staticMethod;
  std::size_t arity;
  std::string_view result;
};
inline constexpr std::array<SqlServerHierarchyMethod, 8> sqlServerHierarchyMethods{{
    {"Parse", true, 1, "hierarchyid"},
    {"GetRoot", true, 0, "hierarchyid"},
    {"GetAncestor", false, 1, "hierarchyid"},
    {"GetDescendant", false, 2, "hierarchyid"},
    {"GetLevel", false, 0, "smallint"},
    {"GetReparentedValue", false, 2, "hierarchyid"},
    {"IsDescendantOf", false, 1, "bit"},
    {"ToString", false, 0, "nvarchar(4000)"}
}};
inline bool sqlServerHierarchyIdName(const std::vector<std::string> &name) {
  return !name.empty() && asciiUpper(name.back()) == "HIERARCHYID" &&
      (name.size() == 1 || (name.size() == 2 && asciiUpper(name.front()) == "SYS"));
}
inline const SqlServerHierarchyMethod *sqlServerHierarchyMethod(std::string_view name, bool staticMethod) {
  for (const auto &method : sqlServerHierarchyMethods)
    if (method.staticMethod == staticMethod && method.name == name) return &method;
  return nullptr;
}
inline SqlType sqlServerHierarchyResult(const SqlServerHierarchyMethod &method) {
  auto type = catalogTypeFromText(Dialect::SQLServer, std::string(method.result)).value_or(SqlType{});
  type.nullability = method.name == "GetRoot" ? Nullability::NotNull : Nullability::Nullable;
  return type;
}
} // namespace navidog::sql::compiler
