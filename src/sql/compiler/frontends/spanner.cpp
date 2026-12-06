#include "frontends.hpp"
#include "../sql_literal.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <limits>
#include <map>
#include <set>

namespace navidog::sql::compiler {
namespace {
constexpr std::int64_t microsecondsPerDay = 86'400'000'000;

enum class SpannerIntervalUnit { Millennium, Century, Decade, Year, Month, Week, Day, Hour, Minute, Second, Millisecond, Microsecond };
struct UnitSize {
  std::int64_t days, microseconds;
};
constexpr std::array<UnitSize, 12> unitSizes{{
    {360000, 0}, {36000, 0}, {3600, 0}, {360, 0}, {30, 0}, {7, 0}, {1, 0},
    {0, 3'600'000'000}, {0, 60'000'000}, {0, 1'000'000}, {0, 1000}, {0, 1}
}};

bool digit(char byte) { return byte >= '0' && byte <= '9'; }
bool alpha(char byte) { return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z'); }
void skipSpaces(std::string_view &input) {
  const auto first = input.find_first_not_of(" \t\r\n\f\v");
  input.remove_prefix(first == std::string_view::npos ? input.size() : first);
}

struct IntervalNumber {
  std::int64_t integer = 0;
  long double fraction = 0;
  int sign = 1;
};

std::optional<IntervalNumber> intervalNumber(std::string_view &input, bool signedValue = true) {
  IntervalNumber number;
  if (signedValue && !input.empty() && (input.front() == '+' || input.front() == '-')) {
    if (input.front() == '-') number.sign = -1;
    input.remove_prefix(1);
  }
  bool hasDigit = false;
  while (!input.empty() && digit(input.front())) {
    hasDigit = true;
    number.integer = number.integer * 10 + input.front() - '0';
    if (number.integer > std::numeric_limits<std::int32_t>::max()) return {};
    input.remove_prefix(1);
  }
  if (!input.empty() && input.front() == '.') {
    input.remove_prefix(1);
    long double place = .1L;
    while (!input.empty() && digit(input.front())) {
      hasDigit = true;
      number.fraction += place * (input.front() - '0');
      place *= .1L;
      input.remove_prefix(1);
    }
  }
  return hasDigit ? std::optional(number) : std::nullopt;
}

std::optional<SpannerIntervalUnit> intervalUnit(std::string_view input) {
  using Unit = SpannerIntervalUnit;
  const auto end = std::find_if_not(input.begin(), input.end(), alpha);
  const auto label = asciiUpper(input.substr(0, static_cast<std::size_t>(end - input.begin())));
  constexpr std::pair<std::string_view, Unit> names[]{
      {"MIL", Unit::Millennium}, {"MILS", Unit::Millennium}, {"MILLENNIUM", Unit::Millennium}, {"MILLENNIA", Unit::Millennium},
      {"C", Unit::Century}, {"CENT", Unit::Century}, {"CENTURY", Unit::Century}, {"CENTURIES", Unit::Century},
      {"DEC", Unit::Decade}, {"DECS", Unit::Decade}, {"DECADE", Unit::Decade}, {"DECADES", Unit::Decade},
      {"Y", Unit::Year}, {"YR", Unit::Year}, {"YRS", Unit::Year}, {"YEAR", Unit::Year}, {"YEARS", Unit::Year},
      {"MON", Unit::Month}, {"MONS", Unit::Month}, {"MONTH", Unit::Month}, {"MONTHS", Unit::Month},
      {"W", Unit::Week}, {"WEEK", Unit::Week}, {"WEEKS", Unit::Week},
      {"D", Unit::Day}, {"DAY", Unit::Day}, {"DAYS", Unit::Day},
      {"H", Unit::Hour}, {"HR", Unit::Hour}, {"HRS", Unit::Hour}, {"HOUR", Unit::Hour}, {"HOURS", Unit::Hour},
      {"M", Unit::Minute}, {"MIN", Unit::Minute}, {"MINS", Unit::Minute}, {"MINUTE", Unit::Minute}, {"MINUTES", Unit::Minute},
      {"S", Unit::Second}, {"SEC", Unit::Second}, {"SECS", Unit::Second}, {"SECOND", Unit::Second}, {"SECONDS", Unit::Second},
      {"MS", Unit::Millisecond}, {"MSEC", Unit::Millisecond}, {"MSECS", Unit::Millisecond},
      {"MILLISECOND", Unit::Millisecond}, {"MILLISECONDS", Unit::Millisecond},
      {"US", Unit::Microsecond}, {"USEC", Unit::Microsecond}, {"USECS", Unit::Microsecond},
      {"MICROSECOND", Unit::Microsecond}, {"MICROSECONDS", Unit::Microsecond},
  };
  const auto found = std::find_if(std::begin(names), std::end(names),
                                  [&](const auto &item) { return label == item.first; });
  return found == std::end(names) ? std::nullopt : std::optional(found->second);
}

class TtlInterval {
public:
  bool append(IntervalNumber number, SpannerIntervalUnit unit) {
    const auto index = static_cast<std::size_t>(unit);
    if (present[index]) return false;
    present[index] = true;
    const auto size = unitSizes[index];
    const auto wholeMicros = number.integer * size.microseconds;
    const auto extraDays = unit <= SpannerIntervalUnit::Year
        ? std::nearbyint(number.fraction * (size.days / 30)) * 30
        : number.fraction * size.days;
    const auto extraWholeDays = static_cast<std::int64_t>(extraDays);
    days += number.sign * (number.integer * size.days + wholeMicros / microsecondsPerDay + extraWholeDays);
    const auto fractionalMicros = (extraDays - extraWholeDays) * microsecondsPerDay + number.fraction * size.microseconds;
    microseconds += number.sign * (wholeMicros % microsecondsPerDay + std::llround(fractionalMicros));
    days += microseconds / microsecondsPerDay;
    microseconds %= microsecondsPerDay;
    return true;
  }

  bool clock(std::string_view &input, const IntervalNumber &hours) {
    if (hours.fraction != 0 || !append(hours, SpannerIntervalUnit::Hour)) return false;
    input.remove_prefix(1);
    auto minutes = intervalNumber(input, false);
    if (!minutes || minutes->integer >= 60 || minutes->fraction != 0) return false;
    minutes->sign = hours.sign;
    if (!append(*minutes, SpannerIntervalUnit::Minute)) return false;
    if (!input.empty() && input.front() == ':') {
      input.remove_prefix(1);
      auto seconds = intervalNumber(input, false);
      if (!seconds || seconds->integer >= 60) return false;
      seconds->sign = hours.sign;
      if (!append(*seconds, SpannerIntervalUnit::Second)) return false;
    }
    return true;
  }

  std::int64_t days = 0, microseconds = 0;
private:
  std::array<bool, unitSizes.size()> present{};
};

bool parseIsoInterval(std::string_view input, TtlInterval &span) {
  using Unit = SpannerIntervalUnit;
  input.remove_prefix(1);
  const auto date = input;
  if (const auto years = intervalNumber(input, false);
      years && !input.empty() && input.front() == '-') {
    input.remove_prefix(1);
    const auto months = intervalNumber(input, false);
    if (!months || input.empty() || input.front() != '-') return false;
    input.remove_prefix(1);
    const auto days = intervalNumber(input, false);
    if (!days || !span.append(*years, Unit::Year) ||
        !span.append(*months, Unit::Month) || !span.append(*days, Unit::Day)) return false;
    if (input.empty()) return true;
    if (input.front() != 'T') return false;
    input.remove_prefix(1);
    const auto hours = intervalNumber(input, false);
    return hours && !input.empty() && input.front() == ':' && span.clock(input, *hours) && input.empty();
  }
  input = date;
  bool time = false, found = false;
  while (!input.empty()) {
    if (!time && input.front() == 'T') {
      time = true;
      input.remove_prefix(1);
    }
    const auto number = intervalNumber(input);
    if (!number || input.empty()) return false;
    std::optional<Unit> unit;
    if (input.front() == 'M') unit = time ? Unit::Minute : Unit::Month;
    else if (time) {
      if (input.front() == 'H') unit = Unit::Hour;
      if (input.front() == 'S') unit = Unit::Second;
    } else {
      if (input.front() == 'Y') unit = Unit::Year;
      if (input.front() == 'W') unit = Unit::Week;
      if (input.front() == 'D') unit = Unit::Day;
    }
    if (!unit || !span.append(*number, *unit)) return false;
    found = true;
    input.remove_prefix(1);
  }
  return found;
}

bool parsePgInterval(std::string_view input, TtlInterval &span) {
  using Unit = SpannerIntervalUnit;
  if (!input.empty() && input.front() == '@') {
    input.remove_prefix(1);
    skipSpaces(input);
  }
  bool found = false;
  while (!input.empty()) {
    if (found && asciiUpper(input) == "AGO") {
      span.days = -span.days;
      span.microseconds = -span.microseconds;
      return true;
    }
    const auto number = intervalNumber(input);
    if (!number) return false;
    found = true;
    if (!input.empty() && input.front() == ':') {
      if (!span.clock(input, *number)) return false;
    } else if (!input.empty() && input.front() == '-' && number->fraction == 0) {
      input.remove_prefix(1);
      auto months = intervalNumber(input, false);
      if (!months || months->fraction != 0 || months->integer >= 12) return false;
      months->sign = number->sign;
      if (!span.append(*number, Unit::Year) || !span.append(*months, Unit::Month)) return false;
    } else {
      skipSpaces(input);
      auto unit = intervalUnit(input);
      if (unit) {
        const auto end = std::find_if_not(input.begin(), input.end(), alpha);
        input.remove_prefix(static_cast<std::size_t>(end - input.begin()));
      } else if (input.empty() || asciiUpper(input) == "AGO") {
        unit = Unit::Second;
      } else {
        const auto colon = input.find(':');
        if (colon == std::string_view::npos || colon == 0 ||
            !std::all_of(input.begin(), input.begin() + colon, digit)) return false;
        unit = Unit::Day;
      }
      if (!span.append(*number, *unit)) return false;
    }
    skipSpaces(input);
  }
  return found;
}

std::optional<std::int64_t> ttlDays(Compilation &c, std::string_view interval, SourceRange origin) {
  skipSpaces(interval);
  const auto right = interval.find_last_not_of(" \t\r\n\f\v");
  if (right != std::string_view::npos) interval = interval.substr(0, right + 1);
  TtlInterval duration;
  bool valid = false;
  if (!interval.empty()) {
    if (interval.front() == 'P') {
      valid = parseIsoInterval(interval, duration);
    } else {
      valid = parsePgInterval(interval, duration);
    }
  }
  if (!valid)
    c.report(DiagnosticCode::InvalidQueryShape, origin, "invalid Spanner TTL interval");
  else if (duration.days < 0 || (duration.days == 0 && duration.microseconds < 0))
    c.report(DiagnosticCode::InvalidQueryShape, origin, "Spanner TTL interval cannot be negative");
  else if (duration.microseconds)
    c.report(DiagnosticCode::InvalidQueryShape, origin, "Spanner TTL requires a whole number of days");
  else return duration.days;
  return {};
}
} // namespace

std::optional<Statement> SpannerPostgresParser::dialectStatement() {
  return spannerChangeStreamStatement();
}

std::optional<Statement> SpannerGoogleSqlParser::dialectStatement() {
  if (auto stream = spannerChangeStreamStatement()) return stream;
  return GoogleSqlParser::dialectStatement();
}

std::string_view spannerReadArgumentName(SpannerReadArgument slot) {
  constexpr std::array<std::string_view, 5> names{
      "start_timestamp", "end_timestamp", "partition_token", "heartbeat_milliseconds", "read_options"};
  return names.at(static_cast<std::size_t>(slot));
}

bool Parser::spannerChangeReadAhead() const {
  const bool postgres = context_.options.extension == SqlExtension::SpannerPostgres;
  const auto identifier = [&](std::size_t index) -> std::string {
    if (cursor_ + index >= tokens_.size()) return {};
    const auto &token = tokens_[cursor_ + index];
    if (token.kind != TokenKind::Word && token.kind != TokenKind::Identifier) return {};
    return canonicalIdentifier(context_.dialect, token.value, token.kind == TokenKind::Identifier);
  };
  if (completionNameAhead()) nameCompletionProbe_->spannerChangeReadFunction = true;
  if (postgres && (identifier(0) != "spanner" || !at(".", 1))) return false;
  const auto value = identifier(postgres ? 2 : 0);
  return at("(", postgres ? 3 : 1) &&
      (postgres ? value.size() > 10 && value.rfind("read_json_", 0) == 0
                : value.size() > 5 && asciiUpper(value).rfind("READ_", 0) == 0);
}

bool SpannerPostgresParser::dialectRowSourceAhead() const { return spannerChangeReadAhead(); }
TableSource SpannerPostgresParser::dialectRowSource() { return spannerChangeReadSource(); }

bool SpannerGoogleSqlParser::dialectRowSourceAhead() const {
  return spannerChangeReadAhead() || GoogleSqlParser::dialectRowSourceAhead();
}

TableSource SpannerGoogleSqlParser::dialectRowSource() {
  return spannerChangeReadAhead() ? spannerChangeReadSource() : GoogleSqlParser::dialectRowSource();
}

TableSource Parser::spannerChangeReadSource() {
  const auto begin = current().range.begin;
  const bool postgres = context_.options.extension == SqlExtension::SpannerPostgres;
  TableSource source;
  source.name = qualifiedName();
  const auto &last = source.name.back();
  const auto routine = canonicalIdentifier(context_.dialect, context_.ast.identifier(last.identifier), last.quoted);
  auto read = std::make_shared<SpannerChangeRead>();
  read->stream = routine.substr(postgres ? 10 : 5);
  expect("(");
  std::array<bool, 5> seen{};
  bool named = false;
  if (!at(")")) do {
    if (read->arguments.size() >= seen.size()) fail("Spanner change stream functions accept at most five arguments");
    const auto start = current().range.begin;
    if (completionNameAhead()) {
      for (std::size_t i = named ? 0 : read->arguments.size(); i < seen.size(); ++i) {
        if (seen[i]) continue;
        auto label = std::string(spannerReadArgumentName(static_cast<SpannerReadArgument>(i)));
        nameCompletionProbe_->keywords.push_back(std::move(label) + " =>");
      }
      nameCompletionProbe_->keywords.emplace_back("NULL");
    }
    std::size_t slot = read->arguments.size();
    std::string association;
    if (nameToken() && (at("=>", 1) || (postgres && at(":=", 1)))) {
      const auto part = namePart();
      const auto raw = context_.ast.identifier(part.identifier);
      const auto key = postgres && part.quoted ? std::string(raw) : asciiUpper(raw);
      for (slot = 0; slot < seen.size(); ++slot) {
        const auto label = spannerReadArgumentName(static_cast<SpannerReadArgument>(slot));
        if (key == (postgres && part.quoted ? std::string(label) : asciiUpper(label))) break;
      }
      if (slot == seen.size()) {
        context_.report(DiagnosticCode::ExpectedToken, part.range, "unknown Spanner change stream argument");
        throw ParseFailure{};
      }
      association = take().value;
      named = true;
    } else if (named) {
      fail("a positional Spanner change stream argument cannot follow a named argument");
    }
    if (seen[slot]) fail("duplicate Spanner change stream argument");
    seen[slot] = true;
    const auto value = expression();
    requireScalar(value);
    read->arguments.push_back({static_cast<SpannerReadArgument>(slot), value,
                               {start, previous().range.end}, std::move(association)});
  } while (eat(","));
  expect(")");
  read->origin = {begin, previous().range.end};
  source.spannerChangeRead = std::move(read);
  source.alias = alias(true);
  source.range = {begin, previous().range.end};
  return source;
}

SqlType spannerChangeReadArgumentType(Dialect dialect, SpannerReadArgument argument) {
  SqlType type;
  switch (argument) {
  case SpannerReadArgument::StartTimestamp:
  case SpannerReadArgument::EndTimestamp:
    type.family = TypeFamily::Timestamp;
    type.timeZone = TimeZoneKind::With;
    break;
  case SpannerReadArgument::PartitionToken:
  case SpannerReadArgument::ReadOptions:
    type.family = dialect == Dialect::PostgreSQL ? TypeFamily::String : TypeFamily::VarCharacter;
    type.arrayDimensions = argument == SpannerReadArgument::ReadOptions ? 1 : 0;
    break;
  case SpannerReadArgument::HeartbeatMilliseconds:
    type.family = TypeFamily::Integer;
    type.bits = 64;
    type.unsignedInteger = false;
    break;
  }
  return type;
}

TableDefinition spannerChangeReadShape(const ModelTable &table, Dialect dialect) {
  const bool postgres = dialect == Dialect::PostgreSQL;
  static const auto jsonb = [] {
    SqlType type;
    type.opaqueName = {"jsonb"};
    return std::make_shared<const SqlType>(std::move(type));
  }();
  static const auto changeRecord = [] {
    const auto scalar = [](TypeFamily family) {
      SqlType type;
      type.family = family;
      return type;
    };
    const auto array = [](SqlType type) {
      ++type.arrayDimensions;
      return type;
    };
    const auto record = [](std::initializer_list<std::pair<const char *, SqlType>> fields) {
      auto structure = std::make_shared<StructuredSqlType>();
      structure->kind = StructuredTypeKind::Row;
      for (const auto &[name, type] : fields) {
        structure->names.emplace_back(name);
        structure->fields.push_back(type);
      }
      SqlType result;
      result.structured = std::move(structure);
      return result;
    };
    const auto text = scalar(TypeFamily::VarCharacter);
    const auto boolean = scalar(TypeFamily::Boolean);
    const auto integer = spannerChangeReadArgumentType(Dialect::GoogleSql, SpannerReadArgument::HeartbeatMilliseconds);
    const auto timestamp = spannerChangeReadArgumentType(Dialect::GoogleSql, SpannerReadArgument::StartTimestamp);
    SqlType json;
    json.opaqueName = {"JSON"};
    const auto columns = record({{"name", text}, {"type", json}, {"is_primary_key", boolean}, {"ordinal_position", integer}});
    const auto mods = record({{"keys", json}, {"new_values", json}, {"old_values", json}});
    const auto data = record({{"commit_timestamp", timestamp}, {"record_sequence", text},
        {"server_transaction_id", text}, {"is_last_record_in_transaction_in_partition", boolean},
        {"table_name", text}, {"column_types", array(columns)}, {"mods", array(mods)}, {"mod_type", text},
        {"value_capture_type", text}, {"number_of_records_in_transaction", integer},
        {"number_of_partitions_in_transaction", integer}, {"transaction_tag", text}, {"is_system_transaction", boolean}});
    const auto heartbeat = record({{"timestamp", timestamp}});
    const auto child = record({{"token", text}, {"parent_partition_tokens", array(text)}});
    const auto partitions = record({{"start_timestamp", timestamp}, {"record_sequence", text}, {"child_partitions", array(child)}});
    return std::make_shared<const SqlType>(array(record({{"data_change_record", array(data)},
        {"heartbeat_record", array(heartbeat)}, {"child_partitions_record", array(partitions)}})));
  }();
  TableDefinition result;
  result.name = table.name.back();
  result.complete = result.arityKnown = true;
  result.columns.push_back({postgres ? result.name : "ChangeRecord", ValueType::Unknown,
                            postgres ? jsonb : changeRecord});
  return result;
}

namespace {
using StreamInstant = std::pair<std::int64_t, unsigned>;

std::optional<StreamInstant> streamInstant(std::string_view value) {
  if (value.size() < 20 || value[4] != '-' || value[7] != '-' ||
      (value[10] != 'T' && value[10] != 't' && value[10] != ' ') ||
      value[13] != ':' || value[16] != ':') return {};
  const auto number = [&](std::size_t at, std::size_t count) -> std::optional<unsigned> {
    if (at + count > value.size()) return {};
    unsigned result = 0;
    const auto *end = value.data() + at + count;
    const auto parsed = std::from_chars(value.data() + at, end, result);
    if (parsed.ec != std::errc{} || parsed.ptr != end) return {};
    return result;
  };
  const auto y = number(0, 4), m = number(5, 2), d = number(8, 2);
  const auto h = number(11, 2), min = number(14, 2), sec = number(17, 2);
  if (!y || !m || !d || !h || !min || !sec || !*y || !*m || *m > 12 || !*d ||
      *h > 23 || *min > 59 || *sec > 59) return {};
  constexpr std::array<unsigned, 12> monthLength{31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  constexpr std::array<unsigned, 12> beforeMonth{0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
  const bool leap = *y % 4 == 0 && (*y % 100 != 0 || *y % 400 == 0);
  if (*d > monthLength[*m - 1] + (*m == 2 && leap)) return {};
  const std::int64_t years = *y - 1;
  const auto days = years * 365 + years / 4 - years / 100 + years / 400 +
      beforeMonth[*m - 1] + (*m > 2 && leap) + *d - 1;
  std::size_t pos = 19;
  unsigned fraction = 0;
  if (value[pos] == '.') {
    const auto first = ++pos;
    while (pos < value.size() && value[pos] >= '0' && value[pos] <= '9') ++pos;
    const auto count = pos - first;
    if (!count || count > 9) return {};
    fraction = *number(first, count);
    for (auto digits = count; digits < 9; ++digits) fraction *= 10;
  }
  auto instant = days * 86400 + *h * 3600 + *min * 60 + *sec;
  if (pos + 1 == value.size() && (value[pos] == 'Z' || value[pos] == 'z')) return StreamInstant{instant, fraction};
  if (value.size() - pos != 6 || (value[pos] != '-' && value[pos] != '+') || value[pos + 3] != ':') return {};
  const auto offsetHour = number(pos + 1, 2), offsetMinute = number(pos + 4, 2);
  if (!offsetHour || !offsetMinute || *offsetHour > 23 || *offsetMinute > 59) return {};
  const auto offset = static_cast<std::int64_t>(*offsetHour * 3600 + *offsetMinute * 60);
  instant += value[pos] == '+' ? -offset : offset;
  return StreamInstant{instant, fraction};
}
}

void validateSpannerChangeReads(Compilation &c) {
  const bool postgres = c.options.extension == SqlExtension::SpannerPostgres;
  const std::set<QueryId> roots(c.model.roots.begin(), c.model.roots.end());
  using Slot = SpannerReadArgument;
  for (const auto &query : c.model.queries) {
    checkStop(c);
    for (const auto &table : query.tables) {
      if (!table.spannerChangeRead) continue;
      const auto &read = *table.spannerChangeRead;
      const auto &column = table.definition->columns.front().name;
      const auto report = [&](SourceRange range, std::string message) {
        c.report(DiagnosticCode::InvalidQueryShape, range, std::move(message));
      };
      bool projection = false;
      if (query.projections.size() == 1) {
        const auto &projected = query.projections.front();
        const auto &value = query.expressions.at(projected.expression);
        const bool named = value.kind == ExprKind::Name && !value.name.empty() &&
            (postgres ? value.name.back() == column : value.name.size() == 1 && asciiUpper(value.name.front()) == "CHANGERECORD");
        projection = (named || (value.kind == ExprKind::Star && value.name.empty())) &&
            (projected.alias.empty() || projected.implicitAlias) && projected.excludedColumns.empty() &&
            projected.replacements.empty() && projected.renames.empty();
      }
      if (!roots.count(query.id) || query.kind != StatementKind::Select || query.tables.size() != 1 ||
          query.relations.size() != 1 || !table.alias.empty() || !projection || query.distinct ||
          query.where || query.having || query.qualify || query.limit || query.offset ||
          !query.ctes.empty() || !query.groupBy.empty() || !query.groupingSets.empty() ||
          !query.orderBy.empty() || !query.namedWindows.empty() || !query.distinctOn.empty())
        report(read.origin, "Spanner change stream readers require a standalone SELECT of the record column");
      std::array<const ModelExpression *, 5> arguments{};
      std::array<std::optional<StreamInstant>, 2> bounds{};
      for (const auto &argument : read.arguments) {
        const auto slot = static_cast<std::size_t>(argument.slot);
        const auto &input = query.expressions.at(argument.expression);
        arguments[slot] = &input;
        auto *value = &input;
        while ((value->kind == ExprKind::Cast || value->kind == ExprKind::Unary) && value->operands.size() == 1) {
          if (value->kind == ExprKind::Unary && value->value != "-" && value->value != "+") break;
          value = &query.expressions.at(value->operands.front());
        }
        if (value->kind == ExprKind::Null &&
            (argument.slot == Slot::StartTimestamp || argument.slot == Slot::HeartbeatMilliseconds)) {
          report(input.origin, std::string(spannerReadArgumentName(argument.slot)) + " must not be NULL");
          continue;
        }
        if (argument.slot == Slot::ReadOptions && value->kind != ExprKind::Null && value->kind != ExprKind::Parameter) {
          report(input.origin, "Spanner change stream read_options must be NULL");
          continue;
        }
        if (value->kind != ExprKind::String && value->kind != ExprKind::Number && value->kind != ExprKind::Null &&
            value->kind != ExprKind::Parameter && value->kind != ExprKind::TypedLiteral) {
          report(input.origin, "Spanner change stream arguments must be literals or parameters");
          continue;
        }
        const auto type = c.model.types.get(input.sqlType);
        const auto expected = spannerChangeReadArgumentType(c.dialect, argument.slot);
        const bool known = type.family != TypeFamily::Unknown && type.family != TypeFamily::Null;
        const bool text = type.family == TypeFamily::String || type.family == TypeFamily::VarCharacter ||
            type.family == TypeFamily::Character;
        const bool implicitString = input.kind == ExprKind::String &&
            (slot < 2 || (postgres && argument.slot == Slot::HeartbeatMilliseconds));
        const bool textExpected = argument.slot == Slot::PartitionToken || argument.slot == Slot::ReadOptions;
        if (known && (type.arrayDimensions != expected.arrayDimensions ||
            !(type.family == expected.family || (text && (implicitString || textExpected))))) {
          report(input.origin, "invalid type for Spanner change stream argument " + std::string(spannerReadArgumentName(argument.slot)));
          continue;
        }
        if (slot < bounds.size() && (value->kind == ExprKind::String || value->kind == ExprKind::TypedLiteral))
          bounds[slot] = streamInstant(value->value);
        if (argument.slot == Slot::HeartbeatMilliseconds &&
            (value->kind == ExprKind::Number || value->kind == ExprKind::String)) {
          const bool minus = input.kind == ExprKind::Unary && input.value == "-";
          const auto count = googleSqlInteger(value->value, minus);
          if (count && (*count < 100 || *count > 300000))
            report(input.origin, "Spanner heartbeat_milliseconds must be between 100 and 300000");
        }
      }
      for (const auto slot : {Slot::StartTimestamp, Slot::HeartbeatMilliseconds})
        if (!arguments[static_cast<std::size_t>(slot)])
          report(read.origin, "Spanner change stream readers require " + std::string(spannerReadArgumentName(slot)));
      if (bounds[0] && bounds[1] && *bounds[1] < *bounds[0])
        report(arguments[1]->origin, "Spanner stream end_timestamp must be on or after start_timestamp");
    }
    for (const auto &value : query.expressions) {
      if (value.kind != ExprKind::Call) continue;
      if (postgres && value.name.size() == 2 && value.name.front() == "spanner" &&
          value.name.back().rfind("read_json_", 0) == 0)
        c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                 "Spanner stream readers are available only as a standalone FROM source");
    }
  }
}

std::optional<Statement> Parser::spannerChangeStreamStatement() {
  if ((!at("CREATE") && !at("ALTER") && !at("DROP")) || !at("CHANGE", 1) || !at("STREAM", 2))
    return {};
  const bool postgres = context_.options.extension == SqlExtension::SpannerPostgres;
  const bool create = at("CREATE"), drop = at("DROP");
  const auto begin = take().range.begin;
  expect("CHANGE");
  expect("STREAM");
  auto stream = std::make_shared<SpannerStreamSyntax>();
  stream->action = create ? SpannerStreamAction::Create : SpannerStreamAction::Drop;
  if ((create || drop) && eat("IF")) {
    if (create) expect("NOT");
    expect("EXISTS");
    stream->guarded = true;
  }
  if (completionNameAhead() && (create || drop) && !stream->guarded)
    nameCompletionProbe_->keywords.emplace_back(create ? "IF NOT EXISTS" : "IF EXISTS");
  stream->name = create ? qualifiedName() : referencedName(NameCompletionKind::SpannerChangeStream);
  const auto tracking = [&] {
    if (completionNameAhead()) nameCompletionProbe_->keywords.emplace_back("ALL");
    if (eat("ALL")) {
      stream->tracking = SpannerStreamTracking::All;
      return;
    }
    stream->tracking = SpannerStreamTracking::Tables;
    do {
      syntaxNode();
      auto &target = stream->targets.emplace_back();
      target.origin.begin = current().range.begin;
      target.table = referencedName(NameCompletionKind::SpannerStreamRelation);
      if (eat("(")) {
        auto &columns = target.columns.emplace();
        if (!eat(")")) {
          do {
            syntaxNode();
            noteTableColumn(target.table);
            if (completionNameAhead()) {
              auto &selected = nameCompletionProbe_->spannerStreamSelectedColumns.emplace();
              for (const auto &column : columns)
                selected.push_back(canonicalIdentifier(context_.dialect,
                    context_.ast.identifier(column.identifier), column.quoted));
            }
            columns.push_back(namePart());
          } while (eat(","));
          expect(")");
        }
      }
      target.origin.end = previous().range.end;
    } while (eat(","));
  };
  static constexpr std::array<std::string_view, 7> optionNames{
      "RETENTION_PERIOD", "VALUE_CAPTURE_TYPE", "EXCLUDE_TTL_DELETES", "EXCLUDE_INSERT",
      "EXCLUDE_UPDATE", "EXCLUDE_DELETE", "ALLOW_TXN_EXCLUSION"};
  const auto options = [&](bool reset) {
    expect("(");
    std::array<bool, optionNames.size()> seen{};
    do {
      syntaxNode();
      if (completionNameAhead())
        for (std::size_t i = 0; i < optionNames.size(); ++i)
          if (reset || !seen[i]) nameCompletionProbe_->keywords.emplace_back(optionNames[i]);
      const auto name = asciiUpper(current().value);
      const auto found = std::find(optionNames.begin(), optionNames.end(), name);
      if ((current().kind != TokenKind::Word && current().kind != TokenKind::Identifier) ||
          found == optionNames.end())
        fail("unknown Spanner change stream option");
      const auto origin = take().range;
      const auto ordinal = static_cast<std::size_t>(found - optionNames.begin());
      if (!reset && seen[ordinal]) fail("duplicate Spanner change stream option: " + name);
      seen[ordinal] = true;
      SpannerStreamOption option{static_cast<SpannerStreamOptionKind>(ordinal), {}, origin};
      if (!reset) {
        expect("=");
        if (!eat("NULL")) {
          const auto &value = current();
          const auto invalid = [&](const char *message) {
            context_.report(DiagnosticCode::InvalidQueryShape, value.range, message);
            throw ParseFailure{};
          };
          if (option.kind == SpannerStreamOptionKind::RetentionPeriod) {
            if (value.kind != TokenKind::String || value.value.size() < 2)
              invalid("Spanner retention_period requires a quoted duration");
            constexpr std::array<char, 4> units{'s', 'm', 'h', 'd'};
            constexpr std::array<std::uint32_t, 4> sizes{1, 60, 3600, 86400};
            const auto unit = std::find(units.begin(), units.end(), value.value.back());
            const auto end = value.value.data() + value.value.size() - 1;
            std::uint32_t amount = 0;
            const auto parsed = std::from_chars(value.value.data(), end, amount);
            if (unit == units.end() || parsed.ec != std::errc{} || parsed.ptr != end)
              invalid("Spanner retention_period must be an integer duration with s, m, h or d units");
            const auto seconds = std::uint64_t(amount) * sizes[static_cast<std::size_t>(unit - units.begin())];
            if (seconds < 86400 || seconds > 30 * 86400)
              invalid("Spanner retention_period must be between 24 hours and 30 days");
            option.value = SpannerStreamDuration{value.value, static_cast<std::uint32_t>(seconds)};
          } else if (option.kind == SpannerStreamOptionKind::ValueCaptureType) {
            constexpr std::array<std::string_view, 4> captureNames{
                "OLD_AND_NEW_VALUES", "NEW_ROW", "NEW_VALUES", "NEW_ROW_AND_OLD_VALUES"};
            const auto capture = std::find(captureNames.begin(), captureNames.end(), value.value);
            if (value.kind != TokenKind::String || capture == captureNames.end())
              invalid("invalid Spanner value_capture_type");
            option.value = static_cast<SpannerStreamCapture>(capture - captureNames.begin());
          } else {
            const auto boolean = asciiUpper(value.value);
            const bool yes = boolean == "TRUE" || (value.kind == TokenKind::String &&
                (boolean == "ON" || boolean == "YES" || boolean == "1" || boolean == "T"));
            const bool no = boolean == "FALSE" || (value.kind == TokenKind::String &&
                (boolean == "OFF" || boolean == "NO" || boolean == "0" || boolean == "F"));
            if ((value.kind != TokenKind::Word && !(postgres && value.kind == TokenKind::String)) || (!yes && !no))
              invalid("Spanner change stream filter option requires a Boolean");
            option.value = yes;
          }
          take();
        }
        option.origin.end = previous().range.end;
      }
      stream->options.push_back(std::move(option));
    } while (eat(","));
    expect(")");
  };
  if (create) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.emplace_back("FOR");
    if (eat("FOR")) tracking();
    const auto keyword = postgres ? "WITH" : "OPTIONS";
    if (completionNameAhead()) nameCompletionProbe_->keywords.emplace_back(keyword);
    if (eat(keyword)) options(false);
    else if (!postgres && at("WITH")) fail("Spanner GoogleSQL change streams use OPTIONS");
  } else if (!drop) {
    if (completionNameAhead()) {
      nameCompletionProbe_->keywords = {"SET", "DROP FOR ALL"};
      if (postgres) nameCompletionProbe_->keywords.emplace_back("RESET");
    }
    if (eat("SET")) {
      if (completionNameAhead()) {
        nameCompletionProbe_->keywords.emplace_back("FOR");
        if (!postgres) nameCompletionProbe_->keywords.emplace_back("OPTIONS");
      }
      if (eat("FOR")) {
        stream->action = SpannerStreamAction::SetTracking;
        tracking();
      } else {
        if (!postgres) expect("OPTIONS");
        stream->action = SpannerStreamAction::SetOptions;
        options(false);
      }
    } else if (eat("DROP")) {
      expect("FOR");
      expect("ALL");
      stream->action = SpannerStreamAction::DropTracking;
    } else if (postgres) {
      expect("RESET");
      stream->action = SpannerStreamAction::ResetOptions;
      options(true);
    } else {
      fail("Spanner GoogleSQL ALTER CHANGE STREAM requires SET FOR, SET OPTIONS or DROP FOR ALL");
    }
  }
  stream->origin = {begin, previous().range.end};
  Statement statement;
  statement.kind = StatementKind::SpannerChangeStream;
  statement.spannerChangeStream = std::move(stream);
  return statement;
}

void Parser::spannerViewDefinition(Statement &statement, DdlSyntax &ddl) {
  const bool postgres = context_.options.extension == SqlExtension::SpannerPostgres;
  if (statement.kind != StatementKind::Create)
    fail("Spanner changes a view definition with CREATE OR REPLACE VIEW");
  if (ddl.name.size() > 2) fail("Spanner view names permit a single schema qualifier");
  if (at("(")) fail("Spanner view column names belong inside the SELECT list");
  const auto offer = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  auto &security = ddl.spannerViewSecurity.emplace();
  security.origin = {current().range.begin, current().range.begin};
  if (postgres) offer({"SQL SECURITY", "WITH", "AS"});
  else offer({"SQL SECURITY"});
  if (postgres && eat("WITH")) {
    expect("(");
    offer({"security_invoker"});
    const auto option = namePart();
    if (asciiUpper(context_.ast.identifier(option.identifier)) != "SECURITY_INVOKER")
      fail("Spanner CREATE VIEW supports only the security_invoker option");
    security.postgresInvokerOption = true;
    if (eat("=")) {
      offer({"TRUE", "FALSE", "ON", "OFF"});
      const auto value = asciiUpper(current().value);
      if (value == "TRUE" || value == "ON" || value == "YES" || value == "1")
        security.postgresInvokerOption = true;
      else if (value == "FALSE" || value == "OFF" || value == "NO" || value == "0")
        security.postgresInvokerOption = false;
      else fail("Spanner security_invoker requires a Boolean option value");
      take();
    }
    expect(")");
    security.origin.end = previous().range.end;
    offer({"SQL SECURITY", "AS"});
  }
  if (eat("SQL")) {
    offer({"SECURITY"});
    expect("SECURITY");
    offer({"INVOKER", "DEFINER"});
    security.explicitClause = true;
    if (eat("DEFINER")) security.mode = SpannerViewSecurityMode::Definer;
    else expect("INVOKER");
    security.origin.end = previous().range.end;
    offer({"AS"});
  } else if (!postgres) {
    fail("Spanner GoogleSQL views require SQL SECURITY INVOKER or DEFINER");
  }
  expect("AS");
  offer({"SELECT", "WITH"});
  statement.source = storeQuery(select(false, true));
  if (at("WITH")) fail("Spanner views do not accept WITH CHECK OPTION");
}

Parser::DmlGrammar SpannerPostgresParser::dmlGrammar() const {
  auto grammar = PostgreSQLParser::dmlGrammar();
  grammar.updateFrom = false;
  grammar.deleteUsing = false;
  grammar.defaultValues = false;
  return grammar;
}

bool SpannerPostgresParser::customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &column) {
  if (!eat("HIDDEN")) return false;
  if (column.visibility) fail("duplicate Spanner HIDDEN column option");
  column.visibility = ColumnVisibility{false, previous().range};
  return true;
}

bool SpannerPostgresParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  if (at("TTL")) {
    if (ddl.spannerTtl) fail("duplicate Spanner TTL clause");
    ttl(ddl, SpannerTtlAction::Create, current().range.begin);
    return true;
  }
  if (!at("INTERLEAVE")) return false;
  if (ddl.spannerTtl) fail("Spanner INTERLEAVE must precede TTL");
  if (ddl.spannerInterleave) fail("duplicate Spanner INTERLEAVE clause");
  ddl.spannerInterleave = spannerInterleaveClause();
  return true;
}

BasicSpannerInterleave<QualifiedName> Parser::spannerInterleaveClause() {
  const auto begin = current().range.begin;
  expect("INTERLEAVE");
  expect("IN");
  BasicSpannerInterleave<QualifiedName> layout;
  layout.enforceParent = eat("PARENT");
  layout.parent = referencedName(NameCompletionKind::Table);
  if (at("ON") && at("DELETE", 1)) {
    take();
    take();
    if (!layout.enforceParent)
      fail("Spanner ON DELETE requires INTERLEAVE IN PARENT", DiagnosticCode::InvalidQueryShape);
    if (eat("CASCADE")) layout.onDelete = ReferenceAction::Cascade;
    else {
      expect("NO");
      expect("ACTION");
      layout.onDelete = ReferenceAction::NoAction;
    }
  }
  layout.origin = {begin, previous().range.end};
  return layout;
}

bool SpannerGoogleSqlParser::customConstraintColumns(BasicConstraint<NamePart, QualifiedName> &key) {
  if (key.kind != ConstraintKind::PrimaryKey) return false;
  if (key.name) fail("Spanner does not support naming the primary key");
  expect("(");
  if (!at(")")) do {
    syntaxNode();
    key.columns.push_back(namePart());
    auto &direction = key.spannerKeyDescending.emplace_back();
    if (eat("ASC")) direction = false;
    else if (eat("DESC")) direction = true;
  } while (eat(","));
  expect(")");
  return true;
}

bool SpannerGoogleSqlParser::createDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  if (ddl.orReplace || ddl.temporary || ddl.unlogged || ddl.unique)
    fail("invalid Spanner CREATE TABLE prefix");
  if (ddl.name.size() > 2) fail("a Spanner table name permits one schema qualifier");
  expect("(");
  while (!at(")")) {
    if (at("UNIQUE")) fail("Spanner uses CREATE UNIQUE INDEX for unique keys");
    if (constraintStart()) ddl.constraints.push_back(constraintSpec());
    else ddl.definitions.push_back(columnSpec());
    if (!eat(",")) break;
  }
  expect(")");
  if (completionNameAhead())
    nameCompletionProbe_->keywords = {"PRIMARY KEY", ", INTERLEAVE IN", ", ROW DELETION POLICY"};
  if (at("PRIMARY")) ddl.constraints.push_back(constraintSpec());
  if (at(",") && at("INTERLEAVE", 1)) {
    take();
    ddl.spannerInterleave = spannerInterleaveClause();
  }
  if (at(",") && at("ROW", 1) && at("DELETION", 2)) {
    take();
    rowDeletionPolicy(ddl, SpannerTtlAction::Create, current().range.begin);
  }
  if (at("INTERLEAVE")) fail("Spanner GoogleSQL requires a comma before INTERLEAVE");
  if (at("ROW") && at("DELETION", 1))
    fail("Spanner GoogleSQL requires a comma before ROW DELETION POLICY");
  if (at(",") && (at("INTERLEAVE", 1) || at("ROW", 1)))
    fail("Spanner requires INTERLEAVE before ROW DELETION POLICY and allows each clause once");
  return true;
}

