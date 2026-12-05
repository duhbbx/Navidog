#pragma once

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <string_view>

namespace navidog::sql::compiler {

// Trino 377 switched from ASCII separators to the Unicode whitespace set.
// SQL input has already passed UTF-8 validation before reaching the parser.
inline std::optional<std::string> trinoBinaryLiteralDigits(std::string_view payload, bool unicodeWhitespace) {
  constexpr std::string_view hex = "0123456789ABCDEFabcdef";
  constexpr std::array<std::string_view, 21> additionalWhitespace{
      "\v", "\f", u8"\u0085", u8"\u00a0", u8"\u1680", u8"\u2000", u8"\u2001", u8"\u2002", u8"\u2003",
      u8"\u2004", u8"\u2005", u8"\u2006", u8"\u2007", u8"\u2008", u8"\u2009", u8"\u200a", u8"\u2028",
      u8"\u2029", u8"\u202f", u8"\u205f", u8"\u3000"};
  std::string digits;
  digits.reserve(payload.size());
  while (!payload.empty()) {
    const char next = payload.front();
    if (hex.find(next) != hex.npos) {
      digits += next >= 'a' && next <= 'f' ? static_cast<char>(next - 'a' + 'A') : next;
      payload.remove_prefix(1);
      continue;
    }
    if (next == ' ' || next == '\r' || next == '\n' || next == '\t') {
      payload.remove_prefix(1);
      continue;
    }
    if (!unicodeWhitespace) return {};
    const auto space = std::find_if(additionalWhitespace.begin(), additionalWhitespace.end(),
        [&](std::string_view candidate) { return payload.substr(0, candidate.size()) == candidate; });
    if (space == additionalWhitespace.end()) return {};
    payload.remove_prefix(space->size());
  }
  if (digits.size() % 2) return {};
  return digits;
}

} // namespace navidog::sql::compiler
