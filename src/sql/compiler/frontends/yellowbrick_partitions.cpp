#include "frontends.hpp"

#include <algorithm>
#include <charconv>
#include <limits>
#include <unordered_set>

namespace quesail::sql::compiler {

void YellowbrickParser::tablePartitions(BasicYellowbrickLayout<NamePart> &layout) {
  if (!eat("PARTITION")) return;
  layout.partitionOrigin.begin = previous().range.begin;
  expect("BY");
  expect("(");
  do {
    if (layout.partitions.size() == 4)
      fail("Yellowbrick permits at most four partition columns");
    syntaxNode();
    auto &partition = layout.partitions.emplace_back();
    partition.origin.begin = current().range.begin;
    const bool range = eat("RANGE");
    if (!range) expect("HASH");
    expect("(");
    partition.column = namePart();
    if (range) {
      expect("BETWEEN");
      partition.start = expression(21);
      expect("AND");
      partition.end = expression(21);
      expect("EACH");
      partition.step = expression(21);
    } else {
      expect("WITH");
      partition.buckets = ddlUnsignedInteger();
      expect("PARTITIONS");
    }
    while (eat(",")) {
      if (range && eat("OUTSIDE")) {
        if (partition.outside) fail("duplicate Yellowbrick OUTSIDE RANGE partition");
        expect("RANGE");
        partition.outside = true;
      } else {
        if (partition.nulls) fail("duplicate Yellowbrick IS NULL partition");
        expect("IS");
        expect("NULL");
        partition.nulls = true;
      }
    }
    expect(")");
    partition.origin.end = previous().range.end;
  } while (eat(","));
  expect(")");
  layout.partitionOrigin.end = previous().range.end;
}
namespace {

using YellowbrickPartition = BasicYellowbrickLayout<std::string>::Partition;

std::optional<std::int64_t> partitionInteger(const ModelStatement &query, const ModelExpression &input) {
  bool negative = false;
  const ModelExpression *value = &input;
  if (input.kind == ExprKind::Unary && input.operands.size() == 1 && (input.value == "-" || input.value == "+")) {
    negative = input.value == "-";
    value = &query.expressions.at(input.operands.front());
  }
  const bool integerLiteral = value->kind == ExprKind::TypedLiteral && value->castType &&
      resolveDeclaredType(*value->castType, DialectProfile{Dialect::PostgreSQL, SqlExtension::Yellowbrick},
                          TypeUse::Literal).type.family == TypeFamily::Integer;
  if (value->kind != ExprKind::Number && value->kind != ExprKind::String && !integerLiteral) return {};
  auto text = std::string_view(value->value);
  if (value->kind == ExprKind::String || integerLiteral) {
    const auto first = text.find_first_not_of(" \r\n\t");
    if (first == text.npos) return {};
    text = text.substr(first, text.find_last_not_of(" \r\n\t") - first + 1);
    if (text.front() == '+' || text.front() == '-') {
      negative = text.front() == '-';
      text.remove_prefix(1);
    }
  }
  if (text.empty()) return {};
  std::uint64_t magnitude = 0;
  const auto end = text.data() + text.size();
  const auto result = std::from_chars(text.data(), end, magnitude);
  const auto max = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
  if (result.ec != std::errc{} || result.ptr != end || magnitude > max + negative) return {};
  if (magnitude > max) return std::numeric_limits<std::int64_t>::min();
  return negative ? -static_cast<std::int64_t>(magnitude) : static_cast<std::int64_t>(magnitude);
}

bool partitionLiteral(const ModelStatement &query, const ModelExpression &input) {
  if (input.kind == ExprKind::Number || input.kind == ExprKind::String ||
      input.kind == ExprKind::TypedLiteral || input.kind == ExprKind::Interval) return true;
  return input.kind == ExprKind::Unary && (input.value == "+" || input.value == "-") &&
      input.operands.size() == 1 && query.expressions.at(input.operands.front()).kind == ExprKind::Number;
}

bool supportsPartitionType(const SqlType &type, bool hash) {
  if (type.arrayDimensions || type.structured) return false;
  if (type.family == TypeFamily::Integer) return !type.bits || *type.bits >= 16;
  if (type.family == TypeFamily::Date || type.family == TypeFamily::Timestamp) return true;
  if (type.family == TypeFamily::Time || valueCategory(type) == ValueType::String) return hash;
  if (type.family != TypeFamily::Unknown && type.family != TypeFamily::Null) return false;
  if (type.opaqueName.empty()) return true;
  const auto name = asciiUpper(type.opaqueName.back());
  if (name == "IPV4" || name == "IPV6" || name == "MACADDR" || name == "MACADDR8") return hash;
  return name != "UUID" && name != "JSON" && name != "JSONB" && name != "GEOGRAPHY";
}

// Only ISO calendar dates are compared locally. Other accepted input
// spellings can depend on the session date style.
std::optional<int> isoDay(std::string_view value) {
  if (value.size() != 10 || value[4] != '-' || value[7] != '-') return {};
  const auto read = [](std::string_view field) -> std::optional<int> {
    if (field.find_first_not_of("0123456789") != field.npos) return {};
    int number = 0;
    const auto end = field.data() + field.size();
    const auto parsed = std::from_chars(field.data(), end, number);
    return parsed.ec == std::errc{} && parsed.ptr == end ? std::optional<int>{number} : std::nullopt;
  };
  const auto year = read(value.substr(0, 4));
  const auto month = read(value.substr(5, 2));
  const auto day = read(value.substr(8, 2));
  if (!year || *year < 1 || !month || *month < 1 || *month > 12 || !day || *day < 1) return {};
  const bool leap = *year % 4 == 0 && (*year % 100 != 0 || *year % 400 == 0);
  constexpr int offsets[]{0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334, 365};
  const auto starts = [&](int index) { return offsets[index] + (leap && index >= 2); };
  if (*day > starts(*month) - starts(*month - 1)) return {};
  const int previous = *year - 1;
  return previous * 365 + previous / 4 - previous / 100 + previous / 400 + starts(*month - 1) + *day;
}

struct SimpleInterval {
  std::int64_t count;
  std::string_view unit;
};

std::optional<SimpleInterval> simpleInterval(const ModelExpression &expression) {
  auto input = std::string_view(expression.value);
  const auto first = input.find_first_not_of(" \t");
  if (first == input.npos) return {};
  input = input.substr(first, input.find_last_not_of(" \t") - first + 1);
  const auto split = input.find_first_of(" \t");
  auto count = input.substr(0, split);
  if (!count.empty() && count.front() == '+') count.remove_prefix(1);
  if (count.empty()) return {};
  std::int64_t number = 0;
  const auto end = count.data() + count.size();
  const auto parsed = std::from_chars(count.data(), end, number);
  if (parsed.ec != std::errc{} || parsed.ptr != end) return {};
  if (split == input.npos) {
    if (!expression.interval || expression.interval->trailing != IntervalField::None) return {};
    const std::string_view unit = intervalFieldName(expression.interval->leading);
    if (unit.empty()) return {};
    return SimpleInterval{number, unit};
  }
  const auto unit = input.substr(input.find_first_not_of(" \t", split));
  if (unit.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") != unit.npos) return {};
  return SimpleInterval{number, unit};
}

bool temporalBound(const ModelExpression &value, DialectProfile profile) {
  if (value.kind == ExprKind::String) return true;
  if (value.kind != ExprKind::TypedLiteral || !value.castType) return false;
  const auto type = resolveDeclaredType(*value.castType, profile, TypeUse::Literal).type;
  return type.family == TypeFamily::Date || type.family == TypeFamily::Timestamp;
}

std::optional<std::uint64_t> yellowbrickPartitionCount(Compilation &c, const ModelStatement &query,
                                                      const YellowbrickPartition &partition, const SqlType *type) {
  const auto report = [&](SourceRange source, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, source, std::move(message));
  };
  constexpr std::uint64_t max = 32'767;
  if (partition.buckets) {
    if (*partition.buckets < (partition.nulls ? 1u : 2u) || *partition.buckets > max - partition.nulls) {
      report(partition.origin, "Yellowbrick HASH bucket count is outside the supported range");
      return {};
    }
    return *partition.buckets + partition.nulls;
  }
  const auto &start = query.expressions.at(partition.start);
  const auto &end = query.expressions.at(partition.end);
  const auto &step = query.expressions.at(partition.step);
  for (const auto *bound : {&start, &end, &step})
    if (!partitionLiteral(query, *bound))
      report(bound->origin, "Yellowbrick RANGE partition bounds and intervals require literal values");
  auto lower = partitionInteger(query, start);
  auto upper = partitionInteger(query, end);
  auto increment = partitionInteger(query, step);
  if (type && type->family == TypeFamily::Integer) {
    if (!lower || !upper || !increment) {
      report(partition.origin, "Yellowbrick integer RANGE boundaries and step require integer values");
      return {};
    }
    if (type->bits && (*type->bits == 16 || *type->bits == 32)) {
      const auto limit = std::int64_t{1} << (*type->bits - 1);
      if (*lower < -limit || *upper >= limit)
        report(partition.origin, "Yellowbrick RANGE boundary exceeds the column's integer type");
    }
  }
  if (type && (type->family == TypeFamily::Date || type->family == TypeFamily::Timestamp)) {
    bool valid = true;
    for (const auto *bound : {&start, &end}) {
      if (temporalBound(*bound, c.model.sourceProfile())) continue;
      report(bound->origin, "Yellowbrick temporal RANGE partition requires date or timestamp bounds");
      valid = false;
    }
    if (step.kind != ExprKind::Interval && step.kind != ExprKind::String) {
      report(step.origin, "Yellowbrick temporal RANGE partition requires an interval step");
      valid = false;
    }
    if (!valid) return {};
    const auto interval = simpleInterval(step);
    if (interval && interval->count <= 0) {
      report(step.origin, "Yellowbrick RANGE partition step must be positive");
      return {};
    }
    if (type->family != TypeFamily::Date) return {};
    lower = isoDay(start.value);
    upper = isoDay(end.value);
    if (!lower || !upper) return {};
    if (*lower > *upper) {
      report(partition.origin, "Yellowbrick RANGE partition start must be at or before its end");
      return {};
    }
    if (!interval) return {};
    const auto unit = asciiUpper(interval->unit);
    if (unit == "DAY" || unit == "DAYS") increment = interval->count;
    else if ((unit == "WEEK" || unit == "WEEKS") &&
             interval->count <= std::numeric_limits<std::int64_t>::max() / 7)
      increment = interval->count * 7;
    else return {};
  }
  if (increment && *increment <= 0) {
    report(step.origin, "Yellowbrick RANGE partition step must be positive");
    return {};
  }
  if (!lower || !upper || !increment) return {};
  if (*lower > *upper) {
    report(partition.origin, "Yellowbrick RANGE partition start must be at or before its end");
    return {};
  }
  const auto distance = static_cast<std::uint64_t>(*upper) - static_cast<std::uint64_t>(*lower);
  const auto last = distance / static_cast<std::uint64_t>(*increment);
  const auto special = (partition.outside ? 2u : 0u) + partition.nulls;
  if (last >= max - special) {
    report(partition.origin, "Yellowbrick RANGE specification produces more than 32767 partitions");
    return {};
  }
  return last + 1 + special;
}

} // namespace


void validateYellowbrickPartitions(Compilation &c, const ModelStatement &query, const TableDefinition &shape) {
  const auto &ddl = *query.ddl;
  const auto &layout = *ddl.yellowbrickLayout;
  if (layout.placement == MppPlacement::Replicated)
    c.report(DiagnosticCode::InvalidQueryShape, layout.partitionOrigin, "Yellowbrick replicated tables cannot be partitioned");
  std::unordered_set<std::string_view> seen;
  std::optional<std::uint64_t> knownProduct = 1;
  for (const auto &partition : layout.partitions) {
    checkStop(c);
    if (!seen.insert(partition.column).second)
      c.report(DiagnosticCode::DuplicateAlias, partition.origin, "duplicate Yellowbrick partition column: " + partition.column);
    const auto column = std::find_if(shape.columns.begin(), shape.columns.end(),
        [&](const auto &definition) { return definition.name == partition.column; });
    if (column == shape.columns.end() && shape.complete)
      c.report(DiagnosticCode::UnknownColumn, partition.origin, "unknown Yellowbrick partition column: " + partition.column);
    const auto *type = column != shape.columns.end() ? column->sqlType.get() : nullptr;
    if (type && !supportsPartitionType(*type, partition.buckets.has_value()))
      c.report(DiagnosticCode::InvalidQueryShape, partition.origin, "column type is incompatible with the Yellowbrick partition strategy");
    if (!query.source && !partition.nulls && type && type->nullability == Nullability::Nullable) {
      const bool primary = std::any_of(ddl.constraints.begin(), ddl.constraints.end(), [&](const auto &key) {
        return key.kind == ConstraintKind::PrimaryKey &&
            std::find(key.columns.begin(), key.columns.end(), partition.column) != key.columns.end();
      });
      if (!primary)
        c.report(DiagnosticCode::InvalidQueryShape, partition.origin, "nullable Yellowbrick partition columns require IS NULL");
    }
    if (const auto count = yellowbrickPartitionCount(c, query, partition, type); count && knownProduct) {
      if (*knownProduct > 250'000 / *count) {
        c.report(DiagnosticCode::InvalidQueryShape, layout.partitionOrigin,
                 "Yellowbrick partition layout produces more than 250000 partitions");
        knownProduct.reset();
      } else {
        *knownProduct *= *count;
      }
    }
  }
}

} // namespace quesail::sql::compiler