void SpannerGoogleSqlParser::rowDeletionPolicy(DdlSyntax &ddl, SpannerTtlAction action, std::size_t begin) {
  expect("ROW");
  expect("DELETION");
  expect("POLICY");
  auto &policy = ddl.spannerTtl.emplace();
  policy.action = action;
  if (action != SpannerTtlAction::Drop) {
    expect("(");
    expect("OLDER_THAN");
    expect("(");
    noteTableColumn(ddl.name);
    policy.column = namePart();
    policy.columnOrigin = policy.column->range;
    expect(",");
    expect("INTERVAL");
    policy.intervalOrigin.begin = current().range.begin;
    const bool negative = eat("-");
    if (current().kind != TokenKind::Number || !googleSqlIntegerToken(current().value) ||
        (negative && previous().range.end != current().range.begin))
      fail("Spanner ROW DELETION POLICY requires a whole integer day count");
    auto amount = take();
    policy.interval = negative ? "-" + amount.value : std::move(amount.value);
    policy.intervalOrigin.end = amount.range.end;
    expect("DAY");
    expect(")");
    expect(")");
  }
  policy.origin = {begin, previous().range.end};
}

bool SpannerGoogleSqlParser::alterDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  const auto begin = current().range.begin;
  if (at("ROW", 1) && at("DELETION", 2)) {
    if (eat("ADD")) rowDeletionPolicy(ddl, SpannerTtlAction::Add, begin);
    else if (eat("REPLACE")) rowDeletionPolicy(ddl, SpannerTtlAction::Alter, begin);
    else if (eat("DROP")) rowDeletionPolicy(ddl, SpannerTtlAction::Drop, begin);
    else return false;
    if (at(",")) fail("a row deletion policy change must be the only ALTER TABLE action");
    return true;
  }
  if (!at("ALTER") || !at("COLUMN", 1) || at("SET", 3) || at("DROP", 3)) return false;
  expect("ALTER");
  expect("COLUMN");
  noteTableColumn(ddl.name);
  auto &action = ddl.actions.emplace_back();
  action.kind = AlterKind::AlterType;
  action.name = namePart();
  action.type = typeSpec();
  if (eat("NOT")) {
    expect("NULL");
    action.nullable = false;
  }
  if (at(",")) fail("a Spanner column type change must be the only ALTER TABLE action");
  action.origin = {begin, previous().range.end};
  return true;
}

