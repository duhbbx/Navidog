#pragma once

#include "quesail/sql/compiler/types.hpp"
#include <array>
#include <string_view>

namespace quesail::sql::compiler {

inline SqlType firebirdDecimalFloat(int digits) {
  SqlType type;
  type.family = TypeFamily::Floating;
  type.flavor = "firebird-decfloat";
  type.precision = digits;
  type.bits = digits == 16 ? 64 : 128;
  return type;
}

inline SqlType firebirdExactNumeric(int bits, int scale) {
  SqlType type;
  type.family = scale ? TypeFamily::Decimal : TypeFamily::Integer;
  type.bits = bits;
  if (scale) type.scale = scale;
  type.unsignedInteger = false;
  return type;
}

inline bool isFirebirdExactNumeric(const SqlType &type) {
  return !type.arrayDimensions && type.opaqueName.empty() && type.flavor.empty() &&
      type.unsignedInteger == false && type.bits &&
      (type.family == TypeFamily::Integer || (type.family == TypeFamily::Decimal && type.scale));
}

inline bool firebirdHexInteger(std::string_view spelling) {
  return spelling.size() > 2 && spelling.size() <= 34 && spelling.front() == '0' &&
      (spelling[1] == 'x' || spelling[1] == 'X') &&
      spelling.find_first_not_of("0123456789abcdefABCDEF", 2) == std::string_view::npos;
}

inline SqlType firebirdNumericLiteral(std::string_view spelling, bool negative, bool extended) {
  SqlType type;
  type.family = TypeFamily::Numeric;
  type.nullability = Nullability::NotNull;
  if (firebirdHexInteger(spelling)) {
    const auto digits = spelling.size() - 2;
    type = firebirdExactNumeric(digits <= 8 ? 32 : digits <= 16 ? 64 : 128, 0);
    type.nullability = Nullability::NotNull;
    return type;
  }
  if (spelling.find_first_of("eE") != std::string_view::npos) return type;
  // Compare the signed coefficient without assuming a compiler-native int128.
  // A decimal point changes the scale and raises the minimum storage width.
  std::array<char, 39> coefficient{};
  std::size_t digits = 0;
  int scale = 0;
  bool point = false;
  for (const auto ch : spelling) {
    if (ch == '.' && !point) {
      point = true;
      continue;
    }
    if (ch < '0' || ch > '9') return type;
    if (point && ++scale > 127) return type;
    if (digits || ch != '0') {
      if (digits < coefficient.size()) coefficient[digits] = ch;
      ++digits;
    }
  }
  const auto fits = [&](std::string_view maximum) {
    return digits < maximum.size() ||
        (digits == maximum.size() && std::string_view(coefficient.data(), digits) <= maximum);
  };
  if (!point && fits(negative ? "2147483648" : "2147483647"))
    type = firebirdExactNumeric(32, 0);
  else if (fits(negative ? "9223372036854775808" : "9223372036854775807"))
    type = firebirdExactNumeric(64, scale);
  else if (extended && fits(negative ? "170141183460469231731687303715884105728"
                                     : "170141183460469231731687303715884105727"))
    type = firebirdExactNumeric(128, scale);
  else if (extended) type = firebirdDecimalFloat(34);
  type.nullability = Nullability::NotNull;
  return type;
}

inline TypeResolution firebirdAggregateType(std::string_view name, const SqlType &input, bool extended) {
  TypeResolution result;
  auto &type = result.type;
  if (name == "MIN" || name == "MAX") type = input;
  else if (name == "SUM" || name == "AVG") {
    if (input.arrayDimensions || input.family == TypeFamily::Boolean || input.family == TypeFamily::String ||
        input.family == TypeFamily::Character || input.family == TypeFamily::VarCharacter ||
        input.family == TypeFamily::Date || input.family == TypeFamily::Time || input.family == TypeFamily::Timestamp) {
      result.error = "Firebird " + std::string(name) + " expects a numeric argument";
    } else if (isFirebirdExactNumeric(input)) {
      const bool wideSum = name == "SUM" && *input.bits >= 64;
      const auto width = extended && (*input.bits == 128 || wideSum) ? 128 : 64;
      type = firebirdExactNumeric(width, input.scale.value_or(0));
      if (input.family == TypeFamily::Decimal) {
        type.family = TypeFamily::Decimal;
        type.scale = input.scale;
      }
    } else if (input.family == TypeFamily::Floating && input.flavor == "firebird-decfloat") {
      if (extended && input.precision) type = firebirdDecimalFloat(name == "SUM" ? 34 : *input.precision);
    } else if (input.family == TypeFamily::Floating && input.opaqueName.empty() && input.flavor.empty()) {
      type.family = TypeFamily::Floating;
      type.bits = 64;
    }
  }
  type.nullability = Nullability::Nullable;
  return result;
}

} // namespace quesail::sql::compiler
