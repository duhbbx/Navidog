#include "firebird_temporal.hpp"
#include <array>
#include <charconv>
#include <optional>
#include <tuple>

namespace quesail::sql::compiler {
namespace {

constexpr std::string_view whitespace = " \t";

std::string_view trim(std::string_view value) {
  const auto first = value.find_first_not_of(whitespace);
  if (first == std::string_view::npos) return {};
  return value.substr(first, value.find_last_not_of(whitespace) + 1 - first);
}

bool digit(char c) { return c >= '0' && c <= '9'; }
bool letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

bool prefixIgnoringCase(std::string_view word, std::string_view prefix) {
  if (prefix.size() > word.size()) return false;
  for (std::size_t i = 0; i < prefix.size(); ++i)
    if (word[i] != lower(prefix[i])) return false;
  return true;
}

struct DatePart {
  int value = 0;
  std::size_t digits = 0;
  bool monthName = false;
};

class TemporalText {
public:
  TemporalText(std::string_view input, bool legacy) : remaining(trim(input)), legacy(legacy) {}

  bool date(FirebirdTemporalLiteral::Components &parts) {
    const auto first = datePart(true);
    if (!first) return false;

    const char separator = legacy ? legacySeparator() : modernDateSeparator();
    if (!legacy && separator == ' ' && !separated) return false;
    bool dayFirst = separator == '.';

    const auto second = datePart(!first->monthName);
    if (!second) return false;
    std::optional<DatePart> third;
    if (!remaining.empty()) {
      if (legacy) dayFirst |= legacySeparator() == '.';
      else if (separator != ' ' && front() == separator) consume();
      else if (separator != ' ' || !separated) return false;
      if (!remaining.empty()) {
        third = number(4);
        if (!third) return false;
        if (legacy) legacySeparator();
      }
    }

    const bool yearFirst = first->digits >= 3;
    dayFirst = second->monthName || (!first->monthName && dayFirst);
    const auto &month = yearFirst ? *second : dayFirst ? *second : *first;
    const auto day = yearFirst ? third : dayFirst ? first : second;
    const auto year = yearFirst ? first : third;
    if (!day || day->monthName || month.digits > 2 || day->digits > 2 ||
        month.value < 1 || month.value > 12 || day->value < 1)
      return false;
    if (year && year->digits >= 3 && !year->value) return false;
    // The server resolves two-digit and omitted years relative to its own clock.
    const bool leap = !year || (year->value % 4 == 0 &&
        (year->digits < 3 || year->value % 100 != 0 || year->value % 400 == 0));
    constexpr std::array<int, 12> days{31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (day->value > days[month.value - 1] + (month.value == 2 && leap)) return false;
    parts.month = month.value;
    parts.day = day->value;
    if (year) {
      parts.year = year->value;
      parts.twoDigitYear = year->digits < 3;
    }
    return true;
  }

  bool time(FirebirdTemporalLiteral::Components &parts) {
    const auto hour = number(2);
    if (!hour || hour->value > 23) return false;
    if (legacy) legacySeparator();
    else if (!eat(':')) return false;
    const auto minute = number(2);
    if (!minute || minute->value > 59) return false;
    parts.hour = hour->value;
    parts.minute = minute->value;
    if (legacy) {
      legacySeparator();
      if (remaining.empty()) return true;
    }
    const bool seconds = legacy || eat(':');
    if (seconds) {
      if (remaining.empty()) return true;
      const auto second = number(2);
      if (!second || second->value > 59) return false;
      parts.second = second->value;
      if (legacy) legacySeparator();
    }
    if (!legacy && !eat('.') && !(seconds && eat(':'))) return true;
    if (remaining.empty()) return true;
    const auto fraction = number(4);
    if (!fraction) return false;
    constexpr std::array<int, 5> fractionScale{10000, 1000, 100, 10, 1};
    parts.fraction = fraction->value * fractionScale[fraction->digits];
    if (legacy) legacySeparator();
    return true;
  }

  std::string_view tail() const { return remaining; }

private:
  char front() const { return remaining.empty() ? '\0' : remaining.front(); }
  char modernDateSeparator() {
    const char c = front();
    if (c != '-' && c != '/' && c != '.') return ' ';
    consume();
    return c;
  }
  char legacySeparator() {
    const char c = front();
    if (c != '-' && c != '/' && c != '.' && c != ',' && c != ':') return ' ';
    consume();
    return c;
  }
  void advance(std::size_t count) {
    remaining.remove_prefix(count);
    const auto content = remaining.find_first_not_of(whitespace);
    separated = content != 0;
    remaining.remove_prefix(content == std::string_view::npos ? remaining.size() : content);
  }
  void consume() { advance(1); }
  bool eat(char c) {
    if (front() != c) return false;
    consume();
    return true;
  }
  std::optional<DatePart> number(std::size_t maxDigits) {
    std::size_t length = 0;
    while (length < remaining.size() && digit(remaining[length])) ++length;
    if (!length || length > maxDigits) return {};
    int value = 0;
    std::from_chars(remaining.data(), remaining.data() + length, value);
    advance(length);
    return DatePart{value, length, false};
  }

  std::optional<DatePart> datePart(bool allowMonth) {
    if (digit(front())) return number(4);
    if (!allowMonth) return {};
    std::size_t length = 0;
    while (length < remaining.size() && letter(remaining[length])) ++length;
    if (length < 3) return {};
    constexpr std::array<std::string_view, 12> months{"january", "february", "march", "april", "may", "june",
        "july", "august", "september", "october", "november", "december"};
    const auto abbreviation = remaining.substr(0, length);
    for (std::size_t i = 0; i < months.size(); ++i) {
      if (prefixIgnoringCase(months[i], abbreviation)) {
        advance(length);
        return DatePart{static_cast<int>(i + 1), 0, true};
      }
    }
    return {};
  }

  std::string_view remaining;
  bool legacy;
  bool separated = false;
};

} // namespace

bool FirebirdTemporalLiteral::Components::operator==(const Components &other) const {
  return std::tie(year, month, day, hour, minute, second, fraction, twoDigitYear) ==
         std::tie(other.year, other.month, other.day, other.hour, other.minute, other.second, other.fraction,
                  other.twoDigitYear);
}

std::string_view firebirdTimeZoneError(std::string_view zone) {
  zone = trim(zone);
  if (zone.empty()) return "Firebird time zone requires a region or a signed UTC offset";
  if (zone.front() != '+' && zone.front() != '-') {
    if (zone == "Z" || zone == "z")
      return "Firebird uses UTC or +00:00 for the zero offset";
    if (digit(zone.front()))
      return "Firebird UTC offsets require an explicit sign";
    // Region names come from the server's ICU data. Check only their lexical form.
    for (const char c : zone)
      if (!letter(c) && !digit(c) && c != '/' && c != '_' && c != '+' && c != '-')
        return "invalid character in Firebird time zone region";
    return {};
  }
  constexpr std::string_view offsetError = "Firebird UTC offset requires +/-hours:minutes in the range -14:00 to +14:00";
  const auto separator = zone.find(':');
  if (separator == std::string_view::npos) return offsetError;
  const auto component = [](std::string_view digits) -> int {
    digits = trim(digits);
    if (digits.empty() || !digit(digits.front())) return -1;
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

FirebirdTemporalLiteral inspectFirebirdTemporalLiteral(TypeFamily family, std::string_view value, bool legacy) {
  value = trim(value);
  const bool time = family == TypeFamily::Time;
  const bool date = family == TypeFamily::Date;
  for (const auto word : {"now", "today", "tomorrow", "yesterday"}) {
    if (std::string_view(word).size() == value.size() && prefixIgnoringCase(word, value)) {
      if (time && std::string_view(word) != "now")
        return {{}, "Firebird TIME literals require a clock time"};
      return {{}, {}, true};
    }
  }
  FirebirdTemporalLiteral literal;
  TemporalText input(value, legacy);
  if (!time && !input.date(literal.components)) return {{}, "invalid date in Firebird temporal literal"};
  if (date) {
    if (!input.tail().empty()) literal.error = "Firebird DATE literals cannot contain a time or zone";
    return literal;
  }
  if ((time || (!input.tail().empty() && (legacy || digit(input.tail().front())))) && !input.time(literal.components))
    return {{}, "invalid clock time in Firebird temporal literal"};
  if (!input.tail().empty()) {
    if (legacy) literal.error = "unexpected suffix in Firebird 3 temporal literal";
    else {
      literal.zone = input.tail();
      literal.error = firebirdTimeZoneError(literal.zone);
    }
  }
  return literal;
}

} // namespace quesail::sql::compiler
