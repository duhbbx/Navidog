#include "frontends.hpp"
#include <algorithm>
#include <charconv>
#include <cstdlib>

namespace navidog::sql::compiler {

std::pair<std::string, int> DuckDbParser::binaryOperator() const {
  if (at("//")) return {"//", 90};
  return PostgreSQLParser::binaryOperator();
}

std::optional<TypeResolution> resolveDuckDbNumericType(const BasicTypeSpec<std::vector<std::string>> &syntax) {
  if (syntax.name.size() != 1 || !syntax.modifiers.empty()) return {};
  const auto name = asciiUpper(syntax.name.front());
  constexpr std::pair<std::string_view, int> integerTypes[] = {
      {"TINYINT", 8}, {"INT1", 8}, {"SMALLINT", 16}, {"INT2", 16}, {"SHORT", 16},
      {"INTEGER", 32}, {"INT", 32}, {"INT4", 32}, {"SIGNED", 32},
      {"BIGINT", 64}, {"INT8", 64}, {"LONG", 64}, {"HUGEINT", 128}, {"INT128", 128},
      {"UTINYINT", -8}, {"UINT8", -8}, {"USMALLINT", -16}, {"UINT16", -16},
      {"UINTEGER", -32}, {"UINT32", -32}, {"UBIGINT", -64}, {"UINT64", -64},
      {"UHUGEINT", -128}, {"UINT128", -128}};
  TypeResolution result;
  auto &type = result.type;
  type.arrayDimensions = syntax.arrayDimensions;
  for (const auto &[spelling, bits] : integerTypes) {
    if (name != spelling) continue;
    type.family = TypeFamily::Integer;
    type.bits = std::abs(bits);
    type.unsignedInteger = bits < 0;
    if (!syntax.arguments.empty()) result.error = "DuckDB integer types do not accept length parameters";
    return result;
  }
  const auto argument = [&](std::size_t index) {
    if (index >= syntax.arguments.size() || syntax.arguments[index].kind != TokenKind::Number) return -1;
    const auto &text = syntax.arguments[index].value;
    int value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() ? value : -1;
  };
  if (name == "FLOAT" || name == "REAL" || name == "FLOAT4" || name == "DOUBLE" || name == "FLOAT8") {
    type.family = TypeFamily::Floating;
    type.bits = name == "DOUBLE" || name == "FLOAT8" ? 64 : 32;
    if (!syntax.arguments.empty()) {
      const auto precision = argument(0);
      if (name != "FLOAT" || syntax.arguments.size() != 1 || precision < 1 || precision > 53)
        result.error = "DuckDB accepts binary precision 1 to 53 only on FLOAT";
      else if (precision > 24) type.bits = 64;
    }
    return result;
  }
  if (name != "DECIMAL" && name != "NUMERIC") return {};
  type.family = TypeFamily::Decimal;
  type.precision = syntax.arguments.empty() ? 18 : argument(0);
  type.scale = syntax.arguments.empty() ? 3 : syntax.arguments.size() == 1 ? 0 : argument(1);
  if (syntax.arguments.size() > 2 || *type.precision < 1 || *type.precision > 38 ||
      *type.scale < 0 || *type.scale > *type.precision)
    result.error = "DuckDB DECIMAL needs precision 1 to 38 and scale from 0 to its precision";
  return result;
}

namespace {
bool numeric(const SqlType &type) {
  return !type.arrayDimensions && type.opaqueName.empty() &&
      (type.family == TypeFamily::Integer || type.family == TypeFamily::Decimal ||
       type.family == TypeFamily::Floating);
}
bool integerLiteralFits(const ModelStatement &query, ExprId id, const SqlType &target) {
  if (!target.bits || *target.bits > 64 || !target.unsignedInteger) return false;
  const auto *value = &query.expressions.at(id);
  const bool negative = value->kind == ExprKind::Unary && value->value == "-";
  if (negative) value = &query.expressions.at(value->operands.front());
  if (value->kind != ExprKind::Number || (negative && *target.unsignedInteger)) return false;
  std::uint64_t magnitude = 0;
  const auto end = value->value.data() + value->value.size();
  const auto converted = std::from_chars(value->value.data(), end, magnitude);
  if (converted.ec != std::errc{} || converted.ptr != end) return false;
  const auto digits = *target.bits - !*target.unsignedInteger;
  if (digits == 64) return true;
  const auto limit = std::uint64_t{1} << digits;
  return magnitude < limit || (negative && magnitude == limit);
}
}

SqlType inferDuckDbDivision(const ModelStatement &query, const ModelExpression &expression,
                            SqlType left, SqlType right, std::optional<bool> integerDivision) {
  const bool explicitInteger = expression.value == "//";
  if (expression.value == "/" && integerDivision == false &&
      left.family == TypeFamily::Interval && !left.arrayDimensions && numeric(right)) return left;
  if (left.family == TypeFamily::Null) left = right;
  if (right.family == TypeFamily::Null) right = left;
  if (!numeric(left) || !numeric(right)) return {};
  if (left.family == TypeFamily::Integer && right.family == TypeFamily::Integer) {
    if (!explicitInteger && !integerDivision.has_value()) return {};
    if (explicitInteger || *integerDivision) {
      if (left.bits != right.bits || left.unsignedInteger != right.unsignedInteger) {
        if (integerLiteralFits(query, expression.operands.at(0), right)) return right;
        if (integerLiteralFits(query, expression.operands.at(1), left)) return left;
      }
      if (!left.bits || !right.bits || !left.unsignedInteger || left.unsignedInteger != right.unsignedInteger)
        return {};
      return *left.bits >= *right.bits ? left : right;
    }
  }
  SqlType result;
  result.family = TypeFamily::Floating;
  const auto floatingBits = [](const SqlType &type) {
    return type.family == TypeFamily::Floating ? type.bits.value_or(64) : 0;
  };
  const auto bits = std::max(floatingBits(left), floatingBits(right));
  result.bits = bits ? bits : 64;
  return result;
}

} // namespace navidog::sql::compiler
