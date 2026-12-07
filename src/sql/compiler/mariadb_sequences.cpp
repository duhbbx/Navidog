#include "mariadb_sequences.hpp"
#include <algorithm>
#include <charconv>
#include <limits>

namespace quesail::sql::compiler {
namespace {
struct SequenceInteger {
  std::uint64_t magnitude;
  bool negative = false;

  bool operator<(const SequenceInteger &other) const {
    if (negative != other.negative) return negative;
    return negative ? magnitude > other.magnitude : magnitude < other.magnitude;
  }
};
std::optional<SequenceInteger> value(const ModelStatement &query, ExprId id) {
  if (!id) return {};
  const auto *expression = &query.expressions.at(id);
  bool negative = false;
  if (expression->kind == ExprKind::Unary && expression->operands.size() == 1) {
    negative = expression->value == "-";
    expression = &query.expressions.at(expression->operands.front());
  }
  if (expression->kind != ExprKind::Number) return {};
  std::uint64_t magnitude = 0;
  const auto &text = expression->value;
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), magnitude);
  if (parsed.ptr != text.data() + text.size()) return {};
  if (parsed.ec == std::errc::result_out_of_range)
    magnitude = std::numeric_limits<std::uint64_t>::max();
  else if (parsed.ec != std::errc{}) return {};
  return SequenceInteger{magnitude, negative && magnitude != 0};
}
}

SqlType mariaDbSequenceResultType(const LanguageOptions &options, std::optional<bool> storageUnsigned) {
  SqlType type;
  type.family = TypeFamily::Integer;
  type.bits = 64;
  type.unsignedInteger = options.mariaDbAtLeast(11, 5) ? storageUnsigned : std::optional<bool>{false};
  type.nullability = Nullability::Nullable;
  return type;
}

void validateMariaDbSequenceOptions(Compilation &compilation, const ModelStatement &query) {
  if (compilation.dialect != Dialect::MariaDB || !query.ddl || query.ddl->object != ObjectKind::Sequence ||
      (query.kind != StatementKind::Create && query.kind != StatementKind::Alter)) return;
  const auto &ddl = *query.ddl;
  if (query.kind == StatementKind::Alter && ddl.mariaDbSequenceType && !ddl.sequenceOptions.empty()) {
    compilation.report(DiagnosticCode::InvalidQueryShape, query.origin,
                       "MariaDB ALTER SEQUENCE AS cannot be combined with other options");
    return;
  }
  using Kind = SequenceOptionKind;
  const auto read = [&](Kind kind) {
    for (const auto &option : ddl.sequenceOptions)
      if (option.first == kind) return value(query, option.second);
    return std::optional<SequenceInteger>{};
  };
  auto minimum = read(Kind::Minimum);
  auto maximum = read(Kind::Maximum);
  const bool create = query.kind == StatementKind::Create;
  if (create || ddl.mariaDbSequenceType) {
    SqlType type;
    if (ddl.mariaDbSequenceType)
      type = resolveDeclaredType(*ddl.mariaDbSequenceType, Dialect::MariaDB, TypeUse::Declaration).type;
    const auto bits = type.bits.value_or(64);
    if (bits < 8 || bits > 64) return;
    const bool unsignedType = type.unsignedInteger.value_or(false);
    const auto width = unsignedType ? bits : bits - 1;
    const auto upper = width == 64 ? std::numeric_limits<std::uint64_t>::max() - 1 :
        (std::uint64_t{1} << width) - 2;
    const SequenceInteger typeMin = unsignedType ? SequenceInteger{1} :
        SequenceInteger{(std::uint64_t{1} << (bits - 1)) - 1, true};
    const SequenceInteger typeMax{upper};
    // MariaDB clamps MINVALUE and MAXVALUE to the native margins. An
    // explicit START or RESTART is required to fit the resulting range.
    if (minimum) minimum = std::clamp(*minimum, typeMin, typeMax);
    if (maximum) maximum = std::clamp(*maximum, typeMin, typeMax);
    if (create) {
      const bool descending = read(Kind::Increment).value_or(SequenceInteger{1}).negative;
      if (!minimum) minimum = descending ? typeMin : SequenceInteger{1};
      if (!maximum) maximum = descending && !unsignedType ? SequenceInteger{1, true} : typeMax;
    }
  }
  if (minimum && maximum && !(*minimum < *maximum)) {
    compilation.report(DiagnosticCode::InvalidQueryShape, query.origin,
                       "MariaDB sequence MINVALUE must be below MAXVALUE");
    return;
  }
  for (const auto &option : ddl.sequenceOptions) {
    if (option.first != Kind::Start && option.first != Kind::Restart) continue;
    const auto start = value(query, option.second);
    if (start && ((minimum && *start < *minimum) || (maximum && *maximum < *start)))
      compilation.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(option.second).origin,
                         "MariaDB sequence start value is outside its bounds");
  }
}
} // namespace quesail::sql::compiler
