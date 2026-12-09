#pragma once
#include <map>
#include "compiler.hpp"
#include <array>
#include <variant>

namespace quesail::sql::compiler {
using ProceduralScopeId = std::uint32_t;
using ProceduralSymbolId = std::uint32_t;
using ProceduralCursorId = std::uint32_t;
using OracleRefCursorTypeId = std::uint32_t;
using OracleRecordTypeId = std::uint32_t;
using OracleCollectionTypeId = std::uint32_t;
enum class SymbolKind { Parameter, Variable, Implicit, LoopIndex, ExceptionStatus, OutputParameter, LoopRecord, CursorParameter };
enum class ProceduralKind {
  Block,
  Declare,
  Assign,
  If,
  While,
  Return,
  Sql,
  Null,
  SetNoCountOn,
  SetNoCountOff,
  Case,
  CaseWhen,
  CaseOperand,
  Repeat,
  Loop,
  Exit,
  Continue,
  NumericFor,
  RangeBound,
  ExceptionHandler,
  Rethrow,
  GetDiagnostics,
  TsqlTryCatch,
  TsqlThrow,
  MySqlCondition,
  MySqlHandler,
  MySqlSessionAssignment,
  CursorDeclare,
  CursorOpen,
  CursorFetch,
  CursorClose,
  MySqlSignal,
  MySqlResignal,
  MySqlSignalValue,
  MySqlGetDiagnostics,
  ReturnNext,
  ReturnQuery,
  DynamicSqlArgument,
  ExecuteDynamic,
  QueryFor,
  QueryForSource,
  CursorExpression,
  EventScheduleExpression,
  CursorMove,
  SqlServerTableDeclaration,
  ArrayFor,
  ArrayForSource,
  PostgresRaise,
  PostgresAssert,
  PostgresDiagnosticValue,
  OracleRefCursorDeclaration,
  OracleRecordDeclaration,
  OracleRecordFieldDefault,
  OracleLocalSubprogram,
  OracleParameterDefault,
  MySqlSetAssignments, // One SET statement with ordered local or user assignments.
  FirebirdSuspend,
  FirebirdExit,
  FirebirdParameterDefault,
  FirebirdRaise,
  FirebirdAutonomousTransaction,
  DamengTriggerCondition,
  RangeStep,
  RangePredicate,
  IterationValue,
  IterationCollection,
  OracleCollectionDeclaration,
  OracleCollectionIndex,
  OracleForall,
  OracleForallSource,
  OracleAssignmentTarget
};
struct ProceduralScope {
  ProceduralScopeId id = 0, parent = 0;
  SourceRange origin;
  std::vector<ProceduralSymbolId> symbols;
  std::string label;
  std::vector<ProceduralCursorId> cursors;
  std::vector<OracleRefCursorTypeId> oracleRefCursorTypes;
  std::vector<OracleRecordTypeId> oracleRecordTypes;
  std::vector<OracleCollectionTypeId> oracleCollectionTypes;
  std::vector<std::uint32_t> oracleSubprograms;
  bool edbAutonomous = false;
};
struct ProceduralCursorParameter {
  ProceduralSymbolId symbol = 0;
  std::uint32_t initializer = 0;
};
struct ProceduralCursorArgument {
  std::string name;
  std::uint32_t expression = 0;
};
struct ProceduralCursor {
  ProceduralCursorId id = 0;
  ProceduralScopeId scope = 0;
  std::string name;
  SourceRange origin;
  std::vector<ProceduralCursorParameter> parameters;
  ProceduralSymbolId postgresVariable = 0;
  PgCursorScroll scroll = PgCursorScroll::Default;
  ProceduralSymbolId firebirdRecord = 0;
  bool firebirdImplicit = false;
};
struct OracleRefCursorType {
  ProceduralScopeId scope = 0;
  std::string name;
  SourceRange origin;
  std::optional<BasicTypeSpec<std::vector<std::string>>> result;
  ProceduralSymbolId resultSymbol = 0;
  ProceduralCursorId resultCursor = 0;
  OracleRecordTypeId resultRecord = 0;
  OracleRefCursorTypeId shape = 0;
};
struct OracleRecordField {
  std::string name;
  SourceRange origin;
  BasicTypeSpec<std::vector<std::string>> type;
  ProceduralSymbolId typeSource = 0;
  std::vector<std::string> typeSourceFields;
  ProceduralCursorId typeCursor = 0;
  OracleRecordTypeId recordType = 0;
  OracleCollectionTypeId collectionType = 0;
  bool notNull = false;
  std::uint32_t initializer = 0;
  bool catalogDefault = false;
};
struct OracleRecordType {
  ProceduralScopeId scope = 0;
  std::string name;
  SourceRange origin;
  std::vector<OracleRecordField> fields;
};
struct OracleCollectionType {
  ProceduralScopeId scope = 0;
  std::string name;
  SourceRange origin;
  BasicTypeSpec<std::vector<std::string>> element;
  std::optional<BasicTypeSpec<std::vector<std::string>>> index;
  ProceduralSymbolId elementSource = 0, indexSource = 0;
  std::vector<std::string> elementSourceFields, indexSourceFields;
  ProceduralCursorId elementCursor = 0;
  OracleRecordTypeId elementRecord = 0;
  OracleCollectionTypeId elementCollection = 0;
  std::optional<std::uint32_t> varrayLimit;
  bool elementNotNull = false;
};
struct ProceduralWriteTarget {
  ProceduralSymbolId symbol = 0;
  std::optional<std::string> field;
  SourceRange origin, fieldOrigin;
  std::vector<std::string> fieldPath = {};
};
struct ProceduralCursorMovement {
  PgCursorDirection direction = PgCursorDirection::Next;
  std::uint32_t count = 0;
  bool all = false;
};
struct OracleBulkFetch {
  std::vector<std::uint32_t> targets; // Expression node IDs in destination order.
  std::uint32_t limit = 0;
  SourceRange origin;
};
struct CursorUse {
  ProceduralCursorId cursor = 0;
  SourceRange origin;
  std::vector<ProceduralSymbolId> targets;
  std::vector<ProceduralCursorArgument> arguments;
  std::vector<ProceduralWriteTarget> destinations;
  ProceduralSymbolId variable = 0;
  PgCursorScroll openScroll = PgCursorScroll::Default;
  std::optional<ProceduralCursorMovement> movement = {};
  std::optional<OracleBulkFetch> oracleBulkFetch = {};
  std::string oracleQualifier = {};
};
struct MariaDbRowField {
  std::string name;
  BasicTypeSpec<std::vector<std::string>> type;
  std::string characterSet, collation;
};
struct MariaDbRowType {
  std::vector<MariaDbRowField> fields;
  SourceRange origin;
};
struct ProceduralSymbol {
  ProceduralSymbolId id = 0;
  ProceduralScopeId scope = 0;
  SymbolKind kind = SymbolKind::Variable;
  ParameterMode mode = ParameterMode::In;
  std::string name;
  BasicTypeSpec<std::vector<std::string>> type;
  SourceRange origin, initializer;
  bool record = false;
  ProceduralSymbolId typeSource = 0;
  bool constant = false;
  bool edbPackagePublic = false;
  ProceduralCursorId typeCursor = 0;
  OracleRefCursorTypeId oracleRefCursorType = 0;
  OracleRefCursorTypeId oracleCursorRowType = 0;
  bool inheritedOracleCursor = false;
  bool nocopy = false;
  OracleRecordTypeId oracleRecordType = 0;
  OracleCollectionTypeId oracleCollectionType = 0;
  std::vector<std::string> typeSourceFields;
  std::shared_ptr<const MariaDbRowType> mariaDbRowType;
  bool oracleNotNull = false;
  bool firebirdNotNull = false;
  std::optional<std::string> firebirdCollation;
  std::optional<bool> oracleIterandMutable;
  bool oracleCursorIterand = false;
  bool sqlServerReadOnly = false, sqlServerTableVariable = false;
  std::shared_ptr<const TableDefinition> sqlServerDeclaredTableType = {};
  bool postgresVariadic = false;
};
enum class ExceptionConditionKind {
  Named, SqlState, Others, MySqlErrorCode, SqlWarning, NotFound, SqlException,
  FirebirdSqlCode, FirebirdGdsCode
};
enum class MySqlHandlerMode { Continue, Exit };
struct MySqlDiagnosticTarget {
  std::variant<ProceduralSymbolId,std::string> destination;
  MySqlDiagnosticField field;
  SourceRange origin;
};
struct MySqlDiagnosticsRead {
  bool stacked = false;
  std::vector<MySqlDiagnosticTarget> targets;
};
struct ExceptionCondition {
  ExceptionConditionKind kind = ExceptionConditionKind::Named;
  std::vector<std::string> name;
  std::string sqlState;
  SourceRange origin;
  std::uint32_t errorCode = 0;
  std::int32_t firebirdSqlCode = 0;
};
enum class PgDiagnosticArea { Current, Stacked };
enum class PgDiagnosticField {
  RowCount, Context, ReturnedSqlstate, MessageText, ExceptionDetail, ExceptionHint,
  ExceptionContext, ColumnName, ConstraintName, DatatypeName, TableName, SchemaName
};
struct PgDiagnosticTarget {
  ProceduralSymbolId symbol = 0;
  PgDiagnosticField field = PgDiagnosticField::RowCount;
  SourceRange origin;
};
struct PgDiagnosticsRead {
  PgDiagnosticArea area = PgDiagnosticArea::Current;
  std::vector<PgDiagnosticTarget> targets;
};
enum class PgRaiseLevel { Debug, Log, Info, Notice, Warning, Exception };
enum class PgRaiseOption { Message, Detail, Hint, Errcode, Column, Constraint, Datatype, Table, Schema };
struct PgRaise {
  std::optional<PgRaiseLevel> level;
  std::optional<std::string> format;
  std::optional<ExceptionCondition> condition;
  std::vector<std::uint32_t> arguments;
  std::vector<std::pair<PgRaiseOption, std::uint32_t>> options;
};
struct TsqlThrowArgument {
  std::variant<ProceduralSymbolId, std::int64_t, std::string> value;
  bool unicode = false;
  SourceRange origin;
};
enum class OracleProcedureInvocation { Bare, Parenthesized };
enum class OracleDynamicDestination { None, Select, SelectBulk, Returning, ReturningBulk };
struct OracleDynamicBind {
  ParameterMode mode = ParameterMode::In;
  std::variant<std::uint32_t, ProceduralWriteTarget> value;
  SourceRange origin;
  bool directSubscriptSyntax = false;
  ProceduralSymbolId bulkIndex = 0; // Set by lowering for a FORALL array input.
};
struct OracleDynamicSql {
  OracleDynamicDestination destination = OracleDynamicDestination::None;
  std::vector<ProceduralWriteTarget> targets;
  std::vector<OracleDynamicBind> binds;
};
struct ProceduralQueryFor {
  std::uint32_t source = 0;
  std::vector<ProceduralWriteTarget> targets;
};
struct PostgresArrayFor {
  std::optional<std::uint32_t> slice;
  SourceRange sliceOrigin;
  std::vector<ProceduralWriteTarget> targets;
};
struct PostgresDynamicInto {
  std::vector<ProceduralWriteTarget> targets;
  SourceRange origin;
  bool strict = false;
};
struct FirebirdReturningInto {
  std::vector<ProceduralWriteTarget> targets;
  SourceRange origin;
  bool procedure = false;
};
struct FirebirdForSelect {
  std::vector<ProceduralWriteTarget> targets;
  ProceduralCursorId cursor = 0;
};
enum class FirebirdDynamicTransaction { Default, Common, Autonomous };
struct FirebirdDynamicBinding {
  std::optional<std::string> name;
  std::uint32_t value = 0;
  bool excess = false;
};
struct FirebirdDynamicSql {
  std::vector<FirebirdDynamicBinding> bindings;
  std::vector<ProceduralWriteTarget> targets;
  FirebirdDynamicTransaction transaction = FirebirdDynamicTransaction::Default;
  bool callerPrivileges = false;
  std::uint32_t dataSource = 0, user = 0, password = 0, role = 0;
};

enum class ForIterationKind { Range, Expression, RepeatExpression, Values, Indices, Pairs, Cursor };
inline std::string_view forCollectionClause(ForIterationKind kind) {
  switch (kind) {
  case ForIterationKind::Values: return "VALUES OF";
  case ForIterationKind::Indices: return "INDICES OF";
  case ForIterationKind::Pairs: return "PAIRS OF";
  default: return {};
  }
}
struct ForIterationControl {
  ForIterationKind kind = ForIterationKind::Range;
  std::uint32_t first = 0, upper = 0, step = 0;
  std::uint32_t stoppingPredicate = 0, skippingPredicate = 0;
  bool reverse = false;
};
enum class OracleCursorIterationKind { Query, ExplicitCursor, RefCursor, DynamicQuery };
struct OracleCursorIterationSource {
  bool firstControl = false;
  bool explicitIterandType = false;
  OracleCursorIterationKind kind = OracleCursorIterationKind::Query;
  bool parenthesized = false;
};
struct SecondaryIterand {
  ProceduralSymbolId symbol = 0;
  bool explicitType = false;
};

enum class OracleForallKind { Range, Indices, Values };
struct OracleForall {
  OracleForallKind kind = OracleForallKind::Range;
  std::uint32_t collection = 0, lower = 0, upper = 0;
  bool saveExceptions = false;
};

// Syntax nodes retain source spans; lowering creates owning expression/query
// IR.
struct ProceduralAstNode {
  ProceduralKind kind = ProceduralKind::Null;
  ProceduralScopeId scope = 0;
  ProceduralSymbolId target = 0;
  SourceRange origin, expression;
  std::optional<SourceRange> edbAutonomousPragma;
  std::vector<std::uint32_t> children, otherwise;
  // A CASE node owns ordered WHEN branches. A simple branch owns scalar
  // operands; a searched branch has one condition in expression.
  std::vector<std::uint32_t> caseOperands;
  bool hasElse = false;
  std::uint32_t loop = 0; // Loop identity or resolved EXIT target.
  std::string loopLabel;  // Source label when explicitly declared or referenced.
  ProceduralScopeId blockTarget = 0; // Target of a MySQL LEAVE from BEGIN ... END.
  std::optional<SelectIntoAssignment> selectInto;
  bool oracleBulkSelect = false;
  std::vector<ForIterationControl> iterationControls;
  std::optional<SecondaryIterand> secondaryIterand;
  std::optional<OracleForall> oracleForall;
  std::optional<SourceRange> oracleExtendedIterator;
  std::optional<OracleCursorIterationSource> oracleCursorIteration;
  bool explicitIterandType = false;
  std::vector<std::uint32_t> handlers;
  std::vector<ExceptionCondition> conditions;
  std::optional<MySqlHandlerMode> mysqlHandlerMode;
  std::optional<MySqlDiagnosticField> mysqlSignalField;
  std::optional<MySqlDiagnosticsRead> mysqlDiagnostics;
  // Only names from the corresponding vendor grammar are stored here.
  std::string conditionName, sessionVariable;
  std::optional<PgDiagnosticsRead> pgDiagnostics;
  std::optional<PgRaise> pgRaise;
  std::optional<std::array<TsqlThrowArgument,3>> throwArguments;
  std::optional<CursorUse> cursor;
  OracleRefCursorTypeId oracleRefCursor = 0;
  OracleRecordTypeId oracleRecord = 0;
  OracleCollectionTypeId oracleCollection = 0;
  std::uint32_t oracleCollectionIndex = 0;
  std::uint32_t oracleAssignmentTarget = 0;
  std::uint32_t oracleSubprogram = 0;
  std::optional<OracleProcedureInvocation> oracleProcedureInvocation;
  bool discardRows = false; // PL/pgSQL PERFORM executes a query without returning its rows.
  std::optional<std::string> targetField; // Assignment to a procedural record member.
  std::optional<SourceRange> mariaDbAssignmentDefault; // Re-evaluate the declared local default at runtime.
  SqlServerScalarOperator sqlServerOperation = SqlServerScalarOperator::Assign;
  SourceRange targetFieldOrigin;
  std::vector<std::string> targetFieldPath;
  std::optional<std::vector<std::uint32_t>> dynamicSqlArguments;
  std::optional<PostgresDynamicInto> postgresDynamicInto;
  std::optional<OracleDynamicSql> oracleDynamicSql;
  std::optional<FirebirdReturningInto> firebirdReturningInto;
  bool firebirdProcedureCall = false;
  std::optional<FirebirdForSelect> firebirdForSelect;
  std::optional<FirebirdDynamicSql> firebirdDynamicSql;
  std::optional<ProceduralQueryFor> queryFor;
  std::uint32_t arrayForSource = 0;
  std::optional<PostgresArrayFor> arrayFor;
  ProceduralScopeId loopBodyScope = 0;
};
enum class RoutineDefinitionAction { Create, CreateOrReplace, CreateOrAlter, Alter, Recreate };
enum class PostgresRoutineBody { PlPgSql, SqlString, SqlAtomic, SqlReturn };
enum class RoutineDataAccess { Unspecified, ContainsSql, NoSql, ReadsSqlData, ModifiesSqlData };
struct RoutineOutputColumn {
  std::string name;
  BasicTypeSpec<std::vector<std::string>> type;
  SourceRange origin;
  ProceduralSymbolId symbol = 0;
};
enum class EdbPackageParallelism { Unsafe, Restricted, Safe };
struct EdbPackageSetting {
  std::vector<std::string> name;
  std::optional<SourceRange> value; // FROM CURRENT uses the session value.
  SourceRange origin;
};
struct EdbPackageOptions {
  bool strict = false, leakproof = false, deterministic = false;
  std::optional<EdbPackageParallelism> parallel;
  std::optional<SourceRange> cost, rows;
  std::vector<EdbPackageSetting> settings;
};
struct OraclePackageMember {
  std::string name, heading;
  bool function = false;
  std::vector<ProceduralSymbolId> parameters;
  BasicTypeSpec<std::vector<std::string>> result;
  ProceduralSymbolId resultTypeSource = 0;
  ProceduralScopeId scope = 0;
  std::uint32_t body = 0; // A forward declaration has no body.
  SourceRange origin, header;
  std::optional<OracleSqlMacro> oracleSqlMacro;
  std::optional<EdbPackageOptions> edbOptions;
};
struct OracleLocalSubprogram {
  OraclePackageMember declaration;
  ProceduralScopeId enclosingScope = 0;
  bool deterministic = false;
  std::vector<std::string> resultTypeFields;
  std::vector<std::uint32_t> defaults;
};
struct OraclePackageBody {
  PackageEdition edition = PackageEdition::Default;
  ProceduralScopeId scope = 0;
  std::vector<std::variant<std::uint32_t, OraclePackageMember>> declarations;
  std::optional<std::uint32_t> initialization;
};
enum class MySqlEventStatus { Enabled, Disabled, DisabledOnReplica, DisabledOnSlave };
struct MySqlEventSchedule {
  std::uint32_t at = 0, every = 0, starts = 0, ends = 0;
  IntervalUnit unit = IntervalUnit::None;
};
struct MySqlEvent {
  std::optional<MySqlEventSchedule> schedule;
  std::optional<bool> preserve;
  std::optional<MySqlEventStatus> status;
  std::vector<std::string> renameTo;
  bool compoundBody = false, currentRole = false;
};
struct MySqlRoutineTrigger {
  ModelTrigger header;
  ProceduralSymbolId oldRow = 0, newRow = 0;
  bool currentRole = false;
};
enum class FirebirdDatabaseEvent { Connect, Disconnect, TransactionStart, TransactionCommit, TransactionRollback };
const char *firebirdDatabaseEventName(FirebirdDatabaseEvent);
struct FirebirdTrigger {
  std::string relation;
  SourceRange relationOrigin;
  std::optional<bool> active;
  std::optional<TriggerTiming> timing;
  std::optional<FirebirdDatabaseEvent> databaseEvent;
  std::vector<TriggerEvent> events;
  std::optional<unsigned> position;
  ProceduralSymbolId oldRow = 0, newRow = 0;
  bool dropSecurity = false;
};
struct FirebirdPsqlModule {
  std::optional<bool> securityDefiner;
  std::optional<std::string> resultCollation;
  std::vector<ProceduralSymbolId> outputs;
  std::vector<SourceRange> inputMarkers;
  std::vector<std::uint32_t> inputDefaults;
  std::optional<FirebirdTrigger> trigger;
};
struct DamengTrigger {
  struct UpdateColumn {
    std::string name;
    SourceRange origin;
  };
  std::vector<std::string> relation;
  SourceRange relationOrigin;
  TriggerTiming timing = TriggerTiming::Default;
  std::vector<TriggerEvent> events;
  std::vector<UpdateColumn> updateColumns;
  std::optional<bool> eachRow;
  std::optional<std::string> oldAlias, newAlias;
  ProceduralSymbolId oldRow = 0, newRow = 0;
  std::uint32_t condition = 0; // Procedural expression node in the header.
  bool rowLevel() const { return eachRow.value_or(timing == TriggerTiming::InsteadOf); }
};
struct PgPrintStrictParams { bool enabled = false; };
struct PgRoutineDebugDump {};
struct PgRoutineDirective {
  std::variant<LocalNamePolicy, PgPrintStrictParams, PgRoutineDebugDump> option;
  SourceRange origin;
};
struct RoutineAst {
  Dialect dialect = Dialect::PostgreSQL;
  SqlExtension extension = SqlExtension::None;
  bool function = false;
  bool anonymousBlock = false;
  bool postgresTrigger = false, postgresEventTrigger = false;
  bool edbSpl = false;
  PostgresRoutineBody postgresBody = PostgresRoutineBody::PlPgSql;
  std::vector<PgRoutineDirective> postgresDirectives;
  RoutineDefinitionAction action = RoutineDefinitionAction::Create;
  RoutineDataAccess dataAccess = RoutineDataAccess::Unspecified;
  bool securityDefiner = false, deterministic = false, explicitLanguageSql = false;
  std::optional<bool> postgresStrict = {};
  bool ifNotExists = false;
  std::optional<SourceRange> ifNotExistsOrigin;
  std::optional<SourceRange> damengEncryption;
  std::optional<SourceRange> damengCalculate;
  std::optional<std::string> comment;
  std::optional<TriggerDefiner> definer;
  std::string volatility = "VOLATILE";
  std::vector<std::string> name;
  BasicTypeSpec<std::vector<std::string>> result;
  ProceduralSymbolId resultTypeSource = 0;
  bool postgresSetReturning = false;
  std::shared_ptr<const MariaDbRowType> mariaDbRowResult;
  std::vector<RoutineOutputColumn> postgresOutputColumns;
  std::optional<OraclePackageBody> oraclePackageBody;
  std::optional<OracleSqlMacro> oracleSqlMacro;
  std::optional<MySqlEvent> mysqlEvent;
  std::optional<MySqlRoutineTrigger> mySqlTrigger;
  std::optional<FirebirdPsqlModule> firebirdModule;
  std::optional<DamengTrigger> damengTrigger;
  std::vector<ProceduralScope> scopes; // ID 0 reserved.
  std::vector<ProceduralSymbol> symbols;
  std::vector<ProceduralCursor> cursors; // ID 0 reserved, separate from scalar names.
  std::vector<OracleRefCursorType> oracleRefCursorTypes; // ID 0 reserved.
  std::vector<OracleRecordType> oracleRecordTypes; // ID 0 reserved.
  std::vector<OracleCollectionType> oracleCollectionTypes; // ID 0 reserved.
  std::vector<OracleLocalSubprogram> oracleSubprograms; // ID 0 reserved.
  std::vector<ProceduralAstNode> nodes;
  std::vector<ProceduralSymbolId> parameters;
  std::uint32_t body = 0;
  SourceRange origin;
};
// The token stream contains significant tokens, in source order.
// Oracle anonymous PL/SQL blocks use the same procedural parser.
bool isRoutineStart(Dialect, const std::vector<Token> &, std::size_t index = 0);
bool isRoutineStart(DialectProfile, const std::vector<Token> &, std::size_t index = 0);
// End offset of a HighGo package specification or body at the start of a script.
std::optional<std::size_t> highGoPackageDefinitionEnd(std::string_view);
struct ProceduralModelNode {
  ProceduralAstNode syntax;
  ModelProgram code; // Scalar projection or complete embedded SQL statement.
  bool postgresScalarQuery = false; // The server evaluates a SELECT tail and enforces scalar cardinality.
  std::optional<std::size_t> cursorArity; // Known output width on a cursor declaration.
};
struct RoutineModel {
  RoutineAst syntax;
  std::vector<ProceduralModelNode> nodes;
};
struct RoutineCompilation {
  RoutineAst ast;
  RoutineModel model;
  std::vector<SourceRange> sqlServerIdentifiers;
  std::map<ProceduralSymbolId, std::shared_ptr<const TableDefinition>> records;
  std::shared_ptr<const NameResolutionContext::LocalTables> sqlServerLocalTables;
  std::map<ProceduralScopeId, std::pair<ProceduralSymbolId, std::shared_ptr<const TableDefinition>>> queryLoopRecords;
  std::vector<Diagnostic> diagnostics;
  std::vector<Diagnostic> runtimeDiagnostics;
  bool ok() const {
    const bool headerOnly = ast.mysqlEvent || (ast.firebirdModule && ast.firebirdModule->trigger &&
        ast.action == RoutineDefinitionAction::Alter);
    return diagnostics.empty() && (ast.body != 0 || (headerOnly && ast.origin.end));
  }
};
RoutineDefinition routineSignature(const RoutineAst &);
RoutineCompilation compileRoutine(Dialect, std::string, LanguageOptions = {},
                                  const CatalogSnapshot * = nullptr, NameResolutionContext = {});
// Compiles one T-SQL client batch, after the client's GO marker has been removed.
RoutineCompilation compileSqlServerBatch(std::string, LanguageOptions = {},
                                         const CatalogSnapshot * = nullptr, NameResolutionContext = {});
struct ScriptCheckResult {
  std::vector<Diagnostic> diagnostics;
  std::vector<Diagnostic> runtimeDiagnostics;
  std::vector<SourceRange> sqlServerRoutineIdentifiers;
  std::vector<SourceRange> oracleSqlMacroAttributes;
  std::vector<SourceRange> oracleForallHeaders; // Each range ends at the embedded statement start.
  std::vector<SourceRange> oracleReturningModifiers;
  std::size_t statements = 0, routines = 0, sqlServerControlBatches = 0;
  bool complete = true, metadataUsed = false;
  bool ok() const {return complete && diagnostics.empty();}
};
ScriptCheckResult checkSqlScript(Dialect,std::string,LanguageOptions = {},
                                const CatalogSnapshot * = nullptr,NameResolutionContext = {});
struct QualifierMapping {
  std::vector<std::string> source, target;
};
struct ConversionOptions {
  LanguageOptions language;
  GenerationOptions generation;
  std::vector<QualifierMapping> qualifiers;
  // Optional source shape/type enrichment; missing deployed objects do not
  // prevent conversion. Explicit script declarations remain semantically checked.
  const CatalogSnapshot *catalog = nullptr;
  NameResolutionContext names;
  bool allowDdlTransactionChange = false;
  // Omit this for the existing shared version settings. Supplying it selects
  // an independent target version and session grammar for revalidation.
  std::optional<LanguageOptions> targetLanguage;
  // The model report is optional and has a separate limit from generated SQL.
  // Set zero when only the converted SQL and change list are needed.
  std::size_t maxModelBytes = 2 * 1024 * 1024;
};
enum class ConversionChangeKind {
  Qualifier, Type, NullOrdering, Pagination, TableShorthand, DerivedValues,
  CteSyntax, WindowExclusion, SymmetricBounds, DateLiteral, OneRowSource,
  UpdateTarget, DdlCommit, RoutineBody, AggregateFilter, GroupingQuantifier,
  WindowNullTreatment, WindowValuePosition, WindowDeclaration, CopyOption,
  NullSafeComparison, GroupingAlias, GroupingPosition, GroupingAll, SequenceCache, DeleteTarget,
  InspectionSyntax, ReplicationTerminology, IntegerSeries, DistinctSelection, LegacyInsertDelayed, TriggerCallbackSyntax,
  TrimSyntax, ArrayUnnest
};
struct ConversionChange {
  ConversionChangeKind kind;
  std::size_t statement; // One-based script statement number.
  SourceRange origin;
  std::string before, after;
};
struct ConversionResult {
  Dialect source = Dialect::PostgreSQL, target = Dialect::MySQL;
  std::string sql, modelJson;
  std::vector<Diagnostic> diagnostics;
  std::vector<std::string> notes;
  std::vector<ConversionChange> changes;
  bool changesTruncated = false;
  bool modelReportTruncated = false;
  bool targetValidated = false;
  bool ok() const { return targetValidated && diagnostics.empty(); }
};
// Atomic, offline conversion: any unsafe construct leaves sql empty. Original
// source and target dialect identities are retained in the result/report.
ConversionResult convertSql(Dialect source, Dialect target, std::string,
                            ConversionOptions = {});
std::string dumpRoutineModel(const RoutineCompilation &,std::size_t maxBytes=16*1024*1024,
                             std::function<bool()> shouldStop={});
} // namespace quesail::sql::compiler