void validateSpannerGoogleTable(Compilation &c, const ModelDdl &ddl, const DdlSyntax &syntax) {
  std::map<std::string_view, std::size_t, std::less<>> columns;
  std::set<std::string> foldedColumns;
  for (std::size_t i = 0; i < syntax.definitions.size(); ++i) {
    checkStop(c);
    const auto &column = syntax.definitions[i];
    const std::string_view name = c.ast.identifier(column.name.identifier);
    if (!foldedColumns.insert(asciiUpper(name)).second)
      c.report(DiagnosticCode::InvalidQueryShape, column.name.range, "duplicate Spanner column: " + std::string(name));
    columns.emplace(name, i);
    if (column.nullable == true)
      c.report(DiagnosticCode::InvalidQueryShape, column.nullabilityOrigin, "Spanner columns are nullable by default; use NOT NULL for a constraint");
    for (const auto &constraint : column.constraints)
      if (constraint.kind != ConstraintKind::PrimaryKey || constraint.name)
        c.report(DiagnosticCode::InvalidQueryShape, constraint.origin, "only an unnamed PRIMARY KEY can be declared inline in Spanner");
  }
  const BasicConstraint<NamePart, QualifiedName> *primary = nullptr;
  const auto collect = [&](const auto &constraints) {
    for (const auto &constraint : constraints) {
      if (constraint.kind == ConstraintKind::Unique)
        c.report(DiagnosticCode::InvalidQueryShape, constraint.origin, "Spanner uses CREATE UNIQUE INDEX for unique keys");
      if (constraint.kind != ConstraintKind::PrimaryKey) continue;
      if (primary)
        c.report(DiagnosticCode::InvalidQueryShape, constraint.origin, "a Spanner table may specify PRIMARY KEY only once");
      else
        primary = &constraint;
    }
  };
  for (const auto &column : syntax.definitions) collect(column.constraints);
  collect(syntax.constraints);
  if (!primary) return;
  if (primary->columns.size() > 16)
    c.report(DiagnosticCode::InvalidQueryShape, primary->origin, "Spanner primary keys support at most 16 columns");
  std::set<std::string_view> used;
  for (const auto &part : primary->columns) {
    checkStop(c);
    const std::string_view name = c.ast.identifier(part.identifier);
    const auto column = columns.find(name);
    if (column == columns.end()) {
      c.report(DiagnosticCode::UnknownColumn, part.range, "unknown Spanner primary-key column: " + std::string(name));
      continue;
    }
    if (!used.insert(name).second)
      c.report(DiagnosticCode::InvalidQueryShape, part.range, "duplicate Spanner primary-key column: " + std::string(name));
    const auto &type = ddl.definitions[column->second].type;
    const auto resolved = resolveDeclaredType(type, c.model.sourceProfile(), TypeUse::Declaration);
    if (resolved.type.arrayDimensions || (type.name.size() == 1 &&
        (asciiUpper(type.name.front()) == "JSON" || asciiUpper(type.name.front()) == "FLOAT32")))
      c.report(DiagnosticCode::InvalidQueryShape, part.range, "Spanner primary keys cannot use this column type");
  }
}

