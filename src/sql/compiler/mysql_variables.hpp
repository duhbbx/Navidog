#pragma once
#include "navidog/sql/compiler/compiler.hpp"
#include <string>
#include <string_view>

namespace navidog::sql::compiler {
inline std::string_view mySqlSetScopeName(MySqlSetScope scope) {
  switch (scope) {
  case MySqlSetScope::Implicit: return {};
  case MySqlSetScope::Session: return "SESSION";
  case MySqlSetScope::Global: return "GLOBAL";
  case MySqlSetScope::Persist: return "PERSIST";
  case MySqlSetScope::PersistOnly: return "PERSIST_ONLY";
  }
  return {};
}

inline bool mySqlVariableWordCharacter(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
      (c >= '0' && c <= '9') || c == '$' || c == '_' || c == '.' || c >= 128;
}

// The lexer normalizes all quoted user-variable names to backticks so that
// previously quoted strings keep the same name in any MySQL SQL mode.
inline bool isCanonicalMySqlUserVariable(std::string_view value) {
  if (value.size() < 2 || value.front() != '@' || value[1] == '@') return false;
  if (value[1] != '`') {
    for (const unsigned char c : value.substr(1))
      if (!mySqlVariableWordCharacter(c)) return false;
    return true;
  }
  if (value.size() < 4 || value.back() != '`') return false;
  for (std::size_t i = 2; i + 1 < value.size(); ++i) {
    if (!value[i]) return false;
    if (value[i] != '`') continue;
    if (i + 2 >= value.size() || value[i + 1] != '`') return false;
    ++i;
  }
  return true;
}
inline std::string mySqlUserVariableName(std::string_view canonical) {
  if (!isCanonicalMySqlUserVariable(canonical)) return {};
  if (canonical[1] != '`') return std::string(canonical.substr(1));
  std::string name;
  for (std::size_t i = 2; i + 1 < canonical.size(); ++i) {
    name += canonical[i];
    if (canonical[i] == '`') ++i;
  }
  return name;
}
} // namespace navidog::sql::compiler
