#pragma once

#include "navidog/sql/compiler/compiler.hpp"
#include <array>
#include <charconv>

namespace navidog::sql::compiler {

inline constexpr std::array<std::string_view, 8> firebirdDecFloatRoundingNames{
    "CEILING", "UP", "HALF_UP", "HALF_EVEN", "HALF_DOWN", "DOWN", "FLOOR", "REROUND"};
inline constexpr std::array<std::string_view, 5> firebirdDecFloatTrapNames{
    "DIVISION_BY_ZERO", "INEXACT", "INVALID_OPERATION", "OVERFLOW", "UNDERFLOW"};

inline std::string_view firebirdDecFloatRoundingName(FirebirdDecFloatRounding rounding) {
  const auto index = static_cast<std::size_t>(rounding);
  return index < firebirdDecFloatRoundingNames.size() ? firebirdDecFloatRoundingNames[index] : std::string_view{};
}
inline constexpr std::uint8_t firebirdDecFloatTrapBit(std::size_t index) {
  return static_cast<std::uint8_t>(1u << index);
}
inline constexpr std::uint8_t allFirebirdDecFloatTraps = firebirdDecFloatTrapBit(firebirdDecFloatTrapNames.size()) - 1;

inline constexpr std::array<std::string_view, 10> firebirdExtractFields{
    "YEAR", "MONTH", "DAY", "WEEK", "WEEKDAY", "YEARDAY", "HOUR", "MINUTE", "SECOND", "MILLISECOND"};
inline constexpr std::array<std::string_view, 2> firebirdTimeZoneExtractFields{"TIMEZONE_HOUR", "TIMEZONE_MINUTE"};

inline std::string_view trimFirebirdTimeZone(std::string_view zone) {
  constexpr std::string_view whitespace = " \t\r\n\f\v";
  const auto first = zone.find_first_not_of(whitespace);
  if (first == std::string_view::npos) return {};
  return zone.substr(first, zone.find_last_not_of(whitespace) + 1 - first);
}

inline std::string_view firebirdTimeZoneError(std::string_view zone) {
  zone = trimFirebirdTimeZone(zone);
  if (zone.empty()) return "Firebird time zone requires a region or a signed UTC offset";
  if (zone.front() != '+' && zone.front() != '-') {
    // The engine's ICU database defines the available region names.
    return zone.find_first_not_of("0123456789: \t\r\n") == std::string_view::npos
        ? "Firebird UTC offsets require an explicit sign" : std::string_view{};
  }
  constexpr std::string_view offsetError = "Firebird UTC offset requires +/-hours:minutes in the range -14:00 to +14:00";
  const auto separator = zone.find(':');
  if (separator == std::string_view::npos) return offsetError;
  const auto component = [](std::string_view digits) -> int {
    digits = trimFirebirdTimeZone(digits);
    if (digits.empty() || digits.front() < '0' || digits.front() > '9') return -1;
    int value = 0;
    const auto *end = digits.data() + digits.size();
    const auto result = std::from_chars(digits.data(), end, value);
    return result.ec == std::errc{} && result.ptr == end ? value : -1;
  };
  const int hours = component(zone.substr(1, separator - 1));
  const int minutes = component(zone.substr(separator + 1));
  if (hours < 0 || hours > 14 || minutes < 0 || minutes > 59 || (hours == 14 && minutes))
    return offsetError;
  return {};
}

} // namespace navidog::sql::compiler
