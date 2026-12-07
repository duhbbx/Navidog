#include "sqlserver_type_methods.hpp"
#include "parser.hpp"

namespace quesail::sql::compiler {
namespace {
constexpr std::array<std::string_view, 5> fixedTypes{{"hierarchyid", "smallint", "bit", "nvarchar(4000)", "xml"}};

bool nativeName(const std::vector<std::string> &name) {
  return name.size() == 1 || (name.size() == 2 && asciiUpper(name.front()) == "SYS");
}
} // namespace

std::optional<SqlServerMethodOwner> sqlServerMethodOwner(const std::vector<std::string> &name,
                                                        bool trailingMember) {
  if (name.empty()) return {};
  const auto size = name.size() - (trailingMember ? 1u : 0u);
  if (size != 1 && (size != 2 || asciiUpper(name.front()) != "SYS")) return {};
  const auto &member = name[size - 1];
  if (member.size() != 3 && member.size() != 11) return {};
  const auto last = asciiUpper(member);
  if (last == "HIERARCHYID") return SqlServerMethodOwner::HierarchyId;
  if (last == "XML") return SqlServerMethodOwner::Xml;
  return {};
}

std::string_view sqlServerMethodOwnerName(SqlServerMethodOwner owner) {
  return owner == SqlServerMethodOwner::HierarchyId ? "hierarchyid" : "xml";
}

std::string_view sqlServerMethodResultName(SqlServerMethodResult result) {
  return result == SqlServerMethodResult::LiteralType ? "type from argument" : fixedTypes.at(static_cast<std::size_t>(result));
}

const SqlServerTypeMethod *sqlServerTypeMethod(SqlServerMethodOwner owner, std::string_view name, bool staticMethod) {
  for (const auto &method : sqlServerTypeMethods)
    if (method.owner == owner && method.staticMethod == staticMethod && method.name == name) return &method;
  return nullptr;
}

SqlType sqlServerFixedMethodType(const SqlServerTypeMethod &method) {
  if (method.result == SqlServerMethodResult::LiteralType) return {};
  static const auto types = [] {
    std::array<SqlType, fixedTypes.size()> values;
    for (std::size_t i = 0; i < values.size(); ++i)
      values[i] = catalogTypeFromText(Dialect::SQLServer, std::string(fixedTypes[i])).value_or(SqlType{});
    return values;
  }();
  auto type = types.at(static_cast<std::size_t>(method.result));
  type.nullability = method.alwaysNonNull ? Nullability::NotNull : Nullability::Nullable;
  return type;
}

bool sqlServerForbiddenXmlValueType(const SqlType &type) {
  if (type.flavor == "TEXT" || type.flavor == "NTEXT") return true;
  if (!nativeName(type.opaqueName)) return false;
  const auto name = asciiUpper(type.opaqueName.back());
  return name == "XML" || name == "HIERARCHYID" || name == "GEOMETRY" || name == "GEOGRAPHY" ||
      name == "IMAGE" || name == "TEXT" || name == "NTEXT" || name == "SQL_VARIANT";
}
} // namespace quesail::sql::compiler
