#pragma once
#include "navidog/sql/compiler/compiler.hpp"
#include <algorithm>
#include <iterator>

namespace navidog::sql::compiler {

struct Db2Register {
  std::string_view name, alternative;
  TypeFamily type;
  int size = 0;
};

inline constexpr Db2Register db2Registers[] = {
    {"CURRENT DATE", "CURRENT_DATE", TypeFamily::Date},
    {"CURRENT TIME", "CURRENT_TIME", TypeFamily::Time},
    {"CURRENT TIMESTAMP", "CURRENT_TIMESTAMP", TypeFamily::Timestamp, 6},
    {"CURRENT SCHEMA", "CURRENT_SCHEMA", TypeFamily::VarCharacter, 128},
    {"CURRENT SERVER", "CURRENT_SERVER", TypeFamily::VarCharacter, 18},
    {"CURRENT PATH", "CURRENT_PATH", TypeFamily::VarCharacter, 2048},
    {"CURRENT ISOLATION", "", TypeFamily::Character, 2},
    {"CURRENT MEMBER", "", TypeFamily::Integer, 32},
    {"CURRENT USER", "CURRENT_USER", TypeFamily::VarCharacter, 128},
    {"USER", "", TypeFamily::VarCharacter, 128},
    {"SESSION_USER", "", TypeFamily::VarCharacter, 128},
    {"SYSTEM_USER", "", TypeFamily::VarCharacter, 128},
};

inline const Db2Register *db2SpecialRegister(std::string_view name) {
  if (name == "CURRENT SQLID") name = "CURRENT SCHEMA";
  if (name == "CURRENT FUNCTION PATH") name = "CURRENT PATH";
  const auto found = std::find_if(std::begin(db2Registers), std::end(db2Registers), [&](const auto &reg) {
    return name == reg.name || (!reg.alternative.empty() && name == reg.alternative);
  });
  return found == std::end(db2Registers) ? nullptr : found;
}
} // namespace navidog::sql::compiler
