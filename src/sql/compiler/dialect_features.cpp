#include "navidog/sql/compiler/dialect_features.hpp"

namespace navidog::sql::compiler {
namespace {

enum class MinimumVersion { Any, MySql8, MySql8_0_13, MySql8_0_19, MySql8_0_31, MariaDb10_6, TiDb3, TiDb6_5, TiDb6_6, TiDb8_5, TiDb8_5_7,
                            OceanBase4_2, Postgres12, Postgres13, Postgres14, Postgres17, Postgres18, Postgres19, Oracle19_28, Oracle21, Oracle23, Oracle26ai,
                            SqlServer2022, SqlServer2012, SqlServer2012Compatibility110, SqlServer2017,
                            SqlServer2017Compatibility110, SqlServer2022Compatibility110,
                            SqlServerCompatibility160, SqlServer2025 };

std::optional<MinimumVersion> featureVersion(DialectProfile profile, SqlFeature feature) {
  using Version = MinimumVersion;
  switch (feature) {
  case SqlFeature::Qualify:
    if (supportsQualify(profile.dialect, profile.extension)) return Version::Any;
    break;
  case SqlFeature::OceanBaseTableGroup:
  case SqlFeature::OceanBaseTableGroupSharding:
    if ((profile.dialect == Dialect::OceanBase && profile.extension == SqlExtension::None) ||
        (profile.dialect == Dialect::Oracle && profile.extension == SqlExtension::OceanBaseOracle))
      return feature == SqlFeature::OceanBaseTableGroup ? Version::Any : Version::OceanBase4_2;
    break;
  case SqlFeature::OceanBaseShowTableGroups:
    if (profile.dialect == Dialect::OceanBase && profile.extension == SqlExtension::None)
      return Version::Any;
    break;
  case SqlFeature::MySqlValuesRow:
    if (profile.dialect == Dialect::MySQL && profile.extension == SqlExtension::None)
      return Version::MySql8_0_19;
    break;
  case SqlFeature::MySqlSpecialIndex:
  case SqlFeature::MySqlFullTextSearch:
    if ((profile.dialect == Dialect::MySQL || profile.dialect == Dialect::MariaDB) &&
        profile.extension == SqlExtension::None)
      return Version::Any;
    break;
  case SqlFeature::MySqlOnlineDdl:
    if (profile.extension != SqlExtension::None) break;
    if (profile.dialect == Dialect::MySQL || profile.dialect == Dialect::MariaDB) return Version::Any;
    if (profile.dialect == Dialect::TiDB) return Version::TiDb3;
    break;
  case SqlFeature::MySqlAlterIndex:
    if (profile.extension == SqlExtension::None && isMySqlDialect(profile.dialect)) return Version::Any;
    break;
  case SqlFeature::MySqlExpressionIndex:
    if (profile.extension != SqlExtension::None) break;
    if (profile.dialect == Dialect::MySQL) return Version::MySql8_0_13;
    if (profile.dialect == Dialect::TiDB || profile.dialect == Dialect::OceanBase) return Version::Any;
    break;
  case SqlFeature::MySqlIntersectExcept:
    if (profile.dialect == Dialect::MySQL && profile.extension == SqlExtension::None)
      return Version::MySql8_0_31;
    break;
  case SqlFeature::MySqlIndexVisibility:
    if (profile.extension != SqlExtension::None) break;
    if (profile.dialect == Dialect::MySQL) return Version::MySql8;
    if (profile.dialect == Dialect::MariaDB) return Version::MariaDb10_6;
    if (profile.dialect == Dialect::TiDB || profile.dialect == Dialect::OceanBase) return Version::Any;
    break;
  case SqlFeature::TiDbTtl:
  case SqlFeature::TiDbTtlJobInterval:
    if (profile.dialect == Dialect::TiDB && profile.extension == SqlExtension::None)
      return feature == SqlFeature::TiDbTtl ? Version::TiDb6_5 : Version::TiDb6_6;
    break;
  case SqlFeature::TiDbPartialIndex:
    if (profile.dialect == Dialect::TiDB && profile.extension == SqlExtension::None) return Version::TiDb8_5_7;
    break;
  case SqlFeature::TiDbIndexAdvisor:
    if (profile.dialect == Dialect::TiDB && profile.extension == SqlExtension::None) return Version::TiDb8_5;
    break;
  case SqlFeature::BoundedRecursiveUnion:
    if (profile.extension != SqlExtension::None) break;
    if (profile.dialect == Dialect::MySQL) return Version::MySql8_0_19;
    if (profile.dialect == Dialect::TiDB) return Version::Any;
    break;
  case SqlFeature::PostgresJsonOperators:
  case SqlFeature::PostgresJsonPathOperators:
    if (profile.dialect == Dialect::PostgreSQL && profile.extension == SqlExtension::None)
      return feature == SqlFeature::PostgresJsonOperators ? Version::Any : Version::Postgres12;
    break;
  case SqlFeature::PostgresGroupingQuantifier:
    if (profile.dialect == Dialect::PostgreSQL && profile.extension == SqlExtension::None)
      return Version::Postgres14;
    break;
  case SqlFeature::PostgresStoredGenerated:
  case SqlFeature::PostgresVirtualGenerated:
    if (profile.dialect == Dialect::PostgreSQL && profile.extension == SqlExtension::None)
      return feature == SqlFeature::PostgresStoredGenerated ? Version::Postgres12 : Version::Postgres18;
    break;
  case SqlFeature::PostgresSetGenerationExpression:
  case SqlFeature::PostgresDropGenerationExpression:
    if (profile.dialect == Dialect::PostgreSQL && profile.extension == SqlExtension::None)
      return feature == SqlFeature::PostgresSetGenerationExpression ? Version::Postgres17 : Version::Postgres13;
    break;
  case SqlFeature::PostgresTemporalConstraints:
    if (profile.dialect == Dialect::PostgreSQL && profile.extension == SqlExtension::None)
      return Version::Postgres18;
    break;
  case SqlFeature::PostgresConflictSelect:
  case SqlFeature::PostgresCopyJson:
  case SqlFeature::PostgresRepack:
  case SqlFeature::PostgresWalWait:
    if (profile.dialect == Dialect::PostgreSQL && profile.extension == SqlExtension::None)
      return Version::Postgres19;
    break;
  case SqlFeature::WindowNullTreatment:
  case SqlFeature::WindowValuePosition:
    if (profile.extension != SqlExtension::None) break;
    if (profile.dialect == Dialect::Oracle) return Version::Any;
    if (profile.dialect == Dialect::MySQL) return Version::MySql8;
    if (feature == SqlFeature::WindowNullTreatment) {
      if (profile.dialect == Dialect::PostgreSQL) return Version::Postgres19;
      if (profile.dialect == Dialect::SQLServer) return Version::SqlServer2022;
    }
    break;
  case SqlFeature::OracleExistenceGuard:
    if (profile.dialect == Dialect::Oracle && profile.extension == SqlExtension::None)
      return Version::Oracle19_28;
    break;
  case SqlFeature::OracleModernSetOperators:
    if (profile.dialect == Dialect::Oracle && profile.extension == SqlExtension::None)
      return Version::Oracle21;
    break;
  case SqlFeature::OracleGroupingAliases:
  case SqlFeature::OracleDirectDelete:
    if (profile.dialect == Dialect::Oracle && profile.extension == SqlExtension::None)
      return Version::Oracle23;
    break;
  case SqlFeature::OracleGroupingPositions:
  case SqlFeature::OracleGroupingAll:
  case SqlFeature::OracleExtendedRowLockWait:
    if (profile.dialect == Dialect::Oracle && profile.extension == SqlExtension::None)
      return Version::Oracle26ai;
    break;
  case SqlFeature::SqlServerNamedWindows:
  case SqlFeature::SqlServerGenerateSeries:
    if (profile.dialect == Dialect::SQLServer && profile.extension == SqlExtension::None)
      return Version::SqlServerCompatibility160;
    break;
  case SqlFeature::SqlServerApproxPercentiles:
  case SqlFeature::SqlServerExactPercentiles:
    if (profile.dialect == Dialect::SQLServer && profile.extension == SqlExtension::None)
      return feature == SqlFeature::SqlServerApproxPercentiles ? Version::SqlServer2022Compatibility110
                                                               : Version::SqlServer2012Compatibility110;
    break;
  case SqlFeature::SqlServerSequence:
    if (profile.dialect == Dialect::SQLServer && profile.extension == SqlExtension::None)
      return Version::SqlServer2012;
    break;
  case SqlFeature::SqlServerStringAgg:
  case SqlFeature::SqlServerStringAggOrder:
    if (profile.dialect == Dialect::SQLServer && profile.extension == SqlExtension::None)
      return feature == SqlFeature::SqlServerStringAgg ? Version::SqlServer2017
                                                        : Version::SqlServer2017Compatibility110;
    break;
  case SqlFeature::SqlServerDistinctComparison:
    if (profile.dialect == Dialect::SQLServer && profile.extension == SqlExtension::None)
      return Version::SqlServer2022;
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
  case MinimumVersion::MySql8: return options.mySqlAtLeast(8, 0);
  case MinimumVersion::MySql8_0_13: return options.mySqlAtLeast(8, 0, 13);
  case MinimumVersion::MySql8_0_19: return options.mySqlAtLeast(8, 0, 19);
  case MinimumVersion::MySql8_0_31: return options.mySqlAtLeast(8, 0, 31);
  case MinimumVersion::MariaDb10_6: return options.mariaDbAtLeast(10, 6);
  case MinimumVersion::TiDb3: return !options.tiDbVersion || options.tiDbVersion->couldMeet(3);
  case MinimumVersion::TiDb6_5: return !options.tiDbVersion || options.tiDbVersion->couldMeet(6, 5);
  case MinimumVersion::TiDb6_6: return !options.tiDbVersion || options.tiDbVersion->couldMeet(6, 6);
  case MinimumVersion::TiDb8_5: return !options.tiDbVersion || options.tiDbVersion->couldMeet(8, 5);
  case MinimumVersion::TiDb8_5_7: return !options.tiDbVersion || options.tiDbVersion->couldMeet(8, 5, 7);
  case MinimumVersion::OceanBase4_2:
    return !options.oceanBaseVersion || options.oceanBaseVersion->couldMeet(4, 2);
  case MinimumVersion::Postgres12: return options.postgresAtLeast(12);
  case MinimumVersion::Postgres13: return options.postgresAtLeast(13);
  case MinimumVersion::Postgres14: return options.postgresAtLeast(14);
  case MinimumVersion::Postgres17: return options.postgresAtLeast(17);
  case MinimumVersion::Postgres18: return options.postgresAtLeast(18);
  case MinimumVersion::Postgres19: return options.postgresAtLeast(19);
  case MinimumVersion::Oracle19_28:
    return options.oracleMajor == 19 ? options.oracleReleaseUpdate.value_or(0) >= 28 : options.oracleAtLeast(23);
  case MinimumVersion::Oracle21: return options.oracleAtLeast(21);
  case MinimumVersion::Oracle23: return options.oracleAtLeast(23);
  case MinimumVersion::Oracle26ai:
    return !options.oracleMajor || *options.oracleMajor >= 26 ||
        (*options.oracleMajor == 23 && options.oracleReleaseUpdate.value_or(26) >= 26);
  case MinimumVersion::SqlServer2022: return options.sqlServerAtLeast(16);
  case MinimumVersion::SqlServer2012: return options.sqlServerAtLeast(11);
  case MinimumVersion::SqlServer2012Compatibility110:
    return options.sqlServerAtLeast(11) && options.sqlServerCompatibilityLevel.value_or(110) >= 110;
  case MinimumVersion::SqlServer2017: return options.sqlServerAtLeast(14);
  case MinimumVersion::SqlServer2017Compatibility110:
    return options.sqlServerAtLeast(14) && options.sqlServerCompatibilityLevel.value_or(110) >= 110;
  case MinimumVersion::SqlServer2022Compatibility110:
    return options.sqlServerAtLeast(16) && options.sqlServerCompatibilityLevel.value_or(110) >= 110;
  case MinimumVersion::SqlServerCompatibility160:
    return options.sqlServerAtLeast(16) &&
           (!options.sqlServerCompatibilityLevel || *options.sqlServerCompatibilityLevel >= 160);
  case MinimumVersion::SqlServer2025: return options.sqlServerAtLeast(17);
  }
  return false;
}

} // namespace

bool intersectBindsTighter(Dialect dialect) {
  return dialect != Dialect::Oracle && dialect != Dialect::OceanBase && dialect != Dialect::SQLite;
}

bool supportsSetAll(DialectProfile profile, SetKind kind) {
  if (kind == SetKind::Union) return true;
  switch (profile.dialect) {
  case Dialect::Oracle: return hasFeatureGrammar(profile, SqlFeature::OracleModernSetOperators);
  case Dialect::SQLServer: case Dialect::SQLite: case Dialect::H2:
  case Dialect::TiDB: case Dialect::OceanBase: return false;
  default: return true;
  }
}

bool supportsExplicitSetDistinct(DialectProfile profile, SetKind kind) {
  if (profile.dialect == Dialect::Oracle)
    return hasFeatureGrammar(profile, SqlFeature::OracleModernSetOperators);
  if (profile.dialect == Dialect::SQLServer) return false;
  if (profile.dialect == Dialect::H2 || profile.dialect == Dialect::OceanBase)
    return kind == SetKind::Union;
  return true;
}

bool hasFeatureGrammar(DialectProfile profile, SqlFeature feature) {
  return featureVersion(profile, feature).has_value();
}

FeatureStatus featureStatus(Dialect dialect, const LanguageOptions &options, SqlFeature feature) {
  const auto minimum = featureVersion({dialect, options.extension}, feature);
  if (!minimum) return FeatureStatus::Unavailable;
  return meetsMinimumVersion(options, *minimum) ? FeatureStatus::Available : FeatureStatus::RequiresNewerVersion;
}

bool windowSupportsNullTreatment(Dialect dialect, std::string_view nativeName) {
  return nativeName == "LEAD" || nativeName == "LAG" || nativeName == "FIRST_VALUE" ||
         nativeName == "LAST_VALUE" || (dialect != Dialect::SQLServer && nativeName == "NTH_VALUE");
}
bool windowSupportsIgnoringNulls(Dialect dialect) {
  return dialect == Dialect::PostgreSQL || dialect == Dialect::Oracle || dialect == Dialect::SQLServer;
}
bool windowSupportsLastPosition(Dialect dialect) {
  return dialect == Dialect::Oracle;
}

bool oracleExistenceGuardObject(ObjectKind kind) {
  switch (kind) {
  case ObjectKind::Table: case ObjectKind::View: case ObjectKind::MaterializedView:
  case ObjectKind::Index: case ObjectKind::Sequence: case ObjectKind::Function: case ObjectKind::Procedure:
    return true;
  default:
    return false;
  }
}
bool mysqlAlterIndexGuard(Dialect dialect, AlterKind kind, bool unique) {
  if (dialect == Dialect::MariaDB) return true;
  return dialect == Dialect::TiDB &&
      (kind == AlterKind::DropIndex || (kind == AlterKind::AddIndex && !unique));
}

std::optional<PostgresJsonOperator> postgresJsonOperator(std::string_view spelling) {
  using Operand = PostgresOperatorOperand;
  using Result = PostgresOperatorResult;
  if (spelling == "->") return PostgresJsonOperator{Operand::KeyOrIndex, Result::Document, true};
  if (spelling == "->>") return PostgresJsonOperator{Operand::KeyOrIndex, Result::Text, false};
  if (spelling == "#>") return PostgresJsonOperator{Operand::Keys, Result::Document, false};
  if (spelling == "#>>") return PostgresJsonOperator{Operand::Keys, Result::Text, false};
  if (spelling == "?") return PostgresJsonOperator{Operand::Key, Result::Boolean, true};
  if (spelling == "?|" || spelling == "?&") return PostgresJsonOperator{Operand::Keys, Result::Boolean, true};
  if (spelling == "@>" || spelling == "<@") return PostgresJsonOperator{Operand::Json, Result::Boolean, true};
  if (spelling == "@?" || spelling == "@@") return PostgresJsonOperator{Operand::JsonPath, Result::Boolean, spelling == "@@"};
  if (spelling == "#-") return PostgresJsonOperator{Operand::Keys, Result::Jsonb, false};
  return {};
}

bool postgresNativeType(const SqlType &type, std::string_view name) {
  return !type.arrayDimensions && !type.opaqueName.empty() && type.opaqueName.back() == name &&
      (type.opaqueName.size() == 1 || (type.opaqueName.size() == 2 && type.opaqueName.front() == "pg_catalog"));
}

std::optional<SqlServerJsonSyntax> sqlServerJsonSyntax(std::string_view name) {
  if (name == "JSON_OBJECT") return SqlServerJsonSyntax{SqlFeature::SqlServerJsonConstructor, true};
  if (name == "JSON_ARRAY") return SqlServerJsonSyntax{SqlFeature::SqlServerJsonConstructor, false};
  if (name == "JSON_OBJECTAGG") return SqlServerJsonSyntax{SqlFeature::SqlServerJsonAggregate, true};
  if (name == "JSON_ARRAYAGG") return SqlServerJsonSyntax{SqlFeature::SqlServerJsonAggregate, false};
  return {};
}
bool sqlServerApproxPercentile(std::string_view name) {
  return name == "APPROX_PERCENTILE_CONT" || name == "APPROX_PERCENTILE_DISC";
}
bool sqlServerExactPercentile(std::string_view name) {
  return name == "PERCENTILE_CONT" || name == "PERCENTILE_DISC";
}

} // namespace navidog::sql::compiler
