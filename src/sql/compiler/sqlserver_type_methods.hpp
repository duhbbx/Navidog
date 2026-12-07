#pragma once

#include "quesail/sql/compiler/compiler.hpp"
#include <array>

namespace quesail::sql::compiler {
inline constexpr std::string_view sqlServerXmlContextNode = "sqlserver-xml-context-node";
enum class SqlServerMethodOwner { HierarchyId, Xml };
enum class SqlServerMethodResult { HierarchyId, SmallInt, Bit, NVarChar4000, Xml, LiteralType };
struct SqlServerTypeMethod {
  SqlServerMethodOwner owner;
  std::string_view name;
  bool staticMethod;
  std::size_t arity;
  SqlServerMethodResult result;
  bool alwaysNonNull = false;
};
inline constexpr std::array<SqlServerTypeMethod, 11> sqlServerTypeMethods{{
    {SqlServerMethodOwner::HierarchyId, "Parse", true, 1, SqlServerMethodResult::HierarchyId},
    {SqlServerMethodOwner::HierarchyId, "GetRoot", true, 0, SqlServerMethodResult::HierarchyId, true},
    {SqlServerMethodOwner::HierarchyId, "GetAncestor", false, 1, SqlServerMethodResult::HierarchyId},
    {SqlServerMethodOwner::HierarchyId, "GetDescendant", false, 2, SqlServerMethodResult::HierarchyId},
    {SqlServerMethodOwner::HierarchyId, "GetLevel", false, 0, SqlServerMethodResult::SmallInt},
    {SqlServerMethodOwner::HierarchyId, "GetReparentedValue", false, 2, SqlServerMethodResult::HierarchyId},
    {SqlServerMethodOwner::HierarchyId, "IsDescendantOf", false, 1, SqlServerMethodResult::Bit},
    {SqlServerMethodOwner::HierarchyId, "ToString", false, 0, SqlServerMethodResult::NVarChar4000},
    {SqlServerMethodOwner::Xml, "query", false, 1, SqlServerMethodResult::Xml},
    {SqlServerMethodOwner::Xml, "exist", false, 1, SqlServerMethodResult::Bit},
    {SqlServerMethodOwner::Xml, "value", false, 2, SqlServerMethodResult::LiteralType}
}};

std::optional<SqlServerMethodOwner> sqlServerMethodOwner(const std::vector<std::string> &name,
                                                        bool trailingMember = false);
std::string_view sqlServerMethodOwnerName(SqlServerMethodOwner owner);
std::string_view sqlServerMethodResultName(SqlServerMethodResult result);
const SqlServerTypeMethod *sqlServerTypeMethod(SqlServerMethodOwner owner, std::string_view method, bool staticMethod);
SqlType sqlServerFixedMethodType(const SqlServerTypeMethod &method);
bool sqlServerForbiddenXmlValueType(const SqlType &type);
} // namespace quesail::sql::compiler
