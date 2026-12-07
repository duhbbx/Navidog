#include "quesail/sql/compiler/dialect_features.hpp"
#include "db2_registers.hpp"
#include "firebird_context.hpp"
#include "firebird_temporal.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include "sqlserver_type_methods.hpp"
#include "sqlserver_local_scalar.hpp"
#include "sqlserver_dynamic.hpp"
#include "conversion_internal.hpp"
#include "index_hints.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include "parser.hpp"
#include "polardb_postgres.hpp"
#include "oracle_collection.hpp"
#include "sql_literal.hpp"
#include "sqlserver_keywords.hpp"
#include "sqlserver_session.hpp"
#include "postgres_temporal_constraints.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include <algorithm>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
namespace quesail::sql::compiler {
namespace {
const std::string marker = "__nvd_completion__";
bool mysql(Dialect d) {
  return isMySqlDialect(d);
}
bool wordByte(unsigned char c) {
  return c >= 128 || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9') || c == '_' || c == '$' || c == '#';
}
std::string fold(std::string s) {
  for (auto &c : s)
    if (c >= 'a' && c <= 'z')
      c -= 32;
  return s;
}
bool fuzzyIdentifier(CompletionKind kind) {
  return kind == CompletionKind::Column || kind == CompletionKind::Table ||
         kind == CompletionKind::View || kind == CompletionKind::MaterializedView;
}
int fuzzyPenalty(std::string candidate, std::string needle) {
  candidate.erase(std::remove(candidate.begin(), candidate.end(), '_'), candidate.end());
  needle.erase(std::remove(needle.begin(), needle.end(), '_'), needle.end());
  if (needle.empty() || needle.size() > candidate.size())
    return -1;
  if (candidate.rfind(needle, 0) == 0)
    return 25;
  if (candidate.find(needle) != std::string::npos)
    return 40;
  std::size_t offset = 0;
  for (std::size_t begin = 0; begin < needle.size();) {
    auto end = begin + 1;
    while (end < needle.size() && (static_cast<unsigned char>(needle[end]) & 0xc0) == 0x80)
      ++end;
    const auto character = std::string_view(needle).substr(begin, end - begin);
    offset = candidate.find(character, offset);
    if (offset == std::string::npos)
      return -1;
    offset += character.size();
    begin = end;
  }
  return 60;
}
std::optional<int> nameMatch(std::string_view label,const std::string &wanted,bool fuzzy) {
  const auto display=fold(std::string(label));
  const auto last=display.find_last_of('.');
  const auto name=std::string_view(display).substr(last==std::string::npos?0:last+1);
  if (name==wanted) return 20;
  if (wanted.empty() || name.rfind(wanted,0)==0 || display.rfind(wanted,0)==0) return 0;
  if (fuzzy) {
    const auto penalty=fuzzyPenalty(std::string(name),wanted);
    if (penalty>=0) return -penalty;
  }
  return {};
}
bool betterCandidate(const CompletionItem &a, const CompletionItem &b) {
  if (a.priority != b.priority)
    return a.priority > b.priority;
  const auto first = fold(a.label), second = fold(b.label);
  return first != second ? first < second : a.detail < b.detail;
}
std::string quote(Dialect d, const std::string &name) {
  const char a = mysql(d)                  ? '`'
                 : d == Dialect::SQLServer ? '['
                                           : '"',
             b = d == Dialect::SQLServer ? ']' : a;
  std::string s(1, a);
  for (char c : name) {
    s += c;
    if (c == b)
      s += c;
  }
  return s + b;
}
bool ident(const Token &t) {
  return t.kind == TokenKind::Word || t.kind == TokenKind::Identifier;
}
const char *valueTypeName(ValueType t) {
  switch (t) {
  case ValueType::Integer:
    return "integer";
  case ValueType::Decimal:
    return "decimal";
  case ValueType::String:
    return "string";
  case ValueType::Boolean:
    return "boolean";
  case ValueType::Null:
    return "null";
  case ValueType::Binary:
    return "binary";
  default:
    return "type unknown";
  }
}
struct VisibleRelation {
  std::string alias;
  ModelTable table;
  bool incomingRow = false;
};
class Completer {
  Dialect dialect;
  std::string source, code, prefix, missingBodyDelimiter, bodyDelimiter;
  std::size_t cursor, base = 0;
  const CatalogSnapshot *catalog;
  NameResolutionContext names;
  CompletionOptions options;
  CompletionResult result;
  bool allowEmbeddedSql, recoverLiteral;
  std::vector<SqlServerDynamicParameter> embeddedSqlParameters;
  std::vector<Token> tokens, before;
  std::vector<std::size_t> clientSeparators;
  std::vector<std::string> qualifier;
  std::vector<VisibleRelation> visible;
  std::vector<std::string> ctes;
  std::unique_ptr<Compilation> parsed;
  std::unique_ptr<ScriptContext> declarations;
  struct HistoricalObject {
    std::vector<std::string> name;
    std::string database;
    bool databaseObject, truncated;
  };
  std::vector<HistoricalObject> tiDbHistory;
  std::unique_ptr<ScriptContext> alterActions;
  RoutineCompilation routine;
  RoutineCompletionSite routineSite;
  bool afterRoutineEnd = false;
  bool sqlServerControlBatch = false;
  const NameResolutionContext *routineQueryContext = nullptr;
  bool oracleCollectionIndexSite = false;
  const ModelStatement *cursorQuery = nullptr;
  std::shared_ptr<const StructuredSqlType> trinoRowCompletion;
  const ModelStatement *usingQuery = nullptr;
  const ModelRelation *usingJoin = nullptr;
  std::optional<std::size_t> wildcardExclusionStar;
  std::optional<std::size_t> wildcardExclusionOpening;
  enum class DuckDbWildcardKind { Exclude, ReplaceValue, ReplaceTarget, RenameSource, RenameTarget };
  struct DuckDbWildcardSite { std::size_t star; bool open; DuckDbWildcardKind kind; };
  std::optional<SourceRange> duckDbColumnLiteral;
  std::optional<DuckDbWildcardSite> duckDbWildcard;
  std::optional<std::size_t> dorisReplacementStar, dorisReplacementOpening;
  NameCompletionProbe nameSite{0};
  bool quotedPrefix = false, parameterPrefix = false, routineHeader = false,castTypeSlot=false;
  bool rowSourceArgument = false, sqlServerOutput = false, sqlServerSerializationList = false;
  OracleMacroOperandKind oracleMacroOperand = OracleMacroOperandKind::Scalar;
  bool oracleMacroColumnList = false;
  std::vector<const TableDefinition *> oracleMacroInputTables;
  bool postgresMergeReturning = false, privilegeRelation = false;
  bool oracleReturningProjection = false;
  bool expressionSlot = false;
  bool compositeFieldSite = false;
  std::optional<SqlServerMethodOwner> sqlServerInstanceMethod;
  std::size_t unpivotInputClosings = 0;
  enum class PivotSite { None, Aggregate, Argument, For, Axis, In };
  PivotSite pivotSite=PivotSite::None;
  std::size_t pivotAxisWidth=1;
  std::optional<std::size_t> windowOpening;
  enum class WindowReference { None, Direct, Copy };
  WindowReference windowReference=WindowReference::None;
  enum class CasePhase { Subject, Condition, Result, Fallback };
  struct CaseFrame {
    std::size_t depth, anchor;
    CasePhase phase=CasePhase::Subject;
    bool pendingBetween=false;
  };
  std::vector<CaseFrame> caseFrames;
  std::vector<const ModelProgram *> programs;
  std::set<std::string> dedup;
  enum class Expect {
    Statement,
    QueryStart,
    Expression,
    Relation,
    Procedure,
    ExecuteModule,
    TriggerFunction,
    RoutineObject,
    Type,
    CreateObject,
    Constraint, WriteColumn, ReferenceColumn, ColumnList, JoinColumn, OutputColumn,
    CatalogObject, ObjectDeclaration, InspectionKeyword, FixedKeywords, VariableTarget, SelectContinuation, CursorName,
    CursorUpdateColumn,
    ScalarVariable
  };
  Expect expect = Expect::Expression;
  enum class AliasClause { None, OrderBy, GroupBy, Having, Qualify };
  AliasClause aliasClause = AliasClause::None;
  std::vector<std::string> inspectionWords, keywordChoices;
  CatalogObjectKind objectKind=CatalogObjectKind::Table;
  std::vector<std::string> columnListTarget, listColumns;
  bool generationExpressionSlot = false;
  bool indexExpressionList = false;
  bool punctuationCompletion = false;
  const char *columnListDetail="column of the indexed table";
  std::set<std::string> assignedColumns;

  void stop() {
    if (options.language.shouldStop && options.language.shouldStop())
      throw CompilationAborted{};
  }
  std::size_t skipHorizontal(std::size_t at) const {
    while (at < source.size() && (source[at] == ' ' || source[at] == '\t'))
      ++at;
    return at;
  }
  std::string canonical(const Token &t) const {
    const bool preserveQuotedCase = t.kind == TokenKind::Identifier &&
        (options.language.extension != SqlExtension::Redshift ||
         (names.redshiftSuperSettings && names.redshiftSuperSettings->caseSensitiveIdentifiers));
    return canonicalIdentifier(dialect, t.value, preserveQuotedCase);
  }
  std::string key(const std::string &n) const {
    return mysql(dialect) || dialect == Dialect::SQLServer ? fold(n) : n;
  }
  std::string spelling(const std::string &n, bool force = false) const {
    static const std::set<std::string> reserved = {
        "SELECT",   "FROM",       "WHERE",   "ORDER",   "GROUP",  "BY",
        "TABLE",    "VIEW",       "INDEX",   "CREATE",  "DROP",   "ALTER",
        "FUNCTION", "PROCEDURE",  "TRIGGER", "USER",    "ROLE",   "KEY",
        "PRIMARY",  "REFERENCES", "CHECK",   "DEFAULT", "NULL",   "AS",
        "JOIN",     "LEFT",       "RIGHT",   "INNER",   "OUTER",  "CROSS",
        "VALUES",   "SET",        "INSERT",  "UPDATE",  "DELETE", "BEGIN",
        "END",      "WHEN",       "CASE",    "THEN",    "ELSE",   "LIMIT",
        "OFFSET",   "TOP",        "WITH",    "UNION",   "ALL",    "IN",
        "ON",       "AND",        "OR",      "NOT",     "RETURN", "RETURNING",
        "OUTPUT"};
    bool simple = !n.empty() && !(n[0] >= '0' && n[0] <= '9');
    for (unsigned char c : n)
      if (!wordByte(c))
        simple = false;
    const bool nativeReserved=(dialect==Dialect::SQLServer && sqlServerReservedWord(fold(n))) ||
        (dialect==Dialect::TiDB && (fold(n)=="SSL" || fold(n)=="REQUIRE"));
    return force || !simple || nativeReserved || reserved.count(fold(n)) ||
                   canonicalIdentifier(dialect, n, false) != n
               ? quote(dialect, n)
               : n;
  }
  void add(std::string label, std::string insert, std::string detail,
           CompletionKind kind, int priority,
           std::size_t caret = std::string::npos, std::size_t selection = 0,
           SourceRange replacement = {std::size_t(-1), std::size_t(-1)},
           std::string_view filterText = {}, std::string_view comment = {}) {
    stop();
    auto wanted = fold(prefix);
    if (parameterPrefix && !wanted.empty() && wanted[0] == '@')
      wanted.erase(0, 1);
    auto candidate = filterText.empty() ? std::string_view(label) : filterText;
    if (dialect == Dialect::SQLServer && parameterPrefix && !candidate.empty() && candidate.front() == '@')
      candidate.remove_prefix(1);
    const auto match = nameMatch(candidate, wanted, fuzzyIdentifier(kind) && !parameterPrefix);
    if (!match) return;
    priority+=*match;
    if (!dedup
             .insert(std::to_string(int(kind)) + ":" + insert +
                     ((kind == CompletionKind::Function ||
                       kind == CompletionKind::Procedure || kind==CompletionKind::Index || kind==CompletionKind::Trigger)
                          ? ":" + detail
                          : ""))
             .second)
      return;
    if (result.items.size() >= options.maxItems * 8 + 64) {
      // A long list of earlier fuzzy matches must not crowd out a later
      // exact match. Keep the best candidates without growing the buffer.
      std::stable_sort(result.items.begin(), result.items.end(), betterCandidate);
      result.items.resize(options.maxItems);
      result.truncated = true;
    }
    if (replacement.begin == std::size_t(-1))
      replacement = result.replacement;
    if (caret == std::string::npos)
      caret = insert.size();
    result.items.push_back({std::move(label), std::move(insert),
                            std::move(detail), kind, replacement, caret,
                            selection, priority, std::string(comment)});
  }
  bool opaqueAtCursor(const Token &t) const {
    if (t.kind != TokenKind::String && t.kind != TokenKind::BinaryLiteral && t.kind != TokenKind::Comment)
      return false;
    if (t.range.begin < cursor && cursor < t.range.end)
      return true;
    return t.kind == TokenKind::Comment && t.range.begin < cursor &&
           cursor == t.range.end && source.compare(t.range.begin, 2, "/*") != 0;
  }
  static bool wordAt(const std::vector<Token> &list,std::size_t i,std::string_view spelling) {
    return i<list.size() && list[i].kind==TokenKind::Word && fold(list[i].value)==spelling;
  }
  static bool isSymbol(const Token &token,std::string_view spelling) {
    return token.kind==TokenKind::Symbol && token.value==spelling;
  }
  std::optional<std::size_t> triggerKeyword(const std::vector<Token> &list,std::size_t start) const {
    if ((dialect!=Dialect::SQLite && (!mysql(dialect) || dialect==Dialect::TiDB)) ||
        !wordAt(list,start,"CREATE")) return {};
    auto i=start+1;
    if (dialect==Dialect::SQLite && (wordAt(list,i,"TEMP") || wordAt(list,i,"TEMPORARY"))) ++i;
    if (dialect==Dialect::MariaDB && wordAt(list,i,"OR") && wordAt(list,i+1,"REPLACE")) i+=2;
    if (mysql(dialect) && wordAt(list,i,"DEFINER")) {
      // The ordinary parser validates the account specification. Here we
      // only locate the trigger introducer inside its bounded header.
      for (++i;i<list.size() && i-start<=12 && !isSymbol(list[i],";");++i)
        if (wordAt(list,i,"TRIGGER")) return i;
      return {};
    }
    if (wordAt(list,i,"TRIGGER")) return i;
    return {};
  }
  std::size_t triggerTerminator(const std::vector<Token> &list,std::size_t at) {
    std::size_t blocks=0,cases=0;
    for (;at<list.size();++at) {
      if ((at&63u)==0) stop();
      const auto &token=list[at];
      if (token.kind==TokenKind::End || (isSymbol(token,";") && !blocks)) break;
      if (wordAt(list,at,"BEGIN")) ++blocks;
      else if (wordAt(list,at,"CASE")) ++cases;
      else if (wordAt(list,at,"END")) {
        if (wordAt(list,at+1,"CASE")) {
          if (cases) --cases;
          ++at;
        } else if (wordAt(list,at+1,"IF") || wordAt(list,at+1,"LOOP") ||
                   wordAt(list,at+1,"WHILE") || wordAt(list,at+1,"REPEAT")) {
          ++at;
        } else if (cases) --cases;
        else if (blocks) --blocks;
      }
    }
    return at;
  }
  bool plainPreludeRead(const std::vector<Token> &list, std::size_t begin, std::size_t end) {
    if (!wordAt(list, begin, "SELECT")) return false;
    for (auto i = begin + 1; i < end; ++i) {
      if ((i & 63u) == 0) stop();
      const auto &token = list[i];
      // Calls, nested statements, assignments and dialect-specific clauses
      // still go through the script observer and its ordinary work budget.
      if (token.kind == TokenKind::Variable || token.kind == TokenKind::Parameter || isSymbol(token, "(") ||
          isSymbol(token, ":=") || isSymbol(token, ":")) return false;
      if (token.kind != TokenKind::Word) continue;
      const auto word = fold(token.value);
      if (word == "INTO" || word == "FOR" || word == "LOCK" || word == "WITH" ||
          word == "SET" || word == "USE" || word == "CALL" || word == "EXEC" ||
          word == "EXECUTE" || word == "BEGIN" || word == "DECLARE" ||
          word == "CREATE" || word == "DROP" || word == "ALTER" || word == "TRUNCATE" ||
          word == "INSERT" || word == "UPDATE" || word == "DELETE" || word == "MERGE" ||
          (word == "AS" && wordAt(list, i + 1, "OF"))) return false;
    }
    return true;
  }
  std::size_t sqlServerImplicitPrelude(const std::string &normalized, const std::vector<Token> &tokens,
                                      std::size_t first, LanguageOptions language) {
    // Only the statement at the cursor can need recovery. Let the SQL Server
    // parser separate its prefix so an INSERT source or a subquery stays intact.
    const auto begin = tokens[first].range.begin;
    std::size_t depth = 0;
    bool candidate = false;
    for (auto i = first + 1; i < tokens.size() && tokens[i].range.end <= cursor; ++i) {
      if ((i & 63u) == 0) stop();
      if (isSymbol(tokens[i], "(")) ++depth;
      else if (isSymbol(tokens[i], ")") && depth) --depth;
      else if (!depth && sqlServerImplicitStatementStart(tokens[i])) {
        candidate = true;
        break;
      }
    }
    if (!candidate) return begin;
    language.limits.statements = std::min<std::size_t>(language.limits.statements, 256);
    Compilation prefix(dialect, normalized.substr(begin, cursor - begin), std::move(language), "<completion prefix>");
    lex(prefix);
    if (!prefix.diagnostics.empty()) return begin;
    createParser(prefix)->parse();
    auto next = tokens.begin() + first + 1;
    auto boundary = begin;
    for (const auto &statement : prefix.statements) {
      const auto parsedEnd = begin + statement.range.end;
      next = std::lower_bound(next, tokens.end(), parsedEnd, [](const Token &token, std::size_t at) {
        return token.range.begin < at;
      });
      if (next == tokens.end() || next->range.end > cursor || !sqlServerImplicitStatementStart(*next)) break;
      boundary = next->range.begin;
    }
    return boundary;
  }
  void scriptPrelude() {
    // Keep byte coordinates unchanged: hide complete neighbouring statements
    // in this private analysis copy, and retain their declarations in an
    // operation-local catalog. Nothing here edits or executes the editor SQL.
    std::vector<Diagnostic> errors;
    std::vector<std::size_t> separators;
    auto normalized = normalizeConversionScript(dialect, source, options.language,
                                                 errors, &separators);
    if (!errors.empty()) {
      // A T-SQL double quote can still be an identifier or a string. Recover
      // the preceding settings before deciding how to complete that token.
      if (dialect != Dialect::SQLServer || errors.size() != 1) return;
      const auto &error = errors.front();
      if (error.message != "unterminated quoted token" || error.range.end != source.size() ||
          error.range.begin >= cursor || source[error.range.begin] != '"') return;
      errors.clear();
      normalized = normalizeConversionScript(dialect, source + '"', options.language, errors, &separators);
      if (!errors.empty()) return;
    }
    Compilation lexed(dialect, normalized, options.language,
                      "<completion script>");
    lex(lexed, true, true);
    if (!lexed.diagnostics.empty())
      return;
    std::vector<Token> significant;
    for (const auto &t : lexed.tokens)
      if (t.kind != TokenKind::Comment)
        significant.push_back(t);
    auto context = std::make_unique<ScriptContext>(dialect, catalog, names);
    auto preludeLanguage = options.language;
    std::size_t keepBegin = 0, keepEnd = normalized.size(), count = 0;
    bool inherited = false;
    const auto chargeStatement = [&] {
      if (++count > std::min<std::size_t>(options.language.limits.statements, 256))
        throw CompilationAborted{};
    };
    auto batch = separators.begin();
    std::size_t scannedBatch = 0;
    for (std::size_t i = 0;
         i < significant.size() && significant[i].kind != TokenKind::End;) {
      stop();
      const auto tokenStart = significant[i].range.begin;
      if (dialect == Dialect::SQLServer)
        while (batch != separators.end() && *batch <= tokenStart && *batch < cursor) {
          context->sqlServerBatchBoundary();
          ++batch;
        }
      if (tokenStart >= cursor)
        break;
      if (isSymbol(significant[i], ";")) {
        keepBegin = significant[i++].range.end;
        continue;
      }
      const auto begin = significant[i].range.begin;
      const bool isRoutine = isRoutineStart({dialect, preludeLanguage.extension}, significant, i);
      if (dialect == Dialect::SQLServer && begin >= scannedBatch) {
        scannedBatch = batch == separators.end() ? normalized.size() : *batch;
        if (!isRoutine && sqlServerControlSyntax(significant, i, scannedBatch, preludeLanguage)) {
          if (cursor <= scannedBatch) {
            keepBegin = begin;
            keepEnd = scannedBatch;
            sqlServerControlBatch = true;
            break;
          }
          chargeStatement();
          context->invalidate();
          inherited = true;
          keepBegin = scannedBatch;
          while (i < significant.size() && significant[i].range.begin < scannedBatch) ++i;
          continue;
        }
      }
      std::size_t end = begin;
      if (isRoutine) {
        chargeStatement();
        auto previous = parseRoutineForCompletion(dialect, normalized.substr(begin), preludeLanguage);
        if (previous.ast.origin.end == 0)
          break;
        end = begin + previous.ast.origin.end;
        if (end > cursor || (end == cursor && normalized[end - 1] != ';')) {
          keepEnd = end;
          break;
        }
        if (previous.ok())
          previous = compileRoutinePrefix(dialect, normalized.substr(begin),
                                          preludeLanguage, context.get(), context->namesAtStatement(names));
        if (previous.ok()) {
          if (context->observe(previous))
            break;
        }
      } else {
        const auto trigger=triggerKeyword(significant,i);
        const bool packageDialect = dialect == Dialect::Oracle || preludeLanguage.extension == SqlExtension::EdbAdvancedServer;
        auto next = packageDialect ? statementEndIndex({dialect, preludeLanguage.extension}, significant, i)
                   : trigger ? triggerTerminator(significant, *trigger + 1) : i;
        while (next < significant.size() &&
               significant[next].kind != TokenKind::End &&
               !isSymbol(significant[next], ";"))
          ++next;
        end = next < significant.size() ? significant[next].range.end
                                        : normalized.size();
        const bool active = end > cursor || next >= significant.size() || significant[next].kind == TokenKind::End;
        if (active) {
          keepEnd = end;
          if (dialect != Dialect::SQLServer) break;
          end = sqlServerImplicitPrelude(normalized, significant, i, preludeLanguage);
          if (end == begin) break;
        } else if (plainPreludeRead(significant, i, next)) {
          keepBegin = end;
          i = next + 1;
          continue;
        }
        chargeStatement();
        auto previous = compile(dialect, normalized.substr(begin, end - begin),
                                preludeLanguage, context.get(), context->namesAtStatement(names));
        if (dialect == Dialect::SQLServer)
          for (std::size_t root = 1; root < previous->statements.size(); ++root) chargeStatement();
        if (previous->ok()) {
          for (auto root : previous->model.roots) {
            const auto &statement = previous->model.at(root - 1);
            if (dialect == Dialect::TiDB) rememberTiDbHistory(statement);
            if (context->observe(previous->model, root)) {
              context->invalidate();
              break;
            }
          }
          context->applyLanguageOptions(preludeLanguage);
        } else {
          // An unrecognized command may change schemas/session state. Do not
          // expose stale catalog suggestions past that uncertainty.
          context->invalidate();
        }
        if (active) {
          inherited = true;
          keepBegin = end;
          break;
        }
      }
      inherited = true;
      keepBegin = end;
      while (i < significant.size() && significant[i].range.begin < end)
        ++i;
    }
    if (dialect == Dialect::SQLServer)
      while (batch != separators.end() && *batch < cursor) {
        context->sqlServerBatchBoundary();
        ++batch;
      }
    if (keepBegin > cursor || keepEnd < cursor)
      return;
    auto mask = [&](std::size_t begin, std::size_t end) {
      for (auto i = begin; i < end; ++i)
        if (normalized[i] != '\n' && normalized[i] != '\r')
          normalized[i] = ' ';
    };
    mask(0, keepBegin);
    mask(keepEnd, normalized.size());
    normalized.resize(source.size());
    clientSeparators = std::move(separators);
    source = std::move(normalized);
    context->applyLanguageOptions(options.language);
    names = context->namesAtStatement(std::move(names));
    if (inherited) {
      declarations = std::move(context);
      catalog = declarations.get();
    }
  }
  void rememberTiDbHistory(const ModelStatement &statement) {
    if (!statement.ddl || (statement.kind != StatementKind::Drop && statement.kind != StatementKind::Truncate))
      return;
    const auto &ddl = *statement.ddl;
    const bool database = ddl.object == ObjectKind::Database || ddl.object == ObjectKind::Schema;
    if (!database && ddl.object != ObjectKind::Table) return;
    const auto remember = [&](const auto &name) {
      if (!name.empty() && tiDbHistory.size() < 512)
        tiDbHistory.push_back({name, statement.context.database, database,
                               statement.kind == StatementKind::Truncate});
    };
    if (ddl.names.empty()) remember(ddl.name);
    else for (const auto &name : ddl.names) remember(name);
  }

  void tiDbHistoricalNames(TiDbRecoveryAction action) {
    using Action = TiDbRecoveryAction;
    if (parameterPrefix || qualifier.size() > 1) return;
    const bool database = action == Action::FlashbackDatabase;
    for (const auto &item : tiDbHistory) {
      stop();
      if (item.databaseObject != database || (item.truncated && action == Action::RecoverTable)) continue;
      const auto &name = item.name.back();
      const auto &owner = item.name.size() == 2 ? item.name.front() : item.database;
      const auto description = item.truncated ? "earlier TRUNCATE in this script" : "earlier DROP in this script";
      const auto kind = database ? CompletionKind::Database : CompletionKind::Table;
      if (qualifier.empty()) {
        if (database || owner.empty() || fold(owner) == fold(names.database)) {
          add(name, spelling(name, quotedPrefix), description, kind, 150);
        } else if (!quotedPrefix) {
          add(owner + "." + name, spelling(owner) + "." + spelling(name), description, kind, 145);
        }
      } else if (!database && fold(qualifier.front()) == fold(owner)) {
        add(name, spelling(name, quotedPrefix), description, kind, 150);
      }
    }
  }

  bool mysqlPreparedLiterals() const {
    return allowEmbeddedSql && mysql(dialect);
  }
  bool preparedSourcePrefix(const std::vector<Token> &list, std::size_t at) const {
    return at >= 3 && wordAt(list, at-3, "PREPARE") && ident(list[at-2]) &&
           wordAt(list, at-1, "FROM");
  }
  bool tiDbAdvisorSource(const std::vector<Token> &list, std::size_t offset) const {
    if (!allowEmbeddedSql || routineHeader ||
        featureStatus(dialect, options.language, SqlFeature::TiDbIndexAdvisor) != FeatureStatus::Available)
      return false;
    const auto pos = std::lower_bound(list.begin(), list.end(), offset,
        [](const Token &token, std::size_t at) { return token.range.begin < at; });
    const auto index = std::size_t(pos - list.begin());
    return index >= 4 && (index == 4 || isSymbol(list[index - 5], ";")) &&
           wordAt(list, index - 4, "RECOMMEND") && wordAt(list, index - 3, "INDEX") &&
           wordAt(list, index - 2, "RUN") && wordAt(list, index - 1, "FOR");
  }
  bool trinoImmediateSource(const std::vector<Token> &list, const Token &literal) const {
    if (!allowEmbeddedSql || literal.kind != TokenKind::String || dialect != Dialect::Trino ||
        featureStatus(dialect, options.language, SqlFeature::TrinoExecuteImmediate) != FeatureStatus::Available)
      return false;
    const auto position = std::lower_bound(list.begin(), list.end(), literal.range.begin,
        [](const Token &token, std::size_t offset) { return token.range.begin < offset; });
    const auto index = std::size_t(position - list.begin());
    return index >= 2 && wordAt(list, index - 2, "EXECUTE") && wordAt(list, index - 1, "IMMEDIATE");
  }
  bool preparedSource(const std::vector<Token> &list, const Token &literal) {
    if (!mysqlPreparedLiterals() || literal.kind != TokenKind::String)
      return false;
    const auto pos = std::lower_bound(list.begin(), list.end(), literal.range.begin,
        [](const Token &token, std::size_t at) { return token.range.begin < at; });
    const auto index = std::size_t(pos - list.begin());
    if (pos == list.end() || !preparedSourcePrefix(list, index)) return false;
    if (!routineHeader)
      return index == 3 &&
             (list.size() == 4 || (list.size() == 5 && isSymbol(list.back(), ";")));
    RoutineCompletionSite site;
    site.offset = literal.range.begin;
    parseRoutineForCompletion(dialect, source, options.language, &site);
    return site.preparedSqlLiteral;
  }
  bool routineDynamicPrefix(const std::vector<Token> &list, std::size_t at) const {
    if (!allowEmbeddedSql || !routineHeader ||
        !(dialect == Dialect::Oracle || dialect == Dialect::Firebird ||
          (dialect == Dialect::PostgreSQL && base)))
      return false;
    auto preceding = std::lower_bound(list.begin(), list.end(), at,
        [](const Token &token, std::size_t offset) { return token.range.begin < offset; });
    const auto previousWord = [&](std::string_view word) {
      while (preceding != list.begin()) {
        --preceding;
        if (preceding->kind != TokenKind::Comment)
          return preceding->kind == TokenKind::Word && fold(preceding->value) == word;
      }
      return false;
    };
    if (dialect == Dialect::Firebird) {
      if (preceding != list.begin() && isSymbol(*(preceding - 1), "(")) --preceding;
      return previousWord("STATEMENT") && previousWord("EXECUTE");
    }
    if (dialect == Dialect::Oracle) {
      const auto saved = preceding;
      if (previousWord("FOR")) return true;
      preceding = saved;
      if (!previousWord("IMMEDIATE")) return false;
    }
    return previousWord("EXECUTE");
  }
  enum class TsqlLiteralContext { None, Execute, SpExecuteSql };
  TsqlLiteralContext sqlServerDynamicPrefix(const std::vector<Token> &list, std::size_t at) const {
    if (!allowEmbeddedSql || dialect != Dialect::SQLServer) return TsqlLiteralContext::None;
    const auto preceding = std::lower_bound(list.begin(), list.end(), at,
        [](const Token &token, std::size_t offset) { return token.range.begin < offset; });
    auto index = std::size_t(preceding - list.begin());
    if (index >= 2 && isSymbol(list[index - 1], "(") &&
        (wordAt(list, index - 2, "EXEC") || wordAt(list, index - 2, "EXECUTE")))
      return TsqlLiteralContext::Execute;
    if (index >= 2 && isSymbol(list[index - 1], "=") && list[index - 2].kind == TokenKind::Parameter)
      index -= 2;
    if (index && ident(list[index - 1]) && fold(list[index - 1].value) == "SP_EXECUTESQL")
      return TsqlLiteralContext::SpExecuteSql;
    return TsqlLiteralContext::None;
  }
  void completeSqlServerDynamicSource(const std::vector<Token> &list, const Token &literal) {
    if (literal.kind != TokenKind::String ||
        sqlServerDynamicPrefix(list, literal.range.begin) == TsqlLiteralContext::None) return;
    NameCompletionProbe site{literal.range.begin};
    if (routineHeader) {
      const auto body = compileRoutineForCompletion(dialect, source, options.language, catalog,
                                                    names, literal.range.begin, nullptr, &site, sqlServerControlBatch);
      if (body.ast.function) return;
    } else {
      compileWithNameCompletion(dialect, source, options.language, catalog, names, site);
    }
    if (!site.sqlServerDynamicLiteral) return;
    completeSqlLiteral(literal, &site);
  }
  bool quoteCollision(SourceRange contents, SourceRange replacement,
                      std::string_view insertion, std::string_view delimiter) const {
    if (delimiter.empty() || replacement.begin < contents.begin || replacement.end > contents.end)
      return false;
    const auto overlap = delimiter.size() - 1;
    const auto left = replacement.begin - std::min(overlap, replacement.begin - contents.begin);
    const auto right = replacement.end + std::min(overlap, contents.end - replacement.end);
    std::string edited = source.substr(left, replacement.begin - left);
    edited += insertion;
    edited.append(source, replacement.end, right - replacement.end);
    return edited.find(delimiter) != std::string::npos;
  }
  void completeRoutineDynamicSource(const std::vector<Token> &list, const Token &literal) {
    if (literal.kind != TokenKind::String || !routineDynamicPrefix(list, literal.range.begin)) return;
    RoutineCompletionSite site;
    site.offset = literal.range.begin;
    parseRoutineForCompletion(dialect, source + missingBodyDelimiter, options.language, &site);
    if (!site.dynamicSqlLiteral) return;
    completeSqlLiteral(literal);
  }
  void completeSqlLiteral(const Token &literal, NameCompletionProbe *embeddedScope = nullptr) {
    const auto map = SqlLiteralMap::create(dialect, options.language, source, literal.range,
                                          literal.value.size(), [&] { stop(); });
    if (!map) return;
    const auto decodedCursor = map->decodedOffset(cursor);
    if (!decodedCursor) return;
    auto payloadOptions = options;
    payloadOptions.snippets = false;
    auto payloadNames = names;
    payloadNames.clearLocalSymbols();
    payloadNames.sqlServerTables.reset();
    payloadNames.sqlServerTablesComplete = false;
    payloadNames.sqlServerScalars.reset();
    payloadNames.sqlServerScalarsComplete = false;
    payloadNames.environment = SemanticEnvironment::Sql;
    if (embeddedScope && embeddedScope->sqlServerDynamicDatabase &&
        key(payloadNames.database) != key(*embeddedScope->sqlServerDynamicDatabase)) {
      payloadNames.database = *embeddedScope->sqlServerDynamicDatabase;
      payloadNames.schema.clear();
      payloadNames.routines.clear();
    }
    if (embeddedScope) {
      bindSqlServerDynamicLocals(payloadNames, embeddedScope->sqlServerDynamicParameters, catalog);
      payloadNames.sqlServerScalars.reset();
      for (const auto &parameter : embeddedScope->sqlServerDynamicParameters) {
        stop();
        if (parameter.readOnly) continue;
        auto id = static_cast<std::uint32_t>(payloadNames.locals.size() + 1);
        const auto valueType = parameter.type ? valueCategory(*parameter.type) : ValueType::Unknown;
        payloadNames.locals.push_back({{parameter.name}, id, valueType, parameter.type});
      }
    }
    Completer payloadCompleter(dialect, literal.value, *decodedCursor, catalog, std::move(payloadNames),
                               std::move(payloadOptions), false);
    if (embeddedScope)
      payloadCompleter.embeddedSqlParameters = std::move(embeddedScope->sqlServerDynamicParameters);
    auto nested = payloadCompleter.run();
    auto remap = [&](SourceRange &range) {
      const auto original = map->sourceRange(range);
      if (!original) return false;
      range = *original;
      return true;
    };
    for (auto &diagnostic : nested.diagnostics)
      if (!remap(diagnostic.range)) diagnostic.range = {cursor, cursor};
    if (!remap(nested.replacement)) nested.replacement = {cursor, cursor};
    nested.items.erase(std::remove_if(nested.items.begin(), nested.items.end(),
        [&](CompletionItem &item) {
          stop();
          if (!remap(item.replacement)) return true;
          if (item.cursor > item.insertText.size() ||
              item.selection > item.insertText.size() - item.cursor) return true;
          const auto selectionEnd = item.cursor + item.selection;
          std::string encoded;
          const std::string_view insertion = item.insertText;
          map->appendEncoded(encoded, insertion.substr(0, item.cursor));
          const auto caret = encoded.size();
          map->appendEncoded(encoded, insertion.substr(item.cursor, item.selection));
          item.selection = encoded.size() - caret;
          item.cursor = caret;
          map->appendEncoded(encoded, insertion.substr(selectionEnd));
          if (quoteCollision(map->contents(), item.replacement, encoded, map->closingDelimiter()) ||
              quoteCollision({base, base + code.size()}, item.replacement, encoded, bodyDelimiter))
            return true;
          item.insertText = std::move(encoded);
          return false;
        }), nested.items.end());
    result = std::move(nested);
  }
  bool duckDbNameListAt(const std::vector<Token> &significant, std::size_t offset) const {
    auto i = std::size_t(std::lower_bound(significant.begin(), significant.end(), offset,
        [](const Token &token, std::size_t at) { return token.range.begin < at; }) - significant.begin());
    while (i >= 2 && isSymbol(significant[i - 1], ",") &&
           significant[i - 2].kind == TokenKind::String)
      i -= 2;
    if (i < 3 || !isSymbol(significant[i - 1], "[") || !isSymbol(significant[i - 2], "("))
      return false;
    i -= 2;
    while (i > 1 && isSymbol(significant[i - 1], "(")) --i;
    return wordAt(significant, i - 1, "COLUMNS") &&
        (i < 2 || !isSymbol(significant[i - 2], "."));
  }
  bool scan() {
    if (source.size() > options.language.limits.sourceBytes) {
      result.diagnostics.push_back({DiagnosticCode::ResourceLimit,
                                    {},
                                    "completion source limit exceeded"});
      return false;
    }
    if (cursor > source.size() ||
        (cursor < source.size() &&
         (static_cast<unsigned char>(source[cursor]) & 0xc0) == 0x80)) {
      result.diagnostics.push_back(
          {DiagnosticCode::InvalidEncoding,
           {cursor, cursor},
           "completion cursor must be on a UTF-8 boundary"});
      return false;
    }
    scriptPrelude();
    Compilation outer(dialect, source, options.language, "<completion>");
    lex(outer, true, true);
    std::vector<Token> significant;
    for (const auto &t : outer.tokens)
      if (t.kind != TokenKind::Comment && t.kind != TokenKind::End)
        significant.push_back(t);
    const bool routineBodies = hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::RoutineSqlBody);
    routineHeader = routineBodies &&
        (sqlServerControlBatch || isRoutineStart({dialect, options.language.extension}, significant));
    const bool damengTrigger = routineHeader && options.language.extension == SqlExtension::Dameng &&
        (wordAt(significant, 1, "TRIGGER") || (wordAt(significant, 1, "OR") &&
         wordAt(significant, 2, "REPLACE") && wordAt(significant, 3, "TRIGGER")));
    if (mysqlPreparedLiterals() && recoverLiteral &&
        preparedSourcePrefix(significant, significant.size())) {
      for (const auto &d : outer.diagnostics) {
        const auto at = d.range.begin;
        if (d.message == "unterminated quoted token" && at < cursor &&
            d.range.end == source.size() &&
            (source[at] == '\'' || (source[at] == '"' && !options.language.mysqlAnsiIdentifiers()))) {
          auto closed = source;
          closed += source[at];
          result = Completer(dialect, std::move(closed), cursor, catalog, names,
                             options, true, false).run();
          return false;
        }
      }
    }
    if (dialect == Dialect::SQLServer && recoverLiteral) {
      for (const auto &d : outer.diagnostics) {
        const auto at = d.range.begin;
        if (at >= cursor || d.range.end != source.size() || d.message != "unterminated quoted token")
          continue;
        const auto context = sqlServerDynamicPrefix(significant, at);
        if (context == TsqlLiteralContext::None) continue;
        const auto opening = source[at];
        if (opening != '\'' && opening != 'N' && opening != 'n') continue;
        auto closed = source + (context == TsqlLiteralContext::Execute ? "')" : "'");
        result = Completer(dialect, std::move(closed), cursor, catalog, names,
                           options, true, false).run();
        return false;
      }
    }
    if ((dialect == Dialect::Oracle || dialect == Dialect::Firebird) && recoverLiteral) {
      for (const auto &d : outer.diagnostics) {
        const auto at = d.range.begin;
        if (at >= cursor || d.range.end != source.size() || !routineDynamicPrefix(significant, at))
          continue;
        const bool alternative = d.message == "unterminated alternative string";
        if (!alternative && (d.message != "unterminated quoted token" || source[at] != '\''))
          continue;
        auto closed = source;
        if (alternative) closed += oracleAlternativeQuoteCloser(source[at + 2]);
        closed += '\'';
        result = Completer(dialect, std::move(closed), cursor, catalog, names,
                           options, true, false).run();
        return false;
      }
    }
    if (options.language.extension == SqlExtension::DuckDb)
      for (const auto &diagnostic : outer.diagnostics) {
        const auto at = diagnostic.range.begin;
        if (diagnostic.message == "unterminated quoted token" && at < cursor &&
            source[at] == '\'' && duckDbNameListAt(significant, at)) {
          duckDbColumnLiteral = diagnostic.range;
          break;
        }
      }
    code = source;
    if (dialect == Dialect::PostgreSQL && routineBodies) {
      // An unfinished dollar body is lexically opaque to the outer SQL
      // parser. Recover it only at a routine or DO body boundary, and
      // keep ordinary strings and comments inside the body opaque.
      for (const auto &diagnostic : outer.diagnostics) {
        const auto start = diagnostic.range.begin;
        if (diagnostic.message != "unterminated dollar string" || start >= cursor)
          continue;
        const auto beforeBody = std::lower_bound(significant.begin(), significant.end(), start,
            [](const Token &token, std::size_t at) { return token.range.begin < at; });
        const auto headerEnd = std::size_t(beforeBody - significant.begin());
        auto headerStart = headerEnd;
        while (headerStart && !isSymbol(significant[headerStart - 1], ";")) --headerStart;
        if (!isRoutineStart({dialect, options.language.extension}, significant, headerStart)) continue;
        const auto headerSize = headerEnd - headerStart;
        const bool routineBody = headerSize && wordAt(significant, headerEnd - 1, "AS");
        const bool doBlock = wordAt(significant, headerStart, "DO") &&
            (headerSize == 1 || (headerSize == 3 && wordAt(significant, headerStart + 1, "LANGUAGE")));
        if (!routineBody && !doBlock) continue;
        const auto tagEnd = source.find('$', start + 1);
        if (tagEnd == std::string::npos || tagEnd >= cursor)
          continue;
        auto delimiter = source.substr(start, tagEnd - start + 1);
        if (headerStart) {
          if (!recoverLiteral) continue;
          result = Completer(dialect, source + delimiter, cursor, catalog, names,
                             options, true, false).run();
          return false;
        }
        missingBodyDelimiter = std::move(delimiter);
        bodyDelimiter = missingBodyDelimiter;
        base = tagEnd + 1;
        code = source.substr(base);
        break;
      }
    }
    for (const auto &t : outer.tokens)
      if (opaqueAtCursor(t)) {
        if (options.language.extension == SqlExtension::DuckDb && t.kind == TokenKind::String &&
            source[t.range.begin] == '\'' && duckDbNameListAt(significant, t.range.begin)) {
          duckDbColumnLiteral = t.range;
          break;
        }
        if (preparedSource(significant, t) || trinoImmediateSource(significant, t) ||
            (t.kind == TokenKind::String && tiDbAdvisorSource(significant, t.range.begin))) {
          result.suppressed = true;
          completeSqlLiteral(t);
          return false;
        }
        if (dialect == Dialect::PostgreSQL && routineHeader &&
            t.kind == TokenKind::String && source[t.range.begin] == '$') {
          auto tagEnd = source.find('$', t.range.begin + 1);
          if (tagEnd == std::string::npos)
            break;
          bodyDelimiter = source.substr(t.range.begin, tagEnd - t.range.begin + 1);
          base = tagEnd + 1;
          const auto end = t.range.end - bodyDelimiter.size();
          if (cursor < base || cursor > end) {
            result.suppressed = true;
            return false;
          }
          code = source.substr(base, end - base);
          break;
        }
        result.suppressed = true;
        if (dialect == Dialect::Oracle || dialect == Dialect::Firebird)
          completeRoutineDynamicSource(significant, t);
        else if (dialect == Dialect::SQLServer) completeSqlServerDynamicSource(significant, t);
        return false;
      }
    std::unique_ptr<Compilation> embedded;
    if (base) {
      embedded = std::make_unique<Compilation>(dialect, code, options.language, "<completion code>");
      lex(*embedded, true, true);
    }
    auto &lexed = embedded ? *embedded : outer;
    tokens = std::move(lexed.tokens);
    if (base)
      for (auto &token : tokens) {
        token.range.begin += base;
        token.range.end += base;
      }
    result.replacement = duckDbColumnLiteral.value_or(SourceRange{cursor, cursor});
    for (const auto &t : tokens) {
      if (t.range.begin > cursor || t.range.end < cursor ||
          (t.range.begin == cursor && t.kind != TokenKind::Identifier))
        continue;
      if (duckDbColumnLiteral && t.range.begin == duckDbColumnLiteral->begin) break;
      if (opaqueAtCursor(t) ||
          (t.kind == TokenKind::Number && t.range.begin < cursor)) {
        result.suppressed = true;
        if (base) completeRoutineDynamicSource(tokens, t);
        return false;
      }
      if (damengTrigger && isSymbol(t, ":") && t.range.end == cursor) {
        result.replacement = t.range;
        parameterPrefix = true;
        break;
      }
      if (ident(t) || t.kind == TokenKind::Parameter ||
          t.kind == TokenKind::Variable || (mysql(dialect) && isSymbol(t, "@"))) {
        result.replacement = t.range;
        quotedPrefix = t.kind == TokenKind::Identifier;
        parameterPrefix = t.kind == TokenKind::Parameter;
        break;
      }
    }
    // An unfinished identifier quote is intentionally recoverable; strings and
    // comments remain opaque, including their unfinished forms.
    for (const auto &d : lexed.diagnostics) {
      const auto at = base + d.range.begin;
      if (duckDbColumnLiteral && at == duckDbColumnLiteral->begin) continue;
      if (at >= cursor)
        continue;
      const auto ch = source[at];
      if (recoverLiteral && d.message == "unterminated quoted token" && d.range.end == code.size() &&
          (ch == '\'' || (ch == '"' && !options.language.mysqlAnsiIdentifiers())) && tiDbAdvisorSource(significant, at)) {
        auto closed = source;
        closed.insert(base + code.size(), 1, ch);
        result = Completer(dialect, std::move(closed), cursor, catalog, names, options, true, false).run();
        return false;
      }
      if (recoverLiteral && d.message == "unterminated quoted token" &&
          d.range.end == code.size() && routineDynamicPrefix(tokens, at) &&
          (ch == '\'' ||
           ((ch == 'E' || ch == 'e') && at + 1 < source.size() && source[at + 1] == '\''))) {
        auto closed = source;
        closed.insert(base + code.size(), 1, '\'');
        result = Completer(dialect, std::move(closed), cursor, catalog, names,
                           options, true, false).run();
        return false;
      }
      const bool identifierQuote =
          (ch == '`' && (mysql(dialect) || dialect == Dialect::SQLite)) ||
          (ch == '"' && (dialect == Dialect::SQLServer ? options.language.tsqlQuotedIdentifier()
                                                      : !mysql(dialect) || options.language.mysqlAnsiIdentifiers())) ||
          (ch == '[' &&
           (dialect == Dialect::SQLServer || dialect == Dialect::SQLite));
      if (identifierQuote) {
        quotedPrefix = true;
        result.replacement = {at, base + code.size()};
        break;
      }
      if (dialect == Dialect::PostgreSQL && routineHeader && ch == '$' &&
          at + 1 == cursor && d.message != "unterminated dollar string")
        continue;
      if (ch == '\'' || ch == '"' || ch == '$' ||
          (at + 1 < source.size() && source[at + 1] == '\'' &&
           (ch == 'q' || ch == 'Q' || ch == 'n' || ch == 'N' || ch == 'e' ||
            ch == 'E')) ||
          source.compare(at, 2, "/*") == 0 ||
          source.compare(at, 2, "--") == 0 || ch == '#') {
        result.suppressed = true;
        return false;
      }
      if (d.code == DiagnosticCode::InvalidEncoding) {
        result.diagnostics.push_back(d);
        return false;
      }
    }
    if (result.replacement.begin == cursor) {
      auto begin = cursor;
      while (begin > base &&
             wordByte(static_cast<unsigned char>(source[begin - 1])))
        --begin;
      auto end = cursor;
      while (end < base + code.size() &&
             wordByte(static_cast<unsigned char>(source[end])))
        ++end;
      if (dialect == Dialect::SQLServer && begin > base && source[begin - 1] == '@') {
        --begin;
        parameterPrefix = true;
      }
      result.replacement = {begin, end};
    }
    prefix = source.substr(result.replacement.begin,
                           cursor - result.replacement.begin);
    if ((quotedPrefix || duckDbColumnLiteral) && !prefix.empty()) {
      const char close = prefix[0] == '[' ? ']' : prefix[0];
      prefix.erase(0, 1);
      std::string unescaped;
      for (std::size_t i = 0; i < prefix.size(); ++i) {
        unescaped += prefix[i];
        if (prefix[i] == close && i + 1 < prefix.size() &&
            prefix[i + 1] == close)
          ++i;
      }
      prefix = std::move(unescaped);
      if (quotedPrefix && !prefix.empty() && prefix.back() == close)
        prefix.pop_back();
    }
    for (const auto &t : tokens)
      if (t.kind != TokenKind::Comment && t.kind != TokenKind::End &&
          t.range.end <= result.replacement.begin)
        before.push_back(t);
    if (!before.empty() && before.back().value == ".") {
      auto i = before.size() - 1;
      while (i > 0 && (ident(before[i - 1]) ||
          (options.language.extension == SqlExtension::Dameng &&
           before[i - 1].kind == TokenKind::Parameter && !before[i - 1].value.empty() &&
           before[i - 1].value.front() == ':'))) {
        qualifier.insert(qualifier.begin(), canonical(before[i - 1]));
        if (i < 2 || before[i - 2].value != ".")
          break;
        i -= 2;
      }
    }
    return true;
  }
  std::optional<std::size_t> openColumnList(bool allowQualified = false) const {
    if (parameterPrefix || (!allowQualified && !qualifier.empty()) || before.empty()) return {};
    auto i = before.size() - 2 * qualifier.size();
    while (i >= 2 && before[i - 1].kind == TokenKind::Symbol &&
           before[i - 1].value == "," && ident(before[i - 2]))
      i -= 2;
    if (i && before[i - 1].kind == TokenKind::Symbol && before[i - 1].value == "(")
      return i - 1;
    return {};
  }
  bool joinColumnSlot() const {
    const auto open = openColumnList();
    return open && *open && before[*open - 1].kind == TokenKind::Word &&
           fold(before[*open - 1].value) == "USING";
  }
  bool unpivotNullOptions() const {
    return dialect==Dialect::Oracle || (dialect==Dialect::PostgreSQL && options.language.calciteExtensions);
  }
  bool unpivotOpenAt(std::size_t open) const {
    return open && isSymbol(before[open],"(") &&
        (wordAt(before,open-1,"UNPIVOT") || (unpivotNullOptions() && open>=3 &&
         wordAt(before,open-3,"UNPIVOT") &&
         (wordAt(before,open-2,"INCLUDE") || wordAt(before,open-2,"EXCLUDE")) &&
         wordAt(before,open-1,"NULLS")));
  }
  std::optional<std::size_t> unpivotNameList(std::size_t end) const {
    if (!end) return {};
    auto i=end-1;
    if (ident(before[i])) return i;
    if (!unpivotNullOptions() || !isSymbol(before[i],")")) return {};
    while (i>1 && ident(before[i-1])) {
      i-=2;
      if (isSymbol(before[i],"(")) return i;
      if (!isSymbol(before[i],",")) break;
    }
    return {};
  }
  bool unpivotHasFor(std::size_t forToken) const {
    const auto measures=unpivotNameList(forToken);
    return measures && *measures && unpivotOpenAt(*measures-1);
  }
  bool unpivotHasIn(std::size_t inToken) const {
    const auto labels=unpivotNameList(inToken);
    return labels && *labels && wordAt(before,*labels-1,"FOR") && unpivotHasFor(*labels-1);
  }
  std::size_t unpivotInputDepth() {
    if ((!unpivotNullOptions() && dialect!=Dialect::SQLServer) || before.size()<6 ||
        parameterPrefix || !qualifier.empty() ||
        (!isSymbol(before.back(),"(") && !isSymbol(before.back(),","))) return 0;
    const auto open=openColumnList();
    if (!open || !*open) return 0;
    if (wordAt(before,*open-1,"IN") && unpivotHasIn(*open-1)) return 2;
    if (!unpivotNullOptions() || wordAt(before,*open-1,"AS")) return 0;
    const auto outer=openingParenthesis(*open);
    return outer && *outer && wordAt(before,*outer-1,"IN") && unpivotHasIn(*outer-1)?3:0;
  }
  PivotSite pivotCompletionSite() {
    const bool literalBuckets=unpivotNullOptions();
    if ((!literalBuckets && dialect!=Dialect::SQLServer) || parameterPrefix || !qualifier.empty()) return PivotSite::None;
    const auto nearest=openColumnList();
    if (!nearest || !*nearest) return PivotSite::None;
    const auto pivotOpen=[&](auto opening) { return opening && wordAt(before,opening-1,"PIVOT"); };
    const auto end=before.size();
    if (dialect==Dialect::PostgreSQL && wordAt(before,*nearest-1,"FOR")) {
      const auto outer=openingParenthesis(*nearest);
      if (outer && pivotOpen(*outer)) {
        auto slot=*nearest+1;
        for (;slot+1<end && ident(before[slot]) && isSymbol(before[slot+1],",");slot+=2) {
          stop();
          ++pivotAxisWidth;
        }
        if (slot==end) return PivotSite::Axis;
      }
    }
    if (*nearest+1==end && *nearest>=3 && pivotOpen(*nearest-2) &&
        before[*nearest-1].kind==TokenKind::Word) return PivotSite::Argument;
    if (!pivotOpen(*nearest)) return PivotSite::None;
    auto at=*nearest+1;
    if (at==end) return PivotSite::Aggregate;
    if (at+1>=end || before[at].kind!=TokenKind::Word || !isSymbol(before[at+1],"(")) return PivotSite::None;
    at+=2;
    for (;at<end && !isSymbol(before[at],")");++at) {
      if ((at&63u)==0) stop();
      if (!ident(before[at]) && !isSymbol(before[at],".") && !isSymbol(before[at],"*")) return PivotSite::None;
    }
    if (at==end) return PivotSite::None;
    ++at;
    if (literalBuckets && at<end && !wordAt(before,at,"FOR")) {
      if (wordAt(before,at,"AS")) ++at;
      if (at==end || !ident(before[at])) return PivotSite::None;
      ++at;
    }
    if (at==end) return PivotSite::For;
    if (!wordAt(before,at++,"FOR")) return PivotSite::None;
    if (at==end) return PivotSite::Axis;
    if (dialect==Dialect::PostgreSQL && unpivotNameList(end)==at)
      return PivotSite::In;
    return at+1==end && ident(before[at])?PivotSite::In:PivotSite::None;
  }
  std::string pivotCompletionSuffix() {
    if (pivotSite!=PivotSite::Argument && pivotSite!=PivotSite::Axis) return {};
    const auto tail=std::lower_bound(tokens.begin(),tokens.end(),result.replacement.end,
        [](const Token &token,std::size_t at) { return token.range.begin<at; });
    const auto next=std::find_if(tail,tokens.end(),[](const auto &token) { return token.kind!=TokenKind::Comment; });
    if (next!=tokens.end() && next->kind!=TokenKind::End && !isSymbol(*next,";")) return {};
    std::string result=pivotSite==PivotSite::Argument?") FOR nvd_pivot_axis":"";
    if (dialect==Dialect::PostgreSQL) {
      const auto opening=openColumnList();
      if (pivotSite==PivotSite::Axis && opening && *opening && wordAt(before,*opening-1,"FOR"))
        result+=")";
      result+=" IN (";
      if (pivotAxisWidth>1) result+="(";
      for (std::size_t i=0;i<pivotAxisWidth;++i) result+=i?", NULL":"NULL";
      if (pivotAxisWidth>1) result+=")";
      result+=" AS nvd_bucket)) nvd_pivot_result";
    } else {
      result+=unpivotNullOptions()?" IN ('nvd' AS nvd_bucket)) nvd_pivot_result":
                                      " IN ([nvd_bucket])) AS nvd_pivot_result";
    }
    return result;
  }
  bool sqlServerNamedWindowCompletion() const {
    return featureStatus(dialect, options.language, SqlFeature::SqlServerNamedWindows) == FeatureStatus::Available;
  }
  bool namedWindowCompletion() const {
    return dialect == Dialect::PostgreSQL || dialect == Dialect::SQLite || dialect == Dialect::H2 ||
           dialect == Dialect::Firebird || dialect == Dialect::Kylin || (dialect == Dialect::Trino && options.language.extension != SqlExtension::PrestoSql) ||
           mysql(dialect) || sqlServerNamedWindowCompletion();
  }
  bool namedWindowDefinition(std::size_t opening) {
    if (!namedWindowCompletion() || opening<3 ||
        !wordAt(before,opening-1,"AS") || !ident(before[opening-2])) return false;
    auto name=opening-2;
    while (name && !wordAt(before,name-1,"WINDOW")) {
      stop();
      if (name<3 || !isSymbol(before[name-1],",") || !isSymbol(before[name-2],")")) return false;
      const auto preceding=openingParenthesis(name-2);
      if (!preceding || *preceding<3 || !wordAt(before,*preceding-1,"AS") || !ident(before[*preceding-2]))
        return false;
      name=*preceding-2;
    }
    return name && wordAt(before,name-1,"WINDOW");
  }
  std::optional<std::size_t> activeWindowOpening() {
    auto opening=openColumnList();
    while (opening && *opening) {
      if (wordAt(before,*opening-1,"OVER") || namedWindowDefinition(*opening)) return opening;
      opening=openingParenthesis(*opening);
    }
    return {};
  }
  WindowReference windowReferenceAtCursor() {
    if (parameterPrefix || !qualifier.empty() || before.size()<2) return WindowReference::None;
    const auto end = before.size();
    if (wordAt(before, end - 1, "OVER")) {
      auto callEnd = end - 2;
      if (callEnd >= 2 && wordAt(before, callEnd, "NULLS") &&
          (wordAt(before, callEnd - 1, "IGNORE") || wordAt(before, callEnd - 1, "RESPECT")))
        callEnd -= 2;
      if (callEnd >= 2 && (wordAt(before, callEnd, "FIRST") || wordAt(before, callEnd, "LAST")) &&
          wordAt(before, callEnd - 1, "FROM"))
        callEnd -= 2;
      if (isSymbol(before[callEnd], ")")) return WindowReference::Direct;
    }
    if (windowOpening && *windowOpening + 1 == end && *windowOpening &&
        (wordAt(before, *windowOpening - 1, "OVER") ||
         (sqlServerNamedWindowCompletion() && namedWindowDefinition(*windowOpening))))
      return WindowReference::Copy;
    return WindowReference::None;
  }
  std::string expressionSuffix() {
    const bool pg=dialect==Dialect::PostgreSQL;
    auto object=1u;
    if (wordAt(before,0,"CREATE"))
      while (wordAt(before,object,"TEMP") || wordAt(before,object,"TEMPORARY") ||
             wordAt(before,object,"UNLOGGED") || wordAt(before,object,"GLOBAL") ||
             wordAt(before,object,"LOCAL")) ++object;
    const bool tableDdl=(wordAt(before,0,"CREATE") || wordAt(before,0,"ALTER")) &&
                        wordAt(before,object,"TABLE");
    if ((!pg && !tableDdl && !windowOpening) || source.find_first_of("[(",base)>=result.replacement.begin) return {};
    std::vector<std::size_t> openings;
    for (std::size_t i=0;i<before.size();++i) {
      if ((i&63u)==0) stop();
      const auto &token=before[i];
      if (token.kind!=TokenKind::Symbol) continue;
      if (token.value=="(" || token.value=="[") {
        if (openings.size()>=options.language.limits.nesting) return {};
        openings.push_back(i);
      }
      else if (token.value==")" || token.value=="]") {
        if (openings.empty() || before[openings.back()].value!=(token.value==")"?"(":"[")) return {};
        openings.pop_back();
      }
    }
    std::string suffix;
    if (windowOpening) {
      for (auto i=openings.rbegin();i!=openings.rend();++i) {
        suffix+=before[*i].value=="["?']':')';
        if (*i==*windowOpening) return suffix;
      }
      return {};
    }
    if (std::any_of(openings.begin(),openings.end(),[&](auto i) {
          return isSymbol(before[i],"(") &&
              ((tableDdl && i && wordAt(before,i-1,"CHECK")) ||
               (pg && i>=2 && wordAt(before,i-2,"WITHIN") && wordAt(before,i-1,"GROUP")));
        })) {
      for (auto i=openings.rbegin();i!=openings.rend();++i) suffix+=before[*i].value=="["?']':')';
      return suffix;
    }
    if (!pg) return {};
    for (auto it=openings.rbegin();it!=openings.rend();++it) {
      if (before[*it].value=="[") {
        suffix+=']';
        continue;
      }
      if (*it<2 || before[*it-1].kind!=TokenKind::Word || before[*it-2].kind!=TokenKind::Symbol) break;
      const auto quantifier=fold(before[*it-1].value);
      const auto &op=before[*it-2].value;
      if ((quantifier!="ANY" && quantifier!="SOME" && quantifier!="ALL") ||
          (op!="=" && op!="<>" && op!="!=" && op!="<" && op!=">" && op!="<=" && op!=">=")) break;
      suffix+=')';
    }
    return suffix;
  }
  void findCaseFrames() {
    std::size_t depth=0;
    for (std::size_t i=0;i<before.size();++i) {
      if ((i&63u)==0) stop();
      const auto &token=before[i];
      if (isSymbol(token,"(") || isSymbol(token,"[")) {
        ++depth;
        continue;
      }
      if (isSymbol(token,")") || isSymbol(token,"]")) {
        if (depth) --depth;
        while (!caseFrames.empty() && caseFrames.back().depth>depth) caseFrames.pop_back();
        continue;
      }
      if (isSymbol(token,";")) {
        caseFrames.clear();
        continue;
      }
      auto *active=!caseFrames.empty() && caseFrames.back().depth==depth?&caseFrames.back():nullptr;
      if (wordAt(before,i,"CASE") && i) {
        const auto &previous=before[i-1];
        static const std::set<std::string> operators{
            "(", "[", ",", "=", ":=", "+", "-", "*", "/", "||", ">", "<", ">=", "<=", "<>", "!="};
        static const std::set<std::string> expressionAfter{
            "SELECT","DISTINCT","ALL","WHEN","WHERE","AND","OR","NOT","ON","HAVING","RETURN","RETURNING","DEFAULT"};
        const bool beginsExpression=(previous.kind==TokenKind::Symbol && operators.count(previous.value)) ||
            (previous.kind==TokenKind::Word && expressionAfter.count(fold(previous.value))) ||
            (active && active->anchor==i-1 &&
             (active->phase==CasePhase::Result || active->phase==CasePhase::Fallback));
        if (beginsExpression && caseFrames.size()<options.language.limits.nesting)
          caseFrames.push_back({depth,i});
        continue;
      }
      if (!active) continue;
      if (wordAt(before,i,"END")) {
        caseFrames.pop_back();
      } else if (wordAt(before,i,"WHEN") &&
                 (active->phase==CasePhase::Subject || active->phase==CasePhase::Result)) {
        *active={depth,i,CasePhase::Condition};
      } else if (wordAt(before,i,"THEN") && active->phase==CasePhase::Condition) {
        *active={depth,i,CasePhase::Result};
      } else if (wordAt(before,i,"ELSE") && active->phase==CasePhase::Result) {
        *active={depth,i,CasePhase::Fallback};
      } else if (active->phase==CasePhase::Condition && wordAt(before,i,"BETWEEN")) {
        active->pendingBetween=true;
      } else if (wordAt(before,i,"AND")) {
        active->pendingBetween=false;
      }
    }
    if (caseFrames.empty() || caseFrames.back().depth!=depth) caseFrames.clear();
    else {
      const auto outer=std::find_if(caseFrames.begin(),caseFrames.end(),[&](const auto &item) {
        return item.depth==depth;
      });
      caseFrames.erase(caseFrames.begin(),outer);
    }
  }
  auto nextCompletionToken() const {
    const auto start=std::lower_bound(tokens.begin(),tokens.end(),result.replacement.end,
        [](const Token &token,std::size_t at) { return token.range.begin<at; });
    return std::find_if(start,tokens.end(),[](const Token &token) { return token.kind!=TokenKind::Comment; });
  }
  std::optional<std::size_t> distinctOnOpening() const {
    if ((dialect != Dialect::PostgreSQL && dialect != Dialect::H2) ||
        options.language.extension != SqlExtension::None) return {};
    const auto opening = openColumnList(true);
    return opening && *opening >= 3 && wordAt(before, *opening - 1, "ON") &&
        wordAt(before, *opening - 2, "DISTINCT") && wordAt(before, *opening - 3, "SELECT")
        ? opening : std::optional<std::size_t>{};
  }
  std::string distinctOnRecoverySuffix() const {
    if (!distinctOnOpening()) return {};
    const auto next = nextCompletionToken();
    if (next == tokens.end() || next->kind == TokenKind::End || isSymbol(*next, ";"))
      return ") *";
    if (wordAt(tokens, std::size_t(next - tokens.begin()), "FROM"))
      return ") *";
    return {};
  }
  std::string caseRecoverySuffix() const {
    if (caseFrames.empty()) return {};
    const auto next=nextCompletionToken();
    if (next!=tokens.end() && next->kind!=TokenKind::End && !isSymbol(*next,";") &&
        !isSymbol(*next,")") && !isSymbol(*next,",") &&
        !(next->kind==TokenKind::Word && (fold(next->value)=="FROM" || fold(next->value)=="AS")))
      return {};
    std::string suffix;
    for (auto frame=caseFrames.rbegin();frame!=caseFrames.rend();++frame) {
      if (frame->phase==CasePhase::Subject) suffix+=" WHEN NULL THEN NULL";
      else if (frame->phase==CasePhase::Condition) {
        if (frame->pendingBetween) suffix+=" AND NULL";
        suffix+=" THEN NULL";
      }
      suffix+=" END";
    }
    return suffix;
  }
  bool postgresOpenSubscriptTarget() {
    std::size_t depth=0;
    bool update=false, target=false;
    for (std::size_t i=0;i<before.size();++i) {
      if ((i&63u)==0) stop();
      const auto &token=before[i];
      if (isSymbol(token,"(") || isSymbol(token,"[")) ++depth;
      else if ((isSymbol(token,")") || isSymbol(token,"]")) && depth) --depth;
      else if (!depth) {
        if (wordAt(before,i,"UPDATE")) update=true;
        else if (update && (wordAt(before,i,"SET") || isSymbol(token,","))) target=true;
        else if (isSymbol(token,"=")) target=false;
        else if (isSymbol(token,";") || wordAt(before,i,"FROM") || wordAt(before,i,"RETURNING") ||
                 wordAt(before,i,"WHERE")) update=target=false;
      }
    }
    return update && target;
  }
  std::string_view sqlServerOutputSuffix() {
    if (dialect!=Dialect::SQLServer || before.empty() ||
        (!wordAt(before,0,"WITH") && !wordAt(before,0,"INSERT") && !wordAt(before,0,"MERGE"))) return {};
    bool insert=wordAt(before,0,"INSERT"), merge=wordAt(before,0,"MERGE"), output=false;
    std::size_t depth=0;
    for (std::size_t i=1;i<before.size();++i) {
      if ((i&63u)==0) stop();
      if (isSymbol(before[i],"(")) ++depth;
      else if (isSymbol(before[i],")") && depth) --depth;
      else if (!depth) {
        if (!insert && !merge) {
          if (wordAt(before,i,"UPDATE") || wordAt(before,i,"DELETE") || wordAt(before,i,"SELECT")) return {};
          insert=wordAt(before,i,"INSERT");
          merge=wordAt(before,i,"MERGE");
        }
        if ((insert || merge) && wordAt(before,i,"OUTPUT")) output=true;
        if (output && (wordAt(before,i,"VALUES") || wordAt(before,i,"SELECT") ||
                       wordAt(before,i,"DEFAULT") || wordAt(before,i,"EXEC") ||
                       wordAt(before,i,"EXECUTE") || isSymbol(before[i],";"))) return {};
      }
    }
    if (!output || depth) return {};
    const auto next=std::find_if(tokens.begin(),tokens.end(),[&](const auto &token) {
      return token.kind!=TokenKind::Comment && token.range.begin>=result.replacement.end;
    });
    if (next==tokens.end() || next->kind==TokenKind::End) return merge?";":" DEFAULT VALUES";
    if (insert && isSymbol(*next,";")) return " DEFAULT VALUES";
    return {};
  }
  void scopes() {
    const auto localBegin = result.replacement.begin - base,
               localEnd = result.replacement.end - base;
    const bool tsqlVariable = dialect == Dialect::SQLServer && parameterPrefix &&
        !prefix.empty() && prefix.front() == '@';
    const auto replacementMarker = tsqlVariable ? "@" + marker : marker;
    const bool usingSlot = joinColumnSlot();
    locateWildcardExclusion();
    locateDorisReplacement();
    locateDuckDbWildcard();
    unpivotInputClosings=unpivotInputDepth();
    pivotSite=pivotCompletionSite();
    windowOpening=activeWindowOpening();
    windowReference=windowReferenceAtCursor();
    findCaseFrames();
    auto replacementToken = replacementMarker;
    if (windowReference==WindowReference::Direct) replacementToken="()";
    if (windowReference==WindowReference::Copy) replacementToken.clear();
    const auto suffix=expressionSuffix();
    if (usingSlot || !suffix.empty()) {
      const bool target=dialect==Dialect::PostgreSQL && !suffix.empty() && suffix.back()==']' &&
                        postgresOpenSubscriptTarget();
      const auto next = std::find_if(tokens.begin(), tokens.end(), [&](const auto &t) {
        return t.kind != TokenKind::Comment && t.range.begin >= result.replacement.end;
      });
      // Complete an open list in the analysis copy, before a separator or comment.
      if (next == tokens.end() || next->kind == TokenKind::End ||
          (next->kind == TokenKind::Symbol && next->value == ";")) {
        if (usingSlot) replacementToken += ")";
        else {
          replacementToken+=suffix;
          if (target) replacementToken+=" = NULL";
        }
      } else if (!suffix.empty() && !usingSlot && next->kind==TokenKind::Word &&
                 (fold(next->value)=="FROM" || (target && (fold(next->value)=="WHERE" || fold(next->value)=="RETURNING")))) {
        replacementToken+=suffix;
        if (target) replacementToken+=" = NULL";
      }
    }
    if (unpivotInputClosings) {
      const auto tail=std::lower_bound(tokens.begin(),tokens.end(),result.replacement.end,
          [](const Token &token,std::size_t at) { return token.range.begin<at; });
      const auto next=std::find_if(tail,tokens.end(),[](const auto &token) { return token.kind!=TokenKind::Comment; });
      if (next==tokens.end() || next->kind==TokenKind::End || isSymbol(*next,";")) {
        replacementToken.append(unpivotInputClosings,')');
        if (dialect!=Dialect::Oracle) replacementToken+=" AS nvd_unpivot_result";
      }
    }
    replacementToken+=pivotCompletionSuffix();
    replacementToken+=sqlServerOutputSuffix();
    replacementToken+=caseRecoverySuffix();
    replacementToken+=distinctOnRecoverySuffix();
    if (options.language.extension == SqlExtension::StarRocks && !before.empty() &&
        wordAt(before, before.size() - 1, "QUALIFY")) {
      const auto next = nextCompletionToken();
      if (next == tokens.end() || next->kind == TokenKind::End ||
          isSymbol(*next, ";") || isSymbol(*next, ")"))
        replacementToken += " = 1";
    }
    if (wildcardExclusionOpening || dorisReplacementOpening) {
      const auto next = std::find_if(tokens.begin(), tokens.end(), [&](const auto &token) {
        return token.range.begin >= result.replacement.end && token.kind != TokenKind::Comment;
      });
      if (next == tokens.end() || next->kind == TokenKind::End ||
          (next->kind == TokenKind::Word && fold(next->value) == "FROM"))
        replacementToken += ")";
    }
    if (options.language.extension == SqlExtension::ClickHouse) {
      const auto opening = openingParenthesis(before.size());
      if (opening && *opening > 0 && wordAt(before, *opening - 1, "INTERPOLATE")) {
        const auto next = nextCompletionToken();
        if (next == tokens.end() || next->kind == TokenKind::End || isSymbol(*next, ";") ||
            (next->kind == TokenKind::Word && (fold(next->value) == "LIMIT" || fold(next->value) == "OFFSET")))
          replacementToken += ")";
      }
    }
    if (duckDbColumnLiteral || (options.language.extension == SqlExtension::DuckDb &&
        duckDbNameListAt(before, result.replacement.begin))) {
      replacementToken = "'" + marker + "'" + replacementToken.substr(marker.size());
    }
    replacementToken += duckDbWildcardRecovery();
    replacementToken.append(rowFunctionArgumentClosings(), ')');
    auto patched = source;
    patched.replace(result.replacement.begin,
                    result.replacement.end - result.replacement.begin, replacementToken);
    const char *documentSuffix = "";
    if (dialect == Dialect::MySQL && result.replacement.end == source.size()) {
      std::size_t closed = 0;
      for (std::size_t i = before.size(); i > 1; --i) {
        const auto &token = before[i-1];
        if (token.kind != TokenKind::Symbol) continue;
        if (token.value == ")") {
          ++closed;
        } else if (token.value == "(") {
          if (closed) {
            --closed;
          } else {
            if (before[i-2].kind == TokenKind::Word && fold(before[i-2].value) == "JSON_TABLE")
              documentSuffix = ", '$' COLUMNS (nvd_json_value INT PATH '$')) AS nvd_json_table";
            break;
          }
        } else if (!closed && (token.value == "," || token.value == ";")) {
          break;
        }
      }
    }
    if (routineHeader) {
      patched += documentSuffix;
      // This suffix exists only in the completion copy. Recover declarations
      // from the partial AST even if the body has no END yet.
      if (!missingBodyDelimiter.empty())
        patched += ";" + missingBodyDelimiter;
      routineSite.offset = result.replacement.begin;
      if (dialect != Dialect::SQLServer) {
        if (!before.empty()) {
          const auto &last = before.back();
          afterRoutineEnd = last.kind == TokenKind::Word && fold(last.value) == "END" &&
                            skipHorizontal(last.range.end) >= result.replacement.begin;
          if (afterRoutineEnd)
            routineSite.offset = last.range.begin;
        }
      }
      NameCompletionProbe probe{result.replacement.begin};
      routine = compileRoutineForCompletion(dialect, std::move(patched), options.language,
                                            catalog, names, result.replacement.begin,
                                            &routineSite, &probe, sqlServerControlBatch);
      if ((routine.ast.mysqlEvent || dialect == Dialect::MariaDB) && routine.ast.name.size() == 2) {
        if (names.database != routine.ast.name.front()) names.routines.clear();
        names.database = routine.ast.name.front();
        names.schema.clear();
      }
      nameSite = std::move(probe);
      if (nameSite.oracleOutputDestination) {
        routineSite.variableTarget = true;
        routineSite.oracleBulkDestination = *nameSite.oracleOutputDestination;
      }
      for (const auto &n : routine.model.nodes)
        if (!n.code.empty())
          programs.push_back(&n.code);
    }
    if (!routineHeader) {
      auto fragment = code;
      fragment.replace(localBegin, localEnd - localBegin, replacementToken);
      fragment += documentSuffix;
      NameCompletionProbe probe{localBegin};
      parsed = compileWithNameCompletion(dialect, std::move(fragment), options.language, catalog, names, probe);
      nameSite = std::move(probe);
    }
    if (parsed && !declarations && !parsed->model.empty()) {
      auto context = std::make_unique<ScriptContext>(dialect, catalog, names);
      bool used = false;
      for (auto root : parsed->model.roots) {
        const auto &q = parsed->model.queries.at(root - 1);
        if (q.origin.end > localBegin)
          continue;
        if (q.ddl || q.package || q.transaction || q.role || q.mysqlHandler || q.mysqlSetTargets || q.mysqlLoadData ||
            q.mysqlFileOutput || q.mysqlSelectInto || q.mysqlExpressionWrites || q.oracleSession ||
            q.sqlServerSet || q.postgresSearchPath || q.postgresRuntimeSetting || q.postgresNotification ||
            q.postgresRepack || q.postgresReindex || q.postgresPublication || q.postgresSubscription || q.postgresWalWait ||
            q.spannerChangeStream ||
            q.db2Schema || q.db2SetPath || q.db2SetIsolation || q.db2SetLockTimeout || q.firebirdSession ||
            q.kind == StatementKind::Call) {
          if (auto error = context->observe(parsed->model, root)) {
            result.diagnostics.push_back(*error);
            break;
          }
          used = true;
        }
      }
      if (used) {
        names = context->namesAtStatement(std::move(names));
        declarations = std::move(context);
        catalog = declarations.get();
      }
    }
    const auto *ordinary = parsed ? &parsed->model : nullptr;
    if (ordinary && !ordinary->empty())
      programs.push_back(ordinary);
    const ModelProgram *program = nullptr;
    const ModelStatement *chosen = nullptr;
    const ModelExpression *compositeInput = nullptr, *trinoField = nullptr;
    bool oracleRecordMember = false;
    const auto identifierMarker = canonicalIdentifier(dialect, marker, false);
    if (usingSlot) {
      std::size_t matches = 0;
      for (const auto *p : programs)
        for (const auto &q : p->queries)
          for (const auto &join : q.relations) {
            stop();
            const auto count = std::count(join.usingColumns.begin(), join.usingColumns.end(), identifierMarker);
            if (!count) continue;
            matches += count;
            if (matches == 1) {
              usingQuery = &q;
              usingJoin = &join;
            }
          }
      if (matches != 1) {
        usingQuery = nullptr;
        usingJoin = nullptr;
      }
    }
    if (usingJoin) {
      result.parsedScope = true;
      return;
    }
    for (const auto *p : programs)
      for (const auto &q : p->queries)
        for (const auto &e : q.expressions)
          if (((e.kind == ExprKind::Name || e.kind == ExprKind::PostgresCompositeField ||
                e.kind == ExprKind::TrinoRowField || e.kind == ExprKind::OracleRecordField) &&
               std::find(e.name.begin(), e.name.end(), identifierMarker) !=
                   e.name.end()) ||
              (e.kind == ExprKind::Parameter && e.value == replacementMarker)) {
            program = p;
            chosen = &q;
            oracleRecordMember = e.kind == ExprKind::OracleRecordField;
            trinoField = e.kind == ExprKind::TrinoRowField || e.trinoRowColumnParts ? &e : nullptr;
            compositeInput = (oracleRecordMember || e.kind == ExprKind::PostgresCompositeField)
                ? &q.expressions.at(e.operands.front()) : nullptr;
            expressionSlot = true;
            break;
          }
    if (!chosen)
      for (const auto *p : programs)
        for (const auto &q : p->queries) {
          const auto at = p == ordinary ? localBegin : result.replacement.begin;
          const auto inMySqlLock = dialect == Dialect::MySQL && nameSite.kind == NameCompletionKind::LockRelation &&
              std::any_of(q.rowLocks.begin(), q.rowLocks.end(), [&](const auto &lock) {
                return lock.origin.begin <= at && at <= lock.origin.end;
              });
          if (((q.origin.begin <= at && q.origin.end >= at) || inMySqlLock) &&
            (!chosen || q.origin.end - q.origin.begin <
                            chosen->origin.end - chosen->origin.begin)) {
            program = p;
            chosen = &q;
          }
        }
    if (chosen && nameSite.sqlServerCursorUpdateColumns && chosen->sqlServerCursor && chosen->source)
      chosen = &program->at(chosen->source - 1);
    cursorQuery = chosen;
    if (trinoField && chosen && program && !trinoField->name.empty() &&
        trinoField->name.back() == identifierMarker) {
      SqlType receiver;
      if (trinoField->kind == ExprKind::TrinoRowField) {
        receiver = program->types.get(chosen->expressions.at(trinoField->operands.front()).sqlType);
      } else {
        const auto *binding = trinoField->binding ? &*trinoField->binding :
            trinoField->coalescedBindings.empty() ? nullptr : &trinoField->coalescedBindings.front();
        if (binding) {
          const auto &table = program->at(binding->scope - 1).tables.at(binding->table).definition;
          if (table) {
            const auto &column = table->columns.at(binding->column);
            if (column.sqlType) receiver = *column.sqlType;
          }
        }
        for (std::size_t i = trinoField->trinoRowColumnParts; i + 1 < trinoField->name.size(); ++i) {
          if (receiver.arrayDimensions || !receiver.structured ||
              receiver.structured->kind != StructuredTypeKind::Row) break;
          const auto &row = *receiver.structured;
          const auto key = asciiUpper(trinoField->name[i]);
          std::optional<std::size_t> field;
          bool ambiguous = false;
          for (std::size_t j = 0; j < row.names.size(); ++j) {
            stop();
            if (asciiUpper(row.names[j]) != key) continue;
            ambiguous = field.has_value();
            field = j;
            if (ambiguous) break;
          }
          if (!field || ambiguous) { receiver = {}; break; }
          auto next = row.fields[*field];
          receiver = std::move(next);
        }
      }
      if (!receiver.arrayDimensions && receiver.structured && receiver.structured->kind == StructuredTypeKind::Row)
        trinoRowCompletion = std::move(receiver.structured);
    }
    if (nameSite.sqlServerMethodReceiver && chosen && program) {
      const auto range = *nameSite.sqlServerMethodReceiver;
      for (const auto &expression : chosen->expressions) {
        if (expression.origin.begin != range.begin || expression.origin.end != range.end) continue;
        sqlServerInstanceMethod = sqlServerMethodOwner(program->types.get(expression.sqlType).opaqueName);
        if (sqlServerInstanceMethod) break;
      }
    } else if (nameSite.sqlServerXmlWriteMethod && chosen && chosen->sqlServerScalarAssignment) {
      const auto &assignment = *chosen->sqlServerScalarAssignment;
      const auto &context = chosen->context;
      const SqlType *type = nullptr;
      if (assignment.localSymbol) {
        const auto local = std::find_if(context.localSymbols().begin(), context.localSymbols().end(), [&](const auto &binding) {
          return binding.symbol == assignment.localSymbol;
        });
        if (local != context.localSymbols().end()) type = local->sqlType.get();
      } else if (const auto index = sqlServerScalarIndex(context, assignment.variable.name)) {
        type = context.sqlServerScalars->at(*index).type.get();
      }
      if (type) sqlServerInstanceMethod = sqlServerMethodOwner(type->opaqueName);
    }
    if (compositeInput) {
      compositeFieldSite = punctuationCompletion = true;
      const auto field = [&](const std::string &name) {
        stop();
        add(name, spelling(name, quotedPrefix), oracleRecordMember ? "PL/SQL record field" : "composite field",
            CompletionKind::Column, 152);
      };
      if (oracleRecordMember) {
        const auto &input = *compositeInput;
        auto shape = input.oracleSubscriptReceiver ? input.oracleSubscriptReceiver->elementRecord
            : findProceduralRecordField(input.localRecord, input.name.begin(), input.name.end()).nested;
        const auto at = program == ordinary ? localBegin : result.replacement.begin;
        const bool bulkSelect = !chosen->oracleBulkSelectInto.empty();
        const auto &targets = bulkSelect ? chosen->oracleBulkSelectInto : chosen->returningInto;
        const bool bulkRoutineDestination = routineSite.variableTarget && routineSite.oracleBulkDestination;
        const bool returningDestination = bulkRoutineDestination || std::any_of(targets.begin(), targets.end(),
            [&](ExprId id) {
              const auto span = chosen->expressions.at(id).origin;
              return span.begin <= at && at < span.end;
            });
        const bool writable = !returningDestination || !input.localSymbol ||
            (input.localSymbol < routine.ast.symbols.size() &&
             routineSymbolWritable({dialect, options.language.extension}, routine.ast.symbols[input.localSymbol]));
        const auto bulkCollection = [](const auto &collection) {
          return collection && (collection->index.family == TypeFamily::Unknown ||
                                collection->index.family == TypeFamily::Integer);
        };
        if (shape) {
          result.truncated |= shape->columns.size() > options.maxCatalogEntries;
          for (std::size_t i = 0; writable && i < std::min(shape->columns.size(), options.maxCatalogEntries); ++i) {
            const auto &column = shape->columns[i];
            if (column.hidden) continue;
            if (returningDestination && (bulkRoutineDestination || bulkSelect || chosen->oracleBulkReturning) &&
                !bulkCollection(column.oracleCollection)) {
              if (!shape->nestedRecords) continue;
              const auto record = shape->nestedRecords->find(column.name);
              if (record == shape->nestedRecords->end() || !record->second ||
                  !std::all_of(record->second->columns.begin(), record->second->columns.end(), [&](const auto &member) {
                    return bulkCollection(member.oracleCollection);
                  }))
                continue;
            }
            field(column.name);
          }
        }
      } else if (compositeInput->kind == ExprKind::Row) {
        const auto count = compositeInput->operands.size();
        result.truncated |= count > options.maxCatalogEntries;
        for (std::size_t i = 0; i < std::min(count, options.maxCatalogEntries); ++i)
          field("f" + std::to_string(i + 1));
      } else if (const auto *shape = postgresCompositeDefinition(*program, *compositeInput, options.language)) {
        result.truncated |= shape->columns.size() > options.maxCatalogEntries;
        for (std::size_t i = 0; i < std::min(shape->columns.size(), options.maxCatalogEntries); ++i)
          if (!shape->columns[i].hidden) field(shape->columns[i].name);
      }
    }
    if (chosen && program == ordinary && ordinary && dialect == Dialect::MySQL &&
        std::any_of(ordinary->roots.begin(), ordinary->roots.end(), [&](auto id) {
          const auto &root = ordinary->at(id - 1);
          return root.mysqlExplain && root.mysqlExplain->schema && root.origin.begin < chosen->origin.begin &&
                 chosen->origin.end <= root.origin.end;
        })) {
      names.database = chosen->context.database;
      names.schema = chosen->context.schema;
    }
    std::set<std::string> shadowed;
    std::size_t ancestors = 0;
    const std::vector<std::size_t> *visibleParent = nullptr;
    if (chosen && program != ordinary)
      routineQueryContext = &chosen->context;
    const auto at = program == ordinary ? localBegin : result.replacement.begin;
    if (dialect == Dialect::Oracle && routineQueryContext)
      oracleCollectionIndexSite = std::any_of(chosen->expressions.begin(), chosen->expressions.end(), [&](const auto &e) {
        if (!e.oracleCollectionSubscript) return false;
        const auto span = chosen->expressions.at(e.operands.back()).origin;
        return span.begin <= at && at < span.end;
      });
    if (dialect==Dialect::Oracle && chosen) findOracleMacroOperand(*chosen, at);
    if (dialect==Dialect::SQLServer && chosen) {
      const auto covers=[&](const auto &projection) {
        const auto &range=chosen->expressions.at(projection.expression).origin;
        return range.begin<=at && at<range.end;
      };
      sqlServerOutput=std::any_of(chosen->returning.begin(),chosen->returning.end(),covers);
      if (!sqlServerOutput && chosen->outputInto) {
        const auto &projections=chosen->outputInto->projections;
        sqlServerOutput=std::any_of(projections.begin(),projections.end(),covers);
      }
    }
    std::vector<std::size_t> joinTables;
    const std::vector<std::size_t> noArgumentTables;
    bool joinScope = false, h2Argument = false;
    for (auto *q = chosen;
         q && ancestors++ < options.language.limits.nesting;) {
      result.parsedScope = true;
      const bool insideReturning = q->postgresReturning && q->postgresReturning->origin.begin <= at &&
                                   at <= q->postgresReturning->origin.end;
      postgresMergeReturning |= insideReturning && q->kind == StatementKind::Merge;
      const bool oracleOutput = dialect == Dialect::Oracle && options.language.extension == SqlExtension::None &&
          std::any_of(q->returning.begin(), q->returning.end(), [&](const auto &projection) {
            const auto span = q->expressions.at(projection.expression).origin;
            return span.begin <= at && at < span.end;
          });
      oracleReturningProjection |= oracleOutput;
      const bool oracleMergeOutput = oracleOutput && q->kind == StatementKind::Merge && q->targetTable;
      const auto *visibleHere = visibleParent;
      if (q == chosen) {
        for (const auto &table : q->tables) {
          const auto coversArgument = [&](ExprId id) {
            const auto range = q->expressions.at(id).origin;
            return range.begin <= at && at <= range.end;
          };
          if (table.sqliteJsonWalk &&
              std::any_of(table.sqliteJsonWalk->arguments.begin(),
                          table.sqliteJsonWalk->arguments.end(), coversArgument)) {
            rowSourceArgument = true;
            break;
          }
          if (table.snowflakeFlatten && coversArgument(table.snowflakeFlatten->syntax.input)) {
            visibleHere = &table.snowflakeFlatten->argumentTables;
            rowSourceArgument = true;
            break;
          }
          if (table.h2RowFunction &&
              std::any_of(table.h2RowFunction->arguments.begin(),
                          table.h2RowFunction->arguments.end(), coversArgument)) {
            visibleHere = &noArgumentTables;
            rowSourceArgument = h2Argument = true;
            break;
          }
          if (table.trinoUnnest &&
              std::any_of(table.trinoUnnest->syntax.arguments.begin(),
                          table.trinoUnnest->syntax.arguments.end(), coversArgument)) {
            visibleHere = &table.trinoUnnest->argumentTables;
            rowSourceArgument = true;
            break;
          }
          if (table.postgresJsonTable && (coversArgument(table.postgresJsonTable->document) ||
              std::any_of(table.postgresJsonTable->passing.begin(), table.postgresJsonTable->passing.end(),
                          [&](const auto &argument) { return coversArgument(argument.value); }))) {
            visibleHere = &table.postgresJsonTable->argumentTables;
            rowSourceArgument = true;
            break;
          }
          if (table.jsonTable && coversArgument(table.jsonTable->document)) {
            visibleHere = &table.jsonTable->documentTables;
            rowSourceArgument = true;
            break;
          }
          if (table.oracleRowSource) {
            const auto &row = *table.oracleRowSource;
            const auto &input = q->expressions.at(row.syntax.value);
            const bool inside = input.kind == ExprKind::Call
                ? std::any_of(input.operands.begin(), input.operands.end(), coversArgument)
                : coversArgument(row.syntax.value);
            if (inside) {
              visibleHere = &row.argumentTables;
              rowSourceArgument = true;
              break;
            }
          }
          if (table.postgresTableFunction &&
              std::any_of(table.postgresTableFunction->members.begin(),
                          table.postgresTableFunction->members.end(), [&](const auto &member) {
                const auto &actuals = q->expressions.at(member.call).operands;
                return std::any_of(actuals.begin(), actuals.end(), coversArgument);
              })) {
            visibleHere = &table.postgresTableFunction->argumentTables;
            rowSourceArgument = true;
            break;
          }
          if (table.sqlServerFunction &&
              std::any_of(table.sqlServerFunction->arguments.begin(),
                          table.sqlServerFunction->arguments.end(), coversArgument)) {
            visibleHere = &table.sqlServerFunction->argumentTables;
            rowSourceArgument = true;
            break;
          }
        }
      }
      if (q == chosen && !rowSourceArgument) {
        for (std::size_t i = 0; i < q->relations.size(); ++i) {
          stop();
          const auto condition = q->relations[i].condition;
          if (!condition) continue;
          const auto range = q->expressions.at(condition).origin;
          if (range.begin > at || range.end <= at) continue;
          joinTables = relationLeaves(*q, RelationId(i + 1), [this] { stop(); });
          visibleHere = &joinTables;
          joinScope = true;
          break;
        }
      }
      for (std::size_t i = 0; i < q->tables.size(); ++i) {
        if (oracleMergeOutput && i != *q->targetTable) continue;
        if (visibleHere && std::find(visibleHere->begin(), visibleHere->end(), i) == visibleHere->end())
          continue;
        const auto &t = q->tables[i];
        if (t.rowVersion && !insideReturning) continue;
        if (dialect==Dialect::SQLServer) {
          const bool inOutput=q==chosen && sqlServerOutput;
          if ((t.pseudo && (t.alias=="inserted" || t.alias=="deleted") && !inOutput) ||
              (inOutput && q->targetTable==i)) continue;
        }
        bool incomingRow = false;
        if (t.pseudo && !q->conflicts.empty()) {
          bool fromConflict = false, inAction = false;
          for (const auto &arm : q->conflicts) {
            stop();
            if (arm.incomingTable != i) continue;
            fromConflict = true;
            incomingRow = !arm.rowAlias.empty(); // MySQL also exposes unqualified incoming columns.
            inAction |= arm.actionRange.end && arm.actionRange.begin <= at && at <= arm.actionRange.end;
          }
          if (fromConflict && q == chosen && !inAction) continue;
        }
        const auto alias =
            t.alias.empty() ? (t.name.empty() ? std::string{} : t.name.back())
                            : t.alias;
        if (q == chosen && q->oracleMultiInsert && t.pseudo && alias.empty()) {
          visible.push_back({{}, t, false});
          continue;
        }
        if (alias.empty() || alias == identifierMarker ||
            !shadowed.insert(key(alias)).second)
          continue;
        visible.push_back({alias, t, incomingRow});
      }
      for (const auto &cte : q->ctes)
        if (cte.query && cte.query <= program->queries.size() &&
            program->queries[cte.query - 1].origin.end < at)
          ctes.push_back(cte.name);
      if (h2Argument || !q->scope.parent || *q->scope.parent == 0 ||
          *q->scope.parent > program->queries.size())
        break;
      visibleParent = q->scope.parentTables ? &*q->scope.parentTables : nullptr;
      q = &program->queries[*q->scope.parent - 1];
    }
    if (chosen && chosen->inspection) return;
    // A token-based partial scope is a fallback for syntactically unfinished
    // queries. It never escapes the nearest SELECT parenthesis scope.
    if (visible.empty() && !rowSourceArgument && !joinScope)
      partialScope();
  }
  std::size_t rowFunctionArgumentClosings() {
    if ((dialect != Dialect::SQLServer && dialect != Dialect::PostgreSQL && dialect != Dialect::SQLite &&
         dialect != Dialect::Oracle) ||
        before.size() < 3) return 0;
    const auto next = nextCompletionToken();
    if (next != tokens.end() && next->kind != TokenKind::End && !isSymbol(*next, ";")) return 0;
    std::size_t closed = 0, arguments = 1;
    for (auto index = before.size(); index > 2; --index) {
      stop();
      const auto &token = before[index - 1];
      if (isSymbol(token, ")")) ++closed;
      else if (isSymbol(token, "(")) {
        if (closed) {
          --closed;
          continue;
        }
        auto name = index - 2;
        if (!ident(before[name]) || (dialect == Dialect::SQLite && !sqliteJsonWalkKind(before[name].value)))
          return 0;
        if (dialect == Dialect::Oracle && wordAt(before, name, "COLUMNS")) {
          ++arguments;
          continue;
        }
        while (name >= 2 && isSymbol(before[name - 1], ".") && ident(before[name - 2]))
          name -= 2;
        if (!name) return 0;
        if ((dialect == Dialect::SQLite || dialect == Dialect::Oracle) && isSymbol(before[name - 1], ","))
          return arguments;
        if (before[name - 1].kind != TokenKind::Word) return 0;
        const auto lead = fold(before[name - 1].value);
        if (lead == "FROM" || lead == "JOIN" ||
            ((dialect == Dialect::SQLServer || dialect == Dialect::Oracle) && lead=="APPLY") ||
            (dialect != Dialect::SQLServer && (lead == "LATERAL" || lead == "USING")))
          return arguments;
        return 0;
      } else if (isSymbol(token, ";")) break;
    }
    return 0;
  }
  const ModelExpression &oracleMacroActual(const ModelStatement &query, ExprId id) const {
    const auto &argument=query.expressions.at(id);
    return argument.kind==ExprKind::NamedArgument ? query.expressions.at(argument.operands.front()) : argument;
  }
  void findOracleMacroOperand(const ModelStatement &query, std::size_t at) {
    for (const auto &call : query.expressions) {
      stop();
      if (!call.oracleMacroExpansion || call.origin.begin>at || at>=call.origin.end) continue;
      for (const auto id : call.operands) {
        const auto &operand=oracleMacroActual(query,id);
        if (!operand.oracleMacroOperand || operand.origin.begin>at || at>=operand.origin.end) continue;
        oracleMacroOperand=operand.oracleMacroOperand->kind;
        if (oracleMacroOperand==OracleMacroOperandKind::ColumnNames && operand.kind==ExprKind::Call) {
          oracleMacroColumnList=std::any_of(operand.operands.begin(),operand.operands.end(), [&](auto column) {
            const auto range=query.expressions.at(column).origin;
            return range.begin<=at && at<range.end;
          });
          for (const auto arg : call.operands) {
            const auto &descriptor=oracleMacroActual(query,arg).oracleMacroOperand;
            if (descriptor && descriptor->relation) oracleMacroInputTables.push_back(descriptor->relation.get());
          }
        }
        return;
      }
    }
  }
  bool oracleMacroOperandGrammar() {
    if (dialect==Dialect::Oracle && oracleMacroOperand==OracleMacroOperandKind::Scalar && catalog &&
        nameSite.callArgument && !nameSite.callArgument->procedure &&
        !nameSite.callArgument->associationPresent && nameSite.callArgument->precedingNames.empty()) {
      const auto &site=*nameSite.callArgument;
      const auto &context=routineQueryContext ? *routineQueryContext : names;
      if (context.environment==SemanticEnvironment::Sql) {
        const auto candidates=catalog->findRoutines(context,site.routine,false);
        if (candidates.size()==1 && candidates.front().oracleSqlMacro && candidates.front().parameters &&
            site.index<candidates.front().parameters->size() &&
            featureStatus(dialect,options.language,oracleMacroFeature(*candidates.front().oracleSqlMacro))==FeatureStatus::Available)
          oracleMacroOperand=candidates.front().parameters->at(site.index).oracleMacroOperand;
      }
    }
    if (oracleMacroOperand==OracleMacroOperandKind::Scalar) return false;
    if (oracleMacroOperand==OracleMacroOperandKind::Relation) {
      namedCallArgumentGrammar();
      expect=Expect::Relation;
      return true;
    }
    expect=Expect::FixedKeywords;
    if (oracleMacroColumnList) {
      if (!qualifier.empty()) return true;
      std::size_t count=0;
      for (const auto *table : oracleMacroInputTables)
        for (const auto &column : table->columns) {
          stop();
          if (++count>options.maxCatalogEntries) {
            result.truncated=true;
            return true;
          }
          add(column.name, spelling(column.name, quotedPrefix), "macro table column", CompletionKind::Column, 150);
        }
    } else if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      const auto next=nextCompletionToken();
      const bool opened=next!=tokens.end() && isSymbol(*next,"(");
      add("COLUMNS", opened ? "COLUMNS" : "COLUMNS()", "SQL macro column names", CompletionKind::Snippet, 155, opened ? 7 : 8);
    }
    return true;
  }
  void partialScope() {
    std::vector<std::size_t> levels(tokens.size());
    std::vector<std::size_t> open;
    std::size_t at = 0;
    for (; at < tokens.size() && tokens[at].range.begin < result.replacement.begin; ++at) {
      if ((at & 63u) == 0) stop();
      const auto &token = tokens[at];
      levels[at] = open.size();
      if (isSymbol(token, "(")) open.push_back(at);
      else if (isSymbol(token, ")") && !open.empty()) open.pop_back();
    }
    auto level = open.size();
    for (std::size_t i = at; i < tokens.size(); ++i) {
      if ((i & 63u) == 0) stop();
      levels[i] = level;
      if (isSymbol(tokens[i], "(")) ++level;
      else if (isSymbol(tokens[i], ")") && level) --level;
    }
    // Scalar parentheses do not introduce a relation namespace. Walk back to
    // the nearest SELECT whose opening scope still encloses the cursor.
    std::size_t start = 0;
    std::size_t queryLevel = 0;
    for (std::size_t i = at; i > 0;) {
      --i;
      if ((i & 63u) == 0) stop();
      const auto depth = levels[i];
      if (depth > open.size() || (depth && i <= open[depth - 1])) continue;
      if (wordAt(tokens, i, "SELECT") || isSymbol(tokens[i], ";")) {
        start = i;
        queryLevel = depth;
        break;
      }
    }
    static const std::set<std::string> clauses = {
        "WHERE", "GROUP", "HAVING", "ORDER", "WINDOW", "QUALIFY", "LIMIT", "OFFSET",
        "FETCH", "RETURNING", "OUTPUT", "SET", "VALUES", "UNION", "EXCEPT", "INTERSECT",
        "FOR", "LOCK", "END"};
    static const std::set<std::string> joinWords = {
        "JOIN", "LEFT", "RIGHT", "INNER", "OUTER", "CROSS", "FULL", "ON", "USING", "APPLY"};
    const auto canName = [&](std::size_t i) {
      if (i >= tokens.size() || !ident(tokens[i])) return false;
      if (tokens[i].kind == TokenKind::Identifier) return true;
      const auto word = fold(tokens[i].value);
      return !clauses.count(word) && !joinWords.count(word) &&
          word != "FROM" && word != "AS" && word != "SELECT";
    };
    bool fromList = false;
    for (std::size_t i = start; i < tokens.size(); ++i) {
      stop();
      const auto &token = tokens[i];
      if (levels[i] < queryLevel || (levels[i] == queryLevel &&
          (isSymbol(token, ")") || (i != start && isSymbol(token, ";"))))) break;
      if (levels[i] != queryLevel) continue;
      const auto word = token.kind == TokenKind::Word ? fold(token.value) : std::string{};
      if (clauses.count(word)) fromList = false;
      if (word == "FROM" || word == "JOIN" || word == "APPLY") fromList = true;
      if (word != "FROM" && word != "JOIN" && word != "APPLY" &&
          word != "UPDATE" && word != "INTO" && !(fromList && isSymbol(token, ","))) continue;
      std::size_t j = i + 1;
      while (wordAt(tokens, j, "ONLY") || wordAt(tokens, j, "LATERAL") ||
             wordAt(tokens, j, "IGNORE") || wordAt(tokens, j, "LOW_PRIORITY"))
        ++j;
      if (!canName(j)) continue;
      ModelTable table;
      table.name.push_back(canonical(tokens[j++]));
      while (j + 1 < tokens.size() && isSymbol(tokens[j], ".") && ident(tokens[j + 1])) {
        table.name.push_back(canonical(tokens[j + 1]));
        j += 2;
      }
      if (j < tokens.size() && isSymbol(tokens[j], "(") && fromList)
        continue; // An unfinished row function requires its result schema from the parser.
      if (dialect == Dialect::Oracle && options.language.extension == SqlExtension::None &&
          j < tokens.size() && isSymbol(tokens[j], "@"))
        continue; // A local table of the same name cannot describe a remote relation.
      if (wordAt(tokens, j, "AS")) ++j;
      if (canName(j)) table.alias = canonical(tokens[j]);
      auto alias = table.alias.empty() ? table.name.back() : table.alias;
      if (alias == marker) continue;
      if (std::none_of(visible.begin(), visible.end(), [&](const auto &relation) {
            return key(relation.alias) == key(alias);
          }))
        visible.push_back({std::move(alias), std::move(table)});
    }
  }
  bool windowReferenceGrammar() {
    if (windowReference==WindowReference::None) return false;
    const bool copied=windowReference==WindowReference::Copy;
    const bool sqlServer = sqlServerNamedWindowCompletion();
    bool partitions=false,ordering=false,frame=false;
    if (copied && windowOpening && *windowOpening >= 2 &&
        wordAt(before, *windowOpening - 1, "OVER") && sqlServerExactOrderedSetAt(*windowOpening - 2))
      return false;
    if (copied) {
      auto i=std::lower_bound(tokens.begin(),tokens.end(),result.replacement.end,
          [](const Token &token,std::size_t at) { return token.range.begin<at; });
      std::size_t depth=0;
      for (;i!=tokens.end();++i) {
        stop();
        if (isSymbol(*i,"(")) { ++depth; continue; }
        if (isSymbol(*i,")")) {
          if (!depth) break;
          --depth;
          continue;
        }
        if (!depth && i->kind==TokenKind::Word) {
          const auto word=fold(i->value);
          if (word=="FROM" || word=="WHERE" || word=="WINDOW") break;
          partitions|=word=="PARTITION";
          ordering|=word=="ORDER";
          frame|=word=="ROWS" || word=="RANGE" || word=="GROUPS";
        }
      }
    }
    const bool declaration = copied && sqlServer && windowOpening && namedWindowDefinition(*windowOpening);
    if (namedWindowCompletion() && cursorQuery && (sqlServer || !partitions))
      for (const auto &window:cursorQuery->namedWindows) {
        stop();
        if (declaration) {
          const auto declared = canonical(before[*windowOpening - 2]);
          const bool same = options.language.sqlServerCaseSensitiveIdentifiers.value_or(false) ?
              window.name == declared : fold(window.name) == fold(declared);
          if (same) continue;
        }
        if (copied && ((!sqlServer && !window.specification.frameUnit.empty()) ||
            (frame && !window.specification.frameUnit.empty()) ||
            (partitions && window.specification.partitions) ||
            (ordering && !window.specification.ordering.empty()))) continue;
        add(window.name,spelling(window.name,quotedPrefix),"named window in this SELECT",CompletionKind::Alias,155);
      }
    if (copied) {
      if (quotedPrefix) { expect=Expect::FixedKeywords; return true; }
      return false; // Inline clauses remain available at the same cursor site.
    }
    expect=Expect::FixedKeywords;
    if (!quotedPrefix && options.snippets)
      for (const std::string clause:{"PARTITION BY","ORDER BY"}) {
        const auto specification="("+clause+" )";
        add(clause,specification,"inline window specification",CompletionKind::Keyword,140,specification.size()-1);
      }
    return true;
  }
  bool windowGrammar() {
    if (!windowOpening || quotedPrefix || parameterPrefix || !qualifier.empty() ||
        openColumnList()!=windowOpening) return false;
    const auto start=*windowOpening+1,n=before.size();
    const auto word=[&](std::size_t i,std::string_view value) { return wordAt(before,i,value); };
    const auto offer=[&](std::vector<std::string> choices) {
      keywordChoices=std::move(choices);
      expect=Expect::FixedKeywords;
      return true;
    };
    const bool exclusionSupported=dialect==Dialect::PostgreSQL || dialect==Dialect::SQLite;
    const bool nullPlacement=exclusionSupported || dialect==Dialect::Oracle;
    const bool analytic = *windowOpening >= 2 && word(*windowOpening - 1, "OVER") &&
        sqlServerExactOrderedSetAt(*windowOpening - 2);
    if (analytic) {
      if (start == n) return offer({"PARTITION BY"});
      if (n == start + 1 && word(start, "PARTITION")) return offer({"BY"});
      return false;
    }
    if (start==n) return offer({"PARTITION BY","ORDER BY"});
    const auto last=n-1;
    std::optional<std::size_t> frame,separator;
    bool ordered=false,partitioned=false,exclusion=false;
    std::size_t depth=0;
    for (auto i=start;i<n;++i) {
      if ((i&63u)==0) stop();
      if (isSymbol(before[i],"(")) { ++depth; continue; }
      if (isSymbol(before[i],")") && depth) { --depth; continue; }
      if (depth) continue;
      ordered|=word(i,"ORDER") && word(i+1,"BY");
      partitioned|=word(i,"PARTITION") && word(i+1,"BY");
      if (!frame && (word(i,"ROWS") || word(i,"RANGE") || word(i,"GROUPS"))) frame=i;
      if (frame && word(i,"AND")) separator=i;
      exclusion|=word(i,"EXCLUDE");
    }
    if (exclusion) {
      if (!exclusionSupported || !frame) return false;
      if (word(last,"EXCLUDE")) return offer({"NO OTHERS","CURRENT ROW","GROUP","TIES"});
      if (last>start && word(last-1,"EXCLUDE") && word(last,"NO")) return offer({"OTHERS"});
      if (last>start && word(last-1,"EXCLUDE") && word(last,"CURRENT")) return offer({"ROW"});
      return false;
    }
    const auto finishedExpression=[&] {
      const auto &token=before[last];
      if (token.kind==TokenKind::Number || token.kind==TokenKind::String || token.kind==TokenKind::Parameter ||
          isSymbol(token,")") || isSymbol(token,"]")) return true;
      if (!ident(token)) return false;
      for (const auto *operatorWord:{"BY","AND","OR","IS","LIKE","NOT","WHEN","THEN","ELSE","COLLATE"})
        if (word(last,operatorWord)) return false;
      return true;
    };
    if (!frame) {
      if (word(last,"PARTITION") || word(last,"ORDER")) return offer({"BY"});
      if (word(last,"NULLS")) return ordered && nullPlacement?offer({"FIRST","LAST"}):false;
      if (!finishedExpression()) return false;
      if (!ordered)
        return (partitioned || (n==start+1 && ident(before[start])))?offer({"ORDER BY"}):false;
      const bool hasNullPlacement=word(last,"FIRST") || word(last,"LAST");
      std::vector<std::string> choices;
      if (!hasNullPlacement && !word(last,"ASC") && !word(last,"DESC"))
        choices={"ASC","DESC"};
      if (!hasNullPlacement && nullPlacement) {
        choices.push_back("NULLS FIRST");
        choices.push_back("NULLS LAST");
      }
      choices.push_back("ROWS");
      choices.push_back("RANGE");
      if (exclusionSupported) choices.push_back("GROUPS");
      return offer(std::move(choices));
    }

    const bool between=word(*frame+1,"BETWEEN");
    const bool ending=between && separator.has_value();
    const auto begin=ending?*separator+1:*frame+1+std::size_t(between);
    const bool startFollowing=ending && *separator>*frame+1 && word(*separator-1,"FOLLOWING");
    const bool startCurrent=ending && *separator>*frame+1 && word(*separator-1,"ROW");
    if (begin==n) {
      if (ending)
        return startFollowing?offer({"UNBOUNDED FOLLOWING"}):offer({"CURRENT ROW","UNBOUNDED FOLLOWING"});
      if (between) return offer({"UNBOUNDED PRECEDING","CURRENT ROW"});
      return offer({"BETWEEN","UNBOUNDED PRECEDING","CURRENT ROW"});
    }
    if (last==begin && word(last,"UNBOUNDED")) return offer({ending?"FOLLOWING":"PRECEDING"});
    if (last==begin && word(last,"CURRENT")) return offer({"ROW"});
    if (word(last,"PRECEDING") || word(last,"FOLLOWING") || word(last,"ROW")) {
      if (between && !ending) return offer({"AND"});
      if (exclusionSupported) return offer({"EXCLUDE"});
      return false;
    }
    if (finishedExpression()) {
      if (dialect==Dialect::SQLServer && word(*frame,"RANGE")) return offer({});
      if (!between) return offer({"PRECEDING"});
      if (ending && (startFollowing || startCurrent)) return offer({"FOLLOWING"});
      return offer({"PRECEDING","FOLLOWING"});
    }
    return false;
  }
  bool fetchGrammar() {
    const bool sqlServer = dialect == Dialect::SQLServer;
    if ((!sqlServer && dialect != Dialect::PostgreSQL && dialect != Dialect::Oracle) ||
        before.size() < 3) return false;
    const auto word = [&](std::size_t i, std::string_view text) {
      return before[i].kind == TokenKind::Word && fold(before[i].value) == text;
    };
    auto index = before.size() - 1;
    const bool afterWith = word(index, "WITH");
    if (afterWith && sqlServer) return false;
    index -= afterWith;
    if (index < 2 || (!word(index, "ROWS") && !word(index, "ROW"))) return false;
    --index;
    if (before[index].kind == TokenKind::Number || before[index].kind == TokenKind::Parameter) {
      if (index == 0) return false;
      --index;
    }
    if (index < 1 || (!word(index, "FIRST") && !word(index, "NEXT")) || !word(index - 1, "FETCH"))
      return false;
    keywordChoices = afterWith ? std::vector<std::string>{"TIES"} :
                     sqlServer ? std::vector<std::string>{"ONLY"} : std::vector<std::string>{"ONLY", "WITH TIES"};
    expect = Expect::FixedKeywords;
    return true;
  }
  bool selectIntoGrammar() {
    if (!routineHeader || before.empty() ||
        (!mysql(dialect) && dialect != Dialect::PostgreSQL && dialect != Dialect::Oracle)) return false;
    std::size_t start = before.size();
    while (start > 0 && !(before[start - 1].kind == TokenKind::Symbol && before[start - 1].value == ";"))
      --start;
    const auto last = fold(before.back().value);
    if (last != "INTO" && last != "STRICT" && last != "," && last != ".") return false;
    bool query = false, targets = false;
    unsigned depth = 0;
    for (std::size_t i = start; i < before.size(); ++i) {
      if ((i & 255u) == 0) stop();
      const auto &token = before[i];
      if (token.kind == TokenKind::Symbol && token.value == "(") { ++depth; continue; }
      if (token.kind == TokenKind::Symbol && token.value == ")" && depth) { --depth; continue; }
      if (depth || token.kind != TokenKind::Word) continue;
      const auto word = fold(token.value);
      if (!query && (word == "INSERT" || word == "UPDATE" || word == "DELETE" || word == "MERGE"))
        return false;
      if (word == "SELECT") query = true;
      if (query && word == "INTO" && i > start && fold(before[i - 1].value) != "AS" &&
          before[i - 1].value != ".") targets = true;
      else if (targets && (word == "FROM" || word == "WHERE" || word == "GROUP" ||
                           word == "HAVING" || word == "ORDER" || word == "LIMIT" ||
                           word == "OFFSET" || word == "FETCH" || word == "FOR"))
        return false;
    }
    if (!targets) return false;
    expect = Expect::VariableTarget;
    if (dialect == Dialect::MySQL && last == "INTO" && !quotedPrefix && !parameterPrefix)
      keywordChoices = {"OUTFILE", "DUMPFILE"};
    return true;
  }
  bool pgDiagnosticsGrammar() {
    if (!routineHeader || dialect != Dialect::PostgreSQL || before.empty()) return false;
    const auto word = [&](std::size_t i, std::string_view value) {
      return i < before.size() && before[i].kind == TokenKind::Word && fold(before[i].value) == value;
    };
    const auto count = before.size();
    auto start = count;
    while (start > 0 && !word(start - 1, "GET")) {
      const auto &t = before[--start];
      if (t.kind == TokenKind::Symbol && t.value == ";") return false;
    }
    if (!start) return false;
    if (start > 1) {
      const auto previous = start - 2;
      if (!word(previous, "BEGIN") && !word(previous, "THEN") && !word(previous, "ELSE") &&
          !word(previous, "LOOP") &&
          !(before[previous].kind == TokenKind::Symbol && before[previous].value == ";"))
        return false;
    }
    if (start == count) {
      keywordChoices = {"DIAGNOSTICS", "CURRENT DIAGNOSTICS", "STACKED DIAGNOSTICS"};
      expect = Expect::FixedKeywords;
      return true;
    }
    const bool stacked = word(start, "STACKED");
    if (stacked || word(start, "CURRENT")) {
      ++start;
      if (start == count) {
        keywordChoices = {"DIAGNOSTICS"};
        expect = Expect::FixedKeywords;
        return true;
      }
    }
    if (!word(start, "DIAGNOSTICS")) return false;
    if (start + 1 == count || before.back().value == "," || before.back().value == ".") {
      expect = Expect::VariableTarget;
      return true;
    }
    if (before.back().kind != TokenKind::Symbol ||
        (before.back().value != "=" && before.back().value != ":=")) return false;
    const auto area = stacked ? PgDiagnosticArea::Stacked : PgDiagnosticArea::Current;
    for (const auto &field : pgDiagnosticFields)
      if (field.available(area)) keywordChoices.push_back(field.spelling);
    expect = Expect::FixedKeywords;
    return true;
  }
  bool temporalGrammar() {
    if(dialect==Dialect::SQLServer || dialect==Dialect::SQLite || before.empty())return false;
    auto word=[&](std::size_t i){return i<before.size() && before[i].kind==TokenKind::Word?fold(before[i].value):std::string{};};
    auto keywords=[&](std::vector<std::string> words){keywordChoices=std::move(words);expect=Expect::FixedKeywords;return true;};
    std::vector<std::size_t> open;
    for(std::size_t i=0;i<before.size();++i) {
      if((i&255u)==0)stop();
      if(before[i].value=="("){if(open.size()>=256)return false;open.push_back(i);}
      else if(before[i].value==")" && !open.empty())open.pop_back();
    }
    if(!open.empty() && open.back()>0 && word(open.back()-1)=="EXTRACT") {
      const auto start=open.back()+1;
      if(start==before.size()) {
        std::vector<std::string> fields={"YEAR","MONTH","DAY","HOUR","MINUTE","SECOND"};
        if(dialect==Dialect::PostgreSQL)for(auto f:{"CENTURY","DECADE","DOW","DOY","EPOCH","ISODOW","ISOYEAR","JULIAN","MICROSECONDS","MILLENNIUM","MILLISECONDS","QUARTER","TIMEZONE","TIMEZONE_HOUR","TIMEZONE_MINUTE","WEEK"})fields.push_back(f);
        else if(dialect==Dialect::Oracle)for(auto f:{"TIMEZONE_HOUR","TIMEZONE_MINUTE","TIMEZONE_REGION","TIMEZONE_ABBR"})fields.push_back(f);
        else if (dialect == Dialect::Firebird) {
          fields.assign(firebirdExtractFields.begin(), firebirdExtractFields.end());
          if (featureStatus(dialect, options.language, SqlFeature::AtTimeZone) == FeatureStatus::Available)
            fields.insert(fields.end(), firebirdTimeZoneExtractFields.begin(), firebirdTimeZoneExtractFields.end());
        }
        else for(int i=1;i<=static_cast<int>(IntervalUnit::SecondMicrosecond);++i)fields.push_back(intervalUnitName(static_cast<IntervalUnit>(i)));
        return keywords(std::move(fields));
      }
      if(start+1==before.size())return keywords({"FROM"});
      if(word(start+1)=="FROM"){expect=Expect::Expression;return true;}
    }
    // This is a bounded recovery for the qualifier slot, never a substitute
    // for parsing the expression. Incomplete expressions keep ordinary names.
    const auto low=before.size()>256?before.size()-256:0;
    for(std::size_t n=before.size();n>low;--n) {
      const auto head=n-1;
      if(before[head].value==";")break;
      const auto boundary=word(head);
      if(boundary=="SELECT" || boundary=="FROM" || boundary=="WHERE" || boundary=="GROUP" || boundary=="ORDER" || boundary=="HAVING" || boundary=="LIMIT" || boundary=="AS" || boundary=="WHEN" || boundary=="THEN" || boundary=="ELSE" || boundary=="ON")break;
      if(word(head)!="INTERVAL")continue;
      auto i=head+1;if(i>=before.size())return false;
      if(mysql(dialect)) {
        int nesting=0;for(std::size_t j=i;j<before.size();++j){if(before[j].value=="(")++nesting;else if(before[j].value==")")--nesting;}
        const auto &last=before.back();
        for(int u=1;u<=static_cast<int>(IntervalUnit::SecondMicrosecond);++u)
          if(word(before.size()-1)==intervalUnitName(static_cast<IntervalUnit>(u)))return false;
        if(nesting!=0 || (last.kind!=TokenKind::Number && last.kind!=TokenKind::String && !ident(last) && last.value!=")"))return false;
        std::vector<std::string> units;for(int u=1;u<=static_cast<int>(IntervalUnit::SecondMicrosecond);++u)units.push_back(intervalUnitName(static_cast<IntervalUnit>(u)));
        return keywords(std::move(units));
      }
      if(before[i].value=="(") {if(i+2>=before.size() || before[i+2].value!=")")return false;i+=3;}
      if(i>=before.size() || before[i].kind!=TokenKind::String)return false;
      ++i;
      if(i==before.size())return keywords({"YEAR","MONTH","DAY","HOUR","MINUTE","SECOND","AS","FROM"});
      IntervalField leading=IntervalField::None;
      for(int f=1;f<=static_cast<int>(IntervalField::Second);++f)if(word(i)==intervalFieldName(static_cast<IntervalField>(f)))leading=static_cast<IntervalField>(f);
      if(leading==IntervalField::None)return false;
      ++i;
      if(i<before.size() && before[i].value=="(") {while(i<before.size() && before[i].value!=")")++i;if(i==before.size())return false;++i;}
      if(i==before.size())return leading==IntervalField::Second?false:keywords({"TO","AS","FROM"});
      if(word(i)=="TO" && i+1==before.size()) {
        std::vector<std::string> fields;
        for(int f=static_cast<int>(leading)+1;f<=static_cast<int>(IntervalField::Second);++f) {
          if(static_cast<int>(leading)<=static_cast<int>(IntervalField::Month) && f>static_cast<int>(IntervalField::Month))break;
          fields.push_back(intervalFieldName(static_cast<IntervalField>(f)));
        }
        return keywords(std::move(fields));
      }
      return false;
    }
    return false;
  }
  std::optional<std::size_t> openingParenthesis(std::size_t beforeEnd) {
    std::size_t depth=0;
    for (auto i=beforeEnd;i>0;) {
      if ((i&63u)==0) stop();
      const auto &token=before[--i];
      if (token.kind!=TokenKind::Symbol) continue;
      if (token.value==")") ++depth;
      else if (token.value=="(") {
        if (!depth) return i;
        --depth;
      }
    }
    return {};
  }
  std::optional<std::size_t> openColumnList() { return openingParenthesis(before.size()); }
  void excludeEarlierListColumns(std::size_t opening) {
    bool first=true;
    std::size_t depth=0;
    for (std::size_t i=opening+1;i<before.size();++i) {
      if ((i&63u)==0) stop();
      const auto &token=before[i];
      if (!depth && first && ident(token)) {
        assignedColumns.insert(key(canonical(token)));
        first=false;
      }
      if (token.kind!=TokenKind::Symbol) continue;
      if (token.value=="(") ++depth;
      else if (token.value==")" && depth) --depth;
      else if (!depth && token.value==",") first=true;
    }
  }
  bool conflictColumnGrammar() {
    if ((dialect!=Dialect::PostgreSQL && dialect!=Dialect::SQLite) || before.size()<7 ||
        parameterPrefix || !qualifier.empty()) return false;
    const auto word=[&](std::size_t i,std::string_view value) {
      return before[i].kind==TokenKind::Word && fold(before[i].value)==value;
    };
    if ((!word(0,"INSERT") && !word(0,"WITH") && !(dialect==Dialect::SQLite && word(0,"REPLACE"))) || before.back().kind!=TokenKind::Symbol ||
        (before.back().value!="(" && before.back().value!=",")) return false;
    const auto opening=openColumnList();
    if (!opening || *opening<2 || !word(*opening-2,"ON") || !word(*opening-1,"CONFLICT"))
      return false;
    const auto readTarget=[&](const ModelStatement &statement) {
      if (statement.kind!=StatementKind::Insert || statement.conflicts.empty() || !statement.target)
        return false;
      const auto markerName=canonicalIdentifier(dialect,marker,false);
      const auto arm=std::find_if(statement.conflicts.begin(), statement.conflicts.end(), [&](const auto &item) {
        return std::any_of(item.targets.begin(), item.targets.end(), [&](const auto &target) {
          const auto &expression=statement.expressions.at(target.expression);
          return expression.kind==ExprKind::Name && expression.name.size()==1 && expression.name.front()==markerName;
        });
      });
      if (arm==statement.conflicts.end()) return false;
      if (statement.target->definition)
        for (const auto &column:statement.target->definition->columns) listColumns.push_back(column.name);
      for (const auto &target:arm->targets) {
        const auto &expression=statement.expressions.at(target.expression);
        if (expression.kind==ExprKind::Name && expression.name.size()==1 && expression.name.front()!=markerName)
          assignedColumns.insert(key(expression.name.front()));
      }
      return true;
    };
    if (!cursorQuery || !readTarget(*cursorQuery)) {
      const auto endpoint=before[*opening].range.end;
      auto sql=source.substr(base,endpoint-base)+marker+") DO NOTHING";
      const auto parsedConflict=compile(dialect,std::move(sql),options.language,catalog,names);
      if (!parsedConflict->syntaxValid || parsedConflict->model.roots.size()!=1 ||
          !readTarget(parsedConflict->model.at(parsedConflict->model.roots.front()-1))) return false;
    }
    excludeEarlierListColumns(*opening);
    expect=Expect::ColumnList;
    return true;
  }
  bool conflictAssignmentGrammar() {
    const bool mysqlFamily=mysql(dialect);
    const bool openGauss=featureStatus(dialect, options.language, SqlFeature::OpenGaussDuplicateKey)==FeatureStatus::Available;
    const bool standardConflict=(dialect==Dialect::PostgreSQL && !openGauss) || dialect==Dialect::SQLite ||
        featureStatus(dialect, options.language, SqlFeature::OpenGaussOnConflict)==FeatureStatus::Available;
    if ((!mysqlFamily && !openGauss && !standardConflict) ||
        before.size()<7 || parameterPrefix || qualifier.size()>1) return false;
    const auto word=[&](std::size_t i,std::string_view value) {
      return i<before.size() && before[i].kind==TokenKind::Word && fold(before[i].value)==value;
    };
    const auto symbol=[&](std::size_t i,std::string_view value) {
      return i<before.size() && before[i].kind==TokenKind::Symbol && before[i].value==value;
    };
    if (!word(0,"INSERT") && !word(0,"WITH") &&
        !((mysqlFamily || dialect==Dialect::SQLite) && word(0,"REPLACE"))) return false;
    if (!symbol(before.size()-1,",") && !symbol(before.size()-1,".") &&
        !word(before.size()-1,"UPDATE") && !word(before.size()-1,"SET")) return false;
    std::size_t depth=0;
    bool sawConflict=false, duplicateKey=false;
    std::optional<std::size_t> start;
    for (std::size_t i=1;i<before.size();++i) {
      if ((i&63u)==0) stop();
      if (symbol(i,"(")) { ++depth; continue; }
      if (symbol(i,")") && depth) { --depth; continue; }
      if (depth) continue;
      if ((mysqlFamily || openGauss) && word(i,"ON") && word(i+1,"DUPLICATE") &&
          word(i+2,"KEY") && word(i+3,"UPDATE")) {
        duplicateKey=true;
        start=i+4;
        break;
      }
      if (standardConflict) {
        if (word(i,"ON") && word(i+1,"CONFLICT")) {
          sawConflict=true;
          start.reset();
        }
        if (sawConflict && word(i,"DO") && word(i+1,"UPDATE") && word(i+2,"SET")) {
          start=i+3;
        }
      }
    }
    if (!start || (!duplicateKey && !qualifier.empty())) return false;
    auto assignment=*start;
    std::set<std::string> assigned;
    for (std::size_t i=*start;i<before.size();++i) {
      if ((i&63u)==0) stop();
      if (symbol(i,"(")) ++depth;
      else if (symbol(i,")") && depth) --depth;
      else if (!depth && (word(i,"WHERE") || word(i,"RETURNING") || symbol(i,";"))) return false;
      else if (!depth && symbol(i,",")) {
        auto field=assignment;
        if (duplicateKey && field+2<i && ident(before[field]) && symbol(field+1,".")) field+=2;
        if (field+1>=i || !ident(before[field]) || !symbol(field+1,"=")) return false;
        assigned.insert(key(canonical(before[field])));
        assignment=i+1;
      }
    }
    if (depth || (assignment!=before.size() && (!duplicateKey || qualifier.size()!=1 ||
        assignment+2!=before.size() || !ident(before[assignment]) || !symbol(assignment+1,".")))) return false;
    const auto readTarget=[&](const ModelStatement &statement) {
      const auto action=duplicateKey?ConflictClause::Action::DuplicateKey:ConflictClause::Action::Update;
      if (statement.kind!=StatementKind::Insert || !statement.target ||
          statement.target->name.empty()) return false;
      const auto &target=*statement.target;
      if (!qualifier.empty() && key(qualifier.front())!=key(target.alias.empty()?target.name.back():target.alias))
        return false;
      const auto markerName=canonicalIdentifier(dialect,marker,false);
      const auto arm=std::find_if(statement.conflicts.begin(), statement.conflicts.end(), [&](const auto &item) {
        return item.action==action && std::any_of(item.assignments.begin(),item.assignments.end(), [&](const auto &update) {
          return std::any_of(update.targets.begin(),update.targets.end(), [&](auto id) {
            const auto &field=statement.expressions.at(id);
            return !field.name.empty() && field.name.back()==markerName;
          });
        });
      });
      if (arm==statement.conflicts.end()) return false;
      columnListTarget=target.name;
      if (openGauss && duplicateKey && target.definition && options.language.openGaussMode &&
          options.language.openGaussMode != OpenGaussMode::MySql) {
        const auto &table=*target.definition;
        if (table.primaryKeyKnown)
          for (const auto &column : table.primaryKey) assigned.insert(key(column));
        for (const auto &columns : table.strictUniqueKeys)
          for (const auto &column : columns) assigned.insert(key(column));
      }
      for (const auto &update:arm->assignments)
        for (const auto id:update.targets) {
          const auto &field=statement.expressions.at(id);
          if (!field.name.empty() && field.name.back()!=markerName) assigned.insert(key(field.name.back()));
        }
      return true;
    };
    if (!cursorQuery || !readTarget(*cursorQuery)) {
      const auto endpoint=before[*start-1].range.end;
      auto sql=source.substr(base,endpoint-base)+" "+marker+"=0";
      const auto parsedUpdate=compile(dialect,std::move(sql),options.language,catalog,names);
      if (!parsedUpdate->syntaxValid || parsedUpdate->model.roots.size()!=1 ||
          !readTarget(parsedUpdate->model.at(parsedUpdate->model.roots.front()-1))) return false;
    }
    assignedColumns=std::move(assigned);
    expect=Expect::WriteColumn;
    if (openGauss && duplicateKey && *start==before.size())
      add("NOTHING", "NOTHING", "keep the existing conflicting row", CompletionKind::Keyword, 143);
    return true;
  }
  bool openGaussDuplicateGrammar() {
    if (featureStatus(dialect, options.language, SqlFeature::OpenGaussDuplicateKey)!=FeatureStatus::Available ||
        before.empty() || quotedPrefix || parameterPrefix || !qualifier.empty() || !wordAt(before, 0, "INSERT"))
      return false;
    std::size_t depth=0;
    const auto word=[&](std::size_t i, std::string_view spelling) {
      return i<before.size() && wordAt(before, i, spelling);
    };
    for (std::size_t i=1; i<before.size(); ++i) {
      if ((i&63u)==0) stop();
      if (isSymbol(before[i],"(")) { ++depth; continue; }
      if (isSymbol(before[i],")") && depth) { --depth; continue; }
      if (depth || !word(i,"ON") || !word(i+1,"DUPLICATE")) continue;
      const auto completed=before.size()-i;
      if (completed==2) keywordChoices={"KEY UPDATE"};
      else if (completed==3 && word(i+2,"KEY")) keywordChoices={"UPDATE"};
      else if (completed==4 && word(i+2,"KEY") && word(i+3,"UPDATE")) keywordChoices={"NOTHING"};
      else if (completed>4 && word(i+2,"KEY") && word(i+3,"UPDATE") && isSymbol(before.back(),"=")) {
        add("VALUES", "VALUES()", "column of the proposed insert row", CompletionKind::Snippet, 156, 7);
        return false;
      } else return false;
      expect=Expect::FixedKeywords;
      return true;
    }
    return false;
  }
  bool conflictActionGrammar() {
    const bool sqlite = dialect == Dialect::SQLite;
    const bool openGauss = featureStatus(dialect, options.language, SqlFeature::OpenGaussOnConflict)==FeatureStatus::Available;
    const auto select = featureStatus(dialect, options.language, SqlFeature::PostgresConflictSelect);
    if ((!sqlite && !openGauss && select == FeatureStatus::Unavailable) || before.empty() ||
        !qualifier.empty() || quotedPrefix || parameterPrefix)
      return false;
    const auto word = [&](std::size_t i, std::string_view spelling) {
      return i < before.size() && wordAt(before, i, spelling);
    };
    std::size_t depth = 0;
    bool insert = false;
    std::optional<std::size_t> conflict, action;
    for (std::size_t i = 0; i < before.size(); ++i) {
      if ((i & 63u) == 0) stop();
      if (isSymbol(before[i], "(")) { ++depth; continue; }
      if (isSymbol(before[i], ")") && depth) { --depth; continue; }
      if (depth) continue;
      insert |= word(i, "INSERT") || word(i, "REPLACE");
      if (insert && word(i, "ON") && word(i + 1, "CONFLICT")) {
        conflict = i;
        action.reset();
      }
      if (conflict && word(i, "DO")) action = i;
      if (word(i, "RETURNING")) return false;
    }
    if (!conflict || depth) return false;
    const auto last = before.size() - 1;
    const auto targetAt = *conflict + 2;
    const bool target = targetAt < before.size() &&
        (isSymbol(before[targetAt], "(") || (word(targetAt, "ON") && word(targetAt + 1, "CONSTRAINT")));
    if (action == last) {
      keywordChoices = {"NOTHING"};
      if (sqlite || target) keywordChoices.push_back("UPDATE SET");
      if (target && select == FeatureStatus::Available) keywordChoices.push_back("SELECT");
    } else if (word(last, "UPDATE") && last > *conflict && word(last - 1, "DO"))
      keywordChoices = {"SET"};
    else if (word(last, "CONFLICT") && last == *conflict + 1)
      keywordChoices = sqlite ? std::vector<std::string>{"DO NOTHING", "DO UPDATE SET"} :
                                std::vector<std::string>{"ON CONSTRAINT", "DO NOTHING"};
    else if (select == FeatureStatus::Available && action && word(*action + 1, "SELECT")) {
      const auto after = *action + 2;
      if (before.size() == after)
        keywordChoices = {"RETURNING", "WHERE", "FOR UPDATE", "FOR NO KEY UPDATE", "FOR SHARE", "FOR KEY SHARE"};
      else if (!word(after, "FOR")) return false;
      else if (last == after)
        keywordChoices = {"UPDATE", "NO KEY UPDATE", "SHARE", "KEY SHARE"};
      else if (last == after + 1 && word(last, "NO")) keywordChoices = {"KEY UPDATE"};
      else if (last == after + 1 && word(last, "KEY")) keywordChoices = {"SHARE"};
      else if (last == after + 2 && word(after + 1, "NO") && word(last, "KEY")) keywordChoices = {"UPDATE"};
      else if ((last == after + 1 && (word(last, "SHARE") || word(last, "UPDATE"))) ||
               (last == after + 2 && word(after + 1, "KEY") && word(last, "SHARE")) ||
               (last == after + 3 && word(after + 1, "NO") && word(after + 2, "KEY") && word(last, "UPDATE")))
        keywordChoices = {"RETURNING", "WHERE"};
      else return false;
    } else return false;
    expect = Expect::FixedKeywords;
    return true;
  }
  bool postgresReturningGrammar() {
    if (dialect != Dialect::PostgreSQL || !usesCoreSqlGrammar(options.language.extension) ||
        !options.language.postgresAtLeast(18) ||
        before.empty() || !qualifier.empty() || quotedPrefix || parameterPrefix) return false;
    std::size_t depth = 0;
    std::optional<std::size_t> returning;
    const auto word = [&](std::size_t i, std::string_view spelling) {
      return i < before.size() && wordAt(before, i, spelling);
    };
    for (std::size_t i = 0; i < before.size(); ++i) {
      if ((i & 63u) == 0) stop();
      if (isSymbol(before[i], "(")) { ++depth; continue; }
      if (isSymbol(before[i], ")") && depth) { --depth; continue; }
      if (!depth && word(i, "RETURNING")) returning = i;
    }
    if (!returning) return false;
    const std::size_t last = before.size() - 1, after = *returning + 1;
    if (last == *returning) {
      add("WITH", "WITH (OLD AS old_row, NEW AS new_row)", "rename the previous and current rows",
          CompletionKind::Keyword, 140, 13, 7);
      return false;
    }
    if (!word(after, "WITH")) return false;
    if (last == after) {
      add("(OLD AS …, NEW AS …)", "(OLD AS old_row, NEW AS new_row)", "return both row versions",
          CompletionKind::Snippet, 150, 8, 7);
      expect = Expect::FixedKeywords;
      return true;
    }
    if (!isSymbol(before[after + 1], "(") || !depth) return false;
    for (std::size_t i = after + 2; i <= last; ++i)
      if (isSymbol(before[i], ")")) return false;
    if (last == after + 1 || isSymbol(before.back(), ",")) {
      bool old = false, next = false;
      for (std::size_t i = after + 2; i < last; ++i) {
        old |= word(i, "OLD") && word(i + 1, "AS");
        next |= word(i, "NEW") && word(i + 1, "AS");
      }
      if (!old) keywordChoices.push_back("OLD AS");
      if (!next) keywordChoices.push_back("NEW AS");
    } else if ((last == after + 2 || isSymbol(before[last - 1], ",")) &&
               (word(last, "OLD") || word(last, "NEW"))) keywordChoices = {"AS"};
    expect = Expect::FixedKeywords;
    return true;
  }
  bool postgresIdentityOverrideGrammar() {
    if (dialect != Dialect::PostgreSQL || !usesCoreSqlGrammar(options.language.extension) ||
        !options.language.postgresAtLeast(10) ||
        before.empty() || quotedPrefix || parameterPrefix || !qualifier.empty()) return false;
    const auto word = [&](std::size_t i, std::string_view spelling) {
      return i < before.size() && wordAt(before, i, spelling);
    };
    std::size_t depth = 0;
    bool merge = false, insert = false;
    std::optional<std::size_t> overriding;
    for (std::size_t i = 0; i < before.size(); ++i) {
      if ((i & 63u) == 0) stop();
      if (isSymbol(before[i], "(")) { ++depth; continue; }
      if (isSymbol(before[i], ")") && depth) { --depth; continue; }
      if (depth) continue;
      merge |= word(i, "MERGE");
      if (word(i, "INSERT")) { insert = true; overriding.reset(); }
      if (!insert) continue;
      if (word(i, "OVERRIDING")) overriding = i;
      if (word(i, "VALUES") || word(i, "SELECT") || word(i, "DEFAULT") || word(i, "RETURNING") || word(i, "WHEN")) {
        insert = false;
        overriding.reset();
      }
    }
    if (!insert || depth) return false;
    const auto last = before.size() - 1;
    if (!overriding && fold(prefix).rfind("OV", 0) == 0) {
      add("OVERRIDING", "OVERRIDING ", "identity value policy for INSERT", CompletionKind::Keyword, 145);
      return false;
    }
    if (!overriding) return false;
    if (last == *overriding) keywordChoices = {"SYSTEM VALUE", "USER VALUE"};
    else if (last == *overriding + 1 && (word(last, "SYSTEM") || word(last, "USER"))) keywordChoices = {"VALUE"};
    else if (last == *overriding + 2 && word(last, "VALUE"))
      keywordChoices = merge ? std::vector<std::string>{"VALUES"} : std::vector<std::string>{"VALUES", "SELECT", "WITH"};
    else return false;
    expect = Expect::FixedKeywords;
    return true;
  }
  bool postgresCteTraversalGrammar() {
    if (dialect != Dialect::PostgreSQL || !usesCoreSqlGrammar(options.language.extension) ||
        !options.language.postgresAtLeast(14) || before.size() < 5 || parameterPrefix || !qualifier.empty()) return false;
    const auto size = before.size();
    const auto word = [&](std::size_t i, std::string_view value) { return i < size && wordAt(before, i, value); };
    const auto symbol = [&](std::size_t i, std::string_view value) { return i < size && isSymbol(before[i], value); };
    if (!word(0, "WITH") || !word(1, "RECURSIVE")) return false;
    const auto offer = [&](std::vector<std::string> choices) {
      if (!quotedPrefix) keywordChoices = std::move(choices);
      expect = Expect::FixedKeywords;
      return true;
    };
    const auto close = [&](std::size_t start) -> std::size_t {
      std::size_t depth = 0;
      for (auto i = start; i < size; ++i) {
        if ((i & 63u) == 0) stop();
        if (symbol(i, "(")) ++depth;
        else if (symbol(i, ")") && --depth == 0) return i + 1;
      }
      return size + 1;
    };
    const auto entryPoint = [&](std::size_t from) {
      const auto next = nextCompletionToken();
      return next == tokens.end() || !wordAt(tokens, std::size_t(next - tokens.begin()), from ? "CYCLE" : "SEARCH");
    };
    std::size_t i = 2;
    while (i < size) {
      stop();
      if (!ident(before[i])) return false;
      const auto name = canonical(before[i++]);
      if (symbol(i, "(")) i = close(i);
      if (!word(i++, "AS")) return false;
      if (word(i, "NOT")) ++i;
      if (word(i, "MATERIALIZED")) ++i;
      if (!symbol(i, "(")) return false;
      const auto bodyStart = i + 1;
      const auto bodyEnd = i = close(i);
      if (i > size) return false;
      if (symbol(i, ",")) { ++i; continue; }
      const auto recursiveBody = [&] {
        bool self = false, unionQuery = false;
        for (auto k = bodyStart; k + 1 < bodyEnd; ++k) {
          if ((k & 63u) == 0) stop();
          unionQuery |= word(k, "UNION");
          self |= ident(before[k]) && canonical(before[k]) == name;
        }
        return self && unionQuery;
      };
      if (i == size) {
        if (!quotedPrefix && recursiveBody() && entryPoint(0)) {
          add("SEARCH", "SEARCH ", "recursive CTE traversal order", CompletionKind::Keyword, 170);
          add("CYCLE", "CYCLE ", "detect repeated keys in a recursive CTE", CompletionKind::Keyword, 170);
        }
        return false;
      }
      const auto keyList = [&]() -> bool {
        std::set<std::string> used;
        while (true) {
          if (i == size) {
            if (!recursiveBody()) { offer({}); return false; }
            const auto begin = before.front().range.begin;
            const auto end = before[bodyEnd - 1].range.end;
            auto sql = source.substr(begin, end - begin) + " SELECT * FROM " + quote(dialect, name);
            const auto parsed = compile(dialect, std::move(sql), options.language, catalog, names);
            if (!parsed->model.roots.empty()) {
              const auto &root = parsed->model.at(parsed->model.roots.front() - 1);
              if (!root.ctes.empty() && root.ctes.back().name == name && root.ctes.back().definition) {
                for (const auto &column : root.ctes.back().definition->columns) listColumns.push_back(column.name);
              }
            }
            assignedColumns = std::move(used);
            columnListDetail = "output column of this recursive CTE";
            expect = Expect::ColumnList;
            return false;
          }
          if (!ident(before[i]) || word(i, "SET")) return false;
          used.insert(key(canonical(before[i++])));
          if (!symbol(i, ",")) break;
          ++i;
        }
        if (i == size) { offer({"SET"}); return false; }
        return word(i++, "SET");
      };
      if (word(i, "SEARCH")) {
        ++i;
        if (i == size) return offer({"DEPTH FIRST", "BREADTH FIRST"});
        if (!word(i, "DEPTH") && !word(i, "BREADTH")) return false;
        if (++i == size) return offer({"FIRST"});
        if (!word(i++, "FIRST")) return false;
        if (i == size) return offer({"BY"});
        if (!word(i++, "BY")) return false;
        if (!keyList()) return expect == Expect::FixedKeywords || expect == Expect::ColumnList;
        if (i == size) return offer({});
        if (!ident(before[i++])) return false;
        if (i == size) {
          if (entryPoint(1)) add("CYCLE", "CYCLE ", "detect repeated keys in a recursive CTE", CompletionKind::Keyword, 170);
          return false;
        }
      }
      if (word(i, "CYCLE")) {
        ++i;
        if (!keyList()) return expect == Expect::FixedKeywords || expect == Expect::ColumnList;
        if (i == size) return offer({});
        if (!ident(before[i++])) return false;
        if (i == size) return offer({"TO", "USING"});
        if (word(i, "TO")) {
          const auto trailingConstant = [&](std::string_view terminator) {
            if (++i == size) { offer({"TRUE", "FALSE", "NULL"}); return false; }
            for (; i < size && !word(i, terminator); ++i) {
              if ((i & 63u) == 0) stop();
              if (word(i, "SELECT") || word(i, "INSERT") || word(i, "UPDATE") || word(i, "DELETE")) return false;
            }
            if (i == size) { offer({std::string(terminator)}); return false; }
            return true;
          };
          if (!trailingConstant("DEFAULT") || !trailingConstant("USING")) return expect == Expect::FixedKeywords;
        }
        if (!word(i++, "USING")) return false;
        if (i == size) return offer({});
        if (!ident(before[i++])) return false;
      }
      if (!symbol(i, ",")) return false;
      ++i;
    }
    return false;
  }
  bool hintWord(std::size_t at, std::string_view spelling) const {
    return at < before.size() && wordAt(before, at, spelling);
  }
  bool hintSymbol(std::size_t at, std::string_view spelling) const {
    return at < before.size() && isSymbol(before[at], spelling);
  }
  bool mysqlIndexHintMethod(std::size_t i) const {
    return hintWord(i, "USE") || hintWord(i, "FORCE") || hintWord(i, "IGNORE");
  }
  bool mysqlIndexHintWord(std::size_t i) const { return hintWord(i, "INDEX") || hintWord(i, "KEY"); }
  bool mysqlIndexHintScoped(std::size_t i) const { return hintWord(i, "ORDER") || hintWord(i, "GROUP"); }
  std::optional<std::size_t> hintListOpening(std::size_t end) {
    std::size_t depth = 0;
    while (end > 0) {
      if ((end & 63u) == 0) stop();
      --end;
      if (hintSymbol(end, ")")) ++depth;
      else if (hintSymbol(end, "(") && depth && --depth == 0) return end;
    }
    return {};
  }
  std::optional<std::size_t> mysqlIndexHintHeader(std::size_t end) const {
    if (end >= 2 && mysqlIndexHintWord(end - 1) && mysqlIndexHintMethod(end - 2)) return end - 2;
    if (end >= 4 && hintWord(end - 1, "JOIN") && hintWord(end - 2, "FOR") &&
        mysqlIndexHintWord(end - 3) && mysqlIndexHintMethod(end - 4)) return end - 4;
    if (end >= 5 && hintWord(end - 1, "BY") && mysqlIndexHintScoped(end - 2) && hintWord(end - 3, "FOR") &&
        mysqlIndexHintWord(end - 4) && mysqlIndexHintMethod(end - 5)) return end - 5;
    return {};
  }
  std::vector<std::string> hintedTableName(std::size_t end, StatementKind *site = nullptr) {
    const bool sqlite = dialect == Dialect::SQLite;
    const bool sqlServer = dialect == Dialect::SQLServer;
    while (!sqlite && !sqlServer && end && hintSymbol(end - 1, ")")) {
      const auto open = hintListOpening(end);
      if (!open) return {};
      const auto previous = mysqlIndexHintHeader(*open);
      if (!previous) break;
      end = *previous;
    }
    const auto relationStart = [&](std::size_t begin) {
      if (!begin) return false;
      auto previous = begin - 1;
      if (sqlServer && hintSymbol(previous, ")")) {
        const auto open = hintListOpening(previous + 1);
        if (!open || !*open || !hintWord(*open - 1, "TOP")) return false;
        previous = *open - 1;
        if (!previous) return false;
        --previous;
      }
      while (previous && (hintWord(previous, "LOW_PRIORITY") || hintWord(previous, "IGNORE") ||
          hintWord(previous, "ROLLBACK") || hintWord(previous, "ABORT") || hintWord(previous, "REPLACE") ||
          hintWord(previous, "FAIL") || hintWord(previous, "OR"))) --previous;
      if (hintWord(previous, "UPDATE")) { if (site) *site = StatementKind::Update; return true; }
      if (sqlServer && (hintWord(previous, "INSERT") || hintWord(previous, "DELETE") || hintWord(previous, "MERGE"))) {
        if (site) *site = hintWord(previous, "INSERT") ? StatementKind::Insert :
            hintWord(previous, "DELETE") ? StatementKind::Delete : StatementKind::Merge;
        return true;
      }
      if (hintWord(previous, "JOIN") || hintWord(previous, "STRAIGHT_JOIN") || (sqlServer && hintWord(previous, "APPLY")))
        return true;
      const bool into = sqlServer && hintWord(previous, "INTO");
      if (!into && !hintWord(previous, "FROM") && !hintWord(previous, "USING") && !hintSymbol(previous, ",")) return false;
      const bool afterFrom = hintWord(previous, "FROM");
      const bool usingDelete = hintWord(previous, "USING");
      const auto from = previous;
      while (previous) {
        --previous;
        if ((previous & 63u) == 0) stop();
        if (hintSymbol(previous, ")")) {
          const auto open = hintListOpening(previous + 1);
          if (!open) return false;
          if (const auto hint = mysqlIndexHintHeader(*open)) previous = *hint;
          else previous = *open;
          continue;
        }
        if (hintWord(previous, "SELECT")) return !usingDelete && !into;
        if (sqlServer && hintWord(previous, "INSERT")) {
          if (site && into) *site = StatementKind::Insert;
          return into;
        }
        if (sqlServer && hintWord(previous, "MERGE")) {
          if (site && into) *site = StatementKind::Merge;
          return into || usingDelete;
        }
        if (hintWord(previous, "UPDATE")) return !into && !usingDelete && (!afterFrom || sqlite || sqlServer);
        if (hintWord(previous, "DELETE")) {
          if (sqlServer && afterFrom && site) {
            auto target = previous + 1;
            if (hintWord(target, "TOP") && hintSymbol(target + 1, "(")) {
              target += 2;
              while (target < from && !hintSymbol(target, ")")) ++target;
              if (target < from) ++target;
            }
            if (target == from) *site = StatementKind::Delete;
          }
          if (sqlServer) return !into && !usingDelete;
          if (!afterFrom || supportsDeleteTargetIndexHints(dialect)) return true;
          auto target = previous + 1;
          while (target < from && (hintWord(target, "LOW_PRIORITY") || hintWord(target, "QUICK") ||
                 hintWord(target, "IGNORE"))) ++target;
          return target < from;
        }
        if (hintSymbol(previous, "(") || hintWord(previous, "SET") || hintWord(previous, "WHERE") ||
            hintWord(previous, "ORDER") || hintWord(previous, "GROUP") || hintWord(previous, "HAVING") ||
            hintWord(previous, "LIMIT") || hintWord(previous, "RETURNING")) return false;
      }
      return false;
    };
    const auto afterName = [&](std::size_t finish) -> std::vector<std::string> {
      if (!sqlite && !sqlServer && finish && hintSymbol(finish - 1, ")")) {
        const auto open = hintListOpening(finish);
        if (open && *open && hintWord(*open - 1, "PARTITION")) finish = *open - 1;
      }
      if (!finish || !ident(before[finish - 1])) return {};
      auto begin = finish - 1;
      while (begin >= 2 && hintSymbol(begin - 1, ".") && ident(before[begin - 2])) begin -= 2;
      if (!relationStart(begin)) return {};
      std::vector<std::string> result;
      for (auto i = begin; i < finish; i += 2) result.push_back(canonical(before[i]));
      return result;
    };
    auto name = afterName(end);
    if (name.empty() && end && ident(before[end - 1]))
      name = afterName(end >= 2 && hintWord(end - 2, "AS") ? end - 2 : end - 1);
    return name;
  }
  bool addTableIndexCompletions(const std::vector<std::string> &table,
                               const std::optional<std::size_t> &list) {
    if (table.empty()) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (!catalog) return true;
    if (cursorQuery && std::any_of(cursorQuery->tables.begin(), cursorQuery->tables.end(), [&](const auto &r) {
          return r.query && r.name == table;
        })) return true;
    auto candidates = catalog->listTableIndexes(names, table, options.maxCatalogEntries + 1);
    if (candidates.size() > options.maxCatalogEntries) {
      candidates.resize(options.maxCatalogEntries);
      result.truncated = true;
    }
    std::set<std::string> used;
    if (list)
      for (auto i = *list + 1; i < before.size(); ++i)
        if (ident(before[i])) used.insert(fold(before[i].value));
    for (const auto &name : candidates) {
      stop();
      if (!used.count(fold(name)))
        add(name, mysql(dialect) && !quotedPrefix && fold(name) == "PRIMARY" ? "PRIMARY" : spelling(name, quotedPrefix),
            "index on " + table.back(), CompletionKind::Index, 170);
    }
    return true;
  }
  bool finishHintKeywords(std::vector<std::string> words) {
    if (quotedPrefix) return false;
    keywordChoices = std::move(words);
    expect = Expect::FixedKeywords;
    return true;
  }
  bool sqlServerTableHintGrammar() {
    const auto size = before.size();
    using H = SqlServerTableHintKind;
    std::size_t depth = 0;
    for (auto i = size; i > 0;) {
      --i;
      if ((i & 63u) == 0) stop();
      if (hintSymbol(i, ")")) { ++depth; continue; }
      if (!hintSymbol(i, "(")) continue;
      if (depth) { --depth; continue; }
      if (!i || !hintWord(i - 1, "WITH")) continue;
      auto site = StatementKind::Select;
      const auto table = hintedTableName(i - 1, &site);
      if (table.empty()) break;
      std::vector<H> prior;
      std::optional<H> active;
      std::size_t head = 0;
      for (std::size_t k = i + 1; k < size; ++k) {
        if ((k & 63u) == 0) stop();
        if (hintSymbol(k, "(")) ++depth;
        else if (hintSymbol(k, ")") && depth) --depth;
        else if (!depth && hintSymbol(k, ",")) active.reset();
        else if (!depth && before[k].kind == TokenKind::Word &&
                 !(active == H::Index && k == head + 2 && hintSymbol(head + 1, "="))) {
          if (const auto entry = sqlServerTableHintKind(fold(before[k].value))) {
            prior.push_back(*entry);
            active = entry;
            head = k;
          }
        }
      }
      if (active == H::Index && (depth == 1 || (head + 2 == size && hintSymbol(head + 1, "="))))
        return addTableIndexCompletions(table, openColumnList());
      if (active == H::ForceSeek && depth == 1 && head + 2 == size)
        return addTableIndexCompletions(table, {});
      if (active == H::ForceSeek && depth == 2) {
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        const auto list = openColumnList();
        if (!list || *list != head + 3 || !ident(before[head + 2]) || !catalog) return true;
        const auto index = canonical(before[head + 2]);
        const auto key = catalog->tableIndexKeys(names, table, index);
        std::size_t used = 0;
        for (auto k = *list + 1; k < size; k += 2, ++used)
          if (used >= key.size() || !catalog->columnNameEquals(key[used], canonical(before[k]))) return true;
        if (used < key.size())
          add(key[used], spelling(key[used], quotedPrefix), "next key of " + index, CompletionKind::Column, 170);
        return true;
      }
      if (depth || (active == H::SpatialWindowMaxCells && hintSymbol(size - 1, "=")))
        return finishHintKeywords({});
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (quotedPrefix) return true;
      const bool write = site == StatementKind::Insert || site == StatementKind::Update || site == StatementKind::Delete;
      for (std::size_t k = 0; k < static_cast<std::size_t>(H::KeepIdentity); ++k) {
        const auto kind = static_cast<H>(k);
        if (std::find(prior.begin(), prior.end(), kind) != prior.end() ||
            std::any_of(prior.begin(), prior.end(), [&](H earlier) { return sqlServerTableHintConflict(earlier, kind); }))
          continue;
        if ((write || site == StatementKind::Merge) && (kind == H::NoLock || kind == H::ReadUncommitted)) continue;
        if (write && (kind == H::Index || kind == H::ForceScan)) continue;
        if (site == StatementKind::Insert && (kind == H::ReadPast || kind == H::ReadCommittedLock)) continue;
        const std::string keyword(sqlServerTableHintName(kind));
        if (kind == H::Index) {
          const auto next = nextCompletionToken();
          const bool hasArguments = next != tokens.end() && (isSymbol(*next, "(") || isSymbol(*next, "="));
          add(keyword, hasArguments ? keyword : keyword + " ()", "select indexes for this source",
              CompletionKind::Keyword, 155, hasArguments ? keyword.size() : keyword.size() + 2);
        } else if (kind == H::SpatialWindowMaxCells)
          add(keyword, keyword + " = ", "spatial cells (1 to 8192)", CompletionKind::Keyword, 145);
        else
          add(keyword, keyword, "SQL Server table hint", CompletionKind::Keyword, 150);
      }
      return true;
    }
    if (quotedPrefix) return false;
    if (hintWord(size - 1, "WITH") && !hintedTableName(size - 1).empty()) {
      const auto next = nextCompletionToken();
      if (next == tokens.end() || !isSymbol(*next, "("))
        add("()", "()", "table hints", CompletionKind::Snippet, 145, 1);
      return finishHintKeywords({});
    }
    if (!hintedTableName(size).empty()) {
      const auto next = nextCompletionToken();
      const bool hasList = next != tokens.end() && isSymbol(*next, "(");
      add("WITH", hasList ? "WITH" : "WITH ()", "SQL Server table hints", CompletionKind::Keyword, 145, hasList ? 4 : 6);
    }
    return false;
  }
  bool tableIndexHintGrammar() {
    const bool sqlite = dialect == Dialect::SQLite;
    const bool sqlServer = dialect == Dialect::SQLServer;
    if ((!sqlite && !sqlServer && !supportsMySqlIndexHints(dialect, options.language.extension)) ||
        before.size() < 2 || parameterPrefix || !qualifier.empty()) return false;
    if (sqlServer) return sqlServerTableHintGrammar();
    const auto size = before.size();
    if (sqlite) {
      if (hintWord(size - 2, "INDEXED") && hintWord(size - 1, "BY"))
        return addTableIndexCompletions(hintedTableName(size - 2), {});
      if (hintWord(size - 1, "INDEXED") && !hintedTableName(size - 1).empty()) return finishHintKeywords({"BY"});
      if (hintWord(size - 1, "NOT") && !hintedTableName(size - 1).empty()) return finishHintKeywords({"INDEXED"});
      if (!quotedPrefix && !hintedTableName(size).empty()) {
        add("INDEXED BY", "INDEXED BY ", "require an index for this table", CompletionKind::Keyword, 145);
        add("NOT INDEXED", "NOT INDEXED", "exclude indexes for this table", CompletionKind::Keyword, 145);
      }
      return false;
    }
    if (const auto list = openColumnList())
      if (const auto start = mysqlIndexHintHeader(*list))
        return addTableIndexCompletions(hintedTableName(*start), list);
    if (quotedPrefix) return false;
    if (mysqlIndexHintMethod(size - 1) && !hintedTableName(size - 1).empty()) return finishHintKeywords({"INDEX", "KEY"});
    if (size >= 3 && hintWord(size - 1, "FOR") && mysqlIndexHintWord(size - 2) && mysqlIndexHintMethod(size - 3) &&
        !hintedTableName(size - 3).empty()) return finishHintKeywords({"JOIN", "ORDER BY", "GROUP BY"});
    if (size >= 4 && mysqlIndexHintScoped(size - 1) && hintWord(size - 2, "FOR") && mysqlIndexHintWord(size - 3) &&
        mysqlIndexHintMethod(size - 4) && !hintedTableName(size - 4).empty()) return finishHintKeywords({"BY"});
    if (const auto start = mysqlIndexHintHeader(size); start && !hintedTableName(*start).empty()) {
      const auto next = nextCompletionToken();
      if (next == tokens.end() || !isSymbol(*next, "("))
        add("()", "()", "index list", CompletionKind::Snippet, 145, 1);
      return size - *start == 2 ? finishHintKeywords({"FOR JOIN", "FOR ORDER BY", "FOR GROUP BY"}) : finishHintKeywords({});
    }
    if (!hintedTableName(size).empty())
      for (const auto *clause : {"USE INDEX", "FORCE INDEX", "IGNORE INDEX"})
        add(clause, std::string(clause) + " ", "choose indexes for this table", CompletionKind::Keyword, 145);
    return false;
  }
  bool sqliteMaintenanceGrammar() {
    if (dialect != Dialect::SQLite || before.empty() || parameterPrefix) return false;
    const bool vacuum = hintWord(0, "VACUUM");
    const bool analyze = hintWord(0, "ANALYZE");
    if (!vacuum && !analyze && !hintWord(0, "REINDEX")) return false;
    const auto size = before.size();
    if (vacuum) {
      if ((size >= 2 && hintWord(1, "INTO")) || (size >= 3 && hintWord(2, "INTO"))) {
        if (!hintWord(size - 1, "INTO")) return false;
        if (!quotedPrefix && options.snippets)
          add("'backup.sqlite'", "'backup.sqlite'", "destination filename expression", CompletionKind::Snippet, 150, 1, 13);
        expect = Expect::Expression;
        return true;
      }
      if (!qualifier.empty()) { expect = Expect::FixedKeywords; return true; }
      if (size == 1) {
        for (const auto *schema : {"main", "temp"})
          add(schema, spelling(schema, quotedPrefix), "SQLite schema", CompletionKind::Schema, 140);
        if (!quotedPrefix) keywordChoices = {"INTO"};
        expect = Expect::FixedKeywords;
        return true;
      }
      if (size == 2 && (ident(before[1]) || before[1].kind == TokenKind::String))
        return finishHintKeywords({"INTO"});
      expect = Expect::FixedKeywords;
      return true;
    }
    if (size == 1 || (size == 3 && qualifier.size() == 1 && hintSymbol(2, "."))) {
      if (qualifier.empty()) {
        for (const auto *schema : {"main", "temp"})
          add(schema, spelling(schema, quotedPrefix) + (analyze ? "" : "."),
              "SQLite schema", CompletionKind::Schema, 140);
        if (!analyze && !quotedPrefix) {
          for (const auto *collation : {"BINARY", "NOCASE", "RTRIM"})
            add(collation, collation, "SQLite collation", CompletionKind::Keyword, 135);
          add("EXPRESSIONS", "EXPRESSIONS", "rebuild expression indexes (SQLite 3.53+)", CompletionKind::Keyword, 130);
        }
      }
      expect = Expect::Relation;
      objects(CatalogObjectKind::Index);
      return true;
    }
    expect = Expect::FixedKeywords;
    return true;
  }
  bool mysqlPartitionGrammar() {
    if (dialect != Dialect::MySQL || options.language.extension != SqlExtension::None || before.size() < 2 ||
        parameterPrefix || !qualifier.empty()) return false;
    const auto word = [&](std::size_t i, std::string_view spelling) {
      return i < before.size() && wordAt(before, i, spelling);
    };
    if (!word(0, "CREATE") || !word(1, "TABLE")) {
      if (quotedPrefix || (!word(0, "SELECT") && !word(0, "DELETE") && !word(0, "UPDATE") &&
          !word(0, "INSERT") && !word(0, "REPLACE") && !word(0, "WITH"))) return false;
      auto table = before.size() - 1;
      if (!ident(before[table])) return false;
      while (table >= 2 && isSymbol(before[table - 1], ".") && ident(before[table - 2])) table -= 2;
      if (table && (word(table - 1, "FROM") || word(table - 1, "JOIN") || word(table - 1, "UPDATE") ||
          ((word(0, "INSERT") || word(0, "REPLACE")) && word(table - 1, "INTO")))) {
        const auto end = skipHorizontal(result.replacement.end);
        const bool alreadyOpen = end < source.size() && source[end] == '(';
        add("PARTITION", alreadyOpen ? "PARTITION" : "PARTITION ()", "select partitions of this table",
            CompletionKind::Keyword, 145, alreadyOpen ? 9 : 11);
      }
      return false;
    }
    if (before.size() < 5) return false;
    const auto offer = [&](std::vector<std::string> choices) {
      if (quotedPrefix) return false;
      const auto typed = fold(prefix);
      if (!typed.empty() && std::none_of(choices.begin(), choices.end(), [&](const auto &choice) {
            return choice.rfind(typed, 0) == 0;
          })) return false;
      keywordChoices = std::move(choices);
      expect = Expect::FixedKeywords;
      return true;
    };
    std::size_t depth = 0, bodyEnd = 0, clause = before.size();
    for (std::size_t i = 2; i < before.size(); ++i) {
      if ((i & 63u) == 0) stop();
      if (isSymbol(before[i], "(")) { ++depth; continue; }
      if (isSymbol(before[i], ")") && depth) {
        if (!--depth && !bodyEnd) bodyEnd = i;
      } else if (!depth && bodyEnd && word(i, "PARTITION")) { clause = i; break; }
      else if (!depth && (word(i, "AS") || word(i, "SELECT"))) return false;
    }
    const auto last = before.size() - 1;
    if (!bodyEnd) return false;
    if (clause == before.size()) return last == bodyEnd && !prefix.empty() && offer({"PARTITION BY"});
    if (last == clause) return offer({"BY"});
    if (!word(clause + 1, "BY")) return false;
    if (last == clause + 1) return offer({"RANGE", "LIST", "HASH", "KEY", "LINEAR"});
    auto method = clause + 2;
    if (word(method, "LINEAR") && last == method) return offer({"HASH", "KEY"});
    if (word(method, "LINEAR")) ++method;
    const bool range = word(method, "RANGE"), list = word(method, "LIST");
    const bool columnsMode = word(method + 1, "COLUMNS"), key = word(method, "KEY");
    if (last == method && (range || list)) return offer({"COLUMNS"});
    const auto nextOpen = [&](std::size_t index) {
      for (; index < before.size() && !isSymbol(before[index], "("); ++index)
        if ((index & 63u) == 0) stop();
      return index;
    };
    const auto afterKey = [&](std::size_t open) {
      depth = 1;
      auto close = open + 1;
      for (; close < before.size() && depth; ++close) {
        if ((close & 63u) == 0) stop();
        if (isSymbol(before[close], "(")) ++depth;
        if (isSymbol(before[close], ")")) --depth;
      }
      return close;
    };
    const auto keyCompletions = [&](std::size_t opening, bool fieldsOnly) {
      const auto endpoint = before[clause].range.begin;
      const auto declaration = compile(dialect, source.substr(base, endpoint - base), options.language, catalog, names);
      if (!declaration->syntaxValid || declaration->model.roots.size() != 1) return false;
      const auto &table = declaration->model.queries.at(declaration->model.roots.front() - 1);
      if (!table.ddl || table.ddl->object != ObjectKind::Table) return false;
      for (const auto &column : table.ddl->definitions) listColumns.push_back(column.name);
      if (fieldsOnly) excludeEarlierListColumns(opening);
      else if (!quotedPrefix) {
        const auto end = skipHorizontal(result.replacement.end);
        const bool alreadyOpen = end < source.size() && source[end] == '(';
        for (const std::string function : {"YEAR", "TO_DAYS", "TO_SECONDS", "UNIX_TIMESTAMP", "MOD"})
          add(function, alreadyOpen ? function : function + "()", "partition key function", CompletionKind::Function,
              110, function.size() + (alreadyOpen ? 0 : 1));
      }
      columnListDetail = "column declared in this table";
      expect = Expect::ColumnList;
      return true;
    };
    const auto opening = nextOpen(method + 1);
    if (opening == before.size()) return false;
    const auto close = afterKey(opening);
    if (depth) return keyCompletions(opening, columnsMode || key);
    if (close == before.size())
      return offer((range || list) ? std::vector<std::string>{"PARTITIONS", "SUBPARTITION BY"}
                                   : std::vector<std::string>{"PARTITIONS"});
    const auto tail = word(close, "PARTITIONS") && close + 1 < before.size() &&
        before[close + 1].kind == TokenKind::Number ? close + 2 : close;
    if ((range || list) && tail == before.size()) return offer({"SUBPARTITION BY"});
    bool subpartition = false;
    auto definition = tail;
    if ((range || list) && word(tail, "SUBPARTITION")) {
      subpartition = true;
      if (last == tail) return offer({"BY"});
      if (!word(tail + 1, "BY")) return false;
      auto subMethod = tail + 2;
      if (last == tail + 1) return offer({"HASH", "KEY", "LINEAR"});
      if (word(subMethod, "LINEAR")) {
        if (last == subMethod) return offer({"HASH", "KEY"});
        ++subMethod;
      }
      const auto subOpening = nextOpen(subMethod + 1);
      if (subOpening == before.size()) return false;
      definition = afterKey(subOpening);
      if (depth) return keyCompletions(subOpening, word(subMethod, "KEY"));
      if (definition == before.size()) return offer({"SUBPARTITIONS"});
    }
    definition = nextOpen(definition);
    if (definition == before.size()) return false;
    depth = 1;
    std::optional<std::size_t> part, subDefinition;
    for (std::size_t i = definition + 1; i < before.size(); ++i) {
      if ((i & 63u) == 0) stop();
      if (isSymbol(before[i], "(")) {
        if (subpartition && depth == 1 && part && i > *part + 1 &&
            !word(i - 1, "THAN") && !word(i - 1, "IN"))
          subDefinition = i;
        ++depth;
      } else if (isSymbol(before[i], ")") && depth) {
        if (--depth == 1) subDefinition.reset();
      } else if (depth == 1 && word(i, "PARTITION")) {
        part = i;
      }
    }
    if (depth == 1 && (!part || isSymbol(before.back(), ","))) return offer({"PARTITION"});
    if (depth == 2 && subDefinition && (last == *subDefinition || isSymbol(before.back(), ",")))
      return offer({"SUBPARTITION"});
    if (!part) return false;
    if (last == *part + 1 && (range || list)) return offer({range ? "VALUES LESS THAN" : "VALUES IN"});
    if (last == *part + 2 && word(last, "VALUES") && (range || list)) return offer({range ? "LESS THAN" : "IN"});
    if (range && word(last, "LESS")) return offer({"THAN"});
    if (range && ((word(last, "THAN") && !columnsMode) ||
        (depth == 2 && (isSymbol(before.back(), "(") || isSymbol(before.back(), ",")))))
      return offer({"MAXVALUE"});
    return false;
  }
  bool indexColumnGrammar() {
    if (before.size()<2 || parameterPrefix || !qualifier.empty()) return false;
    const auto symbol=[&](std::size_t i,std::string_view spelling) {
      return before[i].kind==TokenKind::Symbol && before[i].value==spelling;
    };
    const auto word=[&](std::size_t i,std::string_view spelling) {
      return i<before.size() && before[i].kind==TokenKind::Word && fold(before[i].value)==spelling;
    };
    if (!word(0,"CREATE")) return false;
    const bool inlineTable=mysql(dialect) && (word(1,"TABLE") ||
        (word(1,"TEMPORARY") && word(2,"TABLE")));
    const auto last=before.size()-1;
    const bool special = hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlSpecialIndex);
    const auto specialWord = [&](std::size_t i) { return word(i, "FULLTEXT") || word(i, "SPATIAL"); };
    if (special && !quotedPrefix && specialWord(last) &&
        ((inlineTable && openColumnList()) || last == 1)) {
      keywordChoices = inlineTable ? std::vector<std::string>{"INDEX", "KEY"} : std::vector<std::string>{"INDEX"};
      expect = Expect::FixedKeywords;
      return true;
    }
    const bool standalone=word(1,"INDEX") ||
        ((word(1,"UNIQUE") || (special && specialWord(1))) && word(2,"INDEX"));
    if (!inlineTable && !standalone) return false;
    if (standalone && special && word(1,"FULLTEXT") && !quotedPrefix && !openColumnList()) {
      if (word(last,"WITH") && last && symbol(last-1,")")) {
        keywordChoices = {"PARSER"};
        expect = Expect::FixedKeywords;
        return true;
      }
      if (symbol(last,")")) add("WITH PARSER", "WITH PARSER ", "name a full-text parser plugin", CompletionKind::Keyword, 145);
    }
    const bool yugabyte = options.language.extension == SqlExtension::YugabyteDb;
    if (standalone && yugabyte && word(last, "INDEX") && !quotedPrefix &&
        !prefix.empty() && std::string_view("NONCONCURRENTLY").substr(0, prefix.size()) == fold(prefix)) {
      keywordChoices = {"NONCONCURRENTLY"};
      expect = Expect::FixedKeywords;
      return true;
    }
    if (before.size()<6) return false;
    const bool includeAvailable=dialect==Dialect::PostgreSQL || dialect==Dialect::SQLServer;
    const bool cockroach = options.language.extension == SqlExtension::CockroachDb;
    const auto splitAvailable = [](const ModelDdl &ddl) {
      return ddl.object == ObjectKind::Index &&
          !ddl.predicate && !ddl.tabletCount && ddl.yugabyteSplitPoints.empty() &&
          (ddl.indexMethod.empty() || ddl.indexMethod.back() == "lsm" ||
           ddl.indexMethod.back() == "btree");
    };
    if (standalone && yugabyte && !quotedPrefix) {
      const bool afterSplit = word(last, "SPLIT");
      const bool afterAt = last >= 1 && word(last, "AT") && word(last - 1, "SPLIT");
      const bool afterCount = last >= 2 && before[last].kind == TokenKind::Number &&
                             word(last - 1, "INTO") && word(last - 2, "SPLIT");
      if ((afterSplit || afterAt || afterCount) && !openColumnList()) {
        const auto split = afterSplit ? last : afterAt ? last - 1 : last - 2;
        const auto parsed = compile(dialect, source.substr(base, before[split].range.begin - base),
                                    options.language, catalog, names);
        if (parsed->syntaxValid && parsed->model.roots.size() == 1) {
          const auto &statement = parsed->model.at(parsed->model.roots.front() - 1);
          if (statement.ddl && splitAvailable(*statement.ddl)) {
            const bool range = statement.ddl->yugabyteIndexHasRangePrefix();
            if (afterSplit || (afterAt && range) || (afterCount && !range)) {
              keywordChoices = {afterSplit ? (range ? "AT VALUES" : "INTO") : afterAt ? "VALUES" : "TABLETS"};
              expect = Expect::FixedKeywords;
              return true;
            }
          }
        }
      }
      const auto typedKeyword = fold(prefix);
      if (!typedKeyword.empty() && std::string_view("HASH").substr(0, typedKeyword.size()) == typedKeyword &&
          openColumnList() && (ident(before[last]) || symbol(last, ")"))) {
        auto partial = source.substr(base, before[last].range.end - base);
        partial += ")";
        const auto parsed = compile(dialect, std::move(partial), options.language, catalog, names);
        if (parsed->syntaxValid && parsed->model.roots.size() == 1) {
          const auto &statement = parsed->model.at(parsed->model.roots.front() - 1);
          if (statement.ddl && splitAvailable(*statement.ddl) && !statement.ddl->keys.empty() &&
              (statement.ddl->keys.front().yugabyteHashGroupSize == statement.ddl->keys.size() ||
               (statement.ddl->keys.size() == 1 &&
                statement.ddl->keys.front().yugabyteOrder == YugabyteIndexOrder::Implicit))) {
            keywordChoices = {"HASH"};
            expect = Expect::FixedKeywords;
            return true;
          }
        }
      }
      const auto point = openColumnList();
      if (point && *point >= 4 && (symbol(last, "(") || symbol(last, ","))) {
        const auto split = openingParenthesis(*point);
        if (split && *split >= 3 && word(*split - 3, "SPLIT") &&
            word(*split - 2, "AT") && word(*split - 1, "VALUES")) {
          keywordChoices = {"MINVALUE", "MAXVALUE"};
          expect = Expect::FixedKeywords;
          punctuationCompletion = true;
          return true;
        }
      }
    }
    auto tail = last;
    bool nulls = false, nullsNot = false;
    if (dialect == Dialect::PostgreSQL && !cockroach && options.language.postgresAtLeast(15)) {
      nulls = word(last, "NULLS");
      nullsNot = last > 0 && word(last, "NOT") && word(last - 1, "NULLS");
      if (nulls) --tail;
      if (nullsNot) tail -= 2;
    }
    if (standalone && includeAvailable && !quotedPrefix && symbol(tail,")")) {
      const auto parsedIndex=compile(dialect,source.substr(base,before[tail].range.end-base),
                                     options.language,catalog,names);
      if (!parsedIndex->syntaxValid || parsedIndex->model.roots.size()!=1) return false;
      const auto &statement=parsedIndex->model.at(parsedIndex->model.roots.front()-1);
      if (!statement.ddl || statement.ddl->object!=ObjectKind::Index || statement.ddl->predicate)
        return false;
      keywordChoices = {"WHERE"};
      const auto &ddl = *statement.ddl;
      if (yugabyte && splitAvailable(ddl))
        keywordChoices.push_back(ddl.yugabyteIndexHasRangePrefix() ? "SPLIT AT VALUES" : "SPLIT INTO");
      if (nulls || nullsNot) {
        if (ddl.postgresIndexNullsDistinct || !ddl.postgresIndexStorage.empty() || !ddl.tablespace.empty())
          return false;
        keywordChoices = nullsNot ? std::vector<std::string>{"DISTINCT"} :
                                   std::vector<std::string>{"DISTINCT", "NOT DISTINCT"};
        expect = Expect::FixedKeywords;
        return true;
      }
      if (cockroach) {
        if (ddl.includeColumns.empty() && ddl.postgresIndexStorage.empty() && ddl.tablespace.empty())
          keywordChoices.insert(keywordChoices.begin(), {"STORING", "COVERING", "INCLUDE"});
      } else if (dialect == Dialect::PostgreSQL) {
        if (ddl.tablespace.empty()) {
          keywordChoices.insert(keywordChoices.begin(), "TABLESPACE");
          if (ddl.postgresIndexStorage.empty()) {
            keywordChoices.insert(keywordChoices.begin(), "WITH");
            if (options.language.postgresAtLeast(15) && !ddl.postgresIndexNullsDistinct) {
              if (ddl.unique) keywordChoices.insert(keywordChoices.begin(), "NULLS NOT DISTINCT");
              keywordChoices.insert(keywordChoices.begin(), "NULLS DISTINCT");
            }
          }
        }
        if (options.language.postgresAtLeast(11) && ddl.includeColumns.empty() &&
            !ddl.postgresIndexNullsDistinct && ddl.postgresIndexStorage.empty() && ddl.tablespace.empty())
          keywordChoices.insert(keywordChoices.begin(), "INCLUDE");
      } else if (ddl.includeColumns.empty()) keywordChoices.insert(keywordChoices.begin(), "INCLUDE");
      expect=Expect::FixedKeywords;
      return true;
    }
    if (!symbol(last,"(") && !symbol(last,",")) return false;
    const auto opening=openColumnList();
    if (!opening || *opening<4) return false;
    auto head=*opening;
    const bool hashGroup = standalone && yugabyte && symbol(head - 1, "(");
    if (hashGroup) --head;
    const bool includeList = standalone && includeAvailable && (word(head-1,"INCLUDE") ||
        (cockroach && (word(head-1,"STORING") || word(head-1,"COVERING"))));
    if (inlineTable) {
      if (head>=3 && word(head-2,"USING") && (word(head-1,"BTREE") || word(head-1,"HASH")))
        head-=2;
      const auto indexWord=[&](std::size_t i) { return word(i,"KEY") || word(i,"INDEX"); };
      if (head>=2 && (indexWord(head-1) || (special && specialWord(head - 1)))) --head;
      else if (head>=3 && indexWord(head-2) && ident(before[head-1])) head-=2;
      else if (head>=3 && special && specialWord(head-2) && ident(before[head-1])) head-=2;
      else return false;
      if (head && (word(head-1,"UNIQUE") || (special && specialWord(head - 1)))) --head;
      if (!head || (!symbol(head-1,",") && !symbol(head-1,"("))) return false;
    }
    std::size_t listDepth=0;
    for (std::size_t i=0;i<head;++i) {
      if ((i&63u)==0) stop();
      if (symbol(i,"(")) ++listDepth;
      else if (symbol(i,")")) {
        if (!listDepth) return false;
        --listDepth;
      }
    }
    if (listDepth!=(inlineTable?1u:0u)) return false;

    const auto expectedObject=inlineTable?ObjectKind::Table:ObjectKind::Index;
    const auto fromDefinition=[&](const ModelStatement &table) {
      if (table.kind!=StatementKind::Create || !table.ddl || table.ddl->object!=expectedObject) return;
      if (!table.tables.empty() && table.tables.front().definition) {
        for (const auto &column:table.tables.front().definition->columns)
          listColumns.push_back(column.name);
      } else if (inlineTable)
        for (const auto &column:table.ddl->definitions) listColumns.push_back(column.name);
      if (includeList) {
        if (cockroach && !table.tables.empty() && table.tables.front().definition &&
            table.tables.front().definition->primaryKeyKnown)
          for (const auto &column : table.tables.front().definition->primaryKey)
            assignedColumns.insert(key(column));
        for (const auto &part:table.ddl->keys) {
          if (!part.expression || part.expression>=table.expressions.size()) continue;
          const auto &expression=table.expressions[part.expression];
          if (expression.kind==ExprKind::Name && expression.name.size()==1)
            assignedColumns.insert(key(expression.name.front()));
        }
        for (const auto &column:table.ddl->includeColumns)
          assignedColumns.insert(key(column));
      }
    };
    if (cursorQuery) fromDefinition(*cursorQuery);
    if (listColumns.empty() && (!inlineTable || symbol(head-1,","))) {
      const auto *snapshot=declarations?static_cast<const CatalogSnapshot *>(declarations.get()):catalog;
      const auto end=inlineTable?before[head-1].range.begin:before[head].range.end;
      auto partial=source.substr(base,end-base);
      partial+=inlineTable?")":"__nvd_index_column__)";
      const auto definition=compile(dialect,std::move(partial),options.language,snapshot,names);
      if (!inlineTable && !definition->syntaxValid) return false;
      if (definition->syntaxValid && !definition->model.roots.empty())
        fromDefinition(definition->model.at(definition->model.roots.front()-1));
    }

    excludeEarlierListColumns(*opening);
    indexExpressionList = standalone && !includeList &&
                          (dialect == Dialect::PostgreSQL || dialect == Dialect::SQLite);
    expect=Expect::ColumnList;
    return true;
  }
  bool constraintColumnGrammar() {
    if (before.size() < 6 || parameterPrefix || !qualifier.empty()) return false;
    const bool columnSlot = isSymbol(before.back(), "(") || isSymbol(before.back(), ",") || nameSite.postgresPeriodColumn;
    const bool yugabyte = options.language.extension == SqlExtension::YugabyteDb;
    if (!columnSlot && !yugabyte) return false;
    const auto word=[&](std::size_t i,std::string_view spelling) {
      return i<before.size() && before[i].kind==TokenKind::Word && fold(before[i].value)==spelling;
    };
    const auto symbol=[&](std::size_t i,std::string_view spelling) {
      return i<before.size() && before[i].kind==TokenKind::Symbol && before[i].value==spelling;
    };
    if (!word(0,"CREATE")) return false;
    std::size_t at=1;
    while (word(at,"TEMP") || word(at,"TEMPORARY") || word(at,"UNLOGGED") || word(at,"GLOBAL")) ++at;
    if (!word(at++,"TABLE")) return false;
    if (word(at,"IF") && word(at+1,"NOT") && word(at+2,"EXISTS")) at+=3;
    if (at>=before.size() || !ident(before[at++])) return false;
    while (symbol(at,".")) {
      ++at;
      if (at>=before.size() || !ident(before[at++])) return false;
    }
    if (!symbol(at,"(")) return false;
    auto list = openColumnList();
    if (!list || *list <= at + 1) return false;
    const bool hashList = yugabyte && symbol(*list - 1, "(") &&
        *list >= 3 && word(*list - 2, "KEY") && word(*list - 3, "PRIMARY");
    if (hashList) --*list;
    auto head=*list-1;
    if (word(head,"KEY")) {
      --head;
      if (!word(head,"PRIMARY") && !word(head,"FOREIGN") &&
          !(mysql(dialect) && word(head,"UNIQUE"))) return false;
    } else if (!word(head,"UNIQUE")) return false;

    std::size_t item=at+1,depth=1;
    for (auto i=item;i<head;++i) {
      if ((i&63u)==0) stop();
      if (symbol(i,"(")) ++depth;
      else if (symbol(i,")")) {
        if (depth==1) return false;
        --depth;
      } else if (depth==1 && symbol(i,",")) item=i+1;
    }
    if (depth!=1 || (item!=head && !(item+2==head && word(item,"CONSTRAINT") && ident(before[item+1]))))
      return false;

    const bool yugabyteKey = yugabyte && word(head, "PRIMARY");
    if (!columnSlot) {
      if (!yugabyteKey || hashList || quotedPrefix) return false;
      const auto last = before.size() - 1;
      if (symbol(last, ")") && symbol(*list + 1, "(")) keywordChoices = {"HASH"};
      else if (word(last, "NULLS")) keywordChoices = {"FIRST", "LAST"};
      else if (word(last, "ASC") || word(last, "DESC"))
        keywordChoices = {"NULLS FIRST", "NULLS LAST"};
      else if (ident(before[last]) && (symbol(last - 1, "(") || symbol(last - 1, ","))) {
        keywordChoices = {"ASC", "DESC", "NULLS FIRST", "NULLS LAST"};
        if (last == *list + 1) keywordChoices.push_back("HASH");
      } else return false;
      expect = Expect::FixedKeywords;
      return true;
    }

    const auto readColumns=[&](const ModelStatement &statement) {
      if (!statement.ddl || statement.kind!=StatementKind::Create || statement.ddl->object!=ObjectKind::Table)
        return;
      for (const auto &column:statement.ddl->definitions)
        if (!nameSite.postgresPeriodColumn || possiblePostgresPeriodType(resolveDeclaredType(column.type, dialect).type))
          listColumns.push_back(column.name);
    };
    if (cursorQuery) readColumns(*cursorQuery);
    if (listColumns.empty() && item>at+1) {
      const auto end=before[item-1].range.begin;
      const auto prefix=compile(dialect,source.substr(base,end-base)+")",options.language,catalog,names);
      if (prefix->syntaxValid && prefix->model.roots.size()==1)
        readColumns(prefix->model.at(prefix->model.roots.front()-1));
    }
    if (yugabyteKey) {
      for (auto i = *list + 1; i < before.size(); ++i) {
        if ((i & 63u) == 0) stop();
        if (ident(before[i]) && (symbol(i - 1, "(") || symbol(i - 1, ",")))
          assignedColumns.insert(key(canonical(before[i])));
      }
    } else {
      excludeEarlierListColumns(*list);
    }
    auto next=std::lower_bound(tokens.begin(),tokens.end(),result.replacement.end,
        [](const Token &token,std::size_t offset) { return token.range.begin<offset; });
    const auto skipComments=[&] {
      while (next!=tokens.end() && next->kind==TokenKind::Comment) ++next;
    };
    skipComments();
    while (next!=tokens.end() && next->kind==TokenKind::Symbol && next->value==",") {
      stop();
      ++next;
      skipComments();
      if (next==tokens.end() || !ident(*next)) break;
      assignedColumns.insert(key(canonical(*next++)));
      skipComments();
    }
    columnListDetail="column declared in this table";
    expect=Expect::ColumnList;
    return true;
  }
  bool writeColumnGrammar() {
    if (before.size() < 3 || parameterPrefix) return false;
    const auto word = [&](std::size_t i, std::string_view spelling) {
      return i < before.size() && before[i].kind == TokenKind::Word &&
             fold(before[i].value) == spelling;
    };
    const auto symbol = [&](std::size_t i, std::string_view spelling) {
      return i < before.size() && before[i].kind == TokenKind::Symbol &&
             before[i].value == spelling;
    };
    const bool upsert = hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::CockroachUpsert);
    const auto insertWord = [&](std::size_t i) { return word(i, "INSERT") || (upsert && word(i, "UPSERT")); };
    std::size_t statement = 0, depth = 0;
    for (std::size_t i = 0; i < before.size(); ++i) {
      if (symbol(i, "(")) ++depth;
      else if (symbol(i, ")") && depth) --depth;
      else if (symbol(i, ";") && !depth) statement = i + 1;
    }
    if (word(statement, "WITH")) {
      depth = 0;
      for (++statement; statement < before.size(); ++statement) {
        if (symbol(statement, "(")) ++depth;
        else if (symbol(statement, ")") && depth) --depth;
        else if (!depth && (insertWord(statement) || word(statement, "UPDATE"))) break;
      }
    }
    const bool insert = insertWord(statement) || (mysql(dialect) && word(statement, "REPLACE"));
    const bool update = word(statement, "UPDATE");
    if (!insert && !update) return false;
    std::size_t at = statement + 1;
    if (mysql(dialect)) {
      while (word(at, "LOW_PRIORITY") || word(at, "HIGH_PRIORITY") ||
             word(at, "DELAYED") || word(at, "IGNORE")) ++at;
    }
    if (insert && word(at, "INTO")) ++at;
    if (dialect == Dialect::PostgreSQL && word(at, "ONLY")) ++at;
    if (at == before.size() || !ident(before[at])) return false;
    std::vector<std::string> target{canonical(before[at++])};
    while (symbol(at, ".") && at + 1 < before.size() && ident(before[at + 1])) {
      target.push_back(canonical(before[at + 1]));
      at += 2;
    }
    std::string alias = target.back();
    if (word(at, "AS") && at + 1 < before.size() && ident(before[at + 1])) {
      alias = canonical(before[at + 1]);
      at += 2;
    } else if (update && at + 1 < before.size() && ident(before[at]) && word(at + 1, "SET")) {
      alias = canonical(before[at++]);
    }
    std::set<std::string> assigned;
    if (insert) {
      if (!qualifier.empty() || !symbol(at++, "(")) return false;
      while (at < before.size()) {
        if (!ident(before[at]) || !symbol(at + 1, ",")) return false;
        assigned.insert(key(canonical(before[at])));
        at += 2;
      }
    } else {
      if (!word(at++, "SET")) return false;
      std::size_t start = at;
      depth = 0;
      for (; at < before.size(); ++at) {
        if (symbol(at, "(") || symbol(at,"[")) ++depth;
        else if ((symbol(at, ")") || symbol(at,"]")) && depth) --depth;
        else if (!depth && (word(at, "WHERE") || word(at, "FROM") ||
                            word(at, "RETURNING") || word(at, "OUTPUT") ||
                            word(at, "ORDER") || word(at, "LIMIT"))) return false;
        else if (!depth && symbol(at, ",")) {
          // Only record syntactically simple assignments. Tuple assignment
          // and qualified multi-table UPDATE stay with ordinary completion.
          std::size_t column = start;
          if (mysql(dialect) && ident(before[start]) && symbol(start + 1, "."))
            column += 2;
          if (column + 1 >= at || !ident(before[column]) || !symbol(column + 1, "="))
            return false;
          assigned.insert(key(canonical(before[column])));
          start = at + 1;
        }
      }
      if (start != before.size()) {
        if (!mysql(dialect) || qualifier.size() != 1 || start + 2 != before.size() ||
            key(qualifier.front()) != key(alias)) return false;
      }
    }
    if (cursorQuery && cursorQuery->targetReference &&
        cursorQuery->targetReference->name == target &&
        cursorQuery->kind == (insert ? StatementKind::Insert : StatementKind::Update)) {
      const auto identifierMarker = canonicalIdentifier(dialect, marker, false);
      const auto record = [&](const std::string &column) {
        if (column != identifierMarker) assigned.insert(key(column));
      };
      if (insert)
        for (const auto &column : cursorQuery->columns) record(column);
      else
        for (const auto &assignment : cursorQuery->assignments)
          for (auto id : assignment.targets) {
            const auto &column = cursorQuery->expressions.at(id);
            if (!column.name.empty() && (column.name.size() == 1 || key(column.name.front()) == key(alias)))
              record(column.name.back());
          }
      if (cursorQuery->target) target = cursorQuery->target->name;
    }
    columnListTarget = std::move(target);
    assignedColumns = std::move(assigned);
    expect = Expect::WriteColumn;
    return true;
  }
  bool outputIntoGrammar() {
    if (dialect!=Dialect::SQLServer || parameterPrefix) return false;
    std::optional<std::size_t> destination;
    bool dml=false, output=false, merge=false;
    std::size_t depth=0;
    for (std::size_t i=0;i<before.size();++i) {
      if ((i&63u)==0) stop();
      const auto &token=before[i];
      if (isSymbol(token,"(")) ++depth;
      else if (isSymbol(token,")") && depth) --depth;
      else if (!depth) {
        if (isSymbol(token,";") ||
            (!merge && (wordAt(before,i,"SELECT") || wordAt(before,i,"VALUES") || wordAt(before,i,"DEFAULT"))) ||
            (destination && (wordAt(before,i,"WHERE") || wordAt(before,i,"FROM")))) {
          dml=output=merge=false;
          destination.reset();
        } else if (wordAt(before,i,"MERGE")) {
          dml=merge=true;
        } else if (wordAt(before,i,"INSERT") || wordAt(before,i,"UPDATE") || wordAt(before,i,"DELETE")) {
          dml=true;
        } else if (dml && wordAt(before,i,"OUTPUT")) {
          output=true;
          destination.reset();
        } else if (output && wordAt(before,i,"INTO")) {
          output=false;
          destination=i+1;
        }
      }
    }
    if (!destination) return false;
    auto at=*destination;
    std::vector<std::string> target;
    while (at<before.size() && ident(before[at])) {
      target.push_back(canonical(before[at++]));
      if (at==before.size() || !isSymbol(before[at],".")) break;
      ++at;
    }
    if (at==before.size()) {
      if (!target.empty() && qualifier.empty()) return false;
      objectKind=CatalogObjectKind::Table;
      expect=Expect::CatalogObject;
      return true;
    }
    const auto open=openColumnList();
    if (target.empty() || !open || at!=*open) return false;
    for (auto i=at+1;i<before.size();i+=2)
      assignedColumns.insert(key(canonical(before[i])));
    bool comma=false;
    for (const auto &token:tokens) {
      if (token.range.begin<result.replacement.end || token.kind==TokenKind::Comment) continue;
      stop();
      if (isSymbol(token,",")) comma=true;
      else if (comma && ident(token)) {
        assignedColumns.insert(key(canonical(token)));
        comma=false;
      } else break;
    }
    columnListTarget=std::move(target);
    expect=Expect::WriteColumn;
    return true;
  }
  bool referenceColumnGrammar() {
    const auto open = openColumnList();
    if (!open || *open < 2) return false;
    const auto word = [&](std::size_t i, std::string_view spelling) {
      return i < before.size() && before[i].kind == TokenKind::Word && fold(before[i].value) == spelling;
    };
    if (!word(0,"CREATE") && !word(0,"ALTER")) return false;
    std::size_t table = 1;
    if (word(0,"CREATE"))
      while (word(table,"GLOBAL") || word(table,"TEMPORARY") || word(table,"TEMP") || word(table,"UNLOGGED"))
        ++table;
    if (!word(table,"TABLE")) return false;
    std::vector<std::string> target;
    auto at = *open;
    while (at > table + 1 && ident(before[at - 1])) {
      target.push_back(canonical(before[--at]));
      if (at <= table + 1 || before[at - 1].kind != TokenKind::Symbol || before[at - 1].value != ".")
        break;
      --at;
    }
    if (target.empty() || !at || !word(at - 1,"REFERENCES")) return false;
    std::reverse(target.begin(), target.end());
    columnListTarget = std::move(target);
    const auto end = before.size() - std::size_t(nameSite.postgresPeriodColumn);
    for (auto i = *open + 1; i < end; i += 2)
      assignedColumns.insert(key(canonical(before[i])));
    expect = Expect::ReferenceColumn;
    return true;
  }
  void targetColumns() {
    if (columnListTarget.empty() || nameSite.informixRemoteRelation) return;
    const auto *snapshot=alterActions?static_cast<const CatalogSnapshot *>(alterActions.get()):catalog;
    std::optional<NameResolutionContext> scoped;
    if (nameSite.informixDatabase) {
      scoped = names;
      scoped->database = *nameSite.informixDatabase;
    }
    const auto &lookup = scoped ? *scoped : names;
    const bool googleStream = nameSite.spannerStreamSelectedColumns &&
                              options.language.extension == SqlExtension::Spanner;
    const auto table = !nameSite.sqlServerOutputIntoLocal && snapshot
        ? googleStream ? findSpannerGoogleRelation(*snapshot, names, columnListTarget, [&] { stop(); })
                       : snapshot->findTable(lookup, columnListTarget)
        : std::optional<TableDefinition>{};
    std::unordered_set<std::string> googleSelected;
    if (googleStream)
      for (const auto &column : *nameSite.spannerStreamSelectedColumns) googleSelected.insert(asciiUpper(column));
    const auto &context = routineQueryContext ? *routineQueryContext : names;
    const auto local = nameSite.sqlServerOutputIntoLocal
        ? sqlServerLocalTable(context, columnListTarget.front()) : nullptr;
    const auto *definition = local ? local.get() : table ? &*table : nullptr;
    if (!definition) return;
    std::size_t visited = 0;
    for (const auto &column : definition->columns) {
      stop();
      if (++visited > options.maxCatalogEntries) { result.truncated = true; break; }
      if (assignedColumns.count(key(column.name)) || (googleStream && googleSelected.count(asciiUpper(column.name))) ||
          (nameSite.spannerStreamSelectedColumns && (postgresGeneratedColumn(column.postgresGenerated) ||
           std::find(definition->primaryKey.begin(), definition->primaryKey.end(), column.name) != definition->primaryKey.end())) ||
          (generationExpressionSlot && postgresGeneratedColumn(column.postgresGenerated)) ||
          (nameSite.postgresPeriodColumn && !possiblePostgresPeriodType(
              column.sqlType ? *column.sqlType : categoryType(column.type))) ||
          (nameSite.tiDbTtlColumns && !possibleTiDbTtlColumn(column.type, column.sqlType.get()))) continue;
      const bool primary = expect == Expect::ReferenceColumn && definition->primaryKeyKnown &&
          std::any_of(definition->primaryKey.begin(), definition->primaryKey.end(), [&](const auto &field) {
            return key(field) == key(column.name);
          });
      const auto generated = column.postgresGenerated == PostgresGeneratedStorage::Virtual ? " · virtual generated" :
          column.postgresGenerated == PostgresGeneratedStorage::Stored ? " · stored generated" : "";
      add(column.name, spelling(column.name, quotedPrefix),
          columnListTarget.back() + " · " + valueTypeName(column.type) + (primary ? " · primary key" : "") + generated,
          CompletionKind::Column, primary ? 145 : 130);
    }
  }

  bool alterTableGrammar() {
    const auto word=[&](std::size_t i,std::string_view spelling) {
      return i<before.size() && before[i].kind==TokenKind::Word && fold(before[i].value)==spelling;
    };
    const auto symbol=[&](std::size_t i,std::string_view spelling) {
      return i<before.size() && before[i].kind==TokenKind::Symbol && before[i].value==spelling;
    };
    const auto identifier=[&](std::size_t i) { return i<before.size() && ident(before[i]); };
    const auto keywords=[&](std::vector<std::string> choices) {
      if (!quotedPrefix && !parameterPrefix && qualifier.empty()) keywordChoices=std::move(choices);
      expect=Expect::FixedKeywords;
      return true;
    };
    if (!word(0,"ALTER") || !word(1,"TABLE") || parameterPrefix) return false;
    const bool pg=dialect==Dialect::PostgreSQL, ms=dialect==Dialect::SQLServer;
    const bool nativePg = pg && usesCoreSqlGrammar(options.language.extension);
    const bool maria=dialect==Dialect::MariaDB, tidb=dialect==Dialect::TiDB;
    const bool tableGuard=pg || maria, dropGuard=tableGuard || ms || tidb;
    const bool family=mysql(dialect), ora=dialect==Dialect::Oracle, sqlite=dialect==Dialect::SQLite;
    const bool mysqlSpecialIndexes =
        hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlSpecialIndex);
    std::size_t at=2;
    if (tableGuard && word(at,"IF")) {
      if (at+1==before.size()) return keywords({"EXISTS"});
      if (!word(at+1,"EXISTS")) return false;
      at+=2;
    } else if (tableGuard && at==before.size() && !quotedPrefix && qualifier.empty()) {
      add("IF EXISTS","IF EXISTS","ALTER TABLE clause",CompletionKind::Keyword,135);
    }
    const bool only = nativePg && word(at, "ONLY");
    if (only) ++at;
    else if (nativePg && at == before.size() && !quotedPrefix && qualifier.empty())
      add("ONLY", "ONLY", "ALTER TABLE inheritance scope", CompletionKind::Keyword, 135);
    const bool wrapped = only && symbol(at, "(");
    if (wrapped) ++at;
    std::vector<std::string> target;
    while (identifier(at)) {
      target.push_back(canonical(before[at++]));
      if (!symbol(at,".")) break;
      ++at;
      if (!identifier(at)) return false;
    }
    if (target.empty()) return false;
    if (wrapped) {
      if (!symbol(at, ")")) return false;
      ++at;
    }
    if (nativePg && !only && symbol(at, "*")) ++at;
    if (nameSite.postgresPeriodColumn) {
      columnListTarget = std::move(target);
      expect = Expect::WriteColumn;
      return true;
    }
    auto action=at;
    std::size_t depth=0;
    const bool partitionAction = dialect == Dialect::MySQL && word(at + 1, "PARTITION");
    for (std::size_t i=action;i<before.size();++i) {
      if ((i&63u)==0) stop();
      if (symbol(i,"(")) ++depth;
      else if (symbol(i,")") && depth) --depth;
      else if (!depth && symbol(i,",") && !partitionAction) action=i+1;
    }
    if (action==before.size() && qualifier.empty() && !quotedPrefix) {
      std::vector<std::string> choices{ms?"ADD":"ADD COLUMN","DROP COLUMN"};
      if (!sqlite) choices.push_back("ADD CONSTRAINT");
      if (mysqlSpecialIndexes)
        choices.insert(choices.end(), {"ADD FULLTEXT INDEX", "ADD SPATIAL INDEX"});
      if (featureStatus(dialect, options.language, SqlFeature::MySqlOnlineDdl) == FeatureStatus::Available)
        choices.insert(choices.end(), {"ALGORITHM", "LOCK"});
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlAlterIndex))
        choices.insert(choices.end(), {"ADD INDEX", "ADD UNIQUE INDEX", "DROP INDEX", "RENAME INDEX"});
      if (pg || ms || family) choices.push_back("ALTER COLUMN");
      if (nativePg)
        choices.insert(choices.end(), {"ENABLE ROW LEVEL SECURITY", "DISABLE ROW LEVEL SECURITY",
            "FORCE ROW LEVEL SECURITY", "NO FORCE ROW LEVEL SECURITY", "ENABLE TRIGGER", "DISABLE TRIGGER",
            "ENABLE RULE", "DISABLE RULE", "ENABLE ALWAYS", "ENABLE REPLICA", "REPLICA IDENTITY"});
      if (nativePg && options.language.postgresAtLeast(10) && action == at)
        choices.insert(choices.end(), {"ATTACH PARTITION", "DETACH PARTITION"});
      if (!ms) choices.push_back("RENAME COLUMN");
      if (family || ora) choices.push_back(ora?"MODIFY":"MODIFY COLUMN");
      if (family) choices.push_back("CHANGE COLUMN");
      if (dialect == Dialect::MySQL && action == at) {
        using Kind = PartitionOperationKind;
        choices.push_back("PARTITION BY");
        for (const auto kind : {Kind::Remove, Kind::Add, Kind::Reorganize, Kind::Coalesce, Kind::Drop, Kind::Truncate,
                                Kind::Analyze, Kind::Check, Kind::Optimize, Kind::Rebuild, Kind::Repair,
                                Kind::Exchange, Kind::DiscardTablespace, Kind::ImportTablespace})
          choices.push_back(partitionOperationName(kind));
      }
      return keywords(std::move(choices));
    }
    if (dialect == Dialect::MySQL && action == at) {
      if (word(at, "PARTITION")) {
        if (at + 1 == before.size()) return keywords({"BY"});
        if (at + 2 == before.size() && word(at + 1, "BY"))
          return keywords({"RANGE", "LIST", "HASH", "KEY", "LINEAR"});
      }
      if (word(at, "REMOVE") && at + 1 == before.size()) return keywords({"PARTITIONING"});
      if (at + 1 == before.size()) {
        for (const std::string_view command : {"COALESCE", "REORGANIZE", "TRUNCATE", "ANALYZE", "CHECK", "OPTIMIZE",
                                               "REBUILD", "REPAIR", "EXCHANGE", "DISCARD", "IMPORT"})
          if (word(at, command)) return keywords({"PARTITION"});
      }
      if (word(at + 1, "PARTITION")) {
        if (at + 2 == before.size()) {
          if (word(at, "ADD")) return keywords({"PARTITIONS"});
          if (!word(at, "DROP") && !word(at, "COALESCE") && !word(at, "EXCHANGE") && !word(at, "REORGANIZE"))
            return keywords({"ALL"});
        }
        if ((word(at, "ADD") && symbol(at + 2, "(") && at + 3 == before.size()) ||
            (word(at, "REORGANIZE") && symbol(before.size() - 1, "(") && word(before.size() - 2, "INTO")))
          return keywords({"PARTITION"});
        if (word(at, "REORGANIZE") && identifier(before.size() - 1) &&
            (at + 3 == before.size() || symbol(before.size() - 2, ",")))
          return keywords({"INTO"});
        if (word(at, "EXCHANGE") && identifier(at + 2)) {
          if (at + 3 == before.size()) return keywords({"WITH TABLE"});
          if (at + 4 == before.size() && word(at + 3, "WITH")) return keywords({"TABLE"});
          if (word(at + 4, "TABLE")) {
            auto end = at + 5;
            while (identifier(end)) {
              ++end;
              if (!symbol(end, ".")) break;
              ++end;
            }
            if (end == before.size() && (end == at + 5 || symbol(end - 1, ".")))
              return false; // Let the exchange target's parser site restrict candidates to tables.
            if (end == before.size()) return keywords({"WITH VALIDATION", "WITHOUT VALIDATION"});
            if (end + 1 == before.size() && (word(end, "WITH") || word(end, "WITHOUT")))
              return keywords({"VALIDATION"});
          }
        }
        if ((word(at, "DISCARD") || word(at, "IMPORT")) && identifier(before.size() - 1))
          return keywords({"TABLESPACE"});
      }
    }
    if (pg && usesCoreSqlGrammar(options.language.extension)) {
      auto suffix = action + 1;
      if (word(action, "NO")) {
        if (suffix == before.size()) return keywords({"FORCE ROW LEVEL SECURITY"});
        if (word(suffix, "FORCE")) ++suffix;
      }
      if (word(action, "ENABLE") || word(action, "DISABLE") || word(action, "FORCE") ||
          (word(action, "NO") && word(action + 1, "FORCE"))) {
        if (suffix == before.size()) return keywords({"ROW LEVEL SECURITY"});
        if (suffix + 1 == before.size() && word(suffix, "ROW"))
          return keywords({"LEVEL SECURITY"});
        if (suffix + 2 == before.size() && word(suffix, "ROW") && word(suffix + 1, "LEVEL"))
          return keywords({"SECURITY"});
      }
    }
    const auto columns=[&](std::vector<std::string> choices) {
      if (!qualifier.empty()) return false;
      if (catalog && action>at) {
        const auto end=before[action-1].range.begin;
        const auto completed=compile(dialect,source.substr(base,end-base),options.language,catalog,names);
        if (completed->ok() && completed->model.roots.size()==1) {
          auto overlay=std::make_unique<ScriptContext>(dialect,catalog,names);
          if (!overlay->observe(completed->model,completed->model.roots.front()))
            alterActions=std::move(overlay);
        }
      }
      if (!quotedPrefix)
        for (const auto &choice:choices)
          add(choice,choice,"ALTER TABLE clause",CompletionKind::Keyword,135);
      columnListTarget=std::move(target);
      expect=Expect::WriteColumn;
      return true;
    };
    const bool drop=word(action,"DROP"), alter=word(action,"ALTER"), rename=word(action,"RENAME");
    const bool modify=word(action,"MODIFY"), change=word(action,"CHANGE");
    const bool addColumn=word(action,"ADD");
    if (alter && action + 1 == before.size() && qualifier.empty() && !quotedPrefix &&
        featureStatus(dialect, options.language, SqlFeature::MySqlIndexVisibility) == FeatureStatus::Available) {
      add("INDEX", "INDEX ", "index visibility", CompletionKind::Keyword, 150);
      if (dialect == Dialect::MariaDB)
        add("KEY", "KEY ", "ignore index", CompletionKind::Keyword, 145);
    }
    if ((addColumn || drop || rename) && action + 1 == before.size() && qualifier.empty() &&
        !quotedPrefix && hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlAlterIndex)) {
      add("INDEX", "INDEX ", "table index", CompletionKind::Keyword, 150);
      add("KEY", "KEY ", "table index", CompletionKind::Keyword, 145);
      if (addColumn) add("UNIQUE INDEX", "UNIQUE INDEX ", "unique table index", CompletionKind::Keyword, 145);
    }
    if (mysqlSpecialIndexes && addColumn && qualifier.empty()) {
      const auto kind = action + 1;
      const bool fulltext = word(kind, "FULLTEXT");
      if (kind == before.size() && !quotedPrefix) {
        add("FULLTEXT", "FULLTEXT ", "full-text index", CompletionKind::Keyword, 145);
        add("SPATIAL", "SPATIAL ", "spatial index", CompletionKind::Keyword, 145);
      }
      if (fulltext || word(kind, "SPATIAL")) {
        auto opening = kind + 1;
        if (opening == before.size()) return keywords({"INDEX", "KEY"});
        if (word(opening, "INDEX") || word(opening, "KEY")) ++opening;
        if (identifier(opening)) ++opening;
        const auto last = before.size() - 1;
        if (!symbol(opening, "(")) return false;
        if (depth == 0 && fulltext && !quotedPrefix) {
          if (symbol(last, ")")) return keywords({"WITH PARSER"});
          if (word(last, "WITH") && symbol(last - 1, ")")) return keywords({"PARSER"});
        }
        if (openColumnList() == opening && (symbol(last, "(") || symbol(last, ","))) {
          const auto columnsFrom = [&](const ModelStatement &statement) {
            if (statement.kind != StatementKind::Alter || !statement.ddl ||
                statement.ddl->name != target || statement.tables.empty()) return false;
            const auto &table = statement.tables.back();
            if (table.definition)
              for (const auto &column : table.definition->columns) {
                stop();
                if (listColumns.size() >= options.maxCatalogEntries) {
                  result.truncated = true;
                  break;
                }
                listColumns.push_back(column.name);
              }
            return true;
          };
          if (!cursorQuery || !columnsFrom(*cursorQuery)) {
            auto prefixSql = source.substr(base, before.back().range.end - base);
            prefixSql += " __nvd_index_column__)";
            const auto partial = compile(dialect, std::move(prefixSql), options.language, catalog, names);
            if (partial->syntaxValid && partial->model.roots.size() == 1)
              columnsFrom(partial->model.at(partial->model.roots.front() - 1));
          }
          excludeEarlierListColumns(opening);
          expect = Expect::ColumnList;
          return true;
        }
        return false;
      }
    }
    if (dialect == Dialect::MySQL && action == at && action + 1 == before.size() &&
        (drop || addColumn) && qualifier.empty() && !quotedPrefix)
      add("PARTITION", "PARTITION", "partition operation", CompletionKind::Keyword, 145);
    if ((!drop && !alter && !rename && !modify && !change && !addColumn) ||
        (alter && !pg && !ms && !family) || (rename && ms) ||
        (modify && !ora && !family) || (change && !family)) return false;
    auto slot=action+1;
    const bool explicitColumn=word(slot,"COLUMN");
    if (explicitColumn) ++slot;
    const bool addGuard=tableGuard || (tidb && explicitColumn);
    if (addColumn && addGuard && word(slot,"IF")) {
      if (slot+1==before.size()) return keywords({"NOT EXISTS"});
      if (!word(slot+1,"NOT")) return false;
      if (slot+2==before.size()) return keywords({"EXISTS"});
      if (!word(slot+2,"EXISTS")) return false;
      slot+=3;
      if (slot==before.size()) {
        expect=Expect::ObjectDeclaration;
        return true;
      }
    }
    if (drop && dropGuard && word(slot,"IF")) {
      if (slot+1==before.size()) return keywords({"EXISTS"});
      if (!word(slot+1,"EXISTS")) return false;
      slot+=2;
    }
    if (drop && slot==before.size()) {
      if (explicitColumn)
        return columns(dropGuard && slot==action+2?std::vector<std::string>{"IF EXISTS"}:std::vector<std::string>{});
      if (sqlite && !explicitColumn) return keywords({"COLUMN"});
      if (slot!=action+1) return columns({});
      std::vector<std::string> choices{"COLUMN","CONSTRAINT"};
      if (family) choices.push_back("PRIMARY KEY");
      if (dropGuard) choices.push_back("IF EXISTS");
      return columns(std::move(choices));
    }
    if (drop && !explicitColumn && (word(slot,"CONSTRAINT") || word(slot,"PRIMARY")))
      return false;
    if (rename && !explicitColumn) {
      if (slot==before.size())
        return pg?columns({"COLUMN","TO"}):keywords({"COLUMN","TO"});
      if (word(slot,"TO")) {
        expect=Expect::ObjectDeclaration;
        return true;
      }
    }
    if (modify && ora && symbol(slot,"(")) {
      ++slot;
      // Oracle grouped MODIFY entries start after the opening parenthesis or
      // the last comma in that same group, outside type/default expressions.
      std::size_t nesting=1;
      for (auto i=slot;i<before.size() && nesting;++i) {
        if (symbol(i,"(")) ++nesting;
        else if (symbol(i,")")) --nesting;
        else if (nesting==1 && symbol(i,",")) slot=i+1;
      }
    }
    if (slot==before.size() && (alter || rename || modify || change)) {
      if (alter && ms && !explicitColumn) return keywords({"COLUMN"});
      return columns(!explicitColumn && !ora?std::vector<std::string>{"COLUMN"}:std::vector<std::string>{});
    }
    if (!identifier(slot)) {
      if (addColumn && slot==before.size()) {
        if (addGuard)
          return explicitColumn?keywords({"IF NOT EXISTS"}):keywords({"COLUMN","CONSTRAINT","IF NOT EXISTS"});
        if (!explicitColumn)
          return ms?keywords({"CONSTRAINT"}):sqlite?keywords({"COLUMN"}):keywords({"COLUMN","CONSTRAINT"});
        expect=Expect::ObjectDeclaration;
        return true;
      }
      return false;
    }
    const bool canSetGeneration = featureStatus(dialect, options.language,
        SqlFeature::PostgresSetGenerationExpression) == FeatureStatus::Available;
    const bool canDropGeneration = featureStatus(dialect, options.language,
        SqlFeature::PostgresDropGenerationExpression) == FeatureStatus::Available;
    if (slot+1==before.size() && qualifier.empty()) {
      if (drop && pg) return keywords({"CASCADE","RESTRICT"});
      if (rename && (explicitColumn || pg)) return keywords({"TO"});
      if (alter && pg) {
        std::vector<std::string> choices{"TYPE","SET DATA TYPE","SET DEFAULT","DROP DEFAULT","SET NOT NULL","DROP NOT NULL"};
        if (canSetGeneration) choices.push_back("SET EXPRESSION AS");
        if (canDropGeneration) choices.push_back("DROP EXPRESSION");
        return keywords(std::move(choices));
      }
      if (alter && family) return keywords({"SET DEFAULT","DROP DEFAULT"});
      if (change) { expect=Expect::ObjectDeclaration; return true; }
    }
    if (alter && (pg || family) && (word(slot+1,"SET") || word(slot+1,"DROP"))) {
      const bool setting = word(slot+1, "SET");
      if (slot+2==before.size()) {
        if (!pg) return keywords({"DEFAULT"});
        std::vector<std::string> choices{"DEFAULT", "NOT NULL"};
        if (setting) choices.push_back("DATA TYPE");
        if (setting ? canSetGeneration : canDropGeneration)
          choices.push_back(setting ? "EXPRESSION AS" : "EXPRESSION");
        return keywords(std::move(choices));
      }
      if (word(slot+2, "EXPRESSION")) {
        if (setting && canSetGeneration) {
          if (slot+3==before.size()) return keywords({"AS"});
          if (word(slot+3, "AS") && symbol(slot+4, "(") && depth) {
            generationExpressionSlot = true;
            assignedColumns.insert(key(canonical(before[slot])));
            return columns({});
          }
        } else if (!setting && canDropGeneration) {
          if (slot+3==before.size()) return keywords({"IF EXISTS"});
          if (word(slot+3, "IF") && slot+4==before.size()) return keywords({"EXISTS"});
        }
      }
      if (pg && slot+3==before.size() && word(slot+1,"SET") && word(slot+2,"DATA"))
        return keywords({"TYPE"});
      if (pg && slot+3==before.size() && word(slot+2,"NOT")) return keywords({"NULL"});
    }
    auto type=slot+1;
    if (change && identifier(type)) ++type;
    if ((alter && ms) || modify || addColumn || (change && type==slot+2)) {
      if (type+2*qualifier.size()!=before.size()) return false;
      if (addColumn && (word(slot,"CONSTRAINT") || word(slot,"PRIMARY") || word(slot,"FOREIGN") ||
                        word(slot,"CHECK") || word(slot,"UNIQUE"))) return false;
      expect=Expect::Type;
      return true;
    }
    if (addColumn || (rename && word(slot+1,"TO"))) {
      expect=Expect::ObjectDeclaration;
      return true;
    }
    return false;
  }

  bool triggerRowGrammar() {
    if (!catalog || parameterPrefix || qualifier.size()!=1 || before.empty()) return false;
    const auto row=fold(qualifier.front());
    if (row!="NEW" && row!="OLD") return false;
    if (std::any_of(visible.begin(),visible.end(),[&](const auto &relation) {
          return !relation.table.pseudo && fold(relation.alias)==row;
        })) return false;
    std::optional<std::size_t> trigger;
    auto start=before.size();
    while (start && !trigger) {
      --start;
      if ((start&63u)==0) stop();
      trigger=triggerKeyword(before,start);
    }
    if (!trigger || triggerTerminator(before,*trigger+1)<before.size()) return false;
    auto at=*trigger+1;
    while (at<before.size() && !wordAt(before,at,"ON")) {
      if ((at&63u)==0) stop();
      ++at;
    }
    if (++at>=before.size() || !ident(before[at++])) return false;
    while (at<before.size() && isSymbol(before[at],".")) {
      if (++at>=before.size() || !ident(before[at++])) return false;
    }
    const bool sqlite=dialect==Dialect::SQLite;
    if (wordAt(before,at,"FOR") && wordAt(before,at+1,"EACH") && wordAt(before,at+2,"ROW")) at+=3;
    else if (!sqlite) return false;
    if (!sqlite && (wordAt(before,at,"PRECEDES") || wordAt(before,at,"FOLLOWS"))) {
      if (++at>=before.size() || !ident(before[at++])) return false;
    }
    if (at>=before.size()-1) return false;
    const auto begin=before[start].range.begin,end=before[at-1].range.end;
    const auto header=source.substr(begin,end-begin);
    const auto parsedHeader=compile(dialect,header+(sqlite?" BEGIN SELECT 1; END":" SET @nvd_completion = 1"),
                                    options.language,catalog,names);
    if (!parsedHeader->syntaxValid || parsedHeader->model.roots.size()!=1) return false;
    const auto &statement=parsedHeader->model.at(parsedHeader->model.roots.front()-1);
    if (!statement.trigger || statement.trigger->drop) return false;
    expect=Expect::ColumnList;

    if (!sqlite) {
      auto step=at;
      for (auto i=at;i<before.size();++i) {
        if ((i&63u)==0) stop();
        if (isSymbol(before[i],";") || wordAt(before,i,"BEGIN")) step=i+1;
      }
      if (wordAt(before,step,"SET")) {
        bool assigned=false;
        std::size_t depth=0;
        for (auto i=step+1;i<before.size();++i) {
          if ((i&63u)==0) stop();
          if (isSymbol(before[i],"(")) ++depth;
          else if (isSymbol(before[i],")") && depth) --depth;
          else if (!depth && isSymbol(before[i],"=")) assigned=true;
          else if (!depth && isSymbol(before[i],",")) assigned=false;
        }
        if (!assigned && (row=="OLD" || statement.trigger->timing!=TriggerTiming::Before)) return true;
      }
    }
    const auto image=std::find_if(statement.tables.begin(),statement.tables.end(),[&](const auto &table) {
      return table.pseudo && fold(table.alias)==row;
    });
    if (image==statement.tables.end() || !image->definition) return true;
    std::size_t visited=0;
    for (const auto &column:image->definition->columns) {
      if (++visited>options.maxCatalogEntries) {result.truncated=true; break;}
      add(column.name,spelling(column.name,quotedPrefix),row+" · "+valueTypeName(column.type),CompletionKind::Column,145);
    }
    return true;
  }

  bool vendorTableGrammar() {
    const auto extension = options.language.extension;
    const bool olap = isOlapExtension(extension), yugabyte = extension == SqlExtension::YugabyteDb;
    if ((!olap && !yugabyte) || before.size() < 5 || parameterPrefix || !qualifier.empty()) return false;
    const auto word = [&](std::size_t i, std::string_view text) { return wordAt(before, i, text); };
    const auto symbol = [&](std::size_t i, std::string_view text) {
      return i < before.size() && isSymbol(before[i], text);
    };
    if (!word(0, "CREATE")) return false;
    std::size_t i = word(1, "TEMP") || word(1, "TEMPORARY") || (yugabyte && word(1, "UNLOGGED")) ? 2 : 1;
    if (!word(i++, "TABLE")) return false;
    if (word(i, "IF") && word(i + 1, "NOT") && word(i + 2, "EXISTS")) i += 3;
    if (i >= before.size() || !ident(before[i++])) return false;
    while (symbol(i, ".")) {
      ++i;
      if (i >= before.size() || !ident(before[i++])) return false;
    }
    if (!symbol(i++, "(")) return false;
    std::size_t depth = 1;
    for (; i < before.size() && depth; ++i) {
      if ((i & 63u) == 0) stop();
      if (symbol(i, "(")) ++depth;
      else if (symbol(i, ")")) --depth;
    }
    if (depth) return false;
    const auto tail = i;
    const auto last = before.size() - 1;
    const auto offer = [&](std::vector<std::string> choices) {
      keywordChoices = std::move(choices);
      expect = Expect::FixedKeywords;
      return true;
    };
    if (olap) {
      const auto list = openColumnList();
      if (list && *list > tail && (word(*list - 1, "KEY") || word(*list - 1, "HASH") ||
          (word(*list - 1, "BY") && word(*list - 2, "ORDER")))) {
        const auto definition = compile(dialect, source.substr(base, before[tail - 1].range.end - base),
                                        options.language, catalog, names);
        if (!definition->syntaxValid || definition->model.roots.size() != 1) return false;
        const auto &table = definition->model.queries.at(definition->model.roots.front() - 1);
        if (!table.ddl || table.ddl->object != ObjectKind::Table) return false;
        for (const auto &column : table.ddl->definitions) listColumns.push_back(column.name);
        excludeEarlierListColumns(*list);
        columnListDetail = "column declared in this table";
        expect = Expect::ColumnList;
        return true;
      }
    }
    if (quotedPrefix) return false;
    const auto open = openColumnList();
    if (yugabyte && open && *open >= tail && (symbol(last, "(") || symbol(last, ","))) {
      const auto values = openingParenthesis(*open);
      if (values && *values >= tail + 3 && word(*values - 1, "VALUES") &&
          word(*values - 2, "AT") && (word(*values - 3, "SPLIT") ||
              (symbol(*values - 3, "(") && *values >= tail + 4 && word(*values - 4, "SPLIT")))) {
        punctuationCompletion = true;
        return offer({"MINVALUE", "MAXVALUE"});
      }
    }
    if (open) return false;
    // A CTAS query owns completions from its AS or SELECT, even after a closing parenthesis.
    for (std::size_t j = tail; j <= last; ++j) {
      if ((j & 63u) == 0) stop();
      if (word(j, "AS") || word(j, "SELECT")) return false;
    }
    if (yugabyte) {
      const bool afterDefinition = last == tail - 1;
      const bool afterSplit = last == tail && word(last, "SPLIT");
      const bool afterAt = last == tail + 1 && word(tail, "SPLIT") && word(last, "AT");
      const bool afterCount = last == tail + 2 && word(tail, "SPLIT") && word(tail + 1, "INTO") &&
                              before[last].kind == TokenKind::Number;
      if (!afterDefinition && !afterSplit && !afterAt && !afterCount) return false;
      const auto definition = compile(dialect, source.substr(base, before[tail - 1].range.end - base),
                                      options.language, catalog, names);
      if (!definition->syntaxValid || definition->model.roots.size() != 1) return false;
      const auto &table = definition->model.at(definition->model.roots.front() - 1);
      if (!table.ddl || table.ddl->temporary) return false;
      const bool range = table.ddl->yugabyteTableHasRangePrefix();
      if (afterDefinition) return offer({range ? "SPLIT AT VALUES" : "SPLIT INTO"});
      if (afterSplit) return offer({range ? "AT VALUES" : "INTO"});
      if (afterAt && range) return offer({"VALUES"});
      if (afterCount && !range) return offer({"TABLETS"});
      return false;
    }
    if (word(last, "DISTRIBUTED") || word(last, "ORDER")) return offer({"BY"});
    if (word(last, "BY") && word(last - 1, "DISTRIBUTED")) {
      for (auto j = tail; j < last - 1; ++j)
        if ((word(j, "UNIQUE") || word(j, "PRIMARY") || word(j, "AGGREGATE")) && word(j + 1, "KEY"))
          return offer({"HASH"});
      return offer({"HASH", "RANDOM"});
    }
    if ((word(last, "DUPLICATE") || word(last, "AGGREGATE") || word(last, "UNIQUE") ||
        (extension == SqlExtension::StarRocks && word(last, "PRIMARY"))))
      return offer({"KEY"});
    if (isDorisGrammar(extension) && word(last, "BUCKETS")) return offer({"AUTO"});

    const auto definition = compile(dialect, source.substr(base, before[last].range.end - base),
                                    options.language, catalog, names);
    if (!definition->syntaxValid || definition->model.roots.size() != 1) return false;
    const auto &table = definition->model.queries.at(definition->model.roots.front() - 1);
    if (!table.ddl || table.ddl->object != ObjectKind::Table) return false;
    const auto *layout = table.ddl->olap ? &*table.ddl->olap : nullptr;
    if (layout && !layout->properties.empty()) return false;
    std::vector<std::string> choices;
    if (!layout || layout->key == OlapKeyKind::Unspecified) {
      choices = {"DUPLICATE KEY", "UNIQUE KEY", "AGGREGATE KEY"};
      if (extension == SqlExtension::StarRocks) choices.push_back("PRIMARY KEY");
    }
    if (!layout || layout->distribution == OlapDistribution::Unspecified) {
      choices.push_back("DISTRIBUTED BY");
    } else if (layout->distributionOrigin.end == before[last].range.end &&
               !layout->buckets && !layout->automaticBuckets) {
      choices.push_back("BUCKETS");
    }
    if ((!layout || layout->sortColumns.empty()) &&
        ((extension == SqlExtension::StarRocks && layout &&
          layout->distribution != OlapDistribution::Unspecified) ||
         (isDorisGrammar(extension) && layout && layout->key == OlapKeyKind::Unique &&
          layout->keyOrigin.end == before[last].range.end)))
      choices.push_back("ORDER BY");
    choices.push_back("PROPERTIES");
    return offer(std::move(choices));
  }

  bool distributionGrammar() {
    const bool tidb = dialect == Dialect::TiDB;
    const bool oceanBaseOracle = options.language.extension == SqlExtension::OceanBaseOracle;
    const bool tableGroups = hasFeatureGrammar({dialect, options.language.extension},
                                                SqlFeature::OceanBaseTableGroup);
    if ((!tidb && !tableGroups) || before.empty() ||
        quotedPrefix || parameterPrefix || !qualifier.empty()) return false;
    const auto word = [&](std::size_t i) {
      return i < before.size() && before[i].kind == TokenKind::Word ?
             fold(before[i].value) : std::string{};
    };
    const auto offer = [&](std::vector<std::string> choices) {
      keywordChoices = std::move(choices);
      expect = Expect::FixedKeywords;
      return true;
    };
    const auto first = word(0), last = word(before.size() - 1);
    if (tableGroups && before.size() == 1 && (first == "ALTER" || first == "DROP"))
      add("TABLEGROUP", "TABLEGROUP ", "OceanBase table group", CompletionKind::Keyword, 145);
    if (before.size() < 2) return false;
    if (tidb && first == "ADMIN") {
      if (before.size() == 2 && last == "SHOW") return offer({"DDL"});
      if (before.size() == 3 && last == "DDL") return offer({"JOBS"});
      if (word(3) == "JOBS" &&
          (before.size() == 4 || (before.size() == 5 && before.back().kind == TokenKind::Number)))
        return offer({"WHERE"});
      return false;
    }
    const bool create = first == "CREATE", alter = first == "ALTER";
    if (!create && !alter) return false;
    if (tableGroups && word(1) == "TABLEGROUP" && before.size() > 2) {
      const bool sharding = featureStatus(dialect, options.language,
          SqlFeature::OceanBaseTableGroupSharding) == FeatureStatus::Available;
      if (alter && oceanBaseOracle && before.size() == 4 && last == "ADD")
        add("TABLE", "TABLE ", "optional keyword before table group members", CompletionKind::Keyword, 145);
      if (sharding && word(3) == "SHARDING" &&
          (before.size() == 4 || (before.size() == 5 && before.back().value == "="))) {
        std::vector<std::string> modes;
        for (const auto mode : oceanBaseTableGroupShardingModes)
          modes.push_back((last == "SHARDING" ? "= '" : "'") + std::string(mode) + "'");
        return offer(std::move(modes));
      }
      if (before.size() == 3 && ident(before.back())) {
        std::vector<std::string> choices;
        if (alter && oceanBaseOracle) choices.push_back("ADD");
        if (sharding) choices.push_back("SHARDING");
        if (!choices.empty()) return offer(std::move(choices));
      }
      return false;
    }
    if (!tidb && !tableGroups) return false;
    if (dialect == Dialect::OceanBase && create &&
        (word(1) == "INDEX" || (word(1) == "UNIQUE" && word(2) == "INDEX")) &&
        before.back().value == ")")
      return offer({"LOCAL", "GLOBAL"});
    if (word(1) != "TABLE" || before.size() < 3) return false;
    const bool ttl = featureStatus(dialect, options.language, SqlFeature::TiDbTtl) == FeatureStatus::Available;
    const bool jobInterval =
        featureStatus(dialect, options.language, SqlFeature::TiDbTtlJobInterval) == FeatureStatus::Available;
    if (alter && ttl && last == "REMOVE" && (before.size() == 4 || before.size() == 6))
      return offer({"TTL"});
    if (last == "PLACEMENT" && tidb) return offer({"POLICY"});
    if (last == "SET" && !tidb && alter) return offer({"TABLEGROUP"});
    if (alter && (before.size() == 3 ||
        (before.size() == 5 && before[3].value == ".")) && ident(before.back())) {
      if (!tidb) return offer({"SET TABLEGROUP", "ADD", "DROP", "MODIFY", "RENAME"});
      std::vector<std::string> choices{"PLACEMENT POLICY", "SHARD_ROW_ID_BITS", "AUTO_RANDOM_BASE", "ADD", "DROP", "MODIFY", "RENAME"};
      if (ttl) choices.insert(choices.end(), {"TTL", "TTL_ENABLE", "REMOVE TTL"});
      if (jobInterval) choices.emplace_back("TTL_JOB_INTERVAL");
      if (featureStatus(dialect, options.language, SqlFeature::MySqlOnlineDdl) == FeatureStatus::Available)
        choices.insert(choices.end(), {"ALGORITHM", "LOCK"});
      return offer(std::move(choices));
    }
    if (!create) return false;

    std::vector<std::size_t> opens;
    std::optional<std::size_t> closed;
    for (std::size_t i = 2; i < before.size(); ++i) {
      if (before[i].kind != TokenKind::Symbol) continue;
      if (before[i].value == "(") opens.push_back(i);
      if (before[i].value == ")" && !opens.empty()) {
        if (i + 1 == before.size()) closed = opens.back();
        opens.pop_back();
      }
    }
    if (closed && opens.empty()) {
      if (!tidb) return offer({"TABLEGROUP", "PARTITION BY", "AS"});
      std::vector<std::string> choices{"PLACEMENT POLICY", "SHARD_ROW_ID_BITS", "PRE_SPLIT_REGIONS",
                                       "AUTO_RANDOM_BASE", "ENGINE", "PARTITION BY", "AS"};
      if (ttl) choices.emplace_back("TTL");
      return offer(std::move(choices));
    }
    if (tidb && opens.size() == 1) {
      const auto key = closed ? *closed : before.size();
      if (key >= 2 && word(key - 2) == "PRIMARY" && word(key - 1) == "KEY")
        return offer({"CLUSTERED", "NONCLUSTERED", "AUTO_RANDOM"});
      if (last == "BIGINT" || last == "INT8" || last == "UNSIGNED")
        return offer({"AUTO_RANDOM", "PRIMARY KEY", "NOT NULL", "DEFAULT"});
    }
    return false;
  }

  bool inspectionGrammar() {
    if (!mysql(dialect) || before.empty()) return false;
    auto word = [&](std::size_t i) { return i < before.size() && before[i].kind == TokenKind::Word ? fold(before[i].value) : std::string{}; };
    auto keywords = [&](std::vector<std::string> words) {
      inspectionWords = std::move(words); expect = Expect::InspectionKeyword; return true;
    };
    auto database = [&] { objectKind=CatalogObjectKind::Database; expect=Expect::CatalogObject; return true; };
    const auto first=word(0);
    if (first == "DESCRIBE" || first == "DESC" || first == "EXPLAIN") {
      if (dialect == Dialect::MySQL && options.language.extension == SqlExtension::None &&
          before.size() == 1) {
        for (const std::string choice : {"FORMAT", "FOR CONNECTION", "SELECT", "TABLE",
                                         "WITH", "INSERT", "REPLACE", "UPDATE", "DELETE"})
          add(choice, choice + (choice == "FORMAT" ? " = " : " "),
              "MySQL query plan", CompletionKind::Keyword, 140);
        if (options.language.mySqlAtLeast(8, 0, 18))
          add("ANALYZE", "ANALYZE ", "execute and analyze the query", CompletionKind::Keyword, 140);
      }
      if (nameSite.kind == NameCompletionKind::TableColumn ||
          nameSite.kind == NameCompletionKind::Relation)
        return false; // Keep the parser's role for the table or the optional column.
      if (first == "EXPLAIN" && before.size() > 1) return false;
      return keywords({});
    }
    if (first != "SHOW") return false;
    for (const auto &token : before) if (token.kind==TokenKind::Word && fold(token.value)=="WHERE") return false;
    std::size_t head=1;
    while (head<before.size() && (word(head)=="EXTENDED" || word(head)=="FULL" || word(head)=="GLOBAL" || word(head)=="SESSION")) ++head;
    const bool diagnostics = head == 1 && (dialect == Dialect::MySQL || dialect == Dialect::MariaDB);
    const bool replication = dialect == Dialect::MySQL && options.language.extension == SqlExtension::None && head == 1;
    const bool legacyReplication = replication && (!options.language.mySqlVersion || !options.language.mySqlAtLeast(8, 4));
    const bool modernReplication = replication && options.language.mySqlAtLeast(8, 0, 22);
    const bool modernLogStatus = replication && options.language.mySqlAtLeast(8, 2);
    if (head==before.size()) {
      if (word(head-1)=="GLOBAL" || word(head-1)=="SESSION") return keywords({"VARIABLES","STATUS"});
      if (word(head-1)=="FULL") return keywords({"TABLES","COLUMNS","FIELDS","PROCESSLIST"});
      if (word(head-1)=="EXTENDED") return keywords({"FULL","TABLES","COLUMNS","FIELDS","INDEX"});
      std::vector<std::string> words{"DATABASES","SCHEMAS","TABLES","COLUMNS","FIELDS","INDEX","INDEXES","KEYS","TABLE STATUS","VARIABLES","STATUS","PROCESSLIST","CREATE","FULL","EXTENDED","GLOBAL","SESSION"};
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::OceanBaseShowTableGroups))
        words.push_back("TABLEGROUPS");
      if (diagnostics) words.insert(words.end(), {"WARNINGS", "ERRORS", "COUNT(*)"});
      if (replication) words.push_back("BINARY LOGS");
      if (modernReplication) words.insert(words.end(), {"REPLICA STATUS", "REPLICAS"});
      if (modernLogStatus) words.push_back("BINARY LOG STATUS");
      if (legacyReplication) words.insert(words.end(), {"SLAVE STATUS", "SLAVE HOSTS", "MASTER STATUS", "MASTER LOGS"});
      return keywords(std::move(words));
    }
    const auto kind=word(head), last=word(before.size()-1);
    if (diagnostics && (kind == "WARNINGS" || kind == "ERRORS")) {
      if (before.size() == head + 1) return keywords({"LIMIT"});
      if (before.size() == head + 3 && word(head + 1) == "LIMIT" && before.back().kind == TokenKind::Number)
        return keywords({"OFFSET"});
      return keywords({});
    }
    if (diagnostics && kind == "COUNT") {
      const bool count = before.size() == head + 4 && before[head + 1].value == "(" &&
          before[head + 2].value == "*" && before[head + 3].value == ")";
      return keywords(count ? std::vector<std::string>{"WARNINGS", "ERRORS"} : std::vector<std::string>{});
    }
    if (replication) {
      const bool replicaStatus = (kind == "REPLICA" && modernReplication) || (kind == "SLAVE" && legacyReplication);
      if (replicaStatus) {
        if (before.size() == head + 1) return kind == "SLAVE" ? keywords({"STATUS", "HOSTS"}) : keywords({"STATUS"});
        if (word(head + 1) == "STATUS" && before.size() == head + 2) return keywords({"FOR CHANNEL"});
        if (word(head + 1) == "STATUS" && word(head + 2) == "FOR" && before.size() == head + 3) return keywords({"CHANNEL"});
        return keywords({});
      }
      if (kind == "MASTER" && legacyReplication && before.size() == head + 1) return keywords({"STATUS", "LOGS"});
      if (kind == "BINARY" && before.size() == head + 1)
        return modernLogStatus ? keywords({"LOG STATUS", "LOGS"}) : keywords({"LOGS"});
      if (kind == "BINARY" && word(head + 1) == "LOG" && modernLogStatus && before.size() == head + 2) return keywords({"STATUS"});
    }
    if (kind=="CREATE") {
      const bool sequence = featureStatus(dialect, options.language, SqlFeature::MariaDbSequences) == FeatureStatus::Available;
      if (head+1==before.size()) {
        if (dialect == Dialect::TiDB) return keywords({"TABLE","VIEW","DATABASE","SCHEMA"});
        if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::OceanBaseShowTableGroups))
          return keywords({"TABLE","VIEW","DATABASE","SCHEMA","FUNCTION","PROCEDURE","TRIGGER","EVENT","TABLEGROUP"});
        std::vector<std::string> objects{"TABLE","VIEW","DATABASE","SCHEMA","FUNCTION","PROCEDURE","TRIGGER","EVENT"};
        if (sequence) objects.emplace_back("SEQUENCE");
        return keywords(std::move(objects));
      }
      if (sequence && word(head + 1) == "SEQUENCE") {
        objectKind = CatalogObjectKind::Sequence;
        expect = Expect::CatalogObject;
        return true;
      }
      static const std::map<std::string,CatalogObjectKind> kinds={
        {"TABLE",CatalogObjectKind::Table},{"VIEW",CatalogObjectKind::View},{"DATABASE",CatalogObjectKind::Database},
        {"SCHEMA",CatalogObjectKind::Database},{"FUNCTION",CatalogObjectKind::Function},{"PROCEDURE",CatalogObjectKind::Procedure},
        {"TRIGGER",CatalogObjectKind::Trigger},{"EVENT",CatalogObjectKind::Event}};
      auto found=kinds.find(word(head+1));
      if(found==kinds.end())return keywords({});
      if (found->second==CatalogObjectKind::Database && last=="IF") return keywords({"NOT EXISTS"});
      if (found->second==CatalogObjectKind::Database && last=="NOT") return keywords({"EXISTS"});
      if (nameSite.kind != NameCompletionKind::None) return false;
      objectKind=found->second;expect=Expect::CatalogObject;return true;
    }
    if (kind=="TABLE" && head+1==before.size()) return keywords({"STATUS"});
    const bool tables=kind=="TABLES" || kind=="TABLE";
    const bool columns=kind=="COLUMNS" || kind=="FIELDS";
    const bool indexes=kind=="INDEX" || kind=="INDEXES" || kind=="KEYS";
    if(columns || indexes) {
      std::size_t from=head+1;
      if(from==before.size())return keywords({"FROM","IN"});
      if(word(from)!="FROM" && word(from)!="IN")return keywords({});
      const auto start=++from;
      if(from==before.size()){expect=Expect::Relation;return true;}
      // Read only the qualified target's token shape; no network or execution.
      if(ident(before[from]))++from;
      while(from+1<before.size() && before[from].value=="." && ident(before[from+1]))from+=2;
      if(from<before.size() && before[from].value=="." && from+1==before.size()) {expect=Expect::Relation;return true;}
      if(from==before.size() && start<from)return keywords(indexes?std::vector<std::string>{"FROM","IN","WHERE"}:std::vector<std::string>{"FROM","IN","LIKE","WHERE"});
      if(from<before.size() && (word(from)=="FROM" || word(from)=="IN")) {
        if(from+1==before.size())return database();
        return keywords(indexes?std::vector<std::string>{"WHERE"}:std::vector<std::string>{"LIKE","WHERE"});
      }
      return keywords({});
    }
    if(tables && (last=="FROM" || last=="IN"))return database();
    if(kind=="PROCESSLIST")return keywords({});
    if(tables)return keywords({"FROM","IN","LIKE","WHERE"});
    if(kind=="DATABASES" || kind=="SCHEMAS" || kind=="VARIABLES" || kind=="STATUS")return keywords({"LIKE","WHERE"});
    return keywords({});
  }
  bool loadableFunctionGrammar() {
    if ((dialect!=Dialect::MySQL && dialect!=Dialect::MariaDB) || quotedPrefix ||
        parameterPrefix || !qualifier.empty()) return false;
    const auto word=[&](std::size_t i,std::string_view value) {
      return i<before.size() && before[i].kind==TokenKind::Word && fold(before[i].value)==value;
    };
    if (!word(0,"CREATE")) return false;
    const auto choices=[&](std::vector<std::string> values) {
      keywordChoices=std::move(values);
      expect=Expect::FixedKeywords;
      return true;
    };
    const auto typed=fold(prefix);
    const bool replace=dialect==Dialect::MariaDB && word(1,"OR") && word(2,"REPLACE");
    std::size_t at=replace?3:1;
    if (at==before.size() && typed.size()>=2 && std::string_view("AGGREGATE").find(typed)==0)
      return choices({"AGGREGATE FUNCTION"});
    const bool aggregate=word(at,"AGGREGATE");
    if (aggregate && ++at==before.size()) return choices({"FUNCTION"});
    if (!word(at++,"FUNCTION")) return false;
    if (aggregate && !replace && at==before.size()) return choices({"IF NOT EXISTS"});
    if (word(at,"IF")) {
      ++at;
      if (aggregate && at==before.size()) return choices({"NOT EXISTS"});
      if (!word(at++,"NOT")) return false;
      if (aggregate && at==before.size()) return choices({"EXISTS"});
      if (!word(at++,"EXISTS")) return false;
    }
    if (at>=before.size() || !ident(before[at++])) return false;
    if (at==before.size()) {
      if (aggregate || (!typed.empty() && std::string_view("RETURNS").find(typed)==0))
        return choices({"RETURNS"});
      return false;
    }
    if (!word(at++,"RETURNS")) return false;
    if (at==before.size()) return choices({"STRING","INTEGER","REAL","DECIMAL"});
    if (!word(at,"STRING") && !word(at,"INTEGER") && !word(at,"INT") &&
        !word(at,"REAL") && !word(at,"DECIMAL")) return false;
    if (++at==before.size()) return choices({"SONAME"});
    return word(at,"SONAME") && choices({});
  }
  bool mysqlViewHeaderGrammar() {
    if (dialect != Dialect::MySQL && dialect != Dialect::MariaDB) return false;
    const auto word = [&](std::size_t i, std::string_view text) {
      return i < before.size() && before[i].kind == TokenKind::Word && fold(before[i].value) == text;
    };
    const auto symbol = [&](std::size_t i, std::string_view text) {
      return i < before.size() && before[i].kind == TokenKind::Symbol && before[i].value == text;
    };
    if (!word(0,"CREATE")) return false;
    std::size_t at = word(1,"OR") && word(2,"REPLACE") ? 3 : 1;
    if (!word(at,"ALGORITHM") && !word(at,"DEFINER") && !word(at,"SQL")) return false;
    const auto choices = [&](std::vector<std::string> items) {
      keywordChoices = std::move(items);
      expect = Expect::FixedKeywords;
      return true;
    };
    const auto equals = [&] { return choices({"="}); };
    const bool algorithm = word(at,"ALGORITHM");
    if (algorithm) {
      if (++at == before.size()) return equals();
      if (!symbol(at++,"=")) return false;
      if (at == before.size()) return choices({"MERGE","TEMPTABLE","UNDEFINED"});
      if (!word(at,"MERGE") && !word(at,"TEMPTABLE") && !word(at,"UNDEFINED")) return false;
      if (++at == before.size()) return choices({"DEFINER","SQL SECURITY","VIEW"});
    }
    if (word(at,"DEFINER")) {
      if (++at == before.size()) return equals();
      if (!symbol(at++,"=")) return false;
      if (at == before.size()) return choices({"CURRENT_USER"});
      if (word(at,"CURRENT_USER")) {
        ++at;
        if (symbol(at,"(")) {
          if (!symbol(at + 1,")")) return false;
          at += 2;
        }
      } else {
        const auto accountPart = [&](std::size_t i) {
          return i < before.size() && (ident(before[i]) || before[i].kind == TokenKind::String);
        };
        if (!accountPart(at++)) return false;
        if (symbol(at,"@")) {
          if (!accountPart(++at)) return choices({});
          ++at;
        }
      }
      if (at == before.size()) {
        auto items = std::vector<std::string>{"SQL SECURITY","VIEW"};
        if (!algorithm) items.insert(items.end(),{"FUNCTION","PROCEDURE","TRIGGER"});
        return choices(std::move(items));
      }
    }
    if (word(at,"SQL")) {
      if (++at == before.size()) return choices({"SECURITY"});
      if (!word(at++,"SECURITY")) return false;
      if (at == before.size()) return choices({"DEFINER","INVOKER"});
      if (!word(at,"DEFINER") && !word(at,"INVOKER")) return false;
      if (++at == before.size()) return choices({"VIEW"});
    }
    if (word(at,"VIEW") && at + 1 + qualifier.size() * 2 == before.size()) {
      expect = Expect::ObjectDeclaration;
      return true;
    }
    return false;
  }
  bool privilegeGrammar() {
    const bool pg = dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension);
    const bool ms = dialect == Dialect::SQLServer;
    const bool oracle = dialect == Dialect::Oracle;
    const bool my = dialect == Dialect::MySQL || dialect == Dialect::MariaDB;
    if (!pg && !ms && !oracle && !my) return false;
    const bool grant = wordAt(before, 0, "GRANT");
    if (!grant && !wordAt(before, 0, "REVOKE") && !(ms && wordAt(before, 0, "DENY"))) return false;
    const auto recipient = grant || wordAt(before, 0, "DENY") ? "TO" : "FROM";
    const auto end = result.replacement.begin;

    // Keep the suffix of this statement: the relation after ON identifies the
    // columns of a privilege list even when the caret is before ON.
    std::vector<const Token *> command;
    std::optional<std::size_t> on, principals;
    std::size_t depth = 0;
    bool executeOnly = false, relationPermission = false, selectPermission = false;
    for (const auto &token : tokens) {
      if (token.kind == TokenKind::Comment) continue;
      if (token.kind == TokenKind::End || isSymbol(token, ";")) break;
      if ((command.size() & 63u) == 0) stop();
      const auto word = token.kind == TokenKind::Word ? fold(token.value) : std::string{};
      if (!depth && !principals) {
        if (on && (word == recipient || (ms && word == "TO"))) principals = command.size();
        else if (!on && word == "ON") on = command.size();
        else if (!on && token.range.end <= end) {
          executeOnly |= word == "EXECUTE" || (ms && word == "EXEC");
          selectPermission |= word == "SELECT";
          relationPermission |= word == "SELECT" || word == "INSERT" || word == "UPDATE" ||
              word == "DELETE" || word == "REFERENCES" || word == "TRUNCATE";
        }
      }
      if (isSymbol(token, "(")) ++depth;
      else if (depth && isSymbol(token, ")")) --depth;
      command.push_back(&token);
    }
    if (!on) return false;
    if (principals && command[*principals]->range.begin < end) {
      expect = Expect::FixedKeywords;
      return true;
    }
    const auto isWord = [&](std::size_t i, std::string_view value) {
      return i < command.size() && command[i]->kind == TokenKind::Word && fold(command[i]->value) == value;
    };
    const auto isMark = [&](std::size_t i, std::string_view value) {
      return i < command.size() && isSymbol(*command[i], value);
    };
    auto target = *on + 1;
    std::vector<CatalogObjectKind> kinds;
    const auto setKind = [&](CatalogObjectKind kind) {
      kinds = {kind};
      ++target;
    };
    if (pg && isWord(target, "ALL") && (isWord(target + 1, "TABLES") ||
        isWord(target + 1, "SEQUENCES") || isWord(target + 1, "FUNCTIONS") ||
        isWord(target + 1, "PROCEDURES") || isWord(target + 1, "ROUTINES")) &&
        isWord(target + 2, "IN") && isWord(target + 3, "SCHEMA")) {
      kinds = {CatalogObjectKind::Schema};
      target += 4;
    } else if (ms && isMark(target + 1, "::")) {
      if (isWord(target, "SCHEMA")) kinds = {CatalogObjectKind::Schema};
      else if (isWord(target, "TYPE")) kinds = {CatalogObjectKind::Type};
      else if (isWord(target, "DATABASE")) kinds = {CatalogObjectKind::Database};
      else if (!isWord(target, "OBJECT")) return false;
      target += 2;
    } else if ((pg || my) && isWord(target, "FUNCTION")) setKind(CatalogObjectKind::Function);
    else if ((pg || my) && isWord(target, "PROCEDURE")) setKind(CatalogObjectKind::Procedure);
    else if (pg && isWord(target, "ROUTINE")) {
      kinds = {CatalogObjectKind::Function, CatalogObjectKind::Procedure};
      ++target;
    } else if (pg && isWord(target, "DATABASE")) setKind(CatalogObjectKind::Database);
    else if (pg && isWord(target, "SCHEMA")) setKind(CatalogObjectKind::Schema);
    else if (pg && isWord(target, "SEQUENCE")) setKind(CatalogObjectKind::Sequence);
    else if (pg && (isWord(target, "TYPE") || isWord(target, "DOMAIN"))) setKind(CatalogObjectKind::Type);

    for (auto part = *on + 1; part < target; ++part) {
      if (command[part]->kind == TokenKind::Word && command[part]->range.begin == end) {
        expect = Expect::FixedKeywords;
        keywordChoices.push_back(fold(command[part]->value));
        return true;
      }
    }
    const bool routine = executeOnly && !relationPermission;
    const bool relation = kinds.empty() && !routine;
    if (relation && (pg || my) && isWord(target, "TABLE")) {
      if (command[target]->range.begin == end) {
        expect = Expect::FixedKeywords;
        keywordChoices.push_back("TABLE");
        return true;
      }
      ++target;
    }
    if (kinds.empty()) {
      if ((ms || oracle) && (routine || !relationPermission)) {
        kinds.push_back(CatalogObjectKind::Function);
        kinds.push_back(CatalogObjectKind::Procedure);
        if (oracle) kinds.push_back(CatalogObjectKind::Package);
      }
    }

    const auto readName = [&](std::size_t &at, std::size_t maxParts) {
      std::vector<std::string> name;
      while (at < command.size() && ident(*command[at]) && name.size() < maxParts) {
        name.push_back(canonical(*command[at++]));
        if (!isMark(at, ".")) break;
        ++at;
      }
      return name;
    };
    const auto opening = openingParenthesis(before.size());
    const bool listSlot = opening && *opening > 0 && (*opening + 1 == before.size() ||
                           isSymbol(before.back(), ","));
    if (listSlot && qualifier.empty()) {
      const bool beforeOn = before[*opening].range.begin < command[*on]->range.begin;
      const bool functionSignature = !beforeOn && pg &&
          std::any_of(kinds.begin(), kinds.end(), [](auto kind) {
            return kind == CatalogObjectKind::Function || kind == CatalogObjectKind::Procedure;
          });
      if (functionSignature) {
        expect = Expect::Type;
        punctuationCompletion = true;
        return true;
      }
      if (!relation || (!beforeOn && !ms) || parameterPrefix) return false;
      if (beforeOn) {
        auto privilege = *opening - 1;
        if (wordAt(before, privilege, "PRIVILEGES") && privilege) --privilege;
        const bool allowed = wordAt(before, privilege, "UPDATE") || wordAt(before, privilege, "REFERENCES") ||
            ((!ms) && wordAt(before, privilege, "INSERT")) ||
            ((!oracle) && wordAt(before, privilege, "SELECT")) ||
            (ms && options.language.sqlServerAtLeast(16) && wordAt(before, privilege, "UNMASK")) ||
            ((pg || oracle) && wordAt(before, privilege, "ALL"));
        if (!allowed) return false;
      }
      const auto stopAt = principals.value_or(command.size());
      const auto first = readName(target, ms || pg ? 3u : 2u);
      if (first.empty() || (target < stopAt && isMark(target, "."))) return false;
      if (ms && !beforeOn && (target >= stopAt || !isMark(target, "(") ||
          command[target]->range.begin != before[*opening].range.begin)) return false;
      columnListTarget = first;
      excludeEarlierListColumns(*opening);
      punctuationCompletion = true;
      expect = Expect::WriteColumn;
      // PostgreSQL applies a column privilege to every named relation.
      // Use their intersection when the target list is already present.
      if (pg && target < stopAt && isMark(target, ",")) {
        expect = Expect::ColumnList;
        columnListDetail = "column common to the privilege targets";
        if (!catalog) return true;
        const auto firstTable = catalog->findTable(names, first);
        if (!firstTable) return true;
        std::unordered_map<std::string, std::string> common;
        for (const auto &column : firstTable->columns) {
          stop();
          if (common.size() == options.maxCatalogEntries) {
            result.truncated = true;
            break;
          }
          common.emplace(key(column.name), column.name);
        }
        std::size_t targetCount = 1;
        while (target < stopAt && isMark(target, ",") && !common.empty()) {
          if (targetCount++ == 32) {
            result.truncated = true;
            return true;
          }
          ++target;
          const auto other = readName(target, 3);
          if (other.empty() || target > stopAt) return true;
          const auto table = catalog->findTable(names, other);
          if (!table) return true;
          std::unordered_set<std::string> fields;
          for (const auto &column : table->columns) {
            stop();
            if (common.count(key(column.name))) fields.insert(key(column.name));
          }
          for (auto item = common.begin(); item != common.end();) {
            if (fields.count(item->first)) ++item;
            else item = common.erase(item);
          }
        }
        for (const auto &item : common) listColumns.push_back(item.second);
      }
      return true;
    }

    // A target may be partially typed or immediately follow a comma. Names
    // inside signatures and column lists are handled above.
    if (command[*on]->range.end > end || opening || parameterPrefix) return false;
    if (target >= command.size() || command[target]->range.begin >= end ||
        (before.back().kind == TokenKind::Symbol &&
         (isSymbol(before.back(), ".") || (pg && isSymbol(before.back(), ","))))) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (relation) {
        privilegeRelation = true;
        relations();
      }
      for (const auto kind : kinds)
        objects(kind, ms && routine && kind == CatalogObjectKind::Function
                          ? std::optional<bool>{false} : std::nullopt);
      if (ms && relation && selectPermission) objects(CatalogObjectKind::Function, true);
      if (!quotedPrefix && qualifier.empty() && target == *on + 1) {
        if (pg || my) keywordChoices.push_back("TABLE");
        if ((pg || my) && (routine || !relationPermission)) {
          keywordChoices.push_back("FUNCTION");
          keywordChoices.push_back("PROCEDURE");
          if (pg) keywordChoices.push_back("ROUTINE");
        }
        if (ms) keywordChoices.insert(keywordChoices.end(), {"OBJECT::", "SCHEMA::"});
        if (pg && !relationPermission)
          keywordChoices.insert(keywordChoices.end(), {"SEQUENCE", "TYPE", "SCHEMA", "DATABASE"});
      }
      return true;
    }
    return false;
  }

  bool objectGrammar() {
    if(before.empty())return false;
    auto word=[&](std::size_t i){return i<before.size() && before[i].kind==TokenKind::Word?fold(before[i].value):std::string{};};
    const auto first=word(0),last=word(before.size()-1);
    std::vector<std::string> calls;
    for(std::size_t i=0;i<before.size();++i) {
      if(before[i].value=="(")calls.push_back(i?word(i-1):std::string{});
      else if(before[i].value==")" && !calls.empty())calls.pop_back();
    }
    auto typeSlot=before.size();
    if(!qualifier.empty() && before.size()>=2*qualifier.size())typeSlot-=2*qualifier.size();
    const auto prior=typeSlot?word(typeSlot-1):std::string{};
    castTypeSlot=prior=="AS" && !calls.empty() && calls.back()=="CAST";
    if(castTypeSlot ||
       (before.back().value=="::") || (typeSlot && before[typeSlot-1].value=="::") ||
       (prior=="TYPE" && first=="ALTER" && word(1)=="TABLE")) {expect=Expect::Type;return true;}
    if(!qualifier.empty() && typeSlot>=2 && ident(before[typeSlot-1]) &&
        (before[typeSlot-2].value=="(" || before[typeSlot-2].value=="," || word(typeSlot-2)=="COLUMN" || word(typeSlot-2)=="DECLARE") &&
        (first=="CREATE" || first=="DECLARE" || first=="ALTER")) {expect=Expect::Type;return true;}

    if(first=="USE"){objectKind=CatalogObjectKind::Database;expect=Expect::CatalogObject;return true;}
    if(first=="SET" && before.size()>=3 && word(1)=="SEARCH_PATH" &&
       (word(2)=="TO" || before[2].value=="=")) {objectKind=CatalogObjectKind::Schema;expect=Expect::CatalogObject;return true;}
    if(before.back().value=="::"){expect=Expect::Type;return true;}
    const bool create=first=="CREATE",target=create || first=="DROP" || first=="ALTER" ||
      first=="COMMENT" || first=="TRUNCATE" || first=="RENAME" || first=="REFRESH";
    if(!target)return false;
    std::size_t at=1;
    for(;at<before.size();++at) {
      auto w=word(at);
      if(w=="OR" || w=="REPLACE" || w=="TEMP" || w=="TEMPORARY" || w=="UNIQUE" ||
          w=="CONCURRENTLY" || w=="MATERIALIZED" || w=="ON" || w=="PUBLIC" || w=="GLOBAL" || w=="UNLOGGED")continue;
      break;
    }
    if (at >= before.size()) {
      if ((create || first == "DROP" || first == "ALTER") && qualifier.empty() && !quotedPrefix &&
          hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::PostgresUserTypes))
        add("TYPE", "TYPE ", "user-defined type", CompletionKind::Keyword, 135);
      return false;
    }
    const auto object=word(at);
    static const std::map<std::string,CatalogObjectKind> kinds={
      {"TABLE",CatalogObjectKind::Table},{"VIEW",CatalogObjectKind::View},{"INDEX",CatalogObjectKind::Index},
      {"SEQUENCE",CatalogObjectKind::Sequence},{"SCHEMA",CatalogObjectKind::Schema},{"DATABASE",CatalogObjectKind::Database},
      {"TRIGGER",CatalogObjectKind::Trigger},{"FUNCTION",CatalogObjectKind::Function},{"PROCEDURE",CatalogObjectKind::Procedure},
      {"PROC",CatalogObjectKind::Procedure},{"TYPE",CatalogObjectKind::Type},{"SYNONYM",CatalogObjectKind::Synonym},
      {"PACKAGE",CatalogObjectKind::Package},{"EVENT",CatalogObjectKind::Event}};
    auto found=kinds.find(object);if(found==kinds.end())return false;
    objectKind=found->second;
    if(object=="VIEW" && at && word(at-1)=="MATERIALIZED")objectKind=CatalogObjectKind::MaterializedView;
    // CREATE names are declarations, not expression or existing-object uses.
    // Only the name slot is handled here; column/body grammar remains separate.
    for(std::size_t i=at+1;i<before.size();++i) {
      auto w=word(i);
      if(w=="ON" && create && (object=="INDEX" || object=="TRIGGER")) {
        if(i==before.size()-1 || before.back().value=="."){expect=Expect::Relation;return true;}
        return false;
      }
      if(before[i].value=="(" || before[i].value==")" || before[i].value==";" ||
         w=="AS" || w=="IS" || w=="TO" || w=="RENAME" || w=="ADD" || w=="SET" || w=="RESET" || w=="OWNER" ||
         w=="ALTER" || w=="COLUMN" || w=="MODIFY" || w=="CHANGE" || w=="DROP" || w=="ENABLE" || w=="DISABLE" || w=="RESTART" || w=="INCREMENT")return false;
      if(before[i].value!="," && before[i].value!="." && !ident(before[i]))return false;
    }
    expect=create?Expect::ObjectDeclaration:Expect::CatalogObject;return true;
  }
  bool rowFunctionEndsAt(std::size_t end) {
    if (dialect!=Dialect::PostgreSQL || end<4 || before[end-1].kind!=TokenKind::Symbol ||
        before[end-1].value!=")") return false;
    const auto word=[&](std::size_t at,std::string_view spelling) {
      return before[at].kind==TokenKind::Word && fold(before[at].value)==spelling;
    };
    std::size_t closed=0;
    for (auto i=end; i>1 && end-i<384;) {
      stop();
      const auto &token=before[--i];
      if (token.kind!=TokenKind::Symbol) continue;
      if (token.value==")") ++closed;
      else if (token.value=="(" && --closed==0) {
        auto name=i-1;
        if (name && word(name,"FROM") && word(name-1,"ROWS")) {
          --name;
        } else {
          if (!ident(before[name])) return false;
          while (name >= 2 && isSymbol(before[name - 1], ".") && ident(before[name - 2]))
            name -= 2;
        }
        if (name && word(name-1,"LATERAL")) --name;
        if (!name) return false;
        if (word(name-1,"FROM") || word(name-1,"JOIN") || word(name-1,"USING")) return true;
        if (before[name-1].kind!=TokenKind::Symbol || before[name-1].value!=",") return false;
        // Commas in SELECT lists do not introduce table sources.
        std::size_t depth=0;
        for (auto at=name-1;at>0 && name-at<384;) {
          const auto &token=before[--at];
          if (token.kind==TokenKind::Symbol && token.value==")") ++depth;
          if (token.kind==TokenKind::Symbol && token.value=="(") {
            if (!depth) return false;
            --depth;
          }
          if (depth || token.kind!=TokenKind::Word) continue;
          if (word(at,"FROM")) return true;
          if (word(at,"SELECT") || word(at,"WHERE") || word(at,"BY") || word(at,"HAVING")) return false;
        }
        return false;
      }
    }
    return false;
  }
  bool rowOrdinalityGrammar() {
    if (before.size()<5 || quotedPrefix || parameterPrefix || !qualifier.empty() ||
        before.back().kind!=TokenKind::Word || fold(before.back().value)!="WITH" ||
        !rowFunctionEndsAt(before.size()-1)) return false;
    const auto after=std::lower_bound(tokens.begin(),tokens.end(),result.replacement.end,
        [](const Token &token,std::size_t at) { return token.range.begin<at; });
    const auto next=std::find_if(after,tokens.end(),
        [](const Token &token) { return token.kind!=TokenKind::Comment; });
    if (next!=tokens.end() && next->kind==TokenKind::Word && fold(next->value)=="ORDINALITY")
      return false;
    keywordChoices={"ORDINALITY"};
    expect=Expect::FixedKeywords;
    return true;
  }
  bool groupConcatGrammar() {
    if (!mysql(dialect) || options.language.extension != SqlExtension::None ||
        parameterPrefix || quotedPrefix || !qualifier.empty() || before.size() < 2) return false;
    std::size_t depth = 0, open = before.size();
    for (auto i = before.size(); i > 0;) {
      --i;
      if ((i & 63u) == 0) stop();
      if (isSymbol(before[i], ")")) ++depth;
      else if (isSymbol(before[i], "(")) {
        if (depth) --depth;
        else { open = i; break; }
      }
    }
    if (!open || open == before.size() || !wordAt(before, open - 1, "GROUP_CONCAT") ||
        (open >= 2 && isSymbol(before[open - 2], "."))) return false;
    const auto last = [&](std::string_view word) { return wordAt(before, before.size() - 1, word); };
    if (open + 1 == before.size()) {
      add("DISTINCT", "DISTINCT ", "aggregate distinct values", CompletionKind::Keyword, 154);
      if (dialect == Dialect::TiDB)
        add("ALL", "ALL ", "all aggregate values", CompletionKind::Keyword, 153);
      return false;
    }
    enum class Clause { Value, Order, Separator, Limit };
    auto clause = Clause::Value;
    for (auto i = open + 1; i < before.size(); ++i) {
      if ((i & 63u) == 0) stop();
      if (isSymbol(before[i], "(")) ++depth;
      else if (isSymbol(before[i], ")")) --depth;
      else if (!depth && !(i && isSymbol(before[i - 1], "."))) {
        if (wordAt(before, i, "ORDER")) clause = Clause::Order;
        else if (wordAt(before, i, "SEPARATOR")) clause = Clause::Separator;
        else if (wordAt(before, i, "LIMIT")) clause = Clause::Limit;
      }
    }
    if (clause == Clause::Order && last("ORDER")) {
      expect = Expect::FixedKeywords;
      keywordChoices = {"BY"};
      return true;
    }
    if (clause == Clause::Separator && last("SEPARATOR")) {
      expect = Expect::FixedKeywords;
      add("', '", "', '", "delimiter between values", CompletionKind::Snippet, 155);
      return true;
    }
    if (clause == Clause::Limit) {
      expect = Expect::FixedKeywords;
      if (last("LIMIT") || last("OFFSET") || isSymbol(before.back(), ",")) {
        punctuationCompletion = true;
        add("10", "10", "number of rows", CompletionKind::Snippet, 150);
        add("?", "?", "bind the row count", CompletionKind::Snippet, 145);
      } else if (before.size() >= 2 && wordAt(before, before.size() - 2, "LIMIT")) {
        keywordChoices = {"OFFSET"};
      }
      return true;
    }
    const auto &end = before.back();
    const bool endedValue = end.kind == TokenKind::Identifier || end.kind == TokenKind::Number ||
        end.kind == TokenKind::String || end.kind == TokenKind::BinaryLiteral ||
        isSymbol(end, ")") || (end.kind == TokenKind::Word && !last("DISTINCT") &&
        !last("DISTINCTROW") && !last("ALL") && !last("BY") && !last("AND") &&
        !last("OR") && !last("NOT") && !last("WHEN") && !last("THEN") && !last("ELSE"));
    if (!endedValue) return false;
    if (clause == Clause::Value)
      add("ORDER BY", "ORDER BY ", "order values inside the aggregate", CompletionKind::Keyword, 153);
    else if (clause == Clause::Order && !last("ASC") && !last("DESC")) {
      add("ASC", "ASC", "ascending aggregate order", CompletionKind::Keyword, 145);
      add("DESC", "DESC", "descending aggregate order", CompletionKind::Keyword, 145);
    }
    if (clause != Clause::Separator)
      add("SEPARATOR", "SEPARATOR ''", "delimiter between values", CompletionKind::Keyword, 154, 11);
    if (dialect == Dialect::MariaDB)
      add("LIMIT", "LIMIT ", "limit inputs to this aggregate", CompletionKind::Keyword, 152);
    expect = Expect::FixedKeywords;
    return true;
  }
  bool oracleListAggGrammar() {
    if (dialect != Dialect::Oracle || quotedPrefix || parameterPrefix || !qualifier.empty() || before.size() < 3)
      return false;
    const auto size = before.size();
    const auto word = [&](std::size_t i, std::string_view name) { return i < size && wordAt(before, i, name); };
    const auto symbol = [&](std::size_t i, std::string_view punct) { return i < size && isSymbol(before[i], punct); };
    const auto offer = [&](std::vector<std::string> choices) {
      keywordChoices = std::move(choices);
      expect = Expect::FixedKeywords;
      return true;
    };
    const auto listOpen = [&](std::size_t open) {
      return open && word(open - 1, "LISTAGG") && (open == 1 || !symbol(open - 2, "."));
    };
    const auto completedOpen = [&](std::size_t end) -> std::optional<std::size_t> {
      if (!symbol(end, ")")) return {};
      std::size_t depth = 1;
      for (auto i = end; i > 0;) {
        --i;
        if ((i & 63u) == 0) stop();
        if (symbol(i, ")")) ++depth;
        else if (symbol(i, "(") && --depth == 0) return i;
      }
      return {};
    };
    const auto finishedList = [&](std::size_t end) {
      const auto open = completedOpen(end);
      return open && listOpen(*open);
    };
    const auto last = size - 1;
    if (word(last, "WITHIN") && finishedList(last - 1)) return offer({"GROUP"});
    if (last >= 2 && word(last, "GROUP") && word(last - 1, "WITHIN") && finishedList(last - 2))
      return offer({"("});
    if (last >= 3 && symbol(last, "(") && word(last - 1, "GROUP") && word(last - 2, "WITHIN") && finishedList(last - 3)) {
      punctuationCompletion = true;
      return offer({"ORDER BY"});
    }
    if (last >= 4 && word(last, "ORDER") && symbol(last - 1, "(") && word(last - 2, "GROUP") &&
        word(last - 3, "WITHIN") && finishedList(last - 4)) return offer({"BY"});
    const auto finishedOrder = [&](std::size_t close) {
      const auto open = completedOpen(close);
      return open && *open >= 3 && word(*open - 1, "GROUP") && word(*open - 2, "WITHIN") && finishedList(*open - 3);
    };
    if (finishedList(last) || finishedOrder(last)) {
      const auto next = nextCompletionToken();
      const auto following = next != tokens.end() && next->kind == TokenKind::Word ? fold(next->value) : std::string{};
      if (finishedList(last) && following != "WITHIN" && following != "OVER") {
        const std::string order = "WITHIN GROUP (ORDER BY ";
        add("WITHIN GROUP", order + ")", "order values inside Oracle LISTAGG", CompletionKind::Keyword, 155, order.size());
      }
      if (following != "OVER" && following != "WITHIN")
        add("OVER", "OVER ()", "analyze LISTAGG in partitions", CompletionKind::Keyword, 150, 6);
      return false;
    }
    if (symbol(last, "(") && word(last - 1, "OVER") && (finishedList(last - 2) || finishedOrder(last - 2))) {
      punctuationCompletion = true;
      return offer({"PARTITION BY"});
    }
    std::size_t depth = 0;
    for (auto i = size; i > 0;) {
      --i;
      if ((i & 63u) == 0) stop();
      if (symbol(i, ")")) { ++depth; continue; }
      if (!symbol(i, "(")) continue;
      if (depth) { --depth; continue; }
      if (!listOpen(i)) return false;
      auto on = size;
      for (auto j = i + 1; j < size; ++j) {
        if ((j & 63u) == 0) stop();
        if (symbol(j, "(")) ++depth;
        else if (symbol(j, ")") && depth) --depth;
        else if (!depth && word(j, "ON")) { on = j; break; }
      }
      if (on == size) {
        if (last == i || symbol(last, ",")) punctuationCompletion = true;
        const auto kind = before[last].kind;
        if (last > i && !word(last, "DISTINCT") && !word(last, "ALL") &&
            (ident(before[last]) || kind == TokenKind::String || kind == TokenKind::Number ||
             kind == TokenKind::Parameter || symbol(last, ")")))
          add("ON OVERFLOW", "ON OVERFLOW ", "Oracle LISTAGG size limit policy", CompletionKind::Keyword, 155);
        return false;
      }
      if (last == on) return offer({"OVERFLOW"});
      if (!word(on + 1, "OVERFLOW")) return false;
      if (last == on + 1) return offer({"TRUNCATE", "ERROR"});
      if (word(on + 2, "ERROR")) return offer({});
      if (!word(on + 2, "TRUNCATE")) return false;
      if (word(last, "WITH") || word(last, "WITHOUT")) return offer({"COUNT"});
      if (word(last, "COUNT") && (word(last - 1, "WITH") || word(last - 1, "WITHOUT"))) return offer({});
      add("WITH COUNT", "WITH COUNT", "include the number of omitted values", CompletionKind::Keyword, 155);
      add("WITHOUT COUNT", "WITHOUT COUNT", "omit the number of truncated values", CompletionKind::Keyword, 155);
      return false;
    }
    return false;
  }
  bool sqlServerExactOrderedSetAt(std::size_t close) {
    if (dialect != Dialect::SQLServer || close >= before.size() || !isSymbol(before[close], ")"))
      return false;
    const auto ordering = openingParenthesis(close);
    if (!ordering || *ordering < 3 || !wordAt(before, *ordering - 1, "GROUP") ||
        !wordAt(before, *ordering - 2, "WITHIN") || !isSymbol(before[*ordering - 3], ")"))
      return false;
    const auto arguments = openingParenthesis(*ordering - 3);
    return arguments && *arguments && before[*arguments - 1].kind == TokenKind::Word &&
        sqlServerExactPercentile(fold(before[*arguments - 1].value)) &&
        (*arguments < 2 || !isSymbol(before[*arguments - 2], "."));
  }
  bool orderedSetGrammar() {
    const bool exact = featureStatus(dialect, options.language, SqlFeature::SqlServerExactPercentiles) == FeatureStatus::Available;
    const bool approximate = featureStatus(dialect, options.language, SqlFeature::SqlServerApproxPercentiles) == FeatureStatus::Available;
    const bool concat = featureStatus(dialect, options.language, SqlFeature::SqlServerStringAggOrder) == FeatureStatus::Available;
    const bool postgres = dialect == Dialect::PostgreSQL;
    if ((!exact && !approximate && !concat && !postgres) || quotedPrefix || parameterPrefix ||
        !qualifier.empty() || before.size()<3) return false;
    const auto i=before.size()-1;
    const auto sqlServerPercentile = [&](std::size_t name) {
      if (before[name].kind != TokenKind::Word || (name && isSymbol(before[name - 1], "."))) return false;
      const auto native = fold(before[name].value);
      return (exact && sqlServerExactPercentile(native)) || (approximate && sqlServerApproxPercentile(native));
    };
    const auto existing = [&](std::string_view keyword) {
      const auto end = skipHorizontal(result.replacement.end);
      const auto next = std::find_if(tokens.begin(), tokens.end(), [&](const auto &token) {
        return token.kind != TokenKind::Comment && token.range.begin >= end;
      });
      return next != tokens.end() && next->kind == TokenKind::Word && fold(next->value) == keyword;
    };
    if (exact && sqlServerExactOrderedSetAt(i) && !existing("OVER")) {
      add("OVER", "OVER ()", "SQL Server percentile window", CompletionKind::Keyword, 155, 6);
      expect = Expect::FixedKeywords;
      return true;
    }
    if (exact && wordAt(before, i, "OVER") && sqlServerExactOrderedSetAt(i - 1)) {
      add("PARTITION BY", "(PARTITION BY )", "SQL Server percentile partition", CompletionKind::Keyword, 155, 14);
      expect = Expect::FixedKeywords;
      return true;
    }
    if (isSymbol(before[i], "(") && sqlServerPercentile(i - 1)) {
      expect = Expect::FixedKeywords;
      for (const auto *value : {"0.1", "0.5", "0.9"})
        add(value, value, "percentile fraction", CompletionKind::Snippet, 150);
      return true;
    }
    if (wordAt(before,i,"WITHIN") && isSymbol(before[i-1],")"))
      keywordChoices=postgres && options.language.calciteExtensions?std::vector<std::string>{"GROUP","DISTINCT"}:
          std::vector<std::string>{"GROUP"};
    else if (i>=2 && isSymbol(before[i],"(") && wordAt(before,i-1,"GROUP") && wordAt(before,i-2,"WITHIN"))
      keywordChoices={"ORDER BY"};
    else if (i>=3 && wordAt(before,i,"ORDER") && isSymbol(before[i-1],"(") &&
             wordAt(before,i-2,"GROUP") && wordAt(before,i-3,"WITHIN"))
      keywordChoices={"BY"};
    else if (isSymbol(before[i],")")) {
      std::size_t depth=1, open=i;
      while (open) {
        if ((open&63u)==0) stop();
        --open;
        if (isSymbol(before[open],")")) ++depth;
        if (isSymbol(before[open],"(") && --depth==0) break;
      }
      if (!open || depth) return false;
      const bool supported = postgres ?
          wordAt(before,open-1,"MODE") || wordAt(before,open-1,"PERCENTILE_DISC") ||
          wordAt(before,open-1,"PERCENTILE_CONT") :
          sqlServerPercentile(open - 1) || (concat && wordAt(before, open - 1, "STRING_AGG") &&
              (open < 2 || !isSymbol(before[open - 2], ".")));
      if (!supported || existing("WITHIN")) return false;
      const std::string clause="WITHIN GROUP (ORDER BY ";
      const bool analytic = exact && sqlServerExactPercentile(fold(before[open - 1].value));
      add("WITHIN GROUP",clause + (analytic ? ") OVER ()" : ")"),
          postgres ? "ordered-set aggregate" : "SQL Server aggregate ordering",
          CompletionKind::Keyword,150,clause.size());
    } else return false;
    expect=Expect::FixedKeywords;
    return true;
  }
  bool unpivotHeaderGrammar() {
    const bool nullOptions=unpivotNullOptions();
    if ((!nullOptions && dialect!=Dialect::SQLServer) || quotedPrefix || parameterPrefix ||
        !qualifier.empty() || before.size()<4) return false;
    const auto end=before.size();
    const auto keyword=[&](std::vector<std::string> choices) {
      keywordChoices=std::move(choices);
      expect=Expect::FixedKeywords;
      return true;
    };
    const auto nullMode=[&](std::size_t i) {
      return wordAt(before,i,"INCLUDE") || wordAt(before,i,"EXCLUDE");
    };
    if (nullOptions && wordAt(before,end-1,"UNPIVOT"))
      return keyword({"INCLUDE NULLS","EXCLUDE NULLS"});
    if (nullOptions && wordAt(before,end-2,"UNPIVOT") && nullMode(end-1))
      return keyword({"NULLS"});
    if (unpivotHasFor(end)) return keyword({"FOR"});
    if (unpivotHasIn(end)) return keyword({"IN"});
    return false;
  }
  bool unpivotInputGrammar() {
    if (!unpivotInputClosings) return false;
    expect=Expect::ColumnList;
    columnListDetail="input column of UNPIVOT";
    const auto markerName=canonicalIdentifier(dialect,marker,false);
    for (const auto *program:programs)
      for (const auto &query:program->queries)
        for (const auto &table:query.tables) {
          stop();
          if (!table.unpivot || !table.unpivotInput) continue;
          const auto &inputs=table.unpivot->inputs;
          const auto branch=std::find_if(inputs.begin(),inputs.end(),[&](const auto &input) {
            return std::find(input.columns.begin(),input.columns.end(),markerName)!=input.columns.end();
          });
          if (branch==inputs.end()) continue;
          const auto exclude=[&](const auto &input) {
            for (const auto &field:input.columns)
              if (field!=markerName) assignedColumns.insert(key(field));
          };
          if (table.unpivot->measures.size()==1)
            for (const auto &input:inputs) exclude(input);
          else exclude(*branch);
          for (const auto &field:table.unpivotInput->columns) listColumns.push_back(field.name);
          return true;
        }
    return true;
  }
  bool pivotGrammar() {
    if (pivotSite==PivotSite::None) return false;
    expect=Expect::FixedKeywords;
    if (pivotSite==PivotSite::For || pivotSite==PivotSite::In) {
      if (!quotedPrefix) keywordChoices={pivotSite==PivotSite::For?"FOR":"IN"};
    } else if (pivotSite==PivotSite::Aggregate) {
      const bool literalBuckets=unpivotNullOptions();
      if (!quotedPrefix)
        for (const std::string name:{"SUM","COUNT","AVG","MIN","MAX","COUNT_BIG"}) {
          if (literalBuckets && name=="COUNT_BIG") continue;
          const bool star=literalBuckets && name=="COUNT";
          const auto insert=name+(star?"(*)":"()");
          add(name,insert,"aggregate in PIVOT",CompletionKind::Function,145,name.size()+1,star?1:0);
        }
    } else {
      expect=Expect::ColumnList;
      columnListDetail=pivotSite==PivotSite::Argument?"aggregate input of PIVOT":"axis input of PIVOT";
      const auto markerName=canonicalIdentifier(dialect,marker,false);
      for (const auto *program:programs)
        for (const auto &query:program->queries)
          for (const auto &table:query.tables) {
            stop();
            if (!table.pivot || !table.pivotInput) continue;
            const auto &slot=pivotSite==PivotSite::Argument?table.pivot->argument:table.pivot->axes;
            if (std::find(slot.begin(),slot.end(),markerName)==slot.end()) continue;
            if (pivotSite==PivotSite::Axis)
              for (const auto &column:slot)
                if (column!=markerName) assignedColumns.insert(key(column));
            for (const auto &field:table.pivotInput->columns) listColumns.push_back(field.name);
            result.parsedScope=true;
            return true;
          }
    }
    return true;
  }
  std::optional<std::size_t> wildcardModifierStar(std::size_t modifier,
                                                   std::string_view other = {}) {
    if (modifier && isSymbol(before[modifier - 1], "*")) return modifier - 1;
    if (!modifier || other.empty() || !isSymbol(before[modifier - 1], ")")) return {};
    const auto opening = openingParenthesis(modifier - 1);
    if (opening && *opening >= 2 && wordAt(before, *opening - 1, other) &&
        isSymbol(before[*opening - 2], "*")) return *opening - 2;
    return {};
  }
  void locateDorisReplacement() {
    if (!isDorisGrammar(options.language.extension) || parameterPrefix || !qualifier.empty() ||
        before.empty() || !wordAt(before, before.size() - 1, "AS")) return;
    const auto open = openingParenthesis(before.size());
    if (!open || !*open || !wordAt(before, *open - 1, "REPLACE")) return;
    const auto star = wildcardModifierStar(*open - 1, "EXCEPT");
    if (!star) return;
    dorisReplacementOpening = open;
    dorisReplacementStar = star;
  }
  void locateWildcardExclusion() {
    const auto extension = options.language.extension;
    const bool starRocks = extension == SqlExtension::StarRocks;
    const bool doris = isDorisGrammar(extension);
    if (parameterPrefix || (!doris && !qualifier.empty()) || before.size() < 2) return;
    const auto modifierAt = [&](std::size_t index) {
      return (starRocks && wordAt(before, index, "EXCLUDE")) ||
             ((extension == SqlExtension::ClickHouse || starRocks || doris) && wordAt(before, index, "EXCEPT"));
    };
    if (!starRocks && !doris && extension != SqlExtension::ClickHouse) return;
    const auto open = openingParenthesis(before.size());
    if (open && *open >= 2 && modifierAt(*open - 1) &&
        (*open + 1 == before.size() || isSymbol(before.back(), ",") ||
         (doris && !qualifier.empty() && isSymbol(before.back(), ".")))) {
      wildcardExclusionStar = wildcardModifierStar(*open - 1, doris ? "REPLACE" : "");
      if (wildcardExclusionStar) wildcardExclusionOpening = open;
    } else if (!starRocks && !doris && modifierAt(before.size() - 1) &&
               isSymbol(before[before.size() - 2], "*")) {
      wildcardExclusionStar = before.size() - 2;
    }
  }
  void dorisWildcardColumns(const std::vector<std::string> &starRelation) {
    const auto matches = [](const ModelTable &table, const auto &reverseName) {
      if (reverseName.empty()) return true;
      if (!table.alias.empty()) return reverseName.size() == 1 && table.alias == reverseName.front();
      return reverseName.size() <= table.name.size() &&
          std::equal(reverseName.begin(), reverseName.end(), table.name.rbegin());
    };
    std::unordered_map<std::string, std::vector<std::vector<std::string>>> used;
    const auto replacements = dorisReplacementOpening.has_value();
    const auto addExclusions = [&](std::size_t start, std::size_t end) {
      std::vector<std::string> name;
      const auto add = [&] {
        if (name.empty()) return;
        const auto column = fold(name.back());
        name.pop_back();
        std::reverse(name.begin(), name.end());
        used[column].push_back(std::move(name));
        name.clear();
      };
      for (auto i = start; i < end; ++i) {
        stop();
        if (isSymbol(before[i], ",")) add();
        else if (ident(before[i])) name.push_back(before[i].value);
      }
      if (end < before.size()) add();
    };
    if (replacements) {
      if (cursorQuery)
        for (const auto &projection : cursorQuery->projections) {
          const auto &expression = cursorQuery->expressions.at(projection.expression);
          if (expression.kind != ExprKind::Star ||
              expression.origin.end + base != before[*dorisReplacementStar].range.end) continue;
          for (const auto &column : projection.excludedColumns) {
            std::vector<std::string> prefix(column.name.rbegin() + 1, column.name.rend());
            used[fold(column.name.back())].push_back(std::move(prefix));
          }
        }
      const auto lead = *dorisReplacementOpening - 1;
      if (lead && isSymbol(before[lead - 1], ")"))
        if (const auto exclusions = openingParenthesis(lead - 1); exclusions)
          addExclusions(*exclusions + 1, lead - 1);
      std::size_t depth = 0;
      for (auto i = *dorisReplacementOpening + 1; i < before.size(); ++i) {
        stop();
        if (isSymbol(before[i], "(")) ++depth;
        else if (isSymbol(before[i], ")") && depth) --depth;
        else if (!depth && isSymbol(before[i], ",") && i && ident(before[i - 1]))
          used[fold(before[i - 1].value)].push_back({});
      }
    } else {
      addExclusions(*wildcardExclusionOpening + 1, before.size());
      if (cursorQuery)
        for (const auto &projection : cursorQuery->projections) {
          const auto &expression = cursorQuery->expressions.at(projection.expression);
          if (expression.kind != ExprKind::Star ||
              expression.origin.end + base != before[*wildcardExclusionStar].range.end) continue;
          for (const auto &replacement : projection.replacements)
            used[fold(replacement.target)].push_back({});
        }
    }
    struct Candidate {
      const ModelTable *table;
      const ColumnDefinition *column;
    };
    std::vector<Candidate> candidates;
    std::unordered_map<std::string, std::size_t> counts;
    const std::vector<std::string> selected(qualifier.rbegin(), qualifier.rend());
    const auto collect = [&](const ModelTable &table) {
      if (!table.definition || !matches(table, selected)) return;
      for (const auto &column : table.definition->columns) {
        stop();
        if (candidates.size() >= options.maxCatalogEntries) {
          result.truncated = true;
          break;
        }
        ++counts[fold(column.name)];
        candidates.push_back({&table, &column});
      }
    };
    if (cursorQuery)
      for (const auto &table : cursorQuery->tables) collect(table);
    else
      for (const auto &relation : visible) collect(relation.table);
    for (const auto &candidate : candidates) {
      stop();
      const auto &table = *candidate.table;
      const auto &column = candidate.column->name;
      if (selected.empty() && !matches(table, starRelation)) continue;
      const auto keyName = fold(column);
      const auto excluded = used.find(keyName);
      if (excluded != used.end() &&
          std::any_of(excluded->second.begin(), excluded->second.end(), [&](const auto &prefix) {
            stop();
            return matches(table, prefix);
          })) continue;
      if (!selected.empty() || counts.at(keyName) == 1) {
        listColumns.push_back(column);
      } else if (!replacements && (!table.alias.empty() || !table.name.empty())) {
        const auto &relation = table.alias.empty() ? table.name.back() : table.alias;
        add(relation + "." + column, spelling(relation) + "." + spelling(column),
            "qualify the column to exclude", CompletionKind::Column, 140, std::string::npos, 0,
            result.replacement, column);
      }
    }
  }
  void locateDuckDbWildcard() {
    if (options.language.extension != SqlExtension::DuckDb || parameterPrefix || before.size() < 3) return;
    const auto isModifier = [&](std::size_t index) {
      return wordAt(before, index, "EXCLUDE") || wordAt(before, index, "REPLACE") ||
             wordAt(before, index, "RENAME");
    };
    const auto backward = [&](std::size_t end, auto accepts) -> std::optional<std::size_t> {
      std::size_t depth = 0;
      while (end) {
        --end;
        if ((end & 127u) == 0) stop();
        if (isSymbol(before[end], ")")) ++depth;
        else if (isSymbol(before[end], "(")) {
          if (!depth) break;
          --depth;
        } else if (!depth) {
          if (accepts(end)) return end;
          if (wordAt(before, end, "SELECT") || wordAt(before, end, "FROM") ||
              isSymbol(before[end], ",") || isSymbol(before[end], ";")) break;
        }
      }
      return {};
    };
    auto opening = openingParenthesis(before.size());
    if (opening && (!*opening || !isModifier(*opening - 1))) opening.reset();
    const auto modifier = opening ? std::optional<std::size_t>(*opening - 1) : backward(before.size(), isModifier);
    if (!modifier) return;
    const auto star = backward(*modifier, [&](std::size_t i) {
      return i && isSymbol(before[i], "*") && (isSymbol(before[i - 1], ".") ||
          isSymbol(before[i - 1], ",") || wordAt(before, i - 1, "SELECT") ||
          wordAt(before, i - 1, "ALL") || wordAt(before, i - 1, "DISTINCT"));
    });
    if (!star) return;

    bool alias = false;
    std::size_t depth = 0;
    for (auto i = opening ? *opening + 1 : *modifier + 1; i < before.size(); ++i) {
      if ((i & 127u) == 0) stop();
      if (isSymbol(before[i], "(")) ++depth;
      else if (isSymbol(before[i], ")") && depth) --depth;
      else if (!depth && wordAt(before, i, "AS")) alias = true;
      else if (!depth && isSymbol(before[i], ",")) alias = false;
    }
    using Kind = DuckDbWildcardKind;
    const auto kind = wordAt(before, *modifier, "EXCLUDE") ? Kind::Exclude :
        wordAt(before, *modifier, "RENAME") ? (alias ? Kind::RenameTarget : Kind::RenameSource) :
        alias ? Kind::ReplaceTarget : Kind::ReplaceValue;
    duckDbWildcard = DuckDbWildcardSite{*star, opening.has_value(), kind};
  }
  std::string duckDbWildcardRecovery() const {
    if (!duckDbWildcard) return {};
    const auto next = nextCompletionToken();
    const bool boundary = next == tokens.end() || next->kind == TokenKind::End || isSymbol(*next, ";") ||
        (next->kind == TokenKind::Word && (fold(next->value) == "FROM" ||
                                          fold(next->value) == "REPLACE" || fold(next->value) == "RENAME"));
    const bool close = next != tokens.end() && isSymbol(*next, ")");
    using Kind = DuckDbWildcardKind;
    std::string suffix;
    if ((boundary || close) && (duckDbWildcard->kind == Kind::RenameSource ||
                                duckDbWildcard->kind == Kind::ReplaceValue))
      suffix = " AS nvd_wildcard_target";
    if (boundary && duckDbWildcard->open) suffix += ")";
    return suffix;
  }
  bool duckDbColumnSelectorGrammar() {
    using Site = DuckDbColumnCompletion;
    const auto site = nameSite.duckDbColumns;
    if (site == Site::None) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (parameterPrefix) return true;
    if (site == Site::Argument) {
      if (!quotedPrefix)
        add("*", "*", "all visible columns", CompletionKind::Keyword, 147);
      if (qualifier.empty() && !quotedPrefix) {
        add("LAMBDA", "lambda column_name: ", "select by column name or optional index",
            CompletionKind::Snippet, 143, 7, 11);
        add("['']", "['']", "choose columns by name", CompletionKind::Keyword, 144, 2);
        add("''", "''", "choose columns by regular expression", CompletionKind::Keyword, 140, 1);
        for (const auto &relation : visible) {
          stop();
          add(relation.alias + ".*", spelling(relation.alias) + ".*",
              "columns from " + relation.alias, CompletionKind::Alias, 136);
        }
      }
      return true;
    }
    if (!qualifier.empty() || quotedPrefix) return true;
    std::set<std::string> listed;
    for (const auto &name : nameSite.duckDbSelectedColumns) listed.insert(fold(name));
    std::size_t visited = 0;
    for (const auto &relation : visible) {
      const auto table = definition(relation);
      if (!table) continue;
      for (const auto &column : table->columns) {
        if ((visited++ & 127u) == 0) stop();
        if (visited > options.maxCatalogEntries) { result.truncated = true; return true; }
        if (!listed.insert(fold(column.name)).second) continue;
        std::string literal = "'";
        for (const auto ch : column.name) {
          if (ch == '\'') literal += '\'';
          literal += ch;
        }
        literal += '\'';
        add(column.name, literal, "column selected by its name", CompletionKind::Column, 145);
      }
    }
    return true;
  }
  bool duckDbWildcardGrammar() {
    using Kind = DuckDbWildcardKind;
    if (!duckDbWildcard || duckDbWildcard->kind == Kind::ReplaceValue) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    const bool replace = duckDbWildcard->kind == Kind::ReplaceTarget;
    if (duckDbWildcard->kind == Kind::RenameTarget || (replace && !qualifier.empty())) return true;
    const auto overlaps = [&](const auto &a, const auto &b) {
      const auto size = std::min(a.size(), b.size());
      return std::equal(a.rbegin(), a.rbegin() + size, b.rbegin(),
          [&](const auto &x, const auto &y) { return fold(x) == fold(y); });
    };
    std::vector<std::string> prefix;
    for (auto i = duckDbWildcard->star; i >= 2 && isSymbol(before[i - 1], ".") && ident(before[i - 2]); i -= 2)
      prefix.insert(prefix.begin(), before[i - 2].value);

    std::unordered_map<std::string, std::vector<std::vector<std::string>>> used;
    const auto record = [&](const std::vector<std::string> &name) {
      used[fold(name.back())].push_back(name);
    };
    if (cursorQuery)
      for (const auto &projection : cursorQuery->projections) {
        stop();
        const auto &star = cursorQuery->expressions.at(projection.expression);
        if (star.kind != ExprKind::Star || star.origin.end + base != before[duckDbWildcard->star].range.end)
          continue;
        for (const auto &column : projection.excludedColumns) record(column.name);
        for (const auto &column : projection.replacements) record({column.target});
        for (const auto &column : projection.renames) record(column.source);
        break;
      }

    std::unordered_set<std::string> offered;
    std::size_t examined = 0;
    const auto collect = [&](const ModelTable &table) {
      if (!table.definition) return;
      auto owner = table.alias.empty() ? table.name : std::vector<std::string>{table.alias};
      if (owner.empty()) owner = {table.definition->name};
      if ((!prefix.empty() && (owner.size() < prefix.size() || !overlaps(owner, prefix))) ||
          (!qualifier.empty() && (owner.size() < qualifier.size() || !overlaps(owner, qualifier)))) return;
      for (const auto &column : table.definition->columns) {
        stop();
        if (examined++ >= options.maxCatalogEntries) { result.truncated = true; break; }
        auto folded = fold(column.name);
        if (offered.count(folded)) continue;
        auto name = qualifier;
        name.push_back(column.name);
        if (const auto found = used.find(folded); found != used.end() &&
            std::any_of(found->second.begin(), found->second.end(), [&](const auto &entry) {
              return overlaps(entry, name);
            })) continue;
        offered.insert(std::move(folded));
        add(column.name, spelling(column.name, quotedPrefix),
            replace ? "column to replace" : duckDbWildcard->kind == Kind::RenameSource
                ? "source column to rename" : "column to exclude",
            CompletionKind::Column, 145);
      }
    };
    if (cursorQuery)
      for (const auto &table : cursorQuery->tables) collect(table);
    else
      for (const auto &relation : visible) collect(relation.table);
    return true;
  }
  bool wildcardExclusionGrammar() {
    if (!wildcardExclusionStar && !dorisReplacementStar) return false;
    const auto star = dorisReplacementStar ? *dorisReplacementStar : *wildcardExclusionStar;
    std::vector<std::string> selected;
    const bool foldColumns = options.language.extension == SqlExtension::StarRocks;
    const auto relationName = [](const auto &name) { return name; };
    const auto columnName = [&](const auto &name) { return foldColumns ? fold(name) : name; };
    for (auto i = star; i >= 2 && isSymbol(before[i - 1], ".") && ident(before[i - 2]); i -= 2) {
      stop();
      selected.push_back(relationName(before[i - 2].value));
    }
    columnListDetail = dorisReplacementStar ? "column replaced in the wildcard" : "column to exclude from the wildcard";
    expect = Expect::ColumnList;
    punctuationCompletion = true;
    if (isDorisGrammar(options.language.extension)) {
      dorisWildcardColumns(selected);
      return true;
    }
    std::unordered_set<std::string> used;
    if (wildcardExclusionOpening)
      for (auto i = *wildcardExclusionOpening + 1; i < before.size(); ++i) {
        stop();
        if (ident(before[i])) used.insert(columnName(before[i].value));
      }
    const auto matches = [&](const ModelTable &table) {
      if (selected.empty()) return true;
      if (!table.alias.empty()) return selected.size() == 1 && relationName(table.alias) == selected.front();
      return selected.size() <= table.name.size() &&
          std::equal(selected.begin(), selected.end(), table.name.rbegin(),
                     [&](const auto &a, const auto &b) { return a == relationName(b); });
    };
    const auto columns = [&](const ModelTable &table) {
      if (!table.definition || !matches(table)) return;
      for (const auto &column : table.definition->columns) {
        stop();
        if (used.count(columnName(column.name))) continue;
        if (listColumns.size() >= options.maxCatalogEntries) {
          result.truncated = true;
          break;
        }
        listColumns.push_back(column.name);
      }
    };
    if (cursorQuery)
      for (const auto &table : cursorQuery->tables) columns(table);
    else
      for (const auto &relation : visible) columns(relation.table);
    return true;
  }
  bool selectContinuationGrammar() {
    if (before.size() < 2 || parameterPrefix ||
        (!qualifier.empty() && dialect != Dialect::Oracle)) return false;
    // Read the nearest query block to the left of the cursor. Completed
    // nested expressions are opaque, and an unmatched '(' ends this block.
    std::vector<const Token *> terms;
    std::size_t closed = 0;
    bool foundSelect = false;
    for (std::size_t i = before.size(), scanned = 0; i && scanned < 384; --i, ++scanned) {
      if ((scanned & 63u) == 0) stop();
      const auto &t = before.at(i - 1);
      if (t.kind == TokenKind::Symbol && t.value == ")") {
        if (!closed) terms.push_back(&t);
        ++closed;
        continue;
      }
      if (t.kind == TokenKind::Symbol && t.value == "(") {
        if (!closed) break;
        --closed;
        continue;
      }
      if (closed) continue;
      if (t.kind == TokenKind::Symbol && t.value == ";") break;
      terms.push_back(&t);
      if (t.kind == TokenKind::Word && fold(t.value) == "SELECT") {
        foundSelect = true;
        break;
      }
    }
    if (!foundSelect || terms.size() < 2) return false;
    std::reverse(terms.begin(), terms.end());
    const auto word = [&](std::size_t i) {
      return i < terms.size() && terms[i]->kind == TokenKind::Word ? fold(terms[i]->value) : std::string{};
    };
    const auto lastIndex = terms.size() - 1;
    const auto last = word(lastIndex);
    std::size_t head = 0;
    static const std::set<std::string> clauses{
        "FROM", "JOIN", "APPLY", "WHERE", "ON", "GROUP", "HAVING", "ORDER",
        "LIMIT", "OFFSET", "FETCH", "WINDOW", "UNION", "EXCEPT", "INTERSECT",
        "INTO", "FOR", "RETURNING", "QUALIFY", "CONNECT", "START", "USING"};
    using Wait = RowLockWaitGrammar;
    const auto locks = rowLockGrammar(dialect, options.language);
    const bool postgresRowLocks = locks.keyStrengths;
    const bool oracleHierarchy = dialect == Dialect::Oracle;
    const bool hierarchyGrammar = oracleHierarchy || dialect == Dialect::Exasol;
    const bool locksColumns = locks.targets == RowLockTargets::Columns;
    const bool oracleExtendedWait =
        featureStatus(dialect, options.language, SqlFeature::OracleExtendedRowLockWait) == FeatureStatus::Available;
    const bool legacyLocks = locks.legacyShare != Wait::Unavailable;
    const bool rowLocks = locks.update != Wait::Unavailable;
    const bool forShare = locks.share != Wait::Unavailable;
    const bool lockTargets = locks.targets != RowLockTargets::None;
    for (std::size_t i = 1; i <= lastIndex; ++i) {
      const auto token = word(i);
      if (((clauses.count(token) && (token != "APPLY" || dialect == Dialect::SQLServer)) ||
           (legacyLocks && token == "LOCK")) &&
          terms[i-1]->value != ".") head = i;
    }
    const auto clause = word(head);
    const auto &end = *terms.back();
    static const std::set<std::string> incomplete{
        "AS", "ALL", "DISTINCT", "TOP", "BY", "WHEN", "THEN", "ELSE", "CASE",
        "AND", "OR", "NOT", "IS", "LIKE", "ILIKE", "IN", "BETWEEN", "OVER", "FILTER"};
    const bool joinModifier = (clause == "FROM" || clause == "JOIN") &&
        (last == "LEFT" || last == "RIGHT" || last == "FULL" ||
         last == "INNER" || last == "CROSS" || last == "OUTER");
    const auto previous = word(lastIndex - 1);
    const auto &beforeEnd = *terms[lastIndex - 1];
    const bool wildcard = clause == "SELECT" && end.value == "*" &&
        (previous == "SELECT" || previous == "ALL" || previous == "DISTINCT" ||
         (beforeEnd.kind == TokenKind::Symbol && (beforeEnd.value == "." || beforeEnd.value == ",")));
    std::vector<std::string> choices;
    const auto extension = options.language.extension;
    const bool from = clause == "FROM" || clause == "JOIN";
    const bool namedTable = from && head + 1 <= lastIndex && !isSymbol(*terms[head + 1], ")");
    const auto findWord = [&](std::string_view spelling) {
      return std::find_if(terms.begin() + head + 1, terms.end(), [&](const auto *token) {
        return token->kind == TokenKind::Word && fold(token->value) == spelling;
      });
    };
    const auto hierarchyClauseWritten = [&](std::string_view first, std::string_view second) {
      for (std::size_t i = 1; i < lastIndex; ++i)
        if (word(i) == first && word(i + 1) == second) return true;
      return false;
    };
    const bool hasConnectBy = hierarchyGrammar && hierarchyClauseWritten("CONNECT", "BY");
    const bool hasStartWith = hierarchyGrammar && hierarchyClauseWritten("START", "WITH");
    const bool lockTarget = lockTargets && clause == "FOR" &&
        findWord("OF") != terms.end() &&
        (last == "OF" || isSymbol(end, ",") || (locksColumns && isSymbol(end, ".")));
    if ((quotedPrefix || !qualifier.empty()) && !lockTarget) return false;
    const bool postgresSample = dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(extension);
    const auto lockWaitChoices = [&](Wait mode) {
      std::vector<std::string> wait;
      if (mode >= Wait::Immediate) {
        wait = {"NOWAIT", "SKIP LOCKED"};
        if (locks.noWaitAlias) wait.push_back("NO_WAIT");
      }
      if (mode >= Wait::Integer) wait.push_back("WAIT");
      return wait;
    };
    const auto forWait = word(head + 1) == "SHARE" ? locks.share : locks.update;
    if (dialect == Dialect::SQLServer && clause == "FOR") {
      const auto format = word(head + 1);
      const auto mode = word(head + 2);
      if (head == lastIndex) choices = {"JSON", "XML", "BROWSE"};
      else if (format == "JSON" && head + 1 == lastIndex) choices = {"AUTO", "PATH"};
      else if (format == "XML" && head + 1 == lastIndex) choices = {"RAW", "AUTO", "EXPLICIT", "PATH"};
      else if (format == "XML" && last == "BINARY") choices = {"BASE64"};
      else if (format == "XML" && last == "ELEMENTS") choices = {"ABSENT", "XSINIL"};
      else if (!mode.empty() && isSymbol(end, ",") && (format == "JSON" || format == "XML")) {
        sqlServerSerializationList = true;
        const auto offer = [&](std::string candidate, std::string_view headWord) {
          if (findWord(headWord) == terms.end()) choices.push_back(std::move(candidate));
        };
        if (format == "JSON") {
          if (findWord("WITHOUT_ARRAY_WRAPPER") == terms.end()) offer("ROOT", "ROOT");
          if (findWord("ROOT") == terms.end()) offer("WITHOUT_ARRAY_WRAPPER", "WITHOUT_ARRAY_WRAPPER");
          offer("INCLUDE_NULL_VALUES", "INCLUDE_NULL_VALUES");
        } else {
          offer("ROOT", "ROOT");
          offer("TYPE", "TYPE");
          offer("BINARY BASE64", "BINARY");
          if (mode != "EXPLICIT") offer("ELEMENTS", "ELEMENTS");
          if (mode != "PATH" && findWord("XMLSCHEMA") == terms.end()) offer("XMLDATA", "XMLDATA");
          if ((mode == "AUTO" || mode == "RAW") && findWord("XMLDATA") == terms.end())
            offer("XMLSCHEMA", "XMLSCHEMA");
        }
      }
    } else if (rowLocks && clause == "FOR") {
      if (head == lastIndex) {
        choices = {"UPDATE"};
        if (forShare) choices.push_back("SHARE");
        if (postgresRowLocks) choices.insert(choices.end(), {"NO KEY UPDATE", "KEY SHARE"});
      } else if (postgresRowLocks && head + 1 == lastIndex && last == "NO") {
        choices = {"KEY UPDATE"};
      } else if (postgresRowLocks && head + 1 == lastIndex && last == "KEY") {
        choices = {"SHARE"};
      } else if (postgresRowLocks && head + 2 == lastIndex && previous == "NO" && last == "KEY") {
        choices = {"UPDATE"};
      } else if (last == "SKIP" && forWait >= Wait::Immediate) {
        choices = {"LOCKED"};
      } else if (oracleExtendedWait && last == "WAIT") {
        choices = {"FOREVER"};
      } else if (oracleExtendedWait && previous == "WAIT" && end.kind == TokenKind::Number &&
                 end.value.find_first_not_of("0123456789") == std::string::npos) {
        choices = {"SECONDS", "MILLISECONDS", "MICROSECONDS"};
      } else if (lockTarget) {
        expect = Expect::FixedKeywords;
        if (locksColumns) {
          columns();
          return true;
        }
        const auto offer = [&](const std::string &alias, const ModelTable &table) {
          if (alias.empty() || (postgresRowLocks &&
              (table.postgresFunction != PostgresRowFunction::None || table.postgresTableFunction ||
               (table.query && !table.name.empty()))))
            return;
          add(alias, spelling(alias, quotedPrefix), "relation in this SELECT", CompletionKind::Alias, 145);
          if (dialect == Dialect::TiDB && !table.name.empty() && table.name.back() != alias)
            add(table.name.back(), spelling(table.name.back(), quotedPrefix),
                "base table in this SELECT", CompletionKind::Table, 140);
        };
        if (cursorQuery)
          for (const auto &symbol : cursorQuery->scope.tables)
            offer(symbol.name, cursorQuery->tables.at(symbol.table));
        else
          for (const auto &relation : visible)
            offer(relation.alias, relation.table);
        return true;
      } else if (ident(end) && findWord("OF") != terms.end() &&
                 findWord("NOWAIT") == terms.end() && findWord("NO_WAIT") == terms.end() &&
                 findWord("LOCKED") == terms.end() && findWord("WAIT") == terms.end()) {
        choices = lockWaitChoices(forWait);
      } else if (findWord("OF") == terms.end() && (last == "UPDATE" || (last == "SHARE" && forShare))) {
        choices = lockWaitChoices(forWait);
        if (lockTargets) choices.insert(choices.begin(), "OF");
      }
    } else if (legacyLocks && clause == "LOCK") {
      if (head == lastIndex) choices = {"IN SHARE MODE"};
      else if (last == "IN") choices = {"SHARE MODE"};
      else if (last == "SHARE") choices = {"MODE"};
      else if (last == "MODE") choices = lockWaitChoices(locks.legacyShare);
      else if (locks.legacyShare >= Wait::Immediate && last == "SKIP") choices = {"LOCKED"};
    } else if (namedTable && postgresSample && last == "TABLESAMPLE") {
      choices = {"SYSTEM", "BERNOULLI"};
    } else if (namedTable && extension == SqlExtension::CockroachDb && last == "OF" &&
               previous == "AS") {
      choices = {"SYSTEM TIME"};
    } else if (namedTable && extension == SqlExtension::CockroachDb && last == "SYSTEM" &&
               previous == "OF" && lastIndex > 2 && word(lastIndex - 2) == "AS") {
      choices = {"TIME"};
    } else if (extension == SqlExtension::ClickHouse && clause == "LIMIT" &&
               head + 1 == lastIndex && end.kind == TokenKind::Number) {
      choices = {"BY", "OFFSET"};
    } else if (hierarchyGrammar && (clause == "CONNECT" || clause == "START") && head == lastIndex) {
      choices = {clause == "CONNECT" ? "BY" : "WITH"};
    } else if (oracleHierarchy && hasConnectBy && clause == "ORDER" && head + 1 == lastIndex && last == "SIBLINGS") {
      choices = {"BY"};
    } else if ((clause == "GROUP" || clause == "ORDER") && head == lastIndex) {
      choices = {"BY"};
      if (oracleHierarchy && hasConnectBy && clause == "ORDER" && !hierarchyClauseWritten("GROUP", "BY"))
        choices.push_back("SIBLINGS BY");
    } else if (joinModifier) {
      choices = {"JOIN"};
      if (last == "LEFT" || last == "RIGHT" || last == "FULL") choices.push_back("OUTER JOIN");
    } else if (head == lastIndex || incomplete.count(last) ||
               (end.kind == TokenKind::Symbol && end.value != ")" && !wildcard)) {
      return false;
    } else if (clause == "SELECT") {
      choices = {"FROM"};
      if (wildcard && (extension == SqlExtension::DuckDb || extension == SqlExtension::StarRocks))
        choices.push_back("EXCLUDE");
      if (wildcard && (extension == SqlExtension::ClickHouse || isOlapExtension(extension)))
        choices.push_back("EXCEPT");
      if (wildcard && isDorisGrammar(extension)) choices.push_back("REPLACE");
      if (!wildcard && previous != "AS")
        choices.push_back("AS");
    } else if (clause == "JOIN") {
      bool requiresCondition = true;
      for (auto i = head; i && head - i < 4; --i) {
        const auto modifier = word(i - 1);
        if (modifier == "CROSS" || modifier == "NATURAL") requiresCondition = false;
        if (modifier != "LEFT" && modifier != "RIGHT" && modifier != "INNER" &&
            modifier != "FULL" && modifier != "OUTER") break;
      }
      if (requiresCondition) {
        choices = {"ON"};
        if (dialect != Dialect::SQLServer) choices.push_back("USING");
      }
    }
    if (choices.empty() && (clause == "FROM" || clause == "JOIN" || clause == "USING")) {
      choices = {"WHERE", "JOIN", "LEFT JOIN", "INNER JOIN", "GROUP BY", "ORDER BY"};
    } else if (clause == "GROUP" && word(head + 1) == "BY") {
      choices = {"HAVING", "ORDER BY"};
    } else if (clause == "ORDER" && (word(head + 1) == "BY" ||
               (oracleHierarchy && hasConnectBy && word(head + 1) == "SIBLINGS" && word(head + 2) == "BY"))) {
      if (last != "ASC" && last != "DESC" && last != "FIRST" && last != "LAST")
        choices = {"ASC", "DESC"};
      if ((dialect == Dialect::PostgreSQL || dialect == Dialect::Oracle) &&
          last != "FIRST" && last != "LAST") {
        choices.push_back("NULLS FIRST");
        choices.push_back("NULLS LAST");
      }
    }
    bool finishedPredicate = false;
    const bool hierarchyPredicate = hierarchyGrammar && (clause == "CONNECT" || clause == "START");
    if (clause == "WHERE" || clause == "HAVING" || clause == "ON" || hierarchyPredicate) {
      static const std::set<std::string_view> signs{"=", "!=", "<>", "<", ">", "<=", ">=", "<=>"};
      bool pendingBetween = false;
      for (std::size_t i = head + 1; i < lastIndex; ++i) {
        const auto current = word(i);
        if (current == "BETWEEN") {
          pendingBetween = true;
          finishedPredicate = false;
        } else if (pendingBetween && current == "AND") {
          pendingBetween = false;
          finishedPredicate = true;
        } else if (current == "AND" || current == "OR") {
          finishedPredicate = false;
        } else if (current == "IS" || current == "LIKE" || current == "ILIKE" ||
                   current == "IN" || (terms[i]->kind == TokenKind::Symbol && signs.count(terms[i]->value))) {
          finishedPredicate = true;
        }
      }
      if (pendingBetween) choices = {"AND"};
      else if (finishedPredicate || last == "TRUE" || last == "FALSE") {
        choices = {"AND", "OR"};
        if (clause == "ON") choices.insert(choices.end(), {"JOIN", "LEFT JOIN", "WHERE"});
        if (clause != "HAVING") choices.push_back("GROUP BY");
        choices.push_back("ORDER BY");
      }
    }
    if (dialect == Dialect::Teradata && !joinModifier &&
        (from || clause == "USING" || clause == "GROUP" || clause == "QUALIFY" || finishedPredicate)) {
      const auto blocked = [](const Token *token) {
        if (token->kind != TokenKind::Word) return false;
        const auto word = fold(token->value);
        return word == "TOP" || word == "SAMPLE" || word == "CUBE" || word == "ROLLUP" || word == "GROUPING";
      };
      if (std::none_of(terms.begin(), terms.end(), blocked)) choices.push_back("SAMPLE");
    }
    if (hierarchyGrammar && !joinModifier && (from || clause == "USING" ||
        ((clause == "WHERE" || clause == "ON" || hierarchyPredicate) && finishedPredicate))) {
      if (!hasStartWith) choices.push_back("START WITH");
      if (!hasConnectBy) choices.push_back("CONNECT BY");
      if (oracleHierarchy && hasConnectBy) choices.push_back("ORDER SIBLINGS BY");
    }
    if (rowFunctionEndsAt(before.size()))
      choices.insert(choices.begin(),"WITH ORDINALITY");
    if (!joinModifier && namedTable) {
      const bool relationName = ident(end) && last != "AS";
      if (extension == SqlExtension::ClickHouse) {
        const bool sampled = findWord("SAMPLE") != terms.end();
        if (relationName && !sampled) {
          choices.insert(choices.begin(), "SAMPLE");
          if (findWord("FINAL") == terms.end()) choices.insert(choices.begin(), "FINAL");
        }
        if (sampled && end.kind == TokenKind::Number)
          choices.insert(choices.begin(), "OFFSET");
      } else if (postgresSample) {
        const auto sample = findWord("TABLESAMPLE");
        if (relationName && sample == terms.end()) choices.push_back("TABLESAMPLE");
        if (sample != terms.end() && isSymbol(end, ")") && findWord("REPEATABLE") == terms.end())
          choices.insert(choices.begin(), "REPEATABLE");
      } else if (extension == SqlExtension::CockroachDb && relationName &&
                 findWord("SYSTEM") == terms.end() && !isSymbol(end, ")")) {
        choices.insert(choices.begin(), "AS OF SYSTEM TIME");
      }
    }
    const bool page = !joinModifier && (clause == "FROM" || clause == "USING" ||
        ((clause == "GROUP" || clause == "ORDER") && word(head + 1) == "BY"));
    if (page) {
      if (mysql(dialect) || dialect == Dialect::PostgreSQL || dialect == Dialect::SQLite || dialect == Dialect::H2)
        choices.push_back("LIMIT");
      if (dialect == Dialect::PostgreSQL || dialect == Dialect::H2)
        choices.push_back("FETCH FIRST");
      if (dialect == Dialect::SQLServer && clause == "ORDER") choices.push_back("OFFSET");
    }
    if (dialect == Dialect::Db2 && !joinModifier &&
        (page || clause == "FETCH" || ((clause == "WHERE" || clause == "HAVING") && finishedPredicate))) {
      if (clause != "FETCH") choices.insert(choices.end(), {"OFFSET", "FETCH FIRST", "LIMIT"});
      choices.insert(choices.end(), {"FOR READ ONLY", "OPTIMIZE FOR", "WITH UR", "WITH CS", "WITH RS", "WITH RR"});
    }
    if (dialect == Dialect::Oracle && options.language.oracleAtLeast(12) &&
        (page || (!joinModifier && (clause == "WHERE" || clause == "HAVING") && finishedPredicate)))
      choices.insert(choices.end(), {"OFFSET", "FETCH FIRST"});
    if (rowLocks && !joinModifier &&
        (clause == "FROM" || clause == "USING" || clause == "LIMIT" ||
         ((postgresRowLocks || dialect == Dialect::H2) && (clause == "OFFSET" || clause == "FETCH")) ||
         (clause == "WHERE" && finishedPredicate) ||
         (clause == "ORDER" && word(head + 1) == "BY"))) {
      choices.push_back("FOR UPDATE");
      if (forShare) choices.push_back("FOR SHARE");
      if (legacyLocks) choices.push_back("LOCK IN SHARE MODE");
      if (postgresRowLocks) choices.insert(choices.end(), {"FOR NO KEY UPDATE", "FOR KEY SHARE"});
    }
    if (dialect == Dialect::SQLServer && !joinModifier &&
        (clause == "FROM" || clause == "FETCH" || clause == "OFFSET" ||
         (clause == "WHERE" && finishedPredicate) || (clause == "ORDER" && word(head + 1) == "BY")))
      choices.insert(choices.end(), {"FOR JSON PATH", "FOR XML PATH", "FOR BROWSE"});
    if (sqlServerNamedWindowCompletion() && !joinModifier &&
        (from || ((clause == "WHERE" || clause == "HAVING") && finishedPredicate) ||
         (clause == "GROUP" && word(head + 1) == "BY")))
      choices.push_back("WINDOW");
    if (hasFeatureGrammar({dialect, extension}, SqlFeature::Qualify) && !joinModifier &&
        (from || clause == "USING" || clause == "WHERE" || clause == "HAVING" ||
         clause == "WINDOW" || (clause == "ON" && finishedPredicate) ||
         (clause == "GROUP" && word(head + 1) == "BY")))
      choices.push_back("QUALIFY");
    const auto nextToken = std::lower_bound(tokens.begin(), tokens.end(), result.replacement.end,
        [](const Token &token, std::size_t at) { return token.range.begin < at; });
    const auto next = std::find_if(nextToken, tokens.end(), [](const Token &token) {
      return token.kind != TokenKind::Comment;
    });
    if (next != tokens.end() && next->kind == TokenKind::Word) {
      const auto nextWord = fold(next->value);
      choices.erase(std::remove_if(choices.begin(), choices.end(), [&](const auto &choice) {
        return choice.substr(0,choice.find(' ')) == nextWord;
      }), choices.end());
    }
    const auto typed = fold(prefix);
    if (choices.empty() || (!typed.empty() && std::none_of(choices.begin(), choices.end(),
        [&](const auto &choice) { return choice.rfind(typed, 0) == 0; }))) return false;
    keywordChoices = std::move(choices);
    expect = Expect::SelectContinuation;
    return true;
  }
  bool dorisWildcardContinuation() {
    if (!isDorisGrammar(options.language.extension) || before.empty() || quotedPrefix ||
        parameterPrefix || !qualifier.empty() || !isSymbol(before.back(), ")")) return false;
    const auto opening = openingParenthesis(before.size() - 1);
    if (!opening || *opening < 2) return false;
    const auto modifier = *opening - 1;
    const bool replaces = wordAt(before, modifier, "REPLACE");
    if (!replaces && !wordAt(before, modifier, "EXCEPT")) return false;
    const auto other = replaces ? "EXCEPT" : "REPLACE";
    const auto star = wildcardModifierStar(modifier, other);
    if (!star) return false;
    const auto typed = fold(prefix);
    if (std::string_view("FROM").substr(0, typed.size()) != typed &&
        (*star + 1 != modifier || std::string_view(other).substr(0, typed.size()) != typed)) return false;
    keywordChoices = {"FROM"};
    if (*star + 1 == modifier) keywordChoices.push_back(other);
    const auto next = nextCompletionToken();
    if (next != tokens.end() && next->kind == TokenKind::Word) {
      const auto following = fold(next->value);
      keywordChoices.erase(std::remove(keywordChoices.begin(), keywordChoices.end(), following), keywordChoices.end());
    }
    if (keywordChoices.empty()) return false;
    expect = Expect::SelectContinuation;
    return true;
  }
  AliasClause aliasClauseAtCursor() const {
    if (!cursorQuery || cursorQuery->kind != StatementKind::Select ||
        !qualifier.empty() || parameterPrefix) return AliasClause::None;
    const auto identifierMarker = canonicalIdentifier(dialect, marker, false);
    const auto markerExpression = [&](ExprId id) {
      const auto &expr = cursorQuery->expressions.at(id);
      return expr.kind == ExprKind::Name && expr.name.size() == 1 &&
             expr.name.front() == identifierMarker;
    };
    if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::Qualify) && cursorQuery->qualify) {
      const auto &predicate = cursorQuery->expressions.at(cursorQuery->qualify);
      const auto at = result.replacement.begin - base;
      if (predicate.origin.begin <= at && at < predicate.origin.end) return AliasClause::Qualify;
    }
    for (const auto &order : cursorQuery->orderBy)
      if (markerExpression(order.expression)) return AliasClause::OrderBy;
    for (const auto id : cursorQuery->distinctOn)
      if (markerExpression(id)) return AliasClause::OrderBy;
    const bool oracleGrouping =
        featureStatus(dialect, options.language, SqlFeature::OracleGroupingAliases) == FeatureStatus::Available;
    if (oracleGrouping && cursorQuery->having) {
      const auto &predicate = cursorQuery->expressions.at(cursorQuery->having);
      const auto at = result.replacement.begin - base;
      if (predicate.origin.begin <= at && at < predicate.origin.end) return AliasClause::Having;
    }
    if (oracleGrouping || dialect == Dialect::PostgreSQL || mysql(dialect) || dialect == Dialect::SQLite)
      for (auto group : cursorQuery->groupBy)
        if (markerExpression(group)) return AliasClause::GroupBy;
    return AliasClause::None;
  }
  bool starRocksQualifyGrammar() {
    if (options.language.extension != SqlExtension::StarRocks || before.empty()) return false;
    if (cursorQuery && cursorQuery->qualify) {
      const auto identifierMarker = canonicalIdentifier(dialect, marker, false);
      for (const auto &order : cursorQuery->orderBy) {
        std::vector<ExprId> work{order.expression};
        while (!work.empty()) {
          stop();
          const auto &expr = cursorQuery->expressions.at(work.back());
          work.pop_back();
          if (expr.kind == ExprKind::Name && !expr.name.empty() && expr.name.back() == identifierMarker) {
            expect = Expect::ColumnList;
            punctuationCompletion = true;
            columnListDetail = "projected column after QUALIFY";
            if (qualifier.empty())
              for (const auto &projection : cursorQuery->projections) {
                stop();
                const auto &item = cursorQuery->expressions.at(projection.expression);
                if (item.kind == ExprKind::Name && !item.name.empty())
                  listColumns.push_back(projection.alias.empty() ? item.name.back() : projection.alias);
              }
            return true;
          }
          work.insert(work.end(), expr.operands.begin(), expr.operands.end());
        }
      }
    }
    if (quotedPrefix || parameterPrefix || !qualifier.empty()) return false;
    const auto last = before.size() - 1;
    if (wordAt(before, last, "QUALIFY")) {
      expect = Expect::Expression;
      punctuationCompletion = true;
      return true;
    }
    if (!isSymbol(before[last], ")")) return false;
    const auto open = openingParenthesis(last);
    if (!open || !*open) return false;
    if (*open >= 2 && wordAt(before, *open - 2, "QUALIFY") && *open + 1 == last &&
        (wordAt(before, *open - 1, "ROW_NUMBER") || wordAt(before, *open - 1, "RANK") ||
         wordAt(before, *open - 1, "DENSE_RANK"))) {
      keywordChoices = {"OVER"};
    } else if (*open >= 5 && wordAt(before, *open - 1, "OVER") &&
               wordAt(before, *open - 5, "QUALIFY") && prefix.empty()) {
      keywordChoices = {"= 1", "<= 1", ">= 1"};
    } else {
      return false;
    }
    const auto next = nextCompletionToken();
    if (next != tokens.end() && (wordAt(tokens, std::size_t(next - tokens.begin()), "OVER") ||
        (next->kind == TokenKind::Symbol && next->value != ";" && next->value != ")")))
      return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    return true;
  }
  bool caseGrammar() {
    if (caseFrames.empty()) return false;
    expect=Expect::Expression;
    if (quotedPrefix || parameterPrefix || !qualifier.empty()) return true;
    const auto &frame=caseFrames.back();
    const auto &tail=before.back();
    static const std::set<std::string> operators{
        "AND","OR","NOT","IS","LIKE","ILIKE","BETWEEN","IN","COLLATE","FROM","DISTINCT","AT"};
    const bool complete=frame.anchor+1<before.size() &&
        ((ident(tail) && (tail.kind==TokenKind::Identifier || !operators.count(fold(tail.value)))) ||
         tail.kind==TokenKind::Number || tail.kind==TokenKind::String || tail.kind==TokenKind::Parameter ||
         isSymbol(tail,")") || isSymbol(tail,"]"));
    const auto next=nextCompletionToken();
    const auto offer=[&](const char *keyword) {
      if (next==tokens.end() || next->kind!=TokenKind::Word || fold(next->value)!=keyword)
        add(keyword,keyword,"CASE expression",CompletionKind::Keyword,175);
    };
    if (frame.phase==CasePhase::Subject && (complete || frame.anchor+1==before.size()))
      offer("WHEN");
    else if (complete && frame.phase==CasePhase::Condition && !frame.pendingBetween)
      offer("THEN");
    else if (complete && frame.phase==CasePhase::Result) {
      offer("WHEN");
      offer("ELSE");
      offer("END");
    } else if (complete && frame.phase==CasePhase::Fallback)
      offer("END");
    return true;
  }
  bool namedCallArgumentGrammar() {
    const bool tsql = dialect == Dialect::SQLServer;
    const auto &context = routineQueryContext ? *routineQueryContext : names;
    bool tableInput = false;
    const auto tableValues = [&](const std::shared_ptr<const TableDefinition> &type) {
      tableInput = true;
      const auto &tables = context.sqlServerTables ? context.sqlServerTables : routine.sqlServerLocalTables;
      if (!tables) return;
      for (const auto &entry : *tables) {
        stop();
        if (!entry.declaredType && !entry.readOnly) continue;
        if (type && entry.declaredType && !sqlServerSameTableType(catalog, *type, *entry.declaredType)) continue;
        const auto &name = entry.name();
        add(name, name, "table-valued argument", CompletionKind::Variable, 154,
            std::string::npos, 0, {std::size_t(-1), std::size_t(-1)}, std::string_view(name).substr(1));
      }
    };
    const auto execValue = [&] {
      expect = tableInput ? Expect::FixedKeywords : Expect::ScalarVariable;
      punctuationCompletion = true;
      if (!parameterPrefix && !quotedPrefix) {
        if (!tableInput) add("NULL", "NULL", "null argument", CompletionKind::Keyword, 130);
        add("DEFAULT", "DEFAULT", "use the routine's default argument", CompletionKind::Keyword, 130);
      }
    };
    if (!nameSite.callArgument || (!tsql && parameterPrefix) || !qualifier.empty()) {
      if (!nameSite.sqlServerExecValue) return false;
      execValue();
      return true;
    }
    const auto &site = *nameSite.callArgument;
    if (site.routine.empty()) return false;
    const auto positional = site.index - site.precedingNames.size();
    const bool valueSlot = site.sqlServerValueParameter.has_value() || (!site.associationPresent && site.precedingNames.empty());
    const auto compareParameter = [&](std::string_view left, std::string_view right) {
      return context.sqlServerScalarCaseSensitive == true ? left == right : asciiUpper(left) == asciiUpper(right);
    };
    if (const auto &formals = site.sqlServerDynamicFormals) {
      const auto key = [&](std::string_view name) {
        return context.sqlServerScalarCaseSensitive == true ? std::string(name) : asciiUpper(name);
      };
      if (valueSlot) {
        for (std::size_t i = 0; i < formals->size(); ++i) {
          const auto &formal = (*formals)[i];
          const auto spelling = std::string_view(formal.name).substr(1);
          if (!(site.sqlServerValueParameter ? compareParameter(spelling, *site.sqlServerValueParameter)
                                           : i + 2 == site.index)) continue;
          if (formal.readOnly) {
            auto scope = context;
            if (site.routine.size() == 3 && scope.database != site.routine.front()) {
              scope.database = site.routine.front();
              scope.schema.clear();
            }
            const auto type = catalog ? catalog->findSqlServerType(scope, formal.typeParts) : std::nullopt;
            tableValues(type ? type->sqlServerTableType : nullptr);
          }
          break;
        }
        if (site.sqlServerValueParameter) {
          execValue();
          return true;
        }
      }
      std::unordered_set<std::string> supplied;
      for (const auto &name : site.precedingNames) supplied.insert(key(name));
      for (std::size_t i = positional - 2; i < formals->size(); ++i) {
        stop();
        const auto &formal = (*formals)[i];
        if (supplied.count(key(std::string_view(formal.name).substr(1)))) continue;
        auto detail = formal.typeName;
        if (formal.output) detail += " OUTPUT";
        if (formal.readOnly) detail += " READONLY";
        add(formal.name, formal.name + (site.associationPresent ? "" : " = "), detail,
            CompletionKind::RoutineParameter, 150, std::string::npos, 0, result.replacement,
            formal.name.substr(1));
      }
      punctuationCompletion = true;
      if (site.associationPresent || !site.precedingNames.empty()) expect = Expect::FixedKeywords;
      else execValue();
      return true;
    }
    const auto callable = [&](const RoutineDefinition &routine) {
      return routine.procedure == site.procedure ||
          (tsql && !routine.procedure && (routine.kind == RoutineKind::Scalar || routine.kind == RoutineKind::Unknown));
    };
    bool offered = false;
    bool knownRoutine = false;
    const auto offer = [&](const RoutineDefinition &routine) {
      if (!callable(routine)) return;
      knownRoutine = true;
      if (!routine.parameters) return;
      const auto &parameters = *routine.parameters;
      if (routine.oracleRecordType && !options.language.oracleAtLeast(18)) return;
      if (routine.oracleRecordType && !quotedPrefix && options.language.oracleAtLeast(21) &&
          positional + site.precedingNames.size() < parameters.size() && !site.precedingNames.count("OTHERS")) {
        add("OTHERS", site.associationPresent ? "OTHERS" : "OTHERS => ",
            "initialize remaining record fields", CompletionKind::Keyword, 140);
        offered = true;
      }
      if (tsql && valueSlot) {
        for (std::size_t i = 0; i < parameters.size(); ++i) {
          const auto &parameter = parameters[i];
          if (!(site.sqlServerValueParameter ? compareParameter(parameter.name, *site.sqlServerValueParameter)
                                            : i == site.index)) continue;
          if (parameter.sqlServerReadOnly) tableValues(parameter.sqlServerTableType);
          break;
        }
        if (site.sqlServerValueParameter || !site.procedure) return;
      }
      for (std::size_t i = positional; i < parameters.size(); ++i) {
        const auto &parameter = parameters[i];
        if (parameter.name.empty() || site.precedingNames.count(parameter.name) ||
            (parameter.variadic && dialect == Dialect::PostgreSQL)) continue;
        const auto insert = tsql ? "@" + parameter.name : spelling(parameter.name, quotedPrefix);
        const auto association = site.associationPresent ? "" : tsql ? " = " : " => ";
        add(tsql ? insert : parameter.name, insert + association,
            routine.oracleRecordType ? "record initializer field" :
                parameter.sqlServerReadOnly ? parameter.typeName + " READONLY" :
                parameter.hasDefault ? "optional routine parameter" : "routine parameter",
            routine.oracleRecordType ? CompletionKind::Column : CompletionKind::RoutineParameter, 145, std::string::npos, 0, result.replacement, parameter.name);
        offered = true;
      }
    };
    if (site.routine.size() <= 3) {
      const auto &name = site.routine;
      const auto &schema = name.size() >= 2 ? name[name.size() - 2] : context.schema;
      const auto &database = name.size() == 3 ? name.front() : context.database;
      bool localFound = false;
      if (dialect == Dialect::Oracle && context.environment != SemanticEnvironment::Sql)
        for (const auto &routine : context.routines)
          if (oracleLocalRoutineMatches(routine, name)) {
            localFound = true;
            offer(routine);
          }
      if (!localFound)
        for (const auto &routine : context.routines)
          if (!routine.proceduralScope && (routine.packageName.empty()
              ? routine.database == database && key(routine.schema) == key(schema) &&
                key(routine.name) == key(name.back())
              : oraclePackagedRoutineMatches(context, routine, name)))
            offer(routine);
      if (!localFound && catalog) {
        for (const auto &routine : catalog->findRoutines(context, name, site.procedure))
          offer(routine);
        if (tsql)
          for (const auto &routine : catalog->findRoutines(context, name, false))
            offer(routine);
      }
    }
    if (!knownRoutine && dialect == Dialect::PostgreSQL && !site.procedure &&
        (site.routine.size() == 2 || postgresCatalogOperatorsFirst(context))) {
      const auto builtin = builtinOperator({dialect, options.language.extension}, site.routine,
          std::vector<bool>(site.routine.size(), true), site.index);
      if (builtin && builtin->nativeFormals) {
        RoutineDefinition signature;
        signature.parameters = builtin->nativeFormals;
        offer(signature);
      }
    }
    if (!offered && dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension) &&
        !site.procedure && (site.routine.size() == 1 ||
            (site.routine.size() == 2 && site.routine.front() == "pg_catalog"))) {
      const auto &routine = site.routine.back();
      const bool normal = routine == "random_normal" && options.language.postgresAtLeast(16);
      if (normal || (routine == "random" && options.language.postgresAtLeast(17))) {
        const std::string_view parameters[] = {normal ? "mean" : "min", normal ? "stddev" : "max"};
        for (std::size_t i = positional; i < 2; ++i) {
          const std::string parameter(parameters[i]);
          if (site.precedingNames.count(parameter)) continue;
          add(parameter, spelling(parameter, quotedPrefix) + (site.associationPresent ? "" : " => "),
              normal ? "optional distribution parameter" : "inclusive range bound",
              CompletionKind::RoutineParameter, 145);
          offered = true;
        }
      }
    }
    punctuationCompletion |= offered;
    if (tsql && site.sqlServerValueParameter) {
      execValue();
      return true;
    }
    if (site.associationPresent || !site.precedingNames.empty()) {
      expect = Expect::FixedKeywords;
      return true;
    }
    if (tsql && (site.procedure || tableInput)) {
      execValue();
      return true;
    }
    return false;
  }

  bool executeModuleGrammar() {
    if (dialect != Dialect::SQLServer || parameterPrefix) return false;
    auto lead = before.size() - 2 * qualifier.size();
    if (!lead) return false;
    const auto variable = [&](std::size_t at) {
      return at < before.size() && !before[at].value.empty() && before[at].value.front() == '@';
    };
    if (lead >= 3 && isSymbol(before[lead - 1], "=") && variable(lead - 2))
      lead -= 2;
    if (!wordAt(before, lead - 1, "EXEC") && !wordAt(before, lead - 1, "EXECUTE")) return false;
    if (lead > 1) {
      const auto i = lead - 2;
      if (!isSymbol(before[i], ";") && !wordAt(before, i, "BEGIN") &&
          !wordAt(before, i, "AS") && !wordAt(before, i, "ELSE")) return false;
    }
    expect = Expect::ExecuteModule;
    return true;
  }
  bool anchoredDeclarationGrammar() {
    if (routineSite.mariaDbAnchorType) {
      expect = Expect::Type;
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        for (const auto *syntax : {"TYPE OF", "ROW TYPE OF"})
          add(syntax, syntax, "anchored declaration", CompletionKind::Keyword, 148);
        add("ROW", "ROW (field_name INT)", "declare record fields", CompletionKind::Snippet, 147, 5);
      }
      return true;
    }
    if (routineSite.mariaDbAnchorReference != TypeAnchor::None) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (parameterPrefix) return true;
      if (qualifier.size() <= 1) relations();
      if (routineSite.mariaDbAnchorReference == TypeAnchor::Type && catalog && !qualifier.empty()) {
        if (const auto table = catalog->findTable(names, qualifier))
          for (const auto &field : table->columns) {
            stop();
            add(field.name, spelling(field.name, quotedPrefix), "column type reference", CompletionKind::Column, 150);
          }
      }
      if (routineSite.anchorLocalAllowed && qualifier.empty()) variables();
      if (routineSite.anchorCursorAllowed && qualifier.empty()) cursorNames(false);
      return true;
    }
    if (routineSite.anchorSuffix) {
      expect = Expect::FixedKeywords;
      if (routineSite.anchorCanBeColumn) keywordChoices.push_back("TYPE");
      if (routineSite.anchorCanBeRow) keywordChoices.push_back("ROWTYPE");
      punctuationCompletion = true;
      return true;
    }
    if (!routineSite.declarationType) return false;
    expect = routineSite.oracleRefCursorReturn ? Expect::FixedKeywords : Expect::Type;
    if (!quotedPrefix && !parameterPrefix && qualifier.empty())
      for (const auto &word : routineSite.keywords)
        add(word, word, "declaration keyword", CompletionKind::Keyword, 150);
    relations();
    if ((dialect == Dialect::Oracle || routine.ast.edbSpl) && !parameterPrefix) oracleLocalTypeNames();
    if (catalog && routine.ast.edbSpl && !parameterPrefix && !qualifier.empty() && qualifier.size() <= 2)
      for (const auto &type : catalog->findEdbPackageTypes(names, qualifier)) {
        stop();
        const bool record = type.kind == PackageDeclarationKind::RecordType;
        if (!routineSite.oracleRefCursorReturn || record)
          add(type.name, spelling(type.name, quotedPrefix), record ? "SPL package record type" : "SPL package REF CURSOR type",
              CompletionKind::Type, 151);
      }
    if (catalog && !qualifier.empty() && !routineSite.oracleRefCursorReturn) {
      if (const auto table = catalog->findTable(names, qualifier))
        for (const auto &field : table->columns) {
          stop();
          add(field.name, spelling(field.name, quotedPrefix), "column type reference",
              CompletionKind::Column, 150);
        }
    }
    if (routineSite.anchorLocalAllowed) variables();
    if (routineSite.anchorCursorAllowed) cursorNames(routineSite.oracleRefCursorReturn);
    return true;
  }
  bool mysqlHandlerGrammar() {
    const auto kind = nameSite.kind;
    if (kind != NameCompletionKind::MySqlHandlerName && kind != NameCompletionKind::MySqlHandlerIndex)
      return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (parameterPrefix) return true;
    if (kind == NameCompletionKind::MySqlHandlerName) {
      if (!nameSite.mysqlHandlerAliasOnly) objects(CatalogObjectKind::Table);
      if (declarations && qualifier.empty())
        for (const auto &handler : declarations->mysqlHandlers(options.maxCatalogEntries)) {
          stop();
          add(handler.alias, spelling(handler.alias, quotedPrefix),
              "open HANDLER for " + handler.table.back(), CompletionKind::Alias, 147);
        }
      return true;
    }
    if (qualifier.empty()) {
      if (!quotedPrefix) keywordChoices = std::move(nameSite.keywords);
      if (declarations) {
        const auto active = declarations->mysqlHandler(nameSite.mysqlHandlerAlias);
        if (active && active->open) {
          std::set<std::string> offered;
          const auto offer = [&](const std::string &index) {
            if (offered.insert(key(index)).second)
              add(index, spelling(index, quotedPrefix || fold(index) == "PRIMARY" ||
                  fold(index) == "FIRST" || fold(index) == "NEXT"), "index on " + active->table.back(),
                  CompletionKind::Index, 144);
          };
          if (const auto table = catalog->findTable(names, active->table);
              table && table->primaryKeyKnown && !table->primaryKey.empty())
            offer("PRIMARY");
          for (const auto &index : catalog->listTableIndexes(names, active->table, options.maxCatalogEntries)) {
            stop();
            offer(index);
          }
        }
      }
    }
    return true;
  }
  bool postgresJsonPredicateGrammar() {
    using Site = PostgresJsonPredicateCompletion;
    const auto site = nameSite.postgresJsonPredicate;
    if (site == Site::None) return false;
    const bool acceptsKeyword = qualifier.empty() && !quotedPrefix && !parameterPrefix;
    if (site == Site::Operator) {
      if (acceptsKeyword)
        add("JSON", "JSON", "test JSON validity", CompletionKind::Keyword, 146);
      return false;
    }
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (!acceptsKeyword) return true;
    const auto next = nextCompletionToken();
    const auto tail = next == tokens.end() ? std::string{} : fold(next->value);
    if (site == Site::Kind)
      keywordChoices = {"VALUE", "SCALAR", "ARRAY", "OBJECT"};
    if (site == Site::Kind || site == Site::Uniqueness) {
      if (tail == "UNIQUE") {
        keywordChoices.emplace_back("WITH");
        keywordChoices.emplace_back("WITHOUT");
      } else {
        keywordChoices.emplace_back("WITH UNIQUE KEYS");
        keywordChoices.emplace_back("WITHOUT UNIQUE KEYS");
      }
    }
    if (site == Site::UniqueKeyword)
      keywordChoices = {tail == "KEYS" ? "UNIQUE" : "UNIQUE KEYS"};
    if (site == Site::KeysKeyword && tail != "KEYS") keywordChoices = {"KEYS"};
    return true;
  }
  bool postgresJsonGrammar() {
    using Site = PostgresJsonCompletion;
    const auto site = nameSite.postgresJson;
    if (site == Site::None) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (site == Site::ResultType || site == Site::TableColumnType) {
      expect = Expect::Type;
      if (site == Site::TableColumnType && qualifier.empty() && !quotedPrefix && !parameterPrefix)
        add("FOR ORDINALITY", "FOR ORDINALITY", "position in the JSON row path", CompletionKind::Keyword, 140);
    } else if (site == Site::TableColumn) {
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        keywordChoices = std::move(nameSite.keywords);
        if (prefix.empty())
          add("JSON_TABLE column", "column_name integer PATH '$.field'", "JSON_TABLE column declaration",
              CompletionKind::Snippet, 139, 0);
      }
    } else if (site == Site::TablePath) {
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        keywordChoices = std::move(nameSite.keywords);
        if (prefix.empty()) add("'$'", "'$'", "JSON path root", CompletionKind::Keyword, 140, 2);
      }
    } else if (site == Site::Path) {
      expect = Expect::Expression;
      if (prefix.empty() && qualifier.empty() && !quotedPrefix && !parameterPrefix)
        add("'$'", "'$'", "JSON path root", CompletionKind::Keyword, 140, 2);
    } else if (site == Site::Fallback) {
      if (!parameterPrefix) {
        expect = Expect::FixedKeywords;
        functions();
        if (qualifier.empty() && !quotedPrefix) keywordChoices = {"NULL", "TRUE", "FALSE"};
      }
    } else if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      keywordChoices = std::move(nameSite.keywords);
    }
    return true;
  }
  bool sqlServerMethodGrammar() {
    const auto owner = nameSite.sqlServerStaticMethod ? nameSite.sqlServerStaticMethod : sqlServerInstanceMethod;
    if (!nameSite.sqlServerXmlWriteMethod &&
        (!owner || (nameSite.sqlServerXmlRowMethod && *owner != SqlServerMethodOwner::Xml))) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    const auto next = source.find_first_not_of(" \t\r\n", result.replacement.end);
    const bool existingCall = next != std::string::npos && source[next] == '(';
    if (nameSite.sqlServerXmlWriteMethod) {
      if (owner == SqlServerMethodOwner::Xml) {
        const auto member = spelling("modify", quotedPrefix);
        const auto insertion = existingCall ? member : member + "('')";
        add("modify", insertion, "xml · update nodes with an XML DML string", CompletionKind::Function, 156,
            existingCall ? insertion.size() : member.size() + 2);
      }
      return true;
    }
    if (nameSite.sqlServerXmlRowMethod) {
      const auto member = spelling("nodes", quotedPrefix);
      const auto insertion = existingCall ? member : member + "('')";
      add("nodes", insertion, "xml · row source, requires table and column aliases", CompletionKind::Function, 156,
          existingCall ? insertion.size() : member.size() + 2);
      return true;
    }
    for (const auto &method : sqlServerTypeMethods) {
      if (method.owner != *owner || method.staticMethod != bool(nameSite.sqlServerStaticMethod)) continue;
      const std::string label(method.name);
      const auto member = spelling(label, quotedPrefix);
      const auto insertion = existingCall ? member : member + "()";
      add(label, insertion, std::string(sqlServerMethodOwnerName(*owner)) + " · " +
          std::string(sqlServerMethodResultName(method.result)), CompletionKind::Function, 156,
          existingCall || !method.arity ? insertion.size() : member.size() + 1);
    }
    return true;
  }
  bool sqlServerFullTextGrammar() {
    using Site = SqlServerFullTextCompletion;
    const auto site = nameSite.sqlServerFullText;
    if (site == Site::None) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (site == Site::RankLimit || site == Site::RankOrLanguage) {
      if (!qualifier.empty() || quotedPrefix) return true;
      if (site == Site::RankOrLanguage && !parameterPrefix)
        add("LANGUAGE", "LANGUAGE ", "full-text language name or LCID", CompletionKind::Keyword, 150);
      variables();
    } else if (site == Site::LanguageKeyword) {
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix)
        add("LANGUAGE", "LANGUAGE ", "full-text language name or LCID", CompletionKind::Keyword, 150);
    } else if (site == Site::Search || site == Site::LanguageValue) {
      if (!qualifier.empty() || quotedPrefix) return true;
      variables();
      if (!parameterPrefix && prefix.empty()) {
        const bool search = site == Site::Search;
        add("N''", "N''", search ? "Unicode full-text search" : "language name",
            CompletionKind::Keyword, 139, 2);
      }
    } else if (!parameterPrefix) {
      if (nameSite.sqlServerFullTextTable.empty()) {
        columns();
      } else if (catalog && qualifier.empty()) {
        const auto target = sqlServerFullTextCatalogName(nameSite.sqlServerFullTextTable, names);
        if (const auto table = target.empty() ? std::optional<TableDefinition>{} : catalog->findTable(names, target)) {
          std::size_t inspected = 0;
          for (const auto &column : table->columns) {
            stop();
            if (++inspected > options.maxCatalogEntries) {
              result.truncated = true;
              break;
            }
            if (possibleSqlServerFullTextColumn(column.type, column.sqlType.get()))
              add(column.name, spelling(column.name, quotedPrefix), table->name + " · full-text source",
                  CompletionKind::Column, 147);
          }
        }
      }
      if (site == Site::Target && !quotedPrefix) {
        add("*", "*", "all full-text indexed columns", CompletionKind::Keyword, 119);
        if (qualifier.empty()) {
          const auto end = skipHorizontal(result.replacement.end);
          const bool opened = end < source.size() && source[end] == '(';
          add("PROPERTY", opened ? "PROPERTY" : "PROPERTY(", "search a document property",
              CompletionKind::Keyword, 128);
        }
      }
    }
    return true;
  }
  bool tiDbAdvisorGrammar() {
    using Site = TiDbAdvisorCompletion;
    const auto site = nameSite.tiDbAdvisor;
    if (site == Site::None) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (site == Site::Keywords) {
      keywordChoices = std::move(nameSite.keywords);
      return true;
    }
    if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      if (site == Site::Option) {
        const auto end = skipHorizontal(result.replacement.end);
        const bool hasEquals = end < source.size() && source[end] == '=';
        for (const auto option : {TiDbAdvisorOptionKind::MaxIndexCount, TiDbAdvisorOptionKind::MaxIndexColumns,
                                  TiDbAdvisorOptionKind::MaxQueryCount, TiDbAdvisorOptionKind::Timeout}) {
          const std::string name(tiDbAdvisorOptionName(option));
          add(name, hasEquals ? name : name + " = ", "TiDB index advisor option", CompletionKind::Keyword, 150);
        }
      }
      if (site == Site::QueryText)
        add("SQL", "''", "query to analyze", CompletionKind::Snippet, 150, 1);
      if (site == Site::Timeout)
        add("30s", "'30s'", "duration", CompletionKind::Snippet, 150);
      if (site == Site::Integer)
        add("1", "1", "positive integer", CompletionKind::Snippet, 150);
    }
    return true;
  }
  bool tiDbExplainGrammar() {
    if (dialect != Dialect::TiDB) return false;
    const auto site = nameSite.tiDbExplain;
    if (site == TiDbExplainCompletion::Format) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      for (const auto mode : {TiDbExplainFormat::Row, TiDbExplainFormat::Brief, TiDbExplainFormat::Traditional,
                              TiDbExplainFormat::Verbose, TiDbExplainFormat::CostTrace, TiDbExplainFormat::Dot,
                              TiDbExplainFormat::Hint, TiDbExplainFormat::Binary, TiDbExplainFormat::TiDbJson}) {
        const std::string name(tiDbExplainFormatName(mode));
        add(fold(name), "'" + std::string(name) + "'", "TiDB plan output format", CompletionKind::Keyword, 150);
      }
      return true;
    }
    if (site != TiDbExplainCompletion::None) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      keywordChoices = std::move(nameSite.keywords);
      return true;
    }
    if (before.size() == 1 &&
        (wordAt(before, 0, "EXPLAIN") || wordAt(before, 0, "DESC") || wordAt(before, 0, "DESCRIBE"))) {
      for (const auto *word : {"ANALYZE", "FORMAT", "FOR CONNECTION", "SELECT", "WITH", "INSERT", "REPLACE", "UPDATE", "DELETE"})
        add(word, std::string(word) + " ", "TiDB query plan", CompletionKind::Keyword, 140);
    }
    return false;
  }
  bool tiDbSnapshotGrammar() {
    using Site = TiDbSnapshotCompletion;
    const auto site = nameSite.tiDbSnapshot;
    if (site == Site::None) return false;
    if (site == Site::Value) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (!qualifier.empty() || quotedPrefix) return true;
      if (parameterPrefix) {
        variables();
        return true;
      }
      add("NOW", "NOW()", "TiDB snapshot timestamp", CompletionKind::Function, 155, 4);
      add("CURRENT_TIMESTAMP", "CURRENT_TIMESTAMP", "TiDB snapshot timestamp", CompletionKind::Function, 154);
      add("TIDB_BOUNDED_STALENESS", "TIDB_BOUNDED_STALENESS(, )",
          "select an available timestamp inside a range", CompletionKind::Function, 153, 23);
      variables();
      return true;
    }
    if (qualifier.empty() && !parameterPrefix && !quotedPrefix)
      for (const auto &phrase : nameSite.tiDbSnapshotKeywords)
        add(phrase, phrase + " ", "TiDB historical snapshot", CompletionKind::Keyword, 151);
    if (site == Site::RequiredKeyword) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      return true;
    }
    return false;
  }
  bool oracleFlashbackGrammar() {
    using Site = OracleFlashbackCompletion;
    const auto site = nameSite.oracleFlashback;
    if (site == Site::None) return false;
    if (site == Site::OptionalClause) {
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix)
        for (const auto &word : nameSite.keywords)
          add(word, word, "Oracle flashback clause", CompletionKind::Keyword, 120);
      nameSite.keywords.clear();
      return false;
    }
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (site == Site::Clause) {
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix)
        keywordChoices = std::move(nameSite.keywords);
      return true;
    }
    variables();
    const bool scn = site == Site::Scn || site == Site::LowerScn || site == Site::UpperScn;
    if (scn && !quotedPrefix && !parameterPrefix &&
        ((qualifier.size() == 1 && fold(qualifier[0]) == "DBMS_FLASHBACK") ||
         (qualifier.size() == 2 && fold(qualifier[0]) == "SYS" && fold(qualifier[1]) == "DBMS_FLASHBACK"))) {
      add("GET_SYSTEM_CHANGE_NUMBER", "GET_SYSTEM_CHANGE_NUMBER", "current system change number",
          CompletionKind::Function, 150);
    }
    if (parameterPrefix) {
      std::set<std::string> names;
      for (const auto &token : tokens) {
        stop();
        if (token.kind != TokenKind::Parameter || token.value.empty() || token.value.front() != ':' ||
            token.range.begin == result.replacement.begin || !names.insert(fold(token.value)).second) continue;
        add(token.value, token.value, "Oracle snapshot bind parameter", CompletionKind::Variable, 135);
      }
      return true;
    }
    if (!qualifier.empty() || quotedPrefix) return true;
    if (site == Site::LowerScn || site == Site::LowerTime) keywordChoices.emplace_back("MINVALUE");
    if (site == Site::UpperScn || site == Site::UpperTime) keywordChoices.emplace_back("MAXVALUE");
    if (scn) {
      add("DBMS_FLASHBACK.GET_SYSTEM_CHANGE_NUMBER", "DBMS_FLASHBACK.GET_SYSTEM_CHANGE_NUMBER",
          "current system change number", CompletionKind::Function, 131);
    } else {
      keywordChoices.insert(keywordChoices.end(), {"SYSTIMESTAMP", "CURRENT_TIMESTAMP", "SYSDATE"});
      add("TIMESTAMP literal", "TIMESTAMP ''", "historical timestamp", CompletionKind::Snippet, 130, 11);
    }
    functions();
    return true;
  }
  bool oraclePaginationGrammar() {
    if (!nameSite.oraclePagination) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (!qualifier.empty() || quotedPrefix) return true;
    if (!parameterPrefix) keywordChoices = std::move(nameSite.keywords);
    if (!nameSite.oraclePaginationValue) return true;
    if (!parameterPrefix) variables();
    if (parameterPrefix) {
      std::set<std::string> binds;
      for (const auto &token : tokens) {
        stop();
        if (token.kind != TokenKind::Parameter || token.value.empty() || token.value.front() != ':' ||
            token.range.begin == result.replacement.begin || !binds.insert(fold(token.value)).second)
          continue;
        add(token.value, token.value, "Oracle bind parameter", CompletionKind::Variable, 135);
      }
    } else {
      const auto end = skipHorizontal(result.replacement.end);
      const bool opening = end < source.size() && source[end] == '(';
      for (const auto *name : {"ABS", "CEIL", "FLOOR", "ROUND", "TRUNC", "TO_NUMBER", "COALESCE", "NVL"}) {
        const auto text = opening ? std::string(name) : std::string(name) + "()";
        add(name, text, "numeric or convertible row-limit expression", CompletionKind::Function, 127,
            opening ? text.size() : text.size() - 1);
      }
    }
    return true;
  }
  bool mySqlJsonMembershipGrammar() {
    using Site = MySqlMemberCompletion;
    const auto site = nameSite.mySqlMember;
    if (site == Site::None) return false;
    if (site == Site::Lead) {
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix)
        add("MEMBER OF", "MEMBER OF ()", "test JSON membership", CompletionKind::Keyword, 135, 11);
      return false;
    }
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (site == Site::Tail) {
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        const auto end = skipHorizontal(result.replacement.end);
        const bool opening = end < source.size() && source[end] == '(';
        add("OF", opening ? "OF " : "OF ()", "test JSON membership", CompletionKind::Keyword, 145, opening ? 3 : 4);
      }
    } else if (!parameterPrefix) {
      columns();
      variables();
      if (qualifier.empty() && !quotedPrefix) {
        const auto end = skipHorizontal(result.replacement.end);
        const bool opening = end < source.size() && source[end] == '(';
        for (const auto *name : {"JSON_ARRAY", "JSON_OBJECT", "JSON_EXTRACT"}) {
          const auto text = opening ? std::string(name) : std::string(name) + "()";
          add(name, text, "JSON document", CompletionKind::Function, 142, opening ? text.size() : text.size() - 1);
        }
      }
    }
    return true;
  }
  bool mySqlFullTextGrammar() {
    using Site = MySqlFullTextCompletion;
    const auto site = nameSite.mySqlFullText;
    if (site == Site::None) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (site == Site::Column) {
      if (!parameterPrefix) columns();
    } else if (site == Site::Term) {
      variables();
      if (prefix.empty() && qualifier.empty() && !quotedPrefix && !parameterPrefix)
        add("''", "''", "full-text search term", CompletionKind::Keyword, 145, 1);
      if (!parameterPrefix) functions();
    } else if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      const auto end = skipHorizontal(result.replacement.end);
      if (site == Site::Against && (end == source.size() || source[end] != '('))
        add("AGAINST", "AGAINST ()", "full-text search term", CompletionKind::Keyword, 150, 9);
      else
        keywordChoices = std::move(nameSite.keywords);
    }
    return true;
  }
  bool mySqlJsonValueGrammar() {
    using Site = MySqlJsonValueCompletion;
    const auto site = nameSite.mySqlJsonValue;
    if (site == Site::None) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (parameterPrefix || quotedPrefix || !qualifier.empty()) return true;
    switch (site) {
    case Site::Path:
      add("'$'", "'$'", "JSON document root", CompletionKind::Keyword, 150);
      add("'$.'", "'$.'", "JSON object member path", CompletionKind::Keyword, 145, 3);
      break;
    case Site::Clauses:
      if (nameSite.jsonValueMayReturn) keywordChoices.push_back("RETURNING");
      if (nameSite.jsonValueMayEmpty) {
        keywordChoices.push_back("NULL ON EMPTY");
        keywordChoices.push_back("ERROR ON EMPTY");
      }
      if (nameSite.jsonValueMayError) {
        keywordChoices.push_back("NULL ON ERROR");
        keywordChoices.push_back("ERROR ON ERROR");
        add("DEFAULT", "DEFAULT ", "provide a literal fallback", CompletionKind::Keyword, 145);
      }
      break;
    case Site::Type:
      for (const auto type : mySqlJsonValueTypes)
        if (type != "YEAR" || options.language.mySqlAtLeast(8, 0, 22))
          add(std::string(type), std::string(type), "JSON_VALUE return type", CompletionKind::Type, 150);
      break;
    case Site::Charset: keywordChoices = {"utf8mb4", "utf8mb3", "ascii", "binary"}; break;
    case Site::DefaultValue:
      add("''", "''", "string fallback", CompletionKind::Keyword, 150, 1);
      keywordChoices = {"0", "TRUE", "FALSE"};
      break;
    case Site::Events:
      if (nameSite.jsonValueMayEmpty) keywordChoices.push_back("EMPTY");
      if (nameSite.jsonValueMayError) keywordChoices.push_back("ERROR");
      break;
    case Site::None: break;
    }
    return true;
  }
  bool mySqlFileOutputGrammar() {
    if (dialect != Dialect::MySQL || before.size() < 2 || !qualifier.empty() ||
        quotedPrefix || parameterPrefix) return false;
    const auto last = before.size() - 1;
    if (wordAt(before, last - 1, "INTO") && (wordAt(before, last, "DUMPFILE") || wordAt(before, last, "OUTFILE"))) {
      if (options.snippets) add("''", "''", "server output file path", CompletionKind::Snippet, 150, 1);
    } else if (last >= 2 && before[last].kind == TokenKind::String &&
               wordAt(before, last - 1, "OUTFILE") && wordAt(before, last - 2, "INTO")) {
      keywordChoices = {"CHARACTER SET", "FIELDS", "LINES"};
    } else {
      return false;
    }
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    return true;
  }
  bool mySqlLoadGrammar() {
    if (dialect != Dialect::MySQL || !wordAt(before, 0, "LOAD") || !qualifier.empty() ||
        quotedPrefix || parameterPrefix) return false;
    if (before.size() > 1 && !wordAt(before, 1, "DATA")) return false;
    const auto last = before.size() - 1;
    std::vector<std::string> choices;
    if (last == 0) choices = {"DATA"};
    else if (last == 1) choices = {"LOW_PRIORITY", "CONCURRENT", "LOCAL", "INFILE"};
    else if (wordAt(before, last, "LOW_PRIORITY") || wordAt(before, last, "CONCURRENT"))
      choices = {"LOCAL", "INFILE"};
    else if (wordAt(before, last, "LOCAL")) choices = {"INFILE"};
    else if (wordAt(before, last, "INFILE")) {
      if (options.snippets) add("''", "''", "input file path", CompletionKind::Snippet, 150, 1);
    } else if (before[last].kind == TokenKind::String && wordAt(before, last - 1, "INFILE"))
      choices = {"REPLACE", "IGNORE", "INTO TABLE"};
    else if (wordAt(before, last, "INTO")) choices = {"TABLE"};
    else if (wordAt(before, last, "FIELDS") || wordAt(before, last, "COLUMNS"))
      choices = {"TERMINATED BY", "OPTIONALLY ENCLOSED BY", "ENCLOSED BY", "ESCAPED BY"};
    else if (wordAt(before, last, "LINES")) choices = {"STARTING BY", "TERMINATED BY"};
    else return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    keywordChoices = std::move(choices);
    return true;
  }
  bool postgresNotificationGrammar() {
    if (dialect != Dialect::PostgreSQL || !usesCoreSqlGrammar(options.language.extension) ||
        before.empty() || !qualifier.empty() || parameterPrefix) return false;
    const bool unlisten = wordAt(before, 0, "UNLISTEN");
    const bool notify = wordAt(before, 0, "NOTIFY");
    if (!unlisten && !notify && !wordAt(before, 0, "LISTEN")) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (before.size() == 1) {
      if (declarations)
        for (const auto &name : declarations->postgresNotificationChannels(options.maxCatalogEntries))
          add(name, spelling(name, quotedPrefix), "notification channel referenced in this script",
              CompletionKind::Keyword, 155);
      if (unlisten && !quotedPrefix) keywordChoices = {"*"};
    } else if (notify && before.size() == 3 && ident(before[1]) && isSymbol(before[2], ",") &&
               !quotedPrefix && options.snippets) {
      add("''", "''", "notification payload", CompletionKind::Snippet, 150, 1);
    }
    return true;
  }
  bool sqlServerSetGrammar() {
    if (dialect != Dialect::SQLServer || !wordAt(before, 0, "SET") ||
        !qualifier.empty() || quotedPrefix) return false;
    if (parameterPrefix && before.size() == 1) {
      expect = Expect::ScalarVariable;
      punctuationCompletion = true;
      return true;
    }
    if (parameterPrefix) return false;
    const bool statistics = wordAt(before, 1, "STATISTICS");
    const std::size_t first = statistics ? 2 : 1;
    if (before.size() > first &&
        (before[first].kind != TokenKind::Word ||
         !sqlServerSetSpelling(before[first].value, statistics))) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (before.size() == first || isSymbol(before.back(), ",")) {
      for (const auto &option : sqlServerSetSpellings) {
        if (option.statistics != statistics) continue;
        add(std::string(option.name), std::string(option.name) + " ", "SQL Server session option",
            CompletionKind::Keyword, 145);
      }
      if (before.size() == 1) {
        keywordChoices = {"TRANSACTION ISOLATION LEVEL"};
        add("STATISTICS", "STATISTICS ", "SQL Server statistics output", CompletionKind::Keyword, 145);
      }
    } else if (sqlServerSetSpelling(before.back().value, statistics)) {
      keywordChoices = {"ON", "OFF"};
    }
    return true;
  }
  void postgresParameters(bool set, bool system = false) {
    for (const std::string parameter : {"search_path", "application_name", "client_encoding", "datestyle", "enable_seqscan",
         "idle_in_transaction_session_timeout", "jit", "lock_timeout", "standard_conforming_strings", "statement_timeout", "work_mem"})
      add(parameter, parameter + (set ? " TO " : ""), "PostgreSQL run-time parameter", CompletionKind::Keyword, 142);
    if (featureStatus(dialect, options.language, SqlFeature::PolarDbSkipPartitionConstraintValidation) == FeatureStatus::Available) {
      const std::string parameter(polarSkipPartitionValidationParameter);
      add(parameter, parameter + (set ? " TO " : ""), "PolarDB partition constraint validation", CompletionKind::Keyword, 142);
    }
    if (!system)
      add("TIME ZONE", set ? "TIME ZONE " : "TIME ZONE", "PostgreSQL session time zone", CompletionKind::Keyword, 142);
  }
  bool postgresRoleGrammar() {
    if (dialect != Dialect::PostgreSQL || !usesCoreSqlGrammar(options.language.extension) ||
        parameterPrefix || !qualifier.empty() || before.empty()) return false;
    const bool alter = wordAt(before, 0, "ALTER");
    if (!alter && !wordAt(before, 0, "CREATE") && !wordAt(before, 0, "DROP")) return false;
    if (before.size() == 1 && !quotedPrefix) {
      for (const std::string form : {"ROLE", "USER", "GROUP"})
        add(form, form + " ", "PostgreSQL role", CompletionKind::Keyword, 145);
      if (alter && options.language.postgresAtLeast(9))
        add("SYSTEM", "SYSTEM ", "persisted PostgreSQL configuration", CompletionKind::Keyword, 145);
      return false;
    }
    if (nameSite.postgresSystemParameter) {
      const bool set = wordAt(before, before.size() - 1, "SET");
      postgresParameters(set, true);
      if (!set && !quotedPrefix) keywordChoices = {"ALL"};
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      return true;
    }
    if (nameSite.postgresRoleName) objects(CatalogObjectKind::Role);
    else if (nameSite.postgresRoleDatabase) objects(CatalogObjectKind::Database);
    else if (nameSite.postgresRoleParameter && !quotedPrefix) {
      const bool set = wordAt(before, before.size() - 1, "SET");
      postgresParameters(set);
      if (!set) keywordChoices = {"ALL"};
    } else if (alter && nameSite.postgresSearchPathSchema &&
               (wordAt(before, 1, "ROLE") || wordAt(before, 1, "USER") || wordAt(before, 1, "DATABASE"))) {
      objects(CatalogObjectKind::Schema);
      if (!quotedPrefix) {
        keywordChoices = {"DEFAULT"};
        if (options.language.postgresAtLeast(19)) keywordChoices.emplace_back("NULL");
      }
    } else return false;
    if (!quotedPrefix && !nameSite.keywords.empty() && !nameSite.postgresRoleParameter)
      keywordChoices = std::move(nameSite.keywords);
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    return true;
  }
  void grammar() {
    if (compositeFieldSite) {
      expect = Expect::FixedKeywords;
      return;
    }
    if (nameSite.columnVisibility && !quotedPrefix && !parameterPrefix && qualifier.empty()) {
      if (dialect != Dialect::MariaDB)
        add("VISIBLE", "VISIBLE", "include the column in wildcard projections", CompletionKind::Keyword, 150);
      add("INVISIBLE", "INVISIBLE", "require an explicit reference to the column", CompletionKind::Keyword, 150);
    }
    if (nameSite.trimDirection || nameSite.trimFrom || nameSite.trimOperand) {
      if (qualifier.empty() && !parameterPrefix && !quotedPrefix) {
        if (nameSite.trimDirection)
          for (const auto *direction : {"BOTH", "LEADING", "TRAILING"})
            add(direction, std::string(direction) + " ", "TRIM direction", CompletionKind::Keyword, 146);
        if (nameSite.trimFrom)
          add("FROM", "FROM ", "TRIM source expression", CompletionKind::Keyword, 145);
      }
      expect = nameSite.trimFrom && !nameSite.trimDirection ? Expect::FixedKeywords : Expect::Expression;
      return;
    }
    if (nameSite.postgresPublicationFilter && !parameterPrefix) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() ||
          (qualifier.size() == 1 && key(qualifier.front()) == key(nameSite.columnAlias))) {
        columnListTarget = std::move(nameSite.columnTable);
        targetColumns();
      }
      if (!quotedPrefix && (qualifier.empty() ||
          (qualifier.size() == 1 && key(qualifier.front()) == "pg_catalog"))) {
        if (qualifier.empty()) keywordChoices = {"TRUE", "FALSE", "NULL", "NOT", "CASE", "CAST"};
        const auto following = skipHorizontal(result.replacement.end);
        const bool needsParentheses = following == source.size() || source[following] != '(';
        for (const auto &builtin : builtinOperators({dialect, options.language.extension})) {
          stop();
          if (builtin.kind != RoutineKind::Scalar || builtin.volatility != FunctionVolatility::Immutable) continue;
          const auto name = canonicalIdentifier(dialect, builtin.name, false);
          add(name, needsParentheses ? name + "()" : name, "immutable PostgreSQL built-in",
              CompletionKind::Function, 120, name.size() + std::size_t(needsParentheses));
        }
      }
      return;
    }
    if (nameSite.postgresSubscribedPublications && !parameterPrefix && qualifier.empty()) {
      if (catalog) {
        const auto subscriptions = catalog->listObjects(names, CatalogObjectKind::Subscription, options.maxCatalogEntries + 1);
        result.truncated |= subscriptions.size() > options.maxCatalogEntries;
        for (const auto &subscription : subscriptions) {
          stop();
          if (subscription.name != *nameSite.postgresSubscribedPublications || !subscription.postgresSubscriptionState ||
              !subscription.postgresSubscriptionState->publications) continue;
          const auto &publications = *subscription.postgresSubscriptionState->publications;
          result.truncated |= publications.size() > options.maxCatalogEntries;
          for (std::size_t i = 0; i < std::min(publications.size(), options.maxCatalogEntries); ++i) {
            stop();
            const auto &name = publications[i];
            add(name, spelling(name, quotedPrefix), "publication in this subscription", CompletionKind::Keyword, 148);
          }
          break;
        }
      }
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      return;
    }
    if (nameSite.postgresReplicationObject && !parameterPrefix) {
      objects(*nameSite.postgresReplicationObject);
      if (!quotedPrefix && qualifier.empty()) keywordChoices = std::move(nameSite.keywords);
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      return;
    }
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension) &&
        options.language.postgresAtLeast(10) && before.size() == 1 && qualifier.empty() && !quotedPrefix &&
        (wordAt(before, 0, "CREATE") || wordAt(before, 0, "ALTER") || wordAt(before, 0, "DROP"))) {
      add("PUBLICATION", "PUBLICATION ", "PostgreSQL replication publication", CompletionKind::Keyword, 145);
      add("SUBSCRIPTION", "SUBSCRIPTION ", "PostgreSQL replication subscription", CompletionKind::Keyword, 145);
    }
    if (nameSite.kind == NameCompletionKind::OceanBaseTableGroup) {
      objects(CatalogObjectKind::TableGroup);
      expect = Expect::FixedKeywords;
      return;
    }
    if (nameSite.postgresReindexTarget && !parameterPrefix) {
      using Target = PgReindexTarget;
      switch (*nameSite.postgresReindexTarget) {
      case Target::Index: objects(CatalogObjectKind::Index); break;
      case Target::Table:
        objects(CatalogObjectKind::Table);
        objects(CatalogObjectKind::MaterializedView);
        break;
      case Target::Schema: objects(CatalogObjectKind::Schema); break;
      case Target::Database:
      case Target::System:
        if (!names.database.empty() && qualifier.empty())
          add(names.database, spelling(names.database, quotedPrefix), "current PostgreSQL database", CompletionKind::Database, 145);
        break;
      }
      if (!quotedPrefix && qualifier.empty()) keywordChoices = std::move(nameSite.keywords);
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      return;
    }
    if (postgresRoleGrammar()) return;
    if (dialect == Dialect::MySQL && options.language.extension == SqlExtension::None && qualifier.empty() && !parameterPrefix) {
      if (nameSite.mySqlReplication && !nameSite.expression) {
        if (!quotedPrefix) keywordChoices = std::move(nameSite.keywords);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      if (nameSite.mySqlAccountManagement) {
        if (nameSite.kind == NameCompletionKind::MySqlAccount && catalog) {
          const auto accounts = catalog->listObjects(names, CatalogObjectKind::MySqlAccount, options.maxCatalogEntries + 1);
          result.truncated |= accounts.size() > options.maxCatalogEntries;
          for (std::size_t i = 0; i < std::min(accounts.size(), options.maxCatalogEntries); ++i) {
            stop();
            const auto &account = accounts[i];
            add(account.name + "@" + account.schema,
                spelling(account.name, true) + "@" + spelling(account.schema, true),
                "MySQL account", CompletionKind::Keyword, 148);
          }
        }
        if (!quotedPrefix) keywordChoices = std::move(nameSite.keywords);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      if (before.size() == 1 && !quotedPrefix && (wordAt(before, 0, "CREATE") || wordAt(before, 0, "ALTER") ||
          wordAt(before, 0, "DROP") || wordAt(before, 0, "RENAME"))) {
        add("USER", "USER ", "MySQL account", CompletionKind::Keyword, 145);
        if (options.language.mySqlAtLeast(8, 0, 11) && (wordAt(before, 0, "CREATE") || wordAt(before, 0, "DROP")))
          add("ROLE", "ROLE ", "MySQL role", CompletionKind::Keyword, 145);
      }
      if (before.size() == 1 && !quotedPrefix && wordAt(before, 0, "SET"))
        add("PASSWORD", "PASSWORD ", "MySQL account password change", CompletionKind::Keyword, 145);
      if (before.size() == 1 && !quotedPrefix) {
        const bool modern = options.language.mySqlAtLeast(8, 0, 22);
        const bool legacy = !options.language.mySqlVersion || !options.language.mySqlAtLeast(8, 4);
        if (wordAt(before, 0, "START") || wordAt(before, 0, "STOP") || wordAt(before, 0, "RESET")) {
          if (modern) add("REPLICA", "REPLICA ", "MySQL replication channel", CompletionKind::Keyword, 145);
          if (legacy) add("SLAVE", "SLAVE ", "legacy MySQL replication channel", CompletionKind::Keyword, 130);
        }
        if (wordAt(before, 0, "RESET") && options.language.mySqlAtLeast(8, 2))
          add("BINARY LOGS AND GTIDS", "BINARY LOGS AND GTIDS", "reset MySQL binary logs and GTID history", CompletionKind::Keyword, 145);
        if (wordAt(before, 0, "CHANGE") && options.language.mySqlAtLeast(8, 0, 23))
          add("REPLICATION SOURCE TO", "REPLICATION SOURCE TO ", "configure a MySQL replica channel", CompletionKind::Keyword, 145);
        if (wordAt(before, 0, "CHANGE") && legacy)
          add("MASTER TO", "MASTER TO ", "legacy MySQL replication source", CompletionKind::Keyword, 130);
        if (wordAt(before, 0, "PURGE"))
          add("BINARY LOGS", "BINARY LOGS ", "purge MySQL binary logs up to a cutoff", CompletionKind::Keyword, 145);
        if (wordAt(before, 0, "FLUSH"))
          add("PRIVILEGES", "PRIVILEGES", "reload the MySQL privilege tables", CompletionKind::Keyword, 145);
      }
    }
    if (dialect == Dialect::MySQL && options.language.extension == SqlExtension::None &&
        !quotedPrefix && qualifier.empty() && before.size() == 1 &&
        (wordAt(before, 0, "INSERT") || wordAt(before, 0, "REPLACE"))) {
      const auto ignored = options.language.mySqlAtLeast(5, 7);
      add("DELAYED", "DELAYED ", ignored ? "deprecated; ignored by current MySQL" : "legacy queued insert",
          CompletionKind::Keyword, 95);
    }
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension)) {
      if (nameSite.kind == NameCompletionKind::PostgresEventTriggerFunction) {
        functions(Invocation::EventTriggerFunction);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      if (nameSite.postgresEventTrigger || nameSite.kind == NameCompletionKind::PostgresEventTrigger) {
        if (nameSite.kind == NameCompletionKind::PostgresEventTrigger && qualifier.empty() && catalog) {
          const auto entries = catalog->listObjects(names, CatalogObjectKind::EventTrigger, options.maxCatalogEntries + 1);
          result.truncated |= entries.size() > options.maxCatalogEntries;
          for (std::size_t i = 0; i < std::min(entries.size(), options.maxCatalogEntries); ++i) {
            stop();
            const auto &entry = entries[i];
            add(entry.name, spelling(entry.name, quotedPrefix), entry.detail, CompletionKind::Trigger, 148);
          }
        }
        if (!quotedPrefix && qualifier.empty()) keywordChoices = std::move(nameSite.keywords);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      const bool wrapper = nameSite.kind == NameCompletionKind::PostgresForeignWrapper;
      const bool server = nameSite.kind == NameCompletionKind::PostgresForeignServer;
      if (wrapper || server || nameSite.postgresForeignData) {
        if ((wrapper || server) && qualifier.empty() && catalog) {
          const auto kind = wrapper ? CatalogObjectKind::ForeignDataWrapper : CatalogObjectKind::ForeignServer;
          const auto entries = catalog->listObjects(names, kind, options.maxCatalogEntries + 1);
          result.truncated |= entries.size() > options.maxCatalogEntries;
          for (std::size_t i = 0; i < std::min(entries.size(), options.maxCatalogEntries); ++i) {
            stop();
            const auto &entry = entries[i];
            add(entry.name, spelling(entry.name, quotedPrefix), entry.detail, CompletionKind::Keyword, 148);
          }
        } else if (nameSite.kind == NameCompletionKind::Schema) {
          objects(CatalogObjectKind::Schema);
        } else if (nameSite.kind == NameCompletionKind::FunctionObject) {
          functions();
        }
        if (!quotedPrefix && qualifier.empty()) keywordChoices = std::move(nameSite.keywords);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      if (!quotedPrefix && qualifier.empty()) {
        const auto offer = [&](const char *entry) {
          add(entry, std::string(entry) + " ", "PostgreSQL foreign data", CompletionKind::Keyword, 145);
        };
        const bool administration = wordAt(before, 0, "CREATE") ||
            wordAt(before, 0, "ALTER") || wordAt(before, 0, "DROP");
        if (administration && before.size() == 1) {
          for (const auto *entry : {"FOREIGN DATA WRAPPER", "SERVER", "USER MAPPING", "FOREIGN TABLE"}) offer(entry);
          add("EVENT TRIGGER", "EVENT TRIGGER ", "PostgreSQL event trigger", CompletionKind::Keyword, 146);
        } else if ((administration && before.size() == 2 && wordAt(before, 1, "EVENT")) ||
                   (before.size() == 3 && wordAt(before, 0, "COMMENT") && wordAt(before, 1, "ON") && wordAt(before, 2, "EVENT"))) {
          add("TRIGGER", "TRIGGER ", "PostgreSQL event trigger", CompletionKind::Keyword, 146);
        } else if (before.size() == 2 && wordAt(before, 0, "COMMENT") && wordAt(before, 1, "ON")) {
          add("EVENT TRIGGER", "EVENT TRIGGER ", "PostgreSQL event trigger", CompletionKind::Keyword, 146);
        } else if (administration && before.size() == 2 && wordAt(before, 1, "FOREIGN")) {
          offer("DATA WRAPPER");
          offer("TABLE");
        } else if (administration && before.size() == 3 && wordAt(before, 1, "FOREIGN") && wordAt(before, 2, "DATA")) {
          offer("WRAPPER");
        } else if (administration && before.size() == 2 && wordAt(before, 1, "USER")) {
          offer("MAPPING");
        } else if (wordAt(before, 0, "IMPORT")) {
          if (before.size() == 1) offer("FOREIGN SCHEMA");
          else if (before.size() == 2 && wordAt(before, 1, "FOREIGN")) offer("SCHEMA");
        }
      }
    }
    if (nameSite.postgresPeriodAvailable && !quotedPrefix)
      add("PERIOD", "PERIOD ", "PostgreSQL temporal foreign-key column", CompletionKind::Keyword, 150);
    if (dialect == Dialect::Oracle && options.language.extension == SqlExtension::None) {
      if (nameSite.oracleDatabaseLinkDdl || nameSite.kind == NameCompletionKind::OracleDatabaseLink) {
        if (catalog && nameSite.kind == NameCompletionKind::OracleDatabaseLink) {
          const auto links = catalog->listObjects(names, CatalogObjectKind::DatabaseLink, options.maxCatalogEntries + 1);
          result.truncated |= links.size() > options.maxCatalogEntries;
          for (std::size_t i = 0; i < std::min(links.size(), options.maxCatalogEntries); ++i) {
            stop();
            const auto &link = links[i];
            const bool publicLink = link.schema == "PUBLIC";
            if (nameSite.oraclePublicDatabaseLink && publicLink != *nameSite.oraclePublicDatabaseLink) continue;
            if (!nameSite.oracleDatabaseLinkDdl && !publicLink && link.schema != names.schema) continue;
            auto label = link.name;
            auto replacement = result.replacement;
            if (!qualifier.empty()) {
              std::string domain;
              for (const auto &part : qualifier) domain += asciiUpper(part) + ".";
              if (label.rfind(domain, 0) != 0 || 2 * qualifier.size() > before.size()) continue;
              label.erase(0, domain.size());
              replacement.begin = before[before.size() - 2 * qualifier.size()].range.begin;
            }
            add(label, spelling(link.name, true), link.detail, CompletionKind::Keyword, 148,
                std::string::npos, 0, replacement);
          }
        }
        if (!quotedPrefix && qualifier.empty()) keywordChoices = std::move(nameSite.keywords);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      if (!quotedPrefix && qualifier.empty() &&
          (wordAt(before, 0, "CREATE") || wordAt(before, 0, "ALTER") || wordAt(before, 0, "DROP"))) {
        std::size_t linkType = 1;
        if (!wordAt(before, 0, "DROP") && wordAt(before, linkType, "SHARED")) ++linkType;
        if (wordAt(before, linkType, "PUBLIC")) ++linkType;
        if (before.size() == linkType) {
          const auto offer = [&](const char *entry) {
            add(entry, std::string(entry) + " ", "Oracle database link", CompletionKind::Keyword, 146);
          };
          offer("DATABASE LINK");
          if (before.size() == 1 || wordAt(before, before.size() - 1, "SHARED")) offer("PUBLIC DATABASE LINK");
          if (before.size() == 1 && !wordAt(before, 0, "DROP")) offer("SHARED DATABASE LINK");
        } else if (before.size() == linkType + 1 && wordAt(before, linkType, "DATABASE")) {
          add("LINK", "LINK ", "Oracle database link", CompletionKind::Keyword, 146);
        }
      }
      if (nameSite.kind == NameCompletionKind::OracleIndexName) {
        objects(CatalogObjectKind::Index);
        if (!quotedPrefix && qualifier.empty()) keywordChoices = std::move(nameSite.keywords);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      if (!quotedPrefix && qualifier.empty() && wordAt(before, 0, "CREATE")) {
        if (before.size() == 1)
          add("BITMAP INDEX", "BITMAP INDEX ", "Oracle bitmap index", CompletionKind::Keyword, 145);
        else if (before.size() == 2 && wordAt(before, 1, "BITMAP"))
          add("INDEX", "INDEX ", "Oracle bitmap index", CompletionKind::Keyword, 145);
      }
      if (nameSite.kind == NameCompletionKind::OracleSynonym || nameSite.kind == NameCompletionKind::OracleSynonymTarget) {
        if (nameSite.kind == NameCompletionKind::OracleSynonym) {
          objects(CatalogObjectKind::Synonym);
        } else {
          for (const auto kind : {CatalogObjectKind::Table, CatalogObjectKind::View, CatalogObjectKind::MaterializedView,
                                  CatalogObjectKind::Sequence, CatalogObjectKind::Function, CatalogObjectKind::Procedure,
                                  CatalogObjectKind::Package, CatalogObjectKind::Type, CatalogObjectKind::Synonym})
            objects(kind);
        }
        if (!quotedPrefix && qualifier.empty()) keywordChoices = std::move(nameSite.keywords);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      if (!quotedPrefix && qualifier.empty() &&
          (wordAt(before, 0, "CREATE") || wordAt(before, 0, "DROP") || wordAt(before, 0, "ALTER")) &&
          (before.size() == 1 || (before.size() == 2 && wordAt(before, 1, "PUBLIC")) ||
           (before.size() == 3 && wordAt(before, 1, "OR") && wordAt(before, 2, "REPLACE")))) {
        add("SYNONYM", "SYNONYM ", "Oracle synonym", CompletionKind::Keyword, 145);
        if (!wordAt(before, before.size() - 1, "PUBLIC"))
          add("PUBLIC SYNONYM", "PUBLIC SYNONYM ", "Oracle public synonym", CompletionKind::Keyword, 145);
      }
      if (!quotedPrefix && qualifier.empty() && before.size() == 1 &&
          (wordAt(before, 0, "CREATE") || wordAt(before, 0, "DROP") || wordAt(before, 0, "ALTER")))
        add("TABLESPACE", "TABLESPACE ", "Oracle tablespace", CompletionKind::Keyword, 145);
    }
    if (mysql(dialect) && qualifier.empty() && !quotedPrefix && wordAt(before, 0, "SET")) {
      if (prefix.rfind("@", 0) == 0 && before.size() == 1) {
        expect = Expect::ScalarVariable;
        punctuationCompletion = true;
        return;
      }
      const bool afterScope = before.size() == 2 &&
          (wordAt(before, 1, "SESSION") || wordAt(before, 1, "GLOBAL") || wordAt(before, 1, "LOCAL") ||
           wordAt(before, 1, "PERSIST") || wordAt(before, 1, "PERSIST_ONLY"));
      if (!parameterPrefix && (before.size() == 1 || afterScope)) {
        for (const std::string name : {"sql_mode", "autocommit", "time_zone", "transaction_isolation", "optimizer_switch"})
          add(name, name + " = ", "MySQL system variable", CompletionKind::Variable, 145);
        if (!afterScope) {
          for (const std::string scope : {"SESSION", "GLOBAL", "LOCAL"})
            add(scope, scope + " ", "MySQL setting scope", CompletionKind::Keyword, 145);
          if (dialect == Dialect::MySQL && options.language.mySqlAtLeast(8, 0, 11))
            for (const std::string scope : {"PERSIST", "PERSIST_ONLY"})
              add(scope, scope + " ", "MySQL persistent setting scope", CompletionKind::Keyword, 145);
        }
      }
    }
    if (nameSite.mySqlExplainDatabase) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      objects(CatalogObjectKind::Database);
      return;
    }
    if (nameSite.h2TypedTableName) {
      expect = Expect::FixedKeywords;
      if (prefix.empty() && qualifier.empty() && !quotedPrefix && !parameterPrefix)
        add("Typed column", "column_name INTEGER = ARRAY[]", "H2 table column declaration",
            CompletionKind::Snippet, 142, 0);
      return;
    }
    if (nameSite.h2TypedTableValue) {
      rowSourceArgument = true;
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        add("ARRAY", "ARRAY[]", "values for this H2 table column", CompletionKind::Keyword, 150, 6);
        add("ROW", "ROW()", "values for this H2 table column", CompletionKind::Keyword, 145, 4);
        keywordChoices = {"NULL"};
      }
      functions();
      variables();
      return;
    }
    if (dialect == Dialect::H2 && before.size() == 1 && wordAt(before, 0, "CALL") &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      const auto after = skipHorizontal(result.replacement.end);
      const bool opened = after < source.size() && source[after] == '(';
      for (const std::string name : {"TABLE", "TABLE_DISTINCT"})
        add(name, name + (opened ? "" : "()"), "H2 typed table",
            CompletionKind::Function, 135, name.size() + (opened ? 0 : 1));
    }
    if (nameSite.mySqlJsonArrowPath) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (prefix.empty() && qualifier.empty() && !quotedPrefix && !parameterPrefix)
        add("'$'", "'$'", "JSON path root", CompletionKind::Keyword, 155, 2);
      return;
    }
    if (dialect == Dialect::Oracle && before.size() == 1 && wordAt(before, 0, "SET") &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      add("TRANSACTION", "TRANSACTION ", "configure the current transaction", CompletionKind::Keyword, 148);
      if (options.language.extension == SqlExtension::Dameng) {
        add("IDENTITY_INSERT", "IDENTITY_INSERT ", "configure explicit identity values", CompletionKind::Keyword, 149);
        expect = Expect::FixedKeywords;
        return;
      }
    }
    if (dialect == Dialect::Oracle && before.size() == 1 && wordAt(before, 0, "ALTER") &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      add("SESSION SET", "SESSION SET ", "configure the current session", CompletionKind::Keyword, 148);
      if (options.language.extension == SqlExtension::None)
        for (const std::string kind : {"FUNCTION", "PROCEDURE", "PACKAGE"})
          add(kind, kind + " ", "alter a PL/SQL object", CompletionKind::Keyword, 148);
    }
    if (dialect == Dialect::Db2 && wordAt(before, 0, "SET") && qualifier.empty() &&
        !quotedPrefix && !parameterPrefix && (before.size() == 1 ||
          (before.size() == 2 && wordAt(before, 1, "CURRENT")))) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      keywordChoices = before.size() == 1 ? std::vector<std::string>{"SCHEMA", "CURRENT SCHEMA", "ISOLATION",
          "CURRENT ISOLATION", "PATH", "CURRENT PATH", "CURRENT_PATH", "LOCK TIMEOUT", "CURRENT LOCK TIMEOUT"}
          : std::vector<std::string>{"SCHEMA", "SQLID", "ISOLATION", "PATH", "LOCK TIMEOUT"};
      return;
    }
    if (dialect == Dialect::Db2 && wordAt(before, 0, "SET") && qualifier.empty() &&
        !quotedPrefix && !parameterPrefix &&
        ((before.size() == 2 && wordAt(before, 1, "LOCK")) ||
         (before.size() == 3 && wordAt(before, 1, "CURRENT") && wordAt(before, 2, "LOCK")))) {
      expect = Expect::FixedKeywords;
      keywordChoices = {"TIMEOUT"};
      return;
    }
    if (nameSite.db2PathValue) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !parameterPrefix) {
        if (catalog) objects(CatalogObjectKind::Schema);
        if (!quotedPrefix) keywordChoices = std::move(nameSite.keywords);
      }
      return;
    }
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension) &&
        qualifier.empty() && !parameterPrefix && !before.empty() &&
        (wordAt(before, 0, "SET") || wordAt(before, 0, "RESET") || wordAt(before, 0, "SHOW"))) {
      if (nameSite.postgresSearchPathSchema) {
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        objects(CatalogObjectKind::Schema);
        if (!quotedPrefix && (isSymbol(before.back(), "=") || wordAt(before, before.size() - 1, "TO"))) {
          keywordChoices = {"DEFAULT"};
          if (options.language.postgresAtLeast(19)) keywordChoices.emplace_back("NULL");
        }
        return;
      }
      const bool set = wordAt(before, 0, "SET");
      const bool show = wordAt(before, 0, "SHOW");
      if (before.size() == 1 || (set && before.size() == 2 &&
          (wordAt(before, 1, "LOCAL") || wordAt(before, 1, "SESSION")))) {
        postgresParameters(set);
        if (set) {
          for (const std::string clause : {"SCHEMA", "ROLE", "NAMES", "SESSION AUTHORIZATION"})
            add(clause, clause + " ", "PostgreSQL session setting", CompletionKind::Keyword, 142);
          if (before.size() == 1)
            for (const std::string scope : {"LOCAL", "SESSION"})
              add(scope, scope + " ", "PostgreSQL parameter scope", CompletionKind::Keyword, 142);
        } else {
          add("ALL", "ALL", "all PostgreSQL run-time parameters", CompletionKind::Keyword, 142);
          if (show)
            for (const std::string parameter : {"server_encoding", "server_version"})
              add(parameter, parameter, "PostgreSQL server information", CompletionKind::Keyword, 142);
        }
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
    }
    if (nameSite.db2SchemaValue) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !parameterPrefix) {
        if (catalog) objects(CatalogObjectKind::Schema);
        if (!quotedPrefix) keywordChoices = {"USER", "SESSION_USER", "CURRENT_USER", "SYSTEM_USER"};
      }
      return;
    }
    if (nameSite.oracleSessionSchema || nameSite.oracleSessionKeywords) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !parameterPrefix) {
        if (nameSite.oracleSessionSchema) objects(CatalogObjectKind::Schema);
        else if (!quotedPrefix) keywordChoices = std::move(nameSite.keywords);
      }
      return;
    }
    if (nameSite.oracleDomainIndexType) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (!parameterPrefix && (qualifier.empty() || (qualifier.size() == 1 && asciiUpper(qualifier.front()) == "CTXSYS"))) {
        for (const std::string type : {"CONTEXT", "CTXCAT", "CTXRULE"}) {
          const auto candidate = qualifier.empty() ? "CTXSYS." + type : type;
          add(candidate, candidate, "Oracle Text index type", CompletionKind::Type, 145);
        }
      }
      return;
    }
    if (nameSite.privilegeCatalogObject) {
      expect = Expect::CatalogObject;
      objectKind = *nameSite.privilegeCatalogObject;
      return;
    }
    if (nameSite.oracleTransactionOptions || nameSite.oracleTransactionName ||
        nameSite.cockroachTransactionOptions) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        if (nameSite.oracleTransactionName && prefix.empty())
          add("''", "''", "transaction name", CompletionKind::Keyword, 145, 1);
        else keywordChoices = std::move(nameSite.keywords);
      }
      return;
    }
    if (nameSite.windowModifiers) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix)
        keywordChoices = std::move(nameSite.keywords);
      return;
    }
    if (nameSite.sqlServerJsonKeywords) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix)
        keywordChoices = std::move(nameSite.keywords);
      return;
    }
    if (nameSite.sqliteJsonRoot && prefix.empty())
      add("'$'", "'$'", "SQLite JSON root path", CompletionKind::Keyword, 110);
    if (nameSite.duckDbLambdaArgument && qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      const bool reduce = *nameSite.duckDbLambdaArgument == DuckDbLambdaFunction::Reduce;
      const std::string parameters = reduce ? "lambda acc, x: " : "lambda x: ";
      add("LAMBDA", parameters, "DuckDB list callback", CompletionKind::Snippet, 180, 7, reduce ? 3 : 1);
    }
    if (nameSite.sqlServerLocalIndexColumns) {
      expect = Expect::ColumnList;
      listColumns = std::move(*nameSite.sqlServerLocalIndexColumns);
      columnListDetail = "column declared in this table type or variable";
      return;
    }
    if (nameSite.oracleIteratorRecord && !qualifier.empty() && !parameterPrefix) {
      expect = Expect::FixedKeywords;
      const auto &columns = nameSite.oracleIteratorRecord->columns;
      const auto count = std::min(columns.size(), options.maxCatalogEntries);
      result.truncated |= count < columns.size();
      for (std::size_t i = 0; i < count; ++i) {
        stop();
        const auto &column = columns[i];
        add(column.name, spelling(column.name, quotedPrefix), "PL/SQL iterator record field", CompletionKind::Column, 185);
      }
      return;
    }
    if (nameSite.oracleIteratorCursors && !parameterPrefix) {
      std::size_t offered = 0;
      for (const auto &cursor : *nameSite.oracleIteratorCursors) {
        stop();
        if ((cursor.weak && !nameSite.oracleIteratorAllowsWeakCursor) ||
            (cursor.cursor && !nameSite.oracleIteratorAllowsNamedCursor) ||
            cursor.name.size() != qualifier.size() + 1 ||
            !std::equal(qualifier.begin(), qualifier.end(), cursor.name.begin())) continue;
        if (offered++ >= options.maxCatalogEntries) { result.truncated = true; break; }
        const auto &name = cursor.name.back();
        add(name, spelling(name, quotedPrefix), cursor.variable ? "PL/SQL REF CURSOR" : "PL/SQL cursor",
            CompletionKind::Cursor, 184);
      }
    }
    if (qualifier.empty() && !parameterPrefix)
      for (const auto &name : nameSite.oracleIteratorCursorParameters) {
        stop();
        auto insertion = spelling(name, quotedPrefix);
        if (!nameSite.oracleIteratorCursorAssociationPresent) insertion += " => ";
        add(name, insertion, "PL/SQL cursor parameter", CompletionKind::RoutineParameter, 186);
      }
    if (!nameSite.oracleIteratorLocals.empty() && qualifier.empty() && !parameterPrefix) {
      punctuationCompletion = true;
      for (const auto &name : nameSite.oracleIteratorLocals)
        add(name, spelling(name, quotedPrefix), "PL/SQL iterator variable", CompletionKind::Variable, 185);
    }
    if (!nameSite.duckDbLambdaLocals.empty()) {
      punctuationCompletion = true;
      if (nameSite.duckDbColumnLambdaBody) {
        expect = Expect::FixedKeywords;
        if (qualifier.empty() && !quotedPrefix && !parameterPrefix) functions();
      }
      if (qualifier.empty() && !parameterPrefix)
        for (const auto &name : nameSite.duckDbLambdaLocals)
          add(name, spelling(name, quotedPrefix), "DuckDB lambda parameter", CompletionKind::Variable, 185);
      return;
    }
    if (nameSite.mySqlSelectIntoTarget) {
      expect = Expect::VariableTarget;
      if (!before.empty() && wordAt(before, before.size() - 1, "INTO") && !quotedPrefix && !parameterPrefix)
        keywordChoices = {"OUTFILE", "DUMPFILE"};
      return;
    }
    if (mySqlLoadGrammar() || mySqlFileOutputGrammar() || postgresNotificationGrammar() || sqlServerSetGrammar() || tiDbAdvisorGrammar() || tiDbExplainGrammar() || tiDbSnapshotGrammar() || oracleFlashbackGrammar() || oraclePaginationGrammar() || mySqlJsonValueGrammar() ||
        mySqlJsonMembershipGrammar() || mySqlFullTextGrammar() || postgresJsonPredicateGrammar() ||
        postgresJsonGrammar() || sqlServerMethodGrammar() || sqlServerFullTextGrammar()) return;
    if (dialect == Dialect::SQLServer && before.size() == 1 &&
        (wordAt(before, 0, "CREATE") || wordAt(before, 0, "UPDATE") || wordAt(before, 0, "DROP")) &&
        qualifier.empty() && !parameterPrefix && !quotedPrefix)
      add("STATISTICS", "STATISTICS", "SQL Server optimizer statistics", CompletionKind::Keyword, 150);
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension) &&
        options.language.postgresAtLeast(10) && before.size() == 1 &&
        (wordAt(before, 0, "CREATE") || wordAt(before, 0, "ALTER") || wordAt(before, 0, "DROP")) &&
        qualifier.empty() && !parameterPrefix && !quotedPrefix)
      add("STATISTICS", "STATISTICS", "PostgreSQL extended statistics", CompletionKind::Keyword, 145);
    if (nameSite.collationName) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (parameterPrefix) return;
      const auto offer = [&](std::initializer_list<const char *> names) {
        for (const auto *name : names)
          add(name, dialect == Dialect::PostgreSQL ? quote(dialect, name) :
                    dialect == Dialect::SQLServer ? name : spelling(name, quotedPrefix),
              "collation", CompletionKind::Keyword, 145);
      };
      if (dialect == Dialect::PostgreSQL) {
        if (qualifier.empty() || (qualifier.size() == 1 && qualifier.front() == "pg_catalog"))
          offer({"C", "POSIX", "default"});
      } else if (qualifier.empty()) {
        if (dialect == Dialect::SQLite) offer({"BINARY", "NOCASE", "RTRIM"});
        else if (mysql(dialect)) offer({"utf8mb4_bin", "utf8mb4_general_ci", "utf8mb4_unicode_ci"});
        else if (dialect == Dialect::SQLServer && !quotedPrefix) offer({"database_default"});
      }
      return;
    }
    if (nameSite.collationSuffix && !parameterPrefix && !quotedPrefix && qualifier.empty())
      add("COLLATE", "COLLATE ", "select a comparison or sorting collation", CompletionKind::Keyword, 108);
    if (!nameSite.oracleBulkAttributeMembers.empty()) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (!quotedPrefix) keywordChoices = std::move(nameSite.oracleBulkAttributeMembers);
      return;
    }
    if (nameSite.oracleCursorForAttribute) {
      const auto &owner = *nameSite.oracleCursorForAttribute;
      bool visible = owner == "SQL";
      for (auto scope = visibleRoutineScope(); scope && !visible; scope = routine.ast.scopes[scope].parent) {
        bool shadowed = false;
        for (auto id : routine.ast.scopes[scope].symbols) {
          stop();
          const auto &symbol = routine.ast.symbols[id];
          if (symbol.name == owner && routineSymbolVisible(symbol, cursor)) {
            visible = oracleRefcursor(symbol);
            shadowed = true;
            break;
          }
        }
        if (shadowed) break;
        for (auto id : routine.ast.scopes[scope].cursors) {
          stop();
          const auto &cursor = routine.ast.cursors[id];
          if (cursor.name == owner && cursor.origin.end <= result.replacement.begin) {
            visible = true;
            break;
          }
        }
      }
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (visible)
        for (auto name : oracleCursorAttributes) keywordChoices.emplace_back(name);
      if (owner == "SQL" && options.language.extension == SqlExtension::None) {
        add("BULK_ROWCOUNT", "BULK_ROWCOUNT()", "rows affected by one FORALL iteration",
            CompletionKind::Keyword, 155, std::string_view("BULK_ROWCOUNT(").size());
        add("BULK_EXCEPTIONS", "BULK_EXCEPTIONS", "errors from the most recent FORALL",
            CompletionKind::Keyword, 155);
      }
      return;
    }
    if (caseGrammar() || anchoredDeclarationGrammar()) return;
    if (routineSite.oracleForallCollection) {
      expect = Expect::ScalarVariable;
      punctuationCompletion = true;
      return;
    }
    if (oracleCollectionIndexSite || routineSite.oracleForallBoundStart) {
      expect = Expect::Expression;
      expressionSlot = punctuationCompletion = true;
      if (routineSite.oracleForallBoundStart && qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        add("INDICES OF", "INDICES OF ", "iterate over populated indices", CompletionKind::Keyword, 150);
        add("VALUES OF", "VALUES OF ", "use a collection of indices", CompletionKind::Keyword, 150);
      }
      return;
    }
    if (routineSite.oracleIterationRefCursor)
      cursorNames(true, false, !*routineSite.oracleIterationRefCursor, !routineSite.oracleCollectionIterationCursor);
    else if (routineSite.oracleCursorForStart || routineSite.postgresCursorForStart)
      cursorNames();
    if (routineSite.oracleIterationControlStart && !quotedPrefix && !parameterPrefix && qualifier.empty()) {
      const bool reversed = !before.empty() && wordAt(before, before.size() - 1, "REVERSE");
      if (*routineSite.oracleIterationControlStart) {
        expect = Expect::FixedKeywords;
        keywordChoices = reversed ? std::vector<std::string>{"PAIRS OF"} :
                                    std::vector<std::string>{"PAIRS OF", "REVERSE PAIRS OF"};
        return;
      }
      expect = Expect::Expression;
      if (!reversed) {
        if (!routineSite.oracleCursorForStart && !routineSite.oracleIterationRefCursor) cursorNames(false);
        add("REPEAT", "REPEAT", "re-evaluate an iteration expression", CompletionKind::Keyword, 150);
        add("REVERSE", "REVERSE", "reverse an iteration range or collection", CompletionKind::Keyword, 150);
      }
      add("VALUES OF", "VALUES OF", "iterate over collection values", CompletionKind::Keyword, 150);
      add("INDICES OF", "INDICES OF", "iterate over collection indices", CompletionKind::Keyword, 150);
      return;
    }
    if (routineSite.cursorOpenQueryStart) {
      expect = Expect::QueryStart;
      if (dialect == Dialect::PostgreSQL)
        add("EXECUTE", "EXECUTE", "dynamic cursor query", CompletionKind::Keyword, 150);
      if (dialect == Dialect::Oracle) {
        if (!routineSite.oracleCursorOpenStatic) expect = Expect::Expression;
        add("SELECT", "SELECT", "static cursor query", CompletionKind::Keyword, 150);
        add("WITH", "WITH", "static cursor query", CompletionKind::Keyword, 150);
      }
      return;
    }
    for (const auto &name : routineSite.cursorArguments)
      add(name, spelling(name, quotedPrefix) + (routineSite.cursorAssociationPresent ? "" : " => "),
          "cursor parameter", CompletionKind::RoutineParameter, 152);
    if (routineSite.queryForStart && !quotedPrefix && !parameterPrefix && qualifier.empty()) {
      expect = Expect::Expression;
      for (auto word : {"SELECT", "WITH"})
        add(word, word, "query loop source", CompletionKind::Keyword, 150);
      if (routineSite.oracleDynamicIteratorStart)
        add("EXECUTE IMMEDIATE", "EXECUTE IMMEDIATE ", "dynamic query loop source", CompletionKind::Keyword, 150);
      if (dialect == Dialect::PostgreSQL)
        for (auto word : {"TABLE", "VALUES", "EXECUTE"})
          add(word, word, "query loop source", CompletionKind::Keyword, 150);
      return;
    }
    if (routineSite.returnQueryStart) {
      keywordChoices = {"SELECT", "WITH", "VALUES", "TABLE", "EXECUTE"};
      expect = Expect::FixedKeywords;
      return;
    }
    if (nameSite.routineIdentity) {
      expect = Expect::Type;
      punctuationCompletion = true;
      if (catalog && qualifier.empty()) {
        const auto &site = *nameSite.routineIdentity;
        const auto offer = [&](bool procedure) {
          for (const auto &routine : catalog->findRoutines(names, site.name, procedure)) {
            stop();
            if (!routine.parameters || site.index >= routine.parameters->size()) continue;
            const auto &parameter = (*routine.parameters)[site.index];
            if (site.outputOnly != parameter.outputOnly || parameter.typeName.empty() ||
                !nameMatch(parameter.typeName, fold(prefix), false).has_value())
              continue;
            if (catalogTypeFromText(dialect, parameter.typeName))
              add(parameter.typeName, parameter.typeName, "routine overload · " + routine.name,
                  CompletionKind::Type, 150);
          }
        };
        if (site.object != ObjectKind::Procedure) offer(false);
        if (site.object != ObjectKind::Function) offer(true);
      }
      return;
    }
    if (loadableFunctionGrammar() || executeModuleGrammar()) return;
    if (nameSite.sqlServerOutputIntoColumn) {
      expect = Expect::WriteColumn;
      columnListTarget = nameSite.columnTable;
      if (cursorQuery && cursorQuery->outputInto)
        for (const auto &column : cursorQuery->outputInto->columns) {
          stop();
          assignedColumns.insert(key(column));
        }
      return;
    }
    if (nameSite.sqlServerTableVariable) {
      expect = Expect::Relation;
      return;
    }
    if (nameSite.sqlServerCursorDestination || nameSite.sqlServerWriteVariable) {
      expect = Expect::VariableTarget;
      return;
    }
    if (nameSite.sqlServerCursorUpdateColumns) {
      expect = Expect::CursorUpdateColumn;
      return;
    }
    if (nameSite.cursorName) {
      expect = Expect::FixedKeywords;
      keywordChoices = std::move(nameSite.keywords);
      if (dialect == Dialect::Oracle || dialect == Dialect::Firebird)
        cursorNames(false, dialect == Dialect::Firebird);
      if ((dialect == Dialect::SQLServer && !nameSite.sqlServerGlobalCursor) ||
          dialect == Dialect::PostgreSQL)
        variables(true);
      if (dialect == Dialect::SQLServer && qualifier.empty() && !parameterPrefix)
        for (const auto &[name, global] : routineSite.sqlServerDeclaredCursors) {
          stop();
          if (!nameSite.sqlServerGlobalCursor || global)
            add(name, spelling(name, quotedPrefix), "cursor declared in this routine",
                CompletionKind::Cursor, 148);
        }
      if (dialect == Dialect::SQLServer && declarations && qualifier.empty())
        for (const auto &name : declarations->sqlServerCursorNames(nameSite.sqlServerGlobalCursor,
              options.maxCatalogEntries)) {
          stop();
          const bool variable = !name.empty() && name.front() == '@';
          if (parameterPrefix && !variable) continue;
          add(name, variable ? name : spelling(name, quotedPrefix), "cursor declared in this script",
              CompletionKind::Cursor, 148);
        }
      if (declarations && dialect == Dialect::PostgreSQL && qualifier.empty() && !parameterPrefix) {
        const auto keyword = [&](const std::string &name) {
          static const std::set<std::string> reserved = {
              "all", "from", "in", "next", "prior", "first", "last", "absolute", "relative",
              "forward", "backward"};
          return reserved.count(name);
        };
        for (const auto &name : declarations->cursorNames(options.maxCatalogEntries)) {
          stop();
          add(name, spelling(name, quotedPrefix || keyword(name)), "cursor declared in this script", CompletionKind::Cursor, 145);
        }
      }
      return;
    }
    if (nameSite.preparedName) {
      expect = Expect::FixedKeywords;
      keywordChoices = std::move(nameSite.keywords);
      if (declarations && qualifier.empty() && !parameterPrefix)
        for (const auto &name : declarations->preparedNames(options.maxCatalogEntries)) {
          stop();
          add(name, spelling(name, quotedPrefix), "prepared in this SQL script", CompletionKind::PreparedStatement, 145);
        }
      return;
    }
    if (nameSite.typeName) {
      expect = Expect::Type;
      punctuationCompletion = true;
      return;
    }
    if (mysqlHandlerGrammar()) return;
    if (nameSite.kind == NameCompletionKind::SqlServerDropStatisticsName) {
      if (catalog && !qualifier.empty() && catalog->findTable(names, qualifier)) {
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        sqlServerStatisticsNames(qualifier);
      } else {
        expect = Expect::Relation;
      }
      return;
    }
    if (nameSite.kind == NameCompletionKind::SqlServerAlterIndexName ||
        nameSite.kind == NameCompletionKind::SqlServerStatisticsName) {
      const bool statistics = nameSite.kind == NameCompletionKind::SqlServerStatisticsName;
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !parameterPrefix) {
        if (!quotedPrefix) {
          if (statistics) keywordChoices = std::move(nameSite.keywords);
          else keywordChoices.emplace_back("ALL");
        }
        if (catalog) {
          const auto description = [&](const std::string &owner) {
            return owner + (catalog->current() ? "" : " · cached");
          };
          if (!nameSite.columnTable.empty()) {
            if (statistics) sqlServerStatisticsNames(nameSite.columnTable);
            auto indexes = catalog->listTableIndexes(names, nameSite.columnTable, options.maxCatalogEntries + 1);
            result.truncated |= indexes.size() > options.maxCatalogEntries;
            if (indexes.size() > options.maxCatalogEntries) indexes.resize(options.maxCatalogEntries);
            for (const auto &index : indexes) {
              stop();
              add(index, spelling(index, quotedPrefix), description(nameSite.columnTable.back()),
                  CompletionKind::Index, 148);
            }
          } else if (!statistics) {
            auto indexes = catalog->listObjects(names, CatalogObjectKind::Index, options.maxCatalogEntries + 1);
            result.truncated |= indexes.size() > options.maxCatalogEntries;
            if (indexes.size() > options.maxCatalogEntries) indexes.resize(options.maxCatalogEntries);
            for (const auto &index : indexes) {
              stop();
              if (index.database.empty() || key(index.database) == key(names.database))
                add(index.name, spelling(index.name, quotedPrefix), description(index.parent),
                    CompletionKind::Index, 140);
            }
          }
        }
      }
      return;
    }
    if (nameSite.partitionKeyColumns) {
      expect = Expect::ColumnList;
      listColumns = *nameSite.partitionKeyColumns;
      columnListDetail = "partition key column declared in this table";
      return;
    }
    if (!nameSite.postgresTypeAttributeTarget.empty()) {
      expect = Expect::ColumnList;
      columnListDetail = "composite type attribute";
      if (catalog && qualifier.empty())
        if (const auto type = catalog->findPostgresType(names, nameSite.postgresTypeAttributeTarget);
            type && type->postgresType && type->postgresType->composite)
          for (const auto &column : type->postgresType->composite->columns)
            listColumns.push_back(column.name);
      return;
    }
    if (nameSite.kind == NameCompletionKind::PostgresTableIndexName) {
      expect = Expect::FixedKeywords;
      if (qualifier.empty() && !parameterPrefix) addTableIndexCompletions(nameSite.columnTable, {});
      return;
    }
    if (nameSite.kind == NameCompletionKind::PostgresTableTriggerName) {
      expect = Expect::FixedKeywords;
      if (!qualifier.empty() || parameterPrefix || nameSite.columnTable.empty()) return;
      if (!quotedPrefix) keywordChoices = nameSite.keywords;
      if (!catalog) return;
      const auto &table = nameSite.columnTable;
      const auto owner = catalog->findTable(names, table);
      const auto tableSchema = owner ? owner->schema : (table.size() >= 2 ? table[table.size() - 2] : names.schema);
      const auto entries = catalog->listObjects(names, CatalogObjectKind::Trigger, options.maxCatalogEntries + 1);
      result.truncated |= entries.size() > options.maxCatalogEntries;
      for (std::size_t i = 0; i < std::min(entries.size(), options.maxCatalogEntries); ++i) {
        stop();
        const auto &entry = entries[i];
        if (key(entry.parent) == key(table.back()) && (tableSchema.empty() || key(entry.schema) == key(tableSchema)))
          add(entry.name, spelling(entry.name, quotedPrefix), "trigger on " + table.back(), CompletionKind::Trigger, 148);
      }
      return;
    }
    if (nameSite.kind == NameCompletionKind::MySqlAlterIndexName) {
      expect = Expect::FixedKeywords;
      if (!parameterPrefix && qualifier.empty()) {
        if (!quotedPrefix) keywordChoices = std::move(nameSite.keywords);
        if (catalog && !nameSite.columnTable.empty()) {
          const auto indexes = catalog->listTableIndexes(names, nameSite.columnTable, options.maxCatalogEntries + 1);
          result.truncated |= indexes.size() > options.maxCatalogEntries;
          for (std::size_t i = 0; i < std::min(indexes.size(), options.maxCatalogEntries); ++i) {
            stop();
            const auto &index = indexes[i];
            if (asciiUpper(index) != "PRIMARY")
              add(index, spelling(index, quotedPrefix), nameSite.columnTable.back(), CompletionKind::Index, 148);
          }
        }
      }
      return;
    }
    if (nameSite.tiDbTtlColumns) {
      if (!qualifier.empty() || parameterPrefix) {
        expect = Expect::FixedKeywords;
      } else if (wordAt(before, 0, "CREATE")) {
        expect = Expect::ColumnList;
        listColumns = *nameSite.tiDbTtlColumns;
        columnListDetail = "TiDB TTL date column";
      } else {
        expect = Expect::WriteColumn;
        columnListTarget = nameSite.columnTable;
      }
      return;
    }
    if (nameSite.kind == NameCompletionKind::MySqlIndexColumn) {
      expect = Expect::ColumnList;
      indexExpressionList = nameSite.mysqlIndexExpression;
      if (!qualifier.empty()) {
        if (!indexExpressionList || qualifier.size() > nameSite.columnTable.size() ||
            !std::equal(qualifier.rbegin(), qualifier.rend(), nameSite.columnTable.rbegin(),
                        [&](const auto &a, const auto &b) { return key(a) == key(b); }))
          return;
      }
      const auto fill = [&](const TableDefinition &table) {
        for (const auto &column : table.columns) {
          stop();
          if (listColumns.size() >= options.maxCatalogEntries) {
            result.truncated = true;
            break;
          }
          listColumns.push_back(column.name);
        }
      };
      if (cursorQuery && !cursorQuery->tables.empty() &&
          cursorQuery->tables.back().definition)
        fill(*cursorQuery->tables.back().definition);
      else if (!nameSite.mysqlInlineIndexColumns.empty())
        listColumns = std::move(nameSite.mysqlInlineIndexColumns);
      else if (catalog)
        if (const auto table = catalog->findTable(names, nameSite.columnTable)) fill(*table);
      if (!indexExpressionList)
        if (const auto list = openColumnList()) excludeEarlierListColumns(*list);
      return;
    }
    if (nameSite.sqlServerIndexPartitionExpression) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (!quotedPrefix && !parameterPrefix && qualifier.empty()) keywordChoices = nameSite.keywords;
      variables();
      functions();
      return;
    }
    if (nameSite.clickHouseInterpolationTarget) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      clickHouseInterpolationColumns();
      return;
    }
    if (nameSite.tiDbHistoricalName || nameSite.tiDbRecoveryDestination) {
      expect = Expect::FixedKeywords;
      if (nameSite.tiDbHistoricalName) {
        punctuationCompletion = true;
        tiDbHistoricalNames(*nameSite.tiDbHistoricalName);
        if (!quotedPrefix && !parameterPrefix && qualifier.empty())
          keywordChoices = std::move(nameSite.keywords);
      }
      return;
    }
    if (dialect == Dialect::MySQL && nameSite.kind == NameCompletionKind::LockRelation &&
        cursorQuery && !cursorQuery->rowLocks.empty()) {
      expect = Expect::FixedKeywords;
      for (const auto &entry : cursorQuery->scope.tables) {
        stop();
        const auto &table = cursorQuery->tables.at(entry.table);
        if (!table.pseudo && (qualifier.empty() ||
            (qualifier.size() == 1 && table.alias.empty() && table.name.size() == 2 &&
             key(table.name.front()) == key(qualifier.front()))))
          add(entry.name, spelling(entry.name, quotedPrefix), "relation in this SELECT", CompletionKind::Alias, 145);
      }
      return;
    }
    if (privilegeGrammar()) {
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        keywordChoices.insert(keywordChoices.end(), nameSite.keywords.begin(), nameSite.keywords.end());
      return;
    }
    // The synthetic SELECT used to compile a PSQL scalar can suggest query
    // prefixes such as FIRST and SKIP. The editor is in the scalar itself.
    const bool firebirdScalar = routine.ast.firebirdModule && routineQueryContext &&
        routineQueryContext->environment != SemanticEnvironment::Sql && expressionSlot;
    if (!firebirdScalar && qualifier.empty() && !quotedPrefix && !parameterPrefix)
      for (const auto &word : nameSite.expressionKeywords)
        add(word, word + " ", "optional keyword before an expression", CompletionKind::Keyword, 120);
    if (oracleReturningProjection) {
      expect = Expect::Expression;
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        for (const auto &word : nameSite.keywords)
          add(word, word + " ", "Oracle RETURNING row version", CompletionKind::Keyword, 150);
      return;
    }
    if (nameSite.spannerChangeReadFunction && catalog && !parameterPrefix) {
      const bool postgres = options.language.extension == SqlExtension::SpannerPostgres;
      if (qualifier.empty() || (postgres && qualifier.size() == 1 && qualifier.front() == "spanner")) {
        auto scope = names;
        if (postgres) scope.schema = "public";
        for (const auto &stream : catalog->listObjects(scope, CatalogObjectKind::ChangeStream, options.maxCatalogEntries)) {
          stop();
          const auto name = (postgres ? "read_json_" : "READ_") + stream.name;
          const bool quoted = quotedPrefix || (postgres && canonicalIdentifier(dialect, name, false) != name);
          const std::string schema = postgres && qualifier.empty() ? "spanner." : "";
          const auto label = schema + name;
          const auto insertion = schema + spelling(name, quoted);
          add(label, insertion + "()", "Spanner change stream", CompletionKind::Function, 152,
              insertion.size() + 1, 0, {std::size_t(-1), std::size_t(-1)},
              fold(prefix).rfind("READ", 0) == 0 ? name : label);
        }
      }
    }
    if (nameSite.kind == NameCompletionKind::VerticaProjection) {
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        keywordChoices = std::move(nameSite.keywords);
      objectKind = CatalogObjectKind::Projection;
      expect = Expect::CatalogObject;
      return;
    }
    if (nameSite.kind == NameCompletionKind::SpannerStreamRelation ||
        nameSite.kind == NameCompletionKind::SpannerChangeStream) {
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        keywordChoices = std::move(nameSite.keywords);
      objectKind = nameSite.kind == NameCompletionKind::SpannerStreamRelation
          ? CatalogObjectKind::Table : CatalogObjectKind::ChangeStream;
      expect = Expect::CatalogObject;
      return;
    }
    if (nameSite.exasolPreferenceExpression) {
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        for (const auto &word : nameSite.keywords)
          add(word, word, "Exasol Skyline preference", CompletionKind::Keyword, 145);
      expect = Expect::Expression;
      punctuationCompletion = true;
      return;
    }
    if (!nameSite.keywords.empty() && !firebirdScalar) {
      if (nameSite.kind == NameCompletionKind::MaterializedView) {
        if (!quotedPrefix && !parameterPrefix && qualifier.empty())
          for (const auto &word : nameSite.keywords)
            add(word, word, "materialized view refresh option", CompletionKind::Keyword, 150);
        objectKind = CatalogObjectKind::MaterializedView;
        expect = Expect::CatalogObject;
        return;
      }
      if (nameSite.kind == NameCompletionKind::LockRelation) {
        if (!quotedPrefix && !parameterPrefix && qualifier.empty())
          for (const auto &word : nameSite.keywords)
            add(word, word, "table lock clause", CompletionKind::Keyword, 150);
        expect = Expect::Relation;
        return;
      }
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        keywordChoices = std::move(nameSite.keywords);
      punctuationCompletion = nameSite.keywordPunctuation;
      expect = Expect::FixedKeywords;
      return;
    }
    if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::CockroachReturningNothing) &&
        cursorQuery && (cursorQuery->kind == StatementKind::Insert || cursorQuery->kind == StatementKind::Update ||
                        cursorQuery->kind == StatementKind::Delete) &&
        !before.empty() && wordAt(before, before.size() - 1, "RETURNING") && qualifier.empty() &&
        !quotedPrefix && !parameterPrefix)
      add("NOTHING", "NOTHING", "return no result rows", CompletionKind::Keyword, 145);
    if (!nameSite.sqlServerExecKeywords.empty()) {
      keywordChoices = std::move(nameSite.sqlServerExecKeywords);
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      return;
    }
    if (nameSite.sqlServerExecResultType) {
      expect = Expect::Type;
      return;
    }
    if (routineSite.preparedNameTarget) {
      if (qualifier.empty() && !parameterPrefix)
        for (const auto &name:routineSite.preparedNames)
          add(name,spelling(name,quotedPrefix),"prepared in this procedure",CompletionKind::PreparedStatement,145);
      expect=Expect::FixedKeywords;
      return;
    }
    if (routineSite.labelTarget) {
      if (qualifier.empty() && !parameterPrefix) {
        for (const auto &[label,loop]:routineSite.labels)
          add(label,spelling(label,quotedPrefix),loop?"loop label":"block label",CompletionKind::Label,150);
        if (!quotedPrefix) keywordChoices = std::move(routineSite.keywords);
      }
      expect=Expect::FixedKeywords;
      return;
    }
    using AssignmentDefault = RoutineCompletionSite::AssignmentDefault;
    if (routineSite.mysqlAssignmentDefault && routineSite.mysqlAssignmentDefault != AssignmentDefault::Unavailable &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      const auto detail = routineSite.mysqlAssignmentDefault == AssignmentDefault::MariaDbTriggerField
          ? "native MariaDB trigger field initialization" : "re-evaluate the declared variable default";
      add("DEFAULT", "DEFAULT", detail, CompletionKind::Keyword, 135);
    }
    if (routineSite.variableTarget) {
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        keywordChoices=std::move(routineSite.keywords);
      expect=Expect::VariableTarget;
      return;
    }
    if (routine.ast.firebirdModule && !before.empty() && isSymbol(before.back(), ":")) {
      expect = Expect::ScalarVariable;
      punctuationCompletion = true;
      return;
    }
    if (((!quotedPrefix && !routineSite.keywords.empty()) || !routineSite.conditionNames.empty()) &&
        !parameterPrefix && qualifier.empty()) {
      if (!quotedPrefix) keywordChoices=std::move(routineSite.keywords);
      for (const auto &condition:routineSite.conditionNames)
        add(condition,spelling(condition,quotedPrefix),"declared SQLSTATE condition",CompletionKind::Variable,145);
      expect=Expect::FixedKeywords;
      return;
    }
    if (routineSite.scalarVariable) {
      expect=Expect::ScalarVariable;
      return;
    }
    if (!routineSite.mariaDbTriggerUpdateColumnTable.empty()) {
      expect = Expect::WriteColumn;
      columnListTarget = std::move(routineSite.mariaDbTriggerUpdateColumnTable);
      return;
    }
    if (routineSite.triggerRelation) {
      expect = Expect::Relation;
      nameSite.kind = NameCompletionKind::Relation;
      return;
    }
    if (routine.ast.damengTrigger && (parameterPrefix ||
        (!qualifier.empty() && !qualifier.front().empty() && qualifier.front().front() == ':'))) {
      expect = parameterPrefix && routineSite.statement && !routineSite.damengTriggerCondition
          ? Expect::VariableTarget : Expect::ScalarVariable;
      return;
    }
    if (routine.ast.damengTrigger && routineSite.damengTriggerCondition) {
      expect = Expect::Expression;
      return;
    }
    if (routineSite.cursorName) {
      expect = Expect::CursorName;
      if (dialect == Dialect::PostgreSQL) {
        variables(true);
      }
      if (dialect == Dialect::PostgreSQL || dialect == Dialect::Firebird)
        for (const auto &word : routineSite.cursorKeywords)
          add(word, word, "cursor direction", CompletionKind::Keyword, 142);
      return;
    }
    if (routineSite.oraclePackageName) {
      expect = Expect::CatalogObject;
      objectKind = CatalogObjectKind::Package;
      return;
    }
    if (routineSite.oracleProcedureName && !qualifier.empty()) {
      expect = Expect::Procedure;
      return;
    }
    if (routineSite.statement && !quotedPrefix && !parameterPrefix &&
        qualifier.empty()) {
      if (!afterRoutineEnd) {
        if (routineSite.sqlServerLoopJump) {
          add("BREAK", "BREAK;", "exit the innermost WHILE", CompletionKind::Keyword, 150);
          add("CONTINUE", "CONTINUE;", "restart the innermost WHILE", CompletionKind::Keyword, 150);
        }
        expect = Expect::Statement;
        return;
      }
      if (routineSite.closingKeyword) {
        expect = Expect::FixedKeywords;
        endRoutineBlockCompletion(*routineSite.closingKeyword, true);
        return;
      }
    }
    if (unpivotInputGrammar() || unpivotHeaderGrammar() || pivotGrammar()) return;
    if (sqlServerOutput) {
      if (cursorQuery->kind==StatementKind::Merge && qualifier.empty() && !parameterPrefix && !quotedPrefix)
        add("$action","$action","MERGE action · nvarchar(10)",CompletionKind::Column,155);
      return;
    }
    if (nameSite.derbyTrigger) {
      const auto &site = *nameSite.derbyTrigger;
      const auto contains = [&](const auto &aliases, std::string_view name) {
        return std::find(aliases.begin(), aliases.end(), name) != aliases.end();
      };
      if (qualifier.size() == 1 && (contains(site.rows, qualifier.front()) || contains(site.tables, qualifier.front()))) {
        if (std::none_of(visible.begin(), visible.end(), [&](const auto &relation) {
              return relation.alias == qualifier.front() && relation.table.definition && !relation.table.pseudo;
            })) {
          expect = Expect::WriteColumn;
          columnListTarget = site.target;
          return;
        }
      } else if (qualifier.empty()) {
        for (const auto &name : site.rows)
          add(name, spelling(name, quotedPrefix) + ".", "Derby transition row", CompletionKind::Alias, 145);
        if (nameSite.kind == NameCompletionKind::Table || nameSite.kind == NameCompletionKind::Relation)
          for (const auto &name : site.tables)
            add(name, spelling(name, quotedPrefix), "Derby transition table", CompletionKind::Table, 145);
      }
    }
    if (nameSite.postgresTriggerWhen) {
      const auto &site = *nameSite.postgresTriggerWhen;
      if (qualifier.empty()) {
        if (site.oldRow) add("old", "old.", "trigger row before the change", CompletionKind::Table, 141);
        if (site.newRow) add("new", "new.", "trigger row after the change", CompletionKind::Table, 141);
        punctuationCompletion = true;
      } else {
        const auto &row = qualifier.front();
        if (qualifier.size() == 1 && ((row == "old" && site.oldRow) || (row == "new" && site.newRow))) {
          expect = Expect::WriteColumn;
          columnListTarget = site.table;
        } else expect = Expect::FixedKeywords;
        return;
      }
    }
    if (oracleMacroOperandGrammar()) return;
    if (rowSourceArgument) {
      namedCallArgumentGrammar();
      return;
    }
    if (usingJoin) {
      expect = Expect::JoinColumn;
      return;
    }
    if (sqliteMaintenanceGrammar() || tableIndexHintGrammar() || postgresCteTraversalGrammar()) return;
    if (triggerRowGrammar() || constraintColumnGrammar() || indexColumnGrammar() ||
        conflictColumnGrammar() || conflictAssignmentGrammar() || openGaussDuplicateGrammar() || conflictActionGrammar() ||
        postgresReturningGrammar() || postgresIdentityOverrideGrammar() ||
        outputIntoGrammar() || writeColumnGrammar() || referenceColumnGrammar()) return;
    aliasClause = aliasClauseAtCursor();
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension) &&
        !quotedPrefix && qualifier.empty() && before.size() >= 2 &&
        wordAt(before, before.size() - 1, "DISTINCT") &&
        wordAt(before, before.size() - 2, "SELECT"))
      add("ON", "ON ()", "select one row per key", CompletionKind::Keyword, 170, 4);
    if (aliasClause == AliasClause::OrderBy && (cursorQuery->setOperation || cursorQuery->mySqlQueryGroup)) {
      expect = Expect::OutputColumn;
      return;
    }
    if (mysqlPartitionGrammar() || vendorTableGrammar() || distributionGrammar()) return;
    if(inspectionGrammar())return;
    if (namedCallArgumentGrammar() || groupConcatGrammar() || oracleListAggGrammar() || orderedSetGrammar()) return;
    if(windowReferenceGrammar() || windowGrammar())return;
    if(fetchGrammar())return;
    if(pgDiagnosticsGrammar())return;
    if(selectIntoGrammar())return;
    if(temporalGrammar())return;
    if (mysqlViewHeaderGrammar()) return;
    if (alterTableGrammar()) return;
    switch (nameSite.kind) {
    case NameCompletionKind::SpannerStreamRelation:
    case NameCompletionKind::SpannerChangeStream:
      return;
    case NameCompletionKind::TableColumn:
      expect = Expect::WriteColumn;
      if (nameSite.spannerStreamSelectedColumns)
        for (const auto &column : *nameSite.spannerStreamSelectedColumns) assignedColumns.insert(key(column));
      if (qualifier.empty() || (qualifier.size() == 1 && key(qualifier.front()) == key(nameSite.columnAlias)))
        columnListTarget = std::move(nameSite.columnTable);
      return;
    case NameCompletionKind::Procedure:
      expect = Expect::Procedure;
      return;
    case NameCompletionKind::TriggerFunction:
      expect = Expect::TriggerFunction;
      return;
    case NameCompletionKind::FunctionObject:
    case NameCompletionKind::ProcedureObject:
      objectKind = nameSite.kind == NameCompletionKind::FunctionObject
          ? CatalogObjectKind::Function : CatalogObjectKind::Procedure;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::RoutineObject:
      expect = Expect::RoutineObject;
      return;
    case NameCompletionKind::QualifiedRelationColumn:
      if (catalog && catalog->findTable(names, nameSite.columnTable)) {
        expect = Expect::WriteColumn;
        columnListTarget = std::move(nameSite.columnTable);
      } else {
        expect = Expect::Relation;
      }
      return;
    case NameCompletionKind::SqlServerAlterIndexName:
    case NameCompletionKind::SqlServerStatisticsName:
    case NameCompletionKind::SqlServerDropStatisticsName:
      return;
    case NameCompletionKind::SqlServerAlterIndexRelation:
    case NameCompletionKind::LockRelation:
    case NameCompletionKind::RowSource:
    case NameCompletionKind::RowFunction:
    case NameCompletionKind::TableQuery:
    case NameCompletionKind::Relation:
      expect = Expect::Relation;
      return;
    case NameCompletionKind::IndexRelation:
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      objects(CatalogObjectKind::Table);
      objects(CatalogObjectKind::MaterializedView);
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix && !before.empty() &&
          wordAt(before, before.size() - 1, "ON"))
        add("ONLY", "ONLY ", "index this relation without descendants", CompletionKind::Keyword, 140);
      return;
    case NameCompletionKind::Table:
      objectKind = CatalogObjectKind::Table;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::View:
      objectKind = CatalogObjectKind::View;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::Schema:
      objectKind = CatalogObjectKind::Schema;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::Database:
      objectKind = CatalogObjectKind::Database;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::Sequence:
      objectKind = CatalogObjectKind::Sequence;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::TypeObject:
      objectKind = CatalogObjectKind::Type;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::MaterializedView:
      objectKind = CatalogObjectKind::MaterializedView;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::Package:
      objectKind = CatalogObjectKind::Package;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::MySqlHandlerName:
    case NameCompletionKind::MySqlHandlerIndex:
    case NameCompletionKind::OracleSynonym:
    case NameCompletionKind::OracleSynonymTarget:
    case NameCompletionKind::OracleIndexName:
    case NameCompletionKind::OracleDatabaseLink:
    case NameCompletionKind::PostgresForeignWrapper:
    case NameCompletionKind::PostgresForeignServer:
    case NameCompletionKind::PostgresEventTrigger:
    case NameCompletionKind::PostgresEventTriggerFunction:
    case NameCompletionKind::OceanBaseTableGroup:
    case NameCompletionKind::MySqlAccount:
    case NameCompletionKind::None:
      break;
    }
    if (routineHeader && (expressionSlot || nameSite.expression)) return;
    if (nameSite.expression && !nameSite.duckDbMacroParameters.empty()) {
      expect = Expect::Expression;
      return;
    }
    if (duckDbColumnSelectorGrammar() || duckDbWildcardGrammar() || wildcardExclusionGrammar() || dorisWildcardContinuation() || starRocksQualifyGrammar() ||
        objectGrammar()) return;
    if(rowOrdinalityGrammar() || selectContinuationGrammar())return;
    const auto boundary = [](const Token &token) {
      if (token.kind == TokenKind::Symbol) return token.value == ";";
      if (token.kind != TokenKind::Word) return false;
      const auto word = fold(token.value);
      return word == "BEGIN" || word == "THEN" || word == "ELSE" ||
             word == "LOOP" || word == "DO" || word == "TRY" || word == "CATCH";
    };
    if (before.empty() ||
        (before.back().kind == TokenKind::Symbol && before.back().value == ";") ||
        (routineHeader && boundary(before.back()))) {
      expect=Expect::Statement;
      return;
    }
    auto last = fold(before.back().value);
    std::string previous =
        before.size() > 1 ? fold(before[before.size() - 2].value) : "";
    if (routineHeader && (mysql(dialect) || dialect == Dialect::SQLServer) &&
        last == "SET" && before.back().kind == TokenKind::Word && before.size() > 1 &&
        boundary(before[before.size() - 2])) {
      expect = Expect::VariableTarget;
      return;
    }
    const bool arrayQuery=dialect==Dialect::PostgreSQL && previous=="ARRAY" &&
        before.size()>1 && before[before.size()-2].kind==TokenKind::Word;
    if (last=="(" && (previous=="AS" || previous=="FROM" || previous=="JOIN" ||
                       (dialect == Dialect::SQLServer && previous == "APPLY") || arrayQuery)) {
      expect=Expect::QueryStart;
      return;
    }
    std::string clause;
    for (std::size_t i = 0; i < before.size(); ++i) {
      const auto &t = before[i];
      if (isSymbol(t, ";")) {
        clause.clear();
        continue;
      }
      if (t.kind != TokenKind::Word) continue;
      auto u = fold(t.value);
      if (u == "SELECT" || u == "FROM" || u == "WHERE" || u == "ON" ||
          u == "JOIN" || (dialect == Dialect::SQLServer && u == "APPLY") || u == "TABLE" ||
          u == "SET" || u == "VALUES" || u == "RETURNING" ||
          u == "CALL" || u == "EXEC" || u == "EXECUTE" ||
          ((dialect == Dialect::Exasol || dialect == Dialect::Oracle) &&
           ((u == "START" && wordAt(before, i + 1, "WITH")) ||
            (u == "CONNECT" && wordAt(before, i + 1, "BY")))))
        clause = u;
    }
    if (dialect != Dialect::SQLite && dialect != Dialect::TiDB && dialect != Dialect::SQLServer &&
        (last == "CALL" || (last == "." && clause == "CALL")))
      expect = Expect::Procedure;
    else if (last == "CREATE" || (last == "REPLACE" && previous == "OR"))
      expect = Expect::CreateObject;
    else if (last == "FROM" || last == "JOIN" || (dialect == Dialect::SQLServer && last == "APPLY") || last == "UPDATE" ||
             last == "INTO" || last == "REFERENCES" || last == "TABLE" ||
             last == "VIEW" || (last == "," && clause == "FROM"))
      expect = Expect::Relation;
    else if (last == "." && (clause == "FROM" || clause == "JOIN" || clause == "APPLY" || clause == "TABLE"))
      expect = Expect::Relation;
    else if (before.size() > 1 && ident(before.back()) &&
             (previous == "(" || previous == "," || previous == "DECLARE") &&
             std::any_of(before.begin(), before.end(), [](const auto &t) {
               return fold(t.value) == "CREATE" || fold(t.value) == "DECLARE";
             }))
      expect = Expect::Type;
  }
  void endRoutineBlockCompletion(RoutineEnd end, bool afterEnd) {
    const std::string word(routineEndKeyword(end));
    auto range = result.replacement;
    if (afterEnd) {
      range.begin = before.back().range.begin;
    } else {
      const auto at = skipHorizontal(range.end);
      const auto next = std::lower_bound(tokens.begin(), tokens.end(), at,
          [](const Token &token, std::size_t offset) { return token.range.begin < offset; });
      if (next != tokens.end() && next->range.begin == at &&
          next->kind == TokenKind::Word && fold(next->value) == word)
        range.end = next->range.end;
    }
    const auto separator = skipHorizontal(range.end);
    if (separator < source.size() && source[separator] == ';' &&
        !std::binary_search(clientSeparators.begin(), clientSeparators.end(), separator))
      range.end = separator + 1;
    const auto close = "END " + word + ";";
    add(close, close, "close the procedural " + word + " block",
        CompletionKind::Keyword, 200, std::string::npos, 0, range,
        afterEnd ? word + ";" : "");
  }
  void ifStatementCompletion() {
    const auto after = skipHorizontal(result.replacement.end);
    const bool lineEnd = after == source.size() || source[after] == '\n' || source[after] == '\r';
    if (!options.snippets || !lineEnd) {
      add("IF", after == result.replacement.end ? "IF " : "IF",
          "procedural IF statement", CompletionKind::Keyword, 170);
      return;
    }
    const auto begin = result.replacement.begin;
    const auto newline = begin ? source.rfind('\n', begin - 1) : std::string::npos;
    const auto line = newline == std::string::npos ? 0 : newline + 1;
    const auto indent = source.substr(line, skipHorizontal(line) - line);
    if (dialect == Dialect::Firebird)
      add("IF", "IF (condition) THEN\n" + indent + "BEGIN\n" + indent + "  \n" + indent + "END",
          "procedural IF statement", CompletionKind::Snippet, 170, 4, 9);
    else
      add("IF", "IF condition THEN\n" + indent + "  \n" + indent + "END IF;",
          "procedural IF statement", CompletionKind::Snippet, 170, 3, 9);
  }
  std::optional<TableDefinition> definition(const VisibleRelation &relation) {
    if (relation.table.definition)
      return *relation.table.definition;
    if (relation.table.sqlServerTableVariable || relation.table.oracleDatabaseLink) return {};
    if (names.cockroachTransactionTimestamp || (cursorQuery && cursorQuery->context.cockroachHistoricalRead))
      return {};
    if (catalog && !(sqlServerOutput && relation.table.pseudo)) {
      if (relation.table.informixLocation) {
        if (relation.table.informixLocation->server) return {};
        auto lookup = names;
        if (relation.table.informixLocation->database) lookup.database = *relation.table.informixLocation->database;
        return catalog->findTable(lookup, relation.table.name);
      }
      if (dialect == Dialect::Oracle && options.language.extension == SqlExtension::None)
        if (const auto *script = dynamic_cast<const ScriptContext *>(catalog))
          return script->resolveOracleRelation(names, relation.table.name).table;
      return catalog->findTable(names, relation.table.name);
    }
    return {};
  }
  void joinColumns() {
    struct Field {
      const ColumnDefinition *definition;
      std::size_t count;
    };
    using Fields = std::map<std::string, Field>;
    const bool insensitive = mysql(dialect) || (catalog && catalog->columnNameEquals("a", "A"));
    const auto columnKey = [&](const std::string &name) { return insensitive ? fold(name) : name; };
    std::size_t inspected = 0;
    const auto collect = [&](const auto &visit, RelationId id, std::size_t depth)
        -> std::optional<Fields> {
      stop();
      if (!id || id > usingQuery->relations.size() || depth >= options.language.limits.nesting)
        return {};
      const auto &relation = usingQuery->relations[id - 1];
      if (!relation.left) {
        const auto &table = usingQuery->tables.at(relation.table);
        // A partial definition cannot prove that a name occurs only once.
        if (!table.definition || !table.definition->complete) return {};
        Fields fields;
        for (const auto &column : table.definition->columns) {
          stop();
          if (++inspected > options.maxCatalogEntries) {
            result.truncated = true;
            return {};
          }
          auto field = fields.try_emplace(columnKey(column.name), Field{&column, 0}).first;
          ++field->second.count;
        }
        return fields;
      }
      auto left = visit(visit, relation.left, depth + 1);
      auto right = visit(visit, relation.right, depth + 1);
      if (!left || !right) return {};
      std::set<std::string> merged;
      for (const auto &name : relation.usingColumns) merged.insert(columnKey(name));
      for (const auto &[name, field] : *right) {
        stop();
        const auto [existing, fresh] = left->try_emplace(name, field);
        if (!fresh && ((!relation.natural && !merged.count(name)) ||
                       existing->second.count != 1 || field.count != 1))
          existing->second.count += field.count;
      }
      return left;
    };
    auto left = collect(collect, usingJoin->left, 0);
    auto right = collect(collect, usingJoin->right, 0);
    if (!left || !right) return;
    std::set<std::string> used;
    const auto identifierMarker = canonicalIdentifier(dialect, marker, false);
    for (const auto &name : usingJoin->usingColumns)
      if (name != identifierMarker) used.insert(columnKey(name));
    for (const auto &[name, field] : *left) {
      stop();
      auto match = right->find(name);
      if (field.count != 1 || match == right->end() || match->second.count != 1 || used.count(name))
        continue;
      const auto &label = field.definition->name;
      add(label, spelling(label, quotedPrefix), "column on both sides of the join",
          CompletionKind::Column, 130);
    }
  }
  void clickHouseInterpolationColumns() {
    if (!cursorQuery || !qualifier.empty() || parameterPrefix) return;
    const auto &query = *cursorQuery;
    std::set<std::string> used;
    const auto skipColumn = [&](const ModelExpression &expression) {
      if (expression.kind == ExprKind::Name && !expression.name.empty())
        used.insert(expression.name.back());
    };
    for (const auto &order : query.orderBy) {
      stop();
      if (!order.clickHouseFill) continue;
      const auto &key = query.expressions.at(order.expression);
      skipColumn(key);
      if (key.outputColumn && *key.outputColumn < query.projections.size()) {
        const auto &projection = query.projections[*key.outputColumn];
        used.insert(projection.alias);
        skipColumn(query.expressions.at(projection.expression));
      }
    }
    if (query.clickHouseInterpolation)
      for (const auto &item : query.clickHouseInterpolation->items) {
        stop();
        skipColumn(query.expressions.at(item.target));
      }
    std::map<std::string, unsigned> occurrences;
    std::size_t examined = 0;
    for (const auto &relation : visible) {
      if (const auto table = definition(relation)) {
        for (const auto &column : table->columns) {
          stop();
          if (examined == options.maxCatalogEntries) {
            result.truncated = true;
            break;
          }
          ++examined;
          ++occurrences[column.name];
        }
      }
    }
    for (const auto &projection : query.projections) {
      stop();
      if (!projection.alias.empty() && !used.count(projection.alias))
        add(projection.alias, spelling(projection.alias, quotedPrefix), "SELECT output to interpolate",
            CompletionKind::Column, 140);
    }
    for (const auto &[column, count] : occurrences)
      if (count == 1 && !used.count(column))
        add(column, spelling(column, quotedPrefix), "column to interpolate", CompletionKind::Column, 130);
  }
  void sqlServerStatisticsNames(const std::vector<std::string> &table) {
    auto statistics = catalog->listTableStatistics(names, table, options.maxCatalogEntries + 1);
    result.truncated |= statistics.size() > options.maxCatalogEntries;
    if (statistics.size() > options.maxCatalogEntries) statistics.resize(options.maxCatalogEntries);
    for (const auto &statistic : statistics) {
      stop();
      add(statistic, spelling(statistic, quotedPrefix), table.back() + " · statistics",
          CompletionKind::Statistic, 149);
    }
  }
  bool oracleGroupingAlias(ExprId root, bool groupKey) {
    std::vector<ExprId> pending{root};
    for (std::size_t visits = 0; !pending.empty(); ++visits) {
      if (visits == 128) return false;
      stop();
      const auto id = pending.back();
      pending.pop_back();
      const auto &expr = cursorQuery->expressions.at(id);
      if (expr.query || expr.window || expr.localSymbol || expr.outputColumn) return false;
      switch (expr.kind) {
      case ExprKind::Name:
        if (!expr.binding || expr.binding->scope != cursorQuery->id) return false;
        break;
      case ExprKind::Call: {
        const auto kind = callKind(expr, dialect);
        if (kind != RoutineKind::Scalar && (groupKey || kind != RoutineKind::Aggregate)) return false;
        break;
      }
      case ExprKind::Star:
        if (groupKey || id == root) return false;
        break;
      case ExprKind::Number: case ExprKind::String: case ExprKind::Null: case ExprKind::TypedLiteral:
      case ExprKind::Binary: case ExprKind::Unary: case ExprKind::Cast: case ExprKind::Case:
      case ExprKind::IsNull: case ExprKind::Between: case ExprKind::In:
        break;
      default: return false;
      }
      pending.insert(pending.end(), expr.operands.begin(), expr.operands.end());
    }
    return true;
  }
  void exasolLocalAliases() {
    if (!cursorQuery || cursorQuery->kind != StatementKind::Select) return;
    if (cursorQuery->projections.size() > options.maxCatalogEntries) {
      result.truncated = true;
      return;
    }
    std::map<std::string_view, const ModelExpression *> members;
    for (const auto &projection : cursorQuery->projections) {
      stop();
      const auto &expression = cursorQuery->expressions.at(projection.expression);
      const auto name = exasolProjectionName(projection, expression);
      if (name.empty()) continue;
      const auto [it, inserted] = members.emplace(name, &expression);
      if (!inserted) it->second = nullptr;
    }
    for (const auto &[name, value] : members) {
      stop();
      if (!value) continue;
      const std::string alias(name);
      add(alias, spelling(alias, quotedPrefix), "SELECT alias in the current Exasol query", CompletionKind::Alias, 155);
    }
  }
  void outputAliases() {
    if (aliasClause == AliasClause::None) return;
    if (cursorQuery->mySqlQueryGroup) {
      const auto &output = cursorQuery->tables.front().definition;
      if (!output) return;
      if (output->columns.size() > options.maxCatalogEntries) {
        result.truncated = true;
        return;
      }
      std::map<std::string, std::size_t> counts;
      for (const auto &column : output->columns) {
        stop();
        ++counts[fold(column.name)];
      }
      for (const auto &column : output->columns) {
        stop();
        if (!column.name.empty() && counts.at(fold(column.name)) == 1)
          add(column.name, spelling(column.name, quotedPrefix), "parenthesized query output", CompletionKind::Column, 145);
      }
      return;
    }
    const bool grouping = aliasClause == AliasClause::GroupBy;
    const bool having = aliasClause == AliasClause::Having;
    const bool oracleGrouping = dialect == Dialect::Oracle && (grouping || having);
    const bool oraclePositions = oracleGrouping && grouping && !quotedPrefix &&
        cursorQuery->context.oracleGroupByPositionEnabled &&
        featureStatus(dialect, options.language, SqlFeature::OracleGroupingPositions) == FeatureStatus::Available &&
        std::none_of(cursorQuery->projections.begin(), cursorQuery->projections.end(), [&](const auto &p) {
          return cursorQuery->expressions.at(p.expression).kind == ExprKind::Star;
        });
    const bool insensitive = mysql(dialect) || (catalog && catalog->columnNameEquals("a", "A"));
    const auto nameKey = [&](const std::string &name) { return insensitive ? fold(name) : name; };
    std::set<std::string> inputNames;
    std::size_t inspected = 0;
    if (grouping || having) {
      for (const auto &table : cursorQuery->tables) {
        if (!table.definition || !table.definition->complete) return;
        for (const auto &column : table.definition->columns) {
          stop();
          if (++inspected > options.maxCatalogEntries) {
            result.truncated = true;
            return;
          }
          inputNames.insert(nameKey(column.name));
        }
      }
    }
    std::map<std::string, std::size_t> counts;
    for (const auto &projection : cursorQuery->projections) {
      stop();
      if (projection.compositeFields)
        for (const auto &field : projection.compositeFields->columns)
          ++counts[nameKey(field.name)];
      else if (!projection.alias.empty())
        ++counts[nameKey(projection.alias)];
    }
    for (std::size_t index = 0; index < cursorQuery->projections.size(); ++index) {
      stop();
      const auto &projection = cursorQuery->projections[index];
      if (projection.compositeFields) {
        for (const auto &field : projection.compositeFields->columns) {
          stop();
          if (++inspected > options.maxCatalogEntries) {
            result.truncated = true;
            return;
          }
          const auto key = nameKey(field.name);
          if (counts[key] == 1 && !inputNames.count(key))
            add(field.name, spelling(field.name, quotedPrefix), "expanded output field", CompletionKind::Alias, 146);
        }
        continue;
      }
      if (projection.alias.empty() && !oraclePositions) continue;
      if (++inspected > options.maxCatalogEntries) { result.truncated = true; break; }
      if (oracleGrouping && !oracleGroupingAlias(projection.expression, grouping)) continue;
      if (oraclePositions) {
        const auto ordinal = std::to_string(index + 1);
        add(ordinal, ordinal, projection.alias.empty() ? "SELECT output position" :
            "SELECT output position · " + projection.alias, CompletionKind::Keyword, 139);
      }
      if (projection.alias.empty()) continue;
      const auto name = nameKey(projection.alias);
      if (counts.at(name) > 1 || inputNames.count(name)) continue;
      const auto &expr = cursorQuery->expressions.at(projection.expression);
      // Grouping keys must resolve to an eligible scalar projection.
      if (grouping && !oracleGrouping &&
          (expr.kind != ExprKind::Name || !expr.binding || expr.binding->scope != cursorQuery->id))
        continue;
      add(projection.alias, spelling(projection.alias, quotedPrefix),
          std::string("SELECT output · ") + valueTypeName(expr.type), CompletionKind::Column, 145);
    }
  }
  std::optional<ProceduralSymbolId> mySqlTransitionQualifier() const {
    if (!routine.ast.mySqlTrigger || qualifier.size() != 1) return {};
    const auto row = fold(qualifier.front());
    if (row == "NEW") return routine.ast.mySqlTrigger->newRow;
    if (row == "OLD") return routine.ast.mySqlTrigger->oldRow;
    return {};
  }
  void columns() {
    if (trinoRowCompletion) {
      if (parameterPrefix) return;
      if (!quotedPrefix && cursorQuery && (options.language.extension == SqlExtension::None ||
          options.language.extension == SqlExtension::PrestoSql) &&
          std::any_of(cursorQuery->projections.begin(), cursorQuery->projections.end(), [&](const auto &item) {
            const auto &projection = cursorQuery->expressions.at(item.expression);
            return projection.origin.begin <= cursor && cursor <= projection.origin.end;
          }))
        add("*", "*", "Expand all ROW fields", CompletionKind::Keyword, 158);
      const auto &row = *trinoRowCompletion;
      std::map<std::string, std::size_t> counts;
      for (const auto &name : row.names)
        if (!name.empty()) ++counts[asciiUpper(name)];
      for (std::size_t i = 0; i < row.names.size(); ++i) {
        const auto &name = row.names[i];
        if (!name.empty() && counts.at(asciiUpper(name)) == 1)
          add(name, spelling(name, quotedPrefix), std::string("Trino ROW field · ") + valueTypeName(valueCategory(row.fields.at(i))),
              CompletionKind::Column, 160);
      }
      return;
    }
    if (mySqlTransitionQualifier()) return;
    struct Column {
      std::string name, alias;
      ValueType type;
      bool qualifiedOnly;
      std::string comment;
    };
    std::vector<Column> columns;
    std::map<std::string, std::size_t> counts;
    std::set<std::string> locals;
    if (routineQueryContext && routineQueryContext->localPolicy != LocalNamePolicy::PreferColumns &&
        qualifier.empty())
      for (const auto &local : routineQueryContext->localSymbols())
        if (local.name.size() == 1) locals.insert(key(local.name.front()));
    using Site = SqlServerFullTextCompletion;
    const auto site = nameSite.sqlServerFullText;
    const bool mySqlFullText = nameSite.mySqlFullText == MySqlFullTextCompletion::Column;
    const bool fullTextColumn = mySqlFullText || site != Site::None;
    const bool property = site == Site::PropertyColumn;
    const auto matches = [&](const VisibleRelation &relation, const std::vector<std::string> &parts,
                             std::size_t count) {
      const auto equal = [&](const std::string &a, const std::string &b) {
        return key(a) == key(b) || (catalog && catalog->relationNameEquals(a, b));
      };
      if (count == 1) return equal(parts.front(), relation.alias);
      if (dialect == Dialect::Oracle && options.language.extension == SqlExtension::None && count == 2 &&
          oracleSchemaQualifiedRelation(relation.table, {parts[0], parts[1]})) return true;
      return relation.table.alias.empty() && count == relation.table.name.size() &&
             std::equal(parts.begin(), parts.begin() + count, relation.table.name.begin(), equal);
    };
    const auto &first = mySqlFullText ? nameSite.mySqlFullTextFirstColumn : nameSite.sqlServerFullTextFirstColumn;
    const VisibleRelation *preferred = nullptr;
    if ((site == Site::Column && first.size() > 1) || (mySqlFullText && !first.empty())) {
      std::size_t inspected = 0;
      for (const auto &relation : visible) {
        stop();
        if (first.size() > 1) {
          if (!matches(relation, first, first.size() - 1)) continue;
        } else {
          const auto table = definition(relation);
          if (!table || !table->complete) {
            preferred = nullptr;
            break;
          }
          bool found = false;
          for (const auto &column : table->columns) {
            if (++inspected > options.maxCatalogEntries) break;
            if (key(column.name) == key(first.front())) {
              found = true;
              break;
            }
          }
          if (inspected > options.maxCatalogEntries) {
            preferred = nullptr;
            result.truncated = true;
            break;
          }
          if (!found) continue;
        }
        if (preferred) {
          preferred = nullptr;
          break;
        }
        preferred = &relation;
      }
    }
    std::size_t inspected = 0;
    for (const auto &relation : visible) {
      stop();
      if (!qualifier.empty() && !matches(relation, qualifier, qualifier.size())) continue;
      auto table = definition(relation);
      if (relation.table.oracleFlashback && relation.table.oracleFlashback->versions) {
        for (const auto name : oracleVersionColumnNames()) {
          if (table && std::any_of(table->columns.begin(), table->columns.end(), [&](const auto &column) {
                return column.name == name;
              })) continue;
          if (columns.size() >= options.maxCatalogEntries) {
            result.truncated = true;
            break;
          }
          std::string spelling(name);
          ++counts[key(spelling)];
          const auto type = oracleVersionColumnType(name);
          columns.push_back({std::move(spelling), relation.alias, type ? valueCategory(*type) : ValueType::Unknown, false});
        }
      }
      if (!table)
        continue;
      const bool qualifiedOnly = relation.table.rowVersion ||
          (relation.table.pseudo && relation.alias == "excluded" &&
           (dialect == Dialect::SQLite || dialect == Dialect::PostgreSQL));
      for (const auto &col : table->columns) {
        if (fullTextColumn) {
          if ((inspected++ & 127u) == 0) stop();
          if (inspected > options.maxCatalogEntries) {
            result.truncated = true;
            break;
          }
        } else if (columns.size() >= options.maxCatalogEntries) {
          result.truncated = true;
          break;
        }
        if (!qualifiedOnly) ++counts[key(col.name)];
        if (nameSite.mySqlMember == MySqlMemberCompletion::Document &&
            (col.type == ValueType::Integer || col.type == ValueType::Decimal || col.type == ValueType::Boolean))
          continue;
        if (fullTextColumn && ((preferred && preferred != &relation) ||
              !(mySqlFullText ? possibleMySqlFullTextColumn(col.type, col.sqlType.get())
                              : possibleSqlServerFullTextColumn(col.type, col.sqlType.get()))))
          continue;
        columns.push_back({col.name, relation.alias, col.type, qualifiedOnly, col.comment});
      }
    }
    for (const auto &col : columns) {
      const auto slot = key(col.name);
      const bool qualified = qualifier.empty() && (col.qualifiedOnly || sqlServerOutput || counts[slot] > 1 ||
          (fullTextColumn && result.truncated && visible.size() > 1) || locals.count(slot));
      if (property && qualified) continue;
      const auto name = spelling(col.name, quotedPrefix);
      const auto label = qualified ? col.alias + "." + col.name : col.name;
      const auto insert = qualified ? spelling(col.alias) + "." + name : name;
      add(label, insert, col.alias + " · " + valueTypeName(col.type),
          CompletionKind::Column, 120, std::string::npos, 0, {std::size_t(-1), std::size_t(-1)}, {}, col.comment);
    }
    if (qualifier.empty() && !property) {
      const auto after=skipHorizontal(result.replacement.end);
      const bool dot=after<source.size() && source[after]=='.';
      for (const auto &relation : visible) {
        if (preferred && preferred != &relation) continue;
        if (fullTextColumn)
          add(relation.alias, spelling(relation.alias, quotedPrefix) + (dot ? "" : "."),
              "full-text source alias", CompletionKind::Alias, 105);
        else if (sqlServerOutput)
          add(relation.alias,spelling(relation.alias,quotedPrefix)+(dot?"":"."),"OUTPUT row",CompletionKind::Alias,145);
        else if (relation.table.rowVersion)
          add(relation.alias, spelling(relation.alias, quotedPrefix) + (dot ? "" : "."),
              *relation.table.rowVersion == DmlRowVersion::Old ? "previous row" : "current row", CompletionKind::Alias, 145);
        else if (relation.table.pseudo && relation.alias == "excluded" &&
                 (dialect == Dialect::SQLite || dialect == Dialect::PostgreSQL))
          add(relation.alias, spelling(relation.alias, quotedPrefix) + (dot ? "" : "."),
              "proposed UPSERT row", CompletionKind::Alias, 145);
        else if (!relation.table.pseudo || relation.incomingRow)
          add(relation.alias, spelling(relation.alias, quotedPrefix),
              "query alias", CompletionKind::Alias, 90);
      }
    }
  }
  ProceduralScopeId visibleRoutineScope() const {
    if (routine.ast.scopes.size() < 2)
      return 0;
    ProceduralScopeId scope = 0;
    for (const auto &s : routine.ast.scopes)
      if (s.id && s.origin.begin <= cursor &&
          (s.origin.end <= s.origin.begin || s.origin.end >= cursor))
        if (!scope || s.origin.begin >= routine.ast.scopes[scope].origin.begin)
          scope = s.id;
    return scope;
  }
  void oracleLocalTypeNames() {
    std::set<std::string> shadowed;
    for (auto scope = visibleRoutineScope(); scope; scope = routine.ast.scopes[scope].parent) {
      const auto &block = routine.ast.scopes[scope];
      if (!qualifier.empty() && (qualifier.size() != 1 || key(block.label) != key(qualifier.front())))
        continue;
      for (auto id : block.oracleRefCursorTypes) {
        stop();
        const auto &type = routine.ast.oracleRefCursorTypes[id];
        if (type.origin.end > result.replacement.begin || !shadowed.insert(key(type.name)).second)
          continue;
        if (!routineSite.oracleRefCursorReturn)
          add(type.name, spelling(type.name, quotedPrefix),
              type.result ? "PL/SQL strong REF CURSOR type" : "PL/SQL weak REF CURSOR type",
              CompletionKind::Type, 151);
      }
      for (auto id : block.oracleRecordTypes) {
        stop();
        const auto &type = routine.ast.oracleRecordTypes[id];
        if (type.origin.end > result.replacement.begin || !shadowed.insert(key(type.name)).second)
          continue;
        add(type.name, spelling(type.name, quotedPrefix), "PL/SQL record type", CompletionKind::Type, 151);
      }
      for (auto id : block.oracleCollectionTypes) {
        stop();
        const auto &type = routine.ast.oracleCollectionTypes.at(id);
        if (type.origin.end > result.replacement.begin || !shadowed.insert(key(type.name)).second)
          continue;
        if (!routineSite.oracleRefCursorReturn)
          add(type.name, spelling(type.name, quotedPrefix), "PL/SQL collection type", CompletionKind::Type, 151);
      }
      for (auto id : block.symbols) {
        stop();
        const auto &symbol = routine.ast.symbols[id];
        if (routineSymbolVisible(symbol, cursor)) shadowed.insert(key(symbol.name));
      }
      for (auto id : block.cursors) {
        stop();
        const auto &cursor = routine.ast.cursors[id];
        if (cursor.origin.end <= result.replacement.begin) shadowed.insert(key(cursor.name));
      }
      if (!qualifier.empty()) break;
    }
  }
  void cursorNames(bool includeOracleVariables = false, bool includeImplicitFirebird = false,
                   bool requireStrongOracle = false, bool includeNamed = true) {
    const bool qualified = dialect == Dialect::Oracle && !qualifier.empty();
    std::set<std::string> shadowed;
    for (auto scope = visibleRoutineScope(); scope; scope = routine.ast.scopes[scope].parent) {
      if (qualified && (qualifier.size() != 1 ||
          key(routine.ast.scopes[scope].label) != key(qualifier.front())))
        continue;
      for (auto id : routine.ast.scopes[scope].cursors) {
        stop();
        const auto &cursor = routine.ast.cursors[id];
        if ((cursor.firebirdImplicit && !includeImplicitFirebird) ||
            cursor.origin.end > result.replacement.begin ||
            !shadowed.insert(key(cursor.name)).second)
          continue;
        if (!includeNamed) continue;
        const auto reserved = [&](const std::string &name) {
          static const std::set<std::string> directions = {"NEXT", "PRIOR", "FIRST", "LAST",
              "ABSOLUTE", "RELATIVE", "FORWARD", "BACKWARD", "ALL", "FROM", "IN"};
          return dialect == Dialect::PostgreSQL && directions.count(fold(name));
        };
        add(cursor.name, spelling(cursor.name, quotedPrefix || reserved(cursor.name) || fold(cursor.name) == "NEXT"),
            "routine cursor", CompletionKind::Cursor, 140);
      }
      if (dialect == Dialect::PostgreSQL || dialect == Dialect::Oracle)
        for (auto id : routine.ast.scopes[scope].symbols) {
          stop();
          const auto &symbol = routine.ast.symbols[id];
          if (!routineSymbolVisible(symbol, cursor) || !shadowed.insert(key(symbol.name)).second) continue;
          if (includeOracleVariables && dialect == Dialect::Oracle && oracleRefcursor(symbol) &&
              ((!routineSite.oracleRefCursorReturn && !requireStrongOracle) || (symbol.oracleRefCursorType &&
                  routine.ast.oracleRefCursorTypes[symbol.oracleRefCursorType].result)))
            add(symbol.name, spelling(symbol.name, quotedPrefix), "Oracle cursor variable",
                CompletionKind::Cursor, 144);
        }
      if (qualified) break;
    }
  }
  void routineRecordFields(ProceduralScopeId scope) {
    if (const auto row = mySqlTransitionQualifier()) {
      if (!*row) return;
      const auto &symbol = routine.ast.symbols.at(*row);
      const bool write = routineSite.variableTarget || expect == Expect::VariableTarget || expect == Expect::Statement;
      if (write && !routineSymbolWritable({dialect, options.language.extension}, symbol)) return;
      if (const auto record = proceduralRecordType(routine, scope, *row)) {
        result.truncated |= record->columns.size() > options.maxCatalogEntries;
        for (std::size_t i = 0; i < std::min(record->columns.size(), options.maxCatalogEntries); ++i) {
          stop();
          const auto &field = record->columns[i];
          add(field.name, spelling(field.name, quotedPrefix), "trigger row · " + fold(symbol.name),
              CompletionKind::Column, 160);
        }
      }
      return;
    }
    const bool postgresTarget = hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::PostgresUserTypes) &&
        (routineSite.variableTarget || expect == Expect::VariableTarget || expect == Expect::Statement);
    if ((routine.records.empty() && routine.queryLoopRecords.empty()) ||
        qualifier.empty() || (dialect != Dialect::Oracle && !postgresTarget && qualifier.size() > 2))
      return;
    if (!oracleCollectionIndexSite && qualifier.size() == 1 && expect == Expect::Expression &&
        std::any_of(visible.begin(), visible.end(), [&](const auto &relation) {
          return relation.alias == qualifier.front();
        }))
      return;
    for (auto id = scope; id; id = routine.ast.scopes[id].parent) {
      for (auto symbolId : routine.ast.scopes[id].symbols) {
        stop();
        const auto &symbol = routine.ast.symbols[symbolId];
        if (!routineSymbolVisible(symbol, cursor)) continue;
        const bool labeled = qualifier.size() >= 2 && symbol.name == qualifier[1] &&
            routineSymbolLabel(routine.ast, symbol) == qualifier.front();
        const bool damengRow = routine.ast.damengTrigger && symbol.kind == SymbolKind::Implicit &&
            !symbol.name.empty() && symbol.name.front() == ':';
        const bool sameName = dialect == Dialect::MariaDB ? fold(symbol.name) == fold(qualifier.front()) :
            symbol.name == qualifier.front() || (damengRow && routineSite.damengTriggerCondition &&
                (symbol.name == ":OLD" || symbol.name == ":NEW") &&
                std::string_view(symbol.name).substr(1) == qualifier.front());
        const std::size_t base = labeled ? 2 : sameName ? 1 : 0;
        if (!base || (base < qualifier.size() && dialect != Dialect::Oracle && !postgresTarget)) continue;
        if ((expect == Expect::VariableTarget || expect == Expect::Statement) &&
            !routineSymbolWritable({dialect, options.language.extension}, symbol)) return;
        auto record = proceduralRecordType(routine, scope, symbolId);
        if (record && base < qualifier.size())
          record = findProceduralRecordField(std::move(record), qualifier.begin() + base, qualifier.end()).nested;
        if (!record) return;
        const auto detail = (damengRow || isPostgresTriggerRow(routine.ast, symbol) ? "trigger row · " : "record · ") +
            symbol.name;
        std::size_t count = 0;
        for (const auto &field : record->columns) {
          stop();
          if (++count > options.maxCatalogEntries) { result.truncated = true; break; }
          if (routineSite.oracleBulkDestination && field.type != ValueType::Unknown)
            continue;
          add(field.name, spelling(field.name, quotedPrefix), detail, CompletionKind::Column, 150);
        }
        return;
      }
    }
  }
  void variables(bool cursorOnly = false) {
    if (nameSite.oracleReturningColumn) return;
    if (!cursorOnly && qualifier.empty() && expect == Expect::Expression)
      for (const auto &parameter : nameSite.duckDbMacroParameters) {
        stop();
        add(parameter, spelling(parameter, quotedPrefix), "DuckDB macro parameter",
            CompletionKind::RoutineParameter, 155);
      }
    if (!cursorOnly && dialect == Dialect::SQLServer && !routineHeader && qualifier.empty() &&
        !quotedPrefix) {
      const auto &locals = cursorQuery ? cursorQuery->context.sqlServerScalars : names.sqlServerScalars;
      if (locals)
        for (const auto &entry : *locals) {
          stop();
          const auto &name = entry.variable.name;
          add(name, name, "scalar variable declared in this batch", CompletionKind::Variable, 150);
        }
    }
    if (!cursorOnly && declarations && mysql(dialect) && qualifier.empty() &&
        ((prefix.empty() && nameSite.mySqlSelectIntoTarget) ||
         (!prefix.empty() && prefix.front() == '@' && prefix.rfind("@@", 0) != 0))) {
      for (const auto &spelling : declarations->mysqlUserVariables(options.maxCatalogEntries)) {
        const auto name = "@" + mySqlUserVariableName(spelling);
        add(spelling, spelling, "MySQL session variable declared in this script", CompletionKind::Variable, 150,
            std::string::npos, 0, result.replacement, name);
      }
    }
    if (!cursorOnly && qualifier.empty())
      for (const auto &parameter : embeddedSqlParameters) {
        stop();
        if (parameter.readOnly) continue;
        add(parameter.name, parameter.name, "dynamic SQL parameter · " + parameter.typeName,
            CompletionKind::Variable, 150, std::string::npos, 0, {std::size_t(-1), std::size_t(-1)},
            std::string_view(parameter.name).substr(1));
      }
    const auto scope = visibleRoutineScope();
    if (!cursorOnly) routineRecordFields(scope);
    std::set<std::string> shadowed;
    std::set<std::string> relationColumns, relationAliases;
    std::size_t inspected = 0;
    if (!oracleCollectionIndexSite && dialect != Dialect::Firebird && routineQueryContext &&
        routineQueryContext->localPolicy != LocalNamePolicy::PreferLocals &&
        qualifier.empty() && expect == Expect::Expression)
      for (const auto &relation : visible) {
        stop();
        relationAliases.insert(key(relation.alias));
        if (auto table = definition(relation))
          for (const auto &column : table->columns) {
            if ((inspected++ & 127u) == 0) stop();
            relationColumns.insert(key(column.name));
          }
      }
    const bool positional = dialect == Dialect::PostgreSQL && !prefix.empty() && prefix.front() == '$';
    std::vector<std::size_t> ordinals;
    if (positional) {
      ordinals.resize(routine.ast.symbols.size());
      forEachPostgresParameter(routine.ast, [&](std::size_t ordinal, ProceduralSymbolId id) {
        ordinals[id] = ordinal;
      });
    }
    for (auto id = scope; id; id = routine.ast.scopes[id].parent) {
      const auto &s = routine.ast.scopes[id];
      for (auto symbolId : s.symbols) {
        if ((inspected++ & 127u) == 0) stop();
        const auto &symbol = routine.ast.symbols[symbolId];
        if (isMySqlTriggerRow(routine.ast, symbolId)) {
          const bool write = routineSite.variableTarget || expect == Expect::VariableTarget || expect == Expect::Statement;
          if (!cursorOnly && qualifier.empty() && !parameterPrefix && !quotedPrefix &&
              (!write || routineSymbolWritable({dialect, options.language.extension}, symbol))) {
            const auto row = fold(symbol.name);
            add(row, row + ".", "trigger row", CompletionKind::Alias, 150);
          }
          continue;
        }
        if (!qualifier.empty() && (qualifier.size() != 1 ||
            key(routineSymbolLabel(routine.ast, symbol)) != key(qualifier.back())))
          continue;
        if (!sqlRoutineSymbolVisible(routine.ast, symbol) ||
            !routineSymbolVisible(symbol, cursor))
          continue;
        auto label = symbol.name;
        if (label.empty() && !positional) continue;
        const bool damengRow = routine.ast.damengTrigger && symbol.kind == SymbolKind::Implicit &&
            !label.empty() && label.front() == ':';
        if (damengRow && !qualifier.empty()) continue;
        if (damengRow && routineSite.damengTriggerCondition && !parameterPrefix) label.erase(0, 1);
        if (routine.ast.damengTrigger && parameterPrefix && !damengRow) continue;
        if (positional) {
          const auto ordinal = ordinals[symbolId];
          if (!ordinal || !qualifier.empty()) continue;
          label = "$" + std::to_string(ordinal);
        }
        if (!shadowed.insert(key(label)).second)
          continue;
        if (nameSite.oracleIteratorCursors && oracleRefcursor(symbol))
          continue;
        if (symbol.id == routineSite.unreadableIterationIndex)
          continue;
        if ((routineSite.oracleForallCollection || routineSite.oracleBulkDestination) &&
            !symbol.oracleCollectionType && !symbol.record &&
            typeCategory(symbol.type.name, dialect) != ValueType::Unknown)
          continue;
        if (routineSite.oracleRefCursorReturn && !symbol.record)
          continue;
        if (cursorOnly && (dialect == Dialect::PostgreSQL ? !postgresRefcursor(symbol)
            : symbol.type.name.size() != 1 || fold(symbol.type.name.front()) != "CURSOR"))
          continue;
        if ((expect == Expect::VariableTarget || expect == Expect::Statement) &&
            !routineSymbolWritable({dialect, options.language.extension}, symbol))
          continue;
        const bool bareRow = damengRow && routineSite.damengTriggerCondition && !parameterPrefix &&
            (symbol.name == ":OLD" || symbol.name == ":NEW");
        auto text = damengRow ? (bareRow ? label : symbol.name) + "." : dialect == Dialect::SQLServer
                              ? "@" + label
                              : positional ? label : spelling(label, quotedPrefix);
        if (routine.ast.firebirdModule && routineQueryContext && expect == Expect::Expression &&
            routineQueryContext->environment == SemanticEnvironment::Sql &&
            (before.empty() || !isSymbol(before.back(), ":"))) text.insert(text.begin(), ':');
        if (!positional && relationColumns.count(key(label))) {
          const auto &scopeLabel = routineSymbolLabel(routine.ast, symbol);
          if (scopeLabel.empty() || relationAliases.count(key(scopeLabel))) continue;
          text = spelling(scopeLabel) + "." + text;
        }
        std::string detail = symbol.kind == SymbolKind::Parameter
                ? positional && !symbol.name.empty() ? "routine parameter · " + symbol.name : "routine parameter"
                : symbol.kind == SymbolKind::OutputParameter ? "result column variable"
                : dialect == Dialect::Firebird && symbol.typeCursor ? "Firebird cursor row"
                : damengRow || isPostgresTriggerRow(routine.ast, symbol) ? "trigger row"
                : symbol.kind == SymbolKind::Implicit ? "PL/pgSQL implicit variable"
                : symbol.kind == SymbolKind::LoopRecord ? "cursor loop record"
                : symbol.kind == SymbolKind::LoopIndex
                    ? symbol.oracleIterandMutable.value_or(false) ? "mutable FOR iterand" : "FOR iterand"
                : symbol.kind == SymbolKind::ExceptionStatus ? "PL/pgSQL exception status"
                : "local variable";
        if (symbol.type.anchor != TypeAnchor::None) {
          const bool row = symbol.type.anchor == TypeAnchor::RowType;
          detail += dialect == Dialect::MariaDB ? (row ? " · ROW TYPE OF" : " · TYPE OF") :
                                                 (row ? " · %ROWTYPE" : " · %TYPE");
        }
        else if (const auto type = generateTypeSql(symbol.type, dialect); type.ok() && !type.sql.empty())
          detail += " · " + type.sql;
        if (expect == Expect::Statement && mysql(dialect)) {
          text = "SET " + text + " = ";
          detail += " · SET";
        }
        add(std::move(label), text, std::move(detail), CompletionKind::Variable, 140);
      }
    }
    if (scope && !cursorOnly && routine.ast.mySqlTrigger && expect == Expect::Expression &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix &&
        featureStatus(dialect, options.language, SqlFeature::MariaDbTriggerEvents) == FeatureStatus::Available) {
      const auto events = routine.ast.mySqlTrigger->header.eventMask();
      for (const auto event : {TriggerEvent::Insert, TriggerEvent::Update, TriggerEvent::Delete}) {
        const std::string word(mariaDbTriggerPredicateName(event));
        if ((events & triggerEventBit(event)) && !shadowed.count(key(word)))
          add(word, word, "trigger event predicate", CompletionKind::Keyword, 153);
      }
    }
  }
  bool catalogQualifierMatches(const std::string &database,const std::string &schema) const {
    if (qualifier.empty()) return true;
    if ((dialect == Dialect::SQLServer || dialect == Dialect::Trino) && qualifier.size() == 2)
      return key(qualifier.front()) == key(database) && key(qualifier.back()) == key(schema);
    if (dialect == Dialect::Trino && nameSite.kind == NameCompletionKind::Schema)
      return qualifier.size() == 1 && key(qualifier.front()) == key(database);
    return qualifier.size() == 1 && key(qualifier.front()) == key(mysql(dialect) ? database : schema);
  }
  NameResolutionContext qualifiedCatalogContext() const {
    auto lookup = names;
    if (nameSite.informixDatabase) lookup.database = *nameSite.informixDatabase;
    if ((mysql(dialect) && qualifier.size() == 1) ||
        ((dialect == Dialect::SQLServer || dialect == Dialect::Trino) && qualifier.size() == 2) ||
        (dialect == Dialect::Trino && nameSite.kind == NameCompletionKind::Schema && qualifier.size() == 1))
      lookup.database = qualifier.front();
    return lookup;
  }
  bool qualifiesCatalogName(const std::string &schema) const {
    return qualifier.empty() && !schema.empty() && !mysql(dialect) &&
        (key(schema) != key(names.schema) || nameSite.sqlServerSchemaBoundView);
  }
  std::string catalogLabel(const std::string &schema,const std::string &name) const {
    return qualifiesCatalogName(schema)?schema+"."+name:name;
  }
  std::vector<TableDefinition> matchingRelations(std::optional<ObjectKind> required,
                                                std::set<std::string> &schemas) {
    const auto wanted = fold(prefix);
    const auto lookup = qualifiedCatalogContext();
    const auto accepts = [&](const std::string &database, const std::string &schema, ObjectKind kind) {
      if (privilegeRelation && kind != ObjectKind::Table && kind != ObjectKind::View &&
          ((dialect != Dialect::PostgreSQL && dialect != Dialect::Oracle) || kind != ObjectKind::MaterializedView))
        return false;
      if (nameSite.kind == NameCompletionKind::LockRelation &&
          dialect == Dialect::PostgreSQL && kind == ObjectKind::MaterializedView) return false;
      if (nameSite.kind == NameCompletionKind::LockRelation &&
          dialect == Dialect::Db2 && (kind != ObjectKind::Table || schema == "SYSIBM")) return false;
      if (nameSite.kind == NameCompletionKind::SqlServerAlterIndexRelation &&
          kind != ObjectKind::Table && kind != ObjectKind::View) return false;
      return (!required || kind == *required) && catalogQualifierMatches(database, schema);
    };
    const auto match = [&](const std::string &database, const std::string &schema,
                           const std::string &table, ObjectKind kind) {
      stop();
      if (!accepts(database, schema, kind)) return false;
      if (qualifier.empty() && !schema.empty() && fold(schema).rfind(wanted,0)==0) schemas.insert(schema);
      return nameMatch(catalogLabel(schema,table),wanted,true).has_value();
    };
    auto listing = prefix.empty() && qualifier.empty() && !required && !privilegeRelation &&
                   nameSite.kind != NameCompletionKind::LockRelation &&
                   nameSite.kind != NameCompletionKind::SqlServerAlterIndexRelation
        ? catalog->listRelations(lookup,options.maxCatalogEntries+1)
        : catalog->matchingRelations(lookup,options.maxCatalogEntries+1,match);
    if (listing.size() > options.maxCatalogEntries) {
      listing.resize(options.maxCatalogEntries);
      result.truncated = true;
      if (!wanted.empty()) {
        const auto exactMatch = [&](const std::string &database, const std::string &schema,
                                    const std::string &table, ObjectKind kind) {
          stop();
          return accepts(database, schema, kind) && nameMatch(catalogLabel(schema,table),wanted,false)==20;
        };
        auto exact = catalog->matchingRelations(lookup,options.maxItems,exactMatch);
        listing.insert(listing.end(),std::make_move_iterator(exact.begin()),
                                     std::make_move_iterator(exact.end()));
      }
    }
    return listing;
  }
  void relations() {
    if (nameSite.informixRemoteRelation) return;
    const auto kind = nameSite.kind;
    const bool onlyFunctions = kind == NameCompletionKind::RowFunction;
    if (dialect == Dialect::SQLServer && qualifier.empty() && !quotedPrefix && !onlyFunctions &&
        kind != NameCompletionKind::SqlServerAlterIndexRelation && !privilegeRelation) {
      const auto &tables = routineHeader ? routine.sqlServerLocalTables : names.sqlServerTables;
      if (tables)
        for (const auto &entry : *tables) {
          stop();
          const auto &name = entry.name();
          add(name, name, entry.readOnly ? "read-only table parameter" : "table variable declared earlier in this batch",
              CompletionKind::Table, 150);
        }
      if (parameterPrefix || nameSite.sqlServerTableVariable) return;
    }
    const bool physicalRelation = nameSite.informixDatabase.has_value() ||
                                  privilegeRelation || kind == NameCompletionKind::LockRelation ||
                                  kind == NameCompletionKind::SqlServerAlterIndexRelation;
    if (qualifier.empty() && !onlyFunctions && kind != NameCompletionKind::Relation && !physicalRelation) {
      const bool nativeMySqlWith = dialect == Dialect::MySQL && options.language.extension == SqlExtension::None &&
          kind != NameCompletionKind::None;
      if (!nativeMySqlWith)
        for (const auto &cte : ctes)
          add(cte, spelling(cte, quotedPrefix), "CTE", CompletionKind::Table, 130);
      for (const auto &cte : nameSite.ctes)
        add(cte, spelling(cte, quotedPrefix), "CTE", CompletionKind::Table, 130);
    }
    if ((dialect == Dialect::PostgreSQL || dialect == Dialect::Oracle || dialect == Dialect::Firebird) &&
        (kind == NameCompletionKind::RowSource || onlyFunctions))
      functions(Invocation::RowSource);
    if (dialect==Dialect::PostgreSQL && kind != NameCompletionKind::Relation && !physicalRelation &&
        kind != NameCompletionKind::TableQuery && (qualifier.empty() ||
        (qualifier.size()==1 && qualifier.front()=="pg_catalog"))) {
      const auto end=skipHorizontal(result.replacement.end);
      const bool opened=end<source.size() && source[end]=='(';
      for (const auto *function:{"generate_series","unnest"}) {
        const auto name=spelling(function,quotedPrefix);
        add(function,name+(opened?"":"()"),"PostgreSQL set-returning function",CompletionKind::Function,105,
            name.size()+(opened?0:1));
      }
    }
    if (dialect == Dialect::SQLite && (kind == NameCompletionKind::RowSource || onlyFunctions) &&
        qualifier.size() <= 1) {
      const auto next = skipHorizontal(result.replacement.end);
      const bool opened = next < source.size() && source[next] == '(';
      for (const auto walk : {SqliteJsonWalkKind::Each, SqliteJsonWalkKind::Tree,
                              SqliteJsonWalkKind::BinaryEach, SqliteJsonWalkKind::BinaryTree}) {
        if (!sqliteJsonWalkAvailable(options.language, walk)) continue;
        const std::string function(sqliteJsonWalkName(walk));
        const auto name = spelling(function, quotedPrefix);
        add(function, name + (opened ? "" : "()"), "SQLite JSON row source", CompletionKind::Function,
            115, name.size() + (opened ? 0 : 1));
      }
    }
    if (dialect == Dialect::H2 && kind == NameCompletionKind::RowSource &&
        !quotedPrefix && qualifier.size() <= 1) {
      const auto next = skipHorizontal(result.replacement.end);
      const bool opened = next < source.size() && source[next] == '(';
      for (const auto *entry : {"SYSTEM_RANGE", "GENERATE_SERIES", "UNNEST", "TABLE", "TABLE_DISTINCT"}) {
        const std::string_view function(entry);
        if (!qualifier.empty() && function != "SYSTEM_RANGE" && function != "GENERATE_SERIES") continue;
        const std::string name = entry;
        add(name, name + (opened ? "" : "()"), "H2 row function", CompletionKind::Function, 115,
            name.size() + (opened ? 0 : 1));
      }
    }
    if (dialect == Dialect::Snowflake && !quotedPrefix && qualifier.empty()) {
      const auto next = skipHorizontal(result.replacement.end);
      const bool opened = next < source.size() && source[next] == '(';
      if (kind == NameCompletionKind::RowFunction)
        add("FLATTEN", opened ? "FLATTEN" : "FLATTEN(INPUT => )", "Snowflake semi-structured row source",
            CompletionKind::Function, 115, opened ? 7 : 17);
      else if (kind == NameCompletionKind::RowSource)
        add("TABLE", opened ? "TABLE" : "TABLE(FLATTEN(INPUT => ))", "Snowflake semi-structured row source",
            CompletionKind::Function, 115, opened ? 5 : 23);
    }
    if (dialect == Dialect::Trino && qualifier.empty() && !onlyFunctions) trinoCatalogPrefixes();
    if (dialect == Dialect::Trino && kind == NameCompletionKind::RowSource &&
        !quotedPrefix && qualifier.empty()) {
      const auto next = skipHorizontal(result.replacement.end);
      const bool opened = next < source.size() && source[next] == '(';
      add("UNNEST", opened ? "UNNEST" : "UNNEST()", "Trino ARRAY / MAP row source",
          CompletionKind::Function, 115, opened ? 6 : 7);
    }
    if (dialect == Dialect::SQLServer) {
      const auto lead = before.empty() ? std::string{} : fold(before.back().value);
      const bool querySource = lead == "FROM" || lead == "JOIN" || lead == "APPLY" ||
                               lead == "." || lead == ",";
      if (kind == NameCompletionKind::RowSource || onlyFunctions ||
          (!physicalRelation && kind == NameCompletionKind::None && querySource))
        functions(Invocation::RowSource);
    }
    if (!catalog || onlyFunctions)
      return;
    if (dialect == Dialect::Oracle && options.language.extension == SqlExtension::None && !physicalRelation)
      objects(CatalogObjectKind::Synonym);
    std::set<std::string> schemas;
    const auto listing = matchingRelations({}, schemas);
    for (const auto &table : listing) {
      stop();
      if (!table.schema.empty())
        schemas.insert(table.schema);
      const auto ns = mysql(dialect) ? table.database : table.schema;
      if (!catalogQualifierMatches(table.database, table.schema)) continue;
      const bool qualify = qualifiesCatalogName(table.schema);
      const auto label = catalogLabel(table.schema,table.name);
      auto insert = spelling(table.name, quotedPrefix);
      if (qualify)
        insert = spelling(table.schema) + "." + insert;
      add(label, insert, ns + (catalog->current() ? "" : " · cached"),
          table.kind == ObjectKind::Table ? CompletionKind::Table
            :table.kind==ObjectKind::MaterializedView?CompletionKind::MaterializedView:CompletionKind::View,
          110, std::string::npos, 0, {std::size_t(-1), std::size_t(-1)}, {}, table.comment);
    }
    if (qualifier.empty())
      for (const auto &schema : schemas)
        add(schema, spelling(schema, quotedPrefix) + ".", "schema",
            CompletionKind::Schema, 60);
    if (qualifier.empty() && (mysql(dialect) || dialect == Dialect::SQLServer)) {
      for (const auto &database : catalog->listObjects(names, CatalogObjectKind::Database, options.maxCatalogEntries)) {
        stop();
        if (key(database.name) != key(names.database))
          add(database.name, spelling(database.name, quotedPrefix) + ".", "database",
              CompletionKind::Database, 65);
      }
    } else if (dialect == Dialect::SQLServer && qualifier.size() == 1) {
      auto target = names;
      target.database = qualifier.front();
      for (const auto &schema : catalog->listObjects(target, CatalogObjectKind::Schema, options.maxCatalogEntries)) {
        stop();
        add(schema.name, spelling(schema.name, quotedPrefix) + ".", "schema of " + target.database,
            CompletionKind::Schema, 90);
      }
    }
  }
  void trinoCatalogPrefixes() {
    if (!catalog) return;
    auto lookup = names;
    lookup.database.clear();
    const auto catalogs = catalog->listObjects(lookup, CatalogObjectKind::Database, options.maxCatalogEntries + 1);
    result.truncated |= catalogs.size() > options.maxCatalogEntries;
    for (std::size_t i = 0; i < std::min(catalogs.size(), options.maxCatalogEntries); ++i) {
      stop();
      const auto &name = catalogs[i].name;
      add(name, spelling(name, quotedPrefix) + ".", "Trino catalog", CompletionKind::Database, 65);
    }
  }
  void objects(CatalogObjectKind kind, std::optional<bool> tableValued = {}) {
    if(!catalog)return;
    const auto publicSynonym = kind == CatalogObjectKind::Synonym &&
        nameSite.kind == NameCompletionKind::OracleSynonym ? nameSite.oraclePublicSynonym : std::optional<bool>{};
    const bool tenantObject = kind == CatalogObjectKind::TableGroup;
    if (dialect == Dialect::Trino && qualifier.empty() && kind != CatalogObjectKind::Database)
      trinoCatalogPrefixes();
    if (tenantObject && !qualifier.empty()) return;
    if(qualifier.empty() && kind!=CatalogObjectKind::Schema && kind!=CatalogObjectKind::Database &&
       !tenantObject && !publicSynonym.value_or(false)) {
      auto spaces=catalog->listObjects(names,mysql(dialect)?CatalogObjectKind::Database:CatalogObjectKind::Schema,options.maxCatalogEntries+1);
      result.truncated|=spaces.size()>options.maxCatalogEntries;
      for(std::size_t i=0;i<std::min(spaces.size(),options.maxCatalogEntries);++i)
        add(spaces[i].name,spelling(spaces[i].name,quotedPrefix)+".","namespace",CompletionKind::Schema,60);
    }
    auto emit=[&](CatalogObjectDefinition o,CompletionKind completion){
      stop();
      if (kind == CatalogObjectKind::Synonym && dialect == Dialect::Oracle) {
        const bool isPublic = o.schema == "PUBLIC";
        if (publicSynonym && *publicSynonym != isPublic) return;
        if (isPublic) {
          if (!qualifier.empty()) return;
          o.schema.clear();
        }
      }
      if (!catalogQualifierMatches(o.database, o.schema)) return;
      const bool qualify=qualifier.empty() && kind!=CatalogObjectKind::Schema && kind!=CatalogObjectKind::Database &&
        !tenantObject && !o.schema.empty() && key(o.schema)!=key(names.schema) && !mysql(dialect);
      const auto label=(qualify?o.schema+".":std::string{})+o.name;
      auto insert=(qualify?spelling(o.schema)+".":std::string{})+spelling(o.name,quotedPrefix);
      add(label,insert,(o.parent.empty()?o.detail:o.parent+" · "+o.detail)+(catalog->current()?"":" · cached"),completion,125,
          std::string::npos, 0, {std::size_t(-1), std::size_t(-1)}, {}, o.comment);
    };
    if(kind==CatalogObjectKind::Table || kind==CatalogObjectKind::View || kind==CatalogObjectKind::MaterializedView) {
      const auto type = kind == CatalogObjectKind::Table ? ObjectKind::Table
          : kind == CatalogObjectKind::View ? ObjectKind::View : ObjectKind::MaterializedView;
      const auto completion = type == ObjectKind::Table ? CompletionKind::Table
          : type == ObjectKind::View ? CompletionKind::View : CompletionKind::MaterializedView;
      std::set<std::string> schemas;
      for (const auto &table : matchingRelations(type, schemas)) {
        CatalogObjectDefinition object{kind, table.database, table.schema, table.name, {}, {}};
        object.comment = table.comment;
        emit(std::move(object), completion);
      }
      return;
    }
    if(kind==CatalogObjectKind::Function || kind==CatalogObjectKind::Procedure) {
      const auto needle = fold(prefix);
      auto list = catalog->matchingRoutines(qualifiedCatalogContext(), kind == CatalogObjectKind::Procedure,
                                            options.maxCatalogEntries + 1,
          [&](const auto &database, const auto &schema, const auto &package, const auto &name) {
            stop();
            return package.empty() && catalogQualifierMatches(database, schema) &&
                   nameMatch(catalogLabel(schema, name), needle, false).has_value();
          });
      result.truncated|=list.size()>options.maxCatalogEntries;
      for(std::size_t i=0;i<std::min(list.size(),options.maxCatalogEntries);++i) {
        const auto &r = list[i];
        if (tableValued && (r.kind == RoutineKind::TableFunction) != *tableValued) continue;
        CatalogObjectDefinition object{kind, r.database, r.schema, r.name, {},
            std::to_string(r.minArguments) + "…" + std::to_string(r.maxArguments) + " arguments"};
        object.comment = r.comment;
        emit(std::move(object), kind == CatalogObjectKind::Function ? CompletionKind::Function : CompletionKind::Procedure);
      }
      return;
    }
    static const std::map<CatalogObjectKind,CompletionKind> kinds={
      {CatalogObjectKind::Database,CompletionKind::Database},{CatalogObjectKind::Schema,CompletionKind::Schema},
      {CatalogObjectKind::Index,CompletionKind::Index},{CatalogObjectKind::Sequence,CompletionKind::Sequence},
      {CatalogObjectKind::Trigger,CompletionKind::Trigger},{CatalogObjectKind::Type,CompletionKind::Type},
      {CatalogObjectKind::Synonym,CompletionKind::Synonym},{CatalogObjectKind::Package,CompletionKind::Package},
      {CatalogObjectKind::Event,CompletionKind::Event},{CatalogObjectKind::Role,CompletionKind::Keyword},
      {CatalogObjectKind::TableGroup,CompletionKind::TableGroup},
      {CatalogObjectKind::Publication,CompletionKind::Keyword},{CatalogObjectKind::Subscription,CompletionKind::Keyword},
      {CatalogObjectKind::ChangeStream,CompletionKind::Keyword},
      {CatalogObjectKind::Projection,CompletionKind::Table}};
    auto found=kinds.find(kind);if(found==kinds.end())return;
    auto lookup = qualifiedCatalogContext();
    if (dialect == Dialect::Trino && kind == CatalogObjectKind::Database) lookup.database.clear();
    auto list=catalog->listObjects(lookup,kind,options.maxCatalogEntries+1);
    result.truncated|=list.size()>options.maxCatalogEntries;
    for(std::size_t i=0;i<std::min(list.size(),options.maxCatalogEntries);++i)emit(list[i],found->second);
  }
  void oracleSequenceValues() {
    if (!catalog || dialect != Dialect::Oracle || options.language.extension != SqlExtension::None ||
        parameterPrefix || qualifier.size() > 2 || (!expressionSlot && !routineSite.scalarVariable)) return;
    if (cursorQuery && cursorQuery->kind == StatementKind::Select) {
      const auto &query = *cursorQuery;
      const auto at = routineQueryContext ? result.replacement.begin : result.replacement.begin - base;
      if (query.distinct || query.setOperation || query.groupByAll || !query.groupBy.empty() ||
          !query.groupingSets.empty() || !query.orderBy.empty() || query.limitSyntax != LimitSyntax::None ||
          std::none_of(query.projections.begin(), query.projections.end(), [&](const auto &projection) {
            const auto range = query.expressions.at(projection.expression).origin;
            return range.begin <= at && at <= range.end;
          })) return;
    }
    const auto sequenceNames = catalog->listObjects(names, CatalogObjectKind::Sequence, options.maxCatalogEntries + 1);
    result.truncated |= sequenceNames.size() > options.maxCatalogEntries;
    for (std::size_t i = 0; i < std::min(sequenceNames.size(), options.maxCatalogEntries); ++i) {
      stop();
      const auto &sequence = sequenceNames[i];
      const std::string detail = sequence.schema.empty() ? "Oracle sequence" : "Oracle sequence · " + sequence.schema;
      const bool inCurrentSchema = sequence.schema.empty() || sequence.schema == names.schema;
      if ((qualifier.size() == 1 && qualifier.front() == sequence.name && inCurrentSchema) ||
          (qualifier.size() == 2 && qualifier.front() == sequence.schema && qualifier.back() == sequence.name)) {
        for (const std::string member : {"NEXTVAL", "CURRVAL"}) {
          const auto shadowed = [&](const auto &relation) {
            const bool matching = qualifier.size() == 1 ? qualifier.front() == relation.alias :
                relation.table.alias.empty() && qualifier == relation.table.name;
            if (!matching) return false;
            const auto table = definition(relation);
            return !table || !table->complete || std::any_of(table->columns.begin(), table->columns.end(),
                [&](const auto &column) { return column.name == member; });
          };
          if (!std::any_of(visible.begin(), visible.end(), shadowed))
            add(member, spelling(member, quotedPrefix), detail, CompletionKind::Sequence, 133);
        }
      } else if (qualifier.empty() || (qualifier.size() == 1 && qualifier.front() == sequence.schema)) {
        const bool qualify = qualifier.empty() && !inCurrentSchema;
        const auto label = qualify ? sequence.schema + "." + sequence.name : sequence.name;
        const auto insert = qualify ? spelling(sequence.schema) + "." + spelling(sequence.name, quotedPrefix)
                                    : spelling(sequence.name, quotedPrefix);
        add(label, insert + ".", detail, CompletionKind::Sequence, 121);
      }
    }
  }
  enum class Invocation { Expression, Procedure, RowSource, ExecuteScalar, TriggerFunction, EventTriggerFunction };
  bool oracleCollectionMembers(Invocation site) {
    if (dialect != Dialect::Oracle || options.language.extension != SqlExtension::None ||
        !routineHeader || parameterPrefix || qualifier.empty() || qualifier.size() > 2 ||
        (site != Invocation::Expression && site != Invocation::Procedure) ||
        (routineQueryContext && routineQueryContext->environment == SemanticEnvironment::Sql)) return false;
    const bool procedure = site == Invocation::Procedure;
    for (auto scope = visibleRoutineScope(); scope; scope = routine.ast.scopes[scope].parent) {
      for (const auto id : routine.ast.scopes[scope].symbols) {
        stop();
        const auto &symbol = routine.ast.symbols[id];
        if (key(symbol.name) != key(qualifier.back()) || !routineSymbolVisible(symbol, cursor) ||
            !sqlRoutineSymbolVisible(routine.ast, symbol) ||
            (qualifier.size() == 2 && key(routineSymbolLabel(routine.ast, symbol)) != key(qualifier.front())))
          continue;
        const auto *base = &symbol;
        while (!base->oracleCollectionType && base->typeSource && base->typeSourceFields.empty())
          base = &routine.ast.symbols.at(base->typeSource);
        auto kind = OracleCollectionKind::Varray;
        if (base->oracleCollectionType) {
          const auto &type = routine.ast.oracleCollectionTypes.at(base->oracleCollectionType);
          kind = type.index ? OracleCollectionKind::AssociativeArray :
                  type.varrayLimit ? OracleCollectionKind::Varray : OracleCollectionKind::NestedTable;
        } else if (!oracleSystemVarray(base->type.name)) {
          return false;
        }
        if (procedure && !routineSymbolWritable({dialect, options.language.extension}, symbol)) return true;
        const auto end = skipHorizontal(result.replacement.end);
        const bool opened = end < source.size() && source[end] == '(';
        for (const auto &method : oracleCollectionMethods) {
          if (method.procedure() != procedure || !method.maxArguments(kind)) continue;
          const std::string name(method.name);
          const auto insert = spelling(name, quotedPrefix);
          const bool arguments = method.minimum && !opened;
          add(name, arguments ? insert + "()" : insert, "PL/SQL collection method",
              procedure ? CompletionKind::Procedure : CompletionKind::Function, 154,
              arguments ? insert.size() + 1 : insert.size());
        }
        return true;
      }
    }
    return false;
  }
  void functions(Invocation site = Invocation::Expression) {
    if (oracleCollectionMembers(site)) return;
    const bool tableValued = site == Invocation::RowSource;
    const bool procedure = site == Invocation::Procedure || (tableValued && dialect == Dialect::Firebird);
    const bool trigger = site == Invocation::TriggerFunction;
    const bool eventTrigger = site == Invocation::EventTriggerFunction;
    const bool bareCall = (procedure && dialect == Dialect::SQLServer) || site == Invocation::ExecuteScalar;
    if (dialect == Dialect::Teradata && site == Invocation::Expression && qualifier.empty() &&
        !quotedPrefix && cursorQuery && cursorQuery->teradataSample)
      add("SAMPLEID", "SAMPLEID", "Teradata sample number", CompletionKind::Keyword, 136);
    if (dialect == Dialect::Trino && site == Invocation::Expression && qualifier.empty() && !quotedPrefix) {
      add("CURRENT_PATH", "CURRENT_PATH", "current SQL path", CompletionKind::Function, 90);
      if (featureStatus(dialect, options.language, SqlFeature::TrinoCurrentNamespace) == FeatureStatus::Available) {
        add("CURRENT_CATALOG", "CURRENT_CATALOG", "current catalog", CompletionKind::Function, 90);
        add("CURRENT_SCHEMA", "CURRENT_SCHEMA", "current schema", CompletionKind::Function, 90);
      }
    }
    if (postgresMergeReturning && !procedure && !tableValued && qualifier.empty() && !quotedPrefix) {
      const auto end = skipHorizontal(result.replacement.end);
      add("MERGE_ACTION", end < source.size() && source[end] == '(' ? "MERGE_ACTION" : "MERGE_ACTION()",
          "write action for this row", CompletionKind::Function, 135);
    }
    auto call = [&](const std::string &label, const std::string &name,
                    const std::string &detail, CompletionKind kind,
                    int priority, std::string_view comment = {}) {
      auto end = result.replacement.end;
      while (end < source.size() && (source[end] == ' ' || source[end] == '\t'))
        ++end;
      const bool parentheses = bareCall || (end < source.size() && source[end] == '(');
      add(label, name + (parentheses ? "" : "()"), detail, kind, priority,
          parentheses ? name.size() : name.size() + 1, 0, {std::size_t(-1), std::size_t(-1)}, {}, comment);
    };
    if (nameSite.mysqlIndexExpression) {
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        for (const auto *name : {"JSON_DEPTH", "JSON_LENGTH"})
          call(name, name, "expression index function", CompletionKind::Function, 120);
        if (dialect != Dialect::TiDB)
          for (const auto *name : {"ABS", "LOWER", "TRIM"})
            call(name, name, "expression index function", CompletionKind::Function, 120);
      }
      return;
    }
    if (site == Invocation::Expression && qualifier.empty() && !quotedPrefix && !parameterPrefix &&
        nameSite.mySqlFullText != MySqlFullTextCompletion::Term &&
        hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlFullTextSearch)) {
      const auto end = skipHorizontal(result.replacement.end);
      const bool opened = end < source.size() && source[end] == '(';
      add("MATCH", opened ? "MATCH" : "MATCH() AGAINST ('')", "full-text relevance",
          CompletionKind::Function, 145, opened ? 5 : 6);
    }
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension) &&
        options.language.postgresAtLeast(17) && site == Invocation::Expression &&
        qualifier.empty() && !quotedPrefix)
      for (const auto *name : {"JSON_EXISTS", "JSON_VALUE", "JSON_QUERY"})
        call(name, name, "PostgreSQL SQL/JSON", CompletionKind::Function, 120);
    if (options.language.extension == SqlExtension::DuckDb && site == Invocation::Expression &&
        qualifier.empty() && !parameterPrefix && !quotedPrefix) {
      const auto end = skipHorizontal(result.replacement.end);
      const bool opened = end < source.size() && source[end] == '(';
      for (const std::string function : {"list_transform", "list_filter", "list_reduce"}) {
        const std::string placeholder = function == "list_reduce" ? "lambda acc, x: " : "lambda x: ";
        const auto snippet = function + "(list, " + placeholder + ")";
        add(function, opened ? function : snippet, "DuckDB higher-order list function", CompletionKind::Function,
            116, function.size() + (opened ? 0 : 1), opened ? 0 : 4);
      }
    }
    if (options.language.extension == SqlExtension::DuckDb && site == Invocation::Expression &&
        qualifier.empty() && !quotedPrefix)
      call("COLUMNS", "COLUMNS", "DuckDB column selection", CompletionKind::Function, 120);
    if (options.language.extension == SqlExtension::StarRocks && site == Invocation::Expression &&
        !before.empty() && wordAt(before, before.size() - 1, "QUALIFY") &&
        qualifier.empty() && !quotedPrefix) {
      for (const auto *name : {"ROW_NUMBER", "RANK", "DENSE_RANK"}) {
        const auto end = skipHorizontal(result.replacement.end);
        const bool parentheses = end < source.size() && source[end] == '(';
        const std::string insertion = parentheses ? name : std::string(name) + "()";
        add(name, insertion, "StarRocks ranking function", CompletionKind::Function, 155, insertion.size());
      }
    }
    const auto routinePrefix = [&](const std::string &database, const std::string &schema,
                                   const std::string &package) -> std::optional<std::vector<std::string>> {
      if (package.empty()) {
        if (!catalogQualifierMatches(database, schema)) return {};
        const bool qualify = qualifier.empty() && !schema.empty() &&
            ((dialect == Dialect::SQLServer && !procedure) || dialect == Dialect::Db2 ||
             key(schema) != key(names.schema)) &&
            !mysql(dialect);
        return qualify ? std::vector<std::string>{schema} : std::vector<std::string>{};
      }
      if (dialect == Dialect::Firebird && database == names.database) {
        if (qualifier.empty()) return std::vector<std::string>{package};
        if (qualifier.size() == 1 && key(qualifier.front()) == key(package)) return std::vector<std::string>{};
        return {};
      }
      if (dialect != Dialect::Oracle || database != names.database) return {};
      if (qualifier.empty()) {
        if (!schema.empty() && key(schema) != key(names.schema)) return std::vector<std::string>{schema, package};
        return std::vector<std::string>{package};
      }
      if (qualifier.size() == 1) {
        if (key(qualifier.front()) == key(schema)) return std::vector<std::string>{package};
        if (key(qualifier.front()) == key(package) &&
            (names.schema.empty() || key(schema) == key(names.schema))) return std::vector<std::string>{};
      } else if (qualifier.size() == 2 && key(qualifier[0]) == key(schema) &&
                 key(qualifier[1]) == key(package)) {
        return std::vector<std::string>{};
      }
      return {};
    };
    const bool indexExpression = indexExpressionList ||
        (cursorQuery && cursorQuery->kind == StatementKind::Create &&
         cursorQuery->ddl && cursorQuery->ddl->object == ObjectKind::Index &&
         dialect == Dialect::PostgreSQL);
    const auto emit = [&](const RoutineDefinition &r, std::string_view category) {
      if (r.procedure != procedure || trigger != (r.kind == RoutineKind::TriggerFunction) ||
          eventTrigger != (r.kind == RoutineKind::EventTriggerFunction)) return;
      if (tableValued && dialect == Dialect::Firebird && r.kind != RoutineKind::TableFunction) return;
      if (r.proceduralScope) {
        const bool scoped = qualifier.size() == 1 && r.proceduralLabel == qualifier.front();
        if (r.oracleRecordType && !options.language.oracleAtLeast(18)) return;
        if (scoped || (qualifier.empty() && r.proceduralUnqualified))
          call(r.name, spelling(r.name, quotedPrefix), r.oracleRecordType
                   ? "PL/SQL record constructor" : "local PL/SQL subprogram",
               r.procedure ? CompletionKind::Procedure : CompletionKind::Function, 152);
        return;
      }
      if (indexExpression &&
          (r.kind == RoutineKind::Aggregate || r.kind == RoutineKind::Window ||
           r.kind == RoutineKind::TableFunction || r.volatility == FunctionVolatility::Stable ||
           r.volatility == FunctionVolatility::Volatile)) return;
      if (dialect == Dialect::SQLServer && !procedure &&
          (r.kind == RoutineKind::TableFunction) != tableValued) return;
      if (dialect == Dialect::Oracle && !procedure) {
        if (r.oracleSqlMacro) {
          if (featureStatus(dialect, options.language, oracleMacroFeature(*r.oracleSqlMacro)) != FeatureStatus::Available)
            return;
          const bool procedural = routineQueryContext &&
              routineQueryContext->environment != SemanticEnvironment::Sql;
          if (!procedural && (*r.oracleSqlMacro == OracleSqlMacroKind::Table) != tableValued)
            return;
        } else if (tableValued && r.kind != RoutineKind::TableFunction) {
          return;
        }
      }
      if (site == Invocation::ExecuteScalar && r.kind != RoutineKind::Scalar &&
          r.kind != RoutineKind::Unknown) return;
      if (tableValued && dialect == Dialect::PostgreSQL &&
          (r.kind == RoutineKind::Aggregate || r.kind == RoutineKind::Window)) return;
      if (!procedure && dialect == Dialect::PostgreSQL && r.schema == "pg_catalog") {
        const auto name = fold(r.name);
        if (name == "MODE" || name == "PERCENTILE_DISC" || name == "PERCENTILE_CONT") return;
      }
      const auto scope = routinePrefix(r.database, r.schema, r.packageName);
      if (!scope) return;
      std::string label, insertion;
      for (const auto &part : *scope) {
        label += part + ".";
        insertion += spelling(part) + ".";
      }
      if (!r.packageName.empty() && !scope->empty())
        add(label.substr(0, label.size() - 1), insertion, dialect == Dialect::Firebird ? "Firebird package" : "Oracle package",
            CompletionKind::Package, 115);
      const bool onDb2Path = dialect == Dialect::Db2 && names.db2RoutinePath &&
          db2PathContains(*names.db2RoutinePath, r.schema);
      const auto name = insertion + spelling(r.name, quotedPrefix);
      const auto detail = std::to_string(r.minArguments) + ".." + (r.variadic ? "*" : std::to_string(r.maxArguments)) +
          " args" + std::string(category) + (onDb2Path ? " · SQL path" : "");
      if (dialect == Dialect::Firebird && procedure && r.minArguments == 0)
        add(label + r.name, name, detail, CompletionKind::Procedure, 100,
            std::string::npos, 0, {std::size_t(-1), std::size_t(-1)}, {}, r.comment);
      else
        call(label + r.name, name, detail, procedure ? CompletionKind::Procedure : CompletionKind::Function,
             onDb2Path ? 125 : 100, r.comment);
    };
    const bool handlerRead = nameSite.mysqlHandlerExpression ||
        (cursorQuery && cursorQuery->mysqlHandler &&
            cursorQuery->mysqlHandler->action == MySqlHandlerAction::Read);
    const bool eventSchedule = routine.ast.mysqlEvent &&
        std::any_of(routine.ast.nodes.begin(), routine.ast.nodes.end(), [&](const auto &node) {
          return node.kind == ProceduralKind::EventScheduleExpression &&
                 node.expression.begin <= result.replacement.begin &&
                 result.replacement.begin < node.expression.end;
        });
    const bool oracleProceduralCall = dialect == Dialect::Oracle && routineHeader &&
        (routineSite.oracleProcedureName || routineSite.oracleScalarInitializer ||
         (routineQueryContext && routineQueryContext->environment != SemanticEnvironment::Sql));
    const bool standardQualifier = (qualifier.size() == 1 && qualifier.front() == "STANDARD") ||
        (qualifier.size() == 2 && qualifier.front() == "SYS" && qualifier.back() == "STANDARD");
    if (oracleProceduralCall && options.language.extension == SqlExtension::None &&
        site == Invocation::Expression && !parameterPrefix && !quotedPrefix && (qualifier.empty() || standardQualifier)) {
      for (const std::string builtin : {"SQLCODE", "SQLERRM"}) {
        const auto shadowed = qualifier.empty() && routineQueryContext &&
            (std::any_of(routineQueryContext->localSymbols().begin(), routineQueryContext->localSymbols().end(),
                         [&](const auto &symbol) { return symbol.name.size() == 1 && symbol.name.front() == builtin; }) ||
             std::any_of(routineQueryContext->routines.begin(), routineQueryContext->routines.end(),
                         [&](const auto &routine) {
                           return routine.proceduralScope && routine.proceduralUnqualified && routine.name == builtin;
                         }));
        if (shadowed) continue;
        if (builtin == "SQLCODE")
          add(builtin, builtin, "current PL/SQL error code", CompletionKind::Function, 140);
        else
          call(builtin, builtin, "message for a PL/SQL error code", CompletionKind::Function, 140);
      }
    }
    if (!eventSchedule && !handlerRead && routineQueryContext)
      for (const auto &r : routineQueryContext->routines)
        if (!r.name.empty() && (!r.proceduralScope || oracleProceduralCall)) emit(r, " · current routine");
    if (oracleProceduralCall && !routineQueryContext)
      forEachOracleLocalCallable(routine.ast, visibleRoutineScope(), cursor,
          [&](auto kind, auto id, bool unqualified) {
        stop();
        auto signature = kind == OracleLocalCallable::Subprogram
            ? oracleLocalSignature(routine.ast, routine.ast.oracleSubprograms[id])
            : kind == OracleLocalCallable::RecordConstructor ? oracleRecordSignature(routine.ast, id)
                                                             : oracleCollectionSignature(routine.ast, id);
        signature.proceduralUnqualified = unqualified;
        emit(signature, {});
      });
    if (!eventSchedule && !handlerRead && catalog) {
      const auto wanted=fold(prefix);
      const auto matches = [&](const std::string &database, const std::string &schema,
                               const std::string &package, const std::string &routine) -> std::optional<int> {
        stop();
        const auto scope = routinePrefix(database, schema, package);
        if (!scope) return {};
        // Existing exact lookups include schema in the non-package display name.
        if (package.empty()) return nameMatch(catalogLabel(schema, routine), wanted, false);
        std::string label;
        for (const auto &part : *scope) label += part + ".";
        if (const auto direct = nameMatch(label + routine, wanted, false)) return direct;
        if (!scope->empty()) return nameMatch(label.substr(0, label.size() - 1), wanted, false);
        return {};
      };
      const auto lookup = qualifiedCatalogContext();
      auto listing = prefix.empty() && qualifier.empty()
          ? catalog->listRoutines(lookup, procedure, options.maxCatalogEntries + 1)
          : catalog->matchingRoutines(lookup, procedure, options.maxCatalogEntries + 1,
              [&](const auto &database, const auto &schema, const auto &package, const auto &routine) {
                return matches(database, schema, package, routine).has_value();
              });
      if (listing.size() > options.maxCatalogEntries) {
        listing.resize(options.maxCatalogEntries);
        result.truncated = true;
        if (!wanted.empty()) {
          auto exact = catalog->matchingRoutines(lookup, procedure, options.maxItems,
              [&](const auto &database, const auto &schema, const auto &package, const auto &routine) {
                return matches(database, schema, package, routine) == 20;
              });
          listing.insert(listing.end(),std::make_move_iterator(exact.begin()),
                                       std::make_move_iterator(exact.end()));
        }
      }
      for (const auto &r : listing) emit(r, catalog->current() ? "" : " · cached");
    }
    if (tableValued) {
      if (dialect == Dialect::PostgreSQL && !procedure &&
          (qualifier.empty() || (qualifier.size() == 1 && qualifier.front() == "pg_catalog")))
        for (const auto &builtin : builtinOperators({dialect, options.language.extension})) {
          if (!builtin.nativeTableResult) continue;
          const auto name = spelling(canonicalIdentifier(dialect, builtin.name, false), quotedPrefix);
          call(builtin.name, name, "native function returning named fields", CompletionKind::Function, 120);
        }
      if (dialect == Dialect::Oracle && qualifier.empty() && !quotedPrefix)
        call("TABLE", "TABLE", "Oracle collection row source", CompletionKind::Function, 120);
      if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension) &&
          options.language.postgresAtLeast(17) && qualifier.empty() && !quotedPrefix)
        call("JSON_TABLE", "JSON_TABLE", "PostgreSQL SQL/JSON row source", CompletionKind::Function, 120);
      if (dialect == Dialect::SQLServer && qualifier.empty() && !quotedPrefix)
        for (const auto kind : {SqlServerRowFunction::OpenJson, SqlServerRowFunction::StringSplit,
                                SqlServerRowFunction::GenerateSeries, SqlServerRowFunction::ContainsTable,
                                SqlServerRowFunction::FreeTextTable}) {
          if (kind == SqlServerRowFunction::GenerateSeries &&
              featureStatus(dialect, options.language, SqlFeature::SqlServerGenerateSeries) != FeatureStatus::Available)
            continue;
          const std::string name(sqlServerRowFunctionName(kind));
          call(name, name, "SQL Server table-valued function", CompletionKind::Function, 115);
        }
      return;
    }
    const bool nativeScope=dialect==Dialect::PostgreSQL && qualifier.size()==1 && qualifier.front()=="pg_catalog";
    if (procedure || site == Invocation::ExecuteScalar || (!qualifier.empty() && !nativeScope)) return;
    const bool historicalTransaction = cockroachTransactionTimestampSite();
    for (const auto &builtin:builtinOperators({dialect, options.language.extension})) {
      if (historicalTransaction && (builtin.name == "WITH_MIN_TIMESTAMP" || builtin.name == "WITH_MAX_STALENESS"))
        continue;
      if (dialect == Dialect::PostgreSQL && builtin.name == "RANDOM_NORMAL" &&
          (!usesCoreSqlGrammar(options.language.extension) || !options.language.postgresAtLeast(16))) continue;
      if (dialect == Dialect::SQLServer) {
        if (builtin.name == "STRING_AGG" && (quotedPrefix ||
            featureStatus(dialect, options.language, SqlFeature::SqlServerStringAgg) != FeatureStatus::Available))
          continue;
        const auto json = sqlServerJsonSyntax(builtin.name);
        if (json && featureStatus(dialect, options.language, json->feature) != FeatureStatus::Available)
          continue;
        if ((sqlServerApproxPercentile(builtin.name) && (quotedPrefix ||
             featureStatus(dialect, options.language, SqlFeature::SqlServerApproxPercentiles) != FeatureStatus::Available)) ||
            (sqlServerExactPercentile(builtin.name) && (quotedPrefix ||
             featureStatus(dialect, options.language, SqlFeature::SqlServerExactPercentiles) != FeatureStatus::Available)))
          continue;
      }
      if (dialect == Dialect::MySQL && builtin.name == "JSON_VALUE" && !options.language.mySqlAtLeast(8, 0, 21))
        continue;
      if (dialect == Dialect::SQLServer && (builtin.name == "CONTAINS" || builtin.name == "FREETEXT")) {
        auto i = before.size();
        while (i && isSymbol(before[i - 1], "(")) --i;
        const bool condition = i && (wordAt(before, i - 1, "WHERE") || wordAt(before, i - 1, "HAVING") ||
            wordAt(before, i - 1, "ON") || wordAt(before, i - 1, "WHEN") ||
            wordAt(before, i - 1, "AND") || wordAt(before, i - 1, "OR") || wordAt(before, i - 1, "NOT"));
        if (condition && site == Invocation::Expression && qualifier.empty() && !quotedPrefix)
          call(builtin.name, builtin.name, "SQL Server full-text predicate", CompletionKind::Function, 125);
        continue;
      }
      if (handlerRead && builtin.kind != RoutineKind::Scalar) continue;
      if (trigger != (builtin.kind == RoutineKind::TriggerFunction) ||
          eventTrigger != (builtin.kind == RoutineKind::EventTriggerFunction)) continue;
      if (indexExpression &&
          (builtin.kind != RoutineKind::Scalar || builtin.volatility == FunctionVolatility::Stable ||
           builtin.volatility == FunctionVolatility::Volatile)) continue;
      if (builtin.requiresWithinGroup) {
        const auto end=skipHorizontal(result.replacement.end);
        const auto name=spelling(canonicalIdentifier(dialect,builtin.name,false),quotedPrefix);
        const bool mode=builtin.name=="MODE";
        const auto lead=name+(mode?"(":"(0.5")+") WITHIN GROUP (ORDER BY ";
        const bool opened=end<source.size() && source[end]=='(';
        const bool analytic = dialect == Dialect::SQLServer && sqlServerExactPercentile(builtin.name);
        add(builtin.name,opened ? name : lead + (analytic ? ") OVER ()" : ")"),
            analytic ? "SQL Server analytic percentile" :
            dialect == Dialect::SQLServer ? "SQL Server approximate percentile" : "PostgreSQL ordered-set aggregate",
            CompletionKind::Function,110,opened?name.size():mode?lead.size():name.size()+1,
            !opened && !mode?3:0);
      } else if (qualifier.empty() || builtin.nativeProfile != SqlExtension::None) {
        static const std::set<std::string> valueKeywords{
            "CURRENT_DATE","CURRENT_TIME","CURRENT_TIMESTAMP","CURRENT_USER","SESSION_USER","SYSTEM_USER",
            "CURRENT_CATALOG","CURRENT_ROLE","CURRENT_SCHEMA","USER","LOCALTIME","LOCALTIMESTAMP","SYSDATE","SYSTIMESTAMP",
            "SESSIONTIMEZONE","DBTIMEZONE"};
        const bool bare=valueKeywords.count(builtin.name) &&
            (!mysql(dialect) || builtin.name!="SYSDATE");
        if (bare)
          add(builtin.name,builtin.name,"SQL value keyword",CompletionKind::Function,60);
        else {
          const auto profile = builtin.nativeProfile == SqlExtension::None ? dialectName(dialect) :
              dialectProfileName({dialect, builtin.nativeProfile});
          call(builtin.name, builtin.name, "built-in · " + std::string(profile) + " · " + routineKindName(builtin.kind),
               CompletionKind::Function, 60);
        }
      }
    }
  }

  void keywords() {
    if (sqlServerOutput || (expect == Expect::Relation && nameSite.kind == NameCompletionKind::LockRelation))
      return;
    if (expect == Expect::CursorName || expect == Expect::ScalarVariable ||
        expect == Expect::CursorUpdateColumn)
      return;
    if (expect == Expect::VariableTarget) {
      for (const auto &word:keywordChoices)
        add(word,word,"clause keyword",CompletionKind::Keyword,150);
      if (dialect == Dialect::PostgreSQL && !before.empty() && fold(before.back().value) == "INTO")
        add("STRICT", "STRICT", "exactly one result row", CompletionKind::Keyword, 110);
      return;
    }
    if(expect==Expect::FixedKeywords || expect==Expect::SelectContinuation) {
      int priority=150;
      for(const auto &word:keywordChoices) {
        add(word,word,"clause keyword",CompletionKind::Keyword,priority);
        if(expect==Expect::SelectContinuation) --priority;
      }
      return;
    }
    if (expect==Expect::InspectionKeyword) {
      for (const auto &word : inspectionWords) add(word,word,"inspection keyword",CompletionKind::Keyword,130);
      return;
    }
    if(expect==Expect::ExecuteModule || expect==Expect::TriggerFunction || expect==Expect::CatalogObject || expect==Expect::ObjectDeclaration || expect==Expect::WriteColumn || expect==Expect::ReferenceColumn || expect==Expect::ColumnList || expect==Expect::JoinColumn || expect==Expect::OutputColumn)return;
    if (!qualifier.empty() || parameterPrefix || quotedPrefix)
      return;
    const auto &version = options.language.nativeProductVersion;
    if (dialect == Dialect::HsqlDb && expect == Expect::Expression && (!version || version->couldMeet(2, 5)))
      add("PERIOD", "PERIOD", "HyperSQL period predicate", CompletionKind::Keyword, 125);
    std::vector<std::string> words = {
        "SELECT",      "FROM",       "WHERE",      "JOIN",        "LEFT JOIN",
        "RIGHT JOIN",  "INNER JOIN", "CROSS JOIN", "ON",          "AS",
        "GROUP BY",    "HAVING",     "ORDER BY",   "ASC",         "DESC",
        "AND",         "OR",         "NOT",        "NULL",        "IS NULL",
        "IS NOT NULL", "IN",         "EXISTS",     "BETWEEN",     "LIKE",
        "DISTINCT",    "UNION",      "UNION ALL",  "WITH",        "CASE",
        "WHEN",        "THEN",       "ELSE",       "END",         "INSERT INTO",
        "VALUES",      "UPDATE",     "SET",        "DELETE FROM", "CREATE",
        "ALTER",       "DROP",       "TABLE",      "VIEW",        "INDEX",
        "FUNCTION",    "PROCEDURE",  "TRIGGER",    "PRIMARY KEY", "FOREIGN KEY",
        "REFERENCES",  "CHECK",      "UNIQUE",     "NOT NULL",    "DEFAULT",
        "BEGIN",       "RETURN",     "DECLARE",    "IF",          "WHILE",
        "COMMIT",      "ROLLBACK"};
    if (routineSite.mysqlAssignmentDefault == RoutineCompletionSite::AssignmentDefault::Unavailable)
      words.erase(std::remove(words.begin(), words.end(), "DEFAULT"), words.end());
    if (cursorQuery && cursorQuery->kind == StatementKind::Select && !prefix.empty()) {
      const auto oracleModern = featureStatus(dialect, options.language, SqlFeature::OracleModernSetOperators);
      const bool mysqlSupportsSet =
          featureStatus(dialect, options.language, SqlFeature::MySqlIntersectExcept) != FeatureStatus::RequiresNewerVersion;
      if (mysqlSupportsSet) {
        words.emplace_back("INTERSECT");
        if (dialect != Dialect::Oracle || oracleModern == FeatureStatus::Available) words.emplace_back("EXCEPT");
      }
      if (dialect == Dialect::Oracle || dialect == Dialect::OceanBase || dialect == Dialect::H2)
        words.emplace_back("MINUS");
    }
    if (mysql(dialect) || dialect == Dialect::PostgreSQL ||
        dialect == Dialect::SQLite || dialect == Dialect::H2) {
      words.push_back("LIMIT");
      words.push_back("OFFSET");
    }
    if (dialect == Dialect::PostgreSQL)
      for (auto w : {"RETURNING", "ON CONFLICT", "MATERIALIZED VIEW", "LATERAL",
                     "ILIKE", "NOT ILIKE", "IS DISTINCT FROM",
                     "IS NOT DISTINCT FROM", "LANGUAGE plpgsql", "ELSIF"})
        words.push_back(w);
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension))
      words.insert(words.end(), {"SIMILAR TO", "NOT SIMILAR TO"});
    if (mysql(dialect) && options.language.extension == SqlExtension::None && expect == Expect::Expression &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix && !prefix.empty() && prefix.front() == '_') {
      const auto next = nextCompletionToken();
      const bool literalFollows = next != tokens.end() &&
          (next->kind == TokenKind::String || next->kind == TokenKind::BinaryLiteral);
      for (const auto charset : mySqlLiteralCharsets) {
        const std::string introducer = "_" + std::string(charset);
        add(introducer, literalFollows ? introducer : introducer + "''", "character-set introducer", CompletionKind::Keyword,
            130, introducer.size() + (literalFollows ? 0 : 1));
      }
    }
    if (dialect==Dialect::PostgreSQL && expect==Expect::Expression)
      add("ARRAY","ARRAY[","array constructor",CompletionKind::Keyword,95);
    if ((dialect == Dialect::MySQL || dialect == Dialect::MariaDB) && !routineHeader &&
        expect == Expect::Statement) {
      add("LOCK TABLES", "LOCK TABLES ", "acquire session table locks", CompletionKind::Keyword, 125);
      add("UNLOCK TABLES", "UNLOCK TABLES;", "release session table locks", CompletionKind::Keyword, 125);
      add("HANDLER", "HANDLER ", "open, read or close a table handler in this session", CompletionKind::Keyword, 125);
    }
    if (dialect == Dialect::PostgreSQL && routineHeader && expect == Expect::Statement) {
      add("FOREACH", "FOREACH ", "iterate over an array in PL/pgSQL", CompletionKind::Keyword, 125);
      add("RAISE", "RAISE ", "report a message or error in PL/pgSQL", CompletionKind::Keyword, 125);
      add("ASSERT", "ASSERT ", "check a PL/pgSQL condition", CompletionKind::Keyword, 125);
    }
    if (dialect == Dialect::Oracle)
      for (auto w :
           {"DUAL", "CONNECT BY", "START WITH", "ROWNUM",
            "ELSIF", "EXCEPTION", "LOOP", "AUTHID CURRENT_USER"})
        words.push_back(w);
    if (dialect == Dialect::Oracle && options.language.extension == SqlExtension::None &&
        routineHeader && expect == Expect::Statement)
      add("FORALL", "FORALL ", "bulk PL/SQL statement", CompletionKind::Keyword, 130);
    if ((dialect == Dialect::Oracle || dialect == Dialect::Exasol) && expect == Expect::Expression) {
      const auto trailing = [&](std::size_t offset, std::string_view word) {
        return before.size() > offset && before[before.size() - offset - 1].kind == TokenKind::Word &&
               fold(before[before.size() - offset - 1].value) == word;
      };
      const bool connectStart = trailing(0, "BY") && trailing(1, "CONNECT");
      if (connectStart) words.insert(words.end(), {"NOCYCLE", "PRIOR", "LEVEL"});
      if (trailing(0, "NOCYCLE") && trailing(1, "BY") && trailing(2, "CONNECT"))
        words.insert(words.end(), {"PRIOR", "LEVEL"});
      if (cursorQuery && cursorQuery->hierarchy && cursorQuery->hierarchy->connectBy) {
        const auto &tree = *cursorQuery->hierarchy;
        const auto inside = [&](SourceRange range) {
          return range.end && result.replacement.begin >= range.begin && result.replacement.begin < range.end;
        };
        words.push_back("LEVEL");
        if (!inside(tree.startWithRange)) words.push_back("PRIOR");
        if (!inside(tree.startWithRange) && !inside(tree.connectByRange)) {
          words.push_back("CONNECT_BY_ROOT");
          words.push_back("CONNECT_BY_ISLEAF");
          if (tree.noCycle) words.push_back("CONNECT_BY_ISCYCLE");
        }
      }
    }
    if (dialect == Dialect::H2) {
      words.insert(words.end(), {"FETCH FIRST", "ILIKE"});
      const auto mode = options.language.extension;
      if (h2MySqlFamilyMode(mode)) {
        words.emplace_back("REPLACE INTO");
        words.emplace_back("INSERT IGNORE INTO");
      }
      if (supportsH2ModeFeature(mode, H2ModeFeature::SelectTop)) words.emplace_back("TOP");
      if (supportsH2ModeFeature(mode, H2ModeFeature::Minus)) words.emplace_back("MINUS");
    }
    if (dialect == Dialect::SQLServer)
      for (auto w : {"TOP", "OUTPUT", "GO", "MERGE", "CROSS APPLY",
                     "OUTER APPLY", "TRY", "CATCH", "EXEC"})
        words.push_back(w);
    if (mysql(dialect))
      for (auto w : {"AUTO_INCREMENT", "ENGINE", "DELIMITER", "ELSEIF", "LEAVE",
                     "LOOP", "CALL"})
        words.push_back(w);
    if(dialect==Dialect::PostgreSQL || dialect==Dialect::Oracle || dialect==Dialect::SQLServer)
      for(auto w:{"GROUPING SETS","ROLLUP","CUBE"})words.push_back(w);
    if(mysql(dialect))words.push_back("WITH ROLLUP");
    if (expect == Expect::Statement) {
      words={"SELECT","INSERT INTO","UPDATE","DELETE FROM","CREATE","ALTER","DROP",
             "WITH","BEGIN","COMMIT","ROLLBACK","TRUNCATE","SET"};
      if (dialect == Dialect::Informix) {
        words.insert(words.end(), {"DATABASE", "CLOSE DATABASE", "BEGIN WORK"});
        if (names.informixDatabaseScope == InformixDatabaseScope::Closed)
          words = {"DATABASE", "CREATE DATABASE", "DROP DATABASE"};
      }
      if (dialect == Dialect::Db2)
        words.insert(words.end(), {"VALUES", "SET SCHEMA", "SET PATH", "SET CURRENT ISOLATION",
                                  "LOCK TABLE", "SET CURRENT LOCK TIMEOUT", "EXPLAIN", "MERGE INTO"});
      if (dialect == Dialect::PostgreSQL || dialect == Dialect::Oracle || dialect == Dialect::SQLServer ||
          dialect == Dialect::MySQL || dialect == Dialect::MariaDB)
        words.insert(words.end(), {"GRANT", "REVOKE"});
      if (dialect == Dialect::Trino) {
        words = {"SELECT", "WITH", "VALUES", "TABLE", "INSERT INTO", "DELETE FROM", "CREATE TABLE", "CREATE VIEW",
                 "ALTER TABLE", "DROP", "EXPLAIN", "SHOW", "DESCRIBE", "USE", "SET SESSION", "RESET SESSION", "SET PATH", "SET ROLE",
                 "PREPARE", "EXECUTE", "DEALLOCATE PREPARE", "CREATE MATERIALIZED VIEW",
                 "REFRESH MATERIALIZED VIEW", "DROP MATERIALIZED VIEW"};
        if (options.language.extension != SqlExtension::PrestoSql) words.insert(words.end(), {"UPDATE", "MERGE INTO"});
        if (featureStatus(dialect, options.language, SqlFeature::TrinoRenameMaterializedView) == FeatureStatus::Available)
          words.push_back("ALTER MATERIALIZED VIEW");
        if (featureStatus(dialect, options.language, SqlFeature::TrinoExecuteImmediate) == FeatureStatus::Available)
          words.push_back("EXECUTE IMMEDIATE");
        if (featureStatus(dialect, options.language, SqlFeature::TrinoSetTimeZone) == FeatureStatus::Available)
          words.push_back("SET TIME ZONE");
      }
      if (dialect == Dialect::Firebird) {
        words = {"SELECT", "WITH", "INSERT INTO", "UPDATE", "UPDATE OR INSERT INTO", "DELETE FROM",
                 "CREATE TABLE", "CREATE VIEW", "CREATE INDEX", "CREATE SEQUENCE", "ALTER TABLE",
                 "DROP", "COMMIT", "ROLLBACK", "CREATE FUNCTION", "CREATE PROCEDURE", "EXECUTE BLOCK", "EXECUTE PROCEDURE",
                 "CREATE TRIGGER", "ALTER TRIGGER", "DROP TRIGGER"};
        if (routineHeader) {
          words = {"SELECT", "WITH", "INSERT INTO", "UPDATE", "UPDATE OR INSERT INTO", "DELETE FROM",
                   "MERGE INTO", "BEGIN", "EXIT", "FOR SELECT", "FOR WITH", "WHILE", "IF", "OPEN", "FETCH", "CLOSE",
                   "EXCEPTION", "WHEN", "IN AUTONOMOUS TRANSACTION DO", "EXECUTE PROCEDURE",
                   "EXECUTE STATEMENT", "FOR EXECUTE STATEMENT"};
          if (routine.ast.firebirdModule && !routine.ast.firebirdModule->outputs.empty()) words.push_back("SUSPEND");
        }
        if (featureStatus(dialect, options.language, SqlFeature::FirebirdSessionManagement) == FeatureStatus::Available)
          words.insert(words.end(), {"SET DECFLOAT ROUND", "SET DECFLOAT TRAPS TO", "SET TIME ZONE", "ALTER SESSION RESET"});
      }
      if (dialect == Dialect::SQLServer) words.push_back("DENY");
      if (!routineHeader && (dialect == Dialect::MySQL || dialect == Dialect::MariaDB))
        words.push_back("SIGNAL");
      if (!routineHeader && dialect == Dialect::MySQL) words.push_back("LOAD DATA");
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlDo))
        words.push_back("DO");
      if (mysql(dialect) || dialect == Dialect::SQLite) words.push_back("REPLACE INTO");
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::CockroachUpsert))
        words.push_back("UPSERT INTO");
      if (dialect == Dialect::SQLite)
        for (auto word : {"VACUUM", "ANALYZE", "REINDEX", "PRAGMA"}) words.push_back(word);
      if (dialect == Dialect::Oracle || (dialect == Dialect::PostgreSQL &&
                                       options.language.extension == SqlExtension::None))
        words.push_back("LOCK TABLE");
      if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension))
        words.insert(words.end(), {"CREATE POLICY", "ALTER POLICY", "DROP POLICY"});
      if (dialect!=Dialect::SQLite && dialect!=Dialect::TiDB && dialect!=Dialect::Firebird)
        words.push_back(dialect==Dialect::SQLServer?"EXEC":"CALL");
      if (dialect == Dialect::TiDB)
        words.insert(words.end(), {"ADMIN SHOW DDL", "RECOVER TABLE", "FLASHBACK TABLE", "FLASHBACK DATABASE"});
      if (featureStatus(dialect, options.language, SqlFeature::TiDbIndexAdvisor) == FeatureStatus::Available)
        words.push_back("RECOMMEND INDEX");
      if (dialect == Dialect::H2) words.insert(words.end(), {"MERGE INTO", "EXPLAIN"});
      if (mysql(dialect)) for(auto word:{"DELIMITER","SHOW","DESCRIBE","EXPLAIN"}) words.push_back(word);
      if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension)) {
        words.insert(words.end(), {"EXPLAIN", "LISTEN", "NOTIFY", "UNLISTEN", "REINDEX"});
        if (!routineHeader &&
            featureStatus(dialect, options.language, SqlFeature::PostgresRepack) == FeatureStatus::Available)
          words.push_back("REPACK");
        if (!routineHeader &&
            featureStatus(dialect, options.language, SqlFeature::PostgresWalWait) == FeatureStatus::Available)
          words.push_back("WAIT FOR LSN");
        if (!routineHeader)
          words.insert(words.end(), {"REFRESH MATERIALIZED VIEW", "CREATE EXTENSION", "ALTER EXTENSION", "DROP EXTENSION"});
        if (!routineHeader)
          for (auto word : {"PREPARE", "EXECUTE", "DEALLOCATE", "DECLARE", "FETCH", "MOVE", "CLOSE"})
            words.push_back(word);
      }
      if (dialect == Dialect::MySQL || dialect == Dialect::PostgreSQL || dialect == Dialect::H2)
        words.push_back("TABLE");
      if (dialect == Dialect::MySQL || dialect == Dialect::PostgreSQL ||
          dialect == Dialect::SQLite || dialect == Dialect::H2)
        words.push_back("VALUES");
      if (dialect == Dialect::SQLServer)
        words.insert(words.end(), {"OPEN", "FETCH", "CLOSE", "DEALLOCATE"});
      if (dialect==Dialect::SQLServer || (routineHeader && dialect!=Dialect::Firebird)) words.push_back("DECLARE");
      if (routineHeader) {
        words.push_back("WHILE");
        if (dialect != Dialect::Firebird || routine.ast.function) words.push_back("RETURN");
        if (routine.ast.firebirdModule && !routine.ast.firebirdModule->outputs.empty()) words.push_back("SUSPEND");
        if (routine.ast.firebirdModule) {
          words.push_back("EXIT");
          if (routine.ast.cursors.size() > 1) words.insert(words.end(), {"OPEN", "FETCH", "CLOSE"});
        }
        if (dialect != Dialect::SQLServer && routineSite.statement)
          ifStatementCompletion();
        else
          words.push_back("IF");
        if (routineSite.closingKeyword)
          endRoutineBlockCompletion(*routineSite.closingKeyword, false);
        else
          words.push_back("END");
        if (mysql(dialect)) {
          for (auto word : {"LOOP", "REPEAT", "LEAVE", "ITERATE", "SIGNAL", "RESIGNAL", "GET DIAGNOSTICS"})
            words.push_back(word);
          if (!routine.ast.function && (dialect==Dialect::MySQL || dialect==Dialect::MariaDB))
            for (auto word:{"PREPARE","EXECUTE","DEALLOCATE PREPARE"}) words.push_back(word);
          if (visibleRoutineScope())
            for (auto word : {"OPEN", "FETCH", "CLOSE"}) words.push_back(word);
        }
        else if (dialect == Dialect::PostgreSQL || dialect == Dialect::Oracle)
          for (auto word : {"FOR", "LOOP", "EXIT WHEN", "CONTINUE WHEN"}) words.push_back(word);
        if (dialect == Dialect::Oracle && visibleRoutineScope())
          for (auto word : {"OPEN", "FETCH", "CLOSE"}) words.push_back(word);
        if (dialect == Dialect::PostgreSQL) {
          words.push_back("GET DIAGNOSTICS");
          for (auto word : {"OPEN", "FETCH", "MOVE", "CLOSE"}) words.push_back(word);
        }
      }
    }
    if (expect == Expect::QueryStart) {
      words={"SELECT","WITH"};
      if (dialect == Dialect::MySQL || dialect == Dialect::PostgreSQL || dialect == Dialect::H2)
        words.push_back("TABLE");
      if (dialect == Dialect::MySQL || dialect == Dialect::PostgreSQL ||
          dialect == Dialect::SQLite || dialect == Dialect::H2)
        words.push_back("VALUES");
    }
    if ((expect == Expect::Statement || expect == Expect::QueryStart) &&
        options.language.extension == SqlExtension::DuckDb)
      words.push_back("FROM");
    if (before.size() >= 2 && wordAt(before, before.size() - 2, "GROUP") &&
        wordAt(before, before.size() - 1, "BY")) {
      const auto grouping = featureStatus(dialect, options.language, SqlFeature::PostgresGroupingQuantifier);
      if (grouping == FeatureStatus::Available) {
        add("ALL", "ALL ", "retain duplicate grouping sets", CompletionKind::Keyword, 145);
        add("DISTINCT", "DISTINCT ", "remove duplicate grouping sets", CompletionKind::Keyword, 145);
      } else if (featureStatus(dialect, options.language, SqlFeature::OracleGroupingAll) == FeatureStatus::Available) {
        add("ALL", "ALL", "derive grouping keys from eligible SELECT expressions", CompletionKind::Keyword, 145);
      } else if (options.language.extension == SqlExtension::ClickHouse ||
                 options.language.extension == SqlExtension::DuckDb) {
        words.push_back("ALL");
      }
      words.erase(std::remove(words.begin(), words.end(), "DISTINCT"), words.end());
    }
    if (expect == Expect::CreateObject) {
      words={"TABLE","VIEW","INDEX"};
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlSpecialIndex)) {
        words.push_back("FULLTEXT INDEX");
        words.push_back("SPATIAL INDEX");
      }
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::RoutineSqlBody))
        words.insert(words.end(), {"FUNCTION", "PROCEDURE", "TRIGGER"});
      else if (dialect == Dialect::SQLite)
        words.push_back("TRIGGER");
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::DuckDbMacros))
        words.insert(words.end(), {"MACRO", "FUNCTION"});
      if (dialect == Dialect::MySQL || dialect == Dialect::MariaDB) words.push_back("EVENT");
      if(dialect!=Dialect::SQLite) words.push_back("SCHEMA");
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::OceanBaseTableGroup))
        words.push_back("TABLEGROUP");
      if(mysql(dialect) || dialect==Dialect::PostgreSQL || dialect==Dialect::SQLServer)words.push_back("DATABASE");
      if(dialect==Dialect::PostgreSQL || dialect==Dialect::Oracle || dialect==Dialect::SQLServer)for(auto w:{"SEQUENCE","TYPE"})words.push_back(w);
      if(dialect==Dialect::PostgreSQL || dialect==Dialect::Oracle)words.push_back("MATERIALIZED VIEW");
      if(dialect==Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension))
        words.push_back("EXTENSION");
      if(dialect==Dialect::Oracle || dialect==Dialect::SQLServer)words.push_back("SYNONYM");
      if(dialect==Dialect::Oracle)words.push_back("PACKAGE");
      if(mysql(dialect) && dialect!=Dialect::TiDB)words.push_back("EVENT");
      if (dialect == Dialect::MySQL || dialect == Dialect::MariaDB)
        words.insert(words.end(),{"ALGORITHM","DEFINER","SQL SECURITY"});
    }
    if (!caseFrames.empty()) {
      words={"CASE","AND","OR","NOT","NULL","IS NULL","IS NOT NULL","IN","EXISTS","BETWEEN","LIKE","TRUE","FALSE"};
      if (dialect==Dialect::PostgreSQL) words.push_back("ILIKE");
    }
    if (expect == Expect::Expression && dialect == Dialect::Firebird && !quotedPrefix && qualifier.empty()) {
      if (!prefix.empty() && prefix.front() == '_')
        for (const auto *name : {"_ASCII", "_UTF8", "_ISO8859_1", "_UNICODE_FSS", "_OCTETS", "_NONE"})
          add(name, std::string(name) + " ", "Firebird literal character set", CompletionKind::Keyword, 115);
      if (routine.ast.firebirdModule)
        add("RDB$ERROR", "RDB$ERROR()", "Firebird exception details", CompletionKind::Function, 135, 10);
      for (const auto &value : firebirdContextVariables)
        if ((!value.psqlOnly || routine.ast.firebirdModule) && (!value.relationTriggerOnly ||
            (routine.ast.firebirdModule && routine.ast.firebirdModule->trigger &&
             !routine.ast.firebirdModule->trigger->databaseEvent)))
          add(std::string(value.name), std::string(value.name), "Firebird context variable", CompletionKind::Keyword, 134);
    }
    if (expect == Expect::Expression && dialect == Dialect::Db2 && !quotedPrefix && qualifier.empty())
      for (const auto &reg : db2Registers)
        add(std::string(reg.name), std::string(reg.name), "Db2 special register", CompletionKind::Keyword, 130);
    if (expect == Expect::Expression && dialect == Dialect::MariaDB && !quotedPrefix && qualifier.empty() &&
        featureStatus(dialect, options.language, SqlFeature::MariaDbSequences) == FeatureStatus::Available) {
      for (auto phrase : {"NEXT VALUE FOR", "PREVIOUS VALUE FOR"})
        add(phrase, std::string(phrase) + " ", "MariaDB sequence value", CompletionKind::Keyword, 135);
      for (auto function : {"NEXTVAL", "LASTVAL", "SETVAL"})
        add(function, std::string(function) + "()", "MariaDB sequence function", CompletionKind::Function, 135,
            std::char_traits<char>::length(function) + 1);
    }
    if (expect == Expect::Type) {
      words = {"INTEGER", "SMALLINT", "BIGINT", "DECIMAL",  "NUMERIC",
               "VARCHAR", "CHAR",     "DATE",   "TIMESTAMP"};
      if (mysql(dialect))
        for (auto w : {"INT", "TEXT", "DATETIME", "JSON", "DOUBLE", "BOOLEAN"})
          words.push_back(w);
      if (dialect == Dialect::PostgreSQL)
        for (auto w : {"TEXT", "JSONB", "JSON", "BOOLEAN", "UUID", "BYTEA",
                       "TIMESTAMPTZ"})
          words.push_back(w);
      if (options.language.extension == SqlExtension::Redshift)
        words.insert(words.end(), {"SUPER", "VARBYTE", "VARBINARY", "BINARY VARYING"});
      if (dialect == Dialect::Db2)
        words.insert(words.end(), {"DECFLOAT", "REAL", "DOUBLE", "BOOLEAN", "TIME", "CLOB", "BLOB", "XML"});
      if (dialect == Dialect::Firebird) {
        words.insert(words.end(), {"FLOAT", "DOUBLE PRECISION", "BOOLEAN", "TIME", "BLOB"});
        if (featureStatus(dialect, options.language, SqlFeature::FirebirdExtendedTypes) == FeatureStatus::Available)
          words.insert(words.end(), {"INT128", "DECFLOAT", "TIME WITH TIME ZONE", "TIMESTAMP WITH TIME ZONE"});
      }
      if (dialect == Dialect::Oracle)
        words = {"NUMBER",      "VARCHAR2",  "NVARCHAR2", "CHAR",
                 "DATE",        "TIMESTAMP", "CLOB",      "BLOB",
                 "PLS_INTEGER", "BOOLEAN"};
      if (dialect == Dialect::SQLServer)
        for (auto w : {"NVARCHAR", "NCHAR", "BIT", "DATETIME2",
                       "UNIQUEIDENTIFIER", "VARBINARY", "MONEY", "HIERARCHYID", "XML"})
          words.push_back(w);
    }
    if(expect==Expect::Type && castTypeSlot && dialect==Dialect::MySQL)words=mysqlCastTypeNames();
    for (const auto &w : words)
      add(w, w, expect == Expect::Type ? "data type" : "keyword",
          expect == Expect::Type ? CompletionKind::Type
                                 : CompletionKind::Keyword,
          expect == Expect::Type ? 130 :
          expect == Expect::Statement || expect == Expect::QueryStart
            ? (w=="SELECT"?180:w=="CREATE" || w=="RETURN"?140:120) : 20);
  }
  bool cockroachTransactionTimestampSite() const {
    return options.language.extension == SqlExtension::CockroachDb &&
        (wordAt(before, 0, "BEGIN") || wordAt(before, 0, "START") ||
         (wordAt(before, 0, "SET") && wordAt(before, 1, "TRANSACTION")));
  }
  void snippets() {
    if (!options.snippets || quotedPrefix || parameterPrefix ||
        !qualifier.empty())
      return;
    if (expect == Expect::Expression &&
        hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::CockroachHistoricalRead) &&
          before.size() >= 4 && wordAt(before, before.size() - 4, "AS") &&
          wordAt(before, before.size() - 3, "OF") && wordAt(before, before.size() - 2, "SYSTEM") &&
          wordAt(before, before.size() - 1, "TIME")) {
      add("follower_read_timestamp", "follower_read_timestamp()", "exact staleness follower read",
          CompletionKind::Function, 154);
      if (!cockroachTransactionTimestampSite()) {
        add("with_min_timestamp", "with_min_timestamp()", "bounded staleness starting at this timestamp",
            CompletionKind::Function, 153, 19);
        add("with_max_staleness", "with_max_staleness()", "bounded staleness up to this interval",
            CompletionKind::Function, 153, 19);
      }
    }
    if (expect == Expect::Expression && prefix.empty() && !before.empty()) {
      if (before.back().kind == TokenKind::Symbol &&
          hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::PostgresJsonOperators)) {
        const auto &spelling = before.back().value;
        if (const auto op = postgresJsonOperator(spelling)) {
          switch (op->right) {
          case PostgresOperatorOperand::KeyOrIndex:
            add("JSON array index", "0", "choose a zero-based array element", CompletionKind::Snippet, 149, 0, 1);
            [[fallthrough]];
          case PostgresOperatorOperand::Key:
            add("JSON key", "''", "choose a JSON object key", CompletionKind::Snippet, 150, 1);
            break;
          case PostgresOperatorOperand::Keys:
            if (spelling != "#-" || hasFeatureGrammar({dialect, options.language.extension},
                                                       SqlFeature::PostgresJsonMutationOperators))
              add("ARRAY of keys", "ARRAY['']", "supply JSON keys or path elements", CompletionKind::Snippet, 150, 7);
            break;
          case PostgresOperatorOperand::JsonPath:
            if (featureStatus(dialect, options.language, SqlFeature::PostgresJsonPathOperators) == FeatureStatus::Available &&
                (spelling == "@?" || (before.size() >= 4 && wordAt(before, before.size() - 2, "JSONB") &&
                                      isSymbol(before[before.size() - 3], "::"))))
              add("JSON path", "'$'", "supply a PostgreSQL JSON path", CompletionKind::Snippet, 150, 2);
            break;
          case PostgresOperatorOperand::Json:
            break; // The same operator can expect an array, range or other native type.
          }
        }
      }
      const auto word = [&](std::size_t previous) -> std::string {
        if (previous >= before.size()) return {};
        const auto &token = before[before.size()-1-previous];
        return token.kind == TokenKind::Word ? fold(token.value) : std::string{};
      };
      const auto last = word(0);
      if (last == "SELECT" ||
          ((last == "ALL" || last == "DISTINCT") && word(1) == "SELECT")) {
        const auto next = std::find_if(tokens.begin(), tokens.end(),
            [&](const Token &token) {
              return token.range.begin >= cursor && token.kind != TokenKind::Comment &&
                     token.kind != TokenKind::End;
            });
        if (next == tokens.end() || next->value == ")" || next->value == ";")
          add("* FROM", "* FROM table_name", "complete the projection and relation",
              CompletionKind::Snippet, 160, 7, 10);
        add("*", "*", "all columns", CompletionKind::Snippet, 150);
      }
    }
    if(expect==Expect::Expression && (mysql(dialect) || dialect==Dialect::PostgreSQL || dialect==Dialect::Oracle)) {
      add("EXTRACT template","EXTRACT(YEAR FROM DATE '2000-01-01')","temporal field extraction",CompletionKind::Snippet,80,24,10);
      if(!mysql(dialect))add("INTERVAL literal","INTERVAL '1' DAY","typed interval literal",CompletionKind::Snippet,80,10,1);
      else add("DATE_ADD template","DATE_ADD(CURRENT_DATE, INTERVAL 1 DAY)","date arithmetic",CompletionKind::Snippet,80,32,1);
      for(const auto &entry:std::vector<std::pair<std::string,std::string>>{{"DATE","2000-01-01"},{"TIME","12:00:00"},{"TIMESTAMP","2000-01-01 12:00:00"}}) {
        if(dialect==Dialect::Oracle && entry.first=="TIME")continue;
        add(entry.first+" literal",entry.first+" '"+entry.second+"'","typed temporal literal",CompletionKind::Snippet,80,entry.first.size()+2,entry.second.size());
      }
    }
    std::size_t create = std::string::npos;
    for (const auto &t : before)
      if (fold(t.value) == "CREATE")
        create = t.range.begin;
    const bool root = before.empty() || before.back().value == ";";
    if (!root && expect != Expect::CreateObject &&
        !(create != std::string::npos && before.back().range.begin == create))
      return;
    const bool replacingCreate = create != std::string::npos && !root;
    auto range = replacingCreate ? SourceRange{create, result.replacement.end}
                                 : result.replacement;
    auto item = [&](const std::string &kind, std::string body) {
      const auto text = "CREATE " + body;
      auto name = body.find("object_name");
      add((replacingCreate ? "" : "CREATE ") + kind, text,
          "object definition template", CompletionKind::Snippet, 100, 7 + name,
          std::string("object_name").size(), range);
    };
    item("TABLE",
         dialect == Dialect::Oracle
             ? "TABLE object_name (\n  id NUMBER(10, 0) PRIMARY KEY\n);"
             : "TABLE object_name (\n  id INTEGER PRIMARY KEY\n);");
    item("VIEW", "VIEW object_name AS\nSELECT column_name\nFROM table_name;");
    item("INDEX","INDEX object_name ON table_name (column_name);");
    if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::DuckDbMacros)) {
      item("MACRO", "MACRO object_name (p_value) AS p_value;");
      item("FUNCTION", "FUNCTION object_name (p_value) AS p_value;");
    }
    if(dialect==Dialect::PostgreSQL || dialect==Dialect::Oracle || dialect==Dialect::SQLServer)
      item("SEQUENCE","SEQUENCE object_name START WITH 1 INCREMENT BY 1;");
    if(dialect==Dialect::PostgreSQL || dialect==Dialect::Oracle)
      item("MATERIALIZED VIEW","MATERIALIZED VIEW object_name AS\nSELECT column_name\nFROM table_name;");
    if(mysql(dialect) || dialect==Dialect::PostgreSQL || dialect==Dialect::SQLServer)
      item("DATABASE","DATABASE object_name;");
    if(mysql(dialect) || dialect==Dialect::PostgreSQL || dialect==Dialect::SQLServer)
      item("SCHEMA","SCHEMA object_name;");

    if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::OceanBaseTableGroup)) {
      const bool sharding = featureStatus(dialect, options.language,
          SqlFeature::OceanBaseTableGroupSharding) == FeatureStatus::Available;
      item("TABLEGROUP", sharding ? "TABLEGROUP object_name SHARDING = 'NONE';"
                                 : "TABLEGROUP object_name;");
    }
    const bool routineBodies = hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::RoutineSqlBody);
    if (dialect == Dialect::PostgreSQL && routineBodies) {
      item("FUNCTION",
           "FUNCTION object_name(p_value INTEGER) RETURNS INTEGER\nLANGUAGE "
           "plpgsql AS $body$\nBEGIN\n  RETURN p_value;\nEND;\n$body$;");
      item("PROCEDURE", "PROCEDURE object_name(IN p_value INTEGER)\nLANGUAGE "
                        "plpgsql AS $body$\nBEGIN\n  NULL;\nEND;\n$body$;");
      item("TRIGGER", "TRIGGER object_name BEFORE INSERT ON table_name\nFOR "
                      "EACH ROW EXECUTE FUNCTION trigger_function();");
    } else if (mysql(dialect) && routineBodies) {
      item("FUNCTION", "FUNCTION object_name(p_value INTEGER) RETURNS "
                       "INTEGER\nDETERMINISTIC\nRETURN p_value;");
      item("PROCEDURE",
           "PROCEDURE object_name(IN p_value INTEGER)\nSELECT p_value;");
      item("TRIGGER", "TRIGGER object_name BEFORE INSERT ON table_name\nFOR "
                      "EACH ROW SET NEW.column_name = NEW.column_name;");
    } else if (dialect == Dialect::Oracle) {
      item("FUNCTION", "FUNCTION object_name(p_value NUMBER) RETURN "
                       "NUMBER\nAS\nBEGIN\n  RETURN p_value;\nEND;");
      item(
          "PROCEDURE",
          "PROCEDURE object_name(p_value IN NUMBER)\nAS\nBEGIN\n  NULL;\nEND;");
      item("TRIGGER", "TRIGGER object_name BEFORE INSERT ON table_name\nFOR "
                      "EACH ROW\nBEGIN\n  NULL;\nEND;");
    } else if (dialect == Dialect::SQLServer) {
      item("FUNCTION", "FUNCTION object_name(@p_value INTEGER) RETURNS "
                       "INTEGER\nAS\nBEGIN\n  RETURN @p_value;\nEND;");
      item("PROCEDURE", "PROCEDURE object_name @p_value INTEGER\nAS\nBEGIN\n  "
                        "SET NOCOUNT ON;\nEND;");
      item("TRIGGER", "TRIGGER object_name ON dbo.table_name AFTER "
                      "INSERT\nAS\nBEGIN\n  SET NOCOUNT ON;\nEND;");
    } else if (dialect == Dialect::Firebird) {
      item("FUNCTION", "FUNCTION object_name(p_value INTEGER) RETURNS INTEGER\nAS\nBEGIN\n  RETURN p_value;\nEND");
      item("PROCEDURE", "PROCEDURE object_name(p_value INTEGER)\nAS\nBEGIN\n  EXIT;\nEND");
    } else if (dialect == Dialect::SQLite)
      item("TRIGGER", "TRIGGER object_name AFTER INSERT ON table_name\nBEGIN\n "
                      " SELECT 1;\nEND;");
  }

public:
  Completer(Dialect d, std::string text, std::size_t at,
            const CatalogSnapshot *c, NameResolutionContext context,
            CompletionOptions o, bool allowEmbedded = true, bool recover = true)
      : dialect(d), source(std::move(text)), cursor(at), catalog(c),
        names(std::move(context)), options(std::move(o)),
        allowEmbeddedSql(allowEmbedded), recoverLiteral(recover) {
    names.dialect = d;
    if (options.language.extension == SqlExtension::SpannerPostgres && names.schema.empty()) names.schema = "public";
    options.maxItems =
        std::max<std::size_t>(1, std::min<std::size_t>(512, options.maxItems));
    options.maxCatalogEntries = std::max<std::size_t>(
        1, std::min<std::size_t>(8192, options.maxCatalogEntries));
  }
  CompletionResult run() {
    try {
      if (!scan())
        return result;
      stop();
      scopes();
      grammar();
      const bool windowList=windowOpening && openColumnList()==windowOpening &&
          (*windowOpening+1==before.size() || isSymbol(before.back(),","));
      if (options.columnListOnly && !rowSourceArgument && !distinctOnOpening() && !sqlServerSerializationList &&
          expect != Expect::JoinColumn &&
          expect != Expect::WriteColumn && expect != Expect::ReferenceColumn && expect != Expect::ColumnList &&
          !windowList && !punctuationCompletion && pivotSite!=PivotSite::Aggregate &&
          !(expect == Expect::Expression && (expressionSlot || nameSite.expression)) &&
          !(expect == Expect::Relation && nameSite.kind != NameCompletionKind::None))
        return result;
      result.metadataFresh = catalog && catalog->current();
      const bool exasolLocal = dialect == Dialect::Exasol && qualifier.size() == 1 && before.size() >= 2 &&
          wordAt(before, before.size() - 2, "LOCAL") && isSymbol(before.back(), ".");
      if (exasolLocal) exasolLocalAliases();
      else if (expect == Expect::CursorUpdateColumn) columns();
      else if (expect == Expect::JoinColumn) joinColumns();
      else if (expect == Expect::WriteColumn || expect == Expect::ReferenceColumn) targetColumns();
      else if (expect == Expect::ColumnList) {
        std::size_t visited=0;
        for (const auto &column:listColumns) {
          stop();
          if (++visited>options.maxCatalogEntries) { result.truncated=true; break; }
          if (!assignedColumns.count(key(column)))
            add(column,spelling(column,quotedPrefix),columnListDetail,CompletionKind::Column,145);
        }
        if (indexExpressionList && !nameSite.tiDbPartialIndexColumn) functions();
      }
      else if (expect == Expect::OutputColumn) outputAliases();
      else if (expect == Expect::CatalogObject) {
        if (nameSite.duckDbDropTableMacro) objects(objectKind, true);
        else objects(objectKind);
      }
      else if (expect == Expect::RoutineObject) {
        objects(CatalogObjectKind::Function);
        objects(CatalogObjectKind::Procedure);
      }
      else if(expect==Expect::Type && !(castTypeSlot && dialect==Dialect::MySQL))objects(CatalogObjectKind::Type);
      else if (expect == Expect::Relation)
        relations();
      else if (expect == Expect::Procedure)
        functions(Invocation::Procedure);
      else if (expect == Expect::TriggerFunction)
        functions(Invocation::TriggerFunction);
      else if (expect == Expect::ExecuteModule) {
        functions(Invocation::Procedure);
        functions(Invocation::ExecuteScalar);
      }
      else if (expect == Expect::CursorName)
        cursorNames(dialect == Dialect::Oracle);
      else if (expect == Expect::VariableTarget || expect == Expect::ScalarVariable) {
        variables();
        if (expect == Expect::ScalarVariable) oracleSequenceValues();
      }
      else if (expect == Expect::Statement) {
        if (routineSite.oracleProcedureName) functions(Invocation::Procedure);
        if (routineHeader && (dialect == Dialect::PostgreSQL || dialect == Dialect::Oracle ||
                              (mysql(dialect) && !prefix.empty() && qualifier.empty())))
          variables();
      } else if (expect != Expect::Type && expect != Expect::CreateObject && expect != Expect::QueryStart && expect != Expect::ObjectDeclaration && expect != Expect::InspectionKeyword && expect != Expect::FixedKeywords &&
                 expect != Expect::SelectContinuation) {
        if (!oracleCollectionIndexSite) {
          outputAliases();
          columns();
        }
        variables();
        if (!nameSite.oracleReturningColumn) {
          functions();
          if (expect == Expect::Expression) oracleSequenceValues();
        }
      }
      if (!exasolLocal) {
        keywords();
        snippets();
      }
      std::stable_sort(result.items.begin(), result.items.end(), betterCandidate);
      if (result.items.size() > options.maxItems) {
        result.truncated = true;
        result.items.resize(options.maxItems);
      }
    } catch (const CompilationAborted &) {
      result.items.clear();
      result.diagnostics.push_back(
          {DiagnosticCode::Stopped,
           {},
           "completion cancelled or resource budget exhausted"});
    } catch (const std::exception &e) {
      result.items.clear();
      result.diagnostics.push_back(
          {DiagnosticCode::InvalidQueryShape, {}, e.what()});
    }
    return result;
  }
};
} // namespace
CompletionResult completeSql(Dialect d, std::string source, std::size_t cursor,
                             const CatalogSnapshot *catalog,
                             NameResolutionContext names,
                             CompletionOptions options) {
  return Completer(d, std::move(source), cursor, catalog, std::move(names),
                   std::move(options))
      .run();
}
const char *completionKindName(CompletionKind k) {
  switch (k) {
  case CompletionKind::Keyword:
    return "keyword";
  case CompletionKind::Snippet:
    return "snippet";
  case CompletionKind::Schema:
    return "schema";
  case CompletionKind::Table:
    return "table";
  case CompletionKind::View:
    return "view";
  case CompletionKind::Column:
    return "column";
  case CompletionKind::Alias:
    return "alias";
  case CompletionKind::Function:
    return "function";
  case CompletionKind::Procedure:
    return "procedure";
  case CompletionKind::Cursor:
    return "cursor";
  case CompletionKind::Label:
    return "label";
  case CompletionKind::Statistic:
    return "statistic";
  case CompletionKind::PreparedStatement:
    return "prepared-statement";
  case CompletionKind::Variable:
    return "variable";
  case CompletionKind::RoutineParameter:
    return "parameter";
  case CompletionKind::Type:
    return "type";
  case CompletionKind::Database:return "database";
  case CompletionKind::MaterializedView:return "materializedView";
  case CompletionKind::Index:return "index";
  case CompletionKind::Sequence:return "sequence";
  case CompletionKind::Trigger:return "trigger";
  case CompletionKind::Synonym:return "synonym";
  case CompletionKind::Package:return "package";
  case CompletionKind::Event:return "event";
  case CompletionKind::TableGroup:return "tableGroup";
  }
  return "unknown";
}
} // namespace quesail::sql::compiler
