#include "spark_literals.hpp"
#include "quesail/sql/compiler/types.hpp"

#include <algorithm>
#include <charconv>
#include <limits>
#include <locale>
#include <sstream>

namespace quesail::sql::compiler {
namespace {

char upper(char value) {
  return value >= 'a' && value <= 'z' ? static_cast<char>(value - 'a' + 'A') : value;
}

std::optional<unsigned> explicitIntegerBits(char suffix) {
  switch (suffix) {
  case 'Y': return 8;
  case 'S': return 16;
  case 'L': return 64;
  default: return {};
  }
}

SqlType integer(unsigned bits) {
  auto result = categoryType(ValueType::Integer, Nullability::NotNull);
  result.bits = bits;
  result.unsignedInteger = false;
  return result;
}

SqlType floating(unsigned bits) {
  SqlType result;
  result.family = TypeFamily::Floating;
  result.bits = bits;
  result.nullability = Nullability::NotNull;
  return result;
}

struct DecimalParts {
  std::int64_t digits = 0;
  std::int64_t scale = 0;
  std::int64_t trailing = 0;
};

DecimalParts decimalParts(std::string_view text, std::size_t exponentAt) {
  DecimalParts parts;
  const auto mantissa = text.substr(0, exponentAt);
  bool fraction = false, significant = false;
  for (const auto ch : mantissa) {
    if (ch == '.') {
      fraction = true;
      continue;
    }
    parts.scale += fraction;
    significant |= ch != '0';
    parts.digits += significant;
    parts.trailing = ch == '0' ? parts.trailing + 1 : 0;
  }
  if (exponentAt != text.npos) {
    auto exponent = text.substr(exponentAt + 1);
    if (!exponent.empty() && exponent.front() == '+') exponent.remove_prefix(1);
    int value = 0;
    const auto parsed = std::from_chars(exponent.data(), exponent.data() + exponent.size(), value);
    if (parsed.ec == std::errc::result_out_of_range)
      value = exponent.front() == '-' ? std::numeric_limits<int>::min() : std::numeric_limits<int>::max();
    parts.scale -= value;
  }
  return parts;
}

template<typename Float>
bool outsideFloatingRange(std::string_view spelling, const DecimalParts &parts) {
  if (!parts.digits || parts.digits - parts.scale - 1 < std::numeric_limits<Float>::max_exponent10) return false;
  if (parts.digits - parts.scale - 1 > std::numeric_limits<Float>::max_exponent10) return true;
  std::istringstream stream{std::string(spelling)};
  stream.imbue(std::locale::classic());
  Float value = 0;
  return !(stream >> value);
}

TypeResolution decimal(DecimalParts parts, bool hive, bool explicitDecimal) {
  if (hive) {
    const auto trailingFractionalZeros = std::min(parts.trailing, std::max<std::int64_t>(0, parts.scale));
    parts.digits = std::max<std::int64_t>(0, parts.digits - trailingFractionalZeros);
    parts.scale = parts.digits ? parts.scale - trailingFractionalZeros : 0;
  }
  const auto integral = parts.digits ? std::max<std::int64_t>(0, parts.digits - parts.scale) : 0;
  if (integral > 38 && hive && !explicitDecimal) return {floating(64), {}};
  if (integral > 38 || (hive && explicitDecimal && parts.scale < -38))
    return {{}, "numeric literal exceeds the maximum DECIMAL precision of 38"};
  auto scale = std::max<std::int64_t>(0, parts.scale);
  if (hive) scale = std::min(scale, 38 - integral);
  const auto precision = std::max<std::int64_t>(1, integral + scale);
  if (precision > 38) return {{}, "numeric literal exceeds the maximum DECIMAL precision of 38"};
  SqlType type;
  type.family = TypeFamily::Decimal;
  type.nullability = Nullability::NotNull;
  type.precision = static_cast<int>(precision);
  type.scale = static_cast<int>(scale);
  return {std::move(type), {}};
}
} // namespace

std::size_t sparkNumericSuffix(std::string_view tail, bool integral, bool hive) {
  if (tail.empty()) return 0;
  const auto suffix = upper(tail.front());
  if (suffix == 'B' && tail.size() >= 2 && upper(tail[1]) == 'D') return 2;
  return suffix == 'D' || (!hive && suffix == 'F') || (integral && explicitIntegerBits(suffix)) ? 1 : 0;
}

TypeResolution sparkNumericType(std::string_view spelling, bool hive) {
  if (spelling.empty()) return {};
  const bool negative = spelling.front() == '-';
  if (negative || spelling.front() == '+') spelling.remove_prefix(1);
  if (spelling.empty()) return {};
  const auto suffix = upper(spelling.back());
  const bool explicitDecimal = suffix == 'D' && spelling.size() >= 2 && upper(spelling[spelling.size() - 2]) == 'B';
  const auto integerBits = explicitIntegerBits(suffix);
  const bool floatingSuffix = !explicitDecimal && (suffix == 'D' || suffix == 'F');
  if (explicitDecimal) spelling.remove_suffix(2);
  else if (integerBits || floatingSuffix) spelling.remove_suffix(1);
  if (spelling.empty()) return {};
  const auto exponent = spelling.find_first_of("eE");
  const bool integral = !explicitDecimal && !floatingSuffix && exponent == spelling.npos && spelling.find('.') == spelling.npos;
  if (integral) {
    std::uint64_t value = 0;
    const auto end = spelling.data() + spelling.size();
    const auto result = std::from_chars(spelling.data(), end, value);
    const auto within = [&](unsigned bits) {
      return result.ec == std::errc{} && result.ptr == end &&
          value <= ((std::uint64_t{1} << (bits - 1)) - 1 + negative);
    };
    if (integerBits) {
      if (within(*integerBits)) return {integer(*integerBits), {}};
      return {{}, "numeric literal is outside the range of its integer suffix"};
    }
    if (within(32)) return {integer(32), {}};
    if (within(64)) return {integer(64), {}};
  }
  const auto parts = decimalParts(spelling, exponent);
  if (floatingSuffix || (!hive && !explicitDecimal && exponent != spelling.npos)) {
    const bool narrow = suffix == 'F';
    if (!hive && (narrow ? outsideFloatingRange<float>(spelling, parts) : outsideFloatingRange<double>(spelling, parts)))
      return {{}, "numeric literal is outside the floating-point range"};
    return {floating(narrow ? 32 : 64), {}};
  }
  if (!hive && explicitDecimal && !parts.digits && parts.scale < -38)
    return {{}, "numeric literal has a DECIMAL exponent outside the supported range"};
  return decimal(parts, hive, explicitDecimal);
}

} // namespace quesail::sql::compiler
