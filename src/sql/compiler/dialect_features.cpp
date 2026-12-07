#include "quesail/sql/compiler/dialect_features.hpp"
#include <initializer_list>

namespace quesail::sql::compiler {
namespace {

using VersionRequirement = bool (*)(const LanguageOptions &);

bool anyVersion(const LanguageOptions &) { return true; }

template<int Major, int Minor, int Patch = 0>
bool mysqlVersion(const LanguageOptions &options) {
  return options.mySqlAtLeast(Major, Minor, Patch);
}

template<int Major, int Minor>
bool mariaDbVersion(const LanguageOptions &options) {
  return options.mariaDbAtLeast(Major, Minor);
}

template<int Major, int Minor = 0, int Patch = 0>
bool tiDbVersion(const LanguageOptions &options) {
  return !options.tiDbVersion || options.tiDbVersion->couldMeet(Major, Minor, Patch);
}

template<int Major, int Minor>
bool oceanBaseVersion(const LanguageOptions &options) {
  return !options.oceanBaseVersion || options.oceanBaseVersion->couldMeet(Major, Minor);
}

template<int Major>
bool openGaussVersion(const LanguageOptions &options) {
  return !options.openGaussVersion || options.openGaussVersion->couldMeet(Major);
}

template<int Major, int Minor, int Patch = 0>
bool nativeProductVersion(const LanguageOptions &options) {
  return !options.nativeProductVersion || options.nativeProductVersion->couldMeet(Major, Minor, Patch);
}
bool yugabyteDropTypeAttribute(const LanguageOptions &options) {
  const auto &release = options.nativeProductVersion;
  return !release || (release->major == 2025 ? release->couldMeet(2025, 2, 5)
                                             : release->couldMeet(2026, 1, 1));
}

template<int Major>
bool postgresVersion(const LanguageOptions &options) {
  return options.postgresAtLeast(Major);
}

template<int Major>
bool oracleVersion(const LanguageOptions &options) {
  return options.oracleAtLeast(Major);
}

bool oracleExistenceGuardVersion(const LanguageOptions &options) {
  return options.oracleMajor == 19 ? options.oracleReleaseUpdate.value_or(0) >= 28
                                   : options.oracleAtLeast(23);
}

bool oracleTableMacroVersion(const LanguageOptions &options) {
  return options.oracleMajor == 19 ? options.oracleReleaseUpdate.value_or(0) >= 7
                                   : options.oracleAtLeast(20);
}

bool oracle26ai(const LanguageOptions &options) {
  return !options.oracleMajor || *options.oracleMajor >= 26 ||
         (*options.oracleMajor == 23 && options.oracleReleaseUpdate.value_or(26) >= 26);
}

template<int Major, int Compatibility = 0>
bool sqlServerVersion(const LanguageOptions &options) {
  return options.sqlServerAtLeast(Major) &&
         (!options.sqlServerCompatibilityLevel || *options.sqlServerCompatibilityLevel >= Compatibility);
}

struct FeatureRequirement {
  constexpr FeatureRequirement(SqlFeature feature, VersionRequirement version = anyVersion)
      : feature(feature), version(version) {}
  SqlFeature feature;
  VersionRequirement version;
};

template<class Enum>
constexpr std::size_t index(Enum value) { return static_cast<std::size_t>(value); }

constexpr auto featureTable = [] {
  using F = SqlFeature;
  using D = Dialect;
  using E = SqlExtension;
  using FeatureSet = std::array<VersionRequirement, index(F::Count)>;
  using CompatibilityModes = std::array<FeatureSet, index(E::Count)>;
  std::array<CompatibilityModes, index(D::Count)> table{};
  const auto registerFeatures = [&](DialectProfile profile, std::initializer_list<FeatureRequirement> features) {
    auto &profileFeatures = table[index(profile.dialect)][index(profile.extension)];
    for (const auto &feature : features) {
      auto &check = profileFeatures[index(feature.feature)];
      if (check) throw "duplicate SQL feature registration for profile";
      check = feature.version;
    }
  };

  registerFeatures({D::MySQL, E::None}, {
    {F::MySqlDo},
    {F::MySqlUtcCast, mysqlVersion<8, 0, 22>},
    {F::StandardTrim},
    {F::InvisibleColumns, mysqlVersion<8, 0, 23>},
    {F::RoutineSqlBody},
    {F::MySqlValuesRow, mysqlVersion<8, 0, 19>},
    {F::MySqlSpecialIndex},
    {F::MySqlFullTextSearch},
    {F::MySqlOnlineDdl},
    {F::MySqlAlterIndex},
    {F::MySqlExpressionIndex, mysqlVersion<8, 0, 13>},
    {F::MySqlIndexVisibility, mysqlVersion<8, 0>},
    {F::MySqlIntersectExcept, mysqlVersion<8, 0, 31>},
    {F::MySqlLayeredQueryTail, mysqlVersion<8, 0, 31>},
    {F::MySqlEnhancedRowLocks, mysqlVersion<8, 0, 1>},
    {F::BoundedRecursiveUnion, mysqlVersion<8, 0, 19>},
    {F::WindowNullTreatment, mysqlVersion<8, 0>},
    {F::WindowValuePosition, mysqlVersion<8, 0>},
  });
  for (const auto mode : {E::None, E::MariaDbOracle})
    registerFeatures({D::MariaDB, mode}, {
      {F::MySqlDo},
      {F::MariaDbSequences, mariaDbVersion<10, 3>},
      {F::MariaDbTypedSequences, mariaDbVersion<11, 5>},
      {F::MariaDbRowAndAnchoredTypes, mariaDbVersion<10, 3>},
      {F::MariaDbRowAndAnchoredResults, mariaDbVersion<11, 7>},
      {F::MariaDbTriggerUpdateColumns, mariaDbVersion<11, 8>},
      {F::MariaDbTriggerEvents, mariaDbVersion<12, 0>},
      {F::InvisibleColumns, mariaDbVersion<10, 3>},
      {F::StandardTrim},
      {F::RoutineSqlBody},
      {F::MySqlSpecialIndex},
      {F::MySqlFullTextSearch},
      {F::MySqlOnlineDdl},
      {F::MySqlAlterIndex},
      {F::MySqlIndexVisibility, mariaDbVersion<10, 6>},
    });
  registerFeatures({D::TiDB, E::None}, {
    {F::MySqlDo},
    {F::MySqlOnlineDdl, tiDbVersion<3>},
    {F::MySqlAlterIndex},
    {F::MySqlExpressionIndex},
    {F::MySqlIndexVisibility},
    {F::BoundedRecursiveUnion},
    {F::TiDbTtl, tiDbVersion<6, 5>},
    {F::TiDbTtlJobInterval, tiDbVersion<6, 6>},
    {F::TiDbPartialIndex, tiDbVersion<8, 5, 7>},
    {F::TiDbIndexAdvisor, tiDbVersion<8, 5>},
  });
  const std::initializer_list<FeatureRequirement> oceanBaseTableGroups = {
    FeatureRequirement{F::OceanBaseTableGroup},
    FeatureRequirement{F::OceanBaseTableGroupSharding, oceanBaseVersion<4, 2>},
    FeatureRequirement{F::OceanBaseTableGroupCatalog, oceanBaseVersion<4, 0>},
  };
  registerFeatures({D::OceanBase, E::None}, oceanBaseTableGroups);
  registerFeatures({D::Oracle, E::OceanBaseOracle}, oceanBaseTableGroups);
  registerFeatures({D::OceanBase, E::None}, {
    {F::StandardTrim},
    {F::RoutineSqlBody},
    {F::MySqlAlterIndex},
    {F::MySqlExpressionIndex},
    {F::MySqlIndexVisibility},
    {F::OceanBaseShowTableGroups}, {F::OceanBaseExplainNative},
  });
  registerFeatures({D::PostgreSQL, E::None}, {
    {F::AtTimeZone}, {F::AtLocalTimeZone, postgresVersion<17>},
    {F::StandardTrim},
    {F::PostgresTrimList},
    {F::PostgresRowLocks},
    {F::PostgresCompositeFields},
    {F::PostgresUserTypes}, {F::PostgresAlterTypeAttributes}, {F::PostgresDropTypeAttribute},
    {F::RoutineSqlBody},
    {F::PostgresJsonOperators},
    {F::PostgresJsonPathOperators, postgresVersion<12>},
    {F::PostgresJsonMutationOperators},
    {F::PostgresJsonbSubscripts, postgresVersion<14>},
    {F::PostgresGroupingQuantifier, postgresVersion<14>},
    {F::PostgresConflictSelect, postgresVersion<19>},
    {F::PostgresCopyJson, postgresVersion<19>},
    {F::PostgresRepack, postgresVersion<19>},
    {F::PostgresWalWait, postgresVersion<19>},
    {F::PostgresStoredGenerated, postgresVersion<12>},
    {F::PostgresVirtualGenerated, postgresVersion<18>},
    {F::PostgresSetGenerationExpression, postgresVersion<17>},
    {F::PostgresDropGenerationExpression, postgresVersion<13>},
    {F::PostgresTemporalConstraints, postgresVersion<18>},
    {F::WindowNullTreatment, postgresVersion<19>},
  });
  table[index(D::PostgreSQL)][index(E::PolarDbPostgres)] = table[index(D::PostgreSQL)][index(E::None)];
  registerFeatures({D::PostgreSQL, E::PolarDbPostgres}, {
    {F::PolarDbSkipPartitionConstraintValidation, postgresVersion<17>},
    {F::PolarDbAlterSystemOptions, postgresVersion<15>}
  });
  registerFeatures({D::Oracle, E::None}, {
    {F::AtTimeZone}, {F::AtLocalTimeZone},
    {F::StandardTrim},
    {F::OracleTableMacro, oracleTableMacroVersion},
    {F::OracleExplicitMacroKind, oracleVersion<21>},
    {F::OracleExtendedIterators, oracleVersion<21>},
    {F::InvisibleColumns, oracleVersion<12>},
    {F::RoutineSqlBody},
    {F::WindowNullTreatment},
    {F::WindowValuePosition},
    {F::OracleExistenceGuard, oracleExistenceGuardVersion},
    {F::OracleModernSetOperators, oracleVersion<21>},
    {F::OracleGroupingAliases, oracleVersion<23>},
    {F::OracleDirectDelete, oracleVersion<23>},
    {F::OracleReturningRowVersion, oracleVersion<23>},
    {F::OracleMergeReturning, oracleVersion<23>},
    {F::OracleGroupingPositions, oracle26ai},
    {F::OracleGroupingAll, oracle26ai},
    {F::OracleExtendedRowLockWait, oracle26ai},
  });
  registerFeatures({D::SQLServer, E::None}, {
    {F::AtTimeZone, sqlServerVersion<13>},
    {F::StandardTrim, sqlServerVersion<14>},
    {F::SqlServerTrimDirection, sqlServerVersion<16, 160>},
    {F::RoutineSqlBody},
    {F::WindowNullTreatment, sqlServerVersion<16>},
    {F::SqlServerNamedWindows, sqlServerVersion<16, 160>},
    {F::SqlServerGenerateSeries, sqlServerVersion<16, 160>},
    {F::SqlServerApproxPercentiles, sqlServerVersion<16, 110>},
    {F::SqlServerExactPercentiles, sqlServerVersion<11, 110>},
    {F::SqlServerStringAgg, sqlServerVersion<14>},
    {F::SqlServerStringAggOrder, sqlServerVersion<14, 110>},
    {F::SqlServerSequence, sqlServerVersion<11>},
    {F::SqlServerDistinctComparison, sqlServerVersion<16>},
    {F::SqlServerJsonConstructor, sqlServerVersion<16>},
    {F::SqlServerJsonAggregate, sqlServerVersion<17>},
    {F::SqlServerJsonReturning, sqlServerVersion<17>},
  });
  registerFeatures({D::Oracle, E::OceanBaseOracle}, {{F::RoutineSqlBody}, {F::OceanBaseExplainNative}});
  registerFeatures({D::Oracle, E::Dameng}, {{F::RoutineSqlBody}, {F::NativeRoutineEmission},
                                           {F::StandardTrim}, {F::DamengIdentity}});
  registerFeatures({D::MonetDb, E::None}, {
    {F::MonetDbUnicodeQuoted, nativeProductVersion<11, 33>},
    {F::MonetDbIndexExistenceGuard, nativeProductVersion<11, 55>}});
  registerFeatures({D::Drill, E::None}, {{F::DrillQuotingOptions, nativeProductVersion<1, 11>}});
  registerFeatures({D::Firebird, E::None}, {{F::RoutineSqlBody}, {F::FirebirdExtendedTypes, nativeProductVersion<4, 0>},
                                          {F::FirebirdWideHexLiteral, nativeProductVersion<4, 0, 1>},
                                          {F::FirebirdSessionManagement, nativeProductVersion<4, 0>},
                                          {F::AtTimeZone, nativeProductVersion<4, 0>},
                                          {F::AtLocalTimeZone, nativeProductVersion<4, 0>},
                                          {F::FirebirdSegmentedStrings, nativeProductVersion<5, 0>}});
  registerFeatures({D::PostgreSQL, E::CockroachDb}, {
    {F::AtTimeZone},
    {F::RoutineSqlBody}, {F::CockroachUpsert}, {F::CockroachReturningNothing}, {F::CockroachHistoricalRead},
    {F::CockroachExplain}, {F::CockroachExplainFingerprint, nativeProductVersion<26, 1>}, {F::PostgresRowLocks},
  });
  registerFeatures({D::PostgreSQL, E::YugabyteDb}, {
    {F::AtTimeZone},
    {F::RoutineSqlBody}, {F::YugabyteExplain}, {F::YugabyteExplainPlanIds, nativeProductVersion<2025, 2, 3>},
    {F::PostgresRowLocks},
    {F::PostgresCompositeFields},
    {F::PostgresUserTypes}, {F::PostgresDropTypeAttribute, yugabyteDropTypeAttribute}, {F::NativeRoutineEmission},
  });
  registerFeatures({D::PostgreSQL, E::SpannerPostgres}, {
    {F::PostgresStoredGenerated}, {F::PostgresVirtualGenerated}
  });
  registerFeatures({D::PostgreSQL, E::OpenGauss}, {
    {F::AtTimeZone}, {F::StandardTrim}, {F::RoutineSqlBody}, {F::PostgresJsonOperators}, {F::PostgresStoredGenerated},
    {F::OpenGaussDatabaseExistenceGuard, openGaussVersion<7>},
    {F::OpenGaussDuplicateKey}, {F::OpenGaussOnConflict, openGaussVersion<7>}
  });
  registerFeatures({D::Trino, E::None}, {{F::TrinoExecuteImmediate, nativeProductVersion<418, 0>},
                                       {F::TrinoColumnDefault, nativeProductVersion<477, 0>},
                                       {F::TrinoSetTableProperties, nativeProductVersion<364, 0>},
                                       {F::TrinoReplaceTable, nativeProductVersion<431, 0>},
                                       {F::TrinoViewExistenceGuard, nativeProductVersion<484, 0>},
                                       {F::TrinoMaterializedViews},
                                       {F::TrinoRenameMaterializedView, nativeProductVersion<364, 0>},
                                       {F::TrinoMaterializedViewProperties, nativeProductVersion<369, 0>},
                                       {F::TrinoMaterializedViewGracePeriod, nativeProductVersion<411, 0>},
                                       {F::TrinoMaterializedViewStaleness, nativeProductVersion<479, 0>},
                                       {F::TrinoCurrentNamespace, nativeProductVersion<357, 0>},
                                       {F::TrinoSetTimeZone, nativeProductVersion<359, 0>},
                                       {F::TrinoRoleCatalog, nativeProductVersion<362, 0>},
                                       {F::TrinoIntervalPrecision, nativeProductVersion<484, 0>},
                                       {F::TrinoUnicodeBinaryWhitespace, nativeProductVersion<377, 0>}});
  registerFeatures({D::Trino, E::PrestoSql}, {{F::TrinoMaterializedViews}});
  registerFeatures({D::Trino, E::Athena}, {{F::TrinoUnicodeBinaryWhitespace}});
  registerFeatures({D::H2, E::None}, {{F::AtTimeZone, nativeProductVersion<1, 4, 200>},
                                     {F::AtLocalTimeZone, nativeProductVersion<1, 4, 200>}, {F::Qualify}});
  registerFeatures({D::PostgreSQL, E::DuckDb}, {
    {F::AtTimeZone}, {F::Qualify}, {F::DuckDbMacros}, {F::StandardTrim}, {F::PostgresTrimList},
  });
  registerFeatures({D::MySQL, E::ClickHouse}, {{F::Qualify}});
  registerFeatures({D::MySQL, E::StarRocks}, {{F::Qualify}});
  registerFeatures({D::SparkSql, E::DatabricksSql}, {{F::Qualify}});
  registerFeatures({D::GoogleSql, E::BigQuery}, {{F::Qualify}});
  registerFeatures({D::PostgreSQL, E::Redshift}, {{F::Qualify}});
  registerFeatures({D::SQLServer, E::FabricWarehouse}, {{F::Qualify}, {F::SqlServerNamedWindows}});
  registerFeatures({D::PostgreSQL, E::EdbAdvancedServer}, {{F::EdbGeneralizedHierarchy, nativeProductVersion<14, 1>}});
  registerFeatures({D::Snowflake, E::None}, {{F::Qualify}});
  registerFeatures({D::Dremio, E::None}, {{F::Qualify}});
  registerFeatures({D::Databend, E::None}, {{F::Qualify}});
  registerFeatures({D::Teradata, E::None}, {{F::Qualify}});
  registerFeatures({D::Exasol, E::None}, {{F::Qualify}});
  registerFeatures({D::Pinot, E::None}, {{F::Qualify}});
  return table;
}();

VersionRequirement featureVersion(DialectProfile profile, SqlFeature feature) {
  const auto dialect = index(profile.dialect);
  const auto extension = index(profile.extension);
  if (dialect >= featureTable.size() || extension >= featureTable.front().size() ||
      index(feature) >= index(SqlFeature::Count))
    return nullptr;
  const auto required = featureTable[dialect][extension][index(feature)];
  // PolarDB PostgreSQL has an explicit feature set with its own release gates.
  if (required || !usesCoreSqlGrammar(profile.extension) || profile.extension == SqlExtension::PolarDbPostgres)
    return required;
  return featureTable[dialect][index(SqlExtension::None)][index(feature)];
}

} // namespace

RowLockGrammar rowLockGrammar(Dialect dialect, const LanguageOptions &options) {
  using Targets = RowLockTargets;
  using Wait = RowLockWaitGrammar;
  if (dialect == Dialect::Oracle &&
      (options.extension == SqlExtension::None || options.extension == SqlExtension::OceanBaseOracle ||
       options.extension == SqlExtension::Dameng))
    return {Targets::Columns, Wait::Integer};
  if (dialect == Dialect::PostgreSQL) {
    if (options.extension == SqlExtension::OpenGauss)
      return {Targets::Relations, Wait::Integer, Wait::Integer, Wait::Unavailable, true, false, true};
    if (hasFeatureGrammar({dialect, options.extension}, SqlFeature::PostgresRowLocks))
      return {Targets::Relations, Wait::Immediate, Wait::Immediate, Wait::Unavailable, true, false, true};
  }
  if (!usesCoreSqlGrammar(options.extension)) return {};
  switch (dialect) {
  case Dialect::MySQL:
    if (featureStatus(dialect, options, SqlFeature::MySqlEnhancedRowLocks) == FeatureStatus::Available)
      return {Targets::Relations, Wait::Immediate, Wait::Immediate, Wait::Plain, false, false, true};
    return {Targets::None, Wait::Plain, Wait::Unavailable, Wait::Plain};
  case Dialect::MariaDB:
    return {Targets::None, Wait::NumericWithPlus, Wait::Unavailable, Wait::NumericWithPlus};
  case Dialect::OceanBase:
    return {Targets::None, Wait::Numeric, Wait::Unavailable, Wait::Plain, false, true};
  case Dialect::TiDB:
    return {Targets::Relations, Wait::Integer, Wait::Immediate, Wait::Plain};
  case Dialect::H2:
    return {Targets::None, Wait::Numeric};
  default:
    return {};
  }
}

bool intersectBindsTighter(Dialect dialect) {
  return dialect != Dialect::Oracle && dialect != Dialect::OceanBase && dialect != Dialect::SQLite;
}

bool supportsSetAll(DialectProfile profile, SetKind kind) {
  if (kind == SetKind::Union) return true;
  switch (profile.dialect) {
  case Dialect::Oracle:
    return profile.extension == SqlExtension::Dameng ||
           hasFeatureGrammar(profile, SqlFeature::OracleModernSetOperators);
  case Dialect::SQLServer: case Dialect::SQLite: case Dialect::H2:
  case Dialect::TiDB: case Dialect::OceanBase: return false;
  default: return true;
  }
}

bool supportsExplicitSetDistinct(DialectProfile profile, SetKind kind) {
  if (profile.dialect == Dialect::Oracle)
    return profile.extension == SqlExtension::Dameng ||
           hasFeatureGrammar(profile, SqlFeature::OracleModernSetOperators);
  if (profile.dialect == Dialect::SQLServer) return false;
  if (profile.dialect == Dialect::H2 || profile.dialect == Dialect::OceanBase)
    return kind == SetKind::Union;
  return true;
}

bool hasFeatureGrammar(DialectProfile profile, SqlFeature feature) {
  return featureVersion(profile, feature) != nullptr;
}

FeatureStatus featureStatus(Dialect dialect, const LanguageOptions &options, SqlFeature feature) {
  const auto minimum = featureVersion({dialect, options.extension}, feature);
  if (!minimum) return FeatureStatus::Unavailable;
  return minimum(options) ? FeatureStatus::Available : FeatureStatus::RequiresNewerVersion;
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
OracleMacroOperandKind oracleMacroOperandKind(const std::vector<std::string> &name) {
  if (name.size() < 2 || name.size() > 3 || (name.size() == 3 && name.front() != "SYS"))
    return OracleMacroOperandKind::Scalar;
  if (name[name.size() - 2] != "DBMS_TF") return OracleMacroOperandKind::Scalar;
  if (name.back() == "TABLE_T") return OracleMacroOperandKind::Relation;
  if (name.back() == "COLUMNS_T") return OracleMacroOperandKind::ColumnNames;
  return OracleMacroOperandKind::Scalar;
}
bool oracleMacroResultTypeAllowed(const BasicTypeSpec<std::vector<std::string>> &syntax, const SqlType &type) {
  return syntax.anchor != TypeAnchor::None ||
      ((type.family == TypeFamily::Unknown || valueCategory(type) == ValueType::String) &&
       (syntax.name.size() != 1 || syntax.name.front() != "LONG"));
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

} // namespace quesail::sql::compiler
