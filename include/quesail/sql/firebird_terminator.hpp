#pragma once

#include <algorithm>
#include <cctype>
#include <string_view>

namespace quesail::sql::detail {

enum class FirebirdTerminatorError { None, MissingCurrent, InvalidNext };
struct FirebirdTerminator {
  std::string_view next;
  std::size_t end = 0;
  FirebirdTerminatorError error = FirebirdTerminatorError::None;
};

inline FirebirdTerminator readFirebirdTerminator(std::string_view source, std::size_t afterTerm,
                                                 std::string_view current) {
  const auto end = source.find(current, afterTerm);
  if (end == std::string_view::npos) return {{}, source.size(), FirebirdTerminatorError::MissingCurrent};
  auto next = source.substr(afterTerm, end - afterTerm);
  while (!next.empty() && std::isspace(static_cast<unsigned char>(next.front()))) next.remove_prefix(1);
  while (!next.empty() && std::isspace(static_cast<unsigned char>(next.back()))) next.remove_suffix(1);
  if (next.empty() || next.size() > 16 ||
      std::any_of(next.begin(), next.end(), [](unsigned char c) {
        return std::isspace(c) || std::iscntrl(c) || c == '\'' || c == '"';
      }) || next.find("/*") != std::string_view::npos || next.find("--") != std::string_view::npos)
    return {{}, end + current.size(), FirebirdTerminatorError::InvalidNext};
  return {next, end + current.size(), FirebirdTerminatorError::None};
}

} // namespace quesail::sql::detail