void SpannerPostgresParser::ttl(DdlSyntax &ddl, SpannerTtlAction action, std::size_t begin) {
  expect("TTL");
  auto &policy = ddl.spannerTtl.emplace();
  policy.action = action;
  if (action != SpannerTtlAction::Drop) {
    expect("INTERVAL");
    if (current().kind != TokenKind::String) fail("Spanner TTL requires a quoted interval");
    if (current().value.size() > 4096) fail("Spanner TTL interval is too long", DiagnosticCode::ResourceLimit);
    auto interval = take();
    policy.interval = std::move(interval.value);
    policy.intervalOrigin = interval.range;
    expect("ON");
    policy.column = namePart();
    policy.columnOrigin = policy.column->range;
  }
  policy.origin = {begin, previous().range.end};
}

bool SpannerPostgresParser::alterDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || !at("TTL", 1)) return false;
  const auto begin = current().range.begin;
  if (eat("ADD")) ttl(ddl, SpannerTtlAction::Add, begin);
  else if (eat("ALTER")) ttl(ddl, SpannerTtlAction::Alter, begin);
  else if (eat("DROP")) ttl(ddl, SpannerTtlAction::Drop, begin);
  else return false;
  if (at(",")) fail("a Spanner TTL change must be the only ALTER TABLE action");
  return true;
}

