#pragma once

#include "navidog/sql/compiler/types.hpp"
#include <array>
#include <string_view>

namespace navidog::sql::compiler {

inline constexpr std::array<std::string_view, 10> firebirdExtractFields{
    "YEAR", "MONTH", "DAY", "WEEK", "WEEKDAY", "YEARDAY", "HOUR", "MINUTE", "SECOND", "MILLISECOND"};
inline constexpr std::array<std::string_view, 2> firebirdTimeZoneExtractFields{"TIMEZONE_HOUR", "TIMEZONE_MINUTE"};

struct FirebirdTemporalLiteral {
  std::string_view zone;
  std::string_view error;
  bool relative = false;
  struct Components {
    int year = -1, month = 0, day = 0;
    int hour = 0, minute = 0, second = 0, fraction = 0;
    bool twoDigitYear = false;
    bool operator==(const Components &other) const;
  } components = {};
};

std::string_view firebirdTimeZoneError(std::string_view zone);
FirebirdTemporalLiteral inspectFirebirdTemporalLiteral(TypeFamily family, std::string_view value, bool legacy);

} // namespace navidog::sql::compiler
