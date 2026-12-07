#pragma once
#include <algorithm>
#include <string_view>

namespace quesail::sql::compiler {

inline bool validDb2MergeSqlState(std::string_view state) {
  if (state.size() != 5 || !std::all_of(state.begin(), state.end(), [](char ch) {
        return (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z');
      }))
    return false;
  if (state[0] == '0' && state[1] <= '2') return false;
  const bool reservedClass = state[0] <= '6' || (state[0] >= 'A' && state[0] <= 'H');
  return !reservedClass || state[2] >= 'I';
}

} // namespace quesail::sql::compiler
