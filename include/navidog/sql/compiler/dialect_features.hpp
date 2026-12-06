#pragma once
#include "compiler.hpp"
#include <array>

namespace navidog::sql::compiler {

enum class SqlFeature {
  Qualify,
  MySqlDo,
  MySqlValuesRow,
  MySqlSpecialIndex,
  MySqlFullTextSearch,
  MySqlOnlineDdl,
  MySqlAlterIndex,
  MySqlExpressionIndex,
  MySqlIndexVisibility,
  MySqlIntersectExcept,
  MySqlLayeredQueryTail,
  TiDbPartialIndex,
  TiDbTtl,
  TiDbTtlJobInterval,
  TiDbIndexAdvisor,
  OceanBaseTableGroup,
  OceanBaseTableGroupSharding,
  OceanBaseShowTableGroups,
  BoundedRecursiveUnion,
  PostgresJsonOperators,
  PostgresJsonPathOperators,
  PostgresJsonMutationOperators,
  PostgresJsonbSubscripts,
  PostgresGroupingQuantifier,
  PostgresConflictSelect,
  PostgresCopyJson,
  PostgresRepack,
  PostgresWalWait,
  WindowNullTreatment,
  WindowValuePosition,
  DamengIdentity,
  OracleExistenceGuard,
  OracleGroupingAliases,
  OracleGroupingPositions,
  OracleGroupingAll,
  OracleModernSetOperators,
  OracleDirectDelete,
  OracleExtendedRowLockWait,
  SqlServerNamedWindows,
  SqlServerGenerateSeries,
  SqlServerApproxPercentiles,
  SqlServerExactPercentiles,
  SqlServerStringAgg,
  SqlServerSequence,
  SqlServerStringAggOrder,
  SqlServerDistinctComparison,
  SqlServerJsonConstructor,
  SqlServerJsonAggregate,
  SqlServerJsonReturning,
  PostgresStoredGenerated,
  PostgresVirtualGenerated,
  PostgresSetGenerationExpression,
  PostgresDropGenerationExpression,
  PostgresTemporalConstraints,
  MySqlEnhancedRowLocks,
  OceanBaseTableGroupCatalog,
  OceanBaseExplainNative,
  RoutineSqlBody,
  DuckDbMacros,
  StandardTrim,
  PostgresTrimList,
  SqlServerTrimDirection,
  InvisibleColumns,
  OracleTableMacro,
  OracleExplicitMacroKind,
  OracleExtendedIterators,
  OpenGaussDatabaseExistenceGuard,
  OpenGaussDuplicateKey,
  OpenGaussOnConflict,
  CockroachUpsert,
  CockroachReturningNothing,
  CockroachHistoricalRead,
  CockroachExplain,
  CockroachExplainFingerprint,
  YugabyteExplain,
  YugabyteExplainPlanIds,
  PostgresRowLocks,
  PostgresCompositeFields,
  PostgresUserTypes,
  PostgresAlterTypeAttributes,
  PostgresDropTypeAttribute,
  NativeRoutineEmission,
  MariaDbSequences,
  MariaDbTypedSequences,
  MariaDbRowAndAnchoredTypes,
  MariaDbRowAndAnchoredResults,
  MariaDbTriggerUpdateColumns,
  MariaDbTriggerEvents,
  AtTimeZone,
  AtLocalTimeZone,
  MySqlUtcCast,
  TrinoExecuteImmediate,
  TrinoColumnDefault,
  TrinoSetTableProperties,
  TrinoReplaceTable,
  TrinoViewExistenceGuard,
  TrinoMaterializedViews,
  TrinoRenameMaterializedView,
  TrinoMaterializedViewProperties,
  TrinoMaterializedViewGracePeriod,
  TrinoMaterializedViewStaleness,
  TrinoCurrentNamespace,
  TrinoSetTimeZone,
  TrinoRoleCatalog,
  TrinoIntervalPrecision,
  FirebirdExtendedTypes,
  FirebirdWideHexLiteral,
  FirebirdSessionManagement,
  PolarDbSkipPartitionConstraintValidation,
  FirebirdSegmentedStrings,
  MonetDbUnicodeQuoted,
  MonetDbIndexExistenceGuard,
  DrillQuotingOptions,
  TrinoUnicodeBinaryWhitespace,
  PolarDbAlterSystemOptions,
  OracleReturningRowVersion,
  OracleMergeReturning,
  EdbGeneralizedHierarchy,
  Count
};

enum class FeatureStatus { Unavailable, RequiresNewerVersion, Available };

constexpr SqlFeature oracleMacroFeature(OracleSqlMacroKind kind) {
  return kind == OracleSqlMacroKind::Table ? SqlFeature::OracleTableMacro : SqlFeature::OracleExplicitMacroKind;
}
constexpr std::string_view oracleMacroSpelling(const OracleSqlMacro &macro) {
  if (!macro.explicitKind) return "SQL_MACRO";
  return macro.kind == OracleSqlMacroKind::Table ? "SQL_MACRO(TABLE)" : "SQL_MACRO(SCALAR)";
}
bool oracleMacroResultTypeAllowed(const BasicTypeSpec<std::vector<std::string>> &, const SqlType &);

enum class RowLockTargets { None, Relations, Columns };
enum class RowLockWaitGrammar { Unavailable, Plain, Immediate, Integer, Numeric, NumericWithPlus };
struct RowLockGrammar {
  RowLockTargets targets = RowLockTargets::None;
  RowLockWaitGrammar update = RowLockWaitGrammar::Unavailable;
  RowLockWaitGrammar share = RowLockWaitGrammar::Unavailable;
  RowLockWaitGrammar legacyShare = RowLockWaitGrammar::Unavailable;
  bool keyStrengths = false;
  bool noWaitAlias = false;
  bool multiple = false;
};
RowLockGrammar rowLockGrammar(Dialect, const LanguageOptions &);
bool intersectBindsTighter(Dialect);
bool supportsSetAll(DialectProfile, SetKind);
bool supportsExplicitSetDistinct(DialectProfile, SetKind);

// Grammar shape independent of server version. IR consumers use this with the
// source profile to identify semantics already established by the frontend.
bool hasFeatureGrammar(DialectProfile profile, SqlFeature feature);

// Resolve the feature against the selected server version and compatibility mode.
FeatureStatus featureStatus(Dialect dialect, const LanguageOptions &options, SqlFeature feature);
inline constexpr std::array<std::string_view, 3> oceanBaseTableGroupShardingModes{
    "NONE", "PARTITION", "ADAPTIVE"};
bool oracleExistenceGuardObject(ObjectKind);
bool mysqlAlterIndexGuard(Dialect, AlterKind, bool unique = false);
constexpr bool mysqlIndexAlteration(AlterKind kind) {
  return kind == AlterKind::AddIndex || kind == AlterKind::DropIndex || kind == AlterKind::RenameIndex ||
         kind == AlterKind::SetIndexVisibility;
}
bool windowSupportsNullTreatment(Dialect, std::string_view nativeName);
bool windowSupportsIgnoringNulls(Dialect);
bool windowSupportsLastPosition(Dialect);

enum class PostgresOperatorOperand { KeyOrIndex, Keys, Key, Json, JsonPath };
enum class PostgresOperatorResult { Document, Text, Boolean, Jsonb };

struct PostgresJsonOperator {
  PostgresOperatorOperand right;
  PostgresOperatorResult result;
  bool overloaded;
};

std::optional<PostgresJsonOperator> postgresJsonOperator(std::string_view spelling);

// Includes the pg_catalog-qualified spelling used by server metadata.
bool postgresNativeType(const SqlType &type, std::string_view name);

struct SqlServerJsonSyntax {
  SqlFeature feature;
  bool object;
};

std::optional<SqlServerJsonSyntax> sqlServerJsonSyntax(std::string_view uppercaseName);
bool sqlServerApproxPercentile(std::string_view uppercaseName);
bool sqlServerExactPercentile(std::string_view uppercaseName);

} // namespace navidog::sql::compiler
