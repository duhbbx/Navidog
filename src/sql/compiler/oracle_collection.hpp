#pragma once
#include "navidog/sql/compiler/types.hpp"

namespace navidog::sql::compiler {
inline bool incompatibleOracleCollectionKey(const SqlType &key, const SqlType &value) {
  if (value.arrayDimensions) return true;
  if (key.family != TypeFamily::Integer) return false;
  return value.family == TypeFamily::Date || value.family == TypeFamily::Time ||
      value.family == TypeFamily::Timestamp || value.family == TypeFamily::Interval;
}
} // namespace navidog::sql::compiler