void SpannerPostgresParser::customIndexTail(DdlSyntax &ddl) {
  if (!eat("INTERLEAVE")) return;
  const auto begin = previous().range.begin;
  expect("IN");
  auto &layout = ddl.spannerIndexInterleave.emplace();
  layout.parent = referencedName(NameCompletionKind::Table);
  layout.origin = {begin, previous().range.end};
}

void SpannerPostgresParser::validateDialectStatement(const Statement &statement) {
  if (statement.kind == StatementKind::Create && statement.ddl &&
      statement.ddl->object == ObjectKind::Table && (statement.ddl->temporary || statement.ddl->unlogged))
    fail("Spanner requires a persistent CREATE TABLE", DiagnosticCode::UnsupportedSyntax);
  if (statement.kind == StatementKind::Alter && statement.ddl && statement.ddl->object == ObjectKind::Table) {
    const auto &actions = statement.ddl->actions;
    const auto normalizedName = [&](const NamePart &name) {
      return canonicalIdentifier(context_.dialect, context_.ast.identifier(name.identifier), name.quoted);
    };
    const bool combinedAlter = actions.size() == 2 && actions[0].kind == AlterKind::AlterType &&
        (actions[1].kind == AlterKind::SetNotNull || actions[1].kind == AlterKind::DropNotNull) &&
        actions[0].name && actions[1].name && normalizedName(*actions[0].name) == normalizedName(*actions[1].name);
    if (actions.size() > 1 && !combinedAlter) {
      context_.report(DiagnosticCode::UnsupportedSyntax, actions[1].origin,
                      "Spanner permits a second ALTER action only to change nullability after retyping the same column");
      throw ParseFailure{};
    }
    if (!actions.empty() && actions.front().kind == AlterKind::RenameColumn) {
      context_.report(DiagnosticCode::UnsupportedSyntax, actions.front().origin,
                      "Spanner PostgreSQL does not support RENAME COLUMN");
      throw ParseFailure{};
    }
  }
  if (statement.conflicts.empty()) return;
  const auto &conflict = statement.conflicts.front();
  const bool nonColumnTarget = std::any_of(conflict.targets.begin(), conflict.targets.end(), [&](const auto &target) {
    const auto &column = context_.ast.expression(target.expression);
    return column.kind != ExprKind::Name || column.name.size() != 1 || target.parenthesized ||
           !target.collation.empty() || !target.operatorClass.empty() || target.sort != ConflictSort::Unspecified;
  });
  if (!conflict.constraint && !conflict.targetWhere && !conflict.where && !nonColumnTarget) return;
  context_.report(DiagnosticCode::UnsupportedSyntax, conflict.origin,
                  "Spanner ON CONFLICT accepts primary-key columns and an unconditional action");
  throw ParseFailure{};
}

