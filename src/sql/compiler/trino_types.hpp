#pragma once

#include "quesail/sql/compiler/types.hpp"
#include <algorithm>
#include <charconv>
#include <limits>
#include <string_view>

namespace quesail::sql::compiler {

inline SqlType trinoIntegerLiteralType(std::string_view digits, bool negative = false) {
  SqlType type;
  std::uint64_t magnitude = 0;
  const auto *end = digits.data() + digits.size();
  const auto parsed = std::from_chars(digits.data(), end, magnitude);
  const auto max64 = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
  const auto max32 = static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max());
  if (parsed.ec != std::errc{} || parsed.ptr != end || magnitude > max64 + negative)
    return type;
  type.family = TypeFamily::Integer;
  type.bits = magnitude <= max32 + negative ? 32 : 64;
  type.unsignedInteger = false;
  type.nullability = Nullability::NotNull;
  return type;
}

inline bool trinoWidenIntegers(SqlType &left, const SqlType &right) {
  if (left.family != TypeFamily::Integer || right.family != TypeFamily::Integer ||
      left.arrayDimensions != right.arrayDimensions || left.structured || right.structured ||
      !left.opaqueName.empty() || !right.opaqueName.empty() ||
      left.unsignedInteger != false || right.unsignedInteger != false ||
      !left.bits || !right.bits) return false;
  left.bits = std::max(*left.bits, *right.bits);
  return true;
}

} // namespace quesail::sql::compiler
