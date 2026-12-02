#include "navidog/sql/compiler/dialect_features.hpp"

namespace navidog::sql::compiler {
namespace {

enum class MinimumVersion { Any, MySql8_0_19, SqlServer2022, SqlServer2025 };

std::optional<MinimumVersion> featureVersion(DialectProfile profile, SqlFeature feature) {
  using Version = MinimumVersion;
  switch (feature) {
  case SqlFeature::Qualify:
    if (supportsQualify(profile.dialect, profile.extension)) return Version::Any;
    break;
  case SqlFeature::MySqlValuesRow:
    if (profile.dialect == Dialect::MySQL && profile.extension == SqlExtension::None)
      return Version::MySql8_0_19;
    break;
  case SqlFeature::BoundedRecursiveUnion:
    if (profile.extension != SqlExtension::None) break;
    if (profile.dialect == Dialect::MySQL) return Version::MySql8_0_19;
    if (profile.dialect == Dialect::TiDB) return Version::Any;
    break;
  case SqlFeature::SqlServerJsonConstructor:
    if (profile.dialect == Dialect::SQLServer) return Version::SqlServer2022;
    break;
  case SqlFeature::SqlServerJsonAggregate:
  case SqlFeature::SqlServerJsonReturning:
    if (profile.dialect == Dialect::SQLServer) return Version::SqlServer2025;
    break;
  }
  return {};
}

bool meetsMinimumVersion(const LanguageOptions &options, MinimumVersion version) {
  switch (version) {
  case MinimumVersion::Any: return true;
  case MinimumVersion::MySql8_0_19: return options.mySqlAtLeast(8, 0, 19);
  case MinimumVersion::SqlServer2022: return options.sqlServerAtLeast(16);
  case MinimumVersion::SqlServer2025: return options.sqlServerAtLeast(17);
  }
  return false;
}

} // namespace

bool hasFeatureGrammar(DialectProfile profile, SqlFeature feature) {
  return featureVersion(profile, feature).has_value();
}

FeatureStatus featureStatus(Dialect dialect, const LanguageOptions &options, SqlFeature feature) {
  const auto minimum = featureVersion({dialect, options.extension}, feature);
  if (!minimum) return FeatureStatus::Unavailable;
  return meetsMinimumVersion(options, *minimum) ? FeatureStatus::Available : FeatureStatus::RequiresNewerVersion;
}

std::optional<SqlServerJsonSyntax> sqlServerJsonSyntax(std::string_view name) {
  if (name == "JSON_OBJECT") return SqlServerJsonSyntax{SqlFeature::SqlServerJsonConstructor, true};
  if (name == "JSON_ARRAY") return SqlServerJsonSyntax{SqlFeature::SqlServerJsonConstructor, false};
  if (name == "JSON_OBJECTAGG") return SqlServerJsonSyntax{SqlFeature::SqlServerJsonAggregate, true};
  if (name == "JSON_ARRAYAGG") return SqlServerJsonSyntax{SqlFeature::SqlServerJsonAggregate, false};
  return {};
}

} // namespace navidog::sql::compiler