namespace {
const ColumnDefinition *findColumn(const TableDefinition &table, std::string_view name) {
  const auto found = std::find_if(table.columns.begin(), table.columns.end(),
                                  [&](const auto &column) { return column.name == name; });
  return found == table.columns.end() ? nullptr : &*found;
}

void validateSpannerIndex(Compilation &c, const ModelStatement &query, const TableDefinition *source,
                          const CatalogSnapshot *catalog) {
  const auto &ddl = *query.ddl;
  std::set<std::string_view> keyColumns, storedColumns, filteredColumns;
  const bool knownPrimaryKey = source && source->primaryKeyKnown;
  const auto primaryContains = [&](std::string_view name) {
    return knownPrimaryKey &&
        std::find(source->primaryKey.begin(), source->primaryKey.end(), name) != source->primaryKey.end();
  };
  for (const auto &key : ddl.keys) {
    const auto &expr = query.expressions.at(key.expression);
    if (expr.kind == ExprKind::Name && expr.name.size() == 1) keyColumns.insert(expr.name.front());
  }
  for (const auto &name : ddl.includeColumns) {
    checkStop(c);
    if (keyColumns.count(name) || !storedColumns.insert(name).second || primaryContains(name))
      c.report(DiagnosticCode::InvalidQueryShape, query.origin,
               "Spanner stored index column is repeated or is already a key: " + name);
  }
  std::vector<ExprId> predicates;
  if (ddl.predicate) predicates.push_back(ddl.predicate);
  while (!predicates.empty()) {
    checkStop(c);
    const auto &expr = query.expressions.at(predicates.back());
    predicates.pop_back();
    if (expr.kind == ExprKind::Binary && expr.value == "AND") {
      predicates.insert(predicates.end(), expr.operands.begin(), expr.operands.end());
    } else if (expr.kind == ExprKind::IsNull && expr.value == "IS NOT NULL" && expr.operands.size() == 1) {
      const auto &column = query.expressions.at(expr.operands.front());
      if (column.kind == ExprKind::Name && column.name.size() == 1) {
        const auto &name = column.name.front();
        if (keyColumns.count(name) || storedColumns.count(name) || primaryContains(name) || !knownPrimaryKey)
          filteredColumns.insert(name);
        else c.report(DiagnosticCode::InvalidQueryShape, column.origin,
                      "Spanner index predicate column must be an index key or INCLUDE column: " + name);
      } else {
        c.report(DiagnosticCode::InvalidQueryShape, expr.origin,
                 "Spanner index predicates require a column name before IS NOT NULL");
      }
    } else {
      c.report(DiagnosticCode::InvalidQueryShape, expr.origin,
               "Spanner index predicates allow only column IS NOT NULL conditions combined with AND");
    }
  }

  if (!ddl.spannerIndexInterleave || !catalog || !catalog->current()) return;
  const auto &interleave = *ddl.spannerIndexInterleave;
  const auto parent = catalog->findTable(query.context, interleave.parent);
  if (!parent) {
    if (catalog->tableLookupComplete(query.context, interleave.parent))
      c.report(DiagnosticCode::UnknownTable, interleave.origin, "Spanner index interleave parent is not in the catalog");
    return;
  }
  if (parent->kindKnown && parent->kind != ObjectKind::Table) {
    c.report(DiagnosticCode::InvalidQueryShape, interleave.origin, "Spanner index interleave parent must be a table");
    return;
  }
  if (!parent->primaryKeyKnown) return;
  if (parent->primaryKey.size() > ddl.keys.size()) {
    c.report(DiagnosticCode::InvalidQueryShape, interleave.origin, "Spanner index keys must start with the full parent primary key");
    return;
  }
  for (std::size_t i = 0; i < parent->primaryKey.size(); ++i) {
    checkStop(c);
    const auto &key = ddl.keys[i];
    const auto &expression = query.expressions.at(key.expression);
    if (key.descending)
      c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
               "Spanner index key order must match the ascending parent primary key");
    if (!source || expression.kind != ExprKind::Name || expression.name.size() != 1) continue;
    const auto *srcColumn = findColumn(*source, expression.name.front());
    const auto *pkColumn = findColumn(*parent, parent->primaryKey[i]);
    if (!srcColumn || !pkColumn || !srcColumn->sqlType || !pkColumn->sqlType) continue;
    const auto &src = *srcColumn->sqlType;
    const auto &pk = *pkColumn->sqlType;
    if (src.family != TypeFamily::Unknown && pk.family != TypeFamily::Unknown &&
        (src.family != pk.family || src.arrayDimensions != pk.arrayDimensions ||
         (src.bits && pk.bits && src.bits != pk.bits) ||
         (src.length && pk.length && src.length != pk.length))) {
      c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
               "Spanner index key type must match the corresponding parent primary-key type");
    }
    if (src.nullability == Nullability::Nullable &&
        (pkColumn->nonNullKnown || pk.nullability == Nullability::NotNull) &&
        !filteredColumns.count(expression.name.front()))
      c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
               "Spanner interleaved index key may be null where the parent primary key is not");
  }
}
} // namespace

