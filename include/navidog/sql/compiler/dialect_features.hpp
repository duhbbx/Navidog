#pragma once
#include "compiler.hpp"

namespace navidog::sql::compiler {

enum class SqlFeature {
  Qualify,
  MySqlValuesRow,
  BoundedRecursiveUnion,
  SqlServerJsonConstructor,
  SqlServerJsonAggregate,
  SqlServerJsonReturning
};

enum class FeatureStatus { Unavailable, RequiresNewerVersion, Available };

// Grammar shape independent of server version. IR consumers use this with the
// source profile to identify semantics already established by the frontend.
bool hasFeatureGrammar(DialectProfile profile, SqlFeature feature);

// Resolve the feature against the selected server version and compatibility mode.
FeatureStatus featureStatus(Dialect dialect, const LanguageOptions &options, SqlFeature feature);

struct SqlServerJsonSyntax {
  SqlFeature feature;
  bool object;
};

std::optional<SqlServerJsonSyntax> sqlServerJsonSyntax(std::string_view uppercaseName);

} // namespace navidog::sql::compiler
