#pragma once
#include "navidog/sql/compiler/conversion.hpp"
#include "mysql_variables.hpp"
#include <set>
namespace navidog::sql::compiler {
std::optional<Diagnostic> rewritePostgresDistinctSelection(const ModelProgram &, ModelStatement &,
                                                          Dialect target, const LanguageOptions &);

inline constexpr std::string_view postgresRaiseLevels[]{
    "DEBUG", "LOG", "INFO", "NOTICE", "WARNING", "EXCEPTION"};
inline constexpr std::string_view postgresRaiseOptions[]{
    "MESSAGE", "DETAIL", "HINT", "ERRCODE", "COLUMN", "CONSTRAINT", "DATATYPE", "TABLE", "SCHEMA"};
inline std::pair<std::string_view, std::string_view> pgDirectiveSpelling(const PgRoutineDirective &directive) {
  if (const auto *policy = std::get_if<LocalNamePolicy>(&directive.option)) {
    switch (*policy) {
    case LocalNamePolicy::ErrorOnConflict: return {"variable_conflict", "error"};
    case LocalNamePolicy::PreferLocals: return {"variable_conflict", "use_variable"};
    case LocalNamePolicy::PreferColumns: return {"variable_conflict", "use_column"};
    }
  }
  if (const auto *strict = std::get_if<PgPrintStrictParams>(&directive.option))
    return {"print_strict_params", strict->enabled ? "on" : "off"};
  return {"option", "dump"};
}
struct PgDiagnosticFieldInfo {
  PgDiagnosticField id;
  const char *spelling;
  bool current, stacked;
  bool available(PgDiagnosticArea area) const {
    return area == PgDiagnosticArea::Current ? current : stacked;
  }
};
inline constexpr PgDiagnosticFieldInfo pgDiagnosticFields[] = {
    {PgDiagnosticField::RowCount, "ROW_COUNT", true, false},
    {PgDiagnosticField::Context, "PG_CONTEXT", true, true},
    {PgDiagnosticField::ReturnedSqlstate, "RETURNED_SQLSTATE", false, true},
    {PgDiagnosticField::MessageText, "MESSAGE_TEXT", false, true},
    {PgDiagnosticField::ExceptionDetail, "PG_EXCEPTION_DETAIL", false, true},
    {PgDiagnosticField::ExceptionHint, "PG_EXCEPTION_HINT", false, true},
    {PgDiagnosticField::ExceptionContext, "PG_EXCEPTION_CONTEXT", false, true},
    {PgDiagnosticField::ColumnName, "COLUMN_NAME", false, true},
    {PgDiagnosticField::ConstraintName, "CONSTRAINT_NAME", false, true},
    {PgDiagnosticField::DatatypeName, "PG_DATATYPE_NAME", false, true},
    {PgDiagnosticField::TableName, "TABLE_NAME", false, true},
    {PgDiagnosticField::SchemaName, "SCHEMA_NAME", false, true},
};
enum class MySqlDiagnosticUse { SignalAndCondition, Condition, MariaDbCondition, Statement };
struct MySqlDiagnosticFieldInfo {
  MySqlDiagnosticField id;
  const char *spelling;
  MySqlDiagnosticUse use;
  constexpr MySqlDiagnosticFieldInfo(MySqlDiagnosticField id, const char *spelling,
      MySqlDiagnosticUse use = MySqlDiagnosticUse::SignalAndCondition)
      : id(id), spelling(spelling), use(use) {}
  bool readable(Dialect dialect,bool condition) const {
    if (!condition) return use==MySqlDiagnosticUse::Statement;
    switch (use) {
    case MySqlDiagnosticUse::Statement: return false;
    case MySqlDiagnosticUse::MariaDbCondition: return dialect==Dialect::MariaDB;
    case MySqlDiagnosticUse::Condition: return true;
    case MySqlDiagnosticUse::SignalAndCondition:
      return dialect!=Dialect::OceanBase || id==MySqlDiagnosticField::MessageText ||
                                             id==MySqlDiagnosticField::ErrorNumber;
    }
    return false;
  }
};
inline constexpr MySqlDiagnosticFieldInfo mysqlDiagnosticFields[] = {
    {MySqlDiagnosticField::ClassOrigin, "CLASS_ORIGIN"},
    {MySqlDiagnosticField::SubclassOrigin, "SUBCLASS_ORIGIN"},
    {MySqlDiagnosticField::MessageText, "MESSAGE_TEXT"},
    {MySqlDiagnosticField::ErrorNumber, "MYSQL_ERRNO"},
    {MySqlDiagnosticField::ConstraintCatalog, "CONSTRAINT_CATALOG"},
    {MySqlDiagnosticField::ConstraintSchema, "CONSTRAINT_SCHEMA"},
    {MySqlDiagnosticField::ConstraintName, "CONSTRAINT_NAME"},
    {MySqlDiagnosticField::CatalogName, "CATALOG_NAME"},
    {MySqlDiagnosticField::SchemaName, "SCHEMA_NAME"},
    {MySqlDiagnosticField::TableName, "TABLE_NAME"},
    {MySqlDiagnosticField::ColumnName, "COLUMN_NAME"},
    {MySqlDiagnosticField::CursorName, "CURSOR_NAME"},
    {MySqlDiagnosticField::ReturnedSqlstate,"RETURNED_SQLSTATE",MySqlDiagnosticUse::Condition},
    {MySqlDiagnosticField::RowNumber,"ROW_NUMBER",MySqlDiagnosticUse::MariaDbCondition},
    {MySqlDiagnosticField::Number,"NUMBER",MySqlDiagnosticUse::Statement},
    {MySqlDiagnosticField::RowCount,"ROW_COUNT",MySqlDiagnosticUse::Statement},
};
inline bool validMySqlSignalState(std::string_view state) {
  return state.size() == 5 && state.substr(0, 2) != "00" &&
      state.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ") == state.npos;
}
inline const MySqlDiagnosticFieldInfo *mysqlDiagnosticInfo(MySqlDiagnosticField id) {
  for (const auto &field:mysqlDiagnosticFields)
    if (field.id==id) return &field;
  return nullptr;
}
enum class OracleLocalCallable { Subprogram, RecordConstructor, CollectionConstructor };
RoutineDefinition oracleLocalSignature(const RoutineAst &, const OracleLocalSubprogram &);
RoutineDefinition oracleRecordSignature(const RoutineAst &, OracleRecordTypeId);
RoutineDefinition oracleCollectionSignature(const RoutineAst &, OracleCollectionTypeId);
template<class Visit>
void forEachOracleLocalCallable(const RoutineAst &ast, ProceduralScopeId scope, std::size_t offset, Visit visit) {
  std::set<std::string> inner;
  for (; scope; scope = ast.scopes.at(scope).parent) {
    const auto &block = ast.scopes.at(scope);
    std::set<std::string> here;
    for (const auto id : block.oracleSubprograms) {
      const auto &local = ast.oracleSubprograms.at(id);
      if (local.declaration.header.end > offset) continue;
      visit(OracleLocalCallable::Subprogram, id, !inner.count(local.declaration.name));
      here.insert(local.declaration.name);
    }
    for (const auto id : block.oracleRecordTypes) {
      const auto &record = ast.oracleRecordTypes.at(id);
      if (record.origin.end > offset) continue;
      visit(OracleLocalCallable::RecordConstructor, id, !inner.count(record.name));
      here.insert(record.name);
    }
    for (const auto id : block.oracleCollectionTypes) {
      const auto &collection = ast.oracleCollectionTypes.at(id);
      if (collection.origin.end > offset) continue;
      visit(OracleLocalCallable::CollectionConstructor, id, !inner.count(collection.name));
      here.insert(collection.name);
    }
    inner.merge(here);
  }
}
inline const std::string &routineSymbolLabel(const RoutineAst &ast, const ProceduralSymbol &symbol) {
  static const std::string noQualifier;
  if (isMySqlDialect(ast.dialect)) return noQualifier;
  const auto &scope = ast.scopes.at(symbol.scope);
  return symbol.kind == SymbolKind::ExceptionStatus ? ast.scopes.at(scope.parent).label : scope.label;
}
inline std::shared_ptr<const TableDefinition> proceduralRecordType(
    const RoutineCompilation &routine, ProceduralScopeId scope, ProceduralSymbolId symbol) {
  for (auto id = scope; id; id = routine.ast.scopes.at(id).parent) {
    const auto entry = routine.queryLoopRecords.find(id);
    if (entry != routine.queryLoopRecords.end() && entry->second.first == symbol)
      return entry->second.second;
  }
  const auto definition = routine.records.find(symbol);
  return definition == routine.records.end() ? nullptr : definition->second;
}
inline bool isPostgresTriggerRow(const RoutineAst &ast, const ProceduralSymbol &symbol) {
  return ast.postgresTrigger && symbol.kind == SymbolKind::Implicit &&
         (symbol.name == "new" || symbol.name == "old");
}
inline bool sqlRoutineSymbolVisible(const RoutineAst &ast, const ProceduralSymbol &symbol) {
  return !symbol.sqlServerTableVariable && (ast.postgresBody == PostgresRoutineBody::PlPgSql ||
         ast.extension == SqlExtension::MariaDbOracle ||
         symbol.kind != SymbolKind::Parameter || symbol.mode != ParameterMode::Out);
}
template<class Visit> void forEachPostgresParameter(const RoutineAst &ast, Visit visit) {
  std::size_t ordinal = 0;
  for (const auto id : ast.parameters)
    if (sqlRoutineSymbolVisible(ast, ast.symbols[id]))
      visit(++ordinal, id);
  for (const auto &column : ast.postgresOutputColumns)
    if (column.symbol)
      visit(++ordinal, column.symbol);
}
inline bool postgresRoutineHasOutputParameters(const RoutineAst &ast) {
  if (!ast.postgresOutputColumns.empty()) return true;
  for (const auto id : ast.parameters)
    if (ast.symbols[id].mode != ParameterMode::In)
      return true;
  return false;
}
inline bool postgresFunctionAllowsBareReturn(const RoutineAst &ast) {
  return ast.postgresEventTrigger || ast.postgresSetReturning || postgresRoutineHasOutputParameters(ast) ||
         (ast.result.anchor == TypeAnchor::None && !ast.result.name.empty() &&
          ast.result.name.back() == "void" &&
          (ast.result.name.size() == 1 || (ast.result.name.size() == 2 && ast.result.name.front() == "pg_catalog")));
}
inline bool routineSymbolWritable(DialectProfile profile, const ProceduralSymbol &symbol) {
  return !symbol.constant && !symbol.sqlServerTableVariable && symbol.kind != SymbolKind::ExceptionStatus &&
         !(profile.dialect == Dialect::Oracle &&
           ((symbol.kind == SymbolKind::LoopIndex && !symbol.oracleCursorIterand && !symbol.oracleIterandMutable.value_or(false)) ||
            (profile.extension != SqlExtension::Dameng && symbol.kind == SymbolKind::Parameter &&
             symbol.mode == ParameterMode::In)));
}
inline bool isMySqlTriggerRow(const RoutineAst &ast, ProceduralSymbolId id) {
  return ast.mySqlTrigger && id && (id == ast.mySqlTrigger->oldRow || id == ast.mySqlTrigger->newRow);
}
inline bool routineSymbolVisible(const ProceduralSymbol &symbol, std::size_t position) {
  return symbol.kind != SymbolKind::Variable || symbol.origin.end <= position;
}
inline bool damengTriggerAliasToken(std::string_view name) {
  const auto start = [](unsigned char ch) {
    return ch >= 128 || ch == '_' || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z');
  };
  if (name.empty() || !start(name.front())) return false;
  for (const unsigned char ch : name)
    if (!start(ch) && ch != '$' && ch != '#' && !(ch >= '0' && ch <= '9')) return false;
  return true;
}
std::size_t statementEndIndex(DialectProfile, const std::vector<Token> &, std::size_t);
struct FirebirdClientToken {
  SourceRange range;
  bool directive;
};
std::string normalizeConversionScript(Dialect, const std::string &,
                                      LanguageOptions,
                                      std::vector<Diagnostic> &,
                                      std::vector<std::size_t> *clientSeparators = nullptr,
                                      std::vector<FirebirdClientToken> *firebirdTokens = nullptr);
RoutineCompilation compileRoutinePrefix(Dialect, std::string, LanguageOptions,
                                        const CatalogSnapshot *, NameResolutionContext = {},
                                        bool sqlServerBatch = false);
bool sqlServerControlSyntax(const std::vector<Token> &, std::size_t start, std::size_t end,
                            const LanguageOptions &);
inline bool oracleRefcursor(const ProceduralSymbol &symbol) {
  if (symbol.oracleRefCursorType || symbol.inheritedOracleCursor) return true;
  const auto &type = symbol.type;
  return type.anchor == TypeAnchor::None && !type.arrayDimensions &&
      !type.name.empty() && (type.name.back() == "SYS_REFCURSOR" || type.name.back() == "sys_refcursor") &&
      (type.name.size() == 1 || (type.name.size() == 2 && type.name[0] == "STANDARD") ||
       (type.name.size() == 3 && type.name[0] == "SYS" && type.name[1] == "STANDARD"));
}
inline bool postgresRefcursor(const ProceduralSymbol &symbol) {
  const auto &type = symbol.type;
  return type.anchor == TypeAnchor::None && !type.arrayDimensions &&
         !type.name.empty() && type.name.back() == "refcursor" &&
         (type.name.size() == 1 || (type.name.size() == 2 && type.name.front() == "pg_catalog"));
}
enum class RoutineEnd { If, Case, Loop, While };
inline std::string_view routineEndKeyword(RoutineEnd end) {
  switch (end) {
  case RoutineEnd::If: return "IF";
  case RoutineEnd::Case: return "CASE";
  case RoutineEnd::Loop: return "LOOP";
  case RoutineEnd::While: return "WHILE";
  }
  return {};
}

struct RoutineCompletionSite {
  ProceduralSymbolId unreadableIterationIndex = 0;
  std::size_t offset = std::string::npos;
  bool statement = false;
  bool sqlServerLoopJump = false;
  bool oracleProcedureName = false;
  bool oracleScalarInitializer = false;
  SourceRange openExpression;
  std::size_t missingParentheses = 0;
  bool oraclePackageName = false;
  bool returnQueryStart = false;
  bool queryForStart = false;
  bool oracleCursorForStart = false;
  std::optional<bool> oracleIterationControlStart; // True when an index/value pair is declared.
  std::optional<bool> oracleIterationRefCursor; // At a cursor source, true when weak cursors are also valid.
  bool oracleCollectionIterationCursor = false;
  bool oracleDynamicIteratorStart = false;
  bool oracleForallBoundStart = false;
  bool oracleForallCollection = false;
  bool oracleBulkDestination = false;
  bool postgresCursorForStart = false;
  bool cursorOpenQueryStart = false;
  bool oracleCursorOpenStatic = false;
  std::vector<std::string> cursorKeywords;
  std::map<std::string, bool> sqlServerDeclaredCursors; // Spelling and explicit GLOBAL scope.
  bool cursorAssociationPresent = false;
  std::vector<std::string> cursorArguments;
  std::optional<RoutineEnd> closingKeyword;
  bool cursorName = false;
  bool variableTarget = false;
  bool scalarVariable = false;
  bool labelTarget = false;
  bool preparedNameTarget = false;
  bool preparedSqlLiteral = false;
  bool dynamicSqlLiteral = false;
  bool declarationType = false;
  bool triggerRelation = false;
  std::vector<std::string> mariaDbTriggerUpdateColumnTable;
  bool damengTriggerCondition = false;
  bool oracleRefCursorReturn = false;
  bool anchorCanBeColumn = true;
  bool anchorSuffix = false;
  bool anchorCanBeRow = false;
  bool anchorLocalAllowed = false;
  bool anchorCursorAllowed = false;
  bool mariaDbAnchorType = false;
  enum class AssignmentDefault { Unavailable, MariaDbLocal, MariaDbTriggerField };
  std::optional<AssignmentDefault> mysqlAssignmentDefault; // Present at a SET value start.
  TypeAnchor mariaDbAnchorReference = TypeAnchor::None;
  std::vector<std::string> keywords, conditionNames, preparedNames;
  std::vector<std::pair<std::string,bool>> labels; // Name and whether it names a loop.
};
RoutineCompilation parseRoutineForCompletion(Dialect, std::string, LanguageOptions,
                                             RoutineCompletionSite * = nullptr, bool sqlServerBatch = false,
                                             const CatalogSnapshot * = nullptr, const NameResolutionContext * = nullptr);
struct NameCompletionProbe;
RoutineCompilation compileRoutineForCompletion(Dialect, std::string, LanguageOptions,
                                              const CatalogSnapshot *, NameResolutionContext,
                                              std::size_t cursor, RoutineCompletionSite *, NameCompletionProbe *,
                                              bool sqlServerBatch = false);
bool lowerTarget(ModelProgram &, Dialect, const ConversionOptions &,
                 std::vector<Diagnostic> &);
bool lowerTypeTarget(BasicTypeSpec<std::vector<std::string>> &, Dialect,
                     Dialect, std::vector<Diagnostic> &);
std::optional<std::int64_t> exactSignedIntegerLiteral(const ModelStatement &,
                                                      ExprId, bool allowString = false);
GeneratedSql emitRoutine(const RoutineModel &, Dialect,
                         const ConversionOptions &);
} // namespace navidog::sql::compiler
