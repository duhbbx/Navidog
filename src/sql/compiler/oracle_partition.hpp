#pragma once
#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {
inline bool supportsOracleMultiColumnList(const LanguageOptions &options) {
  return options.oracleAtLeast(12) &&
      (options.oracleMajor != 12 || options.oracleReleaseUpdate.value_or(2) >= 2);
}
template<class Partition, class Visitor>
void visitOraclePartitionExpressions(Partition &partition, Visitor visit) {
  visit(partition.interval);
  const auto descriptor = [&](auto &part) {
    for (auto &values : part.bounds)
      for (auto &value : values) visit(value.expression);
  };
  for (auto &part : partition.subpartitionTemplate) descriptor(part);
  for (auto &part : partition.partitions) {
    descriptor(part);
    for (auto &subpart : part.subpartitions) descriptor(subpart);
  }
}

void validateOraclePartition(Compilation &, const ModelStatement &);
} // namespace navidog::sql::compiler
