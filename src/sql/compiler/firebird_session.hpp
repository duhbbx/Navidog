#pragma once

#include "quesail/sql/compiler/compiler.hpp"
#include <array>

namespace quesail::sql::compiler {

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

} // namespace quesail::sql::compiler
