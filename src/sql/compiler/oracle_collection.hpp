#pragma once
#include "navidog/sql/compiler/compiler.hpp"
#include <array>

namespace navidog::sql::compiler {
struct OracleCollectionMethodSpec {
  enum class Result { None, Integer, Boolean, Index };
  OracleCollectionMethod method;
  std::string_view name;
  std::size_t minimum, maximum;
  Result result;

  bool procedure() const { return result == Result::None; }
  std::optional<std::size_t> maxArguments(OracleCollectionKind collection) const {
    if (collection == OracleCollectionKind::AssociativeArray &&
        (method == OracleCollectionMethod::Extend || method == OracleCollectionMethod::Trim))
      return {};
    return collection == OracleCollectionKind::Varray && method == OracleCollectionMethod::Delete ? 0 : maximum;
  }
};
inline constexpr std::array<OracleCollectionMethodSpec, 10> oracleCollectionMethods{{
    {OracleCollectionMethod::Count, "COUNT", 0, 0, OracleCollectionMethodSpec::Result::Integer},
    {OracleCollectionMethod::Delete, "DELETE", 0, 2, OracleCollectionMethodSpec::Result::None},
    {OracleCollectionMethod::Exists, "EXISTS", 1, 1, OracleCollectionMethodSpec::Result::Boolean},
    {OracleCollectionMethod::Extend, "EXTEND", 0, 2, OracleCollectionMethodSpec::Result::None},
    {OracleCollectionMethod::First, "FIRST", 0, 0, OracleCollectionMethodSpec::Result::Index},
    {OracleCollectionMethod::Last, "LAST", 0, 0, OracleCollectionMethodSpec::Result::Index},
    {OracleCollectionMethod::Limit, "LIMIT", 0, 0, OracleCollectionMethodSpec::Result::Integer},
    {OracleCollectionMethod::Next, "NEXT", 1, 1, OracleCollectionMethodSpec::Result::Index},
    {OracleCollectionMethod::Prior, "PRIOR", 1, 1, OracleCollectionMethodSpec::Result::Index},
    {OracleCollectionMethod::Trim, "TRIM", 0, 1, OracleCollectionMethodSpec::Result::None},
}};
inline const OracleCollectionMethodSpec *oracleCollectionMethodSpec(std::string_view name) {
  for (const auto &item : oracleCollectionMethods)
    if (item.name == name) return &item;
  return nullptr;
}
inline const OracleCollectionMethodSpec *oracleCollectionMethodSpec(OracleCollectionMethod method) {
  const auto index = static_cast<std::size_t>(method);
  if (index >= oracleCollectionMethods.size() || oracleCollectionMethods[index].method != method) return nullptr;
  return &oracleCollectionMethods[index];
}
inline bool oracleSystemVarray(const std::vector<std::string> &name) {
  if (name.empty() || name.size() > 2 || (name.size() == 2 && name.front() != "SYS")) return false;
  const auto &type = name.back();
  return type == "ODCIDATELIST" || type == "ODCINUMBERLIST" ||
         type == "ODCIRAWLIST" || type == "ODCIVARCHAR2LIST";
}
inline bool incompatibleOracleCollectionKey(const SqlType &key, const SqlType &value) {
  if (value.arrayDimensions || value.family == TypeFamily::Boolean) return true;
  if (key.family != TypeFamily::Integer) return false;
  return value.family == TypeFamily::Date || value.family == TypeFamily::Time ||
      value.family == TypeFamily::Timestamp || value.family == TypeFamily::Interval;
}
} // namespace navidog::sql::compiler
