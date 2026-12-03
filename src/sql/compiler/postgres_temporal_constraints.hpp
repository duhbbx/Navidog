#pragma once
#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {
struct PgBuiltinRange {
  std::size_t subtype;
  bool multirange;
};
std::optional<PgBuiltinRange> postgresBuiltinRange(const SqlType &);
bool possiblePostgresPeriodType(const SqlType &);
bool postgresWithoutOverlaps(const BasicConstraint<std::string, std::vector<std::string>> &);
std::shared_ptr<const std::vector<PostgresTemporalKeyDefinition>> declaredPostgresTemporalKeys(const ModelDdl &);
void validatePostgresConstraints(Compilation &, const ModelStatement &, const CatalogSnapshot *);
} // namespace navidog::sql::compiler
