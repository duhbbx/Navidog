#pragma once
#include "quesail/sql/compiler/compiler.hpp"
#include <algorithm>
#include <iterator>

namespace quesail::sql::compiler {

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
    {"CURRENT PACKAGE PATH", "", TypeFamily::VarCharacter, 4096},
    {"CURRENT ISOLATION", "", TypeFamily::Character, 2},
    {"CURRENT LOCK TIMEOUT", "", TypeFamily::Integer, 32},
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

inline bool db2SchemaAuthorization(std::string_view name) {
  return name == "USER" || name == "CURRENT_USER" || name == "SESSION_USER" || name == "SYSTEM_USER";
}

inline bool db2SchemaValueFits(std::string_view name) {
  return !name.empty() && name.size() <= 128 && name.find('\0') == std::string_view::npos;
}

inline bool db2SchemaHostVariable(std::string_view name) {
  if (name.size() < 2 || name.front() != ':') return false;
  return std::all_of(name.begin() + 1, name.end(), [](unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '$' || c >= 128;
  });
}
inline bool db2ExplainStatementKind(StatementKind kind) {
  return kind == StatementKind::Select || kind == StatementKind::Insert || kind == StatementKind::Update ||
         kind == StatementKind::Delete || kind == StatementKind::Merge || kind == StatementKind::Call;
}
inline constexpr std::string_view db2SystemPath[] = {"SYSIBM", "SYSFUN", "SYSPROC", "SYSIBMADM", "SYSHADOOP"};
inline bool db2PathContains(const std::vector<std::string> &path, std::string_view schema) {
  return schema == "SYSIBM" || std::find(path.begin(), path.end(), schema) != path.end();
}
std::optional<Diagnostic> observeDb2Path(NameResolutionContext &, const Db2PathSetting &);
} // namespace quesail::sql::compiler
