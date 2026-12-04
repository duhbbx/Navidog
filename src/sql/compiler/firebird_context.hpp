#pragma once

#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {

struct FirebirdContextVariable {
  std::string_view name;
  TypeFamily type;
  bool psqlOnly = false;
  int size = 0;
  TimeZoneKind timeZone = TimeZoneKind::Unknown;
  bool relationTriggerOnly = false;
};

inline constexpr FirebirdContextVariable firebirdContextVariables[] = {
    {"CURRENT_CONNECTION", TypeFamily::Integer, false, 64},
    {"CURRENT_TRANSACTION", TypeFamily::Integer, false, 64},
    {"CURRENT_USER", TypeFamily::VarCharacter, false, 63},
    {"USER", TypeFamily::VarCharacter, false, 63},
    {"CURRENT_ROLE", TypeFamily::VarCharacter, false, 63},
    {"CURRENT_DATE", TypeFamily::Date},
    {"CURRENT_TIME", TypeFamily::Time, false, 0, TimeZoneKind::With},
    {"CURRENT_TIMESTAMP", TypeFamily::Timestamp, false, 3, TimeZoneKind::With},
    {"LOCALTIME", TypeFamily::Time, false, 0, TimeZoneKind::Without},
    {"LOCALTIMESTAMP", TypeFamily::Timestamp, false, 3, TimeZoneKind::Without},
    {"ROW_COUNT", TypeFamily::Integer, true, 32},
    {"GDSCODE", TypeFamily::Integer, true, 32},
    {"SQLCODE", TypeFamily::Integer, true, 32},
    {"SQLSTATE", TypeFamily::Character, true, 5},
    {"INSERTING", TypeFamily::Boolean, true, 0, TimeZoneKind::Unknown, true},
    {"UPDATING", TypeFamily::Boolean, true, 0, TimeZoneKind::Unknown, true},
    {"DELETING", TypeFamily::Boolean, true, 0, TimeZoneKind::Unknown, true},
};

inline const FirebirdContextVariable *firebirdContextVariable(std::string_view name) {
  for (const auto &value : firebirdContextVariables)
    if (value.name == name) return &value;
  return nullptr;
}

inline SqlType firebirdContextType(const FirebirdContextVariable &value) {
  SqlType type;
  type.family = value.type;
  type.nullability = Nullability::NotNull;
  if (value.type == TypeFamily::Integer) {
    type.bits = value.size;
    type.unsignedInteger = false;
  } else if (value.type == TypeFamily::Character || value.type == TypeFamily::VarCharacter) {
    type.length = value.size;
    type.lengthUnit = LengthUnit::Characters;
  } else if (value.type == TypeFamily::Time || value.type == TypeFamily::Timestamp) {
    type.precision = value.size;
    type.timeZone = value.timeZone;
  }
  return type;
}

} // namespace navidog::sql::compiler