bool possibleSpannerTtlColumn(const SqlType *type) {
  return !type || type->family == TypeFamily::Unknown ||
         (type->family == TypeFamily::Timestamp && !type->arrayDimensions &&
          type->timeZone != TimeZoneKind::Without);
}

std::optional<Diagnostic> checkSpannerTtl(const TableDefinition &table, const BasicSpannerTtl<std::string> &policy) {
  if (table.spannerTtlColumn) {
    const bool present = !table.spannerTtlColumn->empty();
    if (present && policy.action == SpannerTtlAction::Add)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, policy.origin, "Spanner table already has a TTL policy"};
    if (!present && (policy.action == SpannerTtlAction::Alter || policy.action == SpannerTtlAction::Drop))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, policy.origin, "Spanner table has no TTL policy to change"};
  }
  if (policy.column) {
    const auto *column = findColumn(table, *policy.column);
    if (!column && table.complete && table.arityKnown)
      return Diagnostic{DiagnosticCode::UnknownColumn, policy.columnOrigin, "Spanner TTL column is not present: " + *policy.column};
    if (column && !possibleSpannerTtlColumn(column->sqlType.get()))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, policy.columnOrigin,
                        "Spanner TTL requires a scalar timestamp column with time-zone support"};
  }
  return {};
}

std::optional<Diagnostic> checkSpannerTtlColumnChange(
    const TableDefinition &table, const BasicAlterAction<std::string, std::vector<std::string>> &action,
    Dialect dialect) {
  if (!action.name || !table.spannerTtlColumn || table.spannerTtlColumn->empty() ||
      *action.name != *table.spannerTtlColumn) return {};
  if (action.kind == AlterKind::DropColumn)
    return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin, "drop the Spanner TTL policy before removing its column"};
  if (action.kind == AlterKind::AlterType && action.type) {
    const auto extension = dialect == Dialect::GoogleSql ? SqlExtension::Spanner : SqlExtension::SpannerPostgres;
    const auto type = resolveDeclaredType(*action.type, {dialect, extension}, TypeUse::Declaration).type;
    if (!possibleSpannerTtlColumn(&type))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin,
                        "the Spanner TTL column must remain a scalar timestamp with time-zone support"};
  }
  return {};
}

std::optional<TableDefinition> findSpannerGoogleRelation(const CatalogSnapshot &catalog,
    const NameResolutionContext &context, const std::vector<std::string> &target,
    const std::function<void()> &check) {
  if (target.empty() || target.size() > 2) return {};
  if (auto table = catalog.findTable(context, target)) return table;
  const auto database = asciiUpper(context.database);
  const auto schema = asciiUpper(target.size() == 2 ? target.front() : context.schema);
  const auto name = asciiUpper(target.back());
  auto matches = catalog.matchingRelations(context, 2,
      [&](const auto &actualDatabase, const auto &actualSchema, const auto &actualName, ObjectKind) {
        check();
        return asciiUpper(actualDatabase) == database && asciiUpper(actualSchema) == schema &&
               asciiUpper(actualName) == name;
      });
  if (matches.size() != 1) return {};
  auto &match = matches.front();
  auto actual = context;
  actual.schema = match.schema;
  if (auto table = catalog.findTable(actual, {match.name})) return table;
  return std::move(match);
}

ModelSpannerStream lowerSpannerChangeStream(Compilation &c, const SpannerStreamSyntax &syntax,
                                           const NameResolutionContext &names, const CatalogSnapshot *catalog) {
  const auto name = [&](const NamePart &part) {
    return canonicalIdentifier(c.dialect, c.ast.identifier(part.identifier), part.quoted);
  };
  const bool postgres = c.options.extension == SqlExtension::SpannerPostgres;
  const auto qualified = [&](const QualifiedName &parts) {
    std::vector<std::string> result;
    for (const auto &part : parts) result.push_back(name(part));
    return result;
  };
  const auto equal = [&](std::string_view a, std::string_view b) {
    return postgres ? a == b : asciiUpper(a) == asciiUpper(b);
  };
  const auto lookup = [&](const NameResolutionContext &context, const std::vector<std::string> &target) {
    if (!catalog || target.empty() || target.size() > 2) return std::optional<TableDefinition>{};
    return postgres ? catalog->findTable(context, target)
                    : findSpannerGoogleRelation(*catalog, context, target, [&] { checkStop(c); });
  };
  ModelSpannerStream result;
  result.name = qualified(syntax.name);
  result.action = syntax.action;
  result.tracking = syntax.tracking;
  result.guarded = syntax.guarded;
  result.options = syntax.options;
  result.origin = syntax.origin;
  auto streamContext = names;
  if (postgres && result.name.size() == 1) result.name.insert(result.name.begin(), "public");
  if (!postgres) streamContext.schema.clear();
  const bool defaultSchema = postgres ? result.name.size() == 2 && result.name.front() == "public" : result.name.size() == 1;
  const bool skipped = defaultSchema && result.action == SpannerStreamAction::Create && result.guarded &&
      catalog && catalog->current() && catalog->hasSpannerChangeStream(streamContext, result.name);
  if (!defaultSchema)
    c.report(DiagnosticCode::InvalidQueryShape, syntax.name.front().range,
             postgres ? "Spanner change streams must use the public schema" : "Spanner GoogleSQL change streams use an unqualified name");
  else if (!postgres && std::count_if(result.name.back().begin(), result.name.back().end(),
      [](unsigned char ch) { return (ch & 0xc0u) != 0x80u; }) > 118)
    c.report(DiagnosticCode::InvalidQueryShape, syntax.name.back().range,
             "Spanner GoogleSQL change stream names are limited to 118 characters");
  else if (result.action == SpannerStreamAction::Create && !skipped && catalog && catalog->current() &&
           lookup(streamContext, result.name))
    c.report(DiagnosticCode::DuplicateAlias, syntax.name.back().range,
             "Spanner change stream name conflicts with a relation: " + result.name.back());
  std::set<std::vector<std::string>> seenTables;
  for (const auto &input : syntax.targets) {
    checkStop(c);
    auto &target = result.targets.emplace_back();
    target.table = qualified(input.table);
    target.origin = input.origin;
    const auto table = skipped ? std::optional<TableDefinition>{} : lookup(names, target.table);
    auto identity = target.table;
    if (identity.size() == 1) {
      const auto &schema = table && !table->schema.empty() ? table->schema : names.schema;
      if (!schema.empty() || postgres) identity.insert(identity.begin(), schema.empty() ? "public" : schema);
    }
    if (!skipped) {
      if (target.table.size() > 2)
        c.report(DiagnosticCode::InvalidQueryShape, input.origin,
                 "Spanner change stream table names permit a single schema qualifier");
      if (!seenTables.insert(identity).second)
        c.report(DiagnosticCode::DuplicateAlias, input.origin, "duplicate Spanner change stream table");
      if ((!table && catalog && catalog->current() && catalog->tableLookupComplete(names, target.table)) ||
          (table && table->kindKnown && table->kind != ObjectKind::Table))
        c.report(DiagnosticCode::UnknownTable, input.origin, "Spanner change streams require an existing base table");
    }
    if (table && !postgres) {
      identity = {table->name};
      if (!table->schema.empty()) identity.insert(identity.begin(), table->schema);
    }
    target.table = std::move(identity);
    if (!input.columns) continue;
    auto &columns = target.columns.emplace();
    std::set<std::string> seenColumns;
    for (const auto &part : *input.columns) {
      checkStop(c);
      auto &column = columns.emplace_back(name(part));
      if (!skipped && !seenColumns.insert(column).second)
        c.report(DiagnosticCode::DuplicateAlias, part.range, "duplicate Spanner change stream column: " + column);
      if (!table) continue;
      const auto field = std::find_if(table->columns.begin(), table->columns.end(), [&](const auto &candidate) {
        return equal(candidate.name, column);
      });
      if (field != table->columns.end() && !postgres) column = field->name;
      if (table->complete && field == table->columns.end())
        c.report(DiagnosticCode::UnknownColumn, part.range, "Spanner change stream column not found: " + column);
      if (std::any_of(table->primaryKey.begin(), table->primaryKey.end(),
                     [&](const auto &key) { return equal(key, column); }))
        c.report(DiagnosticCode::InvalidQueryShape, part.range,
                 "Spanner change streams track primary keys automatically: " + column);
      else if (field != table->columns.end() && postgresGeneratedColumn(field->postgresGenerated))
        c.report(DiagnosticCode::InvalidQueryShape, part.range,
                 "Spanner change streams cannot explicitly track this generated column: " + column);
    }
  }
  return result;
}

