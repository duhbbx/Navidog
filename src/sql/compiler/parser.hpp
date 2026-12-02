#pragma once
#include "navidog/sql/compiler/compiler.hpp"
#include <map>
#include <stdexcept>
#include <unordered_set>

namespace navidog::sql::compiler {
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
bool isOracleCursorAttribute(std::string_view);
std::optional<Diagnostic> validateVirtualTableArgument(std::string_view, std::function<bool()> shouldStop);
std::optional<std::string> copyOptionError(const ModelCopy &);
void collectDdlExpressions(const DdlSyntax &, std::vector<ExprId> &);
ModelDdl lowerDdl(const Compilation &, const DdlSyntax &,
                  const std::unordered_map<ExprId, ExprId> &);
void validateTablePartition(Compilation &, const ModelStatement &,
                            const BasicTablePartition<NamePart> &, const TableDefinition * = nullptr);
void validatePartitionAlterBounds(Compilation &, const ModelStatement &);
void lowerAndBind(Compilation &, const CatalogSnapshot *,
                  const NameResolutionContext &);
std::vector<std::size_t> relationLeaves(const ModelStatement &, RelationId,
                                       const std::function<void()> &checkCancellation);
void validateModelSemantics(Compilation &);
void inferSqlTypes(Compilation &);
BasicTypeSpec<std::vector<std::string>> lowerTypeSpec(const Compilation &,const BasicTypeSpec<QualifiedName> &);
void validateGroupingSemantics(Compilation &);
void inferModelTypes(ModelSelect &,Dialect);
SqlType postgresCycleMarkType(Compilation &, const ModelExpression &, const ModelExpression &);
SqlType sqlServerSerializedType(const SqlServerOutput &);
bool postgresRowVersionMayBeMissing(const ModelStatement &, DmlRowVersion);
TableDefinition inspectionOutput(const ModelInspection &, const NameResolutionContext &);
struct ParseFailure {};
struct CompilationAborted {};
void checkStop(Compilation &);
std::optional<std::size_t> postgresParameterOrdinal(std::string_view);

enum class NameCompletionKind {
  None, Relation, RowSource, RowFunction, TableQuery, Table, View, MaterializedView, Procedure,
  TableColumn, TriggerFunction, FunctionObject, ProcedureObject, RoutineObject, QualifiedRelationColumn,
  LockRelation, Package, IndexRelation, MySqlHandlerName, MySqlHandlerIndex,
  SqlServerAlterIndexName, SqlServerAlterIndexRelation
};
struct CallArgumentSite {
  std::vector<std::string> routine;
  std::size_t index;
  std::unordered_set<std::string> precedingNames;
  bool procedure, associationPresent;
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
struct NameCompletionProbe {
  std::size_t offset;
  NameCompletionKind kind = NameCompletionKind::None;
  std::vector<std::string> columnTable = {};
  std::string columnAlias = {};
  bool expression = false;
  bool sqlServerExecValue = false, sqlServerIndexPartitionExpression = false;
  bool sqlServerSchemaBoundView = false;
  bool sqlServerDynamicLiteral = false;
  std::optional<std::string> sqlServerDynamicDatabase = {};
  std::vector<SqlServerDynamicParameter> sqlServerDynamicParameters = {};
  std::vector<std::string> sqlServerExecKeywords = {};
  std::vector<std::string> keywords = {};
  bool keywordPunctuation = false;
  bool preparedName = false, typeName = false, cursorName = false;
  bool collationName = false, collationSuffix = false;
  bool mysqlHandlerAliasOnly = false, mysqlHandlerExpression = false;
  std::string mysqlHandlerAlias = {};
  bool sqlServerGlobalCursor = false, sqlServerCursorUpdateColumns = false;
  bool sqlServerCursorDestination = false, sqlServerTableVariable = false;
  bool sqlServerOutputIntoColumn = false, sqlServerOutputIntoLocal = false;
  std::optional<std::string> oracleCursorForAttribute = {};
  std::vector<std::string> ctes = {};
  std::optional<CallArgumentSite> callArgument = {};
  std::optional<RoutineIdentityCompletionSite> routineIdentity = {};
  std::optional<PostgresTriggerWhenSite> postgresTriggerWhen = {};
};
std::unique_ptr<Compilation> compileWithNameCompletion(
    Dialect, std::string, LanguageOptions, const CatalogSnapshot *,
    NameResolutionContext, NameCompletionProbe &);
NameCompletionKind ddlNameCompletionKind(ObjectKind);
std::shared_ptr<const TableDefinition> sqlServerLocalTable(const NameResolutionContext &, std::string_view);
std::optional<Diagnostic> declareSqlServerLocalTable(NameResolutionContext &, const ModelStatement &);

class Parser {
public:
  explicit Parser(Compilation &context);
  virtual ~Parser() = default;
  void parse();
  void setNameCompletionProbe(NameCompletionProbe *probe) { nameCompletionProbe_ = probe; }
  const std::vector<Diagnostic> &analysisDiagnostics() const { return analysisDiagnostics_; }
  BasicTypeSpec<QualifiedName> parseTypeAt(std::size_t byteOffset);
  std::vector<SqlServerDynamicParameter> sqlServerDynamicParameterDeclarations();
  // Procedural dollar-quoted bodies supply a separately lexed stream whose
  // ranges still refer to this compilation source. Only used for type parsing.
  void setTypeTokenStream(const std::vector<Token> &);

protected:
  Compilation &context_;
  std::vector<Token> tokens_;
  std::size_t cursor_ = 0, depth_ = 0, syntaxNodes_ = 0;
  bool mergeOutput_ = false;
  bool postgresReturning_ = false;
  bool postgresTriggerPredicate_ = false;
  std::vector<Diagnostic> analysisDiagnostics_;
  std::size_t projectionExpressionDepth_ = 0;
  const Token &current() const;
  const Token &previous() const;
  bool at(std::string_view spelling, std::size_t ahead = 0) const;
  bool eat(std::string_view spelling);
  Token take();
  void expect(std::string_view spelling);
  [[noreturn]] void fail(std::string message,
                         DiagnosticCode code = DiagnosticCode::ExpectedToken);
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
    explicit CompletionCteScope(std::vector<std::string> &names) : names(names), size(names.size()) {}
    ~CompletionCteScope() { names.resize(size); }
  };
  std::vector<std::string> completionCtes_;
  bool completionNameAhead() const;
  void noteReferencedName(NameCompletionKind);
  void noteTableColumn(const QualifiedName &table, const std::optional<NamePart> &alias = {});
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
  QualifiedName collationName();
  std::vector<ConflictTarget<QualifiedName>::Option> postgresIndexOptions(bool storage);
  int collationPrecedence() const;
  int mysqlExpressionLevel(ExprId) const;
  int postgresqlNonAssociativeLevel(ExprId) const;
  ExprId primary();
  ExprId sqlServerJsonConstructor(QualifiedName, std::size_t begin);
  ExprId sqlServerConversion(std::string function, std::size_t begin);
  ExprId patternEscapeOperand(int minimum);
  ExprId functionArgument(const QualifiedName &,std::size_t index);
  ExprId callArgument(const QualifiedName &, std::size_t,
                      std::unordered_set<std::string> &named, bool procedure);
  bool typedLiteralAhead() const;
  ExprId typedLiteral();
  bool intervalAhead() const;
  ExprId intervalExpression();
  ExprId extractExpression();
  void intervalTypeTail(BasicTypeSpec<QualifiedName> &);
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
  std::string windowName(const NamePart &) const;
  bool deferWindowError(DiagnosticCode,SourceRange,std::string);
  PendingWindow inheritWindow(PendingWindow, const PendingWindow &);
  void windowClause(Statement &);
  void resolveWindows(Statement &);
  ExprId castType(ExprId base, std::size_t begin,
                  bool closeParenthesis = false);
  QueryId nestedQuery();
  void checkQuantifiedSubquery(QueryId);
  ExprId caseExpression(std::size_t begin);
  struct DmlGrammar {
    bool mysql = false, updateFrom = false, deleteUsing = false;
    bool conflict = false, returning = false, returningInto = false;
    bool output = false, defaultValues = true, multiValues = true;
    bool leadingWith = true, qualifiedAssignment = false;
    bool naturalUsing = true, defaultExpression = true;
  };
  virtual DmlGrammar dmlGrammar() const = 0;
  struct DdlGrammar {
    bool mysql = false, oracle = false, postgres = false, sqlserver = false,
         sqlite = false, tidb = false, oceanbase = false;
  };
  virtual DdlGrammar ddlGrammar() const = 0;
  virtual Statement inspectionStatement();
  Statement tableLockStatement();
  Statement mysqlSessionLocks();
  Statement mysqlHandler();
  Statement rowPolicyStatement();
  Statement postgresExplain();
  Statement postgresPrepared();
  Statement postgresCursor();
  bool sqlServerCursorAhead() const;
  Statement sqlServerCursor();
  bool sqlServerTableVariableAhead(std::size_t offset = 0) const;
  bool sqlServerTableDeclarationAhead() const;
  bool sqlServerTableVariableName(TableSource &, NameCompletionKind);
  Statement sqlServerTableDeclaration();
  Statement oracleMultiInsert();
  virtual Statement pragmaStatement();
  Statement sqliteMaintenanceStatement();
  virtual Statement vacuumStatement();
  virtual Statement copyStatement();
  virtual void createVirtualTable(DdlSyntax &);
  TriggerDefiner storedObjectDefiner();
  virtual Statement triggerStatement();
  virtual Statement packageStatement();
  BasicTypeSpec<QualifiedName> typeSpec(bool literalName=false);
  virtual void validateColumnType(const BasicTypeSpec<QualifiedName> &) {}
  Statement statement(bool nested = false);
  void ifNotExists(DdlSyntax &);
  std::uint64_t ddlUnsignedInteger();
  virtual ExprId postfix(ExprId base);
  virtual void selectPrefix(SelectStatement &statement);
  virtual void hierarchyClause(SelectStatement &) {}
  virtual void pagination(SelectStatement &statement);
  virtual void lockingRead(SelectStatement &) {}
  virtual void queryTail(SelectStatement &s) { pagination(s); lockingRead(s); }
  virtual bool tableAliasWithAS() const { return true; }
  virtual bool fullJoin() const { return true; }
  virtual bool nullOrdering() const { return false; }
  virtual bool requiresFrom() const { return false; }
  virtual std::pair<std::string, int> binaryOperator() const;
  virtual int precedence(std::string_view op) const;
  void limitOffset(SelectStatement &statement, bool comma, bool all);
  void offsetFetch(SelectStatement &statement, bool requireOrder);
  virtual ExprId limitValue();

private:
  Statement callStatement();
  Statement sqlServerExecuteStatement();
  bool transactionAhead() const;
  Statement transactionStatement();
  Statement preparedStatement();
  Statement roleStatement();
  TableSource jsonTableSource();
  bool sqlServerTableFunctionAhead() const;
  TableSource sqlServerTableFunctionSource();
  enum class SqlServerHintSite { From, Insert, Update, Delete, Merge };
  bool sqlServerLegacyHintAhead(std::size_t = 0) const;
  void sqlServerTableHints(TableSource &, SqlServerHintSite);
  std::vector<BasicJsonTableColumn<NamePart, QualifiedName>> jsonTableColumns(std::size_t &count);
  std::vector<CommonTableExpression> withClause(bool &recursive);
  void postgresCteTraversal(CommonTableExpression &);
  ExprId arrayConstructor(bool named);
  QueryId nestedCteBody();
  Statement select(bool nested = false, bool embedded = false,
                   bool setOperand = false);
  bool queryAhead(std::size_t ahead = 0) const;
  bool derivedTableAhead();
  bool tableQueryAhead(std::size_t ahead = 0) const;
  bool valuesQueryAhead(std::size_t ahead = 0) const;
  void valueRows(Statement &);
  int setPrecedence() const;
  Statement setTail(Statement, int);
  Statement ddl();
  ObjectKind objectKind();
  BasicColumnSpec<NamePart, QualifiedName>
  columnSpec(bool allowMissingType = false);
  BasicConstraint<NamePart, QualifiedName>
  constraintSpec(std::optional<NamePart> column = {});
  void referenceTail(BasicConstraint<NamePart, QualifiedName> &);
  bool constraintStart() const;
  void columnList(std::vector<NamePart> &);
  BasicTableIndex<NamePart> tableIndex();
  void createDdl(Statement &, DdlSyntax &);
  void alterDdl(Statement &, DdlSyntax &);
  void mysqlViewHeader(DdlSyntax &, bool altering = false);
  void viewDefinition(Statement &, DdlSyntax &);
  void sqlServerAlterIndex(DdlSyntax &);
  void dropDdl(DdlSyntax &);
  std::optional<ObjectKind> routineDdlObject();
  std::optional<BasicRoutineIdentity<NamePart, QualifiedName>> routineIdentity(const QualifiedName &, ObjectKind);
  void truncateDdl(DdlSyntax &);
  void renameDdl(DdlSyntax &);
  void sequenceOptions(DdlSyntax &, bool alter = false);
  void mysqlPartition(DdlSyntax &);
  void mysqlPartitionDefinitions(std::vector<PartitionDefinition<NamePart>> &,
                                 std::optional<PartitionMethod> &, std::optional<std::size_t>,
                                 bool allowSubpartitions, bool columnList);
  bool mysqlPartitionAlter(DdlSyntax &, bool afterComma = false);
  void mysqlPartitionSelection(TableSource &);
  bool tableIndexHintAhead() const;
  void tableIndexHints(TableSource &, bool deleteTarget);
  PartitionValue mysqlPartitionValue(bool allowMaximum);
  void tableOptions(DdlSyntax &);
  bool vendorTableOption(DdlSyntax &);
  bool distributionOption(DdlSyntax &, bool alter = false);
  void tableGroupSharding(DdlSyntax &);
  void ifExists(DdlSyntax &);
  Statement merge();
  Statement insert(bool replaceExisting = false);
  Statement update();
  Statement deleteStatement();
  void assignments(std::vector<Assignment> &out, bool qualified, const TableSource *target = nullptr);
  ExprId assignmentValue();
  void returning(Statement &);
  void conflict(Statement &);
  void conflictArm(ConflictClause &);
  IdentityOverride identityOverrideClause();
  void dmlTop(Statement &);
  void dmlTail(Statement &, bool allowLimit);
  OrderItem orderItem();
  void orderBy(Statement &);
  void projections(std::vector<Projection> &,bool allowAssignmentAliases=false);
  void fromClause(Statement &);
  RelationId joinedTable(Statement &, RelationId preceding = 0);
  bool sqliteJoinOperator(JoinKind &, bool &natural, bool &comma);
  RelationId tableFactor(Statement &, RelationId preceding = 0);
  RelationId relation(Statement &, Relation);
  QueryId storeQuery(Statement);
  void endStatement(bool nested = false);

  TableSource table(JoinKind kind, bool updateTarget=false, bool allowDeleteWildcard=false,
                    SqlServerHintSite hintSite=SqlServerHintSite::From, bool rowSource=false);
  bool pivotAhead() const;
  void pivotClause(TableSource &);
  bool unpivotAhead() const;
  void unpivotClause(TableSource &);
  void rowMatchClause(TableSource &);
  PostgresRowFunction postgresRowFunctionAhead() const;
  bool postgresTableFunctionAhead() const;
  TableSource postgresTableFunctionSource();
  TableSource postgresFunctionSource(PostgresRowFunction);
  ClickHouseSampleRatio clickHouseSampleRatio();
  std::optional<NamePart> alias(bool table);
};
std::unique_ptr<Parser> createParser(Compilation &compilation);
bool mysqlLoadableFunctionAhead(const std::vector<Token> &,std::size_t at);
std::string asciiUpper(std::string_view value);
} // namespace navidog::sql::compiler
