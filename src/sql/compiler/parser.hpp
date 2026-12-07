#pragma once
#include "quesail/sql/compiler/compiler.hpp"
#include <array>
#include <map>
#include <stdexcept>
#include <unordered_set>

namespace quesail::sql::compiler {
struct SqlServerJsonSyntax;
class ScriptContext;
enum class SqlServerMethodOwner;
void lex(Compilation &compilation, bool opaqueComments = false,
         bool recoverSymbols = false);
inline char oracleAlternativeQuoteCloser(char opening) {
  switch (opening) {
  case '[': return ']';
  case '(': return ')';
  case '{': return '}';
  case '<': return '>';
  default: return opening;
  }
}
inline constexpr std::string_view oracleCursorAttributes[] = {"FOUND", "ISOPEN", "NOTFOUND", "ROWCOUNT"};
inline constexpr std::string_view oracleBulkExceptionFields[] = {"ERROR_INDEX", "ERROR_CODE"};
bool isOracleCursorAttribute(std::string_view);
inline bool oracleBulkCursorAttribute(std::string_view value) {
  return value == "BULK_ROWCOUNT" || value == "BULK_EXCEPTIONS.COUNT" ||
         value == "BULK_EXCEPTIONS.ERROR_INDEX" || value == "BULK_EXCEPTIONS.ERROR_CODE";
}
inline std::string_view oracleExceptionStatusName(const std::vector<std::string> &name) {
  if (name.empty() || name.size() > 3 ||
      (name.size() >= 2 && name[name.size() - 2] != "STANDARD") ||
      (name.size() == 3 && name.front() != "SYS"))
    return {};
  return name.back() == "SQLCODE" || name.back() == "SQLERRM" ? std::string_view(name.back()) : std::string_view{};
}
inline bool isOracleSequenceMember(std::string_view name) {
  return name == "NEXTVAL" || name == "CURRVAL";
}
inline bool oracleSchemaQualifiedRelation(const ModelTable &table, const std::vector<std::string> &qualifier) {
  if (qualifier.size() != 2 || table.name.empty() || table.query || table.pseudo) return false;
  const auto &relation = table.alias.empty() ? table.name.back() : table.alias;
  if (qualifier.back() != relation) return false;
  if (table.name.size() >= 2) return qualifier.front() == table.name[table.name.size() - 2];
  return table.definition && !table.definition->schema.empty() && qualifier.front() == table.definition->schema;
}
std::vector<std::string> sqlServerFullTextCatalogName(std::vector<std::string>,
                                                     const NameResolutionContext &);
std::optional<Diagnostic> validateVirtualTableArgument(std::string_view, std::function<bool()> shouldStop);
std::optional<Diagnostic> copyOptionError(const ModelCopy &, SourceRange = {});
void collectDdlExpressions(const DdlSyntax &, std::vector<ExprId> &);
std::optional<Diagnostic> applyTableAlterations(
    TableDefinition &, const ModelDdl &, DialectProfile,
    const std::function<bool(std::string_view, std::string_view)> &columnNameEquals);
ModelDdl lowerDdl(const Compilation &, StatementKind, const DdlSyntax &,
                  const std::unordered_map<ExprId, ExprId> &);
void validateTablePartition(Compilation &, const ModelStatement &,
                            const BasicTablePartition<NamePart> &, const TableDefinition * = nullptr);
void validatePartitionAlterBounds(Compilation &, const ModelStatement &);
void validateSqlServerStatisticsOptions(Compilation &, const std::vector<SqlServerStatisticsOption> &, bool create, bool filtered = false);
void validatePostgresStatistics(Compilation &, const ModelStatement &);
void validateClickHouseFill(Compilation &, const ModelStatement &);
void lowerAndAnalyze(Compilation &, const CatalogSnapshot *, const NameResolutionContext &);
std::vector<std::size_t> relationLeaves(const ModelStatement &, RelationId,
                                       const std::function<void()> &checkCancellation);
void validateModelSemantics(Compilation &, const std::vector<QueryId> &bindingOrder);
void validateShardLayouts(Compilation &);
void validateSingleStoreLayouts(Compilation &);
TableDefinition drillCommandOutput(DrillCommandKind);
inline bool usesPartialCtasNames(SqlExtension extension) {
  return isGreenplumFamily(extension) || isFireboltFamily(extension);
}
void validateFireboltTable(Compilation &, const ModelStatement &, const TableDefinition *, const CatalogSnapshot *);
void validateSynapseLayout(Compilation &, const ModelStatement &, const TableDefinition *);
void setFabricWarehouseNamePolicy(NameResolutionContext &, const LanguageOptions &, const CatalogSnapshot *);
void validateFabricWarehouseTable(Compilation &, const ModelStatement &, const TableDefinition *);
bool fabricWarehousePersistable(const SqlType &);
std::optional<Diagnostic> alterFabricWarehouseTable(TableDefinition &, const ModelStatement &, const CatalogSnapshot &);
void validateGreenplumTable(Compilation &, const ModelStatement &);
TypeResolution resolveSapIqType(const BasicTypeSpec<std::vector<std::string>> &, TypeUse);
void validateSapIqIndex(Compilation &, const ModelStatement &);
void validateAuroraDsqlStorage(Compilation &);
void validateCouchbaseSqlPagination(Compilation &);
void validateCouchbaseInserts(Compilation &);
void validateCouchbaseNamespace(Compilation &, const ModelStatement &);
void validateCouchbaseIndex(Compilation &, const ModelStatement &);
std::shared_ptr<const VitessRoutingTarget> lowerVitessTarget(Compilation &, const VitessRoutingTarget &);
void validateVitessBinds(Compilation &);
void validateVitessSequence(Compilation &, const ModelStatement &, bool innerQuery);
std::optional<Diagnostic> declareAuroraDsqlConstraints(TableDefinition &, const ModelDdl &);
std::optional<Diagnostic> applyAuroraDsqlTableChanges(TableDefinition &, const ModelDdl &);
void validateYellowbrickLayout(Compilation &, ModelStatement &, TableDefinition);
void validateYellowbrickPartitions(Compilation &, const ModelStatement &, const TableDefinition &);
void validateDrillCtas(Compilation &, const ModelStatement &, const TableDefinition &);
struct ParsedDrillQuotingChange {
  DrillQuotingChange command;
  std::size_t next = 0;
  std::optional<Diagnostic> error;
};
std::optional<ParsedDrillQuotingChange> parseDrillQuotingChange(
    Compilation &, const std::vector<Token> &, std::size_t begin, std::size_t end);
const char *drillQuoteName(DrillIdentifierQuote);

void validateAthenaCtas(Compilation &, const ModelStatement &, const TableDefinition &);
void validateAthenaTable(Compilation &, const ModelDdl &);
void validateAthenaPartitionChange(Compilation &, const ModelStatement &, const CatalogSnapshot *);
std::shared_ptr<const AthenaCatalogLayout> athenaCatalogLayout(const ModelStatement &);
bool athenaS3Location(std::string_view);
bool athenaManagedIcebergCatalog(std::string_view);
bool athenaIcebergTransformType(std::string_view, const SqlType &);
void validateAthenaUnload(Compilation &, const ModelStatement &, const TableDefinition &);
void validateCrateTable(Compilation &, const ModelStatement &);
SqlType inferCrateDbSubscript(Compilation &, const ModelStatement &, const ModelExpression &,
                             const std::vector<SqlType> &);
void validateHologresDdl(Compilation &, const ModelStatement &, const TableDefinition *);
void validateMonetDbDdl(Compilation &, const ModelStatement &, const TableDefinition *, const CatalogSnapshot *);
void validateYdbTable(Compilation &, const ModelStatement &, const TableDefinition *);
void declareYdbIndexes(TableDefinition &, const ModelDdl &);
std::optional<Diagnostic> applyYdbIndexChanges(TableDefinition &, const ModelDdl &);
void validateYdbNumericLiterals(Compilation &);
void validateQuestDbTimeJoins(Compilation &, const std::vector<QueryId> &);
std::string_view exasolProjectionName(const ModelProjection &, const ModelExpression &);
void bindExasolLocalAliases(Compilation &, ModelStatement &);
void validateCnosDbDdl(Compilation &, const ModelStatement &);
std::optional<Diagnostic> validateCnosDbTableAlteration(const TableDefinition &, const ModelDdl &);
void validateSpannerDdl(Compilation &, ModelStatement &, const TableDefinition *, const CatalogSnapshot *);
void validateSpannerViewQuery(Compilation &, ModelStatement &);
void validateSpannerChangeReads(Compilation &);
SqlType spannerChangeReadArgumentType(Dialect, SpannerReadArgument);
TableDefinition spannerChangeReadShape(const ModelTable &, Dialect);
void validateSpannerGoogleTable(Compilation &, const ModelDdl &, const DdlSyntax &);
std::optional<TableDefinition> findSpannerGoogleRelation(const CatalogSnapshot &,
    const NameResolutionContext &, const std::vector<std::string> &, const std::function<void()> &check);
ModelSpannerStream lowerSpannerChangeStream(Compilation &, const SpannerStreamSyntax &,
                                           const NameResolutionContext &, const CatalogSnapshot *);
void validateRedshiftSuperCall(Compilation &, const ModelStatement &, const ModelExpression &,
                               std::string_view, const std::vector<SqlType> &);
std::optional<Diagnostic> checkSpannerTtl(const TableDefinition &, const BasicSpannerTtl<std::string> &);
std::optional<Diagnostic> checkSpannerTtlColumnChange(
    const TableDefinition &, const BasicAlterAction<std::string, std::vector<std::string>> &, Dialect);
std::optional<Diagnostic> checkSpannerGeneratedColumnChange(
    const TableDefinition &, const BasicAlterAction<std::string, std::vector<std::string>> &);
void updateSpannerGeneratedDependencies(TableDefinition &, const ModelStatement &);
void validateGBase8sLayouts(Compilation &);
void validateIoTDbTree(Compilation &, const Statement &, const ModelStatement &);
void validateXuguPartitions(Compilation &);
void validateGoldenDistribution(Compilation &);
void validateSunDbLayouts(Compilation &);
void validateVastbaseLayouts(Compilation &);
void validateFlinkLayouts(Compilation &);
void validateCqlSemantics(Compilation &);
void validateDruidIngestion(Compilation &, ModelStatement &, const ModelStatement &, const TableDefinition &);
void validateDruidOverwrite(Compilation &, ModelStatement &);
void validatePinotRequest(Compilation &, QueryId root);
void validateCubrid(Compilation &, QueryId root, const ScriptContext &);
bool isAlloyDbVectorDistance(std::string_view);
bool isAlloyDbVector(const SqlType &);
std::optional<std::uint64_t> alloyDbVectorLiteralSize(Compilation &, const std::string &);
void validateAlloyDbIndex(Compilation &, ModelStatement &);
void validateNetezza(Compilation &, const ModelStatement &, const ScriptContext &);
void validateNetezzaTimeTravel(Compilation &);
bool validateSnowflakeSnapshotExpression(Compilation &, ModelStatement &, const SnowflakeTimeTravel &);
void validateSnowflakeSnapshotTypes(Compilation &);
void validateTimesTen(Compilation &, const ModelStatement &);
void validateVoltDb(Compilation &, QueryId root, const ScriptContext &);
void validateKsqlDb(Compilation &, QueryId root, const ScriptContext &);
void validateSqlAnywhere(Compilation &, QueryId root, const ScriptContext &);
std::string decodeSqlAnywhereQuoted(std::string_view raw, bool identifier, bool sapIq = false);
bool sqlAnywhereLimitInKeywordList(std::string_view);
void validatePinotTable(Compilation &, const ModelStatement &);
TypeResolution resolvePinotType(const BasicTypeSpec<std::vector<std::string>> &, TypeUse);
void validateCqlIndex(Compilation &, const ModelStatement &, const TableDefinition *, const CatalogSnapshot *);
void validateOscarIndexNames(Compilation &);
void validateManticore(Compilation &);
void validateTranswarpLayouts(Compilation &);
void validateTypedDialectSemantics(Compilation &);
void validateHsqlDbHistoricalBounds(Compilation &);
void validateVerticaProjectionSemantics(Compilation &);
void validateTeradataSamples(Compilation &);
void validateSqliteJsonWalks(Compilation &);
void validateSnowflakeSemiStructuredCall(Compilation &, const ModelStatement &, const ModelExpression &,
                                        std::string_view, const std::vector<SqlType> &);
std::optional<SqliteJsonWalkKind> sqliteJsonWalkKind(std::string_view);
std::string_view sqliteJsonWalkName(SqliteJsonWalkKind);
bool sqliteJsonWalkAvailable(const LanguageOptions &, SqliteJsonWalkKind);
std::optional<SqliteJsonWalkKind> sqliteJsonWalkRelation(const std::vector<std::string> &);
TableDefinition sqliteJsonWalkOutput(std::string name);
std::optional<std::string> validateOracleSessionSetting(const OracleSessionSetting &);
std::string_view postgresGenerationSystemColumn(const ModelDdl &, const ModelExpression &);
void validatePostgresGeneratedColumns(Compilation &);
void validateGeneratedColumnWrites(Compilation &, const ModelStatement &, std::optional<std::size_t> sourceWidth);
std::optional<std::string> validateOracleCompilerSetting(const OracleSessionSetting &);
void validateOracleFlashback(Compilation &);
void validateTiDbSnapshots(Compilation &);
void validateCockroachHistoricalReads(Compilation &);
std::optional<std::string> fixedCockroachTimestamp(const ModelExpression &);
std::optional<Diagnostic> validateCockroachTimestampSyntax(Compilation &, const ModelStatement &, ExprId, bool transaction);
void validateTiDbTtlAmount(Compilation &, const ModelStatement &);
bool possibleTiDbTtlColumn(ValueType, const SqlType *);
std::optional<Diagnostic> applyTiDbTtl(TableDefinition &, const BasicTiDbTtl<std::string> &);
void validateTiDbTimestamp(Compilation &, const ModelStatement &, ExprId);
std::optional<Diagnostic> observeTiDbSnapshotContext(TiDbReadContext &, const ModelProgram &, QueryId);
std::optional<bool> duckDbColumnLambdaMatches(const ModelStatement &, ExprId lambda,
                                               std::string_view name, std::size_t index, std::size_t &budget);
void validateDuckDbLambdas(Compilation &);
std::optional<SqlType> oracleVersionColumnType(std::string_view name);
const std::array<std::string_view, 6> &oracleVersionColumnNames();
void validateH2TypedTables(Compilation &);
bool possibleMySqlJsonPath(std::string_view);
inline constexpr std::string_view mySqlJsonValueTypes[] = {
    "BINARY", "CHAR", "DATE", "DATETIME", "DECIMAL", "DOUBLE", "FLOAT", "JSON",
    "NCHAR", "REAL", "SIGNED", "TIME", "UNSIGNED", "YEAR"};
bool mySqlBinaryLiteral(std::string_view);
bool mySqlBinaryLiteralHasValidUtf8(std::string_view, bool allowFourBytes);
inline constexpr std::string_view mySqlLiteralCharsets[] = {
    "armscii8", "ascii", "big5", "binary", "cp1250", "cp1251", "cp1256", "cp1257", "cp850",
    "cp852", "cp866", "cp932", "dec8", "eucjpms", "euckr", "gb18030", "gb2312", "gbk", "geostd8",
    "greek", "hebrew", "hp8", "keybcs2", "koi8r", "koi8u", "latin1", "latin2", "latin5", "latin7",
    "macce", "macroman", "sjis", "swe7", "tis620", "ucs2", "ujis", "utf16", "utf16le", "utf32",
    "utf8", "utf8mb3", "utf8mb4"};
std::string mySqlLiteralCharacterSet(std::string_view introducer);
void validatePostgresJsonSemantics(Compilation &);
bool possibleJsonLiteral(std::string_view, bool allowBom = false);
void inferSqlTypes(Compilation &, const std::vector<QueryId> &);
BasicTypeSpec<std::vector<std::string>> lowerTypeSpec(const Compilation &,const BasicTypeSpec<QualifiedName> &);
void validateGroupingSemantics(Compilation &);
void inferModelTypes(ModelSelect &, DialectProfile);
bool trinoMapConstructor(const ModelExpression &);
SqlType trinoOrdinalityType();
std::vector<ColumnDefinition> trinoUnnestFields(const SqlType &);
std::optional<std::vector<ColumnDefinition>> sparkGeneratorColumns(
    const ModelStatement &, const BasicSparkGenerator<std::vector<std::string>> &,
    const std::vector<SqlType> &, SqlExtension, Compilation *diagnostics = nullptr);
std::optional<SqlType> sparkConstructedType(const ModelStatement &, const ModelExpression &,
                                           const std::vector<SqlType> &, Compilation *diagnostics = nullptr);
std::optional<TypeResolution> resolveDuckDbNumericType(const BasicTypeSpec<std::vector<std::string>> &);
SqlType inferDuckDbDivision(const ModelStatement &, const ModelExpression &, SqlType, SqlType,
                            std::optional<bool> integerDivision);
void validateYugabyteTableLayout(Compilation &, const ModelStatement &);
SqlType postgresCycleMarkType(Compilation &, const ModelExpression &, const ModelExpression &);
SqlType sqlServerSerializedType(const SqlServerOutput &);
bool dmlRowVersionMayBeMissing(const ModelStatement &, DmlRowVersion);
TableDefinition inspectionOutput(const ModelInspection &, const NameResolutionContext &, const LanguageOptions &);
struct ParseFailure {};
struct CompilationAborted {};
void checkStop(Compilation &);
void validateDb2BusinessPeriod(Compilation &, const DdlSyntax &, const ModelDdl &);
void validateDb2BusinessPortion(Compilation &, const ModelStatement &, const Db2BusinessPortion &,
                               const std::vector<Assignment> &);
void validateDb2BusinessPortionTypes(Compilation &);
void validateDerbyPersistentTables(Compilation &, std::size_t first);
void validateDerbyTrigger(Compilation &, const ModelStatement &, std::size_t first);
std::optional<std::size_t> postgresParameterOrdinal(std::string_view);

enum class NameCompletionKind {
  None, Relation, RowSource, RowFunction, TableQuery, Table, View, MaterializedView, Procedure,
  Schema, Sequence, Database,
  TableColumn, TriggerFunction, FunctionObject, ProcedureObject, RoutineObject, QualifiedRelationColumn,
  SpannerStreamRelation, SpannerChangeStream,
  LockRelation, Package, IndexRelation, MySqlHandlerName, MySqlHandlerIndex,
  SqlServerAlterIndexName, SqlServerAlterIndexRelation, SqlServerStatisticsName, SqlServerDropStatisticsName,
  MySqlAlterIndexName, MySqlIndexColumn, PostgresTableIndexName, PostgresTableTriggerName,
  OracleSynonym, OracleSynonymTarget, MySqlAccount, OracleIndexName, OracleDatabaseLink, PostgresForeignWrapper, PostgresForeignServer,
  PostgresEventTrigger, PostgresEventTriggerFunction, OceanBaseTableGroup, TypeObject, VerticaProjection
};
struct CallArgumentSite {
  std::vector<std::string> routine;
  std::size_t index;
  std::unordered_set<std::string> precedingNames;
  bool procedure, associationPresent;
  std::optional<std::vector<SqlServerDynamicParameter>> sqlServerDynamicFormals = {};
  std::optional<std::string> sqlServerValueParameter = {};
};
struct PostgresTriggerWhenSite {
  std::vector<std::string> table;
  bool oldRow = false, newRow = false;
};
struct RoutineIdentityCompletionSite {
  std::vector<std::string> name;
  ObjectKind object;
  std::size_t index;
  bool outputOnly;
};
enum class SqlServerFullTextCompletion {
  None, Target, Column, PropertyColumn, Search, LanguageKeyword, LanguageValue, RankLimit, RankOrLanguage
};
inline bool possibleSqlServerFullTextColumn(ValueType type, const SqlType *descriptor = nullptr) {
  if (descriptor && descriptor->family != TypeFamily::Unknown) {
    switch (descriptor->family) {
    case TypeFamily::Character: case TypeFamily::VarCharacter: case TypeFamily::String:
    case TypeFamily::Binary: case TypeFamily::VarBinary: case TypeFamily::Bytes:
      return true;
    default:
      return false;
    }
  }
  return type == ValueType::String || type == ValueType::Binary || type == ValueType::Unknown;
}
enum class DuckDbColumnCompletion { None, Argument, NameList };
enum class TiDbExplainCompletion { None, Body, Format, Connection };
enum class TiDbAdvisorCompletion { None, Keywords, QueryText, Option, Integer, Timeout };
enum class TiDbSnapshotCompletion { None, OptionalClause, RequiredKeyword, Value };
enum class OracleFlashbackCompletion { None, OptionalClause, Clause, Scn, Time, LowerScn, LowerTime, UpperScn, UpperTime };
enum class MySqlMemberCompletion { None, Lead, Tail, Document };
enum class MySqlJsonValueCompletion { None, Path, Clauses, Type, Charset, DefaultValue, Events };
enum class MySqlFullTextCompletion { None, Column, Against, Term, Modifier };
bool possibleMySqlFullTextColumn(ValueType, const SqlType *);
enum class PostgresJsonPredicateCompletion { None, Operator, Kind, Uniqueness, UniqueKeyword, KeysKeyword };
enum class PostgresJsonCompletion { None, AfterDocument, Path, Clauses, PassingName, ResultType, Format, Wrapper, Quotes, Fallback, ResponseEvent, TablePath, TableColumn, TableColumnType };
struct NameCompletionProbe {
  std::size_t offset;
  NameCompletionKind kind = NameCompletionKind::None;
  std::optional<bool> oraclePublicSynonym = {};
  std::optional<std::string> informixDatabase;
  bool informixRemoteRelation = false;
  std::optional<bool> oraclePublicDatabaseLink = {};
  bool oracleDatabaseLinkDdl = false, postgresForeignData = false, postgresEventTrigger = false;
  bool mySqlAccountManagement = false;
  bool mySqlReplication = false;
  bool mariaDbTriggerUpdateColumn = false;
  std::vector<std::string> columnTable = {};
  std::string columnAlias = {};
  std::optional<std::vector<std::string>> spannerStreamSelectedColumns = {};
  bool expression = false;
  std::vector<std::string> expressionKeywords = {};
  bool trimDirection = false, trimFrom = false, trimOperand = false;
  bool columnVisibility = false;
  std::vector<std::string> duckDbMacroParameters = {};
  bool duckDbDropTableMacro = false;
  bool mysqlIndexExpression = false;
  bool mySqlSelectIntoTarget = false;
  std::vector<std::string> mysqlInlineIndexColumns = {};
  std::optional<std::vector<std::string>> sqlServerLocalIndexColumns = {};
  std::optional<std::vector<std::string>> partitionKeyColumns = {};
  bool tiDbPartialIndexColumn = false;
  std::optional<std::vector<std::string>> tiDbTtlColumns = {};
  bool sqlServerExecValue = false, sqlServerIndexPartitionExpression = false;
  std::optional<bool> oracleOutputDestination = {}; // Whether the destination needs a collection.
  bool oracleReturningColumn = false;
  bool sqlServerExecResultType = false;
  bool sqlServerSchemaBoundView = false;
  std::optional<SqlServerMethodOwner> sqlServerStaticMethod = {};
  std::optional<SourceRange> sqlServerMethodReceiver = {};
  bool sqlServerXmlRowMethod = false, sqlServerXmlWriteMethod = false;
  SqlServerFullTextCompletion sqlServerFullText = SqlServerFullTextCompletion::None;
  std::vector<std::string> sqlServerFullTextTable;
  std::vector<std::string> sqlServerFullTextFirstColumn = {};
  MySqlFullTextCompletion mySqlFullText = MySqlFullTextCompletion::None;
  std::vector<std::string> mySqlFullTextFirstColumn;
  bool sqlServerDynamicLiteral = false;
  std::optional<std::string> sqlServerDynamicDatabase = {};
  std::vector<SqlServerDynamicParameter> sqlServerDynamicParameters = {};
  std::vector<std::string> sqlServerExecKeywords = {};
  std::vector<std::string> keywords = {};
  bool keywordPunctuation = false;
  bool windowModifiers = false;
  bool preparedName = false, typeName = false, cursorName = false;
  bool collationName = false, collationSuffix = false;
  bool oraclePagination = false, oraclePaginationValue = false;
  bool mysqlHandlerAliasOnly = false, mysqlHandlerExpression = false;
  std::string mysqlHandlerAlias = {};
  bool sqlServerGlobalCursor = false, sqlServerCursorUpdateColumns = false;
  bool sqlServerCursorDestination = false, sqlServerTableVariable = false;
  bool sqlServerWriteVariable = false;
  bool sqlServerOutputIntoColumn = false, sqlServerOutputIntoLocal = false;
  bool clickHouseInterpolationTarget = false;
  OracleFlashbackCompletion oracleFlashback = OracleFlashbackCompletion::None;
  TiDbExplainCompletion tiDbExplain = TiDbExplainCompletion::None;
  TiDbAdvisorCompletion tiDbAdvisor = TiDbAdvisorCompletion::None;
  TiDbSnapshotCompletion tiDbSnapshot = TiDbSnapshotCompletion::None;
  std::vector<std::string> tiDbSnapshotKeywords = {};
  bool h2TypedTableName = false, h2TypedTableValue = false;
  bool oracleSessionKeywords = false;
  bool oracleSessionSchema = false;
  bool db2SchemaValue = false, db2PathValue = false;
  bool postgresSearchPathSchema = false;
  bool postgresRoleName = false, postgresRoleDatabase = false, postgresRoleParameter = false;
  bool postgresSystemParameter = false;
  std::optional<PgReindexTarget> postgresReindexTarget = {};
  std::optional<CatalogObjectKind> postgresReplicationObject = {};
  std::vector<std::string> postgresTypeAttributeTarget = {};
  std::optional<std::string> postgresSubscribedPublications = {};
  bool postgresPublicationFilter = false;
  bool postgresPeriodAvailable = false, postgresPeriodColumn = false;
  bool oracleDomainIndexType = false;
  std::optional<CatalogObjectKind> privilegeCatalogObject = {};
  bool mySqlExplainDatabase = false;
  bool oracleTransactionOptions = false;
  bool cockroachTransactionOptions = false;
  bool oracleTransactionName = false;
  bool sqliteJsonRoot = false;
  bool mySqlJsonArrowPath = false;
  bool sqlServerJsonKeywords = false;
  MySqlMemberCompletion mySqlMember = MySqlMemberCompletion::None;
  MySqlJsonValueCompletion mySqlJsonValue = MySqlJsonValueCompletion::None;
  bool jsonValueMayReturn = false, jsonValueMayEmpty = false, jsonValueMayError = false;
  PostgresJsonCompletion postgresJson = PostgresJsonCompletion::None;
  PostgresJsonPredicateCompletion postgresJsonPredicate = PostgresJsonPredicateCompletion::None;
  DuckDbColumnCompletion duckDbColumns = DuckDbColumnCompletion::None;
  std::vector<std::string> duckDbSelectedColumns = {};
  std::vector<std::string> duckDbLambdaLocals = {};
  std::vector<std::string> oracleIteratorLocals;
  std::shared_ptr<const TableDefinition> oracleIteratorRecord = {};
  SourceRange oracleIteratorQuerySource;
  std::vector<std::string> oracleIteratorRecordPath = {};
  std::shared_ptr<const std::vector<OracleIteratorCursorBinding>> oracleIteratorCursors = {};
  std::vector<std::string> oracleIteratorCursorParameters = {};
  bool oracleIteratorCursorAssociationPresent = false;
  bool oracleIteratorAllowsWeakCursor = false, oracleIteratorAllowsNamedCursor = false;
  bool duckDbColumnLambdaBody = false;
  std::optional<DuckDbLambdaFunction> duckDbLambdaArgument;
  std::optional<TiDbRecoveryAction> tiDbHistoricalName = {};
  bool tiDbRecoveryDestination = false;
  std::optional<std::string> oracleCursorForAttribute = {};
  std::vector<std::string> oracleBulkAttributeMembers = {};
  std::vector<std::string> ctes = {};
  std::optional<CallArgumentSite> callArgument = {};
  std::optional<RoutineIdentityCompletionSite> routineIdentity = {};
  bool spannerChangeReadFunction = false;
  std::optional<PostgresTriggerWhenSite> postgresTriggerWhen = {};
  struct DerbyTriggerSite {
    std::vector<std::string> target, rows, tables;
  };
  std::optional<DerbyTriggerSite> derbyTrigger;
  bool exasolPreferenceExpression = false;
};
std::unique_ptr<Compilation> compileWithNameCompletion(
    Dialect, std::string, LanguageOptions, const CatalogSnapshot *,
    NameResolutionContext, NameCompletionProbe &);
NameCompletionKind ddlNameCompletionKind(ObjectKind);
bool sqlServerImplicitStatementStart(const Token &);
std::shared_ptr<const TableDefinition> sqlServerLocalTable(const NameResolutionContext &, std::string_view);
const NameResolutionContext::LocalTable *sqlServerLocalTableBinding(const NameResolutionContext &, std::string_view);
bool sqlServerSameTableType(const CatalogSnapshot *, const TableDefinition &, const TableDefinition &);
TableDefinition sqlServerTableShape(const ModelStatement &);
void validateSqlServerLocalIndexes(Compilation &, const ModelStatement &);
std::optional<Diagnostic> sqlServerMemoryTypeVersionError(const ModelDdl &, const LanguageOptions &);
std::optional<Diagnostic> declareSqlServerLocalTable(NameResolutionContext &, NameResolutionContext::LocalTable);
std::optional<Diagnostic> declareSqlServerLocalTable(NameResolutionContext &, const ModelStatement &);

class Parser {
public:
  explicit Parser(Compilation &context);
  virtual ~Parser() = default;
  void parse();
  void setNameCompletionProbe(NameCompletionProbe *probe) { nameCompletionProbe_ = probe; }
  const std::vector<Diagnostic> &analysisDiagnostics() const { return analysisDiagnostics_; }
  BasicTypeSpec<QualifiedName> parseTypeAt(std::size_t byteOffset);
  std::pair<TriggerSyntax, std::size_t> parseMySqlTriggerHeaderAt(std::size_t byteOffset);
  std::vector<SqlServerDynamicParameter> sqlServerDynamicParameterDeclarations();
  // Procedural dollar-quoted bodies supply a separately lexed stream whose
  // ranges still refer to this compilation source. Only used for type parsing.
  void setTypeTokenStream(const std::vector<Token> &);

protected:
  Compilation &context_;
  std::vector<Token> tokens_;
  std::size_t cursor_ = 0, depth_ = 0, syntaxNodes_ = 0;
  std::vector<std::size_t> mysqlClosingParens_;
  bool mergeOutput_ = false;
  bool postgresReturning_ = false;
  bool oracleReturning_ = false;
  bool postgresTriggerPredicate_ = false;
  bool gbaseFragmentPredicate_ = false;
  bool oraclePaginationExpression_ = false;
  const DdlSyntax *mysqlExpressionIndex_ = nullptr;
  const DdlSyntax *tiDbPartialIndex_ = nullptr;
  OracleFlashbackCompletion oracleFlashbackExpression_ = OracleFlashbackCompletion::None;
  std::vector<Diagnostic> analysisDiagnostics_;
  std::size_t projectionExpressionDepth_ = 0;
  std::size_t postgresSubstringInputDepth_ = 0;
  const Token &current() const;
  void seek(std::size_t byteOffset);
  TriggerSyntax mySqlTriggerHeader(bool drop);
  std::optional<Statement> spannerChangeStreamStatement();
  bool spannerChangeReadAhead() const;
  TableSource spannerChangeReadSource();
  const Token &previous() const;
  bool at(std::string_view spelling, std::size_t ahead = 0) const;
  std::size_t keywordPhraseLength(std::string_view words) const;
  std::optional<std::size_t> privilegeOnOffset(std::string_view recipient, bool allowOnCommit = false) const;
  bool eat(std::string_view spelling);
  Token take();
  void expect(std::string_view spelling);
  [[noreturn]] void fail(std::string message,
                         DiagnosticCode code = DiagnosticCode::ExpectedToken) const;
  virtual bool nameToken() const;
  virtual bool functionNameToken() const { return nameToken(); }
  virtual bool typeNameToken() const { return nameToken(); }
  virtual bool contextualIdentifier(std::string_view) const { return false; }
  virtual bool bareProjectionAliasToken() const { return nameToken(); }
  bool trailingProjectionAlias() const;
  NamePart namePart(bool qualified = false);
  QualifiedName qualifiedName(bool allowStar = false,
                              NameCompletionKind kind = NameCompletionKind::None);
  QualifiedName referencedName(NameCompletionKind kind) { return qualifiedName(false, kind); }
  struct CompletionCteScope {
    std::vector<std::string> &names;
    const std::size_t size;
    const bool shared;
    explicit CompletionCteScope(std::vector<std::string> &names, bool shared = false)
        : names(names), size(names.size()), shared(shared) {}
    ~CompletionCteScope() { if (!shared) names.resize(size); }
  };
  std::vector<std::string> completionCtes_;
  bool completionNameAhead() const;
  bool mysqlAlterDirective(DdlSyntax &);
  void noteReferencedName(NameCompletionKind);
  void noteTableColumn(const QualifiedName &table, const std::optional<NamePart> &alias = {});
  void noteTableColumn(const TableSource &);
  NameCompletionProbe *nameCompletionProbe_ = nullptr;
  ExprId node(Expr expression);
  void syntaxNode();
  void requireScalar(ExprId expression);
  void groupingClause(Statement &);
  std::size_t groupingSetCount_=0,groupingReferenceCount_=0;
  // Some enclosing productions own COLLATE at the outer expression boundary
  // (such as a conflict index key and a column definition with DEFAULT).
  ExprId expression(int minimumPrecedence = 0, bool postgresqlRestricted = false,
                    bool enclosingCollation = false);
  std::optional<std::size_t> qualifyComparison_;
  ExprId starRocksQualify(const SelectStatement &);
  QualifiedName collationName();
  std::vector<ConflictTarget<QualifiedName>::Option> postgresIndexOptions(bool storage);
  int collationPrecedence() const;
  std::optional<ExprId> timeZoneSuffix(ExprId, std::size_t begin, int minimum);
  ExprId mySqlUtcCast(ExprId, std::size_t begin);
  int mysqlExpressionLevel(ExprId) const;
  int postgresqlNonAssociativeLevel(ExprId) const;
  ExprId primary();
  ExprId mySqlLiteral(std::string introducer = {});
  ExprId sqlServerJsonConstructor(QualifiedName, std::size_t begin, SqlServerJsonSyntax);
  ExprId sqlServerFullTextPredicate(QualifiedName, std::size_t begin);
  ExprId sqlServerStringAgg(QualifiedName, std::size_t begin);
  std::optional<ExprId> readDb2Register();
  std::optional<Db2BusinessPortion> db2WritePortion();
  ExprId sqlServerFullTextSearchTerm();
  ExprId sqlServerFullTextLanguageTerm();
  void sqlServerFullTextTableArguments(SqlServerTableFunctionSyntax &);
  ExprId mySqlJsonValue(QualifiedName, std::size_t begin);
  ExprId sqlTrim(std::size_t begin);
  ExprId mySqlFullTextSearch();
  ExprId postgresJsonFunction(QualifiedName, std::size_t begin);
  void notePostgresJson(PostgresJsonCompletion, std::initializer_list<const char *> = {});
  PostgresJsonFormat postgresJsonFormat();
  ExprId postgresJsonPredicate(ExprId, std::size_t, bool);
  PostgresJsonWrapper postgresJsonWrapper();
  PostgresJsonQuotes postgresJsonQuotes();
  bool postgresJsonBehaviorAhead() const;
  PostgresJsonBehavior postgresJsonBehavior();
  TableSource postgresJsonTableSource();
  std::vector<BasicPostgresJsonTableColumn<NamePart, QualifiedName>> postgresJsonTableColumns(std::size_t &);
  ExprId sqlServerConversion(std::string function, std::size_t begin);
  ExprId patternEscapeOperand(int minimum);
  ExprId functionArgument(const QualifiedName &,std::size_t index);
  ExprId callArgument(const QualifiedName &, std::size_t,
                      std::unordered_set<std::string> &named, bool procedure);
  const RoutineDefinition *oracleAssociativeType(const QualifiedName &) const;
  ExprId oracleAssociativeExpression(QualifiedName, std::size_t, const RoutineDefinition &);
  ExprId oracleAssociativeIterator(const RoutineDefinition &, bool indexedChoices);
  void noteOracleIteratorLocals();
  std::uint32_t oracleIteratorReference(const QualifiedName &) const;
  struct OracleIteratorScope {
    const OracleAssociativeIteration::Iterand *binding;
    std::shared_ptr<const TableDefinition> record;
    SourceRange query;
  };
  std::vector<OracleIteratorScope> oracleIteratorScopes_;
  std::uint32_t nextOracleIteratorSymbol_ = 0;
  bool typedLiteralAhead() const;
  ExprId typedLiteral();
  Token googleSqlLiteralChunks(bool typed = false);
  ExprId googleSqlArrayConstructor();
  ExprId googleSqlUnnestArgument();
  ExprId warehouseStructConstructor();
  bool intervalAhead() const;
  ExprId intervalExpression();
  IntervalSpec trinoIntervalQualifier();
  IntervalUnit mySqlIntervalUnit();
  ExprId extractExpression();
  void intervalTypeTail(BasicTypeSpec<QualifiedName> &);
  bool oracleWindowValueArgument_ = false;
  bool windowProbeHere(std::size_t ahead = 0) const;
  void noteWindowModifiers(std::initializer_list<const char *>);
  bool windowNullTreatmentAhead() const;
  WindowNullTreatmentSyntax readWindowNullTreatment();
  std::pair<std::optional<WindowNullTreatmentSyntax>, std::optional<WindowValuePositionSyntax>>
  windowCallModifiers(ExprId base);
  ExprId window(ExprId);
  ExprId oracleListAgg(QualifiedName, std::size_t begin);
  ExprId mysqlGroupConcat(QualifiedName, std::size_t begin);
  struct PendingWindow {
    WindowSpec spec;
    std::vector<ExprId> keys;
    std::optional<NamePart> parent;
    std::optional<WindowSource> source = {};
  };
  struct WindowReference {
    ExprId expression;
    PendingWindow window;
    bool copy;
  };
  struct WindowScope {
    std::map<std::string, PendingWindow> definitions;
    std::vector<NamePart> names;
    std::vector<WindowReference> references;
  };
  std::vector<std::unique_ptr<WindowScope>> windowScopes_;
  std::size_t expandedWindowOperands_ = 0;
  PendingWindow windowBody();
  bool namedWindowsAllowed() const;
  void requireNamedWindows() const;
  std::string windowName(const NamePart &) const;
  bool deferWindowError(DiagnosticCode,SourceRange,std::string);
  PendingWindow inheritWindow(PendingWindow, const PendingWindow &);
  void windowClause(Statement &);
  void resolveWindows(Statement &);
  ExprId castType(ExprId base, std::size_t begin,
                  bool closeParenthesis = false);
  QueryId nestedQuery();
  ExprId caseExpression(std::size_t begin);
  struct DmlGrammar {
    bool mysql = false, updateFrom = false, deleteUsing = false;
    bool conflict = false, returning = false, returningInto = false;
    bool output = false, defaultValues = true, multiValues = true;
    bool leadingWith = true, qualifiedAssignment = false;
    bool naturalUsing = true, defaultExpression = true;
    bool insertTargetAlias = false, openGaussDuplicateKey = false;
    bool cockroachUpsert = false, returningNothing = false;
    bool deleteFromOptional = false, deleteSecondFrom = false;
  };
  virtual DmlGrammar dmlGrammar() const = 0;
  struct DdlGrammar {
    bool mysql = false, oracle = false, postgres = false, sqlserver = false,
         sqlite = false, tidb = false, oceanbase = false, h2 = false;
  };
  virtual DdlGrammar ddlGrammar() const = 0;
  virtual void validateDialectStatement(const Statement &) {}
  virtual void finishDialectStatement(Statement &) {}
  virtual void beforeStatementParsed() {}
  virtual void afterStatementParsed(const Statement &) {}
  virtual Statement inspectionStatement();
  Statement tableLockStatement();
  Statement mysqlSessionLocks();
  Statement mysqlHandler();
  Statement rowPolicyStatement();
  Statement h2Explain();
  bool mysqlExplainAhead() const;
  bool mysqlSetVariablesAhead() const;
  Statement mysqlSetVariables();
  Statement mysqlLoadStatement();
  MySqlFileFormat mysqlFileFormat();
  bool mysqlFileOutputAhead() const;
  void mysqlSelectFileOutput(SelectStatement &, MySqlFileOutputPlacement);
  bool mySqlSelectIntoAhead() const;
  MySqlIntoPlacement mySqlSelectDestination(SelectStatement &, MySqlIntoPlacement);
  Statement mysqlSignalStatement();
  Statement mysqlExplain();
  bool oceanBaseExplainAhead() const;
  Statement oceanBaseExplain();
  Statement tiDbExplain();
  bool tiDbExplainAhead() const;
  Statement tiDbIndexAdvisor();
  std::optional<H2RowFunctionKind> h2RowFunctionAhead() const;
  TableSource h2RowFunctionSource(JoinKind, H2RowFunctionKind);
  Statement h2CallTable();
  Statement postgresExplain();
  virtual bool dialectExplainAhead() const { return false; }
  virtual Statement dialectExplain();
  Statement tiDbRecovery();
  Statement postgresPrepared();
  virtual bool dialectPreparedAhead() const { return false; }
  virtual Statement dialectPrepared();
  Statement postgresCursor();
  bool sqlServerCursorAhead() const;
  Statement sqlServerCursor();
  bool sqlServerLocalVariableAhead(std::size_t offset = 0) const;
  bool sqlServerScalarStatementAhead() const;
  bool postgresRoleAhead() const;
  Statement postgresRoleStatement();
  bool oracleSynonymAhead() const;
  bool oracleDatabaseLinkAhead() const;
  bool postgresForeignDataAhead() const;
  bool postgresEventTriggerAhead() const;
  bool oracleStorageAhead() const;
  Statement oracleStorageStatement();
  OracleStorageSize oracleStorageSize(bool allowZero = false);
  OracleFileAutoextend oracleFileAutoextend();
  std::vector<OracleStorageFile> oracleStorageFiles();
  OracleFileReference oracleStorageFileReference();
  void oracleCreateStorage(OracleStorageSyntax &);
  void oracleAlterStorage(OracleStorageSyntax &);
  Statement oracleSynonymStatement();
  Statement oracleDatabaseLinkStatement();
  Statement postgresForeignDataStatement();
  Statement postgresEventTriggerStatement();
  void postgresCreateForeignTable(DdlSyntax &);
  std::vector<PgForeignOption> postgresForeignOptions(bool edit);
  std::string oracleDatabaseLinkName();
  void oracleDatabaseLinkReference(TableSource &);
  OracleDatabaseLinkSyntax::Identity oracleLinkIdentity(bool credential);
  bool mySqlAccountAhead() const;
  Statement mySqlAccountStatement();
  bool mySqlReplicationAhead() const;
  Statement mySqlReplicationStatement();
  std::optional<SqlServerScalarOperator> sqlServerScalarOperatorAhead(std::size_t offset) const;
  SqlServerScalarName sqlServerScalarName();
  std::shared_ptr<const SqlServerScalarAssignment> sqlServerScalarAssignment();
  bool sqlServerXmlModifyAhead() const;
  ExprId sqlServerXmlModifyArgument(std::optional<SourceRange> receiver = {});
  Statement sqlServerScalarStatement();
  bool sqlServerTableDeclarationAhead() const;
  bool sqlServerTableVariableName(TableSource &, NameCompletionKind);
  Statement sqlServerTableDeclaration();
  void sqlServerTableDefinition(DdlSyntax &, bool userDefinedType);
  BasicSqlServerLocalIndex<NamePart> sqlServerLocalIndex(const DdlSyntax &, std::optional<std::size_t> column = {});
  SqlServerHashBuckets sqlServerHashBuckets();
  bool sqlServerLocalTableDefinition_ = false;
  Statement oracleMultiInsert();
  virtual Statement pragmaStatement();
  Statement sqliteMaintenanceStatement();
  virtual Statement vacuumStatement();
  virtual Statement postgresMaintenanceStatement();
  virtual Statement postgresPublicationStatement();
  virtual Statement postgresSubscriptionStatement();
  const QualifiedName *postgresPublicationFilterTable_ = nullptr;
  virtual Statement copyStatement();
  virtual void createVirtualTable(DdlSyntax &);
  TriggerDefiner storedObjectDefiner();
  RoleAccount mySqlRoleAccount(bool allowCurrentUser = false);
  virtual Statement triggerStatement();
  virtual Statement packageStatement();
  Statement compatiblePackageStatement();
  BasicTypeSpec<QualifiedName> typeSpec(bool literalName=false);
  virtual void typePrefix(BasicTypeSpec<QualifiedName> &) {}
  virtual bool specializedTypeArguments(BasicTypeSpec<QualifiedName> &) { return false; }
  bool warehouseAngleTypeArguments(BasicTypeSpec<QualifiedName> &);
  bool wrappedArrayType(BasicTypeSpec<QualifiedName> &);
  virtual bool allowsNumericTypeModifier(const BasicTypeSpec<QualifiedName> &, std::string_view) const { return false; }
  virtual void applyDialectTypeRules(BasicTypeSpec<QualifiedName> &) {}
  void tableOptions(DdlSyntax &);
  bool mysqlEngineOrCommentOption(DdlSyntax &);
  bool mysqlStorageOption(DdlSyntax &);
  BasicSpannerInterleave<QualifiedName> spannerInterleaveClause();
  void createDdl(Statement &, DdlSyntax &);
  virtual void tableStorePrefix(DdlSyntax &) {}
  virtual bool allowsGlobalTemporaryTables() const { return false; }
  virtual bool allowsCreateOrReplace(ObjectKind) const { return false; }
  BasicTableIndex<NamePart> tableIndex(const DdlSyntax &owner,
                                      bool *ifNotExists = nullptr);
  virtual bool customTableElement(DdlSyntax &) { return false; }
  virtual bool customInlineIndexAhead(std::size_t = 0) const { return false; }
  virtual BasicTableIndex<NamePart> customInlineIndex(const DdlSyntax &) { return {}; }
  virtual void customIndexTail(DdlSyntax &) {}
  BasicTablePartition<NamePart> mysqlPartitionSpec(bool temporary);
  BasicConstraint<NamePart, QualifiedName>
  constraintSpec(std::optional<NamePart> column = {});
  bool constraintStart() const;
  virtual bool customConstraintColumns(BasicConstraint<NamePart, QualifiedName> &) { return false; }
  virtual void customConstraintTail(BasicConstraint<NamePart, QualifiedName> &) {}
  virtual bool takeGlobalIndexPrefix(DdlSyntax &) { return false; }
  virtual bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) { return false; }
  virtual void columnTypeOptions(BasicColumnSpec<NamePart, QualifiedName> &) {}
  virtual bool customColumnGeneration(BasicColumnSpec<NamePart, QualifiedName> &) { return false; }
  virtual bool customColumnType(BasicColumnSpec<NamePart, QualifiedName> &) { return false; }
  virtual bool customGeneratedAs(BasicColumnSpec<NamePart, QualifiedName> &, IdentityKind) { return false; }
  virtual bool supportsGeneratedIdentity() const;
  virtual bool customIdentityOptions(BasicColumnSpec<NamePart, QualifiedName> &) { return false; }
  virtual bool customTableOption(DdlSyntax &) { return false; }
  virtual void createTableQueryTail(DdlSyntax &);
  virtual void materializedViewQueryTail(DdlSyntax &);
  virtual std::optional<NativeUpsertMode> nativeUpsertMode() const { return {}; }
  virtual void nativeUpsertTail(Statement &) {}
  void assignments(std::vector<Assignment> &out, bool qualified, const TableSource *target = nullptr,
                   bool allowSqlServerCapture = false);
  BasicColumnSpec<NamePart, QualifiedName>
  columnSpec(bool allowMissingType = false, bool postgresForeign = false);
  std::optional<BasicRoutineIdentity<NamePart, QualifiedName>> routineIdentity(const QualifiedName &, ObjectKind);
  virtual void validateColumnType(const BasicTypeSpec<QualifiedName> &) {}
  Statement statement(bool nested = false);
  virtual std::optional<Statement> dialectStatement() { return std::nullopt; }
  void ifNotExists(DdlSyntax &);
  void ifExists(DdlSyntax &);
  std::uint64_t ddlUnsignedInteger();
  ExprId sequenceIntegerLiteral(bool allowSign);
  bool damengAutoIncrementOption(DdlSyntax &);
  virtual ExprId specializedValue() { return 0; }
  virtual ExprId postfix(ExprId base);
  virtual ExprId dialectPredicate(ExprId, int) { return 0; }
  virtual void dmlTop(Statement &);
  virtual void dialectTableHints() {}
  virtual bool dialectInsertValues(Statement &) { return false; }
  Statement h2MergeInto(bool replace = false);
  const TableSource *h2DuplicateKeyTarget_ = nullptr;
  virtual bool specializedSelect(SelectStatement &) { return false; }
  virtual void selectBeforeQuantifier(SelectStatement &) {}
  virtual void selectPrefix(SelectStatement &statement);
  virtual void selectAfterProjections(SelectStatement &, bool) {}
  void projections(std::vector<Projection> &, bool selectList = false);
  virtual bool customWildcardProjection(Projection &, std::size_t) { return false; }
  virtual bool historicalReadAhead() const { return false; }
  virtual void historicalReadClause(SelectStatement &) {}
  RelationId relation(Statement &, Relation);
  virtual void afterSelectFrom(SelectStatement &) {}
  virtual bool dialectGroupingClause(SelectStatement &) { return false; }
  virtual void beforeSelectHaving(SelectStatement &) {}
  virtual void fromPrimarySuffix(TableSource &) {}
  virtual std::optional<JoinKind> dialectJoinOperator(Relation &) { return std::nullopt; }
  virtual void beforeJoinCondition(Relation &) {}
  virtual bool dialectJoinCondition(Relation &) { return false; }
  void distinctOnClause(SelectStatement &);
  virtual void hierarchyClause(SelectStatement &) {}
  virtual void rowPreferenceClause(Statement &) {}
  virtual void selectAfterBody(SelectStatement &) {}
  virtual void beforeSelectOrder(SelectStatement &) {}
  virtual void pagination(SelectStatement &statement);
  virtual void lockingRead(SelectStatement &) {}
  RowLockStrength postgresRowLockStrength();
  virtual void queryTail(SelectStatement &s) { pagination(s); lockingRead(s); }
  virtual bool tableAliasWithAS() const { return true; }
  virtual bool customAliasBoundary() const { return false; }
  virtual void namedTableReference(TableSource &, bool allowWildcard, NameCompletionKind);
  virtual void tableRevision(TableSource &, bool) {}
  virtual void tableRevisionAfterAlias(TableSource &, bool) {}
  virtual bool dialectRowSourceAhead() const { return false; }
  virtual TableSource dialectRowSource();
  virtual std::optional<TableSource> dialectLateralJoin() { return std::nullopt; }
  virtual void implicitRowSource(TableSource &, const std::unordered_set<std::string> &) {}
  virtual Statement update();
  void columnList(std::vector<NamePart> &);
  void writeValues(Statement &, bool allowEmpty, bool multiple, bool explicitRow = false);
  void returning(Statement &);
  IdentityOverride identityOverrideClause();
  struct SelectWith {
    std::size_t begin;
    bool recursive;
    std::vector<CommonTableExpression> ctes;
  };
  Statement select(bool nested = false, bool embedded = false,
                   bool setOperand = false, bool mysqlParenthesizedResult = false,
                   std::size_t mySqlCteBase = std::string::npos, std::optional<SelectWith> prefix = {},
                   bool setDestinationAllowed = false);
  QueryId storeQuery(Statement);
  bool queryAhead(std::size_t ahead = 0) const;
  bool mysqlParenthesizedScalarQueryAhead();
  std::optional<NamePart> alias(bool table);
  virtual bool fullJoin() const { return true; }
  virtual bool nullOrdering() const { return false; }
  virtual std::string_view requiredFromMessage() const { return {}; }
  virtual std::pair<std::string, int> binaryOperator() const;
  virtual int precedence(std::string_view op) const;
  void limitOffset(SelectStatement &statement, bool comma, bool all);
  void offsetFetch(SelectStatement &statement, bool requireOrder);
  void orderBy(Statement &);
  OrderItem orderItem();
  ExprId arrayConstructor(bool named);
  virtual ExprId limitValue();

private:
  virtual bool callAhead() const { return at("CALL"); }
  virtual Statement callStatement();
  Statement sqlServerExecuteStatement();
  void sqlServerDynamicCallHeader(Statement &);
  std::vector<SqlServerResultDefinition> sqlServerResultDefinitions();
  Statement sqlServerUpdateStatistics();
  Statement sqlServerCreateStatistics();
  Statement sqlServerDropStatistics();
  QualifiedName sqlServerStatisticsName(std::size_t maximum);
  void sqlServerStatisticsOptions(std::vector<SqlServerStatisticsOption> &, bool create);
  void sqlServerStatisticsKeywords(std::initializer_list<std::string_view>);
  Statement postgresStatisticsStatement();
  bool transactionAhead() const;
  virtual bool sessionStatementAhead() const { return false; }
  virtual bool privilegeStatementAhead() const { return false; }
  virtual Statement privilegeStatement();
  virtual Statement sessionStatement();
  virtual void beforeWriteReturning(Statement &) {}
  virtual void writeStatementTail(Statement &) {}
  void oracleTransactionOptions(TransactionSyntax &);
  Statement oracleSessionStatement();
  Statement oracleRoutineAlter();
  Statement transactionStatement();
  virtual bool setTransactionCharacteristicsAhead() const { return false; }
  virtual bool dialectTransactionCharacteristic(TransactionSyntax &) { return false; }
  virtual void noteTransactionOptions(const TransactionSyntax &) {}
  void transactionCharacteristics(TransactionSyntax &, bool start);
  Statement preparedStatement();
  Statement roleStatement();
  TableSource jsonTableSource();
  bool sqliteJsonWalkAhead() const;
  TableSource sqliteJsonWalkSource();
  bool sqlServerTableFunctionAhead() const;
  TableSource sqlServerTableFunctionSource();
  enum class SqlServerHintSite { From, Insert, Update, Delete, Merge };
  bool sqlServerLegacyHintAhead(std::size_t = 0) const;
  void sqlServerTableHints(TableSource &, SqlServerHintSite);
  std::vector<BasicJsonTableColumn<NamePart, QualifiedName>> jsonTableColumns(std::size_t &count);
  std::vector<CommonTableExpression> withClause(bool &recursive, std::size_t mySqlCteBase = std::string::npos);
  void postgresCteTraversal(CommonTableExpression &);
  bool duckDbLambdaAhead() const;
  ExprId duckDbLambda();
  std::uint32_t duckDbLambdaReference(const QualifiedName &) const;
  void noteDuckDbLambdaLocals();
  using DuckDbLambdaScope = std::vector<DuckDbLambdaParameter<NamePart>>;
  std::vector<DuckDbLambdaScope> duckDbLambdaScopes_;
  std::uint32_t nextDuckDbLambdaSymbol_ = 0;
  bool duckDbColumnLambdaBody_ = false;
  std::size_t duckDbLambdaVisibleFrom_ = 0;
  QueryId nestedCteBody();
  bool derivedTableAhead();
  bool tableQueryAhead(std::size_t ahead = 0) const;
  bool valuesQueryAhead(std::size_t ahead = 0) const;
  void valueRows(Statement &);
  int setPrecedence() const;
  Statement setTail(Statement, int, bool mysqlOuterResult, std::size_t mySqlCteBase, bool setDestinationAllowed);
  Statement ddl();
  void duckDbCreateMacro(Statement &, DdlSyntax &);
  void duckDbDropMacro(DdlSyntax &);
  ObjectKind objectKind();
  void postgresCreateType(DdlSyntax &);
  ColumnVisibility columnVisibility();
  void referenceTail(BasicConstraint<NamePart, QualifiedName> &);
  void postgresKeyColumns(std::vector<NamePart> &, std::optional<SourceRange> &temporal, bool foreign);
  void oracleDomainIndex(DdlSyntax &);
  void oracleIndexDdl(DdlSyntax &, OracleIndexOperation);
  std::optional<OracleIndexSyntax::Option> oracleIndexOption(OracleIndexOperation, bool subpartition);
  void oraclePartitionSpec(DdlSyntax &);
  bool oraclePartitionAlter(DdlSyntax &);
  OraclePartitionBound oraclePartitionDatum(bool maximumAllowed);
  std::vector<OraclePartitionBound> oraclePartitionTuple(bool maximumAllowed);
  std::vector<std::vector<OraclePartitionBound>> oraclePartitionListValues(bool grouped, std::size_t keyWidth = 1);
  OraclePartitionKey<NamePart> oraclePartitionKey(const DdlSyntax &, bool subpartition);
  OraclePartitionDescriptor<NamePart> oraclePartitionDescriptor(const OraclePartitionKey<NamePart> &,
                                                                 bool subpartition, bool named);
  OraclePartitionQuantity<NamePart> oraclePartitionQuantity();
  std::vector<NamePart> oraclePartitionTablespaces();
  IndexElement mysqlIndexKey(const DdlSyntax &owner, bool special, bool alter = false);
  ExprId tiDbIndexPredicate(const DdlSyntax &owner);
  void tableIndexMethod(BasicTableIndex<NamePart> &);
  void tiDbIndexOptions(const DdlSyntax &, BasicTableIndex<NamePart> &);
  std::optional<MySqlIndexVisibility> mysqlIndexVisibility(bool required, bool suggest = true);
  std::optional<BasicMySqlSpecialIndex<NamePart>> mysqlSpecialIndex();
  void mysqlSpecialIndexOptions(BasicMySqlSpecialIndex<NamePart> &);
  virtual bool createDialectDdl(Statement &, DdlSyntax &) { return false; }
  virtual bool createDialectNamespace(DdlSyntax &) { return false; }
  virtual void alterDialectPrefix(DdlSyntax &) {}
  virtual bool alterDialectTableAction(const DdlSyntax &, BasicAlterAction<NamePart, QualifiedName> &) { return false; }
  virtual bool alterDialectTableOption(DdlSyntax &) { return false; }
  virtual bool alterDialectDdl(Statement &, DdlSyntax &) { return false; }
  virtual bool alterColumnTypeOption(BasicAlterAction<NamePart, QualifiedName> &) { return false; }
  void alterDdl(Statement &, DdlSyntax &);
  void postgresPartitionSpec(DdlSyntax &);
  virtual Statement refreshMaterializedView();
  Statement postgresExtensionStatement();
  void postgresPartitionLink(DdlSyntax &, bool creating);
  PgPartitionBounds postgresPartitionBounds();
  bool postgresTableControl(const DdlSyntax &, BasicAlterAction<NamePart, QualifiedName> &);
  void mysqlViewHeader(DdlSyntax &, bool altering = false);
  void oracleViewHeader(DdlSyntax &);
  void oracleViewDefinition(Statement &, DdlSyntax &);
  void oracleAlterView(DdlSyntax &);
  void oracleMaterializedOptions(OracleViewSyntax &, bool altering);
  void offerOracleViewKeywords(std::initializer_list<std::string_view>);
  void postgresCreateNamespace(DdlSyntax &);
  void postgresSchemaElements(PgNamespaceSyntax &, const DdlSyntax &);
  void postgresAlterNamespace(DdlSyntax &);
  void postgresAlterType(DdlSyntax &);
  PostgresEnumLabel postgresEnumLabel();
  void postgresDropDatabase(DdlSyntax &);
  void postgresDatabaseOptions(PgNamespaceSyntax &, bool altering);
  BasicPgRoleReference<NamePart> postgresNamespaceOwner();
  PgRoleSetting postgresStoredSetting();
  void viewDefinition(Statement &, DdlSyntax &);
  void spannerViewDefinition(Statement &, DdlSyntax &);
  virtual void materializedViewOptions(DdlSyntax &) {}
  void sqlServerAlterIndex(DdlSyntax &);
  void dropDdl(DdlSyntax &);
  std::optional<ObjectKind> routineDdlObject();
  void truncateDdl(DdlSyntax &);
  void renameDdl(DdlSyntax &);
  virtual void sequenceOptions(DdlSyntax &, bool alter = false);
  void mysqlPartition(DdlSyntax &);
  void mysqlPartitionDefinitions(std::vector<PartitionDefinition<NamePart>> &,
                                 std::optional<PartitionMethod> &, std::optional<std::size_t>,
                                 bool allowSubpartitions, bool columnList);
  bool mysqlPartitionAlter(DdlSyntax &, bool afterComma = false);
  void mysqlPartitionSelection(TableSource &);
  bool tableIndexHintAhead() const;
  void tableIndexHints(TableSource &, bool deleteTarget);
  PartitionValue mysqlPartitionValue(bool allowMaximum);
  bool vendorTableOption(DdlSyntax &);
  void yugabytePrimaryKey(BasicConstraint<NamePart, QualifiedName> &);
  bool yugabyteTabletOption(DdlSyntax &);
  bool yugabyteHashIndexGroup(DdlSyntax &);
  bool distributionOption(DdlSyntax &, bool alter = false);
  bool tiDbTtlOption(DdlSyntax &, bool alter = false);
  void noteTiDbTtlOptions(const DdlSyntax &);
  void tableGroupSharding(DdlSyntax &);
  void requireOracleExistenceGuard(ObjectKind);
  Statement merge();
  bool h2MergeUsingAhead() const;
  bool mysqlInsertRowQueryAhead() const;
  enum class InsertVerb { Insert, Replace, CockroachUpsert, NativeUpsert };
  Statement insert(InsertVerb verb = InsertVerb::Insert);
  Statement deleteStatement();
  ExprId assignmentValue();
  void conflict(Statement &);
  struct OpenGaussConflictScope {
    const TableSource &target;
    std::vector<ExprId> values;
  };
  OpenGaussConflictScope *openGaussConflict_ = nullptr;
  void conflictArm(ConflictClause &);
  void dmlTail(Statement &, bool allowLimit);
  void clickHouseOrderFill(OrderItem &);
  void clickHouseInterpolate(Statement &);
  bool oracleBulkSelectAhead() const;
  void oracleOutputTargets(std::vector<ExprId> &, bool collect);
  void duckDbWildcardModifiers(Projection &, bool nested = false);
  ExprId duckDbColumnSelector();
  void fromClause(Statement &);
  RelationId joinedTable(Statement &, RelationId preceding = 0, std::unordered_set<std::string> *aliases = nullptr);
  bool sqliteJoinOperator(JoinKind &, bool &natural, bool &comma);
  RelationId tableFactor(Statement &, RelationId preceding = 0, std::unordered_set<std::string> *aliases = nullptr);
  void endStatement(bool nested = false);