void validateSpannerViewQuery(Compilation &c, ModelStatement &view) {
  const bool google = c.options.extension == SqlExtension::Spanner;
  using RelationKey = std::tuple<std::string, std::string, std::string>;
  struct Reference {
    SpannerViewReference relation;
    std::set<std::string> used, projected;
  };
  std::map<RelationKey, Reference> references;
  const auto fold = [&](const std::string &part) { return google ? asciiUpper(part) : part; };
  const auto reference = [&](const ModelStatement &query, std::size_t index) -> Reference * {
    if (index >= query.tables.size()) return nullptr;
    const auto &table = query.tables[index];
    if (table.query || table.pseudo || table.name.empty()) return nullptr;
    const auto &definition = table.definition;
    const auto database = definition && !definition->database.empty() ? definition->database :
        table.name.size() > 2 ? table.name.front() : query.context.database;
    const auto schema = definition && !definition->schema.empty() ? definition->schema :
        table.name.size() > 1 ? table.name[table.name.size() - 2] : query.context.schema;
    const auto name = definition && !definition->name.empty() ? definition->name : table.name.back();
    auto [entry, inserted] = references.try_emplace({fold(database), fold(schema), fold(name)});
    if (inserted) entry->second.relation = {database, schema, name, {}, {}, table.sourceNameOrigin};
    return &entry->second;
  };
  const auto bindColumn = [&](const ModelStatement &query, const ColumnBinding &binding, bool projected) {
    const auto &owner = binding.scope ? c.model.at(binding.scope - 1) : query;
    auto *entry = reference(owner, binding.table);
    if (!entry) return;
    const auto &definition = owner.tables[binding.table].definition;
    if (!definition || binding.column >= definition->columns.size()) return;
    const auto &name = definition->columns[binding.column].name;
    entry->used.insert(name);
    if (projected) entry->projected.insert(name);
  };
  const auto allColumns = [&](const ModelStatement &query, std::size_t table, bool projected) {
    auto *entry = reference(query, table);
    if (!entry || !query.tables[table].definition) return;
    for (const auto &column : query.tables[table].definition->columns) {
      checkStop(c);
      if (column.hidden) continue;
      entry->used.insert(column.name);
      if (projected) entry->projected.insert(column.name);
    }
  };
  for (auto index = static_cast<std::size_t>(view.source - 1); index < c.model.queries.size(); ++index) {
    checkStop(c);
    const auto &query = c.model.queries.at(index);
    for (std::size_t table = 0; table < query.tables.size(); ++table) reference(query, table);
    const bool root = query.id == view.source;
    for (const auto &projection : query.projections) {
      const auto &expression = query.expressions.at(projection.expression);
      if (root && expression.kind == ExprKind::Name && expression.binding)
        bindColumn(query, *expression.binding, true);
      if (expression.kind == ExprKind::Star && !google) {
        for (std::size_t i = 0; i < query.tables.size(); ++i) {
          const auto &table = query.tables[i];
          if (expression.name.size() <= 1 ||
              (!table.alias.empty() && expression.name[expression.name.size() - 2] == table.alias) ||
              (table.alias.empty() && !table.name.empty() && expression.name[expression.name.size() - 2] == table.name.back()))
            allColumns(query, i, root);
        }
      }
    }
    for (const auto &relation : query.relations) {
      if (relation.usingColumns.empty()) continue;
      for (const auto child : {relation.left, relation.right})
        for (const auto index : relationLeaves(query, child, [&] { checkStop(c); })) {
          auto *entry = reference(query, index);
          const auto &definition = query.tables[index].definition;
          if (!entry || !definition) continue;
          for (const auto &column : definition->columns)
            if (std::find(relation.usingColumns.begin(), relation.usingColumns.end(), column.name) != relation.usingColumns.end())
              entry->used.insert(column.name);
        }
    }
    if (google && !query.ctes.empty())
      c.report(DiagnosticCode::InvalidQueryShape, c.model.at(query.ctes.front().query - 1).origin,
               "Spanner GoogleSQL views do not support common table expressions");
    if (google) {
      for (const auto &projection : query.projections) {
        const auto &expression = query.expressions.at(projection.expression);
        if (expression.kind == ExprKind::Star || expression.kind == ExprKind::PostgresCompositeWildcard)
          c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                   "Spanner GoogleSQL views require explicit columns in SELECT lists");
      }
      if (query.tables.size() > 1 && std::any_of(query.relations.begin(), query.relations.end(),
                                               [](const auto &relation) { return !relation.usingColumns.empty(); }))
        c.report(DiagnosticCode::InvalidQueryShape, query.tables[1].sourceNameOrigin,
                 "Spanner GoogleSQL views require JOIN ON with qualified columns instead of JOIN USING");
    }
    for (const auto &expression : query.expressions) {
      checkStop(c);
      if (expression.binding) bindColumn(query, *expression.binding, false);
      for (const auto &binding : expression.coalescedBindings) bindColumn(query, binding, false);
      if (expression.rowBinding) {
        const auto &owner = expression.rowBinding->scope ? c.model.at(expression.rowBinding->scope - 1) : query;
        allColumns(owner, expression.rowBinding->table, false);
      }
      if (expression.kind == ExprKind::Parameter) {
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin, "Spanner views cannot contain query parameters");
      } else if (google && expression.kind == ExprKind::Name && expression.name.size() == 1 &&
                 expression.binding && !expression.outputColumn && !expression.rowBinding) {
        const auto &column = expression.name.front();
        const auto &owner = expression.binding->scope ? c.model.at(expression.binding->scope - 1) : query;
        const auto tableIndex = expression.binding->table;
        const auto *table = tableIndex < owner.tables.size() ? &owner.tables[tableIndex] : nullptr;
        const bool unnestValue = table && table->googleSqlUnnest && asciiUpper(table->alias) == asciiUpper(column);
        if (!unnestValue && !(table && table->pseudo))
          c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                   "Spanner GoogleSQL views require a qualifier for input column " + column);
      }
    }
  }

  auto collected = std::make_shared<std::vector<SpannerViewReference>>();
  for (auto &[key, entry] : references) {
    (void)key;
    entry.relation.columns.assign(entry.used.begin(), entry.used.end());
    entry.relation.projectedColumns.assign(entry.projected.begin(), entry.projected.end());
    collected->push_back(std::move(entry.relation));
  }
  view.spannerViewReferences = std::move(collected);

  auto *output = &c.model.queries.at(view.source - 1);
  while (output->setOperation) output = &c.model.queries.at(output->setOperation->left - 1);
  std::set<std::string> used;
  for (auto &projection : output->projections) {
    checkStop(c);
    const auto &expression = output->expressions.at(projection.expression);
    auto name = projection.alias;
    if (name.empty() && expression.kind == ExprKind::Name && !expression.name.empty())
      name = expression.name.back();
    if (name.empty() && !google && expression.kind == ExprKind::Call && !expression.name.empty())
      name = expression.name.back();
    if (expression.kind == ExprKind::Star || expression.kind == ExprKind::PostgresCompositeWildcard) continue;
    if (name.empty() && !google && (expression.kind == ExprKind::Binary || expression.kind == ExprKind::Unary ||
                                    expression.kind == ExprKind::Number || expression.kind == ExprKind::String ||
                                    expression.kind == ExprKind::Null || expression.kind == ExprKind::Boolean)) {
      name = "?column?";
      if (!c.model.at(view.source - 1).setOperation) {
        projection.alias = name;
        projection.implicitAlias = true;
      }
    }
    if (name.empty() && google)
      c.report(DiagnosticCode::InvalidQueryShape, expression.origin, "Spanner GoogleSQL view output columns must have names");
    else if (!name.empty() && !used.insert(asciiUpper(name)).second)
      c.report(DiagnosticCode::DuplicateAlias, expression.origin, "duplicate Spanner view output column: " + name);
  }
}

void validateSpannerDdl(Compilation &c, ModelStatement &query, const TableDefinition *table,
                        const CatalogSnapshot *catalog) {
  auto &ddl = *query.ddl;
  if (c.dialect == Dialect::PostgreSQL && query.kind == StatementKind::Create && ddl.object == ObjectKind::Index)
    validateSpannerIndex(c, query, table, catalog);
  if (table && query.kind == StatementKind::Alter)
    for (const auto &action : ddl.actions) {
      if (const auto error = checkSpannerTtlColumnChange(*table, action, c.dialect))
        c.report(error->code, error->range, error->message);
      if (c.options.extension == SqlExtension::SpannerPostgres)
        if (const auto error = checkSpannerGeneratedColumnChange(*table, action))
          c.report(error->code, error->range, error->message);
    }
  if (!ddl.spannerTtl) return;
  auto &policy = *ddl.spannerTtl;
  if (policy.action != SpannerTtlAction::Drop) {
    if (c.dialect == Dialect::GoogleSql) {
      policy.days = googleSqlInteger(policy.interval);
      if (!policy.days)
        c.report(DiagnosticCode::InvalidQueryShape, policy.intervalOrigin, "Spanner row deletion day count is outside the INT64 range");
    } else {
      policy.days = ttlDays(c, policy.interval, policy.intervalOrigin);
    }
  }
  if (policy.action == SpannerTtlAction::Create) {
    const auto &name = *policy.column;
    const auto column = std::find_if(ddl.definitions.begin(), ddl.definitions.end(),
                                    [&](const auto &definition) { return definition.name == name; });
    if (column == ddl.definitions.end()) {
      c.report(DiagnosticCode::UnknownColumn, policy.columnOrigin, "Spanner TTL column is not declared: " + name);
    } else {
      const auto type = resolveDeclaredType(column->type, c.model.sourceProfile(), TypeUse::Declaration).type;
      if (!possibleSpannerTtlColumn(&type))
        c.report(DiagnosticCode::InvalidQueryShape, policy.columnOrigin,
                 c.dialect == Dialect::GoogleSql ? "Spanner row deletion requires a scalar TIMESTAMP column" :
                   "Spanner TTL requires a TIMESTAMPTZ column");
    }
  } else if (table) {
    if (const auto error = checkSpannerTtl(*table, policy)) c.report(error->code, error->range, error->message);
  }
}

} // namespace navidog::sql::compiler
