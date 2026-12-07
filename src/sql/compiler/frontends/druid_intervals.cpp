#include "frontends.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <limits>

namespace quesail::sql::compiler {
namespace {
using Millis = std::int64_t;
using Interval = DruidTimeInterval;
using Intervals = std::vector<Interval>;
constexpr Millis dayMillis = 86400000;
constexpr Millis lowerInfinity = std::numeric_limits<Millis>::min();
constexpr Millis upperInfinity = std::numeric_limits<Millis>::max();
constexpr std::array<int, 12> monthDays{31,28,31,30,31,30,31,31,30,31,30,31};

constexpr bool leapYear(int year) {
  return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}
constexpr int leapYearsBefore(int year) {
  const auto before = year - 1;
  return before / 4 - before / 100 + before / 400;
}
constexpr int yearStart(int year) {
  return (year - 1970) * 365 + leapYearsBefore(year) - leapYearsBefore(1970);
}
int monthLength(int year, int month) {
  return monthDays[static_cast<std::size_t>(month - 1)] + (month == 2 && leapYear(year) ? 1 : 0);
}
int monthOffset(int year, int month) {
  int days = 0;
  for (int candidate = 1; candidate < month; ++candidate)
    days += monthLength(year, candidate);
  return days;
}
std::optional<int> timestampPart(std::string_view text, std::size_t position, std::size_t width) {
  const auto part = text.substr(position, width);
  int result = 0;
  const auto *end = part.data() + part.size();
  const auto parsed = std::from_chars(part.data(), end, result);
  if (parsed.ec != std::errc{} || parsed.ptr != end || result < 0) return {};
  return result;
}
bool timeColumn(const ModelExpression &expression) {
  return expression.kind == ExprKind::Name && expression.name.size() == 1 && expression.name.front() == "__time";
}

std::optional<Millis> timestamp(const ModelExpression &expression) {
  if (expression.kind != ExprKind::TypedLiteral || !expression.castType ||
      expression.castType->name.size() != 1 || asciiUpper(expression.castType->name.front()) != "TIMESTAMP")
    return {};
  const auto &text = expression.value;
  if (text.size() < 19 || text.size() > 29 || text[4] != '-' || text[7] != '-' ||
      text[10] != ' ' || text[13] != ':' || text[16] != ':') return {};
  const auto year = timestampPart(text, 0, 4);
  const auto month = timestampPart(text, 5, 2);
  const auto day = timestampPart(text, 8, 2);
  const auto hour = timestampPart(text, 11, 2);
  const auto minute = timestampPart(text, 14, 2);
  const auto second = timestampPart(text, 17, 2);
  if (!year || *year < 1 || !month || *month < 1 || *month > 12 ||
      !day || *day < 1 || *day > monthLength(*year, *month) || !hour || *hour > 23 ||
      !minute || *minute > 59 || !second || *second > 59) return {};
  int fraction = 0;
  if (text.size() != 19) {
    if (text[19] != '.' || text.size() == 20) return {};
    int weight = 100;
    for (const char ch : std::string_view(text).substr(20)) {
      if (ch < '0' || ch > '9') return {};
      fraction += (ch - '0') * weight;
      weight /= 10;
    }
  }
  const auto days = yearStart(*year) + monthOffset(*year, *month) + *day - 1;
  return static_cast<Millis>(days) * dayMillis + *hour * 3600000 + *minute * 60000 + *second * 1000 + fraction;
}

void appendInterval(Intervals &result, Interval next) {
  if (next.startMillis >= next.endMillis) return;
  if (result.empty() || result.back().endMillis < next.startMillis)
    result.push_back(next);
  else
    result.back().endMillis = std::max(result.back().endMillis, next.endMillis);
}

Intervals combine(const Intervals &left, const Intervals &right, bool intersect) {
  Intervals result;
  std::size_t a = 0, b = 0;
  if (intersect) {
    while (a < left.size() && b < right.size()) {
      appendInterval(result, {std::max(left[a].startMillis, right[b].startMillis),
                              std::min(left[a].endMillis, right[b].endMillis)});
      if (left[a].endMillis < right[b].endMillis) ++a;
      else ++b;
    }
  } else {
    while (a < left.size() || b < right.size())
      if (b == right.size() || (a < left.size() && left[a].startMillis <= right[b].startMillis))
        appendInterval(result, left[a++]);
      else
        appendInterval(result, right[b++]);
  }
  return result;
}

Intervals complement(const Intervals &covered) {
  Intervals result;
  auto begin = lowerInfinity;
  for (const auto &item : covered) {
    appendInterval(result, {begin, item.startMillis});
    begin = item.endMillis;
  }
  appendInterval(result, {begin, upperInfinity});
  return result;
}

std::optional<Interval> comparison(const ModelStatement &query, const ModelExpression &expression) {
  if (expression.operands.empty() || !timeColumn(query.expressions.at(expression.operands[0]))) return {};
  if (expression.kind == ExprKind::Between && expression.operands.size() == 3) {
    const auto start = timestamp(query.expressions.at(expression.operands[1]));
    const auto last = timestamp(query.expressions.at(expression.operands[2]));
    if (start && last) return Interval{*start, *last + 1};
  } else if (expression.kind == ExprKind::Binary && expression.operands.size() == 2) {
    const auto time = timestamp(query.expressions.at(expression.operands[1]));
    if (!time) return {};
    if (expression.value == ">") return Interval{*time + 1, upperInfinity};
    if (expression.value == ">=") return Interval{*time, upperInfinity};
    if (expression.value == "<") return Interval{lowerInfinity, *time};
    if (expression.value == "<=") return Interval{lowerInfinity, *time + 1};
  }
  return {};
}

bool bucketBoundary(Millis time, std::string_view granularity) {
  if (granularity == "NONE") return true;
  if (granularity == "ALL") return time == lowerInfinity;
  if (time == lowerInfinity || time == upperInfinity) return false;
  constexpr std::pair<std::string_view, Millis> durations[]{
      {"PT1S", 1000}, {"PT1M", 60000}, {"PT5M", 300000}, {"PT10M", 600000},
      {"PT15M", 900000}, {"PT30M", 1800000}, {"PT1H", 3600000}, {"PT6H", 21600000},
      {"PT8H", 28800000}, {"P1D", dayMillis}};
  for (const auto &[name, interval] : durations)
    if (granularity == name) return time % interval == 0;
  if (time % dayMillis != 0) return false;
  const auto days = time / dayMillis;
  if (granularity == "P1W") return (days + 3) % 7 == 0; // The Unix epoch starts on Thursday.
  int first = 1, last = 10000;
  while (last - first > 1) {
    const auto mid = first + (last - first) / 2;
    if (yearStart(mid) <= days) first = mid;
    else last = mid;
  }
  const auto dayOfYear = days - yearStart(first);
  if (granularity == "P1Y") return dayOfYear == 0;
  const int step = granularity == "P3M" ? 3 : 1;
  for (int month = 1; month <= 12; month += step)
    if (dayOfYear == monthOffset(first, month)) return true;
  return false;
}
} // namespace

void validateDruidOverwrite(Compilation &c, ModelStatement &query) {
  auto &load = *query.druidIngestion;
  using Visit = std::pair<ExprId, bool>;
  std::vector<Visit> visits{{load.overwriteWhere, false}};
  std::vector<Intervals> values;
  while (!visits.empty()) {
    checkStop(c);
    const auto [id, returning] = visits.back();
    visits.pop_back();
    const auto &expression = query.expressions.at(id);
    const auto op = asciiUpper(expression.value);
    const bool boolean = expression.kind == ExprKind::Binary && (op == "AND" || op == "OR");
    const bool negation = expression.kind == ExprKind::Unary && op == "NOT";
    if ((boolean && expression.operands.size() == 2) || (negation && expression.operands.size() == 1)) {
      if (!returning) {
        visits.emplace_back(id, true);
        for (auto it = expression.operands.rbegin(); it != expression.operands.rend(); ++it)
          visits.emplace_back(*it, false);
      } else if (negation) {
        values.back() = complement(values.back());
      } else {
        auto right = std::move(values.back());
        values.pop_back();
        values.back() = combine(values.back(), right, op == "AND");
      }
    } else if (const auto interval = comparison(query, expression)) {
      values.emplace_back();
      appendInterval(values.back(), *interval);
      // Druid 39 lowers infix NOT BETWEEN through the same path as BETWEEN.
      // A prefix NOT applied to a parenthesized condition complements the range.
    } else {
      c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
               "Druid OVERWRITE WHERE requires ordered comparisons of __time and valid TIMESTAMP literals");
      return;
    }
    if (!values.empty() && values.back().size() > c.options.limits.columnsPerQuery) {
      c.report(DiagnosticCode::ResourceLimit, expression.origin, "Druid overwrite interval count exceeds the analysis limit");
      return;
    }
  }
  auto intervals = std::move(values.back());
  if (intervals.empty()) {
    c.report(DiagnosticCode::InvalidQueryShape, load.overwriteOrigin, "Druid OVERWRITE WHERE covers no timestamps");
    return;
  }
  for (const auto &interval : intervals) {
    if (!bucketBoundary(interval.startMillis, load.granularity) ||
        !bucketBoundary(interval.endMillis, load.granularity)) {
      c.report(DiagnosticCode::InvalidQueryShape, load.overwriteOrigin,
               "Druid overwrite interval is not aligned with the " + load.granularity + " partition granularity");
      return;
    }
  }
  if (std::none_of(intervals.begin(), intervals.end(), [](const auto &entry) {
        return entry.startMillis == lowerInfinity || entry.endMillis == upperInfinity;
      }))
    load.overwriteIntervals = std::move(intervals);
}
} // namespace quesail::sql::compiler