  TableSource table(JoinKind kind, bool updateTarget=false, bool allowDeleteWildcard=false,
                    SqlServerHintSite hintSite=SqlServerHintSite::From, bool rowSource=false);
  bool pivotAhead() const;
  bool oracleFlashbackAhead() const;
  bool tiDbSnapshotAhead() const;
  void tiDbSnapshotNote(TiDbSnapshotCompletion, std::initializer_list<const char *>);
  void tiDbTableSnapshot(TableSource &, bool beforeAlias);
  TiDbSnapshot tiDbSnapshotClause();
  bool tiDbSnapshotExpression_ = false;
  void oracleFlashbackClause(TableSource &, bool readable);
  void pivotClause(TableSource &);
  bool unpivotAhead() const;
  void unpivotClause(TableSource &);
  void rowMatchClause(TableSource &);
  PostgresRowFunction postgresRowFunctionAhead() const;
  bool postgresTableFunctionAhead() const;
  TableSource postgresTableFunctionSource();
  bool postgresMultiUnnest(ExprId);
  TableSource finishPostgresTableFunction(TableSource, std::shared_ptr<PostgresTableFunctionSyntax>, std::size_t);
  void postgresFunctionColumns(std::vector<PostgresTableFunctionSyntax::Column> &, NamePart);
  TableSource postgresFunctionSource(PostgresRowFunction);
  ClickHouseSampleRatio clickHouseSampleRatio();
};
std::unique_ptr<Parser> createParser(Compilation &compilation);
bool mysqlLoadableFunctionAhead(const std::vector<Token> &,std::size_t at);
std::string asciiUpper(std::string_view value);
} // namespace quesail::sql::compiler
