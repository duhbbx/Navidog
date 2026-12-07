#pragma once
#include "quesail/sql/compiler/compiler.hpp"
#include <algorithm>

namespace quesail::sql::compiler {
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

template<class Operation, class Visitor>
void visitOraclePartitionOperationExpressions(Operation &operation, Visitor visit) {
  const auto tuple = [&](auto &values) {
    for (auto &value : values) visit(value.expression);
  };
  for (auto &part : operation.targets) tuple(part.keyValues);
  for (auto &part : operation.definitions)
    for (auto &values : part.bounds) tuple(values);
  for (auto &values : operation.splitValues) tuple(values);
}
template<class Name>
bool oracleUnboundedRangeEnd(const OraclePartitionDescriptor<Name> &partition) {
  return partition.rangeUpperBound && !partition.bounds.empty() && !partition.bounds.front().empty() &&
      std::all_of(partition.bounds.front().begin(), partition.bounds.front().end(),
                  [](const auto &datum) { return datum.maximum; });
}

void validateOraclePartition(Compilation &, const ModelStatement &);
void validateOraclePartitionExpression(Compilation &, const ModelStatement &, ExprId, bool rejectNull = false);
void validateOraclePartitionOperation(Compilation &, const ModelStatement &, const CatalogSnapshot *);
} // namespace quesail::sql::compiler
