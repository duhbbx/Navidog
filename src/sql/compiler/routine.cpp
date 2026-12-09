#include "bounded_output.hpp"
#include "conversion_internal.hpp"
#include "firebird_context.hpp"
#include "local_scope.hpp"
#include "oracle_collection.hpp"
#include "oracle_qualified_iterator.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "parser.hpp"
#include "sql_literal.hpp"
#include "sqlserver_local_scalar.hpp"
#include "sqlserver_control_flow.hpp"
#include "sqlserver_session.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace quesail::sql::compiler {
const char *firebirdDatabaseEventName(FirebirdDatabaseEvent event) {
  switch (event) {
  case FirebirdDatabaseEvent::Connect: return "CONNECT";
  case FirebirdDatabaseEvent::Disconnect: return "DISCONNECT";
  case FirebirdDatabaseEvent::TransactionStart: return "TRANSACTION START";
  case FirebirdDatabaseEvent::TransactionCommit: return "TRANSACTION COMMIT";
  case FirebirdDatabaseEvent::TransactionRollback: return "TRANSACTION ROLLBACK";
  }
  return "";
}
namespace {
struct Failure {};
bool edbSplBlockStart(const std::vector<Token> &tokens, std::size_t at) {
  const auto word = [&](std::size_t offset, std::string_view value) {
    return at + offset < tokens.size() && tokens[at + offset].kind == TokenKind::Word &&
           asciiUpper(tokens[at + offset].value) == value;
  };
  if (word(0, "DECLARE")) {
    if (at + 1 >= tokens.size() || tokens[at + 1].kind == TokenKind::End) return false;
    if (word(1, "CURSOR") || word(1, "BEGIN")) return true;
    return !word(2, "BINARY") && !word(2, "SCROLL") && !word(2, "NO") && !word(2, "CURSOR");
  }
  if (!word(0, "BEGIN") || at + 1 >= tokens.size() || tokens[at + 1].kind == TokenKind::End ||
      tokens[at + 1].value == ";") return false;
  return !word(1, "WORK") && !word(1, "TRANSACTION") && !word(1, "ISOLATION") && !word(1, "READ") &&
         !word(1, "DEFERRABLE") && !word(1, "NOT");
}

bool oracleIterationNumeric(ValueType type) {
  return type == ValueType::Integer || type == ValueType::Decimal;
}
bool containsOracleIteratorClause(std::string_view sql) {
  constexpr std::string_view keyword = "FOR";
  return std::search(sql.begin(), sql.end(), keyword.begin(), keyword.end(),
      [](char input, char word) { return input == word || input == word + ('a' - 'A'); }) != sql.end();
}
std::optional<Diagnostic> unavailableRoutine(Dialect dialect, const LanguageOptions &options,
                                             std::size_t sourceBytes) {
  if (hasFeatureGrammar({dialect, options.extension}, SqlFeature::RoutineSqlBody)) return {};
  return Diagnostic{DiagnosticCode::UnsupportedSyntax, {0, sourceBytes},
      dialect == Dialect::TiDB ? "TiDB does not support stored procedures or stored functions" :
      "Quesail has no SQL routine body compiler for this dialect profile"};
}
void recordDiagnostic(RoutineCompilation &out, std::size_t limit, Diagnostic diagnostic) {
  if (out.diagnostics.size() < std::max<std::size_t>(1, limit)) {
    out.diagnostics.push_back(std::move(diagnostic));
    return;
  }
  // Body parsing and binding can discover errors in different source orders.
  auto last = std::max_element(out.diagnostics.rbegin(), out.diagnostics.rend(),
      [](const auto &a, const auto &b) { return a.range.begin < b.range.begin; });
  if (diagnostic.range.begin < last->range.begin)
    *last = std::move(diagnostic);
}
std::optional<std::string> firebirdLiteralBindingError(
    const ModelExpression &expression, const FirebirdDynamicSql &command,
    const LanguageOptions &options) {
  if (expression.kind != ExprKind::String || expression.value.empty()) return {};
  Compilation payload(Dialect::Firebird, expression.value, options, "<dynamic SQL>");
  lex(payload);
  if (!payload.diagnostics.empty()) return {};
  const auto start = std::find_if(payload.tokens.begin(), payload.tokens.end(), [](const auto &token) {
    return token.kind != TokenKind::Comment;
  });
  if (start == payload.tokens.end() || start->kind != TokenKind::Word) return {};
  const auto operation = asciiUpper(start->value);
  if (operation != "SELECT" && operation != "WITH" && operation != "INSERT" &&
      operation != "UPDATE" && operation != "DELETE" && operation != "MERGE") return {};
  std::size_t positional = 0;
  std::set<std::string> named;
  for (auto token = start; token != payload.tokens.end(); ++token) {
    if (token->kind == TokenKind::Parameter && token->value == "?") ++positional;
    if (token->kind != TokenKind::Symbol || token->value != ":") continue;
    const auto next = std::next(token);
    if (next == payload.tokens.end() || next->range.begin != token->range.end) continue;
    if (next->kind == TokenKind::Identifier)
      return "Firebird dynamic SQL placeholder names must be unquoted identifiers";
    if (next->kind == TokenKind::Word) named.insert(asciiUpper(next->value));
  }
  const bool namedBindings = !command.bindings.empty() && command.bindings.front().name.has_value();
  if (positional && !named.empty())
    return "Firebird dynamic SQL cannot mix named and positional placeholders";
  if (positional && namedBindings)
    return "Firebird dynamic SQL uses positional placeholders but received named arguments";
  if (!named.empty() && (!namedBindings && !command.bindings.empty()))
    return "Firebird dynamic SQL uses named placeholders but received positional arguments";
  if (!namedBindings) {
    if (!named.empty()) return "Firebird dynamic SQL is missing a binding for :" + *named.begin();
    if (positional != command.bindings.size())
      return "Firebird dynamic SQL positional argument count does not match the command text";
    return {};
  }
  for (const auto &binding : command.bindings) {
    if (!named.erase(*binding.name) && !binding.excess)
      return "Firebird dynamic SQL has no placeholder for " + *binding.name;
  }
  if (!named.empty()) return "Firebird dynamic SQL is missing a binding for :" + *named.begin();
  return {};
}
bool mysql(Dialect d) {
  return isMySqlDialect(d);
}
bool mysqlEventDialect(Dialect dialect) {
  return dialect == Dialect::MySQL || dialect == Dialect::MariaDB;
}
bool supportedEventUnit(IntervalUnit unit) {
  return unit != IntervalUnit::None && unit != IntervalUnit::Microsecond &&
         unit <= IntervalUnit::MinuteSecond;
}
std::string structuralSpelling(const Token &token) {
  if (token.kind == TokenKind::Word)
    return asciiUpper(token.value);
  if (token.kind == TokenKind::Symbol || token.kind == TokenKind::Number)
    return token.value;
  return {};
}
class RoutineParser {
  Compilation lexed;
  std::vector<Token> tokens;
  std::unique_ptr<Parser> typeParser;
  std::size_t at = 0, depth = 0;
  std::size_t handlerDepth = 0;
  // Keep declaration order in the AST and a name index for parser lookups.
  std::vector<std::map<std::string, ProceduralSymbolId>> symbolsByScope{1};
  std::map<std::pair<ProceduralScopeId, std::string>, ExceptionCondition> mysqlConditions;
  std::map<std::pair<ProceduralScopeId, std::string>, ProceduralCursorId> cursors;
  enum class OracleTypeKind { RefCursor, Record, Collection };
  struct OracleTypeReference {
    OracleTypeKind kind;
    std::uint32_t id;
  };
  std::map<std::pair<ProceduralScopeId, std::string>, OracleTypeReference> oracleTypes;
  std::map<std::vector<std::string>, OracleTypeReference> edbPackageTypes;
  std::set<std::vector<std::string>> loadedEdbTypePackages;
  std::set<std::string> seenPrepared;
  RoutineCompilation out;
  bool completionRecovery = false;
  RoutineCompletionSite *completionSite = nullptr;
  const CatalogSnapshot *catalog = nullptr;
  const NameResolutionContext *resolution = nullptr;
  ProceduralScopeId scope = 0;
  struct JumpTarget {
    std::uint32_t id; // Zero for a BEGIN ... END block.
    ProceduralScopeId scope;
    std::string label;
  };
  std::vector<JumpTarget> jumpTargets;
  std::uint32_t lastLoop = 0;
  std::optional<bool> oracleMemberFunction;
  bool functionContext() const { return oracleMemberFunction.value_or(out.ast.function); }
  bool firebird() const { return lexed.dialect == Dialect::Firebird; }
  bool mariaOracle() const { return lexed.options.extension == SqlExtension::MariaDbOracle; }
  bool edbProfile() const { return lexed.options.extension == SqlExtension::EdbAdvancedServer; }
  bool securityModeWritten = false;
  bool dameng() const { return lexed.options.extension == SqlExtension::Dameng; }
  const Token &token(std::size_t n = 0) const {
    return tokens.at(std::min(at + n, tokens.size() - 1));
  }
  bool is(std::string_view s, std::size_t n = 0) const {
    return structuralSpelling(token(n)) == s;
  }
  Token take() {
    checkStop(lexed);
    auto t = token();
    if (t.kind != TokenKind::End)
      ++at;
    return t;
  }
  bool eat(const std::string &s) {
    if (!is(s))
      return false;
    take();
    return true;
  }
  [[noreturn]] void fail(const std::string &text,
                         DiagnosticCode code = DiagnosticCode::ExpectedToken) {
    failAt(token().range, text, code);
  }
  [[noreturn]] void failAt(SourceRange range, const std::string &text, DiagnosticCode code) {
    recordDiagnostic(out, lexed.options.limits.diagnostics, {code, range, text});
    throw Failure{};
  }
  void need(const std::string &s) {
    if (!eat(s))
      fail("expected '" + s + "' in routine");
  }
  static const std::set<std::string> &sqlServerScalarStops() {
    static const std::set<std::string> keywords = {
        ";", "DECLARE", "SET", "SELECT", "INSERT", "UPDATE", "DELETE", "MERGE", "RETURN", "IF",
        "WHILE", "BEGIN", "END", "ELSE", "EXEC", "EXECUTE", "THROW", "BREAK", "CONTINUE", "OPEN",
        "FETCH", "CLOSE", "DEALLOCATE", "COMMIT", "ROLLBACK", "WITH"};
    return keywords;
  }
  static const std::set<std::string> &sqlServerDeclarationStops() {
    static const auto stops = [] {
      auto result = sqlServerScalarStops();
      result.insert(",");
      return result;
    }();
    return stops;
  }
  void statementEnd(bool scalar = false) {
    if (completionRecovery && (lexed.dialect == Dialect::Oracle || out.ast.mySqlTrigger) && token().kind == TokenKind::End)
      return;
    if (lexed.dialect == Dialect::SQLServer &&
        (is("END") || is("ELSE") || (out.ast.anonymousBlock && token().kind == TokenKind::End) ||
         (scalar && !is(";") && !is("THROW") && sqlServerScalarStops().count(structuralSpelling(token())))))
      return;
    need(";");
  }
  SourceRange statementExpression(bool scalar = false) {
    if (lexed.dialect == Dialect::SQLServer)
      return scalar ? expressionUntil(sqlServerScalarStops()) : expressionUntil({";", "END", "ELSE"});
    return expressionUntil({";"});
  }
  SourceRange sqlServerControlPredicate() {
    return expressionUntil(sqlServerScalarStops(), false, jumpTargets.empty()
        ? std::initializer_list<const char *>{}
        : std::initializer_list<const char *>{"BEGIN", "IF", "WHILE", "SELECT", "SET", "EXEC",
                                               "RETURN", "BREAK", "CONTINUE"});
  }
  std::string name(bool variable = true) {
    auto t = token();
    if (t.value.empty() ||
        (t.kind != TokenKind::Word && t.kind != TokenKind::Identifier &&
         !(lexed.dialect == Dialect::SQLServer && t.kind == TokenKind::Parameter)))
      fail("expected routine identifier");
    take();
    auto value = t.value;
    if (t.kind == TokenKind::Parameter && !value.empty() && value[0] == '@')
      value.erase(0, 1);
    auto key = canonicalIdentifier(lexed.dialect, value,
                                   t.kind == TokenKind::Identifier);
    if (variable && (mysql(lexed.dialect) || (lexed.dialect == Dialect::SQLServer &&
         lexed.options.sqlServerCaseSensitiveIdentifiers != true)))
      for (auto &ch : key)
        if (ch >= 'A' && ch <= 'Z')
          ch += 32;
    return key;
  }
  std::vector<std::string> qualified() {
    std::vector<std::string> n{name(false)};
    while (eat(".")) {
      if (n.size() >= 3)
        fail("routine name has too many qualifiers");
      n.push_back(name(false));
    }
    return n;
  }
  std::uint32_t node(ProceduralAstNode n) {
    if (out.ast.nodes.size() >= lexed.options.limits.nodes)
      fail("procedural node budget exceeded", DiagnosticCode::ResourceLimit);
    out.ast.nodes.push_back(std::move(n));
    return std::uint32_t(out.ast.nodes.size() - 1);
  }
  ProceduralScopeId enter() {
    if (++depth > lexed.options.limits.nesting)
      fail("procedural scope nesting exceeded", DiagnosticCode::ResourceLimit);
    auto id = ProceduralScopeId(out.ast.scopes.size());
    out.ast.scopes.push_back(
        {id, scope, {token().range.begin, token().range.begin}, {}, {}, {}, {}, {}, {}});
    if (out.ast.edbSpl) out.ast.scopes.back().edbAutonomous = out.ast.scopes[scope].edbAutonomous;
    symbolsByScope.emplace_back();
    scope = id;
    return id;
  }
  void leave() {
    out.ast.scopes[scope].origin.end = token().range.begin;
    scope = out.ast.scopes[scope].parent;
    --depth;
  }
  ProceduralSymbolId findInScope(ProceduralScopeId owner, const std::string &name) const {
    const auto &names = symbolsByScope[owner];
    const auto found = names.find(name);
    return found == names.end() ? 0 : found->second;
  }
  ProceduralSymbolId find(const std::string &n) const {
    for (auto s = scope; s; s = out.ast.scopes[s].parent)
      if (const auto id = findInScope(s, n)) return id;
    return 0;
  }
  ProceduralSymbolId declare(ProceduralSymbol v) {
    if (!v.name.empty() && findInScope(scope, v.name))
      fail("duplicate symbol in the same scope: " + v.name, DiagnosticCode::DuplicateAlias);
    if (lexed.dialect == Dialect::Oracle &&
        (cursors.count({scope, v.name}) || oracleTypes.count({scope, v.name})))
      failAt(v.origin, "a PL/SQL variable cannot share a name with a cursor or local type",
             DiagnosticCode::DuplicateAlias);
    v.id = std::uint32_t(out.ast.symbols.size());
    v.scope = lexed.dialect == Dialect::SQLServer ? 1 : scope;
    if (v.scope != scope && !v.name.empty() && findInScope(v.scope, v.name))
      fail("duplicate routine variable: " + v.name, DiagnosticCode::DuplicateAlias);
    const auto id = v.id;
    if (!v.name.empty()) symbolsByScope[v.scope].emplace(v.name, id);
    out.ast.scopes[v.scope].symbols.push_back(id);
    out.ast.symbols.push_back(std::move(v));
    return id;
  }
  ProceduralSymbolId declareImplicit(std::string name, std::string type, unsigned dimensions = 0,
                                     bool readOnly = false) {
    ProceduralSymbol symbol;
    symbol.id = static_cast<ProceduralSymbolId>(out.ast.symbols.size());
    symbol.scope = scope;
    symbol.kind = SymbolKind::Implicit;
    symbol.record = type == "record";
    symbol.constant = readOnly;
    symbol.name = std::move(name);
    symbol.type.name.push_back(std::move(type));
    symbol.type.arrayDimensions = dimensions;
    symbol.origin = symbol.type.origin = {token().range.begin, token().range.begin};
    out.ast.symbols.push_back(std::move(symbol));
    // The hidden outer block also contains the parameters. FOUND takes
    // precedence even when a parameter has the same name.
    auto &symbols = out.ast.scopes[scope].symbols;
    symbols.insert(symbols.begin(), out.ast.symbols.back().id);
    symbolsByScope[scope].insert_or_assign(out.ast.symbols.back().name, out.ast.symbols.back().id);
    return out.ast.symbols.back().id;
  }
  void declareTriggerVariables() {
    declareImplicit("new", "record");
    declareImplicit("old", "record");
    for (auto variable : {"tg_when", "tg_level", "tg_op"}) declareImplicit(variable, "text");
    for (auto variable : {"tg_name", "tg_relname", "tg_table_name", "tg_table_schema"})
      declareImplicit(variable, "name");
    declareImplicit("tg_relid", "oid");
    declareImplicit("tg_nargs", "integer");
    declareImplicit("tg_argv", "text", 1);
  }
  SourceRange expressionUntil(const std::set<std::string> &stops, bool stopAtFirebirdCursor = false,
                              std::initializer_list<const char *> tailKeywords = {},
                              std::pair<std::string_view, std::string_view> stopPhrase = {}) {
    const auto begin = token().range.begin;
    std::size_t end = begin;
    int parens = 0, cases = 0, brackets = 0;
    while (token().kind != TokenKind::End) {
      const auto word = structuralSpelling(token());
      if (tailKeywords.size() && !parens && !cases && !brackets && end > begin &&
          end < token().range.begin && atCompletionSite()) {
        const auto &before = tokens[at - 1];
        const auto previous = structuralSpelling(before);
        if (before.kind == TokenKind::Number || before.kind == TokenKind::String ||
            before.kind == TokenKind::Parameter || before.kind == TokenKind::Identifier ||
            previous == ")" || previous == "]" ||
            (before.kind == TokenKind::Word && previous != "AND" && previous != "OR" &&
             previous != "NOT" && previous != "IS" && previous != "LIKE" && previous != "BETWEEN" &&
             previous != "IN" && previous != "THEN" && previous != "ELSE"))
          completionKeywords(tailKeywords);
      }
      if (!parens && !cases && !brackets &&
          (stops.count(word) || (stopAtFirebirdCursor && word == "AS" && is("CURSOR", 1)) ||
           (!stopPhrase.first.empty() && word == stopPhrase.first &&
            (is(stopPhrase.second, 1) || (completionSite && token(1).range.begin == completionSite->offset)))))
        break;
      if (word == "(")
        ++parens;
      else if (word == ")") {
        if (!parens)
          break;
        --parens;
      } else if (word == "[")
        ++brackets;
      else if (word == "]" && brackets)
        --brackets;
      else if (word == "CASE")
        ++cases;
      else if (word == "END" && cases)
        --cases;
      end = take().range.end;
    }
    if (end == begin)
      fail("expected expression in routine");
    if (completionSite && (lexed.dialect == Dialect::Oracle || out.ast.mySqlTrigger) && parens > 0 &&
        token().kind == TokenKind::End && begin <= completionSite->offset && completionSite->offset < end) {
      completionSite->openExpression = {begin, end};
      completionSite->missingParentheses = static_cast<std::size_t>(parens);
    }
    return {begin, end};
  }
  ProceduralSymbolId qualifiedLocal(const std::string &label, const std::string &spelling) const {
    for (auto visible = scope; visible; visible = out.ast.scopes[visible].parent) {
      const auto &block = out.ast.scopes[visible];
      const auto id = findInScope(visible, spelling);
      if (id) {
        const auto &status = out.ast.symbols[id];
        if (status.kind == SymbolKind::ExceptionStatus &&
            routineSymbolLabel(out.ast, status) == label)
          return id;
      }
      if (block.label == label) return id;
    }
    return 0;
  }
  void importEdbPackageTypes(const std::vector<std::string> &package, SourceRange use, bool ownPackage) {
    if (!catalog || !resolution || !loadedEdbTypePackages.insert(package).second) return;
    const auto origin = SourceRange{use.begin, use.begin};
    const auto qualifiedType = [&](const auto &type) -> std::optional<OracleTypeReference> {
      if (type.anchor != TypeAnchor::None || type.name.empty()) return {};
      auto name = type.name;
      if (name.size() == 1) name.insert(name.begin(), package.begin(), package.end());
      const auto found = edbPackageTypes.find(name);
      return found == edbPackageTypes.end() ? std::nullopt : std::optional{found->second};
    };
    for (const auto &type : catalog->findEdbPackageTypes(*resolution, package)) {
      checkStop(lexed);
      if (out.ast.oracleRecordTypes.size() + out.ast.oracleRefCursorTypes.size() >= lexed.options.limits.types)
        failAt(use, "EDB package type budget exceeded", DiagnosticCode::ResourceLimit);
      OracleTypeReference reference{};
      if (type.kind == PackageDeclarationKind::RecordType) {
        OracleRecordType record;
        record.name = type.name;
        record.scope = scope;
        record.origin = origin;
        for (const auto &field : type.recordFields) {
          checkStop(lexed);
          auto &bound = record.fields.emplace_back();
          bound.name = field.name;
          bound.type = field.type;
          bound.type.origin = bound.origin = origin;
          bound.notNull = field.notNull;
          bound.catalogDefault = field.catalogDefault;
          const auto nested = qualifiedType(bound.type);
          if (nested && nested->kind == OracleTypeKind::Record) bound.recordType = nested->id;
        }
        const auto id = static_cast<OracleRecordTypeId>(out.ast.oracleRecordTypes.size());
        reference = {OracleTypeKind::Record, id};
        out.ast.oracleRecordTypes.push_back(std::move(record));
        if (ownPackage) out.ast.scopes[scope].oracleRecordTypes.push_back(id);
      } else if (type.kind == PackageDeclarationKind::RefCursorType) {
        const auto id = static_cast<OracleRefCursorTypeId>(out.ast.oracleRefCursorTypes.size());
        OracleRefCursorType cursor;
        cursor.name = type.name;
        cursor.scope = scope;
        cursor.origin = origin;
        cursor.result = type.cursorResult;
        if (cursor.result) {
          cursor.result->origin = origin;
          cursor.shape = id;
          const auto row = qualifiedType(*cursor.result);
          if (row && row->kind == OracleTypeKind::Record) cursor.resultRecord = row->id;
        }
        reference = {OracleTypeKind::RefCursor, id};
        out.ast.oracleRefCursorTypes.push_back(std::move(cursor));
        if (ownPackage) out.ast.scopes[scope].oracleRefCursorTypes.push_back(id);
      } else {
        continue;
      }
      auto name = package;
      name.push_back(type.name);
      edbPackageTypes.emplace(std::move(name), reference);
      if (ownPackage) oracleTypes.emplace(std::make_pair(scope, type.name), reference);
    }
  }
  std::optional<OracleTypeReference> findOracleType(const std::vector<std::string> &name) const {
    if (name.empty()) return {};
    if (out.ast.edbSpl && name.size() > 1) {
      const auto found = edbPackageTypes.find(name);
      if (found != edbPackageTypes.end()) return found->second;
    }
    if (name.size() > 2) return {};
    for (auto visible = scope; visible; visible = out.ast.scopes[visible].parent) {
      const auto &block = out.ast.scopes[visible];
      if (name.size() == 2 && block.label != name.front()) continue;
      const auto key = std::make_pair(visible, name.back());
      const auto found = oracleTypes.find(key);
      if (found != oracleTypes.end()) return found->second;
      if (name.size() == 2 || cursors.count(key) || findInScope(visible, name.back())) return {};
    }
    return {};
  }
  std::uint32_t oraclePlainType(const BasicTypeSpec<std::vector<std::string>> &type,
                                OracleTypeKind kind) const {
    if (type.anchor != TypeAnchor::None || !type.arguments.empty() || !type.modifiers.empty() ||
        type.arrayDimensions || type.intervalType || type.lengthSemantics) return 0;
    const auto local = findOracleType(type.name);
    return local && local->kind == kind ? local->id : 0;
  }
  OracleRefCursorTypeId cursorVariableType(const BasicTypeSpec<std::vector<std::string>> &syntax,
                                          ProceduralSymbolId source) const {
    if (lexed.dialect != Dialect::Oracle && !out.ast.edbSpl) return 0;
    if (syntax.anchor == TypeAnchor::Type && source)
      return out.ast.symbols[source].oracleRefCursorType;
    return oraclePlainType(syntax, OracleTypeKind::RefCursor);
  }
  BasicTypeSpec<std::vector<std::string>> mariaDbAnchor(ProceduralSymbolId &typeSource,
                                                        ProceduralCursorId *rowCursor, bool routineResult) {
    BasicTypeSpec<std::vector<std::string>> result;
    result.origin.begin = token().range.begin;
    const auto feature = routineResult ? SqlFeature::MariaDbRowAndAnchoredResults : SqlFeature::MariaDbRowAndAnchoredTypes;
    if (featureStatus(lexed.dialect, lexed.options, feature) != FeatureStatus::Available)
      fail(routineResult ? "anchored function return types require MariaDB 11.7 or later" :
                          "anchored declarations require MariaDB 10.3 or later", DiagnosticCode::UnsupportedVersion);
    const bool row = eat("ROW");
    need("TYPE");
    need("OF");
    const auto reference = token().range.begin;
    result.name = qualified();
    result.origin.end = tokens[at - 1].range.end;
    result.anchor = row ? TypeAnchor::RowType : TypeAnchor::Type;
    if (completionSite && completionSite->offset >= reference && completionSite->offset < result.origin.end) {
      completionSite->mariaDbAnchorReference = result.anchor;
      completionSite->anchorLocalAllowed = !row && !routineResult;
      completionSite->anchorCursorAllowed = row && rowCursor;
    }
    if ((row && result.name.size() > 2) || (!row && routineResult && result.name.size() == 1))
      failAt(result.origin, row ? "ROW TYPE OF needs a table, view or visible cursor" :
                                  "an anchored function result needs a table column", DiagnosticCode::InvalidQueryShape);
    if (result.name.size() == 1) {
      auto local = result.name.front();
      for (auto &ch : local)
        if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
      if (row) {
        if (rowCursor) *rowCursor = findCursor(local);
      } else if (!(typeSource = find(local))) {
        recordDiagnostic(out, lexed.options.limits.diagnostics,
            {DiagnosticCode::UnknownColumn, result.origin, "undeclared variable in TYPE OF reference: " + result.name.front()});
      }
    }
    return result;
  }
  BasicTypeSpec<std::vector<std::string>> mariaDbRow(std::shared_ptr<const MariaDbRowType> &output,
                                                   bool routineResult) {
    const auto feature = routineResult ? SqlFeature::MariaDbRowAndAnchoredResults : SqlFeature::MariaDbRowAndAnchoredTypes;
    if (featureStatus(lexed.dialect, lexed.options, feature) != FeatureStatus::Available)
      fail(routineResult ? "ROW function results require MariaDB 11.7 or later" :
                          "ROW declarations require MariaDB 10.3 or later", DiagnosticCode::UnsupportedVersion);
    auto row = std::make_shared<MariaDbRowType>();
    row->origin.begin = token().range.begin;
    need("ROW");
    need("(");
    std::set<std::string> columnNames;
    do {
      if (row->fields.size() >= lexed.options.limits.columnsPerQuery)
        fail("ROW declaration exceeds the column limit", DiagnosticCode::ResourceLimit);
      const auto nameOrigin = token().range;
      MariaDbRowField field;
      field.name = name(false);
      if (!columnNames.insert(asciiUpper(field.name)).second)
        failAt(nameOrigin, "duplicate field in a ROW declaration: " + field.name, DiagnosticCode::DuplicateAlias);
      if ((is("TYPE") && is("OF", 1)) || (is("ROW") && is("TYPE", 1) && is("OF", 2)))
        fail("a ROW field requires a declared scalar type");
      const bool completingType = atCompletionSite();
      ProceduralSymbolId unused = 0;
      field.type = type(unused);
      if (completingType) {
        completionSite->mariaDbAnchorType = false;
        completionSite->declarationType = true;
      }
      if (eat("CHARACTER")) {
        need("SET");
        field.characterSet = name(false);
      } else if (eat("CHARSET")) {
        field.characterSet = name(false);
      }
      if (eat("COLLATE")) field.collation = name(false);
      row->fields.push_back(std::move(field));
    } while (eat(","));
    need(")");
    row->origin.end = tokens[at - 1].range.end;
    BasicTypeSpec<std::vector<std::string>> syntax;
    syntax.name = {"ROW"};
    syntax.origin = row->origin;
    output = std::move(row);
    return syntax;
  }
  BasicTypeSpec<std::vector<std::string>> type(ProceduralSymbolId &typeSource,
                                               TypeUse use = TypeUse::Declaration,
                                               ProceduralCursorId *rowCursor = nullptr,
                                               std::vector<std::string> *sourceFields = nullptr,
                                               bool routineResult = false,
                                               std::shared_ptr<const MariaDbRowType> *rowType = nullptr) {
    if (lexed.dialect == Dialect::MariaDB) {
      const auto feature = routineResult ? SqlFeature::MariaDbRowAndAnchoredResults : SqlFeature::MariaDbRowAndAnchoredTypes;
      if (completionSite && featureStatus(lexed.dialect, lexed.options, feature) == FeatureStatus::Available) {
        if (atCompletionSite()) completionSite->mariaDbAnchorType = true;
        else if ((is("TYPE") && token(1).range.begin == completionSite->offset) ||
                 (is("ROW") && is("TYPE", 1) && token(2).range.begin == completionSite->offset))
          completionSite->keywords = {"OF"};
        else if (is("ROW") && token(1).range.begin == completionSite->offset)
          completionSite->keywords = {"TYPE OF"};
      }
      if ((is("TYPE") && is("OF", 1)) || (is("ROW") && is("TYPE", 1) && is("OF", 2)))
        return mariaDbAnchor(typeSource, rowCursor, routineResult);
      if (is("ROW") && is("(", 1)) {
        if (!rowType) fail("a nested ROW declaration requires a scalar field type");
        return mariaDbRow(*rowType, routineResult);
      }
    }
    if (lexed.dialect == Dialect::SQLServer && use == TypeUse::Declaration && is("CURSOR")) {
      BasicTypeSpec<std::vector<std::string>> result;
      result.name = {"CURSOR"};
      result.origin = take().range;
      return result;
    }
    const auto begin=token().range.begin, diagnostics=lexed.diagnostics.size();
    if(!typeParser){typeParser=createParser(lexed);typeParser->setTypeTokenStream(tokens);}
    try {
      auto syntax=typeParser->parseTypeAt(begin);
      auto result=lowerTypeSpec(lexed,syntax);
      const bool pg = lexed.dialect == Dialect::PostgreSQL;
      const bool oracle = lexed.dialect == Dialect::Oracle;
      const bool supportsCursorAnchor = oracle || mariaOracle() || out.ast.edbSpl;
      const bool anchored = pg || supportsCursorAnchor;
      const bool rowAllowed = oracle || use == TypeUse::Declaration;
      const bool localAllowed = oracle || use == TypeUse::Declaration;
      if (anchored && completionSite && completionSite->offset >= begin &&
          completionSite->offset < result.origin.end) {
        completionSite->declarationType = true;
        completionSite->anchorCanBeRow = rowAllowed;
        completionSite->anchorLocalAllowed = localAllowed;
        completionSite->anchorCursorAllowed = supportsCursorAnchor && rowCursor;
      }
      while (token().kind != TokenKind::End && token().range.begin < result.origin.end) take();
      if (anchored && eat("%")) {
        if (!result.arguments.empty() || !result.modifiers.empty() || result.intervalType ||
            result.arrayDimensions || result.lengthSemantics)
          failAt(result.origin, "an anchored declaration requires a plain reference name", DiagnosticCode::ExpectedToken);
        const auto local = !localAllowed ? 0 : result.name.size() == 1 ? find(result.name.front()) :
            result.name.size() == 2 ? qualifiedLocal(result.name[0], result.name[1]) : 0;
        const auto cursor = !supportsCursorAnchor || local ? 0 : result.name.size() == 1 ? oracleVisibleCursor(result.name.front()) :
            result.name.size() == 2 ? oracleVisibleCursor(result.name[1], result.name[0]) : 0;
        if (completionSite && completionSite->offset == token().range.begin) {
          completionSite->anchorSuffix = true;
          completionSite->anchorCanBeRow = rowAllowed && result.name.size() <= 2;
          if (supportsCursorAnchor && cursor) completionSite->anchorCanBeColumn = false;
          if (oracle && local)
            completionSite->anchorCanBeRow = out.ast.symbols[local].oracleRefCursorType &&
                out.ast.oracleRefCursorTypes[out.ast.symbols[local].oracleRefCursorType].result.has_value();
          if (oracle && completionSite->oracleRefCursorReturn) {
            completionSite->anchorCanBeColumn = local && out.ast.symbols[local].record;
          }
        }
        if (eat("TYPE")) {
          result.anchor = TypeAnchor::Type;
          if (localAllowed) {
            typeSource = local;
            if ((oracle || out.ast.edbSpl) && sourceFields && !typeSource && result.name.size() >= 2) {
              const auto scoped = result.name.size() >= 3 ? qualifiedLocal(result.name[0], result.name[1]) : 0;
              const auto owner = scoped ? scoped : find(result.name[0]);
              if (owner && out.ast.symbols[owner].record) {
                typeSource = owner;
                sourceFields->assign(result.name.begin() + (scoped ? 2 : 1), result.name.end());
              }
            }
          }
          if (supportsCursorAnchor && !typeSource &&
              (cursor || oracleVisibleCursor(result.name.front()) ||
               (result.name.size() > 2 && oracleVisibleCursor(result.name[1], result.name[0]))))
            failAt(result.origin, "%TYPE needs a variable or record field; an explicit cursor has %ROWTYPE",
                   DiagnosticCode::InvalidQueryShape);
          if (result.name.size() == 1 && !typeSource)
            recordDiagnostic(out, lexed.options.limits.diagnostics,
                {DiagnosticCode::UnknownColumn, result.origin,
                 "undeclared variable in %TYPE reference: " + result.name.front()});
        } else {
          need("ROWTYPE");
          if (!rowAllowed || result.name.size() > 2)
            failAt(result.origin, "%ROWTYPE requires a table or view in a local declaration", DiagnosticCode::ExpectedToken);
          result.anchor = TypeAnchor::RowType;
          if (supportsCursorAnchor && rowCursor) {
            *rowCursor = cursor;
            if (local) {
              if (!oracleRefcursor(out.ast.symbols[local]))
                failAt(result.origin, "%ROWTYPE requires a table, view or cursor; this name is a local variable",
                       DiagnosticCode::InvalidQueryShape);
              const auto typeId = out.ast.symbols[local].oracleRefCursorType;
              if (!typeId || !out.ast.oracleRefCursorTypes[typeId].result)
                failAt(result.origin, "a weak cursor variable does not have a %ROWTYPE",
                       DiagnosticCode::InvalidQueryShape);
              typeSource = local;
            }
          }
        }
        if (pg && (is("ARRAY") || is("["))) {
          if (use != TypeUse::Declaration)
            fail("array decoration on %TYPE is only valid in PL/pgSQL declarations");
          if (!lexed.options.postgresAtLeast(17))
            fail("array decoration on %TYPE or %ROWTYPE requires PostgreSQL 17 or later",
                 DiagnosticCode::UnsupportedVersion);
          const bool array = eat("ARRAY");
          while (eat("[")) {
            if (token().kind == TokenKind::Number) take();
            need("]");
            if (++result.arrayDimensions > 6)
              fail("too many array dimensions", DiagnosticCode::InvalidQueryShape);
          }
          if (array && !result.arrayDimensions) result.arrayDimensions = 1;
        }
        result.origin.end = tokens[at - 1].range.end;
        return result;
      }
      if (out.ast.edbSpl && result.name.size() >= 2 && result.name.size() <= 3) {
        const std::vector<std::string> package(result.name.begin(), result.name.end() - 1);
        importEdbPackageTypes(package, result.origin, false);
      }
      const auto resolved = resolveDeclaredType(result, lexed.model.sourceProfile(), use);
      if (!resolved.error.empty()) {
        out.diagnostics.push_back({DiagnosticCode::InvalidQueryShape, result.origin, resolved.error});
        throw Failure{};
      }
      return result;
    }catch(const ParseFailure &) {
      for(std::size_t i=diagnostics;i<lexed.diagnostics.size();++i)out.diagnostics.push_back(lexed.diagnostics[i]);
      throw Failure{};
    }
  }

  bool recordType(const BasicTypeSpec<std::vector<std::string>> &type,
                  ProceduralSymbolId source) const {
    if (type.arrayDimensions) return false;
    if (type.anchor == TypeAnchor::RowType) return true;
    if (source) return out.ast.symbols[source].record;
    return
        (lexed.dialect == Dialect::PostgreSQL && type.anchor == TypeAnchor::None &&
         !type.name.empty() && type.name.back() == "record" &&
         (type.name.size() == 1 || (type.name.size() == 2 && type.name.front() == "pg_catalog")));
  }
  void resolveOracleVariableType(ProceduralSymbol &symbol) const {
    if (lexed.dialect != Dialect::Oracle && !out.ast.edbSpl) return;
    if (!symbol.typeSourceFields.empty()) {
      const auto &source = out.ast.symbols[symbol.typeSource];
      auto id = source.oracleRecordType;
      bool anchoredRow = false;
      if (!id && source.oracleCursorRowType) {
        const auto shape = out.ast.oracleRefCursorTypes[source.oracleCursorRowType].shape;
        id = out.ast.oracleRefCursorTypes[shape].resultRecord;
      }
      for (std::size_t i = 0; i < symbol.typeSourceFields.size(); ++i) {
        if (!id) break;
        const auto &fields = out.ast.oracleRecordTypes[id].fields;
        const auto field = std::find_if(fields.begin(), fields.end(),
            [&](const auto &candidate) { return candidate.name == symbol.typeSourceFields[i]; });
        if (field == fields.end()) {
          id = 0;
          break;
        }
        id = field->recordType;
        anchoredRow = i + 1 == symbol.typeSourceFields.size() && field->type.anchor == TypeAnchor::RowType;
        symbol.oracleCollectionType = field->collectionType;
      }
      symbol.oracleRecordType = id;
      symbol.record = id != 0 || anchoredRow;
      return;
    }
    symbol.oracleRefCursorType = cursorVariableType(symbol.type, symbol.typeSource);
    symbol.oracleRecordType = oraclePlainType(symbol.type, OracleTypeKind::Record);
    symbol.oracleCollectionType = oraclePlainType(symbol.type, OracleTypeKind::Collection);
    if (symbol.oracleRecordType) symbol.record = true;
    if (!symbol.typeSource) return;
    const auto &source = out.ast.symbols[symbol.typeSource];
    if (symbol.type.anchor == TypeAnchor::RowType) {
      symbol.oracleCursorRowType = source.oracleRefCursorType;
    } else if (symbol.type.anchor == TypeAnchor::Type) {
      symbol.oracleCursorRowType = source.oracleCursorRowType;
      symbol.oracleRecordType = source.oracleRecordType;
      symbol.oracleCollectionType = source.oracleCollectionType;
      symbol.inheritedOracleCursor = !symbol.oracleRefCursorType && oracleRefcursor(source);
    }
  }
  void variableDeclaration(bool hasDeclare) {
    const auto begin = token().range.begin;
    if (hasDeclare)
      need("DECLARE");
    ProceduralSymbol v;
    if (lexed.dialect == Dialect::PostgreSQL && is("FOREACH"))
      fail("quote FOREACH when using it as a PL/pgSQL variable name");
    if (lexed.dialect == Dialect::SQLServer && token().kind != TokenKind::Parameter)
      fail("expected a local SQL Server variable beginning with @");
    std::vector<std::string> names{name()};
    while (mysql(lexed.dialect) && eat(",")) {
      if (names.size() >= lexed.options.limits.columnsPerQuery)
        fail("variable declaration exceeds the column limit", DiagnosticCode::ResourceLimit);
      names.push_back(name());
    }
    v.kind = SymbolKind::Variable;
    v.origin = {begin, token().range.begin};
    v.constant = lexed.dialect == Dialect::Oracle && eat("CONSTANT");
    if (lexed.dialect == Dialect::SQLServer) eat("AS");
    v.type = type(v.typeSource, TypeUse::Declaration, &v.typeCursor, &v.typeSourceFields, false, &v.mariaDbRowType);
    v.record = v.mariaDbRowType || (v.typeSourceFields.empty() && recordType(v.type, v.typeSource));
    resolveOracleVariableType(v);
    if (v.typeSource && v.record) v.typeCursor = out.ast.symbols[v.typeSource].typeCursor;
    if (lexed.dialect == Dialect::Oracle) {
      oracleTypeKeywords({"NOT NULL", "DEFAULT"});
      if (eat("NOT")) {
        oracleTypeKeywords({"NULL"});
        need("NULL");
        v.oracleNotNull = true;
        oracleTypeKeywords({"DEFAULT"});
      }
    }
    const bool sqlServer = lexed.dialect == Dialect::SQLServer;
    if (eat("DEFAULT") || eat(":=") || (!mariaOracle() && eat("=")))
      v.initializer = sqlServer ? expressionUntil(sqlServerDeclarationStops()) : statementExpression(true);
    const bool completingOracleInitializer = lexed.dialect == Dialect::Oracle && completionSite &&
        completionSite->offset >= v.initializer.begin && completionSite->offset < v.initializer.end;
    if (completingOracleInitializer) completionSite->oracleScalarInitializer = true;
    if (v.constant && v.initializer.begin == v.initializer.end)
      fail("a PL/SQL constant requires an initializer");
    v.origin.end = token().range.begin;
    if (!sqlServer || !is(",")) statementEnd(true);
    for (auto &spelling : names) {
      v.name = std::move(spelling);
      ProceduralAstNode n;
      n.kind = ProceduralKind::Declare;
      n.scope = scope;
      n.target = declare(v);
      n.expression = v.initializer;
      n.origin = {begin, tokens[at - 1].range.end};
      pendingDeclarations.push_back(node(std::move(n)));
    }
  }
  void firebirdDeclarationType(ProceduralSymbol &symbol, TypeUse use) {
    if (is("TYPE") && is("OF", 1) && is("COLUMN", 2)) {
      symbol.type.origin.begin = take().range.begin;
      take();
      take();
      symbol.type.name = qualified();
      if (symbol.type.name.size() != 2) fail("TYPE OF COLUMN requires relation.column");
      symbol.type.anchor = TypeAnchor::Type;
      symbol.type.origin.end = tokens[at - 1].range.end;
    } else {
      symbol.type = type(symbol.typeSource, use);
    }
    if (eat("NOT")) {
      need("NULL");
      symbol.firebirdNotNull = true;
    }
    if (eat("COLLATE")) symbol.firebirdCollation = name(false);
  }
  SourceRange firebirdInitializer(const std::set<std::string> &stops) {
    const auto first = at;
    const auto range = expressionUntil(stops);
    std::size_t literal = first;
    const auto leading = structuralSpelling(tokens[first]);
    if (leading == "+" || leading == "-") ++literal;
    if (literal + 1 == at && tokens[literal].kind == TokenKind::Number) return range;
    if (first + 2 == at && (leading == "DATE" || leading == "TIME" || leading == "TIMESTAMP") &&
        tokens[first + 1].kind == TokenKind::String) return range;
    if (first + 1 == at && (tokens[first].kind == TokenKind::String || leading == "NULL" ||
        leading == "TRUE" || leading == "FALSE" || firebirdContextVariable(leading))) return range;
    failAt(range, "Firebird defaults require a literal or a context variable", DiagnosticCode::InvalidQueryShape);
  }
  void firebirdVariable() {
    const auto begin = take().range.begin;
    eat("VARIABLE");
    ProceduralSymbol symbol;
    symbol.name = name();
    symbol.origin.begin = begin;
    firebirdDeclarationType(symbol, TypeUse::Declaration);
    if (eat("DEFAULT") || eat("=")) symbol.initializer = firebirdInitializer({";"});
    symbol.origin.end = token().range.begin;
    need(";");
    if (findInScope(out.ast.scopes[scope].parent, symbol.name))
      failAt(symbol.origin, "Firebird local variable duplicates a module parameter", DiagnosticCode::DuplicateAlias);
    ProceduralAstNode declaration;
    declaration.kind = ProceduralKind::Declare;
    declaration.scope = scope;
    declaration.origin = {begin, tokens[at - 1].range.end};
    declaration.expression = symbol.initializer;
    declaration.target = declare(std::move(symbol));
    pendingDeclarations.push_back(node(std::move(declaration)));
  }
  void oracleTypeKeywords(std::initializer_list<const char *> words) {
    if (completionSite && completionSite->offset == token().range.begin)
      completionSite->keywords.assign(words.begin(), words.end());
  }
  std::uint32_t oracleRecordDeclaration(ProceduralAstNode declaration, std::string name, SourceRange origin) {
    OracleRecordType record;
    record.scope = scope;
    record.name = std::move(name);
    record.origin = origin;
    declaration.kind = ProceduralKind::OracleRecordDeclaration;
    need("(");
    std::set<std::string> fields;
    do {
      if (record.fields.size() >= lexed.options.limits.columnsPerQuery)
        fail("RECORD field count exceeds the column limit", DiagnosticCode::ResourceLimit);
      OracleRecordField field;
      field.origin = token().range;
      field.name = this->name();
      if (!fields.insert(field.name).second)
        failAt(field.origin, "duplicate PL/SQL record field: " + field.name, DiagnosticCode::DuplicateAlias);
      field.type = type(field.typeSource, TypeUse::Declaration, &field.typeCursor, &field.typeSourceFields);
      ProceduralSymbol typed;
      typed.type = field.type;
      typed.typeSource = field.typeSource;
      typed.typeSourceFields = field.typeSourceFields;
      resolveOracleVariableType(typed);
      field.recordType = typed.oracleRecordType;
      field.collectionType = typed.oracleCollectionType;
      oracleTypeKeywords({"NOT NULL", "DEFAULT"});
      if (eat("NOT")) {
        oracleTypeKeywords({"NULL"});
        need("NULL");
        field.notNull = true;
        oracleTypeKeywords({"DEFAULT"});
      }
      if (eat("DEFAULT") || eat(":=")) {
        ProceduralAstNode initializer;
        initializer.kind = ProceduralKind::OracleRecordFieldDefault;
        initializer.scope = scope;
        const bool nullOnly = is("NULL") && (is(",", 1) || is(")", 1));
        initializer.origin = initializer.expression = expressionUntil({",", ")"});
        if (field.notNull && nullOnly)
          failAt(initializer.origin, "a NOT NULL record field cannot default to NULL",
                 DiagnosticCode::InvalidQueryShape);
        field.initializer = node(std::move(initializer));
      } else if (field.notNull) {
        failAt(field.origin, "a NOT NULL record field requires an initializer",
               DiagnosticCode::InvalidQueryShape);
      }
      field.origin.end = tokens[at - 1].range.end;
      record.fields.push_back(std::move(field));
    } while (eat(","));
    need(")");
    need(";");
    record.origin.end = declaration.origin.end = tokens[at - 1].range.end;
    const auto id = static_cast<OracleRecordTypeId>(out.ast.oracleRecordTypes.size());
    oracleTypes.emplace(std::make_pair(scope, record.name), OracleTypeReference{OracleTypeKind::Record, id});
    out.ast.oracleRecordTypes.push_back(std::move(record));
    out.ast.scopes[scope].oracleRecordTypes.push_back(id);
    declaration.oracleRecord = id;
    return node(std::move(declaration));
  }
  std::uint32_t oracleCollectionDeclaration(ProceduralAstNode declaration, std::string name, SourceRange origin) {
    OracleCollectionType collection;
    collection.scope = scope;
    collection.name = std::move(name);
    collection.origin = origin;
    const bool varying = eat("VARYING");
    if (varying || eat("VARRAY")) {
      if (varying) need("ARRAY");
      need("(");
      const auto size = token();
      std::int32_t maximum = 0;
      const auto end = size.value.data() + size.value.size();
      const auto parsed = std::from_chars(size.value.data(), end, maximum);
      if (size.kind != TokenKind::Number || parsed.ec != std::errc{} || parsed.ptr != end || maximum <= 0)
        failAt(size.range, "VARRAY capacity must be an integer from 1 through 2147483647",
               DiagnosticCode::InvalidQueryShape);
      take();
      collection.varrayLimit = static_cast<std::uint32_t>(maximum);
      need(")");
    } else need("TABLE");
    oracleTypeKeywords({"OF"});
    need("OF");
    collection.element = type(collection.elementSource, TypeUse::Declaration, &collection.elementCursor,
                              &collection.elementSourceFields);
    ProceduralSymbol element;
    element.type = collection.element;
    element.typeSource = collection.elementSource;
    element.typeSourceFields = collection.elementSourceFields;
    resolveOracleVariableType(element);
    if (oracleRefcursor(element))
      failAt(collection.element.origin, "PL/SQL collections cannot contain REF CURSOR variables",
             DiagnosticCode::InvalidQueryShape);
    collection.elementRecord = element.oracleRecordType;
    collection.elementCollection = element.oracleCollectionType;
    oracleTypeKeywords(collection.varrayLimit ? std::initializer_list<const char *>{"NOT NULL"} :
                                                std::initializer_list<const char *>{"NOT NULL", "INDEX BY"});
    if (eat("NOT")) {
      oracleTypeKeywords({"NULL"});
      need("NULL");
      collection.elementNotNull = true;
    }
    if (!collection.varrayLimit && eat("INDEX")) {
      oracleTypeKeywords({"BY"});
      need("BY");
      collection.index = type(collection.indexSource, TypeUse::Declaration, nullptr,
                              &collection.indexSourceFields);
      const auto &index = *collection.index;
      if (index.anchor == TypeAnchor::None) {
        const auto name = index.name.size() == 1 ? index.name.front() : std::string{};
        const bool integer = name == "PLS_INTEGER" || name == "BINARY_INTEGER";
        const bool sizedString = name == "VARCHAR2" || name == "VARCHAR" || name == "STRING";
        const bool valid = integer ? index.arguments.empty() : sizedString ? index.arguments.size() == 1 :
            name == "LONG" && index.arguments.empty();
        if (!valid)
          failAt(index.origin, "INDEX BY requires PLS_INTEGER, BINARY_INTEGER, or a supported string type",
                 DiagnosticCode::InvalidQueryShape);
      }
    }
    need(";");
    collection.origin.end = declaration.origin.end = tokens[at - 1].range.end;
    const auto id = static_cast<OracleCollectionTypeId>(out.ast.oracleCollectionTypes.size());
    oracleTypes.emplace(std::make_pair(scope, collection.name), OracleTypeReference{OracleTypeKind::Collection, id});
    out.ast.scopes[scope].oracleCollectionTypes.push_back(id);
    out.ast.oracleCollectionTypes.push_back(std::move(collection));
    declaration.kind = ProceduralKind::OracleCollectionDeclaration;
    declaration.oracleCollection = id;
    return node(std::move(declaration));
  }
  std::uint32_t oracleTypeDeclaration() {
    ProceduralAstNode declaration;
    declaration.scope = scope;
    declaration.origin.begin = take().range.begin;
    const auto origin = token().range;
    auto spelling = name();
    const auto key = std::make_pair(scope, spelling);
    const auto &symbols = out.ast.scopes[scope].symbols;
    if (oracleTypes.count(key) || cursors.count(key) ||
        std::any_of(symbols.begin(), symbols.end(), [&](auto id) {
          return out.ast.symbols[id].name == spelling;
        }))
      failAt(origin, "duplicate PL/SQL identifier: " + spelling, DiagnosticCode::DuplicateAlias);
    oracleTypeKeywords({"IS"});
    need("IS");
    if (lexed.options.extension == SqlExtension::None)
      oracleTypeKeywords({"REF CURSOR", "RECORD", "TABLE OF", "VARRAY", "VARYING ARRAY"});
    else oracleTypeKeywords({"REF CURSOR", "RECORD"});
    if (eat("RECORD")) return oracleRecordDeclaration(std::move(declaration), std::move(spelling), origin);
    if (lexed.options.extension == SqlExtension::None && (is("VARRAY") || is("VARYING") || is("TABLE")))
      return oracleCollectionDeclaration(std::move(declaration), std::move(spelling), origin);
    declaration.kind = ProceduralKind::OracleRefCursorDeclaration;
    OracleRefCursorType definition;
    definition.scope = scope;
    definition.origin = origin;
    definition.name = std::move(spelling);
    need("REF");
    oracleTypeKeywords({"CURSOR"});
    need("CURSOR");
    oracleTypeKeywords({"RETURN"});
    const auto id = static_cast<OracleRefCursorTypeId>(out.ast.oracleRefCursorTypes.size());
    if (eat("RETURN")) {
      if (completionSite && completionSite->offset >= token().range.begin) {
        // A RETURN row reference is a name with at most two qualifiers
        // and an optional %TYPE or %ROWTYPE suffix.
        for (std::size_t i = 0; i < 7; ++i) {
          const auto &part = token(i);
          if (part.kind == TokenKind::End || is(";", i) || part.range.begin > completionSite->offset) break;
          if (part.range.begin == completionSite->offset) {
            completionSite->oracleRefCursorReturn = true;
            break;
          }
        }
      }
      definition.result = type(definition.resultSymbol, TypeUse::Declaration, &definition.resultCursor);
      const auto &result = *definition.result;
      if (result.anchor == TypeAnchor::None) {
        definition.resultRecord = oraclePlainType(result, OracleTypeKind::Record);
        ProceduralSymbol builtin;
        builtin.type = result;
        const auto resolved = resolveDeclaredType(result, Dialect::Oracle, TypeUse::Declaration);
        if (!definition.resultRecord && (cursorVariableType(result, 0) || oracleRefcursor(builtin) ||
            !result.arguments.empty() || resolved.type.family != TypeFamily::Unknown))
          failAt(result.origin, "REF CURSOR RETURN requires a record type", DiagnosticCode::InvalidQueryShape);
      }
      definition.shape = id;
      if (definition.resultSymbol) {
        const auto &source = out.ast.symbols[definition.resultSymbol];
        if (result.anchor == TypeAnchor::Type && !source.record)
          failAt(result.origin, "REF CURSOR RETURN %TYPE requires a record variable",
                 DiagnosticCode::InvalidQueryShape);
        const auto row = result.anchor == TypeAnchor::Type ? source.oracleCursorRowType
                                                           : source.oracleRefCursorType;
        if (row) definition.shape = out.ast.oracleRefCursorTypes[row].shape;
        if (result.anchor == TypeAnchor::Type) definition.resultCursor = source.typeCursor;
      } else if (result.anchor == TypeAnchor::Type) {
        failAt(result.origin, "REF CURSOR RETURN %TYPE requires a record variable",
               DiagnosticCode::InvalidQueryShape);
      }
    }
    need(";");
    definition.origin.end = declaration.origin.end = tokens[at - 1].range.end;
    declaration.oracleRefCursor = id;
    oracleTypes.emplace(key, OracleTypeReference{OracleTypeKind::RefCursor, id});
    out.ast.oracleRefCursorTypes.push_back(std::move(definition));
    out.ast.scopes[scope].oracleRefCursorTypes.push_back(id);
    return node(std::move(declaration));
  }
  enum class MySqlConditionUse { Declaration, Handler, Signal };
  ExceptionCondition mysqlConditionValue(MySqlConditionUse use) {
    using Kind = ExceptionConditionKind;
    ExceptionCondition condition;
    condition.origin.begin = token().range.begin;
    if (eat("SQLSTATE")) {
      if (use==MySqlConditionUse::Signal) completionKeywords({"VALUE"});
      eat("VALUE");
      if (token().kind != TokenKind::String || !validMySqlSignalState(token().value))
        fail("MySQL SQLSTATE needs a five-character uppercase error or warning code",
             DiagnosticCode::InvalidQueryShape);
      condition.kind = Kind::SqlState;
      condition.sqlState = take().value;
    } else if (use!=MySqlConditionUse::Signal && token().kind == TokenKind::Number) {
      const auto &spelling = token().value;
      const auto *end = spelling.data() + spelling.size();
      const auto converted = std::from_chars(spelling.data(), end, condition.errorCode);
      if (converted.ec != std::errc{} || converted.ptr != end || !condition.errorCode)
        fail("MySQL handler requires a positive integer error code", DiagnosticCode::InvalidQueryShape);
      condition.kind = Kind::MySqlErrorCode;
      take();
    } else {
      if (use==MySqlConditionUse::Declaration)
        fail("expected a SQLSTATE or MySQL error code after CONDITION FOR");
      if (use==MySqlConditionUse::Handler && eat("SQLWARNING")) condition.kind = Kind::SqlWarning;
      else if (use==MySqlConditionUse::Handler && eat("SQLEXCEPTION")) condition.kind = Kind::SqlException;
      else if (use==MySqlConditionUse::Handler && eat("NOT")) {
        need("FOUND");
        condition.kind = Kind::NotFound;
      } else {
        condition.kind = Kind::Named;
        condition.name = {name()};
      }
    }
    condition.origin.end = tokens[at - 1].range.end;
    return condition;
  }
  std::uint32_t mysqlConditionDeclaration(bool header = false) {
    ProceduralAstNode declaration;
    declaration.origin.begin = token().range.begin;
    if (!header) need("DECLARE");
    declaration.kind = ProceduralKind::MySqlCondition;
    declaration.scope = scope;
    declaration.conditionName = name();
    need("CONDITION");
    need("FOR");
    auto condition = mysqlConditionValue(MySqlConditionUse::Declaration);
    const auto key = std::make_pair(scope, declaration.conditionName);
    if (!mysqlConditions.emplace(key, condition).second)
      failAt({declaration.origin.begin, condition.origin.end},
             "duplicate MySQL condition declaration: " + declaration.conditionName,
             DiagnosticCode::DuplicateAlias);
    declaration.conditions.push_back(std::move(condition));
    statementEnd();
    declaration.origin.end = tokens[at - 1].range.end;
    return node(std::move(declaration));
  }
  using HandlerKey = std::tuple<ExceptionConditionKind, std::uint32_t, std::string>;
  HandlerKey mysqlHandlerKey(const ExceptionCondition &condition) {
    const auto key = [](const ExceptionCondition &c) {
      return HandlerKey{c.kind, c.errorCode, c.sqlState};
    };
    return key(condition.kind == ExceptionConditionKind::Named ? namedMySqlCondition(condition) : condition);
  }
  const ExceptionCondition &namedMySqlCondition(const ExceptionCondition &condition) {
    for (auto block = scope; block; block = out.ast.scopes[block].parent) {
      const auto found = mysqlConditions.find({block, condition.name.front()});
      if (found != mysqlConditions.end()) return found->second;
    }
    failAt(condition.origin, "undeclared MySQL condition: " + condition.name.front(),
           DiagnosticCode::InvalidQueryShape);
  }
  ExceptionCondition mariaPlCondition(bool handler) {
    using Kind = ExceptionConditionKind;
    static constexpr std::pair<std::string_view, std::uint32_t> predefined[]{
        {"no_data_found", 1329}, {"too_many_rows", 1172},
        {"dup_val_on_index", 1062}, {"invalid_cursor", 1326}};
    if (atCompletionSite()) {
      completionSite->keywords = {"SQLSTATE"};
      if (handler)
        completionSite->keywords.insert(completionSite->keywords.end(),
            {"OTHERS", "NOT FOUND", "SQLWARNING", "SQLEXCEPTION"});
      for (const auto &[name, code] : predefined)
        completionSite->conditionNames.emplace_back(name);
      std::set<std::string> seen;
      for (auto block = scope; block; block = out.ast.scopes[block].parent)
        for (auto entry = mysqlConditions.lower_bound({block, {}});
             entry != mysqlConditions.end() && entry->first.first == block; ++entry) {
          checkStop(lexed);
          if (seen.insert(entry->first.second).second && completionSite->conditionNames.size() < 1024)
            completionSite->conditionNames.push_back(entry->first.second);
        }
    }
    if (handler && is("OTHERS")) {
      ExceptionCondition condition;
      condition.kind = Kind::Others;
      condition.origin = take().range;
      return condition;
    }
    if (!handler && is("OTHERS")) fail("RAISE requires a named condition or SQLSTATE");
    auto condition = mysqlConditionValue(handler ? MySqlConditionUse::Handler : MySqlConditionUse::Signal);
    if (condition.kind != Kind::Named) return condition;
    const auto origin = condition.origin;
    const auto spelling = condition.name.front();
    for (auto block = scope; block; block = out.ast.scopes[block].parent)
      if (auto found = mysqlConditions.find({block, spelling}); found != mysqlConditions.end()) {
        condition = found->second;
        condition.name = {spelling};
        condition.origin = origin;
        return condition;
      }
    for (const auto &[name, code] : predefined)
      if (name == spelling) {
        condition.kind = Kind::MySqlErrorCode;
        condition.errorCode = code;
        return condition;
      }
    failAt(origin, "undeclared MariaDB condition: " + spelling, DiagnosticCode::InvalidQueryShape);
  }
  void mysqlSignal(ProceduralAstNode &n) {
    const bool resignal=eat("RESIGNAL");
    if (!resignal) need("SIGNAL");
    n.kind=resignal?ProceduralKind::MySqlResignal:ProceduralKind::MySqlSignal;
    if (atCompletionSite()) {
      completionSite->keywords={"SQLSTATE"};
      if (resignal) completionSite->keywords.push_back("SET");
      std::set<std::string> seen;
      for (auto block=scope;block;block=out.ast.scopes[block].parent) {
        for (auto it=mysqlConditions.lower_bound({block,{}});
             it!=mysqlConditions.end() && it->first.first==block;++it) {
          checkStop(lexed);
          if (seen.insert(it->first.second).second && it->second.kind==ExceptionConditionKind::SqlState &&
              completionSite->conditionNames.size()<1024)
            completionSite->conditionNames.push_back(it->first.second);
        }
      }
    }
    if (!resignal || (!is("SET") && !is(";"))) {
      auto condition=mysqlConditionValue(MySqlConditionUse::Signal);
      if (condition.kind==ExceptionConditionKind::Named &&
          namedMySqlCondition(condition).kind!=ExceptionConditionKind::SqlState)
        failAt(condition.origin,"SIGNAL and RESIGNAL require a condition declared with SQLSTATE",
               DiagnosticCode::InvalidQueryShape);
      n.conditions.push_back(std::move(condition));
      completionKeywords({"SET"});
    }
    if (eat("SET")) {
      std::set<MySqlDiagnosticField> seen;
      do {
        if (atCompletionSite()) {
          completionSite->keywords.clear();
          for (const auto &field:mysqlDiagnosticFields)
            if (field.use==MySqlDiagnosticUse::SignalAndCondition && !seen.count(field.id))
              completionSite->keywords.push_back(field.spelling);
        }
        const auto field=std::find_if(std::begin(mysqlDiagnosticFields),std::end(mysqlDiagnosticFields),
            [&](const auto &candidate) {
              return candidate.use==MySqlDiagnosticUse::SignalAndCondition && is(candidate.spelling);
            });
        if (field==std::end(mysqlDiagnosticFields)) fail("unknown SIGNAL condition information field");
        const auto fieldToken=take();
        if (!seen.insert(field->id).second)
          failAt(fieldToken.range,"duplicate SIGNAL condition information field",DiagnosticCode::InvalidQueryShape);
        need("=");
        if (is("NULL"))
          fail("SIGNAL condition information cannot be NULL",DiagnosticCode::InvalidQueryShape);
        const auto value=mysqlDiagnosticValue("SIGNAL field");
        if (!is(",") && !is(";"))
          fail("SIGNAL requires a simple literal or variable",DiagnosticCode::UnsupportedSyntax);
        ProceduralAstNode item;
        item.kind=ProceduralKind::MySqlSignalValue;
        item.scope=scope;
        item.origin={fieldToken.range.begin,value.range.end};
        item.expression=value.range;
        item.mysqlSignalField=field->id;
        n.children.push_back(node(std::move(item)));
      } while (eat(","));
    }
    statementEnd();
  }
  std::uint32_t mysqlHandlerDeclaration(std::set<HandlerKey> &registered) {
    ProceduralAstNode handler;
    handler.origin.begin = take().range.begin;
    handler.kind = ProceduralKind::MySqlHandler;
    handler.scope = scope;
    if (eat("CONTINUE")) handler.mysqlHandlerMode = MySqlHandlerMode::Continue;
    else if (eat("EXIT")) handler.mysqlHandlerMode = MySqlHandlerMode::Exit;
    else fail("MySQL handlers support CONTINUE or EXIT", DiagnosticCode::UnsupportedSyntax);
    need("HANDLER");
    need("FOR");
    do {
      auto condition = mysqlConditionValue(MySqlConditionUse::Handler);
      if (!registered.insert(mysqlHandlerKey(condition)).second)
        failAt(condition.origin, "duplicate handler condition in the same block", DiagnosticCode::InvalidQueryShape);
      if (registered.size() > 1024)
        failAt(condition.origin, "MySQL handler condition budget exceeded", DiagnosticCode::ResourceLimit);
      handler.conditions.push_back(std::move(condition));
    } while (eat(","));
    // Handler bodies see enclosing declarations. Their jump labels start
    // in a new scope and any labels they declare stay local to the handler.
    auto enclosingTargets=std::move(jumpTargets);
    jumpTargets.clear();
    handler.children.push_back(statement());
    jumpTargets=std::move(enclosingTargets);
    handler.origin.end = tokens[at - 1].range.end;
    return node(std::move(handler));
  }
  std::vector<std::uint32_t> pendingDeclarations;
  void requireUnusedLoopLabel(const std::string &label,std::size_t begin) {
    if (!label.empty() && std::any_of(jumpTargets.begin(),jumpTargets.end(),[&](const auto &target) {
          return target.label==label;
        }))
      failAt({begin,token().range.begin},"duplicate active label: "+label,DiagnosticCode::DuplicateAlias);
  }
  void beginLoop(ProceduralAstNode &node) {
    if (mysql(lexed.dialect) || firebird()) requireUnusedLoopLabel(node.loopLabel, node.origin.begin);
    node.loop=++lastLoop;
    jumpTargets.push_back({node.loop,node.scope,node.loopLabel});
  }
  void endLoop(const ProceduralAstNode &node, const std::string &keyword) {
    need("END");
    need(keyword);
    if (completionSite && token().range.begin == completionSite->offset) {
      completionSite->labelTarget = true;
      if (!node.loopLabel.empty()) completionSite->labels.emplace_back(node.loopLabel, true);
    }
    if (!is(";")) {
      const auto at = token().range;
      if (node.loopLabel.empty() || name() != node.loopLabel)
        failAt(at, "end loop label does not match its declaration", DiagnosticCode::InvalidQueryShape);
    }
    need(";");
    jumpTargets.pop_back();
  }
  bool mysqlBlockLabelAhead() const {
    return mysql(lexed.dialect) && (token().kind==TokenKind::Word || token().kind==TokenKind::Identifier) &&
        is(":",1) && is("BEGIN",2);
  }
  bool hasLabel() const {
    return lexed.dialect == Dialect::PostgreSQL ? is("<<") : is("<") && is("<", 1);
  }
  std::string readLabel() {
    if (lexed.dialect == Dialect::PostgreSQL) {
      need("<<");
      auto label = name();
      need(">>");
      return label;
    }
    need("<");
    need("<");
    auto label = name();
    need(">");
    need(">");
    return label;
  }
  std::string loopLabel(bool my, bool pl) {
    auto loopAt = [&](std::size_t n) {
      return is("LOOP", n) || is("WHILE", n) || (my && is("REPEAT", n)) || ((pl || firebird()) && is("FOR", n)) ||
             (lexed.dialect == Dialect::PostgreSQL && is("FOREACH", n)) ||
             (lexed.dialect == Dialect::Oracle && is("FORALL", n));
    };
    if ((my || firebird()) && is(":", 1) && loopAt(2)) {
      auto label = name();
      need(":");
      return label;
    }
    if (pl && hasLabel()) {
      const bool pg = lexed.dialect == Dialect::PostgreSQL;
      if ((pg && is(">>", 2) && loopAt(3)) ||
          (!pg && is(">", 3) && is(">", 4) && loopAt(5)))
        return readLabel();
    }
    return {};
  }
  void loopJump(ProceduralAstNode &node, bool my) {
    const auto jumpToken = take();
    const auto jump = structuralSpelling(jumpToken);
    node.kind = jump == "CONTINUE" || jump == "ITERATE" ? ProceduralKind::Continue : ProceduralKind::Exit;
    if (lexed.dialect == Dialect::SQLServer) {
      if (jumpTargets.empty())
        failAt(jumpToken.range, jump + " requires an enclosing WHILE", DiagnosticCode::InvalidQueryShape);
      node.loop = jumpTargets.back().id;
      statementEnd(true);
      return;
    }
    const auto labelRange = token().range;
    const bool iterate=node.kind==ProceduralKind::Continue;
    const bool breaks = firebird() && jump == "BREAK";
    if (!breaks && completionSite && labelRange.begin == completionSite->offset) {
      completionSite->labelTarget = true;
      if (!my && !firebird()) completionSite->keywords = {"WHEN"};
      for (auto it=jumpTargets.rbegin();it!=jumpTargets.rend();++it)
        if (!it->label.empty() && (!iterate || it->id))
          completionSite->labels.emplace_back(it->label,it->id!=0);
    }
    std::string label;
    if (my || (!breaks && !is(";") && (firebird() || !is("WHEN")))) label=name();
    const auto target=std::find_if(jumpTargets.rbegin(),jumpTargets.rend(),[&](const auto &candidate) {
      return (!iterate || candidate.id) && (label.empty() || candidate.label==label);
    });
    if (!label.empty() && !my && !firebird()) {
      const auto stop=target==jumpTargets.rend()?0:target->scope;
      for (auto visible = scope; visible && visible != stop; visible = out.ast.scopes[visible].parent) {
        if (out.ast.scopes[visible].label != label) continue;
        if (node.kind == ProceduralKind::Exit)
          failAt(labelRange, "EXIT to a block label needs a block-control mapping", DiagnosticCode::UnsupportedSyntax);
        failAt(labelRange, "CONTINUE requires a loop label", DiagnosticCode::InvalidQueryShape);
      }
    }
    if (target==jumpTargets.rend()) {
      failAt(label.empty()?jumpToken.range:labelRange,label.empty()
          ?"unlabeled jump requires an enclosing loop"
          :my?jump+" has no matching active label: "+label:"loop label is outside the active scope: "+label,
          DiagnosticCode::InvalidQueryShape);
    }
    if (target->id) node.loop=target->id;
    else node.blockTarget=target->scope;
    node.loopLabel = std::move(label);
    if (!my && !firebird() && eat("WHEN")) node.expression = expressionUntil({";"});
    need(";");
  }
  std::vector<std::uint32_t> list(const std::set<std::string> &ends,
                                  std::optional<RoutineEnd> closingKeyword = {}) {
    std::vector<std::uint32_t> result;
    while (token().kind != TokenKind::End) {
      if (completionSite && token().range.begin == completionSite->offset) {
        completionSite->statement = true;
        completionSite->closingKeyword = closingKeyword;
      }
      if (ends.count(structuralSpelling(token())))
        break;
      if (!firebird() && eat(";"))
        continue;
      if (!completionRecovery) {
        result.push_back(statement());
        continue;
      }
      const auto start = at, scopeCount = out.ast.scopes.size(), targetCount = jumpTargets.size();
      try {
        result.push_back(statement());
      } catch (const Failure &) {
        if (out.ast.scopes.size() != scopeCount || jumpTargets.size() != targetCount ||
            out.diagnostics.empty() ||
            out.diagnostics.size() >= std::min<std::size_t>(32, lexed.options.limits.diagnostics) ||
            out.diagnostics.back().code == DiagnosticCode::ResourceLimit)
          throw;
        // Recover only across a flat statement. Leave control markers to
        // the enclosing block and never infer declarations past a broken block.
        at = start;
        static const std::set<std::string> control{
            "BEGIN", "DECLARE", "IF", "THEN", "ELSE", "ELSIF", "ELSEIF",
            "EXCEPTION", "FOR", "WHILE", "LOOP", "REPEAT", "UNTIL", "CASE"};
        while (token().kind != TokenKind::End && !is(";") && !is("END") &&
               !ends.count(structuralSpelling(token()))) {
          if (control.count(structuralSpelling(token())))
            throw;
          take();
        }
        if (!eat(";") && at == start)
          throw;
      }
    }
    return result;
  }
  void firebirdExceptionHandlers(ProceduralAstNode &block, bool hasStatements) {
    while (is("WHEN")) {
      if (!hasStatements) fail("Firebird WHEN requires an executable statement before the handler");
      ProceduralAstNode handler;
      handler.kind = ProceduralKind::ExceptionHandler;
      handler.origin.begin = take().range.begin;
      completionKeywords({"ANY", "EXCEPTION", "SQLSTATE", "SQLCODE", "GDSCODE"});
      if (eat("ANY")) {
        ExceptionCondition condition;
        condition.kind = ExceptionConditionKind::Others;
        condition.origin = tokens[at - 1].range;
        handler.conditions.push_back(std::move(condition));
      } else {
        do {
          if (handler.conditions.size() >= lexed.options.limits.columnsPerQuery)
            fail("Firebird exception condition count exceeds the list limit", DiagnosticCode::ResourceLimit);
          completionKeywords({"EXCEPTION", "SQLSTATE", "SQLCODE", "GDSCODE"});
          ExceptionCondition condition;
          condition.origin.begin = token().range.begin;
          if (eat("EXCEPTION")) {
            condition.name = {name(false)};
          } else if (eat("SQLSTATE")) {
            condition.kind = ExceptionConditionKind::SqlState;
            condition.sqlState = sqlStateCode();
          } else if (eat("SQLCODE")) {
            condition.kind = ExceptionConditionKind::FirebirdSqlCode;
            const bool negative = eat("-");
            const auto &number = token();
            if (number.kind != TokenKind::Number) fail("Firebird SQLCODE requires a signed integer");
            unsigned magnitude = 0;
            const auto end = number.value.data() + number.value.size();
            const auto parsed = std::from_chars(number.value.data(), end, magnitude);
            if (parsed.ec != std::errc() || parsed.ptr != end || magnitude > (negative ? 32768u : 32767u))
              fail("Firebird SQLCODE is outside the signed 16-bit range", DiagnosticCode::InvalidQueryShape);
            condition.firebirdSqlCode = negative ? -static_cast<int>(magnitude) : static_cast<int>(magnitude);
            take();
          } else {
            need("GDSCODE");
            condition.kind = ExceptionConditionKind::FirebirdGdsCode;
            condition.name = {name(false)};
          }
          condition.origin.end = tokens[at - 1].range.end;
          handler.conditions.push_back(std::move(condition));
        } while (eat(","));
      }
      completionKeywords({"DO"});
      need("DO");
      handler.scope = enter();
      ++handlerDepth;
      handler.children.push_back(statement());
      --handlerDepth;
      leave();
      handler.origin.end = tokens[at - 1].range.end;
      block.handlers.push_back(node(std::move(handler)));
    }
  }
  void firebirdRaise(ProceduralAstNode &n) {
    if (eat(";")) {
      // Firebird permits the bare form outside a handler, where it has no effect.
      n.kind = ProceduralKind::Rethrow;
      return;
    }
    n.kind = ProceduralKind::FirebirdRaise;
    n.conditionName = name(false);
    completionKeywords({"USING"});
    if (eat("USING")) {
      need("(");
      do {
        if (n.children.size() >= 9)
          fail("Firebird EXCEPTION accepts at most nine substitution values", DiagnosticCode::InvalidQueryShape);
        ProceduralAstNode value;
        value.kind = ProceduralKind::DynamicSqlArgument;
        value.scope = scope;
        value.origin = value.expression = expressionUntil({",", ")"});
        n.children.push_back(node(std::move(value)));
      } while (eat(","));
      need(")");
    } else if (!is(";")) {
      n.expression = expressionUntil({";"});
    }
    need(";");
  }
  void exceptionHandlers(ProceduralAstNode &block) {
    const bool pg = lexed.dialect == Dialect::PostgreSQL;
    const bool oracle = lexed.dialect == Dialect::Oracle;
    const bool mariaPl = mariaOracle();
    if (!pg && !oracle && !mariaPl)
      fail("EXCEPTION blocks require a procedural language with exception sections", DiagnosticCode::UnsupportedSyntax);
    if (!is("WHEN")) fail("EXCEPTION requires a WHEN handler");
    bool othersSeen = false;
    std::set<HandlerKey> mariaConditions;
    while (is("WHEN")) {
      if (othersSeen && oracle) fail("Oracle WHEN OTHERS must be the last exception handler");
      ProceduralAstNode handler;
      handler.kind = ProceduralKind::ExceptionHandler;
      handler.origin.begin = take().range.begin;
      do {
        ExceptionCondition condition;
        condition.origin.begin = token().range.begin;
        if (mariaPl) {
          condition = mariaPlCondition(true);
          if (!mariaConditions.insert(mysqlHandlerKey(condition)).second)
            failAt(condition.origin, "duplicate handler condition in the same block", DiagnosticCode::InvalidQueryShape);
          if (mariaConditions.size() > 1024)
            failAt(condition.origin, "MariaDB handler condition budget exceeded", DiagnosticCode::ResourceLimit);
        } else if (eat("OTHERS")) {
          condition.kind = ExceptionConditionKind::Others;
          othersSeen = true;
        } else if (pg && eat("SQLSTATE")) {
          condition.kind = ExceptionConditionKind::SqlState;
          condition.sqlState = sqlStateCode();
        } else {
          condition.name = qualified();
          if (pg && condition.name.size() != 1) fail("PL/pgSQL exception condition must be unqualified");
        }
        condition.origin.end = tokens[at - 1].range.end;
        handler.conditions.push_back(std::move(condition));
      } while (!mariaPl && eat("OR"));
      if (oracle && othersSeen && handler.conditions.size() != 1)
        fail("Oracle WHEN OTHERS must be a separate exception handler");
      need("THEN");
      handler.scope = enter();
      out.ast.scopes[scope].origin.begin = tokens[at - 1].range.end;
      if (pg) for (const auto name : {"sqlstate", "sqlerrm"}) {
        ProceduralSymbol status;
        status.kind = SymbolKind::ExceptionStatus;
        status.name = name;
        status.type.name = {"text"};
        status.origin = status.type.origin = {handler.origin.begin, handler.origin.begin};
        declare(std::move(status));
      }
      ++handlerDepth;
      handler.children = list({"WHEN", "END"});
      --handlerDepth;
      if (!pg && handler.children.empty()) fail("exception handler requires a statement");
      handler.origin.end = token().range.begin;
      leave();
      block.handlers.push_back(node(std::move(handler)));
    }
  }
  std::uint32_t tryCatch() {
    const auto begin = token().range.begin;
    if (out.ast.function) fail("TRY/CATCH is unavailable in a T-SQL function", DiagnosticCode::InvalidQueryShape);
    ProceduralAstNode n;
    n.kind = ProceduralKind::TsqlTryCatch;
    n.scope = scope;
    n.origin.begin = begin;
    need("BEGIN");
    need("TRY");
    out.ast.scopes[enter()].origin.begin = tokens[at - 1].range.end;
    n.children = list({"END"});
    leave();
    if (n.children.empty()) fail("BEGIN TRY requires a statement");
    need("END");
    need("TRY");
    need("BEGIN");
    need("CATCH");
    out.ast.scopes[enter()].origin.begin = tokens[at - 1].range.end;
    ++handlerDepth;
    n.otherwise = list({"END"});
    --handlerDepth;
    leave();
    need("END");
    need("CATCH");
    n.hasElse = true;
    n.origin.end = tokens[at - 1].range.end;
    return node(std::move(n));
  }
  std::uint32_t oracleSubprogramBody(bool function, std::string_view name) {
    struct Restore {
      std::optional<bool> &active, previous;
      ~Restore() { active = previous; }
    } restore{oracleMemberFunction, std::exchange(oracleMemberFunction, std::optional<bool>{function})};
    return block(!is("BEGIN") && !is("<"), name);
  }
  std::uint32_t oracleLocalSubprogram() {
    ProceduralAstNode nodeSyntax;
    nodeSyntax.kind = ProceduralKind::OracleLocalSubprogram;
    nodeSyntax.scope = scope;
    nodeSyntax.origin.begin = token().range.begin;
    OracleLocalSubprogram local;
    local.enclosingScope = scope;
    auto &definition = local.declaration;
    definition.origin.begin = nodeSyntax.origin.begin;
    definition.function = eat("FUNCTION");
    if (!definition.function) need("PROCEDURE");
    definition.name = name(false);
    definition.scope = enter();
    out.ast.scopes[scope].label = definition.name;
    parameters(definition.parameters, true);
    if (definition.function) {
      need("RETURN");
      definition.result = type(definition.resultTypeSource, TypeUse::Signature, nullptr, &local.resultTypeFields);
      local.deterministic = eat("DETERMINISTIC");
    }
    definition.header = {definition.origin.begin, tokens[at - 1].range.end};
    definition.heading = std::string(lexed.source.slice(definition.header));
    for (auto id : definition.parameters) {
      const auto &formal = out.ast.symbols[id];
      std::uint32_t initializer = 0;
      if (formal.initializer.end > formal.initializer.begin) {
        ProceduralAstNode value;
        value.kind = ProceduralKind::OracleParameterDefault;
        value.scope = local.enclosingScope;
        value.expression = value.origin = formal.initializer;
        initializer = node(std::move(value));
      }
      local.defaults.push_back(initializer);
    }
    const auto localId = static_cast<std::uint32_t>(out.ast.oracleSubprograms.size());
    const auto memberName = definition.name;
    const bool function = definition.function;
    const auto enclosing = local.enclosingScope;
    out.ast.oracleSubprograms.push_back(std::move(local));
    out.ast.scopes[enclosing].oracleSubprograms.push_back(localId);
    std::uint32_t body = 0;
    if (!is(";")) {
      if (!eat("AS")) need("IS");
      body = oracleSubprogramBody(function, memberName);
    }
    need(";");
    auto &parsed = out.ast.oracleSubprograms[localId].declaration;
    parsed.body = body;
    nodeSyntax.origin.end = parsed.origin.end = tokens[at - 1].range.end;
    nodeSyntax.oracleSubprogram = localId;
    leave();
    return node(std::move(nodeSyntax));
  }
  void oracleCheckForwardDeclarations(const ProceduralScope &enclosing) {
    if (completionRecovery || enclosing.oracleSubprograms.empty()) return;
    using Formal = std::tuple<std::string, ParameterMode, std::vector<std::string>, TypeAnchor>;
    using Heading = std::tuple<std::string, bool, std::vector<std::string>, TypeAnchor, std::vector<Formal>>;
    std::map<Heading, SourceRange> forwards;
    for (auto id : enclosing.oracleSubprograms) {
      checkStop(lexed);
      const auto &member = out.ast.oracleSubprograms[id].declaration;
      std::vector<Formal> formals;
      formals.reserve(member.parameters.size());
      for (auto symbol : member.parameters) {
        const auto &formal = out.ast.symbols[symbol];
        formals.emplace_back(formal.name, formal.mode, formal.type.name, formal.type.anchor);
      }
      Heading heading{member.name, member.function, member.result.name, member.result.anchor, std::move(formals)};
      if (member.body) forwards.erase(heading);
      else if (!forwards.emplace(std::move(heading), member.header).second)
        recordDiagnostic(out, lexed.options.limits.diagnostics,
            {DiagnosticCode::DuplicateAlias, member.header, "duplicate local subprogram forward declaration: " + member.name});
    }
    for (const auto &[heading, origin] : forwards)
      recordDiagnostic(out, lexed.options.limits.diagnostics,
          {DiagnosticCode::InvalidQueryShape, origin,
           "local subprogram needs a matching definition: " + std::get<0>(heading)});
  }
  std::uint32_t block(bool oracleHeader = false, std::string_view oracleEndName = {}) {
    if (lexed.dialect == Dialect::SQLServer && is("BEGIN") && is("TRY", 1))
      return tryCatch();
    const auto begin=token().range.begin;
    const bool my=mysql(lexed.dialect);
    std::string label;
    if (!mariaOracle() && mysqlBlockLabelAhead()) {
      label=name();
      need(":");
      requireUnusedLoopLabel(label,begin);
    } else if (!mariaOracle() && hasLabel()) label=readLabel();
    const auto id=enter();
    if (my && !label.empty()) jumpTargets.push_back({0,id,label});
    out.ast.scopes[id].label = label;
    ProceduralAstNode n;
    n.kind = ProceduralKind::Block;
    n.scope = id;
    n.origin.begin = begin;
    auto old = std::move(pendingDeclarations);
    pendingDeclarations.clear();
    if (firebird()) {
      while (oracleHeader && is("DECLARE")) {
        const auto suffix = is("NO", 2) && is("SCROLL", 3) ? 4u : is("SCROLL", 2) ? 3u : 2u;
        if (is("CURSOR", suffix)) pendingDeclarations.push_back(firebirdCursorDeclaration());
        else firebirdVariable();
      }
      if (oracleHeader) completionKeywords({"DECLARE", "BEGIN"});
    } else if (eat("DECLARE") || oracleHeader) {
      if (out.ast.edbSpl) {
        completionKeywords({"PRAGMA", "BEGIN"});
        if (eat("PRAGMA")) {
          const auto pragma = tokens[at - 1].range;
          completionKeywords({"AUTONOMOUS_TRANSACTION"});
          need("AUTONOMOUS_TRANSACTION");
          need(";");
          n.edbAutonomousPragma = SourceRange{pragma.begin, tokens[at - 1].range.end};
          out.ast.scopes[id].edbAutonomous = true;
        }
      }
      bool localSubprogramsStarted = false;
      while (!is("BEGIN") && token().kind != TokenKind::End) {
        if (out.ast.edbSpl && is("PRAGMA"))
          fail("EDB AUTONOMOUS_TRANSACTION must appear once at the start of the declaration section",
               DiagnosticCode::InvalidQueryShape);
        if (localSubprogramsStarted && !is("FUNCTION") && !is("PROCEDURE"))
          fail("local subprograms must follow the other PL/SQL declarations");
        if ((lexed.dialect == Dialect::Oracle || mariaOracle() || out.ast.edbSpl) && is("CURSOR"))
          pendingDeclarations.push_back(oracleCursorDeclaration());
        else if (mariaOracle() && is("CONDITION", 1))
          pendingDeclarations.push_back(mysqlConditionDeclaration(true));
        else if (lexed.dialect == Dialect::Oracle && is("TYPE"))
          pendingDeclarations.push_back(oracleTypeDeclaration());
        else if (lexed.dialect == Dialect::Oracle && (is("FUNCTION") || is("PROCEDURE"))) {
          localSubprogramsStarted = true;
          const auto nested = oracleLocalSubprogram();
          pendingDeclarations.push_back(nested);
        } else if (lexed.dialect == Dialect::PostgreSQL && !out.ast.edbSpl && postgresBoundCursorAhead())
          pendingDeclarations.push_back(postgresBoundCursorDeclaration());
        else
          variableDeclaration(false);
      }
    }
    if (lexed.dialect == Dialect::Oracle) oracleCheckForwardDeclarations(out.ast.scopes[scope]);
    need("BEGIN");
    if (mariaOracle() && eat("NOT")) need("ATOMIC");
    if (mysql(lexed.dialect) && !mariaOracle()) {
      std::set<HandlerKey> handlerKeys;
      enum class DeclarationPhase { Variables, Cursors, Handlers };
      auto phase = DeclarationPhase::Variables;
      while (is("DECLARE")) {
        if (is("HANDLER", 2)) {
          phase = DeclarationPhase::Handlers;
          const auto handler = mysqlHandlerDeclaration(handlerKeys);
          pendingDeclarations.push_back(handler);
        } else if (is("CURSOR", 2)) {
          if (phase == DeclarationPhase::Handlers)
            fail("MySQL cursor declarations must precede handlers",
                 DiagnosticCode::InvalidQueryShape);
          phase = DeclarationPhase::Cursors;
          pendingDeclarations.push_back(cursorDeclaration());
        } else {
          if (phase != DeclarationPhase::Variables)
            fail("MySQL variable and condition declarations must precede cursors and handlers",
                 DiagnosticCode::InvalidQueryShape);
          if (is("CONDITION", 2)) {
            const auto condition = mysqlConditionDeclaration();
            pendingDeclarations.push_back(condition);
          } else variableDeclaration(true);
        }
      }
    }
    n.children = std::move(pendingDeclarations);
    pendingDeclarations = std::move(old);
    auto body = firebird() ? list({"END", "WHEN"}) : list({"END", "EXCEPTION"});
    if (body.empty() && (lexed.dialect == Dialect::Oracle || out.ast.edbSpl))
      fail("BEGIN requires an executable statement");
    n.children.insert(n.children.end(), body.begin(), body.end());
    if (firebird()) {
      if (!body.empty()) completionKeywords({"WHEN", "END"});
      firebirdExceptionHandlers(n, !body.empty());
    } else if (eat("EXCEPTION")) {
      exceptionHandlers(n);
    }
    need("END");
    if (my) {
      if (token().kind==TokenKind::Word || token().kind==TokenKind::Identifier) {
        const auto endLabel=token().range;
        const auto expected = mariaOracle() && label.empty() ? oracleEndName : std::string_view(label);
        if (expected.empty() || (mariaOracle() ? asciiUpper(name(false)) != asciiUpper(expected) : name() != expected))
          failAt(endLabel,"block end label does not match its declaration",DiagnosticCode::InvalidQueryShape);
      }
      if (!label.empty()) jumpTargets.pop_back();
    } else if (!label.empty() && (token().kind == TokenKind::Word || token().kind == TokenKind::Identifier) &&
               canonicalIdentifier(lexed.dialect, token().value, token().kind == TokenKind::Identifier) == label) {
      take();
    } else if (!oracleEndName.empty() && !is(";") &&
               (token().kind == TokenKind::Word || token().kind == TokenKind::Identifier)) {
      const auto endName = token().range;
      if (name(false) != oracleEndName)
        failAt(endName, "routine end name does not match its declaration", DiagnosticCode::InvalidQueryShape);
    }
    if (!my && !firebird() && lexed.dialect != Dialect::SQLServer &&
        token().kind == TokenKind::Word && !is("IF") && !is("LOOP") &&
        !is("WHILE") && !is("ELSE") && !is("LANGUAGE"))
      fail("named block endings are not covered",
           DiagnosticCode::UnsupportedSyntax);
    n.origin.end = tokens[at - 1].range.end;
    leave();
    return node(std::move(n));
  }
  void caseStatement(ProceduralAstNode &n) {
    if (lexed.dialect == Dialect::SQLServer)
      fail("T-SQL CASE is an expression, not a procedural statement",
           DiagnosticCode::UnsupportedSyntax);
    n.kind = ProceduralKind::Case;
    const bool simple = !is("WHEN");
    if (simple)
      n.expression = expressionUntil({"WHEN"});
    if (!is("WHEN"))
      fail("procedural CASE requires at least one WHEN");
    do {
      ProceduralAstNode branch;
      branch.kind = ProceduralKind::CaseWhen;
      branch.scope = scope;
      branch.origin.begin = take().range.begin;
      if (simple) {
        do {
          ProceduralAstNode operand;
          operand.kind = ProceduralKind::CaseOperand;
          operand.scope = scope;
          operand.origin = operand.expression = expressionUntil({",", "THEN"});
          branch.caseOperands.push_back(node(std::move(operand)));
          if (!eat(","))
            break;
          if (lexed.dialect != Dialect::PostgreSQL)
            fail("only PL/pgSQL supports several values in one CASE WHEN");
        } while (true);
      } else {
        branch.expression = expressionUntil({"THEN"});
      }
      need("THEN");
      branch.children = list({"WHEN", "ELSE", "END"}, RoutineEnd::Case);
      if (branch.children.empty() && lexed.dialect != Dialect::PostgreSQL)
        fail("procedural CASE WHEN requires a statement");
      branch.origin.end = token().range.begin;
      n.children.push_back(node(std::move(branch)));
    } while (is("WHEN"));
    n.hasElse = eat("ELSE");
    if (n.hasElse) {
      n.otherwise = list({"END"}, RoutineEnd::Case);
      if (n.otherwise.empty() && lexed.dialect != Dialect::PostgreSQL)
        fail("procedural CASE ELSE requires a statement");
    }
    need("END");
    need("CASE");
    need(";");
  }
  ProceduralCursorId oracleVisibleCursor(const std::string &cursor, const std::string &label = {}) const {
    for (auto owner = scope; owner; owner = out.ast.scopes[owner].parent) {
      if (!label.empty() && out.ast.scopes[owner].label != label) continue;
      if (const auto found = cursors.find({owner, cursor}); found != cursors.end()) return found->second;
      if (!label.empty() || findInScope(owner, cursor)) break;
    }
    return 0;
  }
  std::vector<std::string> oracleCursorNameAt(std::size_t index) const {
    const auto identifierAt = [&](std::size_t offset) -> std::string {
      if (offset >= tokens.size()) return {};
      const auto &part = tokens[offset];
      if (part.kind != TokenKind::Word && part.kind != TokenKind::Identifier) return {};
      return canonicalIdentifier(lexed.dialect, part.value, part.kind == TokenKind::Identifier);
    };
    const auto first = identifierAt(index);
    if (first.empty()) return {};
    if (index + 1 < tokens.size() && structuralSpelling(tokens[index + 1]) == ".") {
      const auto second = identifierAt(index + 2);
      return second.empty() ? std::vector<std::string>{} : std::vector<std::string>{first, second};
    }
    return {first};
  }
  ProceduralCursorId oracleNamedCursorAhead(std::size_t index) const {
    const auto name = oracleCursorNameAt(index);
    if (name.empty()) return 0;
    return name.size() == 1 ? oracleVisibleCursor(name.front()) : oracleVisibleCursor(name.back(), name.front());
  }
  ProceduralSymbolId oracleIterationRefCursorAhead(std::size_t index) const {
    const auto word = [&](std::size_t pos) { return pos < tokens.size() ? structuralSpelling(tokens[pos]) : std::string{}; };
    const bool parens = word(index) == "(";
    if (parens) ++index;
    const auto name = oracleCursorNameAt(index);
    if (name.empty()) return 0;
    const auto symbol = name.size() == 1 ? find(name.front()) : qualifiedLocal(name.front(), name.back());
    if (!symbol || !oracleRefcursor(out.ast.symbols.at(symbol))) return 0;
    auto end = index + name.size() * 2 - 1;
    if (parens && word(end++) != ")") return 0;
    const auto tail = word(end);
    return tail == "WHILE" || tail == "WHEN" || tail == "LOOP" || tail == "," || tail.empty() ? symbol : 0;
  }
  bool oracleDynamicIterationAhead() const {
    return is("(") && is("EXECUTE", 1) && is("IMMEDIATE", 2);
  }
  bool oracleLegacyForTail(std::size_t start) {
    std::size_t parens = 0;
    for (auto index = start; index < tokens.size(); ++index) {
      checkStop(lexed);
      const auto word = structuralSpelling(tokens[index]);
      if (word == "(") ++parens;
      else if (word == ")" && parens) --parens;
      else if (!parens && word == "LOOP") return true;
      else if (!parens && (word == "WHILE" || word == "WHEN" || word == "," || word == ".." ||
                           word == ";" || word == ")" || word == "END"))
        return false;
    }
    return false;
  }
  bool oracleStaticIterationQueryAhead() {
    std::size_t look = 0;
    while (is("(", look) && look < lexed.options.limits.nesting) ++look;
    if (look && completionSite && token(look).range.begin == completionSite->offset)
      completionSite->queryForStart = true;
    return look && (is("SELECT", look) || is("WITH", look));
  }
  bool queryForAhead() {
    const bool oracle = lexed.dialect == Dialect::Oracle;
    const bool mariaPl = mariaOracle();
    const bool spl = out.ast.edbSpl;
    if (!oracle && !mariaPl && lexed.dialect != Dialect::PostgreSQL) return false;
    auto look = at;
    while (look < tokens.size() && (tokens[look].kind == TokenKind::Identifier ||
                                   tokens[look].kind == TokenKind::Word)) {
      checkStop(lexed);
      ++look;
      if (look == tokens.size()) return false;
      const auto word = structuralSpelling(tokens[look]);
      if (word == ",") return !oracle && !mariaPl && !spl;
      if (word == "." && !oracle && !mariaPl && !spl) {
        ++look;
        continue;
      }
      if (word != "IN") return false;
      ++look;
      const auto queryStart = look;
      if (lexed.dialect == Dialect::PostgreSQL && !spl && look < tokens.size() &&
          completionSite && completionSite->offset == tokens[look].range.begin)
        completionSite->postgresCursorForStart = true;
      if (spl && look < tokens.size() && structuralSpelling(tokens[look]) != "(") {
        if (completionSite && completionSite->offset == tokens[look].range.begin)
          completionSite->oracleCursorForStart = true;
        const auto kind = tokens[look].kind;
        return !is("REVERSE", look - at) && (kind == TokenKind::Word || kind == TokenKind::Identifier) &&
            oracleLegacyForTail(look);
      }
      if (mariaPl && look < tokens.size() && structuralSpelling(tokens[look]) != "(") {
        if (completionSite && completionSite->offset == tokens[look].range.begin)
          completionSite->cursorName = true;
        const auto kind = tokens[look].kind;
        return (kind == TokenKind::Word || kind == TokenKind::Identifier) && oracleLegacyForTail(look);
      }
      if (oracle && look < tokens.size() && structuralSpelling(tokens[look]) != "(") {
        const auto &head = tokens[look];
        if (head.kind != TokenKind::Word && head.kind != TokenKind::Identifier) return false;
        // A declared cursor wins over an ordinary expression. Preserve the
        // legacy missing-cursor diagnostic only when scalar controls are unavailable.
        const bool modern = featureStatus(lexed.dialect, lexed.options, SqlFeature::OracleExtendedIterators)
                            == FeatureStatus::Available;
        if (completionSite && completionSite->offset == tokens[look].range.begin) {
          completionSite->oracleCursorForStart = true;
          if (modern) completionSite->oracleIterationRefCursor = false;
        }
        if (oracleIterationRefCursorAhead(look)) return false;
        const bool declaredCursor = oracleNamedCursorAhead(look) != 0;
        const auto word = structuralSpelling(head);
        const bool extendedControl = word == "REPEAT" ||
            ((word == "VALUES" || word == "INDICES" || word == "PAIRS") &&
             look + 1 < tokens.size() && structuralSpelling(tokens[look + 1]) == "OF");
        if (!declaredCursor && (modern || extendedControl)) return false;
        return oracleLegacyForTail(look);
      }
      while (look < tokens.size() && structuralSpelling(tokens[look]) == "(") {
        checkStop(lexed);
        ++look;
      }
      if (look == tokens.size()) return false;
      if (completionSite && completionSite->offset == tokens[look].range.begin)
        completionSite->queryForStart = true;
      const auto first = structuralSpelling(tokens[look]);
      if (oracle || mariaPl || spl)
        return (first == "SELECT" || first == "WITH") && oracleLegacyForTail(queryStart);
      const bool query = first == "SELECT" || first == "WITH" || first == "TABLE" ||
                         first == "VALUES" || first == "INSERT" || first == "UPDATE" ||
                         first == "DELETE" || first == "MERGE" || first == "EXECUTE";
      if (!query) return queryStart == look && postgresCursorForAhead(look);
      if (queryStart == look) return true;
      // A parenthesized scalar subquery can also start a numeric lower bound.
      std::size_t depth = 0;
      for (auto i = queryStart; i < tokens.size(); ++i) {
        checkStop(lexed);
        const auto part = structuralSpelling(tokens[i]);
        if (part == "(") ++depth;
        else if (part == ")" && depth) --depth;
        else if (!depth && part == "..") return false;
        else if (!depth && (part == "LOOP" || part == ";")) break;
      }
      return true;
    }
    return false;
  }
  void queryFor(ProceduralAstNode &n) {
    const bool oracle = lexed.dialect == Dialect::Oracle;
    const bool mariaPl = mariaOracle();
    n.kind = ProceduralKind::QueryFor;
    auto &loop = n.queryFor.emplace();
    const bool spl = out.ast.edbSpl;
    const bool postgresBound = !oracle && !mariaPl && !spl && is("IN", 1) && postgresCursorForAhead(at + 2);
    const bool implicitRecord = oracle || mariaPl || spl || postgresBound;
    ProceduralSymbol record;
    if (implicitRecord) {
      record.kind = SymbolKind::LoopRecord;
      record.record = true;
      record.origin = token().range;
      record.name = name();
      record.type.name = {oracle ? "RECORD" : "record"};
      record.type.origin = record.origin;
    } else {
      dynamicDestinationList(loop.targets, "FOR query");
    }
    need("IN");
    ProceduralAstNode query;
    query.kind = ProceduralKind::QueryForSource;
    query.scope = scope;
    if (oracle || mariaPl || spl) {
      if (eat("(")) {
        query.origin = query.expression = expressionUntil({")"});
        need(")");
      } else {
        query.origin.begin = token().range.begin;
        if (mariaPl) mariaPlCursorCall(query, true);
        else oracleCursorCall(query);
        query.origin.end = tokens[at - 1].range.end;
      }
    } else if (postgresBound) {
      query.origin.begin = token().range.begin;
      postgresCursorVariable(query, true);
      query.origin.end = tokens[at - 1].range.end;
    } else if (eat("EXECUTE")) {
      query.origin.begin = tokens[at - 1].range.begin;
      postgresDynamicCommand(query, false, "LOOP");
      query.origin.end = tokens[at - 1].range.end;
    } else {
      query.origin = query.expression = expressionUntil({"LOOP"});
    }
    need("LOOP");
    n.scope = enter();
    out.ast.scopes[scope].label = n.loopLabel;
    query.loopBodyScope = scope;
    if (implicitRecord) {
      const auto origin = record.origin;
      query.target = declare(std::move(record));
      loop.targets.push_back({query.target, {}, origin, {}});
    } else if (loop.targets.size() == 1 && !loop.targets.front().field) {
      const auto id = loop.targets.front().symbol;
      if (id && out.ast.symbols[id].record && out.ast.symbols[id].type.anchor == TypeAnchor::None)
        query.target = id;
    }
    loop.source = node(std::move(query));
    beginLoop(n);
    n.children = list({"END"}, RoutineEnd::Loop);
    if ((oracle || mariaPl || spl) && n.children.empty()) fail("cursor FOR requires an executable statement");
    endLoop(n, "LOOP");
    leave();
  }
  void oracleForall(ProceduralAstNode &n) {
    if (lexed.options.extension != SqlExtension::None)
      failAt(n.origin, "FORALL requires a verified Oracle bulk DML profile", DiagnosticCode::UnsupportedSyntax);
    n.kind = ProceduralKind::OracleForall;
    auto &bounds = n.oracleForall.emplace();
    ProceduralSymbol index;
    index.kind = SymbolKind::LoopIndex;
    index.origin = token().range;
    index.name = name();
    index.type.name = {"PLS_INTEGER"};
    index.type.origin = index.origin;
    completionKeywords({"IN"});
    need("IN");
    n.scope = enter();
    out.ast.scopes[scope].label = n.loopLabel;
    n.target = declare(std::move(index));
    n.loop = ++lastLoop;
    const auto boundStart = token().range.begin;
    if (atCompletionSite()) completionSite->oracleForallBoundStart = true;
    using Words = std::initializer_list<const char *>;
    const auto expressionNode = [&](ProceduralKind kind,
                                    const std::set<std::string> &end, Words tails, bool beforeDml = false) {
      if (completionSite && completionSite->offset >= boundStart)
        completionSite->unreadableIterationIndex = n.target;
      if (kind == ProceduralKind::OracleForallSource && atCompletionSite())
        completionSite->oracleForallCollection = true;
      ProceduralAstNode value;
      value.kind = kind;
      value.scope = scope;
      using Phrase = std::pair<std::string_view, std::string_view>;
      value.origin = value.expression = expressionUntil(end, false, tails,
          beforeDml ? Phrase{"SAVE", "EXCEPTIONS"} : Phrase{});
      return node(std::move(value));
    };
    const std::set<std::string> dmlStart{"INSERT", "UPDATE", "DELETE", "MERGE",
                                        "EXECUTE", "SELECT", "WITH", ";"};
    const Words dmlChoices{"SAVE EXCEPTIONS", "EXECUTE IMMEDIATE", "INSERT INTO", "UPDATE", "DELETE FROM", "MERGE INTO"};
    if (is("INDICES") || is("VALUES")) {
      bounds.kind = eat("INDICES") ? OracleForallKind::Indices : OracleForallKind::Values;
      if (bounds.kind == OracleForallKind::Values) need("VALUES");
      completionKeywords({"OF"});
      need("OF");
      auto ends = dmlStart;
      ends.insert("BETWEEN");
      const bool indices = bounds.kind == OracleForallKind::Indices;
      bounds.collection = expressionNode(ProceduralKind::OracleForallSource, ends, indices
          ? Words{"BETWEEN", "SAVE EXCEPTIONS", "EXECUTE IMMEDIATE", "INSERT INTO", "UPDATE", "DELETE FROM", "MERGE INTO"}
          : dmlChoices, true);
      if (indices && eat("BETWEEN")) {
        bounds.lower = expressionNode(ProceduralKind::RangeBound, {"AND", ";"}, {"AND"});
        need("AND");
        bounds.upper = expressionNode(ProceduralKind::RangeBound, dmlStart, dmlChoices, true);
      }
    } else {
      bounds.lower = expressionNode(ProceduralKind::RangeBound, {"..", ";"}, {".."});
      need("..");
      bounds.upper = expressionNode(ProceduralKind::RangeBound, dmlStart, dmlChoices, true);
    }
    if (eat("SAVE")) {
      completionKeywords({"EXCEPTIONS"});
      need("EXCEPTIONS");
      bounds.saveExceptions = true;
      completionKeywords({"EXECUTE IMMEDIATE", "INSERT INTO", "UPDATE", "DELETE FROM", "MERGE INTO"});
    }
    if (completionSite && completionSite->offset > token().range.begin)
      completionSite->unreadableIterationIndex = 0;
    if (!is("INSERT") && !is("UPDATE") && !is("DELETE") && !is("MERGE") && !is("SELECT") &&
        !is("WITH") && !is("EXECUTE"))
      fail("expected a DML statement after FORALL bounds");
    n.children.push_back(statement(completionRecovery, n.target));
    leave();
  }
  void firebirdQueryFor(ProceduralAstNode &n) {
    n.kind = ProceduralKind::QueryFor;
    auto &loop = n.queryFor.emplace();
    completionKeywords({"SELECT", "WITH", "EXECUTE STATEMENT"});
    ProceduralAstNode query;
    query.kind = ProceduralKind::QueryForSource;
    query.scope = scope;
    std::optional<ProceduralCursor> cursor;
    if (eat("EXECUTE")) {
      query.origin.begin = tokens[at - 1].range.begin;
      firebirdDynamicCommand(query, true);
    } else {
      if (!is("SELECT") && !is("WITH")) fail("Firebird FOR requires SELECT, WITH or EXECUTE STATEMENT");
      query.origin = query.expression = expressionUntil({"INTO", "DO", ";"}, true);
      auto &selection = query.firebirdForSelect.emplace();
      if (eat("INTO")) dynamicDestinationList(selection.targets, "FOR SELECT INTO");
      if (eat("AS")) {
        need("CURSOR");
        cursor.emplace();
        cursor->origin = token().range;
        cursor->name = name();
        cursor->firebirdImplicit = true;
      }
      if (selection.targets.empty() && !cursor) fail("FOR SELECT requires INTO or AS CURSOR");
    }
    completionKeywords({"DO"});
    need("DO");
    query.origin.end = tokens[at - 1].range.end;
    n.scope = enter();
    query.loopBodyScope = scope;
    if (cursor) {
      const auto cursorId = query.firebirdForSelect->cursor = declareCursor(*cursor);
      ProceduralSymbol record;
      record.kind = SymbolKind::LoopRecord;
      record.name = cursor->name;
      record.origin = cursor->origin;
      record.type.name = {"record"};
      record.type.origin = cursor->origin;
      record.constant = record.record = true;
      query.target = declare(std::move(record));
      out.ast.cursors[cursorId].firebirdRecord = query.target;
    }
    loop.source = node(std::move(query));
    beginLoop(n);
    n.children.push_back(statement());
    jumpTargets.pop_back();
    leave();
  }
  std::uint32_t postgresDiagnosticValue(const std::set<std::string> &stops) {
    ProceduralAstNode value;
    value.kind = ProceduralKind::PostgresDiagnosticValue;
    value.scope = scope;
    value.origin = value.expression = expressionUntil(stops);
    return node(std::move(value));
  }
  bool postgresDiagnosticWord(const std::string &word) const {
    return lexed.dialect == Dialect::PostgreSQL && is(word) &&
           !is(":=", 1) && !is("=", 1) && !is(".", 1) && !is("[", 1);
  }
  std::string sqlStateCode() {
    if (token().kind != TokenKind::String || token().value.size() != 5 ||
        token().value.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ") != std::string::npos)
      fail("SQLSTATE must be a five-character uppercase code");
    return take().value;
  }
  void postgresRaise(ProceduralAstNode &n) {
    n.kind = ProceduralKind::PostgresRaise;
    auto &raise = n.pgRaise.emplace();
    const auto offer = [&](const auto &words) {
      if (!completionSite || token().range.begin != completionSite->offset) return;
      completionSite->keywords.clear();
      for (const auto word : words) completionSite->keywords.emplace_back(word);
    };
    const auto kind = [&] {
      return token().kind == TokenKind::Word ? structuralSpelling(token()) : std::string();
    };
    offer(std::initializer_list<std::string_view>{
        "DEBUG", "LOG", "INFO", "NOTICE", "WARNING", "EXCEPTION", "SQLSTATE", "USING",
        "unique_violation", "check_violation", "no_data_found", "raise_exception"});
    const auto level = std::find(std::begin(postgresRaiseLevels), std::end(postgresRaiseLevels), kind());
    if (level != std::end(postgresRaiseLevels)) {
      raise.level = static_cast<PgRaiseLevel>(level - std::begin(postgresRaiseLevels));
      take();
      offer(std::initializer_list<std::string_view>{
          "SQLSTATE", "USING", "unique_violation", "check_violation", "no_data_found", "raise_exception"});
    }
    if (token().kind == TokenKind::String) {
      const auto literal = take();
      raise.format = literal.value;
      std::size_t placeholders = 0;
      for (std::size_t i = 0; i < literal.value.size(); ++i) {
        if ((i & 255u) == 0) checkStop(lexed);
        if (literal.value[i] != '%') continue;
        if (i + 1 < literal.value.size() && literal.value[i + 1] == '%') ++i;
        else ++placeholders;
      }
      while (eat(",")) {
        if (raise.arguments.size() >= lexed.options.limits.columnsPerQuery)
          fail("RAISE argument limit exceeded", DiagnosticCode::ResourceLimit);
        raise.arguments.push_back(postgresDiagnosticValue({",", "USING", ";"}));
      }
      if (placeholders != raise.arguments.size())
        recordDiagnostic(out, lexed.options.limits.diagnostics,
            {DiagnosticCode::RoutineArgumentCount, literal.range, "RAISE format placeholders and argument count differ"});
    } else if (!is("USING")) {
      auto &condition = raise.condition.emplace();
      condition.origin.begin = token().range.begin;
      if (eat("SQLSTATE")) {
        condition.kind = ExceptionConditionKind::SqlState;
        condition.sqlState = sqlStateCode();
      } else {
        condition.name.push_back(name(false));
      }
      condition.origin.end = tokens[at - 1].range.end;
    }
    offer(std::initializer_list<std::string_view>{"USING"});
    if (eat("USING")) {
      std::set<PgRaiseOption> seen;
      if (raise.format) seen.insert(PgRaiseOption::Message);
      if (raise.condition) seen.insert(PgRaiseOption::Errcode);
      do {
        if (completionSite && token().range.begin == completionSite->offset) {
          completionSite->keywords.clear();
          for (std::size_t i = 0; i < std::size(postgresRaiseOptions); ++i)
            if (!seen.count(static_cast<PgRaiseOption>(i)))
              completionSite->keywords.emplace_back(postgresRaiseOptions[i]);
        }
        const auto option = std::find(std::begin(postgresRaiseOptions), std::end(postgresRaiseOptions), kind());
        if (option == std::end(postgresRaiseOptions)) fail("expected a PostgreSQL RAISE option");
        const auto field = static_cast<PgRaiseOption>(option - std::begin(postgresRaiseOptions));
        const auto origin = take().range;
        if (!seen.insert(field).second)
          recordDiagnostic(out, lexed.options.limits.diagnostics,
              {DiagnosticCode::DuplicateAlias, origin, "RAISE option already specified: " + std::string(*option)});
        if (!eat(":=")) need("=");
        raise.options.emplace_back(field, postgresDiagnosticValue({",", ";"}));
        if (raise.options.size() > lexed.options.limits.columnsPerQuery)
          fail("RAISE option limit exceeded", DiagnosticCode::ResourceLimit);
      } while (eat(","));
    }
    need(";");
  }
  void postgresAssert(ProceduralAstNode &n) {
    n.kind = ProceduralKind::PostgresAssert;
    n.expression = expressionUntil({",", ";"});
    if (eat(",")) n.children.push_back(postgresDiagnosticValue({";"}));
    need(";");
  }
  void postgresArrayFor(ProceduralAstNode &n) {
    n.kind = ProceduralKind::ArrayFor;
    PostgresArrayFor loop;
    dynamicDestinationList(loop.targets, "FOREACH");
    const auto keywords = [&](std::initializer_list<const char *> words) {
      if (completionSite && token().range.begin == completionSite->offset)
        completionSite->keywords.assign(words.begin(), words.end());
    };
    keywords({"SLICE", "IN ARRAY"});
    if (eat("SLICE")) {
      keywords({"0", "1", "2"});
      const auto &part = token();
      if (part.kind != TokenKind::Number) fail("SLICE requires an unsigned integer literal");
      std::uint32_t count = 0;
      const auto end = part.value.data() + part.value.size();
      const auto parsed = std::from_chars(part.value.data(), end, count);
      if (parsed.ec != std::errc{} || parsed.ptr != end)
        fail("SLICE requires an unsigned integer literal");
      loop.slice = count;
      loop.sliceOrigin = take().range;
      if (count > postgresArrayMaxDimensions)
        recordDiagnostic(out, lexed.options.limits.diagnostics,
            {DiagnosticCode::InvalidQueryShape, loop.sliceOrigin, "SLICE dimension must be between zero and six"});
      keywords({"IN ARRAY"});
    }
    need("IN");
    keywords({"ARRAY"});
    need("ARRAY");
    ProceduralAstNode value;
    value.kind = ProceduralKind::ArrayForSource;
    value.scope = scope;
    value.origin = value.expression = expressionUntil({"LOOP", ";"});
    if (!loop.slice.value_or(0) && loop.targets.size() == 1 && !loop.targets.front().field) {
      const auto id = loop.targets.front().symbol;
      if (id && out.ast.symbols[id].record && out.ast.symbols[id].type.anchor == TypeAnchor::None)
        value.target = id;
    }
    value.arrayFor = std::move(loop);
    n.arrayForSource = node(std::move(value));
    need("LOOP");
    n.scope = enter();
    out.ast.scopes[scope].label = n.loopLabel;
    out.ast.nodes[n.arrayForSource].loopBodyScope = scope;
    beginLoop(n);
    n.children = list({"END"}, RoutineEnd::Loop);
    endLoop(n, "LOOP");
    leave();
  }
  void numericFor(ProceduralAstNode &n) {
    n.kind = ProceduralKind::NumericFor;
    const bool oracle = lexed.dialect == Dialect::Oracle;
    const auto extended = oracle ? featureStatus(lexed.dialect, lexed.options, SqlFeature::OracleExtendedIterators)
                                 : FeatureStatus::Unavailable;
    const auto requireExtended = [&](SourceRange origin) {
      if (extended == FeatureStatus::RequiresNewerVersion)
        failAt(origin, "extended Oracle FOR iterators require Oracle Database 21c or later",
               DiagnosticCode::UnsupportedVersion);
      if (extended != FeatureStatus::Available)
        failAt(origin, "extended FOR iterators are unavailable in this product profile",
               DiagnosticCode::UnsupportedSyntax);
      if (!n.oracleExtendedIterator) n.oracleExtendedIterator = origin;
    };
    const auto readIterand = [&](bool &explicitType) {
      ProceduralSymbol iterand;
      iterand.kind = SymbolKind::LoopIndex;
      iterand.origin = token().range;
      iterand.name = name();
      iterand.type.name = {oracle ? "PLS_INTEGER" : mariaOracle() ? "BIGINT" : "integer"};
      iterand.type.origin = iterand.origin;
      if (oracle) {
        if (extended == FeatureStatus::Available) completionKeywords({"MUTABLE", "IMMUTABLE", "IN"});
        if (is("MUTABLE") || is("IMMUTABLE")) {
          const auto modifier = take();
          requireExtended(modifier.range);
          iterand.oracleIterandMutable = asciiUpper(modifier.value) == "MUTABLE";
        }
        if (!is("IN") && !is(",") && token().kind != TokenKind::End) {
          requireExtended(token().range);
          iterand.type = type(iterand.typeSource, TypeUse::Declaration, &iterand.typeCursor, &iterand.typeSourceFields);
          iterand.record = recordType(iterand.type, iterand.typeSource);
          resolveOracleVariableType(iterand);
          explicitType = true;
        }
      }
      return iterand;
    };
    auto index = readIterand(n.explicitIterandType);
    std::optional<ProceduralSymbol> second;
    if (oracle && eat(",")) {
      requireExtended(tokens[at - 1].range);
      n.secondaryIterand.emplace();
      second = readIterand(n.secondaryIterand->explicitType);
      if (!n.secondaryIterand->explicitType) second->type.name.clear();
    }
    need("IN");
    const auto collectionKind = [&](std::size_t ahead) -> std::optional<ForIterationKind> {
      if (!oracle || !is("OF", ahead + 1)) return {};
      if (is("VALUES", ahead)) return ForIterationKind::Values;
      if (is("INDICES", ahead)) return ForIterationKind::Indices;
      if (is("PAIRS", ahead)) return ForIterationKind::Pairs;
      return {};
    };
    if (!n.explicitIterandType && collectionKind(is("REVERSE") ? 1 : 0)) index.type.name.clear();
    const auto declareIndex = [&] {
      n.scope = enter();
      out.ast.scopes[scope].label = n.loopLabel;
      n.target = declare(std::move(index));
      if (second) n.secondaryIterand->symbol = declare(std::move(*second));
    };
    // Oracle binds the index in its own range. Releases before 21c reject
    // references there, whereas extended iterators may read the current value.
    // PostgreSQL range bounds are evaluated in the outer scope.
    if (oracle && lexed.options.extension == SqlExtension::None) declareIndex();
    using Words = std::initializer_list<const char *>;
    const auto expressionNode = [&](ProceduralKind kind, const std::set<std::string> &ends, Words tails = {}) {
      ProceduralAstNode expression;
      expression.kind = kind;
      expression.scope = scope;
      expression.origin = expression.expression = expressionUntil(ends, false, tails);
      if (expression.expression.begin == expression.expression.end && !completionRecovery)
        fail("expected a FOR iteration expression");
      if (kind == ProceduralKind::RangeStep || kind == ProceduralKind::RangeBound)
        expression.target = n.target;
      if (completionSite && kind == ProceduralKind::RangeBound && n.target &&
          extended == FeatureStatus::RequiresNewerVersion &&
          completionSite->offset >= expression.expression.begin && completionSite->offset < expression.expression.end)
        completionSite->unreadableIterationIndex = n.target;
      return node(std::move(expression));
    };
    const std::set<std::string> lowerEnd{"..", "BY", "WHILE", "WHEN", ",", "LOOP", ";"};
    const std::set<std::string> upperEnd{"BY", "WHILE", "WHEN", ",", "LOOP", ";"};
    const std::set<std::string> stepEnd{"WHILE", "WHEN", ",", "LOOP", ";"};
    const auto cursorCompletion = [&](bool collection, bool indices) {
      if (!completionSite || extended != FeatureStatus::Available) return;
      const bool knownType = n.explicitIterandType || (n.secondaryIterand && n.secondaryIterand->explicitType) ||
          !n.iterationControls.empty();
      if (atCompletionSite() || (is("(") && token(1).range.begin == completionSite->offset) ||
          (is(".", 1) && token(2).range.begin == completionSite->offset)) {
        completionSite->oracleIterationRefCursor = knownType && !indices;
        completionSite->oracleCollectionIterationCursor = collection;
      }
      if (knownType && !indices && is("(") && token(1).range.begin == completionSite->offset)
        completionSite->oracleDynamicIteratorStart = true;
    };
    const auto cursorSource = [&](ForIterationControl &control, SourceRange reverse) {
      requireExtended(token().range);
      if (control.reverse)
        failAt(reverse, "REVERSE cannot be used with an Oracle query or cursor source",
               DiagnosticCode::InvalidQueryShape);
      ProceduralAstNode query;
      query.kind = ProceduralKind::QueryForSource;
      query.scope = query.loopBodyScope = scope;
      using Source = OracleCursorIterationKind;
      const auto ref = oracleIterationRefCursorAhead(at);
      const bool dynamic = oracleDynamicIterationAhead();
      const bool parens = is("(");
      const auto kind = dynamic ? Source::DynamicQuery : ref ? Source::RefCursor :
          parens ? Source::Query : Source::ExplicitCursor;
      const auto cursorType = ref ? out.ast.symbols.at(ref).oracleRefCursorType : 0;
      const auto *cursor = cursorType ? &out.ast.oracleRefCursorTypes.at(out.ast.oracleRefCursorTypes.at(cursorType).shape) : nullptr;
      const bool strongRef = cursor && cursor->result;
      const bool runtimeRow = dynamic || (ref && !strongRef);
      const bool pair = control.kind == ForIterationKind::Pairs;
      const bool indices = control.kind == ForIterationKind::Indices;
      if (pair || indices) {
        auto &key = out.ast.symbols.at(n.target);
        if (key.type.name.empty()) key.type.name = {"PLS_INTEGER"};
      }
      const bool explicitType = pair ? n.secondaryIterand->explicitType : n.explicitIterandType;
      const bool first = n.iterationControls.empty();
      if (indices && runtimeRow)
        fail("INDICES OF requires a static row shape for this Oracle cursor source", DiagnosticCode::UnsupportedSyntax);
      if (first && runtimeRow && !explicitType)
        fail("the first dynamic or weak REF CURSOR control requires an explicit iterand type",
             DiagnosticCode::InvalidQueryShape);
      if (!indices) {
        query.target = pair ? n.secondaryIterand->symbol : n.target;
        auto &record = out.ast.symbols.at(query.target);
        if (!runtimeRow && ((explicitType && !record.record) ||
                            (!first && n.iterationControls.front().kind == ForIterationKind::Range)))
          failAt(record.origin, "an Oracle cursor iteration control requires a record iterand",
                 DiagnosticCode::InvalidQueryShape);
        if (strongRef && explicitType && cursor->resultRecord && record.oracleRecordType &&
            cursor->resultRecord != record.oracleRecordType)
          failAt(record.origin, "a strong REF CURSOR iterand must use the cursor's declared record type",
                 DiagnosticCode::InvalidQueryShape);
        record.oracleCursorIterand = true;
        if (!runtimeRow || record.record) {
          record.kind = SymbolKind::LoopRecord;
          record.record = true;
          if (!explicitType) record.type.name = {"RECORD"};
        }
      }
      query.oracleCursorIteration = OracleCursorIterationSource{first, explicitType, kind, parens};
      if (dynamic) {
        need("(");
        query.origin.begin = token().range.begin;
        need("EXECUTE");
        need("IMMEDIATE");
        oracleDynamicCommand(query, true);
        query.origin.end = tokens[at - 1].range.end;
        need(")");
      } else if (kind == Source::Query) {
        need("(");
        query.origin = query.expression = expressionUntil({")"});
        need(")");
      } else {
        if (parens) need("(");
        query.origin.begin = token().range.begin;
        oracleCursorCall(query);
        query.origin.end = tokens[at - 1].range.end;
        if (parens) need(")");
      }
      control.first = node(std::move(query));
      completionKeywords({"WHILE", "WHEN", "LOOP"});
    };
    for (;;) {
      ForIterationControl control;
      const auto reverse = token().range;
      control.reverse = eat("REVERSE");
      if (extended == FeatureStatus::Available && atCompletionSite())
        completionSite->oracleIterationControlStart = bool(n.secondaryIterand);
      if (const auto collection = collectionKind(0)) {
        const auto keyword = take();
        requireExtended(keyword.range);
        need("OF");
        if ((*collection == ForIterationKind::Pairs) != bool(n.secondaryIterand))
          failAt(keyword.range, *collection == ForIterationKind::Pairs ? "PAIRS OF requires two iterands" :
              "two iterands require PAIRS OF for every iteration control", DiagnosticCode::InvalidQueryShape);
        if (*collection != ForIterationKind::Values && out.ast.symbols.at(n.target).oracleIterandMutable == true)
          failAt(out.ast.symbols.at(n.target).origin, "a collection index iterand cannot be MUTABLE",
                 DiagnosticCode::InvalidQueryShape);
        control.kind = *collection;
        if (!control.reverse) cursorCompletion(true, control.kind == ForIterationKind::Indices);
        if (oracleStaticIterationQueryAhead() || oracleDynamicIterationAhead() || oracleIterationRefCursorAhead(at) ||
            oracleNamedCursorAhead(at))
          cursorSource(control, reverse);
        else control.first = expressionNode(ProceduralKind::IterationCollection, stepEnd, {"WHILE", "WHEN", "LOOP"});
      } else if (oracle && (oracleStaticIterationQueryAhead() || oracleDynamicIterationAhead() ||
                            oracleIterationRefCursorAhead(at) || oracleNamedCursorAhead(at))) {
        if (!control.reverse) cursorCompletion(false, false);
        if (n.secondaryIterand)
          fail("two iterands require PAIRS OF for every iteration control", DiagnosticCode::InvalidQueryShape);
        control.kind = ForIterationKind::Cursor;
        cursorSource(control, reverse);
      } else {
        if (oracle && !control.reverse) cursorCompletion(false, false);
        if (n.secondaryIterand)
          fail("two iterands require PAIRS OF for every iteration control", DiagnosticCode::InvalidQueryShape);
        const auto repeated = token().range;
        const bool repeat = oracle && !is("..", 1) && eat("REPEAT");
        if (repeat) requireExtended(repeated);
        control.first = expressionNode(ProceduralKind::RangeBound, lowerEnd,
            extended == FeatureStatus::Available ? Words{"..", "WHILE", "WHEN", "LOOP"} : Words{".."});
        if (eat("..")) {
          if (repeat)
            failAt(repeated, "REPEAT requires a single iteration expression", DiagnosticCode::ExpectedToken);
          control.upper = expressionNode(ProceduralKind::RangeBound, upperEnd,
              extended == FeatureStatus::Available ? Words{"BY", "WHILE", "WHEN", "LOOP"}
                                                    : oracle ? Words{"LOOP"} : Words{"BY", "LOOP"});
          if (eat("BY")) {
            if (oracle) requireExtended(tokens[at - 1].range);
            control.step = expressionNode(ProceduralKind::RangeStep, stepEnd,
                                          oracle ? Words{"WHILE", "WHEN", "LOOP"} : Words{"LOOP"});
          }
        } else {
          if (!oracle)
            fail("FOR iteration source requires a supported numeric range, cursor, or query",
                 DiagnosticCode::UnsupportedSyntax);
          auto &value = out.ast.nodes.at(control.first);
          requireExtended(repeat ? repeated : value.origin);
          if (control.reverse)
            failAt(reverse, "REVERSE requires a range or a reversible collection",
                   DiagnosticCode::InvalidQueryShape);
          value.kind = ProceduralKind::IterationValue;
          control.kind = repeat ? ForIterationKind::RepeatExpression : ForIterationKind::Expression;
        }
      }
      if (oracle && eat("WHILE")) {
        requireExtended(tokens[at - 1].range);
        control.stoppingPredicate = expressionNode(ProceduralKind::RangePredicate, {"WHEN", ",", "LOOP", ";"},
                                                 {"WHEN", "LOOP", "AND", "OR"});
      }
      if (oracle && eat("WHEN")) {
        requireExtended(tokens[at - 1].range);
        control.skippingPredicate = expressionNode(ProceduralKind::RangePredicate, {",", "LOOP", ";"},
                                                 {"LOOP", "AND", "OR"});
      }
      n.iterationControls.push_back(control);
      if (!oracle || !eat(",")) break;
      requireExtended(tokens[at - 1].range);
    }
    need("LOOP");
    if (!n.target) declareIndex();
    if (oracle) {
      const auto allCursor = std::all_of(n.iterationControls.begin(), n.iterationControls.end(), [](const auto &control) {
        return control.kind == ForIterationKind::Cursor;
      });
      const auto setRecordMutability = [&](ProceduralSymbolId id) {
        auto &symbol = out.ast.symbols.at(id);
        if (symbol.oracleCursorIterand)
          symbol.constant = !symbol.oracleIterandMutable.value_or(allCursor);
      };
      setRecordMutability(n.target);
      if (n.secondaryIterand) setRecordMutability(n.secondaryIterand->symbol);
    }
    beginLoop(n);
    n.children = list({"END"}, RoutineEnd::Loop);
    if (oracle && n.children.empty()) fail("Oracle FOR requires a body statement");
    endLoop(n, "LOOP");
    leave();
  }
  ProceduralSymbolId scalarTarget(std::string_view action, ProceduralAstNode *assignment = nullptr,
                                  bool mySqlSet = false) {
    const auto start = token().range.begin;
    if (firebird()) eat(":");
    ProceduralSymbolId id = 0;
    const bool positionalParameter = lexed.dialect == Dialect::PostgreSQL &&
        token().kind == TokenKind::Parameter && !token().value.empty() && token().value.front() == '$';
    const bool triggerField = out.ast.damengTrigger && token().kind == TokenKind::Parameter &&
        !token().value.empty() && token().value.front() == ':';
    auto spelling = positionalParameter ? take().value : triggerField ? asciiUpper(take().value) : name();
    const auto *mySqlTrigger = out.ast.mySqlTrigger ? &*out.ast.mySqlTrigger : nullptr;
    if (mySqlTrigger && is(".") && (spelling == "old" || spelling == "new")) {
      const auto receiver = SourceRange{start, tokens[at - 1].range.end};
      const auto row = spelling == "old" ? mySqlTrigger->oldRow : mySqlTrigger->newRow;
      if (completionSite && token(1).range.begin == completionSite->offset)
        completionSite->variableTarget = true;
      if (!row)
        failAt(receiver, "this trigger event has no " + asciiUpper(spelling) + " row",
               DiagnosticCode::InvalidQueryShape);
      if (!mySqlSet || !assignment || !routineSymbolWritable(lexed.model.sourceProfile(), out.ast.symbols.at(row)))
        failAt(receiver, "this trigger row is read-only in " + std::string(action),
               DiagnosticCode::InvalidQueryShape);
      need(".");
      assignment->targetFieldOrigin = token().range;
      assignment->targetField = name(false);
      return row;
    }
    const auto direct = positionalParameter ? 0 : find(spelling);
    if (isMySqlTriggerRow(out.ast, direct))
      failAt({start, tokens[at - 1].range.end}, "trigger rows require an explicit OLD or NEW column",
             DiagnosticCode::InvalidQueryShape);
    const bool pg = lexed.dialect == Dialect::PostgreSQL;
    const bool postgresMember = assignment && pg && direct && is(".") &&
        !qualifiedLocal(spelling, canonicalIdentifier(lexed.dialect, token(1).value,
                                                     token(1).kind == TokenKind::Identifier));
    if (triggerField) {
      id = direct;
      need(".");
      if (atCompletionSite()) completionSite->variableTarget = true;
      const auto field = token().range;
      const auto column = name(false);
      if (assignment) {
        assignment->targetField = column;
        assignment->targetFieldOrigin = field;
      } else {
        failAt(field, "trigger field requires a field-aware destination", DiagnosticCode::UnsupportedSyntax);
      }
    } else if (positionalParameter) {
      std::size_t ordinal = 0;
      const auto end = spelling.data() + spelling.size();
      const auto parsed = std::from_chars(spelling.data() + 1, end, ordinal);
      if (parsed.ec == std::errc{} && parsed.ptr == end && ordinal > 0)
        forEachPostgresParameter(out.ast, [&](std::size_t position, ProceduralSymbolId symbol) {
          if (position == ordinal) id = symbol;
        });
    } else if (assignment && direct && (out.ast.symbols[direct].record || postgresMember)) {
      id = direct;
    } else if ((lexed.dialect == Dialect::PostgreSQL || lexed.dialect == Dialect::Oracle) && eat(".")) {
      const auto label = std::move(spelling);
      spelling = name();
      id = qualifiedLocal(label, spelling);
    } else id = direct;
    if (!triggerField && assignment && id && (out.ast.symbols[id].record || pg) && eat(".")) {
      const auto field = token().range;
      assignment->targetField = name(false);
      assignment->targetFieldOrigin = field;
      if (lexed.dialect == Dialect::Oracle || pg) {
        while (eat(".")) {
          if (assignment->targetFieldPath.size() >= std::min<std::size_t>(62, lexed.options.limits.nesting))
            fail("procedural record target exceeds the identifier depth limit", DiagnosticCode::ResourceLimit);
          assignment->targetFieldPath.push_back(name(false));
          assignment->targetFieldOrigin.end = tokens[at - 1].range.end;
        }
      }
    }
    const SourceRange position{start, tokens[at - 1].range.end};
    if (assignment && (id || is(":=") || is("=")) && completionSite && completionSite->offset >= position.begin &&
        completionSite->offset < position.end)
      completionSite->variableTarget = true;
    if (!id) {
      recordDiagnostic(out, lexed.options.limits.diagnostics,
          {DiagnosticCode::UnknownColumn, position,
           std::string(triggerField ? "unavailable trigger row: " : "undeclared procedural variable: ") +
               std::string(lexed.source.slice(position))});
      return 0;
    }
    const auto &symbol = out.ast.symbols[id];
    if (!routineSymbolWritable({lexed.dialect, lexed.options.extension}, symbol)) {
      recordDiagnostic(out, lexed.options.limits.diagnostics,
          {DiagnosticCode::InvalidQueryShape, position,
           std::string(action) + " cannot write to read-only variable: " + spelling});
      return 0;
    }
    return id;
  }
  Token mysqlDiagnosticValue(std::string_view owner) {
    if (atCompletionSite()) completionSite->scalarVariable=true;
    const auto kind=token().kind;
    if (kind!=TokenKind::String && kind!=TokenKind::Number && kind!=TokenKind::Variable &&
        kind!=TokenKind::Word && kind!=TokenKind::Identifier)
      fail(std::string(owner)+" requires a simple literal or variable");
    return take();
  }
  void getMySqlDiagnostics(ProceduralAstNode &n) {
    need("GET");
    n.kind=ProceduralKind::MySqlGetDiagnostics;
    auto &read=n.mysqlDiagnostics.emplace();
    const bool stackedAllowed=lexed.dialect!=Dialect::MariaDB;
    if (stackedAllowed) completionKeywords({"DIAGNOSTICS","CURRENT","STACKED"});
    else completionKeywords({"DIAGNOSTICS","CURRENT"});
    if (eat("STACKED")) {
      if (!stackedAllowed)
        failAt(tokens[at-1].range,"MariaDB supports only the current diagnostics area",
               DiagnosticCode::UnsupportedSyntax);
      read.stacked=true;
      completionKeywords({"DIAGNOSTICS"});
    } else if (eat("CURRENT")) completionKeywords({"DIAGNOSTICS"});
    need("DIAGNOSTICS");
    completionKeywords({"CONDITION"});
    const bool condition=eat("CONDITION");
    if (condition) n.expression=mysqlDiagnosticValue("GET DIAGNOSTICS CONDITION").range;
    do {
      const auto start=token().range;
      if (read.targets.size()>=lexed.options.limits.columnsPerQuery)
        fail("diagnostic target count exceeds the column limit",DiagnosticCode::ResourceLimit);
      if (atCompletionSite()) completionSite->variableTarget=true;
      MySqlDiagnosticTarget target{};
      if (token().kind==TokenKind::Variable) {
        const auto session=take();
        if (!isCanonicalMySqlUserVariable(session.value))
          failAt(session.range,"GET DIAGNOSTICS requires a local or user variable target",
                 DiagnosticCode::InvalidQueryShape);
        target.destination=session.value;
      } else target.destination=scalarTarget("GET DIAGNOSTICS");
      need("=");
      if (atCompletionSite())
        for (const auto &field:mysqlDiagnosticFields)
          if (field.readable(lexed.dialect,condition)) completionSite->keywords.push_back(field.spelling);
      const auto field=std::find_if(std::begin(mysqlDiagnosticFields),std::end(mysqlDiagnosticFields),
          [&](const auto &candidate) { return candidate.readable(lexed.dialect,condition) && is(candidate.spelling); });
      if (field==std::end(mysqlDiagnosticFields))
        fail("unknown field for this GET DIAGNOSTICS form");
      target.field=field->id;
      target.origin={start.begin,take().range.end};
      read.targets.push_back(std::move(target));
    } while (eat(","));
    statementEnd();
  }
  void getDiagnostics(ProceduralAstNode &n) {
    need("GET");
    n.kind = ProceduralKind::GetDiagnostics;
    auto &read = n.pgDiagnostics.emplace();
    if (eat("STACKED")) {
      read.area = PgDiagnosticArea::Stacked;
      if (!handlerDepth)
        failAt(tokens[at - 1].range, "STACKED DIAGNOSTICS requires an active exception handler",
               DiagnosticCode::InvalidQueryShape);
    } else eat("CURRENT");
    need("DIAGNOSTICS");
    do {
      const auto position = token().range;
      if (read.targets.size() >= lexed.options.limits.columnsPerQuery)
        failAt(position, "diagnostic target count exceeds the column limit", DiagnosticCode::ResourceLimit);
      const auto target = scalarTarget("GET DIAGNOSTICS");
      if (!eat("=")) need(":=");
      const auto fieldToken = token();
      const auto field = std::find_if(std::begin(pgDiagnosticFields), std::end(pgDiagnosticFields),
          [&](const auto &item) { return is(item.spelling); });
      if (field == std::end(pgDiagnosticFields))
        fail("unknown PL/pgSQL diagnostic field");
      if (!field->available(read.area))
        failAt(fieldToken.range, "diagnostic field is unavailable in this area: " + std::string(field->spelling),
               DiagnosticCode::InvalidQueryShape);
      take();
      read.targets.push_back({target, field->id, {position.begin, fieldToken.range.end}});
    } while (eat(","));
    need(";");
  }
  void tsqlThrow(ProceduralAstNode &n) {
    if (out.ast.function)
      fail("THROW is unavailable in a T-SQL function", DiagnosticCode::InvalidQueryShape);
    const auto keyword = take();
    if (is(";") || is("END")) {
      if (!handlerDepth)
        failAt(keyword.range, "parameterless THROW requires an active CATCH block", DiagnosticCode::InvalidQueryShape);
      n.kind = ProceduralKind::Rethrow;
      statementEnd();
      return;
    }
    n.kind = ProceduralKind::TsqlThrow;
    auto &args = n.throwArguments.emplace();
    for (std::size_t i = 0; i < args.size(); ++i) {
      if (i) need(",");
      const auto argument = token();
      auto &arg = args[i];
      arg.origin = argument.range;
      if (argument.kind == TokenKind::Parameter && !argument.value.empty() && argument.value[0] == '@') {
        arg.value = scalarTarget("THROW");
      } else if (i == 1 && argument.kind == TokenKind::String) {
        arg.value = take().value;
        arg.unicode = lexed.source.text()[argument.range.begin] != '\'';
      } else if (i != 1 && argument.kind == TokenKind::Number) {
        std::int64_t number = 0;
        const auto end = argument.value.data() + argument.value.size();
        const auto parsed = std::from_chars(argument.value.data(), end, number);
        const auto low = i == 0 ? 50000 : 0;
        const auto high = i == 0 ? std::int64_t{2147483647} : 255;
        if (parsed.ec != std::errc{} || parsed.ptr != end || number < low || number > high)
          failAt(argument.range, i == 0 ? "THROW error number must be an integer from 50000 through 2147483647"
                                       : "THROW state must be an integer from 0 through 255",
                 DiagnosticCode::InvalidQueryShape);
        take();
        arg.value = number;
      } else {
        fail(i == 1 ? "THROW message requires a string literal or local variable"
                    : "THROW requires an integer literal or local variable");
      }
    }
    statementEnd();
  }
  std::pair<std::size_t, std::size_t> selectIntoTokens(std::size_t begin, std::size_t end) {
    int parens = 0, cases = 0;
    auto select = end;
    auto into = end;
    for (auto i = begin; i < end; ++i) {
      if ((i & 255u) == 0) checkStop(lexed);
      const auto word = structuralSpelling(tokens[i]);
      if (word == "(") ++parens;
      else if (word == ")") --parens;
      else if (word == "CASE") ++cases;
      else if (word == "END" && cases) --cases;
      else if (!parens && !cases) {
        if (select == end && (word == "INSERT" || word == "UPDATE" || word == "DELETE" || word == "MERGE"))
          return {end, end};
        if (word == "SELECT" && select == end) select = i;
        if (select != end && word == "INTO" && i > begin &&
            structuralSpelling(tokens[i - 1]) != "AS" && structuralSpelling(tokens[i - 1]) != ".") {
          if (into != end)
            failAt(tokens[i].range, "SELECT contains several INTO clauses", DiagnosticCode::InvalidQueryShape);
          into = i;
        }
      }
    }
    return {select, into};
  }
  ProceduralCursorId findCursor(const std::string &spelling) const {
    for (auto visible = scope; visible; visible = out.ast.scopes[visible].parent) {
      const auto found = cursors.find({visible, spelling});
      if (found != cursors.end()) return found->second;
    }
    return 0;
  }
  ProceduralCursorId declareCursor(ProceduralCursor cursor) {
    const auto id = static_cast<ProceduralCursorId>(out.ast.cursors.size());
    const auto &symbols = out.ast.scopes[scope].symbols;
    if (lexed.dialect == Dialect::Oracle &&
        std::any_of(symbols.begin(), symbols.end(), [&](auto symbol) {
          return out.ast.symbols[symbol].name == cursor.name;
        }))
      failAt(cursor.origin, "a PL/SQL identifier cannot declare both a variable and a cursor",
             DiagnosticCode::DuplicateAlias);
    if (oracleTypes.count({scope, cursor.name}))
      failAt(cursor.origin, "a PL/SQL cursor cannot share a name with a local type",
             DiagnosticCode::DuplicateAlias);
    if (firebird() && findCursor(cursor.name))
      failAt(cursor.origin, "duplicate active Firebird cursor: " + cursor.name, DiagnosticCode::DuplicateAlias);
    if (!cursors.emplace(std::make_pair(scope, cursor.name), id).second)
      failAt(cursor.origin, "duplicate cursor: " + cursor.name, DiagnosticCode::DuplicateAlias);
    cursor.id = id;
    cursor.scope = scope;
    out.ast.cursors.push_back(std::move(cursor));
    out.ast.scopes[scope].cursors.push_back(id);
    return id;
  }
  std::uint32_t oracleCursorDeclaration() {
    ProceduralAstNode n;
    n.kind = ProceduralKind::CursorDeclare;
    n.origin.begin = take().range.begin;
    const auto enclosing = scope;
    ProceduralCursor cursor;
    cursor.origin = token().range;
    cursor.name = name();
    n.scope = enter();
    if (eat("(")) {
      do {
        if (cursor.parameters.size() >= lexed.options.limits.columnsPerQuery)
          fail("cursor parameter count exceeds the column limit", DiagnosticCode::ResourceLimit);
        ProceduralSymbol parameter;
        parameter.kind = SymbolKind::CursorParameter;
        parameter.origin.begin = token().range.begin;
        parameter.name = name();
        eat("IN");
        parameter.type = type(parameter.typeSource, TypeUse::Signature);
        if (!mariaOracle() && (!parameter.type.arguments.empty() || parameter.type.lengthSemantics))
          failAt(parameter.type.origin, "Oracle cursor parameters require unconstrained types",
                 DiagnosticCode::InvalidQueryShape);
        std::uint32_t initializer = 0;
        if (eat("DEFAULT") || eat(":=")) {
          if (mariaOracle()) fail("MariaDB Oracle-mode cursor parameters require explicit arguments");
          ProceduralAstNode value;
          value.kind = ProceduralKind::CursorExpression;
          value.scope = enclosing;
          value.origin = value.expression = expressionUntil({",", ")"});
          parameter.initializer = value.origin;
          initializer = node(std::move(value));
        }
        parameter.origin.end = tokens[at - 1].range.end;
        cursor.parameters.push_back({declare(std::move(parameter)), initializer});
      } while (eat(","));
      need(")");
    }
    if (is("RETURN"))
      fail("cursor declarations with an explicit return type require a row-type model",
           DiagnosticCode::UnsupportedSyntax);
    need("IS");
    const auto first = at;
    n.expression = statementExpression();
    const auto into = selectIntoTokens(first, at).second;
    if (into != at)
      failAt(tokens[into].range, "an Oracle cursor query cannot contain INTO",
             DiagnosticCode::InvalidQueryShape);
    n.origin.end = token().range.end;
    leave();
    statementEnd();
    const auto position = cursor.origin;
    n.cursor = CursorUse{declareCursor(std::move(cursor)), position, {}, {}, {}};
    return node(std::move(n));
  }
  void mariaPlCursorCall(ProceduralAstNode &n, bool argumentsAllowed) {
    auto &use = n.cursor.emplace();
    use.origin = token().range;
    if (atCompletionSite()) completionSite->cursorName = true;
    const auto spelling = name();
    use.cursor = findCursor(spelling);
    if (!use.cursor)
      recordDiagnostic(out, lexed.options.limits.diagnostics,
          {DiagnosticCode::InvalidQueryShape, use.origin, "undeclared MariaDB cursor: " + spelling});
    if (argumentsAllowed) cursorArguments(n);
  }
  void oracleCursorCall(ProceduralAstNode &n, bool argumentsAllowed = true) {
    auto &use = n.cursor.emplace();
    use.origin = token().range;
    if (completionSite && completionSite->offset == use.origin.begin &&
        n.kind != ProceduralKind::QueryForSource)
      completionSite->cursorName = true;
    auto spelling = name();
    if (eat(".")) {
      if (completionSite && completionSite->offset == token().range.begin &&
          n.kind != ProceduralKind::QueryForSource)
        completionSite->cursorName = true;
      const auto owner = std::exchange(spelling, name());
      use.origin.end = tokens[at - 1].range.end;
      use.cursor = oracleVisibleCursor(spelling, owner);
      if (use.cursor) use.oracleQualifier = owner;
      else use.variable = qualifiedLocal(owner, spelling);
    } else {
      for (auto visible = scope; visible && !use.cursor && !use.variable;
           visible = out.ast.scopes[visible].parent) {
        if (const auto found = cursors.find({visible, spelling}); found != cursors.end())
          use.cursor = found->second;
        for (auto id : out.ast.scopes[visible].symbols)
          if (out.ast.symbols[id].name == spelling) {
            use.variable = id;
            break;
          }
      }
    }
    if (use.variable) {
      const auto &symbol = out.ast.symbols.at(use.variable);
      const bool legacyFor = n.kind == ProceduralKind::QueryForSource && !n.oracleCursorIteration;
      if (!oracleRefcursor(symbol) || legacyFor)
        failAt(use.origin, legacyFor
            ? "cursor FOR requires an explicit Oracle cursor"
            : "expected an Oracle REF CURSOR variable", DiagnosticCode::InvalidQueryShape);
      return;
    }
    if (!use.cursor)
      recordDiagnostic(out, lexed.options.limits.diagnostics,
                       {DiagnosticCode::InvalidQueryShape, use.origin,
                        std::string(out.ast.edbSpl ? "undeclared SPL cursor: " : "undeclared Oracle cursor: ") + spelling});
    if (argumentsAllowed) cursorArguments(n);
  }
  void cursorArguments(ProceduralAstNode &n) {
    const bool pg = lexed.dialect == Dialect::PostgreSQL;
    auto &use = *n.cursor;
    const auto &formals = out.ast.cursors[use.cursor].parameters;
    std::set<ProceduralSymbolId> bound;
    bool namedSeen = false;
    if (eat("(") && !eat(")")) {
      do {
        if (use.arguments.size() >= lexed.options.limits.columnsPerQuery)
          fail("cursor argument count exceeds the column limit", DiagnosticCode::ResourceLimit);
        if (completionSite && completionSite->offset == token().range.begin) {
          completionSite->cursorAssociationPresent = is("=>", 1) || (pg && is(":=", 1));
          if (!mariaOracle()) for (const auto &formal : formals)
            if (!bound.count(formal.symbol))
              completionSite->cursorArguments.push_back(out.ast.symbols[formal.symbol].name);
        }
        const auto start = token().range;
        ProceduralCursorArgument argument;
        auto formal = formals.end();
        if (mariaOracle() && (is("=>", 1) || (is("=", 1) && is(">", 2))))
          fail("MariaDB cursor arguments are positional");
        if (is("=>", 1) || (pg && is(":=", 1))) {
          argument.name = name();
          take();
          namedSeen = true;
          formal = std::find_if(formals.begin(), formals.end(), [&](const auto &candidate) {
            return out.ast.symbols[candidate.symbol].name == argument.name;
          });
        } else {
          if (namedSeen)
            failAt(start, "positional cursor arguments must precede named arguments",
                   DiagnosticCode::InvalidQueryShape);
          if (use.arguments.size() < formals.size()) formal = formals.begin() + use.arguments.size();
        }
        if (use.cursor) {
          if (formal == formals.end())
            recordDiagnostic(out, lexed.options.limits.diagnostics,
                {DiagnosticCode::InvalidQueryShape, start, argument.name.empty()
                    ? "too many cursor arguments" : "unknown cursor parameter: " + argument.name});
          else if (!bound.insert(formal->symbol).second)
            recordDiagnostic(out, lexed.options.limits.diagnostics,
                {DiagnosticCode::InvalidQueryShape, start, "cursor parameter is supplied more than once"});
        }
        ProceduralAstNode value;
        value.kind = ProceduralKind::CursorExpression;
        value.scope = scope;
        value.origin = value.expression = expressionUntil({",", ")"});
        argument.expression = node(std::move(value));
        use.arguments.push_back(std::move(argument));
      } while (eat(","));
      need(")");
    }
    for (const auto &formal : formals)
      if (!formal.initializer && !bound.count(formal.symbol))
        recordDiagnostic(out, lexed.options.limits.diagnostics,
            {DiagnosticCode::InvalidQueryShape, use.origin,
             "missing cursor parameter: " + out.ast.symbols[formal.symbol].name});
  }
  void oracleBulkFetchTargets(OracleBulkFetch &fetch) {
    fetch.origin.begin = tokens[at - 1].range.begin;
    completionKeywords({"COLLECT INTO"});
    need("COLLECT");
    completionKeywords({"INTO"});
    need("INTO");
    const auto namePart = [&] {
      if (atCompletionSite()) {
        completionSite->variableTarget = true;
        completionSite->oracleBulkDestination = true;
      }
      name(false);
    };
    do {
      if (fetch.targets.size() >= lexed.options.limits.columnsPerQuery)
        fail("FETCH target count exceeds the column limit", DiagnosticCode::ResourceLimit);
      ProceduralAstNode target;
      target.kind = ProceduralKind::CursorExpression;
      target.scope = scope;
      target.expression.begin = token().range.begin;
      if (token().kind == TokenKind::Parameter && !token().value.empty() && token().value.front() == ':') {
        take();
      } else {
        namePart();
        for (std::size_t depth = 0; is(".") || is("("); ++depth) {
          if (depth >= lexed.options.limits.nesting)
            fail("FETCH target exceeds the collection access depth limit", DiagnosticCode::ResourceLimit);
          if (eat(".")) {
            namePart();
          } else {
            need("(");
            expressionUntil({",", ")", ";"});
            need(")");
          }
        }
      }
      target.expression.end = tokens[at - 1].range.end;
      target.origin = target.expression;
      fetch.targets.push_back(node(std::move(target)));
    } while (eat(","));
    completionKeywords({"LIMIT"});
    if (eat("LIMIT")) {
      ProceduralAstNode limit;
      limit.kind = ProceduralKind::CursorExpression;
      limit.scope = scope;
      limit.origin = limit.expression = expressionUntil({";"});
      fetch.limit = node(std::move(limit));
    }
    fetch.origin.end = tokens[at - 1].range.end;
  }
  void oracleCursorStatement(ProceduralAstNode &n) {
    const auto operation = structuralSpelling(take());
    n.kind = operation == "OPEN" ? ProceduralKind::CursorOpen
           : operation == "FETCH" ? ProceduralKind::CursorFetch
                                  : ProceduralKind::CursorClose;
    oracleCursorCall(n, n.kind == ProceduralKind::CursorOpen);
    if (n.kind == ProceduralKind::CursorOpen && n.cursor->variable) {
      const auto &symbol = out.ast.symbols.at(n.cursor->variable);
      if (!routineSymbolWritable({lexed.dialect, lexed.options.extension}, symbol))
        failAt(n.cursor->origin, "OPEN FOR needs a writable cursor variable",
               DiagnosticCode::InvalidQueryShape);
      need("FOR");
      const bool strong = symbol.oracleRefCursorType &&
          out.ast.oracleRefCursorTypes[symbol.oracleRefCursorType].result.has_value();
      if (completionSite && completionSite->offset == token().range.begin) {
        completionSite->cursorOpenQueryStart = true;
        completionSite->oracleCursorOpenStatic = strong;
      }
      std::size_t parens = 0;
      while (is("(", parens)) {
        checkStop(lexed);
        ++parens;
      }
      if (is("SELECT", parens) || is("WITH", parens)) {
        if (parens) fail("OPEN FOR expects an unparenthesized SELECT or WITH query");
        n.expression = statementExpression();
      } else {
        if (strong)
          failAt(n.cursor->origin, "a strong Oracle REF CURSOR requires a static OPEN FOR query",
                 DiagnosticCode::InvalidQueryShape);
        oracleDynamicCommand(n, true);
      }
    }
    if (n.kind == ProceduralKind::CursorFetch) {
      if (lexed.options.extension == SqlExtension::None)
        completionKeywords({"INTO", "BULK COLLECT INTO"});
      if (eat("BULK")) {
        if (lexed.options.extension != SqlExtension::None)
          fail("FETCH BULK COLLECT requires native Oracle PL/SQL", DiagnosticCode::UnsupportedSyntax);
        oracleBulkFetchTargets(n.cursor->oracleBulkFetch.emplace());
      } else {
        need("INTO");
        dynamicDestinationList(n.cursor->destinations, "FETCH INTO");
      }
    }
    statementEnd();
  }
  bool postgresBoundCursorAhead() const {
    if (token().kind != TokenKind::Word && token().kind != TokenKind::Identifier) return false;
    return is("CURSOR", 1) || (is("SCROLL", 1) && is("CURSOR", 2)) ||
           (is("NO", 1) && is("SCROLL", 2) && is("CURSOR", 3));
  }
  PgCursorScroll postgresCursorScroll() {
    if (eat("SCROLL")) return PgCursorScroll::Yes;
    if (!eat("NO")) return PgCursorScroll::Default;
    need("SCROLL");
    return PgCursorScroll::No;
  }
  std::uint32_t postgresBoundCursorDeclaration() {
    ProceduralAstNode declaration;
    declaration.kind = ProceduralKind::CursorDeclare;
    declaration.origin.begin = token().range.begin;
    ProceduralCursor cursor;
    cursor.origin = token().range;
    cursor.name = name();
    cursor.scroll = postgresCursorScroll();
    need("CURSOR");
    declaration.scope = enter();
    if (eat("(") && !eat(")")) {
      do {
        if (cursor.parameters.size() >= lexed.options.limits.columnsPerQuery)
          fail("cursor parameter count exceeds the column limit", DiagnosticCode::ResourceLimit);
        ProceduralSymbol parameter;
        parameter.kind = SymbolKind::CursorParameter;
        parameter.origin.begin = token().range.begin;
        parameter.name = name();
        parameter.type = type(parameter.typeSource, TypeUse::Declaration);
        parameter.origin.end = tokens[at - 1].range.end;
        cursor.parameters.push_back({declare(std::move(parameter)), 0});
      } while (eat(","));
      need(")");
    }
    if (!eat("FOR")) need("IS");
    if (completionSite && completionSite->offset == token().range.begin)
      completionSite->cursorOpenQueryStart = true;
    declaration.expression = statementExpression();
    need(";");
    declaration.origin.end = tokens[at - 1].range.end;
    leave();
    ProceduralSymbol variable;
    variable.name = cursor.name;
    variable.origin = cursor.origin;
    variable.type.name = {"refcursor"};
    variable.type.origin = cursor.origin;
    cursor.postgresVariable = declare(std::move(variable));
    const auto origin = cursor.origin;
    declaration.cursor = CursorUse{declareCursor(std::move(cursor)), origin, {}, {}, {}};
    return node(std::move(declaration));
  }
  bool postgresCursorForAhead(std::size_t i) {
    if (i >= tokens.size() ||
        (tokens[i].kind != TokenKind::Word && tokens[i].kind != TokenKind::Identifier) ||
        structuralSpelling(tokens[i]) == "REVERSE") return false;
    const auto second = i + 1 < tokens.size() ? structuralSpelling(tokens[i + 1]) : std::string{};
    if (second != "LOOP" && second != "(" && second != ".") return false;
    std::size_t parens = 0;
    for (; i < tokens.size(); ++i) {
      checkStop(lexed);
      const auto word = structuralSpelling(tokens[i]);
      if (word == "(") ++parens;
      else if (word == ")" && parens) --parens;
      else if (!parens && word == "LOOP") return true;
      else if (!parens && (word == ".." || word == ";" || word == "END")) break;
    }
    return false;
  }
  void postgresCursorVariable(ProceduralAstNode &node, bool boundRequired = false) {
    auto &use = node.cursor.emplace();
    use.origin = token().range;
    if (completionSite && completionSite->offset == use.origin.begin)
      completionSite->cursorName = true;
    if (token().kind == TokenKind::Parameter) {
      const auto positional = take().value;
      forEachPostgresParameter(out.ast, [&](std::size_t ordinal, ProceduralSymbolId id) {
        if (positional == "$" + std::to_string(ordinal)) use.variable = id;
      });
    } else {
      auto spelling = name();
      std::string label;
      if (eat(".")) {
        label = std::exchange(spelling, name());
        use.origin.end = tokens[at - 1].range.end;
        use.variable = qualifiedLocal(label, spelling);
      } else {
        use.variable = find(spelling);
      }
      for (auto visible = scope; visible && !use.cursor; visible = out.ast.scopes[visible].parent) {
        const auto found = cursors.find({visible, spelling});
        if (found != cursors.end() &&
            out.ast.cursors[found->second].postgresVariable == use.variable)
          use.cursor = found->second;
      }
    }
    if (!use.variable ||
        (!postgresRefcursor(out.ast.symbols[use.variable]) &&
         out.ast.symbols[use.variable].type.anchor != TypeAnchor::Type))
      recordDiagnostic(out, lexed.options.limits.diagnostics,
          {DiagnosticCode::InvalidQueryShape, use.origin, "expected a PL/pgSQL refcursor variable"});
    if (boundRequired) {
      if (!use.cursor)
        recordDiagnostic(out, lexed.options.limits.diagnostics,
            {DiagnosticCode::InvalidQueryShape, use.origin, "cursor FOR requires a bound cursor"});
      cursorArguments(node);
    }
  }
  void postgresCursorStatement(ProceduralAstNode &statement) {
    const auto command = structuralSpelling(take());
    if (command == "OPEN") {
      statement.kind = ProceduralKind::CursorOpen;
      postgresCursorVariable(statement);
      auto &use = *statement.cursor;
      if (use.cursor) {
        cursorArguments(statement);
      } else {
        use.openScroll = postgresCursorScroll();
        need("FOR");
        if (completionSite && completionSite->offset == token().range.begin)
          completionSite->cursorOpenQueryStart = true;
        if (eat("EXECUTE")) postgresDynamicCommand(statement, false);
        else statement.expression = statementExpression();
      }
    } else if (command == "CLOSE") {
      statement.kind = ProceduralKind::CursorClose;
      postgresCursorVariable(statement);
    } else {
      const bool fetch = command == "FETCH";
      statement.kind = fetch ? ProceduralKind::CursorFetch : ProceduralKind::CursorMove;
      std::optional<ProceduralCursorMovement> move;
      if (completionSite && completionSite->offset == token().range.begin) {
        completionSite->cursorKeywords = {"NEXT", "PRIOR", "FIRST", "LAST", "ABSOLUTE",
            "RELATIVE", "FORWARD", "BACKWARD", "FROM", "IN"};
        if (!fetch) completionSite->cursorKeywords.push_back("ALL");
      }
      for (const auto direction : {PgCursorDirection::Next, PgCursorDirection::Prior,
            PgCursorDirection::First, PgCursorDirection::Last, PgCursorDirection::Absolute,
            PgCursorDirection::Relative, PgCursorDirection::Forward, PgCursorDirection::Backward}) {
        if (!eat(pgCursorDirectionName(direction))) continue;
        move.emplace().direction = direction;
        break;
      }
      if (!move && eat("ALL")) move.emplace().all = true;
      const bool countRequired = move && (move->direction == PgCursorDirection::Absolute ||
                                         move->direction == PgCursorDirection::Relative);
      const bool countPossible = !move || move->direction == PgCursorDirection::Forward ||
                                        move->direction == PgCursorDirection::Backward;
      const auto cursorSpelling = token(1).kind == TokenKind::End || is("INTO", 1) ||
                                  is(";", 1) || is(".", 1);
      if (move && !move->all && countPossible && eat("ALL")) move->all = true;
      if (countRequired || ((!move || !move->all) && countPossible &&
          !cursorSpelling && !is("FROM") && !is("IN"))) {
        if (!move) move.emplace().direction = PgCursorDirection::Forward;
        ProceduralAstNode count;
        count.kind = ProceduralKind::CursorExpression;
        count.scope = scope;
        count.origin = count.expression = expressionUntil({"FROM", "IN", ";"});
        move->count = node(std::move(count));
        if (!eat("FROM")) need("IN");
      } else if (!eat("FROM")) {
        eat("IN");
      }
      if (fetch && move && (move->all || (move->count &&
          (move->direction == PgCursorDirection::Forward || move->direction == PgCursorDirection::Backward))))
        fail("PL/pgSQL FETCH cannot request multiple rows", DiagnosticCode::InvalidQueryShape);
      postgresCursorVariable(statement);
      statement.cursor->movement = move;
      if (fetch) {
        need("INTO");
        dynamicDestinationList(statement.cursor->destinations, "FETCH INTO");
      }
    }
    need(";");
  }
  std::uint32_t cursorDeclaration() {
    ProceduralAstNode n;
    n.kind = ProceduralKind::CursorDeclare;
    n.scope = scope;
    n.origin.begin = take().range.begin;
    const auto position = token().range;
    auto spelling = name();
    need("CURSOR");
    need("FOR");
    const auto first = at;
    n.expression = statementExpression();
    if (n.expression.begin == n.expression.end)
      fail("DECLARE CURSOR requires a SELECT query");
    const auto into = selectIntoTokens(first, at).second;
    if (into != at)
      failAt(tokens[into].range, "a MySQL cursor query cannot contain INTO",
             DiagnosticCode::InvalidQueryShape);
    statementEnd();
    n.cursor = CursorUse{declareCursor({0, 0, std::move(spelling), position, {}}), position, {}, {}, {}};
    n.origin.end = tokens[at - 1].range.end;
    return node(std::move(n));
  }

  std::uint32_t firebirdCursorDeclaration() {
    const auto start = take().range.begin;
    ProceduralCursor cursor;
    cursor.origin.begin = token().range.begin;
    cursor.name = name();
    if (find(cursor.name))
      failAt(cursor.origin, "Firebird cursor duplicates a variable or parameter", DiagnosticCode::DuplicateAlias);
    if (eat("NO")) {
      need("SCROLL");
      cursor.scroll = PgCursorScroll::No;
    } else if (eat("SCROLL")) {
      cursor.scroll = PgCursorScroll::Yes;
    }
    need("CURSOR");
    need("FOR");
    need("(");
    if (!is("SELECT") && !is("WITH") && !is("(")) fail("Firebird cursor requires a SELECT query");
    ProceduralAstNode declaration;
    declaration.kind = ProceduralKind::CursorDeclare;
    declaration.scope = scope;
    declaration.expression = expressionUntil({")"});
    need(")");
    need(";");
    cursor.origin.end = tokens[at - 1].range.end;
    const auto id = declareCursor(cursor);
    ProceduralSymbol record;
    record.name = cursor.name;
    record.origin = cursor.origin;
    record.type.name = {"record"};
    record.type.origin = cursor.origin;
    record.typeCursor = id;
    record.constant = record.record = true;
    out.ast.cursors.at(id).firebirdRecord = declare(std::move(record));
    declaration.cursor = CursorUse{id, cursor.origin};
    declaration.origin = {start, cursor.origin.end};
    return node(std::move(declaration));
  }

  void firebirdCursorStatement(ProceduralAstNode &statement) {
    const auto operation = structuralSpelling(take());
    statement.kind = operation == "OPEN" ? ProceduralKind::CursorOpen :
        operation == "CLOSE" ? ProceduralKind::CursorClose : ProceduralKind::CursorFetch;
    auto &cursor = statement.cursor.emplace();
    if (operation == "FETCH") {
      static constexpr std::pair<const char *, PgCursorDirection> directions[] = {
          {"NEXT", PgCursorDirection::Next}, {"PRIOR", PgCursorDirection::Prior},
          {"FIRST", PgCursorDirection::First}, {"LAST", PgCursorDirection::Last},
          {"RELATIVE", PgCursorDirection::Relative}, {"ABSOLUTE", PgCursorDirection::Absolute}};
      for (const auto &[keyword, direction] : directions) {
        if (!eat(keyword)) continue;
        auto &movement = cursor.movement.emplace();
        movement.direction = direction;
        if (direction == PgCursorDirection::Relative || direction == PgCursorDirection::Absolute) {
          ProceduralAstNode count;
          count.scope = scope;
          count.kind = ProceduralKind::CursorExpression;
          count.origin = count.expression = expressionUntil({"FROM", ";"});
          movement.count = node(std::move(count));
        }
        need("FROM");
        break;
      }
      if (atCompletionSite() && !cursor.movement)
        completionSite->cursorKeywords = {"NEXT FROM", "PRIOR FROM", "FIRST FROM", "LAST FROM", "RELATIVE", "ABSOLUTE"};
    }
    cursor.origin = token().range;
    if (atCompletionSite()) completionSite->cursorName = true;
    const auto spelling = name();
    cursor.cursor = findCursor(spelling);
    if (cursor.cursor && out.ast.cursors.at(cursor.cursor).firebirdImplicit)
      failAt(cursor.origin, "FOR SELECT cursors cannot be opened, fetched, or closed explicitly",
             DiagnosticCode::InvalidQueryShape);
    if (!cursor.cursor)
      recordDiagnostic(out, lexed.options.limits.diagnostics,
          {DiagnosticCode::InvalidQueryShape, cursor.origin, "undeclared Firebird cursor: " + spelling});
    if (cursor.cursor && cursor.movement && cursor.movement->direction != PgCursorDirection::Next &&
        out.ast.cursors.at(cursor.cursor).scroll != PgCursorScroll::Yes)
      failAt(cursor.origin, "this Firebird FETCH direction requires a SCROLL cursor", DiagnosticCode::InvalidQueryShape);
    if (operation == "FETCH" && eat("INTO"))
      dynamicDestinationList(cursor.destinations, "FETCH INTO");
    need(";");
  }

  void cursorStatement(ProceduralAstNode &n) {
    const auto operation = structuralSpelling(take());
    n.kind = operation == "OPEN" ? ProceduralKind::CursorOpen
           : operation == "FETCH" ? ProceduralKind::CursorFetch
                                  : ProceduralKind::CursorClose;
    if (n.kind == ProceduralKind::CursorFetch) {
      if (eat("NEXT"))
        need("FROM");
      else
        eat("FROM");
    }
    if (mariaOracle()) {
      mariaPlCursorCall(n, n.kind == ProceduralKind::CursorOpen);
    } else {
      auto &use = n.cursor.emplace();
      use.origin = token().range;
      if (completionSite && completionSite->offset == use.origin.begin) completionSite->cursorName = true;
      const auto spelling = name();
      use.cursor = findCursor(spelling);
      if (!use.cursor)
        recordDiagnostic(out, lexed.options.limits.diagnostics,
            {DiagnosticCode::InvalidQueryShape, use.origin, "undeclared MySQL cursor: " + spelling});
    }
    if (n.kind == ProceduralKind::CursorFetch) {
      auto &use = *n.cursor;
      need("INTO");
      do {
        if (use.targets.size() >= lexed.options.limits.columnsPerQuery)
          fail("FETCH target count exceeds the column limit", DiagnosticCode::ResourceLimit);
        if (atCompletionSite()) completionSite->variableTarget = true;
        const auto origin = token().range;
        const auto target = scalarTarget("FETCH INTO");
        use.targets.push_back(target);
        if (mariaOracle()) use.destinations.push_back({target, {}, origin, {}});
      } while (eat(","));
    }
    statementEnd();
  }
  void selectTargets(ProceduralAstNode &n, std::size_t begin, std::size_t end) {
    if (lexed.dialect == Dialect::SQLServer || (!is("SELECT") && !is("WITH"))) return;
    if (lexed.dialect == Dialect::MySQL && lexed.options.extension == SqlExtension::None) return;
    const auto [select, into] = selectIntoTokens(begin, end);
    if (into == end) {
      if (firebird()) fail("Firebird PSQL SELECT requires INTO destinations");
      return;
    }
    if (lexed.dialect == Dialect::Oracle && lexed.options.extension == SqlExtension::None &&
        into > select + 2 && structuralSpelling(tokens[into - 2]) == "BULK" &&
        structuralSpelling(tokens[into - 1]) == "COLLECT") {
      n.oracleBulkSelect = true;
      return;
    }
    at = into + 1;
    if (lexed.dialect == Dialect::MySQL && (is("OUTFILE") || is("DUMPFILE"))) return;
    auto &assignment = n.selectInto.emplace();
    assignment.origin.begin = tokens[into].range.begin;
    assignment.mode = (firebird() || mysql(lexed.dialect)) ? SelectIntoMode::SingleRowOrUnchanged :
        (lexed.dialect == Dialect::Oracle || out.ast.edbSpl) ? SelectIntoMode::ExactlyOne : SelectIntoMode::FirstRowOrNull;
    if (lexed.dialect == Dialect::PostgreSQL && !out.ast.edbSpl && eat("STRICT"))
      assignment.mode = SelectIntoMode::ExactlyOne;
    if (mysql(lexed.dialect) && (is("OUTFILE") || is("DUMPFILE") || token().kind == TokenKind::Variable))
      fail("SELECT INTO file or session variable needs its own execution policy", DiagnosticCode::UnsupportedSyntax);
    bool wholeRecord = false;
    do {
      if (assignment.targets.size() >= lexed.options.limits.columnsPerQuery)
        fail("SELECT INTO target count exceeds the column limit", DiagnosticCode::ResourceLimit);
      if (firebird() && completionSite && (atCompletionSite() ||
          (is(":") && token(1).range.begin == completionSite->offset))) completionSite->variableTarget = true;
      ProceduralAstNode destination;
      const auto id = scalarTarget("SELECT INTO", !mysql(lexed.dialect) || lexed.dialect == Dialect::MariaDB
                                                   ? &destination : nullptr);
      if (destination.targetField) {
        SelectIntoAssignment::Field field{assignment.targets.size(), {}, destination.targetFieldOrigin};
        field.path.push_back(std::move(*destination.targetField));
        for (auto &part : destination.targetFieldPath) field.path.push_back(std::move(part));
        assignment.fields.push_back(std::move(field));
      } else if (id && out.ast.symbols[id].record) {
        wholeRecord = true;
      }
      assignment.targets.push_back(id);
    } while (eat(","));
    assignment.recordTarget = assignment.targets.size() == 1 && wholeRecord;
    if (wholeRecord && !assignment.recordTarget)
      fail("a record must be the sole SELECT INTO target", DiagnosticCode::InvalidQueryShape);
    assignment.origin.end = tokens[at - 1].range.end;
    if (firebird() && at < end) fail("Firebird SELECT INTO must follow the query clauses");
    const bool beforeProjection = lexed.dialect == Dialect::PostgreSQL && into == select + 1;
    if (at < end && !beforeProjection && !is("FROM") && !is("WHERE") && !is("GROUP") && !is("HAVING") &&
        !is("WINDOW") && !is("ORDER") && !is("LIMIT") && !is("OFFSET") && !is("FETCH") &&
        !is("FOR") && !is("UNION") && !is("EXCEPT") && !is("INTERSECT") && !is("MINUS"))
      fail("expected SELECT clause after INTO targets");
    at = end;
  }
  void firebirdReturningTargets(ProceduralAstNode &statement, std::size_t end) {
    const auto start = at;
    int parens = 0;
    bool returning = false;
    while (at < end) {
      if (!parens && is("RETURNING")) returning = true;
      if (!parens && returning && is("INTO")) break;
      if (is("(")) ++parens;
      else if (is(")")) --parens;
      take();
    }
    if (!returning) {
      at = start;
      return;
    }
    auto &into = statement.firebirdReturningInto.emplace();
    into.origin.begin = token().range.begin;
    need("INTO");
    dynamicDestinationList(into.targets, "RETURNING INTO");
    if (at != end) fail("Firebird RETURNING INTO must end the write statement");
    into.origin.end = tokens[at - 1].range.end;
    at = start;
  }
  void firebirdProcedureTargets(ProceduralAstNode &statement, std::size_t end) {
    const auto start = at;
    int parens = 0;
    while (at < end && (parens || !is("RETURNING_VALUES"))) {
      if (is("(")) ++parens;
      else if (is(")")) --parens;
      take();
    }
    if (at < end) {
      auto &output = statement.firebirdReturningInto.emplace();
      output.procedure = true;
      output.origin.begin = take().range.begin;
      const bool parenthesized = eat("(");
      dynamicDestinationList(output.targets, "RETURNING_VALUES");
      if (parenthesized) need(")");
      if (at != end) fail("Firebird RETURNING_VALUES must end the procedure invocation");
      output.origin.end = tokens[at - 1].range.end;
    }
    at = start;
  }
  void preparedCompletion(std::size_t first,std::size_t end) {
    if (!completionSite) return;
    const auto keyword=structuralSpelling(tokens[first]);
    const bool prepare=keyword=="PREPARE", execute=keyword=="EXECUTE";
    const auto nameAt=first+(prepare || execute?1:2);
    const auto follows=[&](std::size_t i) {
      return i<end && tokens[i].range.begin==completionSite->offset;
    };
    const auto isName=[&](std::size_t i) {
      return i<end && (tokens[i].kind==TokenKind::Word || tokens[i].kind==TokenKind::Identifier);
    };
    if (!(prepare || execute) && follows(first+1)) {
      completionSite->keywords={"PREPARE"};
      return;
    }
    if (!prepare && follows(nameAt)) {
      completionSite->preparedNameTarget=true;
      completionSite->preparedNames.assign(seenPrepared.begin(),seenPrepared.end());
    }
    if ((prepare || execute) && isName(nameAt) && follows(nameAt+1))
      completionSite->keywords={prepare?"FROM":"USING"};
    if (prepare && isName(nameAt) && end==nameAt+3 &&
        structuralSpelling(tokens[nameAt+1])=="FROM" &&
        (tokens[nameAt+2].kind==TokenKind::String || tokens[nameAt+2].kind==TokenKind::Variable)) {
      completionSite->preparedSqlLiteral |= follows(nameAt+2) &&
                                           tokens[nameAt+2].kind==TokenKind::String;
      const auto &name=tokens[nameAt];
      if (seenPrepared.size()<1024)
        seenPrepared.insert(canonicalIdentifier(lexed.dialect,name.value,name.kind==TokenKind::Identifier));
    } else if (!prepare && !execute && isName(nameAt) && end==nameAt+1 &&
               structuralSpelling(tokens[nameAt-1])=="PREPARE" && !follows(nameAt)) {
      const auto &name=tokens[nameAt];
      seenPrepared.erase(canonicalIdentifier(lexed.dialect,name.value,name.kind==TokenKind::Identifier));
    }
  }
  bool oracleProcedureInvocation(ProceduralAstNode &n) {
    if (lexed.dialect != Dialect::Oracle && !out.ast.edbSpl) return false;
    std::size_t part = 0;
    bool completingName = false;
    for (;;) {
      const auto &t = token(part);
      if (t.kind != TokenKind::Word && t.kind != TokenKind::Identifier) return false;
      completingName |= completionSite && t.range.begin == completionSite->offset;
      ++part;
      if (!is(".", part)) break;
      if (part >= 5) return false;
      ++part;
    }
    const bool parenthesized = is("(", part);
    if (completingName && !is(":=", part) && !is("=", part))
      completionSite->oracleProcedureName = true;
    if (!parenthesized && !is(";", part) &&
        !(completionRecovery && token(part).kind == TokenKind::End))
      return false;
    n.kind = ProceduralKind::Sql;
    n.oracleProcedureInvocation = parenthesized ? OracleProcedureInvocation::Parenthesized
                                                : OracleProcedureInvocation::Bare;
    n.expression = statementExpression();
    if (!completionRecovery || token().kind != TokenKind::End) need(";");
    return true;
  }
  std::uint32_t mysqlSetAssignments(ProceduralAstNode n, bool eventBody) {
    static const std::set<std::string> assignmentEnd{",", ";"};
    n.kind = ProceduralKind::MySqlSetAssignments;
    ProceduralAstNode item;
    do {
      if (n.children.size() >= lexed.options.limits.columnsPerQuery)
        fail("SET assignment count exceeds the list limit", DiagnosticCode::ResourceLimit);
      item = {};
      item.scope = scope;
      item.origin.begin = token().range.begin;
      if (token().kind == TokenKind::Variable) {
        const auto variable = take();
        if (!isCanonicalMySqlUserVariable(variable.value))
          failAt(variable.range, "setting a MySQL system variable requires an explicit session policy",
                 DiagnosticCode::UnsupportedSyntax);
        item.kind = ProceduralKind::MySqlSessionAssignment;
        item.sessionVariable = variable.value;
      } else {
        if (completionSite && token().range.begin == completionSite->offset)
          completionSite->variableTarget = true;
        item.kind = ProceduralKind::Assign;
        item.target = scalarTarget("assignment", &item, true);
      }
      if (!eat(":=") && !eat("=")) fail("expected assignment operator");
      const bool supportsDefault = lexed.dialect == Dialect::MariaDB && item.kind == ProceduralKind::Assign;
      if (atCompletionSite()) {
        using Default = RoutineCompletionSite::AssignmentDefault;
        if (!supportsDefault) completionSite->mysqlAssignmentDefault = Default::Unavailable;
        else completionSite->mysqlAssignmentDefault = isMySqlTriggerRow(out.ast, item.target)
            ? Default::MariaDbTriggerField : Default::MariaDbLocal;
      }
      if (is("DEFAULT") && (is(",", 1) || is(";", 1) || token(1).kind == TokenKind::End)) {
        if (!supportsDefault)
          fail("DEFAULT is unavailable for this MySQL-family variable assignment");
        item.mariaDbAssignmentDefault = take().range;
      } else {
        item.expression = expressionUntil(assignmentEnd);
      }
      item.origin.end = tokens[at - 1].range.end;
      if (!is(",") && n.children.empty()) {
        // Keep the established single-assignment node and its full span.
        if (!eventBody || token().kind != TokenKind::End) statementEnd();
        item.origin = {n.origin.begin, tokens[at - 1].range.end};
        return node(std::move(item));
      }
      n.children.push_back(node(std::move(item)));
    } while (eat(","));
    if (!eventBody || token().kind != TokenKind::End) statementEnd();
    n.origin.end = tokens[at - 1].range.end;
    return node(std::move(n));
  }
  std::uint32_t statement(bool eventBody = false, ProceduralSymbolId bulkIndex = 0) {
    if (++depth > lexed.options.limits.nesting)
      fail("procedural statement nesting exceeded",
           DiagnosticCode::ResourceLimit);
    struct DepthGuard {
      std::size_t &depth;
      ~DepthGuard() { --depth; }
    } guard{depth};
    const auto begin = token().range.begin;
    const bool my = mysql(lexed.dialect);
    const bool mariaPl = mariaOracle();
    const bool mysqlPsm = my && !mariaPl;
    const bool plLoop = lexed.dialect == Dialect::PostgreSQL || lexed.dialect == Dialect::Oracle || mariaPl;
    const bool tsqlBeginTransaction = lexed.dialect == Dialect::SQLServer && is("BEGIN") &&
        (is("TRAN", 1) || is("TRANSACTION", 1) || is("DISTRIBUTED", 1));
    if (lexed.dialect == Dialect::SQLServer && !jumpTargets.empty() && atCompletionSite()) {
      completionSite->statement = true;
      completionSite->sqlServerLoopJump = true;
    }
    const bool firebirdSession = firebird() &&
        ((is("SET") && (is("DECFLOAT", 1) || is("TIME", 1))) || (is("ALTER") && is("SESSION", 1)));
    ProceduralAstNode n;
    n.scope = scope;
    n.origin.begin = begin;
    if (firebird()) {
      n.loopLabel = loopLabel(false, false);
      if (is("BEGIN")) return block();
      if (eat("IN")) {
        need("AUTONOMOUS");
        need("TRANSACTION");
        completionKeywords({"DO"});
        need("DO");
        n.kind = ProceduralKind::FirebirdAutonomousTransaction;
        n.children.push_back(statement());
        n.origin.end = tokens[at - 1].range.end;
        return node(std::move(n));
      }
      if (eat("EXCEPTION")) {
        firebirdRaise(n);
        n.origin.end = tokens[at - 1].range.end;
        return node(std::move(n));
      }
      if (eat("DECLARE")) fail("Firebird declarations belong before the module BEGIN");
      if (eat("FOR")) {
        firebirdQueryFor(n);
        n.origin.end = tokens[at - 1].range.end;
        return node(std::move(n));
      }
      if (is("EXECUTE") && (is("STATEMENT", 1) ||
          (completionSite && token(1).range.begin == completionSite->offset && !is("PROCEDURE", 1)))) {
        take();
        n.kind = ProceduralKind::ExecuteDynamic;
        firebirdDynamicCommand(n, false);
        need(";");
        n.origin.end = tokens[at - 1].range.end;
        return node(std::move(n));
      }
      if (is("OPEN") || is("FETCH") || is("CLOSE")) {
        firebirdCursorStatement(n);
        n.origin.end = tokens[at - 1].range.end;
        return node(std::move(n));
      }
      if (is("LEAVE") || is("BREAK") || is("CONTINUE")) {
        loopJump(n, false);
        n.origin.end = tokens[at - 1].range.end;
        return node(std::move(n));
      }
      if (is("IF") || is("WHILE")) {
        n.kind = eat("IF") ? ProceduralKind::If : ProceduralKind::While;
        if (n.kind == ProceduralKind::While) need("WHILE");
        need("(");
        n.expression = expressionUntil({")"});
        need(")");
        if (n.kind == ProceduralKind::If) {
          completionKeywords({"THEN"});
          need("THEN");
          n.children.push_back(statement());
          completionKeywords({"ELSE"});
          if (eat("ELSE")) n.otherwise.push_back(statement());
        } else {
          completionKeywords({"DO"});
          need("DO");
          beginLoop(n);
          n.children.push_back(statement());
          jumpTargets.pop_back();
        }
        n.origin.end = tokens[at - 1].range.end;
        return node(std::move(n));
      }
      if (is("SUSPEND") || is("EXIT")) {
        if (eat("SUSPEND")) {
          if (out.ast.function || out.ast.firebirdModule->outputs.empty())
            fail("Firebird SUSPEND requires a procedure or block with output parameters",
                 DiagnosticCode::InvalidQueryShape);
          n.kind = ProceduralKind::FirebirdSuspend;
        } else {
          need("EXIT");
          n.kind = ProceduralKind::FirebirdExit;
        }
        need(";");
        n.origin.end = tokens[at - 1].range.end;
        return node(std::move(n));
      }
      if (is("RETURN") && !out.ast.function) fail("use EXIT to leave a Firebird procedure or block");
      if (is("NULL") || is("DO") || is("CALL") || is("CASE") || (is("SET") && !firebirdSession))
        fail("this construct is unavailable as a Firebird PSQL statement");
    }
    n.loopLabel = loopLabel(mysqlPsm, plLoop && !mariaPl);
    if ((is("BEGIN") && !tsqlBeginTransaction) || (!mariaPl && (mysqlBlockLabelAhead() || hasLabel())) ||
        (is("DECLARE") && lexed.dialect != Dialect::SQLServer)) {
      auto id = block();
      if (lexed.dialect == Dialect::SQLServer)
        eat(";");
      else
        need(";");
      return id;
    }
    const bool tsqlCursorDeclaration = lexed.dialect == Dialect::SQLServer && is("DECLARE") &&
        token(1).kind != TokenKind::Parameter &&
        (is("CURSOR", 2) || is("INSENSITIVE", 2) || is("SCROLL", 2));
    if (tsqlCursorDeclaration && completionSite && begin < completionSite->offset &&
        completionSite->sqlServerDeclaredCursors.size() < 1024)
      completionSite->sqlServerDeclaredCursors.emplace(token(1).value, is("GLOBAL", 3));
    const bool tsqlCursor = lexed.dialect == Dialect::SQLServer &&
        (tsqlCursorDeclaration || is("OPEN") || is("FETCH") || is("CLOSE") || is("DEALLOCATE") ||
         (is("SET") && token(1).kind == TokenKind::Parameter && is("=", 2) && is("CURSOR", 3)));
    if (lexed.dialect == Dialect::SQLServer && is("DECLARE") &&
        token(1).kind == TokenKind::Parameter &&
        (is("TABLE", 2) || (is("AS", 2) && is("TABLE", 3)))) {
      n.kind = ProceduralKind::SqlServerTableDeclaration;
      n.expression = statementExpression();
      statementEnd();
      n.origin.end = tokens[at - 1].range.end;
      return node(std::move(n));
    }
    if (lexed.dialect == Dialect::SQLServer && is("DECLARE") && !tsqlCursorDeclaration) {
      const auto old = pendingDeclarations.size();
      variableDeclaration(true);
      while (eat(",")) variableDeclaration(false);
      const auto first = pendingDeclarations.begin() + old;
      if (first + 1 == pendingDeclarations.end()) {
        const auto id = *first;
        pendingDeclarations.resize(old);
        return id;
      }
      n.kind = ProceduralKind::Block;
      n.children.assign(first, pendingDeclarations.end());
      pendingDeclarations.resize(old);
      n.origin.end = tokens[at - 1].range.end;
      for (const auto id : n.children)
        out.ast.symbols[out.ast.nodes[id].target].origin.end = token().range.begin;
      return node(std::move(n));
    }
    if (my && is("HANDLER"))
      fail("HANDLER is not permitted inside MySQL or MariaDB stored programs", DiagnosticCode::InvalidQueryShape);
    if (my && (is("LOCK") || is("UNLOCK")) && (is("TABLES", 1) || is("TABLE", 1)))
      fail("LOCK TABLES and UNLOCK TABLES are unavailable in MySQL-family stored programs",
           DiagnosticCode::InvalidQueryShape);
    const bool nativeMySql = lexed.dialect == Dialect::MySQL || lexed.dialect == Dialect::MariaDB;
    const bool restrictedMySql = nativeMySql && (out.ast.function || out.ast.mySqlTrigger);
    const bool mysqlStandaloneQuery = [&] {
      if (lexed.dialect != Dialect::MySQL || lexed.options.extension != SqlExtension::None) return false;
      std::size_t lead = 0;
      while (lead < lexed.options.limits.nesting && is("(", lead)) ++lead;
      return is("TABLE", lead) || (is("VALUES", lead) && is("ROW", lead + 1)) ||
             (lead && (is("SELECT", lead) || is("WITH", lead)));
    }();
    if (nativeMySql && (is("USE") || (is("ALTER") && is("VIEW", 1)) ||
                        (is("LOAD") && (is("DATA", 1) || is("XML", 1)))))
      fail(token().value + " is unavailable in MySQL-family stored programs", DiagnosticCode::InvalidQueryShape);
    const bool triggerDdl = out.ast.mySqlTrigger &&
        (((is("CREATE") || (is("DROP") && !is("PREPARE", 1))) && !is("TEMPORARY", 1)) ||
         is("ALTER") || is("RENAME"));
    if (restrictedMySql && (is("TRUNCATE") || is("FLUSH") || triggerDdl))
      fail("implicit commit is unavailable inside a MySQL-family stored function or trigger",
           DiagnosticCode::InvalidQueryShape);
    const bool mysqlInspection = nativeMySql && (is("SHOW") || is("DESCRIBE") || is("DESC") || is("EXPLAIN"));
    const bool mysqlDo = is("DO") &&
        hasFeatureGrammar({lexed.dialect, lexed.options.extension}, SqlFeature::MySqlDo);
    const bool tsqlTransaction = lexed.dialect == Dialect::SQLServer &&
        (tsqlBeginTransaction || is("COMMIT") || is("ROLLBACK") || is("SAVE"));
    const bool splTransaction = out.ast.edbSpl && (is("COMMIT") || is("ROLLBACK") || is("SAVEPOINT"));
    const bool transaction = tsqlTransaction || splTransaction ||
        (my && ((is("START") && is("TRANSACTION", 1)) || is("COMMIT") || is("ROLLBACK")));
    if (transaction && restrictedMySql)
      fail("transaction control is unavailable in stored functions and triggers", DiagnosticCode::InvalidQueryShape);
    if (tsqlTransaction && out.ast.function)
      fail("transaction control is unavailable in a T-SQL function", DiagnosticCode::InvalidQueryShape);
    const bool tsqlExec = lexed.dialect == Dialect::SQLServer && (is("EXEC") || is("EXECUTE"));
    const bool tsqlXmlWrite = lexed.dialect == Dialect::SQLServer && is("SET") &&
                              token(1).kind == TokenKind::Parameter && is(".", 2);
    const bool tsqlSet = lexed.dialect == Dialect::SQLServer && is("SET") &&
        (out.ast.anonymousBlock || sqlServerSetSpelling(structuralSpelling(token(1)), false) ||
         (is("STATISTICS", 1) && sqlServerSetSpelling(structuralSpelling(token(2)), true)));
    const bool pgCursor = lexed.dialect == Dialect::PostgreSQL && !out.ast.edbSpl &&
        (is("OPEN") || is("FETCH") || is("CLOSE") || is("MOVE")) &&
        !is(":=", 1) && !is("=", 1) && !is(".", 1);
    const bool pgNotification = lexed.dialect == Dialect::PostgreSQL &&
        (is("LISTEN") || is("NOTIFY") || is("UNLISTEN")) &&
        (token(1).kind == TokenKind::Word || token(1).kind == TokenKind::Identifier || is("*", 1));
    const bool cursor = pgCursor || ((my || lexed.dialect == Dialect::Oracle || out.ast.edbSpl) &&
                        (is("OPEN") || is("FETCH") || is("CLOSE")));
    const bool signal = my && (is("SIGNAL") || is("RESIGNAL"));
    const bool preparedDialect=lexed.dialect==Dialect::MySQL || lexed.dialect==Dialect::MariaDB;
    const bool prepared=preparedDialect && (is("PREPARE") || is("EXECUTE") || is("DEALLOCATE") ||
        (is("DROP") && (is("PREPARE",1) || (completionSite && token(1).range.begin==completionSite->offset))));
    if (prepared && restrictedMySql)
      fail("dynamic prepared statements are unavailable in stored functions and triggers", DiagnosticCode::InvalidQueryShape);
    const bool pgExecute = lexed.dialect == Dialect::PostgreSQL && !out.ast.edbSpl && is("EXECUTE") &&
                           !is(":=", 1) && !is("=", 1) && !is(".", 1);
    const bool oracleExecute = (lexed.dialect == Dialect::Oracle || out.ast.edbSpl) && is("EXECUTE") &&
        (is("IMMEDIATE", 1) || (completionSite && token(1).range.begin == completionSite->offset));
    const bool firebirdExecuteProcedure = firebird() && is("EXECUTE") && is("PROCEDURE", 1);
    if (mariaPl && (is("REPEAT") || is("LEAVE") || is("ITERATE")))
      fail("MariaDB Oracle-mode loops use LOOP, EXIT and CONTINUE");
    if ((!plLoop && (is("FOR") || is("EXIT") ||
                     (lexed.dialect != Dialect::SQLServer && is("CONTINUE")))) ||
        (!plLoop && !my && is("LOOP")) || (!my && (is("REPEAT") || is("LEAVE") || is("ITERATE"))) ||
        (!prepared && !tsqlExec && !pgExecute && !oracleExecute && !firebirdExecuteProcedure &&
         (is("EXECUTE") || is("EXEC"))) || (!cursor && !tsqlCursor && (is("OPEN") || is("FETCH") || is("CLOSE"))) ||
        (lexed.dialect != Dialect::PostgreSQL && !mariaPl && is("RAISE") && !is(";", 1)) ||
        (!signal && (is("SIGNAL") || is("RESIGNAL"))) ||
        (!transaction && (is("COMMIT") || is("ROLLBACK"))))
      fail("procedural construct " + token().value +
               " requires a dedicated control-flow/exception/transaction "
               "mapping",
           DiagnosticCode::UnsupportedSyntax);
    if (cursor) {
      if (my) cursorStatement(n);
      else if (pgCursor) postgresCursorStatement(n);
      else oracleCursorStatement(n);
    } else if (signal) {
      mysqlSignal(n);
    } else if (my && is("GET")) {
      getMySqlDiagnostics(n);
    } else if (lexed.dialect == Dialect::SQLServer && token().kind == TokenKind::Word &&
        token(1).kind == TokenKind::Word && is("SET") && is("NOCOUNT", 1)) {
      if (out.ast.function)
        fail("SET NOCOUNT is only supported in T-SQL procedures");
      take();
      take();
      if (token().kind != TokenKind::Word || (!is("ON") && !is("OFF")))
        fail("SET NOCOUNT requires ON or OFF");
      n.kind = eat("ON") ? ProceduralKind::SetNoCountOn : ProceduralKind::SetNoCountOff;
      if (n.kind == ProceduralKind::SetNoCountOff)
        need("OFF");
      eat(";");
    } else if (eat("IF")) {
      n.kind = ProceduralKind::If;
      const bool tsql = lexed.dialect == Dialect::SQLServer;
      n.expression = tsql ? sqlServerControlPredicate() : expressionUntil({"THEN"});
      if (completionRecovery && (lexed.dialect == Dialect::Oracle || mariaPl || out.ast.mySqlTrigger) && token().kind == TokenKind::End) {
        n.origin.end = n.expression.end;
        return node(std::move(n));
      }
      if (tsql) {
        n.children.push_back(statement());
        if (eat("ELSE"))
          n.otherwise.push_back(statement());
        eat(";");
      } else {
        need("THEN");
        n.children = list({"ELSE", "ELSEIF", "ELSIF", "END"}, RoutineEnd::If);
        std::vector<ProceduralAstNode> alternatives;
        while (is("ELSIF") || is("ELSEIF")) {
          if ((mysqlPsm && !is("ELSEIF")) ||
              ((lexed.dialect == Dialect::Oracle || mariaPl) && !is("ELSIF")))
            fail("this dialect uses a different ELSIF/ELSEIF spelling");
          if (alternatives.size() >=
              std::min<std::size_t>(256, lexed.options.limits.nesting))
            fail("conditional alternative budget exceeded",
                 DiagnosticCode::ResourceLimit);
          ProceduralAstNode branch;
          branch.kind = ProceduralKind::If;
          branch.scope = scope;
          branch.origin.begin = take().range.begin;
          branch.expression = expressionUntil({"THEN"});
          need("THEN");
          branch.children = list({"ELSE", "ELSIF", "ELSEIF", "END"}, RoutineEnd::If);
          alternatives.push_back(std::move(branch));
        }
        if (eat("ELSE"))
          n.otherwise = list({"END"}, RoutineEnd::If);
        need("END");
        need("IF");
        need(";");
        for (auto it = alternatives.rbegin(); it != alternatives.rend(); ++it) {
          it->otherwise = std::move(n.otherwise);
          it->origin.end = tokens[at - 1].range.end;
          n.otherwise = {node(std::move(*it))};
        }
      }
    } else if (eat("CASE")) {
      caseStatement(n);
    } else if (eat("FOR")) {
      if (queryForAhead()) queryFor(n);
      else numericFor(n);
    } else if (lexed.dialect == Dialect::Oracle && is("FORALL") && !is(":=", 1) && !is("=", 1)) {
      n.origin.end = take().range.end;
      oracleForall(n);
    } else if (lexed.dialect == Dialect::PostgreSQL && eat("FOREACH")) {
      postgresArrayFor(n);
    } else if (lexed.dialect == Dialect::PostgreSQL && is("GET") &&
               (is("DIAGNOSTICS", 1) || is("CURRENT", 1) || is("STACKED", 1))) {
      getDiagnostics(n);
    } else if (postgresDiagnosticWord("ASSERT")) {
      take();
      postgresAssert(n);
    } else if (mariaPl && eat("RAISE")) {
      if (is(";")) {
        n.kind = ProceduralKind::Rethrow;
      } else {
        n.kind = ProceduralKind::MySqlSignal;
        n.conditions.push_back(mariaPlCondition(false));
      }
      need(";");
    } else if (postgresDiagnosticWord("RAISE") || (lexed.dialect == Dialect::Oracle && is("RAISE"))) {
      take();
      if (lexed.dialect == Dialect::PostgreSQL && !is(";")) {
        postgresRaise(n);
      } else {
        if (!handlerDepth) fail("bare RAISE requires an active exception handler", DiagnosticCode::InvalidQueryShape);
        n.kind = ProceduralKind::Rethrow;
        need(";");
      }
    } else if (lexed.dialect == Dialect::SQLServer && is("THROW")) {
      tsqlThrow(n);
    } else if (eat("REPEAT")) {
      n.kind = ProceduralKind::Repeat;
      beginLoop(n);
      n.children = list({"UNTIL", "END"});
      if (n.children.empty()) fail("REPEAT requires at least one body statement");
      need("UNTIL");
      n.expression = expressionUntil({"END"});
      endLoop(n, "REPEAT");
    } else if (eat("LOOP")) {
      n.kind = ProceduralKind::Loop;
      beginLoop(n);
      n.children = list({"END"}, RoutineEnd::Loop);
      if (my && n.children.empty()) fail("MySQL LOOP requires a body statement");
      endLoop(n, "LOOP");
    } else if (is("EXIT") || is("CONTINUE") || is("LEAVE") || is("ITERATE") ||
               (lexed.dialect == Dialect::SQLServer && is("BREAK"))) {
      loopJump(n, mysqlPsm);
    } else if (eat("WHILE")) {
      n.kind = ProceduralKind::While;
      beginLoop(n);
      const bool tsql = lexed.dialect == Dialect::SQLServer;
      n.expression = tsql ? sqlServerControlPredicate() :
          expressionUntil({mysqlPsm ? "DO" : "LOOP"});
      if (tsql) {
        n.children.push_back(statement());
        eat(";");
        jumpTargets.pop_back();
      } else {
        need(mysqlPsm ? "DO" : "LOOP");
        const auto closingKeyword = mysqlPsm ? RoutineEnd::While : RoutineEnd::Loop;
        n.children = list({"END"}, closingKeyword);
        endLoop(n, std::string(routineEndKeyword(closingKeyword)));
      }
    } else if (oracleExecute) {
      take();
      completionKeywords({"IMMEDIATE"});
      need("IMMEDIATE");
      n.kind = ProceduralKind::ExecuteDynamic;
      oracleDynamicCommand(n, false, bulkIndex != 0);
      statementEnd();
    } else if (pgExecute) {
      need("EXECUTE");
      n.kind = ProceduralKind::ExecuteDynamic;
      postgresDynamicCommand(n, true);
      need(";");
    } else if (eat("RETURN")) {
      if (out.ast.mySqlTrigger)
        failAt(tokens[at - 1].range, "RETURN is unavailable in MySQL triggers; use LEAVE for a labeled block",
               DiagnosticCode::InvalidQueryShape);
      const bool pg = lexed.dialect == Dialect::PostgreSQL;
      n.kind = ProceduralKind::Return;
      if (pg && completionSite && completionSite->offset == token().range.begin && out.ast.postgresSetReturning)
        completionSite->keywords = {"NEXT", "QUERY"};
      if (pg && (is("NEXT") || is("QUERY"))) {
        if (!out.ast.postgresSetReturning)
          fail("RETURN NEXT and RETURN QUERY require a set-returning function", DiagnosticCode::InvalidQueryShape);
        n.kind = eat("NEXT") ? ProceduralKind::ReturnNext : ProceduralKind::ReturnQuery;
        if (n.kind == ProceduralKind::ReturnQuery) {
          need("QUERY");
          if (completionSite && completionSite->offset == token().range.begin)
            completionSite->returnQueryStart = true;
        }
      }
      if (my && out.ast.function && (is("SELECT") || is("WITH")))
        fail("a query in RETURN must be parenthesized as a scalar subquery");
      if (n.kind == ProceduralKind::ReturnQuery && eat("EXECUTE"))
        postgresDynamicCommand(n, false);
      else if (!is(";") && !(lexed.dialect == Dialect::SQLServer &&
               (sqlServerScalarStops().count(structuralSpelling(token())) ||
                (out.ast.anonymousBlock && token().kind == TokenKind::End))))
        n.expression = statementExpression(true);
      statementEnd(true);
      const bool value = n.expression.begin != n.expression.end;
      if (pg && n.kind == ProceduralKind::ReturnQuery && !value)
        fail("RETURN QUERY requires a row-producing SQL statement");
      if (pg && n.kind == ProceduralKind::ReturnNext &&
          value == postgresRoutineHasOutputParameters(out.ast))
        fail(value ? "RETURN NEXT with output parameters takes no expression"
                   : "RETURN NEXT requires a value without output parameters",
             DiagnosticCode::InvalidQueryShape);
      if (n.kind == ProceduralKind::Return && functionContext()) {
        const bool bare = pg && postgresFunctionAllowsBareReturn(out.ast);
        if (bare == value)
          fail(bare ? "this PostgreSQL function requires RETURN without an expression"
                    : "scalar function RETURN requires a value",
               bare ? DiagnosticCode::InvalidQueryShape : DiagnosticCode::ExpectedToken);
      }
      if (!functionContext() && value && !(lexed.dialect == Dialect::SQLServer && out.ast.anonymousBlock))
        fail("procedure RETURN values are dialect-specific", DiagnosticCode::UnsupportedSyntax);
    } else if (my && is("DO") && is("0", 1) && (is(";", 2) || (eventBody && token(2).kind == TokenKind::End))) {
      n.kind = ProceduralKind::Null;
      need("DO");
      need("0");
      if (!eventBody || token().kind != TokenKind::End) need(";");
    } else if (eat("NULL")) {
      n.kind = ProceduralKind::Null;
      need(";");
    } else if (lexed.dialect == Dialect::PostgreSQL && eat("PERFORM")) {
      n.kind = ProceduralKind::Sql;
      n.discardRows = true;
      n.expression = statementExpression();
      if (n.expression.begin == n.expression.end) fail("PERFORM requires a query expression");
      statementEnd();
    } else if (is("SELECT") || is("INSERT") || is("UPDATE") || is("DELETE") ||
               (mysql(lexed.dialect) && is("REPLACE")) ||
               ((out.ast.mysqlEvent || nativeMySql) && is("TRUNCATE")) || mysqlDo || mysqlInspection ||
               mysqlStandaloneQuery ||
               is("WITH") || is("CALL") || is("MERGE") || firebirdExecuteProcedure || firebirdSession ||
               (lexed.dialect == Dialect::PostgreSQL &&
                ((is("WAIT") && is("FOR", 1)) ||
                 (is("ALTER") && is("SYSTEM", 1) && usesCoreSqlGrammar(lexed.options.extension)) ||
                 ((is("REPACK") || is("REINDEX")) && !is(":=", 1) && !is("=", 1) && !is(".", 1)))) ||
               ((lexed.dialect == Dialect::Oracle || lexed.dialect == Dialect::PostgreSQL) &&
                is("LOCK") && (is("TABLE", 1) || (lexed.dialect == Dialect::PostgreSQL &&
                     !is(":=", 1) && !is("=", 1) && !is(".", 1)))) ||
               transaction || prepared || tsqlExec || tsqlCursor || pgNotification || tsqlXmlWrite || tsqlSet) {
      n.kind = ProceduralKind::Sql;
      if (tsqlXmlWrite) n.sqlServerOperation = SqlServerScalarOperator::XmlModify;
      const auto first = at;
      n.expression = statementExpression();
      const auto end = at;
      if (prepared) preparedCompletion(first,end);
      at = first;
      if (firebirdExecuteProcedure) {
        n.firebirdProcedureCall = true;
        firebirdProcedureTargets(n, end);
      } else if (firebird() && (is("INSERT") || is("UPDATE") || is("DELETE") || is("MERGE")))
        firebirdReturningTargets(n, end);
      else
        selectTargets(n, first, end);
      at = end;
      if (!eventBody || token().kind != TokenKind::End) statementEnd();
    } else if (oracleIndexedFieldWrite(n) || oracleCollectionWrite(n) || oracleProcedureInvocation(n)) {
      // Its arguments are bound with the enclosing procedural scope.
    } else if (my && eat("SET")) {
      return mysqlSetAssignments(std::move(n), eventBody);
    } else {
      const bool set = eat("SET");
      const bool tsql = lexed.dialect == Dialect::SQLServer;
      if (!set && (mysqlPsm || tsql))
        fail("use SET for a variable assignment");
      if (tsql && token().kind != TokenKind::Parameter)
        fail("expected a local SQL Server variable beginning with @");
      n.target = scalarTarget("assignment", &n);
      if (tsql) {
        const auto operation = token().kind == TokenKind::Symbol ? sqlServerScalarOperator(token().value) : std::nullopt;
        if (!operation) fail("expected a SQL Server assignment operator");
        n.sqlServerOperation = *operation;
        take();
      } else if (mariaPl && !set) {
        need(":=");
      } else if (!eat("=") && (firebird() || !eat(":="))) {
        fail("expected assignment operator");
      }
      n.kind = ProceduralKind::Assign;
      n.expression = statementExpression(true);
      statementEnd(true);
    }
    n.origin.end = tokens[at - 1].range.end;
    return node(std::move(n));
  }
  bool oracleIndexedFieldWrite(ProceduralAstNode &n) {
    if (lexed.dialect != Dialect::Oracle || lexed.options.extension != SqlExtension::None) return false;
    const auto isName = [&](std::size_t i) {
      return token(i).kind == TokenKind::Word || token(i).kind == TokenKind::Identifier;
    };
    if (!isName(0)) return false;
    std::size_t next = 1;
    while (is(".", next) && isName(next + 1)) {
      if ((next & 255u) == 1) checkStop(lexed);
      next += 2;
    }
    if (!is("(", next)) return false;
    bool complex = next > 3;
    std::size_t depth = 0;
    for (; token(next).kind != TokenKind::End; ++next) {
      if ((next & 255u) == 0) checkStop(lexed);
      if (is(";", next)) return false;
      if (!depth && is(":=", next)) break;
      if (is("(", next)) {
        ++depth;
      } else if (is(")", next)) {
        if (!depth) return false;
        if (--depth == 0 && (is(".", next + 1) || is("(", next + 1))) complex = true;
      }
    }
    if (!complex && is(".", 1)) {
      const auto &name = token();
      const auto local = find(canonicalIdentifier(lexed.dialect, name.value, name.kind == TokenKind::Identifier));
      complex = local && out.ast.symbols.at(local).record;
    }
    if (!complex || !is(":=", next)) return false;
    ProceduralAstNode destination;
    destination.kind = ProceduralKind::OracleAssignmentTarget;
    destination.scope = scope;
    destination.origin = destination.expression = expressionUntil({":=", ";"});
    need(":=");
    n.kind = ProceduralKind::Assign;
    n.oracleAssignmentTarget = node(std::move(destination));
    n.expression = statementExpression(true);
    statementEnd(true);
    return true;
  }
  bool oracleCollectionWrite(ProceduralAstNode &n) {
    if (lexed.dialect != Dialect::Oracle || lexed.options.extension != SqlExtension::None) return false;
    const auto isName = [&](std::size_t index) {
      return token(index).kind == TokenKind::Word || token(index).kind == TokenKind::Identifier;
    };
    const bool qualified = is(".", 1) && isName(2);
    if (!isName(0) || !is("(", qualified ? 3 : 1)) return false;
    const auto spelling = [&](std::size_t index) {
      const auto &part = token(index);
      return canonicalIdentifier(lexed.dialect, part.value, part.kind == TokenKind::Identifier);
    };
    const auto id = qualified ? qualifiedLocal(spelling(0), spelling(2)) : find(spelling(0));
    if (!id) return false;
    const auto &target = out.ast.symbols.at(id);
    const auto *declared = &target;
    while (!declared->oracleCollectionType && declared->typeSource && declared->typeSourceFields.empty())
      declared = &out.ast.symbols.at(declared->typeSource);
    if (!declared->oracleCollectionType && !oracleSystemCollection(declared->type.name)) return false;
    const auto destination = token().range;
    take();
    if (qualified) {
      need(".");
      take();
    }
    need("(");
    ProceduralAstNode index;
    index.kind = ProceduralKind::OracleCollectionIndex;
    index.scope = scope;
    index.target = id;
    index.origin = index.expression = expressionUntil({",", ")"});
    if (is(",")) fail("a collection subscript requires one index", DiagnosticCode::InvalidQueryShape);
    need(")");
    need(":=");
    if (!routineSymbolWritable({lexed.dialect, lexed.options.extension}, target))
      failAt(destination, "assignment cannot write to a read-only collection", DiagnosticCode::InvalidQueryShape);
    n.kind = ProceduralKind::Assign;
    n.target = id;
    n.oracleCollectionIndex = node(std::move(index));
    n.expression = statementExpression(true);
    statementEnd(true);
    return true;
  }
  bool postgresArgumentMode(ProceduralSymbol &parameter) {
    if (eat("VARIADIC")) parameter.postgresVariadic = true;
    else if (eat("INOUT")) parameter.mode = ParameterMode::InOut;
    else if (eat("OUT")) parameter.mode = ParameterMode::Out;
    else if (eat("IN")) parameter.mode = eat("OUT") ? ParameterMode::InOut : ParameterMode::In;
    else return false;
    return true;
  }
  void postgresParameter(ProceduralSymbol &parameter) {
    const bool explicitMode = postgresArgumentMode(parameter);
    const auto start = at;
    parameter.type = type(parameter.typeSource, TypeUse::Signature);
    if (is(",") || is(")") || is("DEFAULT") || is("=") ||
        token().kind == TokenKind::End)
      return;
    // A type parser consumes native multiword or qualified types before
    // deciding whether the first token was a parameter name.
    at = start;
    parameter.name = name();
    if (!explicitMode) postgresArgumentMode(parameter);
    parameter.type = type(parameter.typeSource, TypeUse::Signature);
  }
  void postgresResult() {
    if (eat("SETOF")) {
      out.ast.postgresSetReturning = true;
    } else if (eat("TABLE")) {
      out.ast.postgresSetReturning = true;
      for (const auto id : out.ast.parameters)
        if (out.ast.symbols[id].mode != ParameterMode::In)
          fail("RETURNS TABLE cannot be combined with OUT or INOUT arguments",
               DiagnosticCode::InvalidQueryShape);
      const auto start = tokens[at - 1].range.begin;
      need("(");
      std::set<std::string> columns;
      do {
        if (columns.size() >= lexed.options.limits.columnsPerQuery)
          fail("RETURNS TABLE column budget exceeded", DiagnosticCode::ResourceLimit);
        RoutineOutputColumn column;
        column.origin.begin = token().range.begin;
        column.name = name(false);
        if (!columns.insert(column.name).second || find(column.name))
          failAt({column.origin.begin, tokens[at - 1].range.end},
                 "duplicate result column: " + column.name, DiagnosticCode::DuplicateAlias);
        ProceduralSymbolId localType = 0;
        column.type = type(localType, TypeUse::Signature);
        column.origin.end = column.type.origin.end;
        out.ast.postgresOutputColumns.push_back(std::move(column));
      } while (eat(","));
      need(")");
      out.ast.result.name = {"record"};
      out.ast.result.origin = {start, tokens[at - 1].range.end};
      return;
    }
    out.ast.result = type(out.ast.resultTypeSource, TypeUse::Signature);
  }
  void parameters(std::vector<ProceduralSymbolId> &parameters, bool oracleLocal = false) {
    bool parens = eat("(");
    if (!parens && (lexed.dialect != Dialect::SQLServer || is("AS")))
      return;
    if (parens && eat(")")) {
      if (lexed.dialect == Dialect::Oracle)
        failAt(tokens[at - 1].range, "omit the parameter list for an Oracle routine without parameters",
               DiagnosticCode::ExpectedToken);
      return;
    }
    bool variadicInputSeen = false;
    while (token().kind != TokenKind::End) {
      ProceduralSymbol p;
      p.kind = SymbolKind::Parameter;
      p.origin.begin = token().range.begin;
      if (lexed.dialect == Dialect::PostgreSQL) {
        postgresParameter(p);
        if (variadicInputSeen && p.mode != ParameterMode::Out)
          failAt({p.origin.begin, p.type.origin.end}, "VARIADIC must be the last input parameter",
                 DiagnosticCode::InvalidQueryShape);
        if (p.postgresVariadic) {
          variadicInputSeen = true;
          const auto &parts = p.type.name;
          const auto name = parts.empty() ? std::string_view{} : std::string_view(parts.back());
          const bool polymorphic = (parts.size() == 1 || (parts.size() == 2 && parts.front() == "pg_catalog")) &&
              (name == "any" || name == "anyarray" || name == "anycompatiblearray");
          const auto type = resolveDeclaredType(p.type, lexed.dialect, TypeUse::Signature).type;
          if (!p.type.arrayDimensions && !polymorphic && type.family != TypeFamily::Unknown)
            failAt(p.type.origin, "VARIADIC requires an array type", DiagnosticCode::InvalidQueryShape);
        }
      } else {
        if (lexed.dialect != Dialect::Oracle && !mariaOracle()) {
          if (eat("INOUT"))
            p.mode = ParameterMode::InOut;
          else if (eat("OUT"))
            p.mode = ParameterMode::Out;
          else
            eat("IN");
        }
        if (lexed.dialect == Dialect::SQLServer && token().kind != TokenKind::Parameter)
          fail("expected a Transact-SQL parameter beginning with @");
        p.name = name();
        if (lexed.dialect == Dialect::Oracle || mariaOracle()) {
          if (eat("IN")) {
            if (eat("OUT")) p.mode = ParameterMode::InOut;
          } else if (eat("OUT"))
            p.mode = dameng() && eat("IN") ? ParameterMode::InOut : ParameterMode::Out;
        }
        if ((out.ast.oraclePackageBody || oracleLocal) && p.mode != ParameterMode::In) p.nocopy = eat("NOCOPY");
        p.type = type(p.typeSource, TypeUse::Signature, nullptr, &p.typeSourceFields, false, &p.mariaDbRowType);
        if (lexed.dialect == Dialect::SQLServer) {
          const auto declared = resolveDeclaredType(p.type, Dialect::SQLServer, TypeUse::Signature);
          const bool tableTypeCandidate = declared.type.family == TypeFamily::Unknown &&
              p.type.name.size() <= 2 && p.type.arguments.empty() && p.type.modifiers.empty();
          if (tableTypeCandidate && atCompletionSite()) completionKeywords({"READONLY", "OUTPUT"});
          if (eat("READONLY")) {
            if (!lexed.options.sqlServerAtLeast(10))
              failAt(tokens[at - 1].range, "table-valued parameters require SQL Server 2008 or later",
                     DiagnosticCode::UnsupportedVersion);
            if (!tableTypeCandidate || p.mode != ParameterMode::In)
              failAt(tokens[at - 1].range, "READONLY requires a named table type and an input parameter",
                     DiagnosticCode::InvalidQueryShape);
            p.sqlServerReadOnly = p.sqlServerTableVariable = true;
            if (is("OUTPUT") || is("OUT"))
              fail("a table-valued parameter cannot be declared OUTPUT", DiagnosticCode::InvalidQueryShape);
          }
        }
        if (eat("OUTPUT") || eat("OUT")) {
          p.mode = ParameterMode::InOut;
          if (lexed.dialect == Dialect::SQLServer && is("READONLY"))
            fail("a table-valued parameter cannot be declared OUTPUT", DiagnosticCode::InvalidQueryShape);
        }
      }
      p.record = p.mariaDbRowType || (p.typeSourceFields.empty() && recordType(p.type, p.typeSource));
      resolveOracleVariableType(p);
      if (eat("DEFAULT") || eat(":=") || (!mariaOracle() && eat("="))) {
        if (mariaOracle() && !lexed.options.mariaDbAtLeast(11, 8))
          failAt(tokens[at - 1].range, "MariaDB routine parameter defaults require 11.8", DiagnosticCode::UnsupportedVersion);
        if (p.sqlServerReadOnly)
          fail("a table-valued parameter cannot have a scalar default", DiagnosticCode::InvalidQueryShape);
        p.initializer = expressionUntil(lexed.dialect == Dialect::SQLServer ?
            std::set<std::string>{",", ")", "AS", "READONLY"} : std::set<std::string>{",", ")"});
        if (lexed.dialect == Dialect::SQLServer && is("READONLY"))
          fail("a table-valued parameter cannot have a scalar default", DiagnosticCode::InvalidQueryShape);
      }
      p.origin.end = token().range.begin;
      parameters.push_back(declare(p));
      if (!eat(","))
        break;
    }
    if (parens)
      need(")");
  }
  bool atCompletionSite() const {
    return completionSite && token().range.begin == completionSite->offset;
  }
  void completionKeywords(std::initializer_list<const char *> words) {
    if (atCompletionSite()) completionSite->keywords.assign(words.begin(), words.end());
  }
  bool sqlRoutineLanguage() {
    if (edbProfile()) completionKeywords({"SQL", "plpgsql", "edbspl"});
    if (edbProfile() && (is("EDBSPL") ||
        ((token().kind == TokenKind::Identifier || token().kind == TokenKind::String) &&
         asciiUpper(token().value) == "EDBSPL"))) {
      take();
      out.ast.edbSpl = true;
      return false;
    }
    if (eat("SQL")) return true;
    if (eat("PLPGSQL")) return false;
    if (token().kind == TokenKind::String || token().kind == TokenKind::Identifier) {
      const auto language = asciiUpper(token().value);
      if (language == "SQL" || language == "PLPGSQL") {
        take();
        return language == "SQL";
      }
    }
    fail("this routine compiler supports LANGUAGE SQL and LANGUAGE plpgsql",
         DiagnosticCode::UnsupportedSyntax);
  }
  ProceduralWriteTarget dynamicDestination(std::string_view action) {
    const auto begin = token().range.begin;
    ProceduralAstNode target;
    const auto symbol = scalarTarget(action, &target);
    const SourceRange origin{begin, tokens[at - 1].range.end};
    if (completionSite && completionSite->offset >= origin.begin && completionSite->offset < origin.end)
      completionSite->variableTarget = true;
    return {symbol, std::move(target.targetField), origin, target.targetFieldOrigin,
            std::move(target.targetFieldPath)};
  }
  void dynamicDestinationList(std::vector<ProceduralWriteTarget> &targets, std::string_view action,
                              bool oracleBulk = false) {
    do {
      if (targets.size() >= lexed.options.limits.columnsPerQuery)
        fail("dynamic SQL target count exceeds the column limit", DiagnosticCode::ResourceLimit);
      targets.push_back(dynamicDestination(action));
      const auto range = targets.back().origin;
      if (oracleBulk && completionSite && range.begin <= completionSite->offset && completionSite->offset < range.end)
        completionSite->oracleBulkDestination = true;
    } while (eat(","));
    if (targets.size() > 1)
      for (const auto &target : targets)
        if (target.symbol && out.ast.symbols[target.symbol].record && !target.field)
          failAt(target.origin, "a record must be the sole " + std::string(action) + " target",
                 DiagnosticCode::InvalidQueryShape);
  }
  SourceRange dynamicCommandExpression(const std::set<std::string> &ends,
                                       std::initializer_list<const char *> tailKeywords = {}) {
    const auto first = at;
    const auto expression = expressionUntil(ends, false, tailKeywords);
    if (first == at) fail("EXECUTE requires a command expression");
    if (completionSite && at == first + 1 && tokens[first].kind == TokenKind::String &&
        completionSite->offset == tokens[first].range.begin)
      completionSite->dynamicSqlLiteral = true;
    return expression;
  }
  void firebirdDynamicCommand(ProceduralAstNode &n, bool loop) {
    completionKeywords({"STATEMENT"});
    need("STATEMENT");
    auto &command = n.firebirdDynamicSql.emplace();
    static const std::set<std::string> clauses{"WITH", "AS", "PASSWORD", "ROLE", "ON", "INTO", "DO", ";"};
    bool parameterized = false;
    if (is("(")) {
      if (completionSite && token(1).range.begin == completionSite->offset &&
          token(1).kind == TokenKind::String && (is(")", 2) || token(2).kind == TokenKind::End))
        completionSite->dynamicSqlLiteral = true;
      std::size_t parens = 1;
      for (std::size_t ahead = 1; token(ahead).kind != TokenKind::End && !is(";", ahead); ++ahead) {
        if ((ahead & 255u) == 0) checkStop(lexed);
        if (is("(", ahead)) ++parens;
        else if (is(")", ahead) && --parens == 0) {
          parameterized = is("(", ahead + 1);
          break;
        }
      }
    }
    const auto argument = [&](const std::set<std::string> &stops) {
      ProceduralAstNode value;
      value.kind = ProceduralKind::DynamicSqlArgument;
      value.scope = scope;
      value.origin = value.expression = expressionUntil(stops);
      return node(std::move(value));
    };
    if (parameterized) {
      need("(");
      n.expression = dynamicCommandExpression({")"});
      need(")");
      need("(");
      std::set<std::string> names;
      do {
        if (command.bindings.size() >= lexed.options.limits.columnsPerQuery)
          fail("Firebird EXECUTE STATEMENT argument count exceeds the limit", DiagnosticCode::ResourceLimit);
        FirebirdDynamicBinding binding;
        binding.excess = is("EXCESS") && !is(":=", 1) && eat("EXCESS");
        const bool named = binding.excess || is(":=", 1);
        if (!command.bindings.empty() && named != command.bindings.front().name.has_value())
          fail("Firebird EXECUTE STATEMENT cannot mix positional and named arguments", DiagnosticCode::InvalidQueryShape);
        if (named) {
          const auto origin = token().range;
          if (token().kind != TokenKind::Word)
            fail("Firebird dynamic parameter names must be unquoted identifiers");
          binding.name = name(false);
          if (!names.insert(*binding.name).second)
            failAt(origin, "Firebird dynamic parameter is assigned more than once", DiagnosticCode::InvalidQueryShape);
          need(":=");
        }
        binding.value = argument({",", ")"});
        command.bindings.push_back(std::move(binding));
      } while (eat(","));
      need(")");
    } else {
      n.expression = dynamicCommandExpression(clauses);
    }
    for (;;) {
      if (atCompletionSite()) {
        completionSite->keywords = {"WITH COMMON TRANSACTION", "WITH AUTONOMOUS TRANSACTION",
            "WITH CALLER PRIVILEGES", "AS USER", "PASSWORD", "ROLE", "ON EXTERNAL", "INTO"};
      }
      if (eat("WITH")) {
        if (eat("CALLER")) {
          need("PRIVILEGES");
          if (command.callerPrivileges) fail("duplicate WITH CALLER PRIVILEGES");
          command.callerPrivileges = true;
        } else {
          if (command.transaction != FirebirdDynamicTransaction::Default)
            fail("duplicate Firebird EXECUTE STATEMENT transaction option");
          command.transaction = eat("AUTONOMOUS") ? FirebirdDynamicTransaction::Autonomous
                                                  : FirebirdDynamicTransaction::Common;
          if (command.transaction == FirebirdDynamicTransaction::Common) need("COMMON");
          need("TRANSACTION");
        }
      } else if (eat("ON")) {
        need("EXTERNAL");
        if (eat("DATA")) need("SOURCE");
        if (command.dataSource) fail("duplicate ON EXTERNAL DATA SOURCE");
        command.dataSource = argument(clauses);
      } else if (eat("AS")) {
        need("USER");
        if (command.user) fail("duplicate AS USER");
        command.user = argument(clauses);
      } else if (eat("PASSWORD")) {
        if (command.password) fail("duplicate PASSWORD");
        command.password = argument(clauses);
      } else if (eat("ROLE")) {
        if (command.role) fail("duplicate ROLE");
        command.role = argument(clauses);
      } else {
        break;
      }
    }
    if (eat("INTO")) dynamicDestinationList(command.targets, "EXECUTE STATEMENT INTO");
    if (loop && command.targets.empty()) fail("FOR EXECUTE STATEMENT requires INTO targets");
  }
  void oracleDynamicCommand(ProceduralAstNode &n, bool openCursor = false, bool bulk = false) {
    using Destination = OracleDynamicDestination;
    using Words = std::initializer_list<const char *>;
    n.expression = dynamicCommandExpression({"INTO", "BULK", "USING", "RETURN", "RETURNING", ";"},
        openCursor ? Words{"USING"} : Words{"INTO", "BULK COLLECT INTO", "USING", "RETURNING"});
    auto &command = n.oracleDynamicSql.emplace();
    const auto directSubscript = [&](std::size_t begin) {
      // Parentheses around the array input or around its index stop Oracle
      // from treating it as a native bulk bind.
      const auto qualifiedNameAt = [&](std::size_t &i) {
        while (i < at && (tokens[i].kind == TokenKind::Word || tokens[i].kind == TokenKind::Identifier)) {
          ++i;
          if (i == at || structuralSpelling(tokens[i]) != ".") return true;
          ++i;
        }
        return false;
      };
      if (!qualifiedNameAt(begin)) return false;
      bool direct = false;
      while (begin < at && structuralSpelling(tokens[begin]) == "(") {
        const auto first = ++begin;
        std::size_t depth = 1;
        for (; begin < at; ++begin) {
          if ((begin & 255u) == 0) checkStop(lexed);
          const auto word = structuralSpelling(tokens[begin]);
          if (word == "(") ++depth;
          if (word == ")" && !--depth) break;
        }
        if (begin == at) return false;
        auto index = first;
        direct = qualifiedNameAt(index) && index == begin;
        ++begin;
        if (begin < at && structuralSpelling(tokens[begin]) == ".") {
          ++begin;
          if (!qualifiedNameAt(begin)) return false;
        }
      }
      return direct && begin == at;
    };
    const auto into = [&](bool returning) {
      const bool collect = eat("BULK");
      if (collect) {
        completionKeywords({"COLLECT"});
        need("COLLECT");
      }
      completionKeywords({"INTO"});
      need("INTO");
      command.destination = returning ? (collect ? Destination::ReturningBulk : Destination::Returning)
                                      : (collect ? Destination::SelectBulk : Destination::Select);
      dynamicDestinationList(command.targets, returning ? "RETURNING INTO" : "EXECUTE IMMEDIATE INTO", collect);
    };
    if (!openCursor && (is("INTO") || is("BULK"))) into(false);
    if (eat("USING")) {
      do {
        if (command.binds.size() >= lexed.options.limits.columnsPerQuery)
          fail("EXECUTE IMMEDIATE USING argument budget exceeded", DiagnosticCode::ResourceLimit);
        OracleDynamicBind bind;
        bind.origin.begin = token().range.begin;
        if (eat("IN")) {
          if (eat("OUT")) bind.mode = ParameterMode::InOut;
        } else if (eat("OUT")) {
          bind.mode = ParameterMode::Out;
        }
        if (openCursor && bind.mode != ParameterMode::In)
          failAt({bind.origin.begin, tokens[at - 1].range.end},
                 n.oracleCursorIteration ? "a dynamic Oracle iterator requires input-only bind variables" :
                                           "OPEN FOR SELECT requires input-only bind variables",
                 DiagnosticCode::InvalidQueryShape);
        if (bind.mode == ParameterMode::In || out.ast.edbSpl) {
          const auto argument = at;
          ProceduralAstNode value;
          value.kind = ProceduralKind::DynamicSqlArgument;
          value.scope = scope;
          value.origin = value.expression = expressionUntil({",", "RETURN", "RETURNING", ";"}, false,
              openCursor ? Words{} : bulk ? Words{"RETURNING BULK COLLECT INTO", "RETURNING INTO"}
                                          : Words{"RETURNING", "RETURNING BULK COLLECT INTO"});
          if (argument == at) fail("USING requires a bind argument");
          if (!out.ast.edbSpl && at == argument + 1 && structuralSpelling(tokens[argument]) == "NULL")
            failAt(value.origin, "USING NULL requires a typed variable or expression", DiagnosticCode::InvalidQueryShape);
          if (bulk) bind.directSubscriptSyntax = directSubscript(argument);
          bind.value = node(std::move(value));
        } else {
          bind.value = dynamicDestination("EXECUTE IMMEDIATE USING");
        }
        bind.origin.end = tokens[at - 1].range.end;
        command.binds.push_back(std::move(bind));
      } while (eat(","));
    }
    if (!openCursor && !out.ast.edbSpl && (eat("RETURN") || eat("RETURNING"))) {
      completionKeywords({"INTO", "BULK COLLECT INTO"});
      if (command.destination != Destination::None)
        fail("EXECUTE IMMEDIATE cannot combine SELECT INTO and RETURNING INTO", DiagnosticCode::InvalidQueryShape);
      const auto outputBind = std::find_if(command.binds.begin(), command.binds.end(),
          [](const auto &bind) { return bind.mode != ParameterMode::In; });
      if (outputBind != command.binds.end())
        failAt(outputBind->origin, "RETURNING INTO requires input-only USING arguments", DiagnosticCode::InvalidQueryShape);
      into(true);
    }
  }
  void postgresDynamicCommand(ProceduralAstNode &n, bool intoAllowed, const char *terminator = ";") {
    n.expression = dynamicCommandExpression({"INTO", "USING", terminator});
    auto &arguments = n.dynamicSqlArguments.emplace();
    bool hasUsing = false;
    while (is("INTO") || is("USING")) {
      if (eat("INTO")) {
        if (!intoAllowed)
          fail(n.kind == ProceduralKind::QueryForSource ? "FOR IN EXECUTE cannot include INTO"
                                                       : "RETURN QUERY EXECUTE cannot have an INTO destination",
               DiagnosticCode::InvalidQueryShape);
        if (n.postgresDynamicInto)
          fail("EXECUTE can specify INTO only once", DiagnosticCode::InvalidQueryShape);
        auto &destination = n.postgresDynamicInto.emplace();
        destination.origin.begin = tokens[at - 1].range.begin;
        destination.strict = eat("STRICT");
        dynamicDestinationList(destination.targets, "EXECUTE INTO");
        destination.origin.end = tokens[at - 1].range.end;
        continue;
      }
      if (hasUsing)
        fail("EXECUTE can specify USING only once", DiagnosticCode::InvalidQueryShape);
      need("USING");
      hasUsing = true;
      do {
        if (arguments.size() >= lexed.options.limits.columnsPerQuery)
          fail("EXECUTE USING argument budget exceeded", DiagnosticCode::ResourceLimit);
        ProceduralAstNode value;
        value.kind = ProceduralKind::DynamicSqlArgument;
        value.scope = scope;
        value.origin = value.expression = expressionUntil({",", "INTO", "USING", terminator});
        if (value.expression.begin == value.expression.end)
          fail("EXECUTE USING requires an argument expression");
        arguments.push_back(node(std::move(value)));
      } while (eat(","));
    }
  }
  std::uint32_t sqlRoutineStatement(bool atomic) {
    ProceduralAstNode n;
    n.scope = scope;
    n.origin.begin = token().range.begin;
    if (atomic && eat("RETURN")) {
      if (!out.ast.function) fail("SQL procedure bodies cannot use a RETURN expression");
      n.kind = ProceduralKind::Return;
    } else {
      n.kind = ProceduralKind::Sql;
    }
    n.expression = expressionUntil(atomic ? std::set<std::string>{";", "END"}
                                          : std::set<std::string>{";"});
    n.origin.end = n.expression.end;
    if (atomic || token().kind != TokenKind::End) {
      need(";");
      n.origin.end = tokens[at - 1].range.end;
    }
    return node(std::move(n));
  }
  std::uint32_t sqlRoutineBlock(bool atomic) {
    ProceduralAstNode block;
    block.kind = ProceduralKind::Block;
    block.scope = scope;
    block.origin.begin = token().range.begin;
    while (token().kind != TokenKind::End && (!atomic || !is("END"))) {
      if (!atomic && eat(";")) continue;
      if (block.children.size() >= lexed.options.limits.statements)
        fail("SQL routine statement budget exceeded", DiagnosticCode::ResourceLimit);
      block.children.push_back(sqlRoutineStatement(atomic));
    }
    if (atomic) need("END");
    block.origin.end = at ? tokens[at - 1].range.end : block.origin.begin;
    return node(std::move(block));
  }
  void prepareEdbSplRoutine() {
    if (!out.ast.edbSpl) return;
    if (!securityModeWritten) out.ast.securityDefiner = true;
    for (const auto id : out.ast.parameters) {
      auto &parameter = out.ast.symbols.at(id);
      if (parameter.mode == ParameterMode::In) parameter.constant = true;
    }
  }
  void postgresRoutine() {
    if (edbProfile()) completionKeywords({"AS", "IS", "LANGUAGE"});
    std::optional<bool> sqlLanguage;
    if (eat("LANGUAGE")) {
      sqlLanguage = sqlRoutineLanguage();
      attributes();
    }
    if (edbProfile() && (is("IS") || (is("AS") && token(1).kind != TokenKind::String))) {
      if (sqlLanguage && !out.ast.edbSpl)
        fail("an unquoted EDB procedure body requires SPL", DiagnosticCode::InvalidQueryShape);
      take();
      out.ast.edbSpl = true;
      prepareEdbSplRoutine();
      completionKeywords({"BEGIN", "DECLARE", "CURSOR"});
      out.ast.body = block(!is("BEGIN") && !hasLabel(), out.ast.name.back());
      return;
    }
    if (!eat("AS")) {
      const auto start = token().range.begin;
      if (!is("RETURN") && !(is("BEGIN") && is("ATOMIC", 1)))
        fail("expected AS, RETURN, or BEGIN ATOMIC for the PostgreSQL routine body");
      if (!lexed.options.postgresAtLeast(14))
        fail("SQL standard routines require PostgreSQL 14 or later", DiagnosticCode::UnsupportedVersion);
      if (sqlLanguage == false)
        fail("a SQL standard routine body requires LANGUAGE SQL", DiagnosticCode::InvalidQueryShape);
      if (eat("RETURN")) {
        if (!out.ast.function) fail("SQL procedures require a BEGIN ATOMIC body");
        out.ast.postgresBody = PostgresRoutineBody::SqlReturn;
        ProceduralAstNode returned;
        returned.kind = ProceduralKind::Return;
        returned.scope = scope;
        returned.expression = statementExpression();
        returned.origin = {start, returned.expression.end};
        out.ast.body = node(std::move(returned));
      } else {
        need("BEGIN");
        need("ATOMIC");
        out.ast.postgresBody = PostgresRoutineBody::SqlAtomic;
        out.ast.body = sqlRoutineBlock(true);
        out.ast.nodes[out.ast.body].origin.begin = start;
      }
      if (out.ast.postgresTrigger || out.ast.postgresEventTrigger)
        fail("SQL-language functions cannot return trigger or event_trigger", DiagnosticCode::InvalidQueryShape);
      return;
    }
    auto body = take();
    if (body.kind != TokenKind::String || lexed.source.text()[body.range.begin] != '$')
      failAt(body.range, "quoted PostgreSQL routine bodies require a dollar delimiter",
             DiagnosticCode::UnsupportedSyntax);
    attributes();
    if (eat("LANGUAGE")) {
      if (sqlLanguage) fail("LANGUAGE was specified twice");
      sqlLanguage = sqlRoutineLanguage();
      attributes();
    }
    if (!sqlLanguage && !completionRecovery) fail("quoted routines require LANGUAGE");
    if (sqlLanguage.value_or(false)) {
      if (out.ast.postgresTrigger || out.ast.postgresEventTrigger)
        failAt(body.range, "SQL-language functions cannot return trigger or event_trigger", DiagnosticCode::InvalidQueryShape);
      out.ast.postgresBody = PostgresRoutineBody::SqlString;
    } else {
      for (auto &column : out.ast.postgresOutputColumns) {
        ProceduralSymbol symbol;
        symbol.kind = SymbolKind::OutputParameter;
        symbol.mode = ParameterMode::Out;
        symbol.name = column.name;
        symbol.type = column.type;
        symbol.origin = column.origin;
        symbol.record = recordType(symbol.type, 0);
        column.symbol = declare(std::move(symbol));
      }
      if (!out.ast.edbSpl) declareImplicit("found", "boolean");
      if (out.ast.postgresTrigger) declareTriggerVariables();
      if (out.ast.postgresEventTrigger) {
        declareImplicit("tg_event", "text");
        declareImplicit("tg_tag", "text");
      }
    }
    prepareEdbSplRoutine();
    postgresQuotedBody(body);
  }
  void postgresDirectives() {
    while (is("#")) {
      if (out.ast.postgresDirectives.size() >= lexed.options.limits.statements)
        fail("PL/pgSQL compilation directive limit exceeded", DiagnosticCode::ResourceLimit);
      const auto start = take().range.begin;
      PgRoutineDirective directive;
      completionKeywords({"VARIABLE_CONFLICT", "PRINT_STRICT_PARAMS", "OPTION"});
      if (eat("VARIABLE_CONFLICT")) {
        completionKeywords({"ERROR", "USE_VARIABLE", "USE_COLUMN"});
        if (eat("ERROR")) directive.option = LocalNamePolicy::ErrorOnConflict;
        else if (eat("USE_VARIABLE")) directive.option = LocalNamePolicy::PreferLocals;
        else if (eat("USE_COLUMN")) directive.option = LocalNamePolicy::PreferColumns;
        else fail("expected ERROR, USE_VARIABLE or USE_COLUMN after #variable_conflict");
      } else if (eat("PRINT_STRICT_PARAMS")) {
        completionKeywords({"ON", "OFF"});
        if (eat("ON")) directive.option = PgPrintStrictParams{true};
        else if (eat("OFF")) directive.option = PgPrintStrictParams{false};
        else fail("expected ON or OFF after #print_strict_params");
      } else if (eat("OPTION")) {
        completionKeywords({"DUMP"});
        need("DUMP");
        directive.option = PgRoutineDebugDump{};
      } else {
        fail("expected a PL/pgSQL compilation directive after '#'");
      }
      directive.origin = {start, tokens[at - 1].range.end};
      out.ast.postgresDirectives.push_back(std::move(directive));
    }
    completionKeywords({"#VARIABLE_CONFLICT", "#PRINT_STRICT_PARAMS", "#OPTION", "DECLARE", "BEGIN"});
  }
  void postgresQuotedBody(const Token &body) {
    const auto bodyBegin = lexed.source.text().find('$', body.range.begin + 1) + 1;
    Compilation inner(lexed.dialect, body.value, lexed.options, "<routine body>");
    lex(inner, true, true);
    if (!inner.diagnostics.empty()) {
      for (auto diagnostic : inner.diagnostics) {
        diagnostic.range.begin += bodyBegin;
        diagnostic.range.end += bodyBegin;
        recordDiagnostic(out, lexed.options.limits.diagnostics, std::move(diagnostic));
      }
      throw Failure{};
    }
    auto outerTokens = std::move(tokens);
    auto outerAt = at;
    tokens.clear();
    for (auto token : inner.tokens)
      if (token.kind != TokenKind::Comment) {
        token.range.begin += bodyBegin;
        token.range.end += bodyBegin;
        tokens.push_back(std::move(token));
      }
    at = 0;
    if (typeParser) typeParser->setTypeTokenStream(tokens);
    if (out.ast.postgresBody == PostgresRoutineBody::SqlString) {
      out.ast.body = sqlRoutineBlock(false);
    } else {
      if (!out.ast.edbSpl) postgresDirectives();
      const bool splDeclarations = out.ast.edbSpl && !is("BEGIN") && !hasLabel();
      const std::string_view endName = out.ast.edbSpl && !out.ast.name.empty() ? std::string_view(out.ast.name.back())
                                                                             : std::string_view{};
      out.ast.body = block(splDeclarations, endName);
      eat(";");
      if (token().kind != TokenKind::End) fail("trailing tokens in routine body");
    }
    tokens = std::move(outerTokens);
    at = outerAt;
    if (typeParser) typeParser->setTypeTokenStream(tokens);
  }
  void postgresDo() {
    const auto begin = take().range.begin;
    out.ast.anonymousBlock = true;
    const auto language = [&] {
      if (sqlRoutineLanguage())
        fail("LANGUAGE SQL does not support an anonymous DO block", DiagnosticCode::UnsupportedSyntax);
    };
    const bool leadingLanguage = eat("LANGUAGE");
    if (leadingLanguage) language();
    const auto body = take();
    if (body.kind != TokenKind::String || lexed.source.text()[body.range.begin] != '$')
      failAt(body.range, "PostgreSQL DO requires a dollar-quoted PL/pgSQL body in this parser",
             DiagnosticCode::UnsupportedSyntax);
    if (eat("LANGUAGE")) {
      if (leadingLanguage) fail("DO can specify LANGUAGE only once");
      language();
    }
    if (token().kind != TokenKind::End) need(";");
    out.ast.origin = {begin, tokens[at - 1].range.end};
    enter();
    if (!out.ast.edbSpl) declareImplicit("found", "boolean");
    postgresQuotedBody(body);
    leave();
    out.model.syntax = out.ast;
  }
  OracleSqlMacro oracleSqlMacro(const Token &attribute) {
    const auto checkVersion = [&](SqlFeature feature, SourceRange where,
                                  const char *requirement) {
      const auto status = featureStatus(lexed.dialect, lexed.options, feature);
      if (status == FeatureStatus::RequiresNewerVersion)
        failAt(where, requirement, DiagnosticCode::UnsupportedVersion);
      if (status == FeatureStatus::Unavailable)
        failAt(where, "SQL_MACRO is unavailable in this dialect profile", DiagnosticCode::UnsupportedSyntax);
    };
    checkVersion(SqlFeature::OracleTableMacro, attribute.range, "SQL_MACRO requires Oracle 19.7 or later");
    OracleSqlMacro macro;
    macro.origin = attribute.range;
    if (is("(")) {
      checkVersion(SqlFeature::OracleExplicitMacroKind, token().range,
                   "explicit SQL_MACRO kind requires Oracle 21c or later");
      take();
      completionKeywords({"TABLE", "SCALAR", "TYPE =>"});
      if (eat("TYPE")) {
        need("=>");
        completionKeywords({"TABLE", "SCALAR"});
      }
      if (eat("SCALAR"))
        macro.kind = OracleSqlMacroKind::Scalar;
      else
        need("TABLE");
      need(")");
      macro.explicitKind = true;
      macro.origin.end = tokens[at - 1].range.end;
    }
    return macro;
  }

  void attributes(bool offerDamengEncryption = false) {
    std::optional<SourceRange> incompatibleOracleAttribute;
    while (token().kind != TokenKind::End) {
      if (lexed.dialect == Dialect::Oracle && atCompletionSite()) {
        if (out.ast.oracleSqlMacro)
          completionKeywords({"AS", "IS"});
        else {
          completionKeywords({"AS", "IS", "AUTHID"});
          if (offerDamengEncryption) completionSite->keywords.emplace_back("WITH ENCRYPTION");
          if (out.ast.function && !incompatibleOracleAttribute &&
              featureStatus(lexed.dialect, lexed.options, SqlFeature::OracleTableMacro) == FeatureStatus::Available)
            completionSite->keywords.emplace_back("SQL_MACRO");
        }
      }
      if (mysql(lexed.dialect) && atCompletionSite()) {
        completionKeywords({"COMMENT", "LANGUAGE SQL", "DETERMINISTIC", "NOT DETERMINISTIC",
                        "SQL SECURITY", "CONTAINS SQL", "NO SQL", "READS SQL DATA",
                        "MODIFIES SQL DATA", "BEGIN"});
        auto &words = completionSite->keywords;
        if (out.ast.function) words.push_back("RETURN");
        else words.insert(words.end(), {"SELECT", "SET", "CALL", "INSERT", "UPDATE", "DELETE"});
      }
      if (lexed.dialect == Dialect::PostgreSQL && atCompletionSite()) {
        completionKeywords({"AS", "LANGUAGE", "IMMUTABLE", "STABLE", "VOLATILE", "SECURITY"});
        if (out.ast.function && !out.ast.postgresStrict) {
          auto &words = completionSite->keywords;
          words.insert(words.end(), {"STRICT", "CALLED ON NULL INPUT", "RETURNS NULL ON NULL INPUT"});
        }
      }
      const auto &attribute = token();
      if (lexed.dialect == Dialect::PostgreSQL &&
          (is("STRICT") || is("CALLED") || (is("RETURNS") && is("NULL", 1)))) {
        if (!out.ast.function)
          failAt(attribute.range, "null-input attributes apply to functions", DiagnosticCode::InvalidQueryShape);
        if (out.ast.postgresStrict)
          failAt(attribute.range, "duplicate or conflicting null-input attribute", DiagnosticCode::InvalidQueryShape);
        out.ast.postgresStrict = !is("CALLED");
        if (!eat("STRICT")) {
          if (eat("RETURNS")) need("NULL");
          else need("CALLED");
          need("ON");
          need("NULL");
          need("INPUT");
        }
        continue;
      }
      if (lexed.dialect == Dialect::Oracle && eat("SQL_MACRO")) {
        if (!out.ast.function)
          failAt(attribute.range, "SQL_MACRO applies to Oracle functions", DiagnosticCode::InvalidQueryShape);
        if (out.ast.oracleSqlMacro)
          failAt(attribute.range, "a function can specify SQL_MACRO only once", DiagnosticCode::InvalidQueryShape);
        out.ast.oracleSqlMacro = oracleSqlMacro(attribute);
        continue;
      }
      if (mysql(lexed.dialect) && eat("COMMENT")) {
        if (token().kind != TokenKind::String) fail("routine COMMENT requires a string literal");
        out.ast.comment = take().value;
      } else if (mysql(lexed.dialect) && eat("LANGUAGE")) {
        completionKeywords({"SQL"});
        need("SQL");
        out.ast.explicitLanguageSql = true;
      } else if (eat("DETERMINISTIC")) {
        out.ast.deterministic = true;
        out.ast.volatility = "IMMUTABLE";
      } else if (eat("NOT")) {
        completionKeywords({"DETERMINISTIC"});
        need("DETERMINISTIC");
      } else if (eat("SQL")) {
        completionKeywords({"SECURITY"});
        need("SECURITY");
        completionKeywords({"DEFINER", "INVOKER"});
        if (eat("DEFINER"))
          out.ast.securityDefiner = true;
        else {
          need("INVOKER");
          out.ast.securityDefiner = false;
        }
      } else if (eat("AUTHID")) {
        securityModeWritten = true;
        if (eat("CURRENT_USER")) {
          out.ast.securityDefiner = false;
        } else {
          need("DEFINER");
          out.ast.securityDefiner = true;
        }
      } else if (is("SECURITY") || (edbProfile() && is("EXTERNAL") && is("SECURITY", 1))) {
        eat("EXTERNAL");
        need("SECURITY");
        securityModeWritten = true;
        if (eat("DEFINER"))
          out.ast.securityDefiner = true;
        else {
          need("INVOKER");
          out.ast.securityDefiner = false;
        }
      } else if (eat("VOLATILE"))
        out.ast.volatility = "VOLATILE";
      else if (eat("IMMUTABLE")) {
        out.ast.volatility = "IMMUTABLE";
        out.ast.deterministic = true;
      } else if (eat("STABLE"))
        out.ast.volatility = "STABLE";
      else if (is("READS") || is("MODIFIES")) {
        out.ast.dataAccess = is("READS") ? RoutineDataAccess::ReadsSqlData
                                        : RoutineDataAccess::ModifiesSqlData;
        take();
        completionKeywords({"SQL DATA"});
        need("SQL");
        completionKeywords({"DATA"});
        need("DATA");
      } else if (eat("CONTAINS")) {
        completionKeywords({"SQL"});
        need("SQL");
        out.ast.dataAccess = RoutineDataAccess::ContainsSql;
      } else if (eat("NO")) {
        completionKeywords({"SQL"});
        need("SQL");
        out.ast.dataAccess = RoutineDataAccess::NoSql;
      } else
        break;
      if (lexed.dialect == Dialect::Oracle && !incompatibleOracleAttribute)
        incompatibleOracleAttribute = attribute.range;
    }
    if (!out.ast.oracleSqlMacro) return;
    if (incompatibleOracleAttribute)
      failAt(*incompatibleOracleAttribute, "SQL_MACRO cannot be combined with routine attributes such as AUTHID or DETERMINISTIC",
             DiagnosticCode::InvalidQueryShape);
    const auto &result = out.ast.result;
    const auto type = resolveDeclaredType(result, Dialect::Oracle, TypeUse::Signature).type;
    if (!oracleMacroResultTypeAllowed(result, type))
      failAt(result.origin, "SQL_MACRO must return a character type", DiagnosticCode::InvalidQueryShape);
    if (out.ast.oracleSqlMacro->kind == OracleSqlMacroKind::Scalar) {
      for (const auto id : out.ast.parameters) {
        const auto &param = out.ast.symbols.at(id);
        if (oracleMacroOperandKind(param.type.name) == OracleMacroOperandKind::Relation)
          failAt(param.type.origin, "a scalar SQL macro cannot take DBMS_TF.TABLE_T", DiagnosticCode::InvalidQueryShape);
      }
    }
  }

  void edbPackageOptions(EdbPackageOptions &options) {
    static const std::set<std::string> optionEnds{
        ";", "AS", "IS", "STRICT", "LEAKPROOF", "PARALLEL", "COST", "ROWS", "SET"};
    std::set<std::vector<std::string>> settingNames;
    const auto duplicate = [&](bool present, std::string_view option) {
      if (present) fail("duplicate EDB package member option: " + std::string(option));
    };
    while (token().kind != TokenKind::End) {
      completionKeywords({"STRICT", "LEAKPROOF", "PARALLEL", "COST", "ROWS", "SET", "AS", "IS"});
      if (is("STRICT") || is("LEAKPROOF")) {
        const auto name = structuralSpelling(take());
        auto &value = name == "STRICT" ? options.strict : options.leakproof;
        duplicate(value, name);
        value = true;
      } else if (eat("PARALLEL")) {
        duplicate(options.parallel.has_value(), "PARALLEL");
        completionKeywords({"UNSAFE", "RESTRICTED", "SAFE"});
        if (eat("UNSAFE")) options.parallel = EdbPackageParallelism::Unsafe;
        else if (eat("RESTRICTED")) options.parallel = EdbPackageParallelism::Restricted;
        else {
          need("SAFE");
          options.parallel = EdbPackageParallelism::Safe;
        }
      } else if (is("COST") || is("ROWS")) {
        const auto name = structuralSpelling(take());
        auto &bound = name == "COST" ? options.cost : options.rows;
        duplicate(bound.has_value(), name);
        if (token().kind != TokenKind::Number) fail("EDB package member " + name + " requires a positive number");
        const auto number = take();
        char *end = nullptr;
        const auto value = std::strtod(number.value.c_str(), &end);
        if (*end || !std::isfinite(value) || value <= 0)
          failAt(number.range, "EDB package member " + name + " requires a positive number",
                 DiagnosticCode::InvalidQueryShape);
        bound = number.range;
      } else if (eat("SET")) {
        EdbPackageSetting setting;
        setting.origin.begin = tokens[at - 1].range.begin;
        setting.name = qualified();
        if (!settingNames.insert(setting.name).second)
          fail("duplicate configuration parameter in EDB package member SET");
        if (eat("FROM")) need("CURRENT");
        else {
          if (!eat("TO")) need("=");
          setting.value = expressionUntil(optionEnds);
          if (setting.value->begin == setting.value->end) fail("EDB package member SET requires a value");
        }
        setting.origin.end = tokens[at - 1].range.end;
        options.settings.push_back(std::move(setting));
      } else {
        break;
      }
    }
  }

  void oraclePackageBody() {
    auto &package = out.ast.oraclePackageBody.emplace();
    const bool edition = !out.ast.edbSpl || lexed.options.extension == SqlExtension::HighGo;
    if (edition && eat("EDITIONABLE")) package.edition = PackageEdition::Editionable;
    else if (edition && eat("NONEDITIONABLE")) package.edition = PackageEdition::NonEditionable;
    need("PACKAGE");
    need("BODY");
    if (completionSite) {
      for (std::size_t i = 0; i < 2; ++i) {
        if (token(i * 2).range.begin == completionSite->offset)
          completionSite->oraclePackageName = true;
        if (!is(".", i * 2 + 1)) break;
      }
    }
    out.ast.name = qualified();
    if (out.ast.name.size() > 2)
      fail("package names support a single schema qualifier");
    if (!eat("AS")) need("IS");
    package.scope = enter();
    out.ast.scopes.at(scope).label = out.ast.name.back();
    if (out.ast.edbSpl && catalog && resolution) {
      const auto source = tokens[at - 1].range.end;
      importEdbPackageTypes(out.ast.name, {source, source}, true);
      const auto variables = catalog->findEdbPackageVariables(*resolution, out.ast.name);
      for (const auto &entry : variables) {
        checkStop(lexed);
        ProceduralSymbol symbol;
        symbol.name = entry.name;
        symbol.type = entry.type;
        symbol.constant = entry.constant;
        symbol.edbPackagePublic = true;
        symbol.origin = symbol.type.origin = {source, source};
        resolveOracleVariableType(symbol);
        declare(std::move(symbol));
      }
    }
    ProceduralAstNode root;
    root.kind = ProceduralKind::Block;
    root.scope = scope;
    root.origin.begin = token().range.begin;
    while (!is("BEGIN") && !is("END") && token().kind != TokenKind::End) {
      const auto first = token().range;
      if (is("FUNCTION") || is("PROCEDURE")) {
        auto &element = package.declarations.emplace_back(OraclePackageMember{});
        auto &member = std::get<OraclePackageMember>(element);
        member.origin.begin = first.begin;
        member.function = eat("FUNCTION");
        if (!member.function) need("PROCEDURE");
        member.name = name(false);
        member.scope = enter();
        out.ast.scopes.at(scope).label = member.name;
        parameters(member.parameters);
        if (out.ast.edbSpl)
          for (const auto id : member.parameters)
            out.ast.symbols.at(id).constant = out.ast.symbols.at(id).mode == ParameterMode::In;
        if (member.function) {
          need("RETURN");
          member.result = type(member.resultTypeSource, TypeUse::Signature);
          const bool deterministic = eat("DETERMINISTIC");
          if (out.ast.edbSpl) member.edbOptions.emplace().deterministic = deterministic;
          if (!out.ast.edbSpl && atCompletionSite() && !deterministic &&
              featureStatus(lexed.dialect, lexed.options, SqlFeature::OracleTableMacro) == FeatureStatus::Available)
            completionKeywords({"AS", "IS", "SQL_MACRO"});
          const auto &attribute = token();
          if (!out.ast.edbSpl && eat("SQL_MACRO")) {
            if (deterministic)
              failAt(attribute.range, "SQL_MACRO cannot be combined with DETERMINISTIC", DiagnosticCode::InvalidQueryShape);
            member.oracleSqlMacro = oracleSqlMacro(attribute);
          }
        }
        if (out.ast.edbSpl) {
          if (!member.edbOptions) member.edbOptions.emplace();
          edbPackageOptions(*member.edbOptions);
        }
        member.header = {first.begin, tokens[at - 1].range.end};
        member.heading = std::string(lexed.source.slice(member.header));
        if (!is(";")) {
          if (!eat("AS")) need("IS");
          member.body = oracleSubprogramBody(member.function, member.name);
        }
        need(";");
        member.origin.end = tokens[at - 1].range.end;
        leave();
      } else {
        if (is("CURSOR")) pendingDeclarations.push_back(oracleCursorDeclaration());
        else if (is("TYPE")) pendingDeclarations.push_back(oracleTypeDeclaration());
        else variableDeclaration(false);
        for (auto id : pendingDeclarations) package.declarations.emplace_back(id);
        pendingDeclarations.clear();
      }
      if (package.declarations.size() >= lexed.options.limits.nodes)
        fail("package declaration limit exceeded", DiagnosticCode::ResourceLimit);
    }
    if (is("BEGIN"))
      package.initialization = block(false, out.ast.name.back());
    else {
      need("END");
      if (!is(";") && name(false) != out.ast.name.back())
        failAt(tokens[at - 1].range, "package end name does not match its declaration",
               DiagnosticCode::InvalidQueryShape);
    }
    need(";");
    root.origin.end = tokens[at - 1].range.end;
    out.ast.body = node(std::move(root));
    out.ast.origin = {0, tokens[at - 1].range.end};
    leave();
  }

  std::uint32_t eventTime(const std::set<std::string> &ends) {
    ProceduralAstNode value;
    value.kind = ProceduralKind::EventScheduleExpression;
    value.scope = scope;
    value.origin = value.expression = expressionUntil(ends);
    return node(std::move(value));
  }

  MySqlEventSchedule eventSchedule() {
    MySqlEventSchedule schedule;
    const std::set<std::string> endOfSchedule{"ON", "RENAME", "ENABLE", "DISABLE", "COMMENT", "DO", ";"};
    completionKeywords({"AT", "EVERY"});
    if (eat("AT")) {
      schedule.at = eventTime(endOfSchedule);
      return schedule;
    }
    need("EVERY");
    auto ends = endOfSchedule;
    ends.insert({"STARTS", "ENDS"});
    std::vector<std::string> units;
    for (int i = 1; i <= static_cast<int>(IntervalUnit::MinuteSecond); ++i) {
      const auto unit = static_cast<IntervalUnit>(i);
      if (!supportedEventUnit(unit)) continue;
      units.emplace_back(intervalUnitName(unit));
    }
    ends.insert(units.begin(), units.end());
    if (completionSite) {
      // If a completed quantity precedes the replacement token, offer interval units.
      for (auto i = at + 1; i < tokens.size(); ++i) {
        if (ends.count(structuralSpelling(tokens[i])) || tokens[i].kind == TokenKind::End) break;
        if (tokens[i].range.begin != completionSite->offset) continue;
        const auto &previous = tokens[i - 1];
        if (previous.kind == TokenKind::Number || previous.kind == TokenKind::String ||
            structuralSpelling(previous) == ")") {
          completionSite->keywords = units;
        }
        break;
      }
    }
    schedule.every = eventTime(ends);
    const auto word = structuralSpelling(token());
    for (int i = 1; i <= static_cast<int>(IntervalUnit::MinuteSecond); ++i) {
      const auto unit = static_cast<IntervalUnit>(i);
      if (supportedEventUnit(unit) && word == intervalUnitName(unit)) {
        schedule.unit = unit;
        break;
      }
    }
    if (schedule.unit == IntervalUnit::None)
      fail("expected a supported event interval unit after EVERY quantity");
    take();
    if (eat("STARTS")) {
      auto beforeEnd = endOfSchedule;
      beforeEnd.insert("ENDS");
      schedule.starts = eventTime(beforeEnd);
    }
    if (eat("ENDS")) schedule.ends = eventTime(endOfSchedule);
    return schedule;
  }

  void routineIfNotExists() {
    const auto start = take().range.begin;
    completionKeywords({"NOT EXISTS"});
    need("NOT");
    completionKeywords({"EXISTS"});
    const auto end = token().range.end;
    need("EXISTS");
    out.ast.ifNotExists = true;
    out.ast.ifNotExistsOrigin = SourceRange{start, end};
  }

  void mysqlEventDefinition(bool currentRole) {
    auto &event = out.ast.mysqlEvent.emplace();
    event.currentRole = currentRole;
    const bool alter = out.ast.action == RoutineDefinitionAction::Alter;
    const bool replace = out.ast.action == RoutineDefinitionAction::CreateOrReplace;
    if (replace && lexed.dialect != Dialect::MariaDB)
      fail("MySQL CREATE EVENT does not support OR REPLACE", DiagnosticCode::UnsupportedSyntax);
    if (!alter && !replace) {
      completionKeywords({"IF NOT EXISTS"});
      if (is("IF")) routineIfNotExists();
    }
    out.ast.name = qualified();
    if (out.ast.name.size() > 2)
      fail("an event name accepts at most a database qualifier");
    enter();
    completionKeywords(alter ? std::initializer_list<const char *>{
        "ON SCHEDULE", "ON COMPLETION", "RENAME TO", "ENABLE", "DISABLE", "COMMENT", "DO"}
        : std::initializer_list<const char *>{"ON SCHEDULE"});
    if (!alter || (is("ON") && is("SCHEDULE", 1))) {
      need("ON");
      completionKeywords({"SCHEDULE"});
      need("SCHEDULE");
      event.schedule = eventSchedule();
    }
    if (is("ON") && is("COMPLETION", 1)) {
      take();
      take();
      completionKeywords({"PRESERVE", "NOT PRESERVE"});
      event.preserve = !eat("NOT");
      completionKeywords({"PRESERVE"});
      need("PRESERVE");
    }
    if (alter && eat("RENAME")) {
      completionKeywords({"TO"});
      need("TO");
      event.renameTo = qualified();
      if (event.renameTo.size() > 2) fail("an event name accepts at most a database qualifier");
    }
    if (eat("ENABLE")) {
      event.status = MySqlEventStatus::Enabled;
    } else if (eat("DISABLE")) {
      event.status = MySqlEventStatus::Disabled;
      if (eat("ON")) {
        if (lexed.dialect == Dialect::MySQL) completionKeywords({"REPLICA", "SLAVE"});
        else completionKeywords({"SLAVE"});
        if (lexed.dialect == Dialect::MySQL && eat("REPLICA"))
          event.status = MySqlEventStatus::DisabledOnReplica;
        else {
          need("SLAVE");
          event.status = MySqlEventStatus::DisabledOnSlave;
        }
      }
    }
    if (eat("COMMENT")) {
      if (token().kind != TokenKind::String) fail("expected a quoted event comment");
      out.ast.comment = take().value;
    }
    if (!alter || is("DO")) {
      completionKeywords({"DO"});
      need("DO");
      if (atCompletionSite()) completionSite->statement = true;
      event.compoundBody = is("BEGIN") || mysqlBlockLabelAhead();
      if (event.compoundBody) {
        out.ast.body = block();
      } else {
        ProceduralAstNode body;
        body.kind = ProceduralKind::Block;
        body.scope = scope;
        body.origin.begin = token().range.begin;
        body.children.push_back(statement(true));
        body.origin.end = tokens[at - 1].range.end;
        out.ast.body = node(std::move(body));
      }
    }
    if (alter && !event.schedule && !event.preserve && !event.status &&
        event.renameTo.empty() && !out.ast.comment && !out.ast.body)
      fail("ALTER EVENT requires at least one event attribute");
    // With no DO clause there must still be a statement boundary.
    if ((!out.ast.body || event.compoundBody) && !eat(";") && token().kind != TokenKind::End)
      fail("expected the end of the event definition");
    out.ast.origin = {0, tokens[at - 1].range.end};
    leave();
    out.model.syntax = out.ast;
  }

  void firebirdParameters(std::vector<ProceduralSymbolId> &parameters, bool output) {
    need("(");
    if (!out.ast.anonymousBlock && !output && eat(")")) return;
    bool defaults = false;
    do {
      if (parameters.size() >= lexed.options.limits.columnsPerQuery)
        fail("Firebird parameter limit exceeded", DiagnosticCode::ResourceLimit);
      ProceduralSymbol parameter;
      parameter.kind = output ? SymbolKind::OutputParameter : SymbolKind::Parameter;
      parameter.mode = output ? ParameterMode::Out : ParameterMode::In;
      parameter.origin.begin = token().range.begin;
      parameter.name = name();
      firebirdDeclarationType(parameter, TypeUse::Signature);
      if (!output && out.ast.anonymousBlock) {
        need("=");
        if (token().kind != TokenKind::Parameter || token().value != "?")
          fail("EXECUTE BLOCK input parameters require a ? marker");
        out.ast.firebirdModule->inputMarkers.push_back(take().range);
      } else if (!output && (eat("DEFAULT") || eat("="))) {
        parameter.initializer = firebirdInitializer({",", ")"});
        defaults = true;
      } else if (!output && defaults) {
        fail("Firebird input parameters with defaults must be last", DiagnosticCode::InvalidQueryShape);
      }
      parameter.origin.end = token().range.begin;
      parameters.push_back(declare(std::move(parameter)));
      if (!output) {
        const auto &input = out.ast.symbols[parameters.back()];
        std::uint32_t initializer = 0;
        if (input.initializer.end > input.initializer.begin) {
          ProceduralAstNode declaration;
          declaration.kind = ProceduralKind::FirebirdParameterDefault;
          declaration.scope = scope;
          declaration.target = input.id;
          declaration.origin = input.origin;
          declaration.expression = input.initializer;
          initializer = node(std::move(declaration));
        }
        out.ast.firebirdModule->inputDefaults.push_back(initializer);
      }
    } while (eat(","));
    need(")");
  }

  void firebirdTriggerHeader(FirebirdTrigger &trigger) {
    const bool altering = out.ast.action == RoutineDefinitionAction::Alter;
    const auto relation = [&] {
      if (atCompletionSite()) completionSite->triggerRelation = true;
      trigger.relationOrigin = token().range;
      trigger.relation = name(false);
    };
    completionKeywords({"FOR", "ACTIVE", "INACTIVE", "BEFORE", "AFTER", "ON"});
    if (!altering && eat("FOR")) relation();
    if (eat("ACTIVE")) trigger.active = true;
    else if (eat("INACTIVE")) trigger.active = false;
    if (!altering && trigger.relation.empty() && eat("ON")) {
      using Event = FirebirdDatabaseEvent;
      completionKeywords({"CONNECT", "DISCONNECT", "TRANSACTION START", "TRANSACTION COMMIT", "TRANSACTION ROLLBACK"});
      if (eat("CONNECT")) trigger.databaseEvent = Event::Connect;
      else if (eat("DISCONNECT")) trigger.databaseEvent = Event::Disconnect;
      else {
        need("TRANSACTION");
        completionKeywords({"START", "COMMIT", "ROLLBACK"});
        if (eat("START")) trigger.databaseEvent = Event::TransactionStart;
        else if (eat("COMMIT")) trigger.databaseEvent = Event::TransactionCommit;
        else {
          need("ROLLBACK");
          trigger.databaseEvent = Event::TransactionRollback;
        }
      }
    } else if (!altering || is("BEFORE") || is("AFTER")) {
      if (eat("BEFORE")) trigger.timing = TriggerTiming::Before;
      else {
        need("AFTER");
        trigger.timing = TriggerTiming::After;
      }
      do {
        completionKeywords({"INSERT", "UPDATE", "DELETE"});
        const auto origin = token().range;
        TriggerEvent event;
        if (eat("INSERT")) event = TriggerEvent::Insert;
        else if (eat("UPDATE")) event = TriggerEvent::Update;
        else if (eat("DELETE")) event = TriggerEvent::Delete;
        else fail("expected a Firebird DML trigger event", DiagnosticCode::UnsupportedSyntax);
        if (std::find(trigger.events.begin(), trigger.events.end(), event) != trigger.events.end())
          failAt(origin, "duplicate Firebird trigger event", DiagnosticCode::InvalidQueryShape);
        trigger.events.push_back(event);
      } while (eat("OR"));
      if (!altering && trigger.relation.empty()) {
        completionKeywords({"ON"});
        need("ON");
        relation();
      }
    }
    completionKeywords({"POSITION", "SQL SECURITY", "AS"});
    if (eat("POSITION")) {
      const auto &number = token();
      unsigned position = 0;
      if (number.kind != TokenKind::Number) fail("Firebird trigger POSITION requires an unsigned integer");
      const auto end = number.value.data() + number.value.size();
      const auto parsed = std::from_chars(number.value.data(), end, position);
      if (parsed.ec != std::errc() || parsed.ptr != end || position > 32767)
        fail("Firebird trigger POSITION must be between 0 and 32767", DiagnosticCode::InvalidQueryShape);
      take();
      trigger.position = position;
    }
    if (altering && eat("DROP")) {
      need("SQL");
      need("SECURITY");
      trigger.dropSecurity = true;
    }
  }
  void damengEncryption() {
    completionKeywords({"WITH ENCRYPTION"});
    if (!is("WITH")) return;
    const auto start = take().range.begin;
    completionKeywords({"ENCRYPTION"});
    need("ENCRYPTION");
    out.ast.damengEncryption = SourceRange{start, tokens[at - 1].range.end};
  }
  void mySqlTriggerDefinition(bool currentRole) {
    if (out.ast.action != RoutineDefinitionAction::Create &&
        !(lexed.dialect == Dialect::MariaDB && out.ast.action == RoutineDefinitionAction::CreateOrReplace))
      fail("trigger definitions require CREATE TRIGGER", DiagnosticCode::InvalidQueryShape);
    if (!typeParser) typeParser = createParser(lexed);
    NameCompletionProbe probe{completionSite ? completionSite->offset : std::string::npos};
    if (completionSite) typeParser->setNameCompletionProbe(&probe);
    const auto collectCompletion = [&] {
      typeParser->setNameCompletionProbe(nullptr);
      if (!completionSite) return;
      completionSite->triggerRelation = probe.kind == NameCompletionKind::Table;
      if (!probe.keywords.empty()) completionSite->keywords = std::move(probe.keywords);
    };
    TriggerSyntax syntax;
    std::size_t bodyAt = 0;
    const auto diagnosticStart = lexed.diagnostics.size();
    try {
      std::tie(syntax, bodyAt) = typeParser->parseMySqlTriggerHeaderAt(token().range.begin);
    } catch (const ParseFailure &) {
      collectCompletion();
      for (auto i = diagnosticStart; i < lexed.diagnostics.size(); ++i)
        recordDiagnostic(out, lexed.options.limits.diagnostics, lexed.diagnostics[i]);
      throw Failure{};
    }
    collectCompletion();
    if (out.ast.action == RoutineDefinitionAction::CreateOrReplace && syntax.ifGuard)
      failAt(syntax.name.front().range, "OR REPLACE and IF NOT EXISTS cannot be combined",
             DiagnosticCode::InvalidQueryShape);
    while (token().range.begin < bodyAt) take();
    const auto part = [&](const NamePart &name) {
      return canonicalIdentifier(lexed.dialect, lexed.ast.identifier(name.identifier), name.quoted);
    };
    auto &trigger = out.ast.mySqlTrigger.emplace();
    trigger.currentRole = currentRole;
    auto &header = trigger.header;
    for (const auto &name : syntax.name) header.name.push_back(part(name));
    for (const auto &name : syntax.target) header.target.push_back(part(name));
    for (const auto &name : syntax.updateColumns) header.updateColumns.push_back(part(name));
    if (completionSite && probe.mariaDbTriggerUpdateColumn)
      completionSite->mariaDbTriggerUpdateColumnTable = header.target;
    header.targetOrigin = syntax.targetOrigin;
    header.event = syntax.event;
    header.additionalEvents = std::move(syntax.additionalEvents);
    header.timing = syntax.timing;
    header.explicitRow = syntax.explicitRow;
    header.ifGuard = syntax.ifGuard;
    header.order = syntax.order;
    if (syntax.relativeTrigger) header.relativeTrigger = part(*syntax.relativeTrigger);
    out.ast.name = header.name;
    enter();
    const auto events = header.eventMask();
    if (events & (triggerEventBit(TriggerEvent::Update) | triggerEventBit(TriggerEvent::Delete)))
      trigger.oldRow = declareImplicit("old", "record", 0, true);
    if (events & (triggerEventBit(TriggerEvent::Insert) | triggerEventBit(TriggerEvent::Update)))
      trigger.newRow = declareImplicit("new", "record", 0, header.timing != TriggerTiming::Before ||
          (events & triggerEventBit(TriggerEvent::Delete)));
    header.compound = is("BEGIN") || mysqlBlockLabelAhead();
    if (header.compound) {
      out.ast.body = block();
      eat(";");
    } else {
      ProceduralAstNode body;
      body.kind = ProceduralKind::Block;
      body.scope = scope;
      body.origin.begin = token().range.begin;
      if (atCompletionSite()) completionSite->statement = true;
      body.children.push_back(statement(true));
      body.origin.end = tokens[at - 1].range.end;
      out.ast.body = node(std::move(body));
    }
    out.ast.origin = {tokens.front().range.begin, tokens[at - 1].range.end};
    leave();
    out.model.syntax = out.ast;
  }
  void damengTriggerDefinition() {
    auto &trigger = out.ast.damengTrigger.emplace();
    const auto relationName = [&] {
      const auto start = token().range.begin;
      auto parts = qualified();
      if (parts.size() > 2)
        failAt({start, tokens[at - 1].range.end},
               "Dameng trigger names accept only a schema qualifier", DiagnosticCode::InvalidQueryShape);
      return parts;
    };
    out.ast.name = relationName();
    damengEncryption();
    completionKeywords({"BEFORE", "AFTER", "INSTEAD OF"});
    if (eat("BEFORE")) trigger.timing = TriggerTiming::Before;
    else if (eat("AFTER")) trigger.timing = TriggerTiming::After;
    else if (eat("INSTEAD")) {
      need("OF");
      trigger.timing = TriggerTiming::InsteadOf;
    } else fail("expected BEFORE, AFTER, or INSTEAD OF in a Dameng DML trigger");
    do {
      completionKeywords({"INSERT", "UPDATE", "DELETE"});
      const auto origin = token().range;
      TriggerEvent event;
      if (eat("INSERT")) event = TriggerEvent::Insert;
      else if (eat("UPDATE")) event = TriggerEvent::Update;
      else if (eat("DELETE")) event = TriggerEvent::Delete;
      else fail("expected INSERT, UPDATE, or DELETE in a Dameng trigger");
      if (std::find(trigger.events.begin(), trigger.events.end(), event) != trigger.events.end())
        failAt(origin, "duplicate Dameng trigger event", DiagnosticCode::InvalidQueryShape);
      trigger.events.push_back(event);
      if (event == TriggerEvent::Update && eat("OF")) {
        if (trigger.timing == TriggerTiming::InsteadOf)
          failAt(origin, "INSTEAD OF triggers do not accept UPDATE OF", DiagnosticCode::InvalidQueryShape);
        std::set<std::string> unique;
        do {
          if (trigger.updateColumns.size() >= std::min<std::size_t>(128, lexed.options.limits.columnsPerQuery))
            fail("Dameng trigger UPDATE OF column limit exceeded", DiagnosticCode::ResourceLimit);
          const auto field = token().range;
          auto column = name(false);
          if (!unique.insert(column).second)
            failAt(field, "duplicate Dameng trigger column", DiagnosticCode::DuplicateAlias);
          trigger.updateColumns.push_back({std::move(column), field});
        } while (eat(","));
      }
      completionKeywords({"OR", "ON"});
    } while (eat("OR"));
    if (is("LOCAL"))
      fail("LOCAL triggers require Dameng MPP execution semantics", DiagnosticCode::UnsupportedSyntax);
    need("ON");
    if (atCompletionSite()) completionSite->triggerRelation = true;
    trigger.relationOrigin.begin = token().range.begin;
    trigger.relation = relationName();
    trigger.relationOrigin.end = tokens[at - 1].range.end;
    if (eat("REFERENCING")) {
      const auto alias = [&] {
        eat("ROW");
        eat("AS");
        if (token().kind != TokenKind::Word)
          fail("expected an unquoted trigger row alias");
        return name(false);
      };
      if (eat("OLD")) {
        trigger.oldAlias = alias();
        if (eat("NEW")) trigger.newAlias = alias();
      } else {
        need("NEW");
        trigger.newAlias = alias();
      }
    }
    completionKeywords({"FOR EACH ROW", "FOR EACH STATEMENT", "DECLARE", "BEGIN"});
    if (eat("FOR")) {
      need("EACH");
      completionKeywords({"ROW", "STATEMENT"});
      trigger.eachRow = eat("ROW");
      if (!*trigger.eachRow) need("STATEMENT");
    }
    if (trigger.timing == TriggerTiming::InsteadOf && trigger.eachRow == false)
      fail("INSTEAD OF triggers must be row level", DiagnosticCode::InvalidQueryShape);
    if ((trigger.oldAlias || trigger.newAlias) && !trigger.rowLevel())
      fail("REFERENCING requires a row-level Dameng trigger", DiagnosticCode::InvalidQueryShape);
    enter();
    if (trigger.rowLevel()) {
      const auto oldName = trigger.oldAlias.value_or("OLD");
      const auto newName = trigger.newAlias.value_or("NEW");
      if (oldName == newName)
        fail("OLD and NEW trigger aliases must be distinct", DiagnosticCode::DuplicateAlias);
      const bool onlyDelete = trigger.events.size() == 1 && trigger.events.front() == TriggerEvent::Delete;
      trigger.oldRow = declareImplicit(":" + oldName, "record", 0, true);
      trigger.newRow = declareImplicit(":" + newName, "record", 0, trigger.timing != TriggerTiming::Before || onlyDelete);
    }
    if (is("FOLLOWS") || is("PRECEDES"))
      fail("Dameng trigger ordering requires an ordering dependency model", DiagnosticCode::UnsupportedSyntax);
    if (trigger.rowLevel()) completionKeywords({"WHEN", "DECLARE", "BEGIN"});
    if (is("WHEN")) {
      const auto start = take().range.begin;
      if (!trigger.rowLevel())
        fail("WHEN requires a row-level Dameng trigger", DiagnosticCode::InvalidQueryShape);
      need("(");
      const auto conditionStart = tokens[at - 1].range.end;
      ProceduralAstNode condition;
      condition.kind = ProceduralKind::DamengTriggerCondition;
      condition.scope = scope;
      condition.expression = expressionUntil({")"});
      if (completionSite && completionSite->offset >= conditionStart && completionSite->offset <= token().range.begin)
        completionSite->damengTriggerCondition = true;
      if (condition.expression.begin == condition.expression.end && !completionRecovery)
        fail("expected a Dameng trigger WHEN condition");
      need(")");
      condition.origin = {start, tokens[at - 1].range.end};
      trigger.condition = node(std::move(condition));
    }
    completionKeywords({"DECLARE", "BEGIN"});
    out.ast.body = block(false, out.ast.name.back());
    need(";");
    out.ast.origin = {0, tokens[at - 1].range.end};
    leave();
    out.model.syntax = out.ast;
  }
  void firebirdRoutine() {
    const auto begin = token().range.begin;
    auto &module = out.ast.firebirdModule.emplace();
    if (eat("EXECUTE")) {
      need("BLOCK");
      out.ast.anonymousBlock = true;
    } else {
      if (eat("ALTER")) {
        out.ast.action = RoutineDefinitionAction::Alter;
      } else if (eat("RECREATE")) {
        out.ast.action = RoutineDefinitionAction::Recreate;
      } else {
        need("CREATE");
        if (eat("OR")) {
          need("ALTER");
          out.ast.action = RoutineDefinitionAction::CreateOrAlter;
        }
      }
      if (eat("FUNCTION")) out.ast.function = true;
      else if (eat("TRIGGER")) module.trigger.emplace();
      else need("PROCEDURE");
      out.ast.name = {name(false)};
    }
    enter();
    if (module.trigger) firebirdTriggerHeader(*module.trigger);
    else if (is("(")) firebirdParameters(out.ast.parameters, false);
    if (out.ast.function) {
      completionKeywords({"RETURNS"});
      need("RETURNS");
      ProceduralSymbol result;
      firebirdDeclarationType(result, TypeUse::Signature);
      if (result.firebirdNotNull) fail("Firebird function result types do not accept NOT NULL");
      out.ast.result = std::move(result.type);
      module.resultCollation = std::move(result.firebirdCollation);
      out.ast.deterministic = eat("DETERMINISTIC");
    } else if (!module.trigger && eat("RETURNS")) {
      firebirdParameters(module.outputs, true);
    }
    if (!out.ast.anonymousBlock && !(module.trigger && module.trigger->dropSecurity) && eat("SQL")) {
      need("SECURITY");
      completionKeywords({"DEFINER", "INVOKER"});
      if (eat("DEFINER")) module.securityDefiner = true;
      else {
        need("INVOKER");
        module.securityDefiner = false;
      }
    }
    completionKeywords({"AS"});
    if (module.trigger && out.ast.action == RoutineDefinitionAction::Alter && !is("AS")) {
      const auto &trigger = *module.trigger;
      if (!trigger.active && !trigger.timing && !trigger.position && !trigger.dropSecurity && !module.securityDefiner)
        fail("ALTER TRIGGER requires a header or body change");
    } else {
      need("AS");
      if (module.trigger && !module.trigger->databaseEvent) {
        auto &trigger = *module.trigger;
        if (trigger.events.size() != 1 || trigger.events.front() != TriggerEvent::Insert)
          trigger.oldRow = declareImplicit("OLD", "record", 0, true);
        if (trigger.events.size() != 1 || trigger.events.front() != TriggerEvent::Delete)
          trigger.newRow = declareImplicit("NEW", "record", 0, trigger.timing == TriggerTiming::After);
      }
      out.ast.body = block(true);
    }
    eat(";");
    out.ast.origin = {begin, tokens[at - 1].range.end};
    leave();
    out.model.syntax = out.ast;
  }

public:
  RoutineParser(Dialect d, std::string text, LanguageOptions opts, bool recovery = false,
                RoutineCompletionSite *site = nullptr, const CatalogSnapshot *catalog = nullptr,
                const NameResolutionContext *resolution = nullptr)
      : lexed(d, std::move(text), std::move(opts), "<routine>"),
        completionRecovery(recovery), completionSite(site), catalog(catalog), resolution(resolution) {
    out.ast.dialect = d;
    out.ast.extension = lexed.options.extension;
    out.ast.securityDefiner = mysql(d) || d == Dialect::Oracle;
    out.ast.scopes.emplace_back();
    out.ast.symbols.emplace_back();
    out.ast.cursors.emplace_back();
    out.ast.oracleRefCursorTypes.emplace_back();
    out.ast.oracleRecordTypes.emplace_back();
    out.ast.oracleCollectionTypes.emplace_back();
    out.ast.oracleSubprograms.emplace_back();
    out.ast.nodes.emplace_back();
    lex(lexed, true, true);
    for (const auto &t : lexed.tokens)
      if (t.kind != TokenKind::Comment)
        tokens.push_back(t);
  }
  RoutineCompilation parse(bool sqlServerBatch = false) {
    try {
      if (!lexed.diagnostics.empty()) {
        out.diagnostics = lexed.diagnostics;
        return out;
      }
      if (sqlServerBatch) {
        out.ast.anonymousBlock = true;
        ProceduralAstNode root;
        root.kind = ProceduralKind::Block;
        root.scope = enter();
        root.origin.begin = token().range.begin;
        root.children = list({});
        root.origin.end = token().range.end;
        out.ast.origin = root.origin;
        out.ast.body = node(std::move(root));
        leave();
        out.model.syntax = out.ast;
        return out;
      }
      if (firebird()) {
        firebirdRoutine();
        return out;
      }
      if (lexed.dialect == Dialect::PostgreSQL && is("DO")) {
        postgresDo();
        return out;
      }
      if (edbProfile() && edbSplBlockStart(tokens, at)) {
        out.ast.anonymousBlock = true;
        out.ast.edbSpl = true;
        const auto begin = token().range.begin;
        out.ast.body = block();
        need(";");
        out.ast.origin = {begin, tokens[at - 1].range.end};
        out.model.syntax = out.ast;
        return out;
      }
      if ((lexed.dialect == Dialect::Oracle && (is("BEGIN") || is("DECLARE") || hasLabel())) ||
          (mariaOracle() && (is("DECLARE") || (is("BEGIN") && !is("WORK", 1) && !is(";", 1))))) {
        out.ast.anonymousBlock = true;
        const auto begin = token().range.begin;
        out.ast.body = block();
        need(";");
        out.ast.origin = {begin, tokens[at - 1].range.end};
        out.model.syntax = out.ast;
        return out;
      }
      if ((lexed.dialect == Dialect::SQLServer || mysqlEventDialect(lexed.dialect)) && eat("ALTER")) {
        out.ast.action = RoutineDefinitionAction::Alter;
      } else {
        need("CREATE");
        if (eat("OR")) {
          if (lexed.dialect == Dialect::SQLServer) {
            need("ALTER");
            out.ast.action = RoutineDefinitionAction::CreateOrAlter;
          } else {
            need("REPLACE");
            out.ast.action = RoutineDefinitionAction::CreateOrReplace;
          }
        }
      }
      if (dameng() && eat("TRIGGER")) {
        damengTriggerDefinition();
        return out;
      }
      const auto packageOffset = is("EDITIONABLE") || is("NONEDITIONABLE") ? 1u : 0u;
      const bool edbPackage = edbProfile() && is("PACKAGE") && is("BODY", 1);
      const bool highGoPackage = lexed.options.extension == SqlExtension::HighGo &&
          is("PACKAGE", packageOffset) && is("BODY", packageOffset + 1);
      if (edbPackage || highGoPackage ||
          (lexed.dialect == Dialect::Oracle && is("PACKAGE", packageOffset) && is("BODY", packageOffset + 1))) {
        out.ast.edbSpl = edbPackage || highGoPackage;
        oraclePackageBody();
        out.model.syntax = out.ast;
        return out;
      }
      bool definerCurrentRole = false;
      if (mysql(lexed.dialect) && eat("DEFINER")) {
        need("=");
        auto &owner=out.ast.definer.emplace();
        if (lexed.dialect == Dialect::MariaDB && is("CURRENT_ROLE") && (is("EVENT", 1) || is("TRIGGER", 1))) {
          take();
          out.ast.definer.reset();
          definerCurrentRole = true;
        } else if (eat("CURRENT_USER")) {
          owner.currentUser=true;
          if (eat("(")) need(")");
        } else {
          const auto accountPart=[&] {
            if (token().kind!=TokenKind::Word && token().kind!=TokenKind::Identifier &&
                token().kind!=TokenKind::String)
              fail("expected a MySQL routine definer account component");
            auto value=take().value;
            if (value.size()>512) fail("routine definer account is too long",DiagnosticCode::ResourceLimit);
            return value;
          };
          owner.user=accountPart();
          if (eat("@")) owner.host = accountPart();
          else if (lexed.dialect != Dialect::MariaDB || (!is("EVENT") && !is("TRIGGER"))) owner.host = "%";
        }
      }
      if (mysqlEventDialect(lexed.dialect) && eat("EVENT")) {
        mysqlEventDefinition(definerCurrentRole);
        return out;
      }
      if (mysqlEventDialect(lexed.dialect) && lexed.options.extension == SqlExtension::None && is("TRIGGER")) {
        mySqlTriggerDefinition(definerCurrentRole);
        return out;
      }
      if (mysqlEventDialect(lexed.dialect) && out.ast.action == RoutineDefinitionAction::Alter)
        fail("expected EVENT after ALTER");
      if (eat("FUNCTION"))
        out.ast.function = true;
      else if (!(lexed.dialect == Dialect::SQLServer && eat("PROC")))
        need("PROCEDURE");
      if (!out.ast.function && lexed.options.extension == SqlExtension::HighGo &&
          !lexed.options.postgresAtLeast(11))
        failAt(tokens[at - 1].range, "this HighGo compatibility version does not support CREATE PROCEDURE in PostgreSQL syntax",
               DiagnosticCode::UnsupportedVersion);
      if (lexed.dialect == Dialect::MySQL || lexed.dialect == Dialect::MariaDB ||
          lexed.dialect == Dialect::Oracle) {
        const auto status = lexed.dialect == Dialect::Oracle && !dameng() ?
            featureStatus(lexed.dialect, lexed.options, SqlFeature::OracleExistenceGuard) : FeatureStatus::Available;
        const bool plainOrDamengCreate = out.ast.action == RoutineDefinitionAction::Create || dameng();
        if (plainOrDamengCreate && status == FeatureStatus::Available)
          completionKeywords({"IF NOT EXISTS"});
        if (is("IF")) {
          if (status == FeatureStatus::RequiresNewerVersion)
            fail("routine IF NOT EXISTS requires Oracle 19.28 or 23 and later", DiagnosticCode::UnsupportedVersion);
          if (status == FeatureStatus::Unavailable)
            fail("routine IF NOT EXISTS is unavailable in this dialect profile", DiagnosticCode::UnsupportedSyntax);
          if (!plainOrDamengCreate)
            fail("routine IF NOT EXISTS requires plain CREATE", DiagnosticCode::InvalidQueryShape);
          routineIfNotExists();
        }
      }
      out.ast.name = qualified();
      const bool offerEncryption = dameng() && atCompletionSite();
      if (dameng()) damengEncryption();
      if (dameng() && out.ast.function) {
        if (atCompletionSite()) {
          if (out.ast.damengEncryption) completionKeywords({"FOR CALCULATE", "RETURN"});
          else completionKeywords({"WITH ENCRYPTION", "FOR CALCULATE", "RETURN"});
        }
        if (is("FOR")) {
          const auto start = take().range.begin;
          completionKeywords({"CALCULATE"});
          need("CALCULATE");
          out.ast.damengCalculate = SourceRange{start, tokens[at - 1].range.end};
        }
      }
      enter();
      out.ast.scopes[scope].label = out.ast.name.back();
      parameters(out.ast.parameters);
      if (out.ast.function) {
        if (lexed.options.extension == SqlExtension::EdbAdvancedServer ||
            lexed.options.extension == SqlExtension::HighGo) {
          completionKeywords({"RETURNS", "RETURN"});
          if (!eat("RETURN")) need("RETURNS");
        } else {
          need(lexed.dialect == Dialect::Oracle || mariaOracle() ? "RETURN" : "RETURNS");
        }
        if (lexed.dialect == Dialect::PostgreSQL) postgresResult();
        else out.ast.result = type(out.ast.resultTypeSource, TypeUse::Signature, nullptr, nullptr, true, &out.ast.mariaDbRowResult);
        const auto &result = out.ast.result;
        const bool triggerType = lexed.dialect == Dialect::PostgreSQL && !out.ast.postgresSetReturning &&
            !result.arrayDimensions && result.anchor == TypeAnchor::None &&
            (result.name.size() == 1 || (result.name.size() == 2 && result.name.front() == "pg_catalog"));
        out.ast.postgresTrigger = triggerType && result.name.back() == "trigger";
        out.ast.postgresEventTrigger = triggerType && result.name.back() == "event_trigger";
        if (out.ast.postgresEventTrigger && !out.ast.parameters.empty())
          recordDiagnostic(out, lexed.options.limits.diagnostics,
              {DiagnosticCode::InvalidQueryShape, result.origin, "a PostgreSQL event trigger function takes no arguments"});
        if (out.ast.postgresTrigger) {
          if (!out.ast.parameters.empty())
            recordDiagnostic(out, lexed.options.limits.diagnostics,
                {DiagnosticCode::InvalidQueryShape, result.origin,
                 "a PostgreSQL trigger function takes no formal arguments; use TG_ARGV"});
        }
      }
      attributes(offerEncryption);
      if (lexed.dialect == Dialect::PostgreSQL) {
        postgresRoutine();
      } else {
        bool oracleHeader = false;
        if (lexed.dialect == Dialect::Oracle || mariaOracle()) {
          if (!eat("AS") && !eat("IS"))
            fail("expected AS or IS before SQL procedural declarations");
          oracleHeader = !is("BEGIN") && (!is("<") || mariaOracle());
        } else if (lexed.dialect == Dialect::SQLServer)
          need("AS");
        if ((mysql(lexed.dialect) && !mariaOracle() && !is("BEGIN") && !mysqlBlockLabelAhead()) ||
            (lexed.dialect == Dialect::SQLServer && is("BEGIN") && is("TRY", 1))) {
          const auto bodyScope = enter();
          ProceduralAstNode body;
          body.kind = ProceduralKind::Block;
          body.scope = bodyScope;
          body.origin.begin = token().range.begin;
          body.children.push_back(statement());
          body.origin.end = tokens[at - 1].range.end;
          leave();
          out.ast.body = node(std::move(body));
        } else
          out.ast.body = block(oracleHeader,
              lexed.dialect == Dialect::Oracle || mariaOracle() ? std::string_view(out.ast.name.back()) : std::string_view{});
      }
      eat(";");
      out.ast.origin = {0, at ? tokens[at - 1].range.end : 0};
      leave();
      out.model.syntax = out.ast;
    } catch (const Failure &) {
    } catch (const CompilationAborted &) {
      out.diagnostics.insert(out.diagnostics.end(), lexed.diagnostics.begin(),
                             lexed.diagnostics.end());
    } catch (const std::exception &e) {
      out.diagnostics.push_back(
          {DiagnosticCode::InvalidQueryShape, token().range, e.what()});
    }
    return out;
  }
};
void lower(RoutineCompilation &out, const std::string &source,
           LanguageOptions opts, const CatalogSnapshot *catalog,
           NameResolutionContext names, std::optional<std::size_t> completionAt = {},
           NameCompletionProbe *probe = nullptr, const RoutineCompletionSite *completion = nullptr,
           std::vector<std::shared_ptr<const SqlServerBatchAnalysis>> *sqlServerLeafResults = nullptr) {
  if (!completionAt && !out.ast.origin.end)
    return;
  auto report = [&](Diagnostic diagnostic) {
    recordDiagnostic(out, opts.limits.diagnostics, std::move(diagnostic));
  };
  const bool postgresSql = out.ast.dialect == Dialect::PostgreSQL &&
                           out.ast.postgresBody != PostgresRoutineBody::PlPgSql;
  auto postgresLocalPolicy = names.postgresRoutineNamePolicy;
  for (const auto &directive : out.ast.postgresDirectives)
    if (const auto *policy = std::get_if<LocalNamePolicy>(&directive.option))
      postgresLocalPolicy = *policy;
  const bool dameng = opts.extension == SqlExtension::Dameng;
  std::vector<std::optional<bool>> damengResultSetScopes;
  if (dameng && !completionAt) {
    const auto allowsResults = [&](bool function, const auto &parameters) {
      return !function && std::none_of(parameters.begin(), parameters.end(), [&](auto id) {
        const auto &parameter = out.ast.symbols.at(id);
        return parameter.mode != ParameterMode::In && (oracleRefcursor(parameter) ||
            (parameter.type.name.size() == 1 && parameter.type.name.front() == "CURSOR"));
      });
    };
    damengResultSetScopes.resize(out.ast.scopes.size());
    damengResultSetScopes.front() = !out.ast.oraclePackageBody && !out.ast.damengTrigger &&
        allowsResults(out.ast.function, out.ast.parameters);
    const auto setMember = [&](const OraclePackageMember &member) {
      if (member.scope) damengResultSetScopes.at(member.scope) = allowsResults(member.function, member.parameters);
    };
    for (std::size_t i = 1; i < out.ast.oracleSubprograms.size(); ++i)
      setMember(out.ast.oracleSubprograms[i].declaration);
    if (out.ast.oraclePackageBody)
      for (const auto &entry : out.ast.oraclePackageBody->declarations)
        if (const auto *member = std::get_if<OraclePackageMember>(&entry)) setMember(*member);
    for (std::size_t i = 1; i < damengResultSetScopes.size(); ++i)
      if (!damengResultSetScopes[i].has_value())
        damengResultSetScopes[i] = damengResultSetScopes.at(out.ast.scopes[i].parent);
  }
  if (!completionAt && out.ast.function && mysql(out.ast.dialect) &&
      std::none_of(out.ast.nodes.begin(),out.ast.nodes.end(),[](const auto &node) {
        return node.kind==ProceduralKind::Return;
      }))
    report({DiagnosticCode::InvalidQueryShape,out.ast.nodes.at(out.ast.body).origin,
            "MySQL stored functions require a RETURN statement"});
  out.model.syntax = out.ast;
  const auto *firebirdTrigger = out.ast.firebirdModule && out.ast.firebirdModule->trigger
      ? &*out.ast.firebirdModule->trigger : nullptr;
  const auto *damengTrigger = out.ast.damengTrigger ? &*out.ast.damengTrigger : nullptr;
  const auto *mySqlTrigger = out.ast.mySqlTrigger ? &*out.ast.mySqlTrigger : nullptr;
  const auto damengRow = [&](ProceduralSymbolId symbol) {
    return damengTrigger && symbol && (symbol == damengTrigger->oldRow || symbol == damengTrigger->newRow);
  };
  std::shared_ptr<const TableDefinition> triggerRows;
  if (mySqlTrigger) {
    const auto &header = mySqlTrigger->header;
    if (!completionAt && header.name.size() == 2 && header.target.size() == 2 &&
        !(catalog ? catalog->relationNameEquals(header.name.front(), header.target.front()) :
                     header.name.front() == header.target.front()))
      report({DiagnosticCode::InvalidQueryShape, header.targetOrigin,
              "MySQL trigger and its subject table must belong to the same database"});
    const auto database = header.target.size() == 2 ? header.target.front()
        : header.name.size() == 2 ? header.name.front() : names.database;
    if (!database.empty()) names.database = names.schema = database;
    if (catalog) {
      if (auto table = catalog->findTable(names, header.target)) {
        if (!completionAt && (table->kind != ObjectKind::Table || table->sessionTemporary))
          report({DiagnosticCode::InvalidQueryShape, header.targetOrigin, "MySQL triggers require a permanent base table"});
        triggerRows = std::make_shared<const TableDefinition>(std::move(*table));
      } else if (!completionAt && catalog->tableLookupComplete(names, header.target)) {
        report({DiagnosticCode::UnknownTable, header.targetOrigin, "MySQL trigger target not found in the supplied catalog"});
      }
    }
  } else if (catalog && out.ast.postgresTrigger) {
    auto destination = out.ast.name;
    if (destination.size() == 1 && !names.schema.empty())
      destination.insert(destination.begin(), names.schema);
    for (const auto &candidate : catalog->findRoutines(names, destination, false)) {
      if (candidate.kind != RoutineKind::TriggerFunction || candidate.minArguments || candidate.maxArguments)
        continue;
      triggerRows = candidate.tableResult;
      break;
    }
  } else if (catalog && firebirdTrigger && !firebirdTrigger->relation.empty()) {
    const std::vector<std::string> name{firebirdTrigger->relation};
    if (auto table = catalog->findTable(names, name))
      triggerRows = std::make_shared<const TableDefinition>(std::move(*table));
    else if (!completionAt && catalog->tableLookupComplete(names, name))
      report({DiagnosticCode::UnknownTable, firebirdTrigger->relationOrigin,
              "Firebird trigger relation not found: " + firebirdTrigger->relation});
  } else if (catalog && damengTrigger && !damengTrigger->relation.empty()) {
    const auto &relation = damengTrigger->relation;
    if (auto table = catalog->findTable(names, relation)) {
      if (!completionAt) {
        if (damengTrigger->timing == TriggerTiming::InsteadOf ? table->kind != ObjectKind::View
                                                             : table->kind != ObjectKind::Table)
          report({DiagnosticCode::InvalidQueryShape, damengTrigger->relationOrigin,
                  "Dameng INSTEAD OF triggers require a view; BEFORE and AFTER triggers require a table"});
        if (table->complete)
          for (const auto &field : damengTrigger->updateColumns)
            if (std::none_of(table->columns.begin(), table->columns.end(),
                    [&](const auto &column) { return column.name == field.name; }))
              report({DiagnosticCode::UnknownColumn, field.origin,
                      "trigger UPDATE OF column not found: " + field.name});
      }
      triggerRows = std::make_shared<const TableDefinition>(std::move(*table));
    } else if (!completionAt && catalog->tableLookupComplete(names, relation)) {
      report({DiagnosticCode::UnknownTable, damengTrigger->relationOrigin,
              "Dameng trigger relation not found: " + relation.back()});
    }
  }
  const auto mySqlTriggerRows = mySqlTrigger ? std::make_shared<const MySqlTriggerRows>(
      MySqlTriggerRows{mySqlTrigger->oldRow, mySqlTrigger->newRow, triggerRows,
                      mySqlTrigger->header.eventMask()}) : nullptr;
  std::vector<RoutineDefinition> recordSignatures(out.ast.oracleRecordTypes.size());
  for (OracleRecordTypeId id = 1; id < out.ast.oracleRecordTypes.size(); ++id) {
    if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
    recordSignatures[id] = oracleRecordSignature(out.ast, id);
  }
  std::vector<RoutineDefinition> collectionSignatures(out.ast.oracleCollectionTypes.size());
  for (OracleCollectionTypeId id = 1; id < out.ast.oracleCollectionTypes.size(); ++id) {
    if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
    collectionSignatures[id] = oracleCollectionSignature(out.ast, id);
  }
  std::vector<RoutineDefinition> localSignatures(out.ast.oracleSubprograms.size());
  for (std::size_t i = 1; i < out.ast.oracleSubprograms.size(); ++i) {
    if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
    auto signature = oracleLocalSignature(out.ast, out.ast.oracleSubprograms[i]);
    signature.database = names.database;
    signature.schema = names.schema;
    localSignatures[i] = std::move(signature);
  }
  std::vector<std::pair<std::size_t, RoutineDefinition>> packageDeclarations;
  if (out.ast.oraclePackageBody && !out.ast.name.empty()) {
    const auto &packageName = out.ast.name.back();
    const auto owner = out.ast.name.size() == 2 ? out.ast.name.front() : names.schema;
    if (catalog) {
      auto lookup = names;
      lookup.schema = owner;
      for (bool procedure : {false, true}) {
        const auto belongsToPackage = [&](const std::string &database, const std::string &schema,
                                          const std::string &package, const std::string &) {
          if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
          return database == lookup.database && schema == owner && package == packageName;
        };
        std::set<std::string> loaded;
        for (const auto &listed : catalog->matchingRoutines(lookup, procedure, 1024, belongsToPackage)) {
          if (!loaded.insert(listed.name).second) continue;
          for (auto routine : catalog->findRoutines(lookup, {owner, packageName, listed.name}, procedure)) {
            if (packageDeclarations.size() >= 1024) break;
            // Import the public signature into the current PL/SQL namespace.
            routine.schema = names.schema;
            routine.packageName.clear();
            packageDeclarations.emplace_back(0, std::move(routine));
          }
        }
      }
    }
    for (const auto &declaration : out.ast.oraclePackageBody->declarations) {
      const auto *member = std::get_if<OraclePackageMember>(&declaration);
      if (!member || member->name.empty()) continue;
      RoutineDefinition declared;
      declared.name = member->name;
      declared.database = names.database;
      declared.schema = names.schema;
      declared.procedure = !member->function;
      declared.kind = member->function ? RoutineKind::Scalar : RoutineKind::Procedure;
      if (member->function && member->result.anchor == TypeAnchor::None && !member->result.name.empty()) {
        const auto type = resolveDeclaredType(member->result, DialectProfile{out.ast.dialect, out.ast.extension},
                                              TypeUse::Signature).type;
        declared.resultType = valueCategory(type);
        declared.sqlType = std::make_shared<const SqlType>(type);
      }
      auto parameters = std::make_shared<std::vector<RoutineFormalParameter>>();
      for (auto id : member->parameters) {
        const auto &parameter = out.ast.symbols.at(id);
        const bool hasDefault = parameter.initializer.begin < parameter.initializer.end;
        if (!hasDefault) ++declared.minArguments;
        ++declared.maxArguments;
        parameters->push_back({parameter.name, hasDefault, false, true,
            parameter.type.name.empty() ? std::string{} : parameter.type.name.back()});
      }
      declared.parameters = std::move(parameters);
      packageDeclarations.emplace_back(member->origin.begin, std::move(declared));
    }
  }
  const bool mariaDb = out.ast.dialect == Dialect::MariaDB;
  const auto mariaDbVersion = opts.mariaDbVersion.value_or(std::pair{11, 4});
  if ((out.ast.mysqlEvent || mariaDb) && out.ast.name.size() == 2) {
    if (names.database != out.ast.name.front()) names.routines.clear();
    names.database = out.ast.name.front();
    names.schema.clear();
  }
  if (!out.ast.name.empty() && !out.ast.oraclePackageBody && !out.ast.mysqlEvent && !damengTrigger && !mySqlTrigger &&
      !(out.ast.firebirdModule && out.ast.firebirdModule->trigger)) {
    auto declared = routineSignature(out.ast);
    declared.database = names.database;
    declared.schema = names.schema;
    if (out.ast.name.size() > 1 && !mariaDb)
      declared.schema = out.ast.name[out.ast.name.size() - 2];
    if (out.ast.name.size() > 2)
      declared.database = out.ast.name[0];
    names.routines.push_back(std::move(declared));
  }
  const bool nativeFirebird = out.ast.dialect == Dialect::Firebird;
  if (nativeFirebird && !out.ast.anonymousBlock) {
    names.firebirdDecFloat = {};
    names.firebirdTimeZone.reset();
  }
  bool stableCatalog = true;
  for (const auto &node : out.ast.nodes)
    if (node.kind == ProceduralKind::Sql && !node.firebirdProcedureCall &&
        node.sqlServerOperation != SqlServerScalarOperator::XmlModify &&
        node.expression.end > node.expression.begin) {
      const auto text = asciiUpper(
          source.substr(node.expression.begin,
                        std::min<std::size_t>(16, node.expression.end -
                                                      node.expression.begin)));
      if (nativeFirebird && text.rfind("SET", 0) == 0) {
        // A procedural branch may replace the attachment's settings.
        names.firebirdDecFloat = {};
        names.firebirdTimeZone.reset();
        continue;
      }
      for (const auto *barrier :
           {"CREATE", "ALTER", "DROP", "TRUNCATE", "SET ", "USE ", "EXECUTE"})
        if (text.rfind(barrier, 0) == 0)
          stableCatalog = false;
    }
  const auto *anchorCatalog = mariaDb ? (catalog && catalog->current() ? catalog : nullptr) :
                                        (stableCatalog ? catalog : nullptr);
  if (!stableCatalog)
    catalog = nullptr;
  std::size_t loweredBytes = 0, scopeVisits = 0;
  auto charge = [&](std::size_t bytes, SourceRange origin) {
    constexpr std::size_t maxBytes = 16 * 1024 * 1024;
    if (bytes > maxBytes - loweredBytes) {
      report(
          {DiagnosticCode::ResourceLimit, origin,
           "routine lowering exceeds cumulative context/model byte budget"});
      return false;
    }
    loweredBytes += bytes;
    return true;
  };
  std::vector<std::shared_ptr<const SqlType>> symbolTypes(out.ast.symbols.size());
  std::map<ProceduralCursorId, std::shared_ptr<const TableDefinition>> cursorOutputs;
  std::map<std::vector<std::string>, std::shared_ptr<const TableDefinition>> anchorTables;
  std::set<std::size_t> reportedAnchorErrors;
  std::unordered_map<std::shared_ptr<const TableDefinition>, std::shared_ptr<const TableDefinition>> oracleRows;
  const auto oracleRowType = [&](std::shared_ptr<const TableDefinition> shape, SourceRange origin) {
    if (!shape || out.ast.dialect != Dialect::Oracle) return shape;
    if (const auto found = oracleRows.find(shape); found != oracleRows.end()) return found->second;
    const auto nonNull = [](const ColumnDefinition &column) {
      return column.nonNullKnown || (column.sqlType && column.sqlType->nullability == Nullability::NotNull);
    };
    if (std::none_of(shape->columns.begin(), shape->columns.end(), nonNull)) return shape;
    std::size_t bytes = sizeof(TableDefinition) + shape->columns.size() * sizeof(ColumnDefinition);
    for (const auto &column : shape->columns) bytes += column.name.size();
    if (!charge(bytes, origin)) throw CompilationAborted{};
    auto row = std::make_shared<TableDefinition>(*shape);
    for (auto &column : row->columns) {
      if (!nonNull(column)) continue;
      column.nonNullKnown = false;
      if (column.sqlType) {
        if (!charge(sizeof(SqlType), origin)) throw CompilationAborted{};
        auto type = *column.sqlType;
        type.nullability = Nullability::Nullable;
        column.sqlType = std::make_shared<const SqlType>(std::move(type));
      }
    }
    return oracleRows.emplace(std::move(shape), std::move(row)).first->second;
  };
  const auto anchorTable = [&](const std::vector<std::string> &owner, SourceRange origin) {
    auto [entry, inserted] = anchorTables.try_emplace(owner);
    if (inserted && anchorCatalog) {
      if (auto table = anchorCatalog->findTable(names, owner)) {
        std::size_t bytes = sizeof(TableDefinition) + table->columns.size() * sizeof(ColumnDefinition);
        for (const auto &column : table->columns) bytes += column.name.size();
        if (!charge(bytes, origin)) throw CompilationAborted{};
        entry->second = std::make_shared<const TableDefinition>(std::move(*table));
      }
    }
    return entry->second;
  };
  const auto anchorDiagnostic = [&](Diagnostic warning) {
    if (!mariaDb) report(std::move(warning));
    else if (out.runtimeDiagnostics.size() < std::max<std::size_t>(1, opts.limits.diagnostics))
      out.runtimeDiagnostics.push_back(std::move(warning));
  };
  const auto anchoredType = [&](const BasicTypeSpec<std::vector<std::string>> &syntax, ProceduralSymbolId sourceId,
                                const std::vector<std::string> &sourceFields = {}) {
    SqlType result;
    std::shared_ptr<const TableDefinition> record;
    if (sourceId) {
      if (symbolTypes[sourceId]) result = *symbolTypes[sourceId];
      const auto found = out.records.find(sourceId);
      if (found != out.records.end()) record = found->second;
      if (!sourceFields.empty()) {
        const auto field = findProceduralRecordField(record, sourceFields.begin(), sourceFields.end());
        result = field.column && field.column->sqlType ? *field.column->sqlType : SqlType{};
        record = field.nested;
        if (field.missing && !completionAt && reportedAnchorErrors.insert(syntax.origin.begin).second)
          report({DiagnosticCode::UnknownColumn, syntax.origin,
                  "record field not found in %TYPE reference: " + sourceFields.back()});
      }
    } else if (syntax.anchor == TypeAnchor::RowType) {
      record = oracleRowType(anchorTable(syntax.name, syntax.origin), syntax.origin);
      result.opaqueName = syntax.name;
      if (mariaDb && !record && !completionAt && anchorCatalog && anchorCatalog->tableLookupComplete(names, syntax.name))
        anchorDiagnostic({DiagnosticCode::UnknownTable, syntax.origin,
                          "table or view not found for ROW TYPE OF: " + syntax.name.back()});
    } else if (syntax.name.size() > 1) {
      const auto owner = std::vector<std::string>(syntax.name.begin(), syntax.name.end() - 1);
      if (const auto table = anchorTable(owner, syntax.origin)) {
        const auto &columnName = syntax.name.back();
        const auto field = std::find_if(table->columns.begin(), table->columns.end(), [&](const auto &column) {
          return mariaDb ? asciiUpper(column.name) == asciiUpper(columnName) :
                           anchorCatalog->columnNameEquals(column.name, columnName);
        });
        if (field != table->columns.end() && field->sqlType) result = *field->sqlType;
        else if (field == table->columns.end() && table->complete && !completionAt)
          anchorDiagnostic({DiagnosticCode::UnknownColumn, syntax.origin,
              std::string(mariaDb ? "column not found in TYPE OF reference: " : "column not found in %TYPE reference: ") + columnName});
      } else if (mariaDb && !completionAt && anchorCatalog && anchorCatalog->tableLookupComplete(names, owner))
        anchorDiagnostic({DiagnosticCode::UnknownTable, syntax.origin,
                          "table or view not found for TYPE OF: " + owner.back()});
    }
    if (out.ast.dialect != Dialect::Oracle || !sourceId || syntax.anchor != TypeAnchor::Type)
      result.nullability = Nullability::Unknown;
    if (syntax.arrayDimensions && !result.arrayDimensions) result.arrayDimensions = syntax.arrayDimensions;
    return std::make_pair(std::move(result), std::move(record));
  };
  std::vector<std::shared_ptr<OracleCollectionBinding>> collectionTypes(out.ast.oracleCollectionTypes.size());
  // Record and collection declarations can reference one another's earlier
  // types. Allocate the descriptors before resolving any records so later
  // symbol scopes receive only complete, shared shape information.
  for (OracleCollectionTypeId id = 1; id < collectionTypes.size(); ++id) {
    if (!charge(sizeof(OracleCollectionBinding), out.ast.oracleCollectionTypes[id].origin))
      throw CompilationAborted{};
    collectionTypes[id] = std::make_shared<OracleCollectionBinding>();
  }
  std::vector<std::shared_ptr<const TableDefinition>> oracleRecordShapes(out.ast.oracleRecordTypes.size());
  std::set<std::uint32_t> nonNullFieldDefaults;
  const auto recordShape = [&](auto &&self, OracleRecordTypeId id,
                               std::size_t depth = 0) -> std::shared_ptr<const TableDefinition> {
    if (depth > opts.limits.nesting) {
      report({DiagnosticCode::ResourceLimit, out.ast.oracleRecordTypes[id].origin,
              "nested PL/SQL record type exceeds the scope depth limit"});
      throw CompilationAborted{};
    }
    auto &existing = oracleRecordShapes.at(id);
    if (existing) return existing;
    const auto &definition = out.ast.oracleRecordTypes.at(id);
    std::size_t bytes = sizeof(TableDefinition) + definition.name.size() +
        definition.fields.size() * (sizeof(ColumnDefinition) + sizeof(SqlType));
    TableDefinition shape;
    shape.name = definition.name;
    shape.columns.reserve(definition.fields.size());
    TableDefinition::NestedRecords nested;
    for (const auto &field : definition.fields) {
      if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
      SqlType type;
      if (field.type.anchor == TypeAnchor::None)
        type = resolveDeclaredType(field.type, Dialect::Oracle, TypeUse::Declaration).type;
      else if (!field.typeCursor) {
        auto anchor = anchoredType(field.type, field.typeSource, field.typeSourceFields);
        type = std::move(anchor.first);
        if (anchor.second || field.type.anchor == TypeAnchor::RowType)
          nested.emplace(field.name, std::move(anchor.second));
        if (!field.typeSource && catalog && catalog->current() && !completionAt) {
          auto owner = field.type.name;
          if (field.type.anchor == TypeAnchor::Type && !owner.empty()) owner.pop_back();
          if (!owner.empty() && !anchorTable(owner, field.type.origin) && catalog->tableLookupComplete(names, owner))
            report({DiagnosticCode::UnknownTable, field.type.origin,
                    "table or view not found in record field type: " + owner.back()});
        }
      }
      if (field.recordType)
        nested[field.name] = self(self, field.recordType, depth + 1);
      else if (field.typeCursor) {
        const auto result = cursorOutputs.find(field.typeCursor);
        nested.emplace(field.name, result == cursorOutputs.end() ? nullptr : result->second);
      }
      const bool notNull = field.notNull || type.nullability == Nullability::NotNull;
      if (notNull) {
        if (field.initializer) nonNullFieldDefaults.insert(field.initializer);
        else if (!field.catalogDefault && !completionAt && reportedAnchorErrors.insert(field.type.origin.begin).second)
          report({DiagnosticCode::InvalidQueryShape, field.type.origin,
                  "a NOT NULL record field requires an initializer"});
      }
      type.nullability = notNull ? Nullability::NotNull : Nullability::Nullable;
      const auto category = valueCategory(type);
      bytes += field.name.size() + typeSyntaxBytes(field.type);
      auto collection = field.collectionType ? std::shared_ptr<const OracleCollectionBinding>{collectionTypes.at(field.collectionType)}
                                             : oracleSystemCollection(type.opaqueName);
      shape.columns.push_back({field.name, category, std::make_shared<const SqlType>(std::move(type)), notNull});
      shape.columns.back().oracleCollection = std::move(collection);
    }
    if (!charge(bytes, definition.origin)) throw CompilationAborted{};
    if (!nested.empty())
      shape.nestedRecords = std::make_shared<const TableDefinition::NestedRecords>(std::move(nested));
    existing = std::make_shared<const TableDefinition>(std::move(shape));
    return existing;
  };
  const auto oracleRefShape = [&](OracleRefCursorTypeId id) -> const OracleRefCursorType & {
    return out.ast.oracleRefCursorTypes[out.ast.oracleRefCursorTypes[id].shape];
  };
  const auto refRowShape = [&](OracleRefCursorTypeId id) -> std::shared_ptr<const TableDefinition> {
    const auto &shape = oracleRefShape(id);
    if (!shape.result) return {};
    if (shape.resultCursor) {
      const auto result = cursorOutputs.find(shape.resultCursor);
      return result == cursorOutputs.end() ? nullptr : result->second;
    }
    if (shape.resultRecord) return recordShape(recordShape, shape.resultRecord);
    if (shape.result->anchor != TypeAnchor::None) return anchoredType(*shape.result, shape.resultSymbol).second;
    return {};
  };
  const bool postgresTypes = catalog &&
      hasFeatureGrammar({out.ast.dialect, opts.extension}, SqlFeature::PostgresUserTypes);
  const auto postgresRecord = [&](const SqlType &type) -> std::shared_ptr<const TableDefinition> {
    if (!postgresTypes || type.arrayDimensions || type.opaqueName.empty()) return {};
    const auto declaration = catalog->findPostgresType(names, type.opaqueName);
    return declaration && declaration->postgresType ? declaration->postgresType->composite : nullptr;
  };
  std::unordered_map<std::shared_ptr<const TableDefinition>, std::shared_ptr<const TableDefinition>> boundPgRecords;
  std::unordered_set<const TableDefinition *> bindingPgRecords;
  const auto bindPgRecords = [&](auto &&self, std::shared_ptr<const TableDefinition> record,
                                 SourceRange origin, std::size_t depth) -> std::shared_ptr<const TableDefinition> {
    if (!record || record->nestedRecords) return record;
    if (const auto existing = boundPgRecords.find(record); existing != boundPgRecords.end())
      return existing->second;
    if (depth >= std::min<std::size_t>(64, opts.limits.nesting) ||
        !bindingPgRecords.insert(record.get()).second) return {};
    TableDefinition::NestedRecords nested;
    std::size_t bytes = sizeof(TableDefinition) + record->columns.size() * sizeof(ColumnDefinition);
    for (const auto &field : record->columns) {
      if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
      bytes += field.name.size();
      if (!field.sqlType) continue;
      if (auto child = postgresRecord(*field.sqlType)) {
        bytes += sizeof(TableDefinition::NestedRecords::value_type) + field.name.size();
        nested.emplace(field.name, self(self, std::move(child), origin, depth + 1));
      }
    }
    bindingPgRecords.erase(record.get());
    auto shape = record;
    if (!nested.empty()) {
      if (!charge(bytes, origin)) throw CompilationAborted{};
      auto expanded = std::make_shared<TableDefinition>(*record);
      expanded->nestedRecords = std::make_shared<const TableDefinition::NestedRecords>(std::move(nested));
      shape = std::move(expanded);
    }
    boundPgRecords.emplace(std::move(record), shape);
    return shape;
  };
  std::map<const MariaDbRowType *, std::shared_ptr<const TableDefinition>> mariaDbRowShapes;
  const auto mariaDbRowShape = [&](const MariaDbRowType &row) {
    auto [entry, inserted] = mariaDbRowShapes.try_emplace(&row);
    if (!inserted) return entry->second;
    std::size_t bytes = sizeof(TableDefinition) + row.fields.size() * (sizeof(ColumnDefinition) + sizeof(SqlType));
    for (const auto &field : row.fields) bytes += field.name.size() + field.characterSet.size() + field.collation.size();
    if (!charge(bytes, row.origin)) throw CompilationAborted{};
    auto shape = std::make_shared<TableDefinition>();
    shape->columns.reserve(row.fields.size());
    for (const auto &field : row.fields) {
      if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
      auto type = resolveDeclaredType(field.type, Dialect::MariaDB, TypeUse::Declaration).type;
      if (!field.characterSet.empty()) type.characterSet = {field.characterSet};
      if (!field.collation.empty()) type.collation = {field.collation};
      type.nullability = Nullability::Nullable;
      shape->columns.push_back({field.name, valueCategory(type), std::make_shared<const SqlType>(std::move(type))});
    }
    entry->second = std::move(shape);
    return entry->second;
  };
  std::vector<bool> mariaDbAnchoredRows(mariaDb ? out.ast.symbols.size() : 0);
  std::vector<bool> rangeIterands;
  struct CollectionSourceUse {
    const ProceduralAstNode *loop;
    const ForIterationControl *control;
  };
  std::unordered_map<std::uint32_t, CollectionSourceUse> collectionSources;
  if (out.ast.dialect == Dialect::Oracle) {
    if (!completionAt) rangeIterands.resize(out.ast.symbols.size());
    for (const auto &node : out.ast.nodes) {
      for (const auto &control : node.iterationControls) {
        if (!forCollectionClause(control.kind).empty())
          collectionSources.emplace(control.first, CollectionSourceUse{&node, &control});
        else if (!rangeIterands.empty() && control.kind == ForIterationKind::Range)
          rangeIterands.at(node.target) = true;
      }
    }
  }
  const auto bindType = [&](ProceduralSymbol &symbol) {
    const auto &syntax = symbol.type;
    std::shared_ptr<const TableDefinition> record;
    SqlType type;
    if (symbol.mariaDbRowType) {
      type.opaqueName = syntax.name;
      record = mariaDbRowShape(*symbol.mariaDbRowType);
    } else if (symbol.typeCursor || symbol.oracleCursorRowType) {
      type.opaqueName = syntax.name;
    } else if (symbol.oracleRecordType) {
      type.opaqueName = syntax.name;
      record = recordShape(recordShape, symbol.oracleRecordType);
    } else if (symbol.oracleCollectionType && syntax.anchor == TypeAnchor::None) {
      type.opaqueName = syntax.name;
    } else if (syntax.anchor != TypeAnchor::None) {
      auto resolved = anchoredType(syntax, symbol.typeSource, symbol.typeSourceFields);
      type = std::move(resolved.first);
      record = std::move(resolved.second);
    } else {
      const bool nativeTypes = out.ast.extension == SqlExtension::MariaDbOracle ||
          out.ast.extension == SqlExtension::EdbAdvancedServer;
      const auto profile = DialectProfile{out.ast.dialect, nativeTypes ? out.ast.extension : SqlExtension::None};
      const auto resolved = resolveDeclaredType(syntax, profile,
          symbol.kind == SymbolKind::Parameter ? TypeUse::Signature : TypeUse::Declaration);
      if (!resolved.error.empty()) {
        report({DiagnosticCode::InvalidQueryShape, symbol.origin, resolved.error});
        return;
      }
      type = resolved.type;
      if (isPostgresTriggerRow(out.ast, symbol) || damengRow(symbol.id) || isMySqlTriggerRow(out.ast, symbol.id) ||
          (firebirdTrigger && (symbol.id == firebirdTrigger->oldRow || symbol.id == firebirdTrigger->newRow)))
        record = triggerRows;
    }
    if (postgresTypes && !type.arrayDimensions) {
      if (!record) record = postgresRecord(type);
      if (record) {
        symbol.record = true;
        record = bindPgRecords(bindPgRecords, std::move(record), symbol.origin, 0);
      }
    }
    if (mariaDb && symbol.record)
      mariaDbAnchoredRows[symbol.id] = syntax.anchor == TypeAnchor::RowType ||
          (symbol.typeSource && mariaDbAnchoredRows[symbol.typeSource]);
    if (out.ast.dialect == Dialect::Oracle && symbol.kind == SymbolKind::Variable) {
      if (symbol.oracleNotNull) type.nullability = Nullability::NotNull;
      if (type.nullability == Nullability::NotNull && symbol.initializer.begin == symbol.initializer.end &&
          !completionAt && reportedAnchorErrors.insert(syntax.origin.begin).second)
        report({DiagnosticCode::InvalidQueryShape, syntax.origin, "a NOT NULL variable requires an initializer"});
    }
    if (!rangeIterands.empty() && rangeIterands.at(symbol.id) &&
        (type.arrayDimensions || syntax.anchor == TypeAnchor::RowType || record ||
         (type.family != TypeFamily::Unknown && !oracleIterationNumeric(valueCategory(type)))))
      report({DiagnosticCode::InvalidQueryShape, syntax.origin, "Oracle range iterand must have a numeric type"});
    symbolTypes[symbol.id] = std::make_shared<const SqlType>(std::move(type));
    if (symbol.record) out.records.insert_or_assign(symbol.id, std::move(record));
  };
  for (std::size_t i = 1; i < out.ast.symbols.size(); ++i) {
    if ((i & 127u) == 0 && opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
    bindType(out.ast.symbols[i]);
  }
  const auto bindCollection = [&](OracleCollectionTypeId id) {
    const auto &syntax = out.ast.oracleCollectionTypes.at(id);
    const auto &owner = collectionTypes[id];
    auto &bound = *owner;
    bound.kind = syntax.index ? OracleCollectionKind::AssociativeArray :
        syntax.varrayLimit ? OracleCollectionKind::Varray : OracleCollectionKind::NestedTable;
    bound.elementRecord.reset();
    const auto binding = [&](const auto &type, auto source, const auto &fields) {
      return type.anchor == TypeAnchor::None ? resolveDeclaredType(type, Dialect::Oracle).type :
                                              anchoredType(type, source, fields).first;
    };
    if (syntax.element.anchor == TypeAnchor::None) {
      bound.element = resolveDeclaredType(syntax.element, Dialect::Oracle).type;
    } else {
      auto [element, record] = anchoredType(syntax.element, syntax.elementSource, syntax.elementSourceFields);
      bound.element = std::move(element);
      bound.elementRecord = std::move(record);
    }
    if (syntax.elementRecord) bound.elementRecord = recordShape(recordShape, syntax.elementRecord);
    if (syntax.elementCursor) {
      const auto row = cursorOutputs.find(syntax.elementCursor);
      if (row != cursorOutputs.end()) bound.elementRecord = row->second;
    } else if (syntax.element.anchor == TypeAnchor::RowType && syntax.elementSource) {
      const auto rowType = out.ast.symbols[syntax.elementSource].oracleRefCursorType;
      if (rowType) bound.elementRecord = refRowShape(rowType);
    }
    bound.elementCollection = syntax.elementCollection ? collectionTypes.at(syntax.elementCollection)
                                                       : oracleSystemCollection(bound.element.opaqueName);
    bound.index = syntax.index ? binding(*syntax.index, syntax.indexSource, syntax.indexSourceFields) :
                                oracleCollectionIntegerIndex();
    if (syntax.index && syntax.index->anchor == TypeAnchor::None &&
        (syntax.index->name == std::vector<std::string>{"LONG"} ||
         syntax.index->name == std::vector<std::string>{"STRING"}))
      bound.index.family = TypeFamily::String;
    if (syntax.index && syntax.index->anchor != TypeAnchor::None && !completionAt) {
      const bool supportedString = bound.index.family == TypeFamily::VarCharacter &&
          !bound.index.nationalCharacter.value_or(false) && bound.index.flavor.empty();
      const bool supportedInteger = bound.index.family == TypeFamily::Integer && bound.index.bits == 32;
      if ((syntax.index->anchor != TypeAnchor::Type ||
           (bound.index.family != TypeFamily::Unknown && !supportedString && !supportedInteger)) &&
          reportedAnchorErrors.insert(syntax.index->origin.begin).second)
        report({DiagnosticCode::InvalidQueryShape, syntax.index->origin,
                "INDEX BY %TYPE must resolve to a supported string type or PL/SQL integer"});
    }
    if (syntax.index)
      collectionSignatures.at(id).oracleAssociativeIndex = std::shared_ptr<const SqlType>(owner, &bound.index);
    collectionSignatures.at(id).oracleResultCollection = owner;
  };
  for (OracleCollectionTypeId id = 1; id < out.ast.oracleCollectionTypes.size(); ++id) bindCollection(id);
  const auto collectionBinding = [&](const ProceduralSymbol &symbol) -> std::shared_ptr<const OracleCollectionBinding> {
    if (symbol.oracleCollectionType) return collectionTypes.at(symbol.oracleCollectionType);
    if (out.ast.dialect != Dialect::Oracle || out.ast.extension != SqlExtension::None) return {};
    const auto &typed = symbolTypes.at(symbol.id);
    if (typed && !typed->opaqueName.empty()) return oracleSystemCollection(typed->opaqueName);
    return oracleSystemCollection(symbol.type.name);
  };
  const auto collectionTypeOf = [&](const ModelExpression &value, ProceduralScopeId scope,
                                    std::size_t offset) -> OracleCollectionTypeId {
    if (value.oracleAssociativeConstructor) return value.oracleAssociativeConstructor;
    if (value.localSymbol && !value.localRecordMember && value.kind != ExprKind::OracleRecordField &&
        !value.oracleCollectionSubscript && !value.oracleCollectionMethod)
      return out.ast.symbols.at(value.localSymbol).oracleCollectionType;
    if (value.kind != ExprKind::Call || value.name.empty() || value.name.size() > 2) return 0;
    for (; scope; scope = out.ast.scopes.at(scope).parent) {
      const auto &block = out.ast.scopes.at(scope);
      if (value.name.size() == 2 && value.name.front() != block.label) continue;
      for (const auto id : block.oracleCollectionTypes) {
        const auto &type = out.ast.oracleCollectionTypes.at(id);
        if (type.name == value.name.back() && type.origin.end <= offset) return id;
      }
      if (value.name.size() == 2 ||
          std::any_of(block.symbols.begin(), block.symbols.end(), [&](auto symbol) {
            const auto &entry = out.ast.symbols.at(symbol);
            return entry.name == value.name.back() && routineSymbolVisible(entry, offset);
          }) ||
          std::any_of(block.oracleRecordTypes.begin(), block.oracleRecordTypes.end(), [&](auto id) {
            const auto &type = out.ast.oracleRecordTypes.at(id);
            return type.name == value.name.back() && type.origin.end <= offset;
          }))
        return 0;
    }
    return 0;
  };
  const auto oracleRecordField = [&](OracleRecordTypeId record, auto first, auto last) -> const OracleRecordField * {
    for (; record && first != last; ++first) {
      const auto &fields = out.ast.oracleRecordTypes.at(record).fields;
      const auto field = std::find_if(fields.begin(), fields.end(), [&](const auto &entry) {
        return entry.name == *first;
      });
      if (field == fields.end()) break;
      if (std::next(first) == last) return &*field;
      record = field->recordType;
    }
    return nullptr;
  };
  const auto forallCollection = [&](const ModelExpression &value, const SqlType &type)
      -> std::shared_ptr<const OracleCollectionBinding> {
    if (value.kind != ExprKind::Name || !value.localSymbol) return {};
    const auto &symbol = out.ast.symbols.at(value.localSymbol);
    if (value.localRecordMember) {
      const auto *field = oracleRecordField(symbol.oracleRecordType,
          value.name.end() - value.localRecordMembers, value.name.end());
      if (field && field->collectionType) return collectionTypes.at(field->collectionType);
      return oracleSystemCollection(type.opaqueName);
    }
    return collectionBinding(symbol);
  };
  const auto checkBulkTarget = [&](ProceduralScopeId scope, const ProceduralWriteTarget &target) {
    if (!target.symbol) return;
    const auto &symbol = out.ast.symbols.at(target.symbol);
    const auto check = [&](std::shared_ptr<const OracleCollectionBinding> collection, const SqlType *type,
                           bool nestedRecord = false) {
      if (!collection && type) collection = oracleSystemCollection(type->opaqueName);
      if (collection) {
        if (collection->index.family != TypeFamily::Unknown && collection->index.family != TypeFamily::Integer)
          report({DiagnosticCode::InvalidQueryShape, target.origin, "bulk SQL requires integer collection indices"});
      } else if (nestedRecord || (type && type->family != TypeFamily::Unknown)) {
        report({DiagnosticCode::InvalidQueryShape, target.origin, "BULK COLLECT INTO requires collection destinations"});
      }
    };
    auto collection = target.field ? nullptr : collectionBinding(symbol);
    const auto *type = target.field ? nullptr : symbolTypes.at(symbol.id).get();
    auto recordType = target.field ? OracleRecordTypeId{} : symbol.oracleRecordType;
    std::shared_ptr<const SqlType> fieldType;
    if (target.field) {
      std::vector<std::string> path{*target.field};
      path.insert(path.end(), target.fieldPath.begin(), target.fieldPath.end());
      if (const auto *field = oracleRecordField(symbol.oracleRecordType, path.begin(), path.end())) {
        recordType = field->recordType;
        if (field->collectionType) collection = collectionTypes.at(field->collectionType);
      }
      if (!collection && !recordType) {
        if (const auto record = proceduralRecordType(out, scope, symbol.id)) {
          const auto field = findProceduralRecordField(record, path.begin(), path.end());
          if (field.column) fieldType = field.column->sqlType;
          type = fieldType.get();
        }
      }
    }
    if (recordType) {
      // Oracle can distribute output across the collection fields of a record.
      const auto record = recordShape(recordShape, recordType);
      const auto &fields = out.ast.oracleRecordTypes.at(recordType).fields;
      for (std::size_t i = 0; i < fields.size(); ++i)
        check(collectionTypes.at(fields[i].collectionType), record->columns.at(i).sqlType.get(),
              fields[i].recordType != 0);
    } else {
      check(std::move(collection), type);
    }
  };
  struct OracleOutputBinding {
    const ModelExpression *value = nullptr;
    const SqlType *type = nullptr;
    SourceRange origin;
  };
  const auto checkOracleOutput = [&](ProceduralScopeId scope, const std::string &clause, bool bulk,
                                     std::size_t count, std::optional<std::size_t> expected,
                                     const auto &destination) {
    std::optional<std::size_t> width = count;
    SourceRange firstOrigin;
    for (std::size_t i = 0; i < count; ++i) {
      if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
      const auto bound = destination(i);
      if (!bound.value) return; // The destination already has a parse or binding diagnostic.
      const auto &value = *bound.value;
      const auto origin = bound.origin;
      if (!i) firstOrigin = origin;
      if (value.kind == ExprKind::Parameter && !value.localSymbol && !value.value.empty() && value.value.front() == ':')
        continue;
      if (!value.localSymbol || (value.kind != ExprKind::Name && value.kind != ExprKind::OracleRecordField &&
                                 !value.oracleCollectionSubscript)) {
        report({DiagnosticCode::InvalidQueryShape, origin, clause + " requires a writable PL/SQL destination"});
        return;
      }
      const auto &symbol = out.ast.symbols.at(value.localSymbol);
      if (!routineSymbolWritable({out.ast.dialect, out.ast.extension}, symbol)) {
        report({DiagnosticCode::InvalidQueryShape, origin, clause + " destination is read-only"});
        return;
      }

      ProceduralWriteTarget target{symbol.id, {}, origin, origin};
      auto collection = collectionBinding(symbol);
      auto record = symbol.record ? proceduralRecordType(out, scope, symbol.id) : nullptr;
      if (value.localRecordMember) {
        const auto first = value.name.end() - value.localRecordMembers;
        target.field = *first;
        target.fieldPath.assign(std::next(first), value.name.end());
        const auto *declared = oracleRecordField(symbol.oracleRecordType, first, value.name.end());
        collection = declared && declared->collectionType ? collectionTypes.at(declared->collectionType)
            : bound.type ? oracleSystemCollection(bound.type->opaqueName) : nullptr;
        record = record ? findProceduralRecordField(record, first, value.name.end()).nested : nullptr;
      }
      const bool postfixField = value.kind == ExprKind::OracleRecordField;
      if (postfixField) {
        const auto field = findProceduralRecordField(value.localRecord, value.name.begin(), value.name.end());
        record = field.nested;
        collection = field.column ? field.column->oracleCollection : nullptr;
      } else if (value.oracleCollectionSubscript) {
        record = value.oracleSubscriptReceiver->elementRecord;
        collection = value.oracleSubscriptReceiver->elementCollection;
      }
      if (bulk) {
        if ((postfixField || value.oracleCollectionSubscript) && !collection && !record) {
          report({DiagnosticCode::InvalidQueryShape, origin, "BULK COLLECT INTO requires a collection destination"});
          return;
        }
        if (!postfixField && !value.oracleCollectionSubscript) checkBulkTarget(scope, target);
        else {
          const auto check = [&](const std::shared_ptr<const OracleCollectionBinding> &field) {
            if (!field)
              report({DiagnosticCode::InvalidQueryShape, origin, "BULK COLLECT INTO requires collection destinations"});
            else if (field->index.family != TypeFamily::Unknown && field->index.family != TypeFamily::Integer)
              report({DiagnosticCode::InvalidQueryShape, origin, "bulk SQL requires integer collection indices"});
          };
          if (collection) check(collection);
          else
            for (const auto &field : record->columns) check(field.oracleCollection);
        }
        if (collection) record = collection->elementRecord;
      }
      if (record) {
        if (count != 1) {
          report({DiagnosticCode::InvalidQueryShape, origin, "a record must be the sole " + clause + " destination"});
          return;
        }
        width = record->complete ? std::optional<std::size_t>{record->columns.size()} : std::nullopt;
      }
    }
    if (width && expected && *width != *expected)
      report({DiagnosticCode::InvalidQueryShape, firstOrigin, clause + " output count does not match the destination"});
  };
  const auto checkBulkInputCollection = [&](const ModelExpression &value) {
    const auto &receiver = value.oracleSubscriptReceiver;
    if (receiver && receiver->index.family != TypeFamily::Unknown && receiver->index.family != TypeFamily::Integer)
      report({DiagnosticCode::InvalidQueryShape, value.origin, "bulk SQL requires integer collection indices"});
  };
  const auto checkDynamicForall = [&](ProceduralModelNode &dml, ProceduralSymbolId index) {
    auto &command = *dml.syntax.oracleDynamicSql;
    using Destination = OracleDynamicDestination;
    if (command.destination == Destination::SelectBulk)
      report({DiagnosticCode::InvalidQueryShape, dml.syntax.origin,
              "FORALL SELECT cannot use BULK COLLECT INTO"});
    bool bulkRead = false, invalidUse = false, unresolvedInput = false;
    const auto rejectOtherReads = [&](const ModelProgram &program, const ModelExpression *allowed) {
      for (const auto &query : program.queries)
        for (const auto &value : query.expressions) {
          if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
          if (&value == allowed || value.localSymbol != index) continue;
          invalidUse = true;
          report({DiagnosticCode::InvalidQueryShape, value.origin,
                  "dynamic FORALL index requires a simple collection subscript in USING"});
        }
    };
    rejectOtherReads(dml.code, nullptr);
    for (auto &binding : command.binds) {
      const auto id = std::get_if<std::uint32_t>(&binding.value);
      if (!id) continue;
      const auto &argument = out.model.nodes.at(*id);
      if (argument.code.roots.empty()) {
        unresolvedInput = true;
        continue;
      }
      const auto &query = argument.code.front();
      if (query.projections.size() != 1) continue;
      const auto *value = &query.expressions.at(query.projections.front().expression);
      while (value->kind == ExprKind::OracleRecordField)
        value = &query.expressions.at(value->operands.front());
      const ModelExpression *bound = nullptr;
      if (binding.directSubscriptSyntax && value->oracleCollectionSubscript) {
        const auto &subscript = query.expressions.at(value->operands.back());
        if (subscript.kind == ExprKind::Name && subscript.localSymbol == index) {
          bulkRead = true;
          bound = &subscript;
          binding.bulkIndex = index;
          checkBulkInputCollection(*value);
        }
      }
      rejectOtherReads(argument.code, bound);
    }
    if (!bulkRead && !invalidUse && !unresolvedInput)
      report({DiagnosticCode::InvalidQueryShape, dml.syntax.origin,
              "dynamic FORALL requires a collection subscript using its index in USING"});
  };
  const auto checkForall = [&](const ProceduralAstNode &statement) {
    const auto &bounds = *statement.oracleForall;
    for (const auto id : {bounds.collection, bounds.lower, bounds.upper}) {
      if (!id) continue;
      const auto &input = out.model.nodes.at(id);
      if (input.code.roots.empty()) continue;
      bool readsIndex = false;
      for (const auto &query : input.code.queries)
        for (const auto &expression : query.expressions)
          if (expression.localSymbol == statement.target) {
            readsIndex = true;
            report({DiagnosticCode::InvalidQueryShape, expression.origin,
                    "FORALL cannot read its own index in the bounds; qualify an outer variable"});
          }
      const auto &query = input.code.front();
      if (readsIndex || query.projections.size() != 1) continue;
      const auto &value = query.expressions.at(query.projections.front().expression);
      const auto &type = input.code.types.get(value.sqlType);
      if (id == bounds.collection) {
        const auto collection = forallCollection(value, type);
        if (value.kind != ExprKind::Name ||
            (!collection && (type.opaqueName.empty() || type.family != TypeFamily::Unknown))) {
          report({DiagnosticCode::InvalidQueryShape, value.origin, "FORALL requires a collection variable"});
        } else if (collection) {
          if (collection->index.family != TypeFamily::Unknown &&
              collection->index.family != TypeFamily::Integer)
            report({DiagnosticCode::InvalidQueryShape, value.origin, "FORALL requires integer collection indices"});
          else if (bounds.kind == OracleForallKind::Values &&
                   (collection->kind == OracleCollectionKind::Varray ||
                    (collection->element.family != TypeFamily::Unknown &&
                     (collection->element.family != TypeFamily::Integer || collection->element.bits != 32))))
            report({DiagnosticCode::InvalidQueryShape, value.origin,
                    "FORALL VALUES OF requires a nested table or associative array of PL/SQL integers"});
        }
      } else if (value.query || type.family == TypeFamily::Date || type.family == TypeFamily::Timestamp ||
                 type.family == TypeFamily::Time || type.family == TypeFamily::Interval ||
                 type.family == TypeFamily::Boolean || type.family == TypeFamily::Binary ||
                 type.family == TypeFamily::VarBinary || (value.localRecord && !value.localRecordMember) ||
                 forallCollection(value, type)) {
        report({DiagnosticCode::InvalidQueryShape, input.syntax.expression,
                "FORALL bounds must be convertible to a PL/SQL integer"});
      }
    }
    auto &dml = out.model.nodes.at(statement.children.front());
    if (dml.code.roots.empty()) return;
    if (dml.syntax.oracleDynamicSql) {
      checkDynamicForall(dml, statement.target);
      return;
    }
    const auto kind = dml.code.front().kind;
    if (kind != StatementKind::Insert && kind != StatementKind::Update && kind != StatementKind::Delete &&
        kind != StatementKind::Merge && (kind != StatementKind::Select || !dml.syntax.selectInto)) {
      report({DiagnosticCode::InvalidQueryShape, dml.syntax.expression,
              "FORALL requires a DML statement"});
      return;
    }
    bool bulkRead = false, invalidUse = false;
    std::vector<bool> indices;
    for (const auto &query : dml.code.queries) {
      indices.assign(query.expressions.size(), false);
      std::vector<bool> destinations(query.expressions.size());
      std::vector<bool> intermediateAccess(query.expressions.size());
      for (auto id = query.expressions.size(); id > 1;) {
        if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
        const auto &value = query.expressions[--id];
        if (value.kind == ExprKind::OracleNestedCollectionElement ||
            (value.kind == ExprKind::OracleRecordField && intermediateAccess[id]))
          intermediateAccess[value.operands.front()] = true;
      }
      auto work = query.returningInto;
      while (!work.empty()) {
        if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
        const auto id = work.back();
        work.pop_back();
        if (destinations[id]) continue;
        destinations[id] = true;
        const auto &value = query.expressions.at(id);
        if (value.localSymbol == statement.target) {
          indices[id] = true;
          invalidUse = true;
          report({DiagnosticCode::InvalidQueryShape, value.origin,
                  "FORALL bulk index cannot be used in a RETURNING INTO destination"});
        }
        work.insert(work.end(), value.operands.begin(), value.operands.end());
      }
      for (std::size_t access = 1; access < query.expressions.size(); ++access) {
        if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
        const auto &value = query.expressions[access];
        if (!value.oracleCollectionSubscript || intermediateAccess[access]) continue;
        const auto id = value.operands.back();
        const auto &index = query.expressions.at(id);
        if (index.kind != ExprKind::Name || index.localSymbol != statement.target || destinations[id]) continue;
        indices[id] = true;
        bulkRead = true;
        checkBulkInputCollection(value);
      }
      for (ExprId id = 1; id < query.expressions.size(); ++id) {
        const auto &value = query.expressions[id];
        if (value.localSymbol != statement.target || indices[id]) continue;
        invalidUse = true;
        report({DiagnosticCode::InvalidQueryShape, value.origin,
                "FORALL index may only be used as a direct collection subscript"});
      }
    }
    if (!bulkRead && !invalidUse)
      report({DiagnosticCode::InvalidQueryShape, dml.syntax.expression,
              "FORALL requires a collection subscript using its index in the DML statement"});
  };
  if (!completionAt)
    for (OracleRecordTypeId id = 1; id < out.ast.oracleRecordTypes.size(); ++id)
      recordShape(recordShape, id);
  if (out.ast.result.anchor != TypeAnchor::None)
    anchoredType(out.ast.result, out.ast.resultTypeSource);
  if (!completionAt && out.ast.oraclePackageBody)
    for (const auto &item : out.ast.oraclePackageBody->declarations)
      if (const auto *member = std::get_if<OraclePackageMember>(&item))
        if (member->function && member->result.anchor != TypeAnchor::None)
          anchoredType(member->result, member->resultTypeSource);
  std::map<ProceduralSymbolId, std::string> positional;
  if (out.ast.dialect == Dialect::PostgreSQL)
    forEachPostgresParameter(out.ast, [&](std::size_t ordinal, ProceduralSymbolId id) {
      positional.emplace(id, "$" + std::to_string(ordinal));
    });
  std::map<ProceduralSymbolId, std::vector<std::size_t>> recordWrites;
  const auto write = [&](ProceduralSymbolId id, std::size_t offset) {
    if (id && out.ast.symbols[id].record) recordWrites[id].push_back(offset);
  };
  for (const auto &node : out.ast.nodes) {
    if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
    if (node.arrayFor)
      for (const auto &target : node.arrayFor->targets)
        if (!target.field) write(target.symbol, node.origin.begin);
    if ((node.kind == ProceduralKind::Assign && !node.targetField) ||
        node.kind == ProceduralKind::QueryForSource)
      write(node.target, node.origin.begin);
    if (node.selectInto) {
      const auto &assignment = *node.selectInto;
      auto field = assignment.fields.begin();
      for (std::size_t i = 0; i < assignment.targets.size(); ++i) {
        if (field != assignment.fields.end() && field->target == i) ++field;
        else write(assignment.targets[i], assignment.origin.begin);
      }
    }
    if (node.postgresDynamicInto)
      for (const auto &target : node.postgresDynamicInto->targets)
        if (!target.field) write(target.symbol, target.origin.begin);
    if (node.kind == ProceduralKind::CursorFetch && node.cursor)
      for (const auto &target : node.cursor->destinations)
        if (!target.field) write(target.symbol, target.origin.begin);
  }
  for (auto &[id, positions] : recordWrites) std::sort(positions.begin(), positions.end());

  const auto activeLoop = [&](const ProceduralAstNode &node, std::size_t offset) {
    ProceduralScopeId loopScope = node.loopBodyScope;
    if (node.kind == ProceduralKind::IterationCollection && node.origin.begin < offset)
      loopScope = node.scope;
    else if (!node.target || (node.kind != ProceduralKind::QueryForSource &&
                             node.kind != ProceduralKind::ArrayForSource)) return false;
    if (!loopScope) return false;
    const auto &body = out.ast.scopes.at(loopScope).origin;
    return offset >= body.begin && (body.end <= body.begin || offset <= body.end);
  };
  const bool oracleIteratorCursorSupport = out.ast.dialect == Dialect::Oracle &&
      out.ast.extension == SqlExtension::None && opts.oracleAtLeast(21) &&
      (out.ast.cursors.size() > 1 || std::any_of(out.ast.symbols.begin(), out.ast.symbols.end(), oracleRefcursor));
  if (!completionAt && catalog && catalog->current())
    for (OracleRefCursorTypeId id = 1; id < out.ast.oracleRefCursorTypes.size(); ++id) {
      if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
      const auto &definition = out.ast.oracleRefCursorTypes[id];
      if (definition.shape != id || !definition.result || definition.result->anchor != TypeAnchor::RowType ||
          definition.resultSymbol || definition.resultCursor) continue;
      const auto &type = *definition.result;
      if (!anchorTable(type.name, type.origin) && catalog->tableLookupComplete(names, type.name))
        report({DiagnosticCode::UnknownTable, type.origin,
                "table or view not found in REF CURSOR return row: " + type.name.back()});
    }
  std::map<ProceduralCursorId, std::vector<ProceduralSymbolId>> cursorRecords;
  std::vector<std::size_t> knownRefRows;
  std::set<ProceduralCursorId> neededCursors;
  for (const auto &symbol : out.ast.symbols) {
    auto cursor = symbol.typeCursor;
    if (symbol.oracleCursorRowType) {
      cursor = oracleRefShape(symbol.oracleCursorRowType).resultCursor;
      if (!cursor) {
        out.records[symbol.id] = refRowShape(symbol.oracleCursorRowType);
        knownRefRows.push_back(symbol.id);
      }
    }
    if (!cursor) continue;
    cursorRecords[cursor].push_back(symbol.id);
    if (completionAt && routineSymbolVisible(symbol, *completionAt)) {
      const auto &block = out.ast.scopes[symbol.scope].origin;
      if (*completionAt >= block.begin && (block.end <= block.begin || *completionAt <= block.end))
        neededCursors.insert(cursor);
    }
  }
  // SQL describes cursor rows during node lowering. Record and collection
  // declarations may depend on that row directly, or through earlier anchors.
  // Index those dependencies once and refresh only declarations that use it.
  const auto firstRecord = out.ast.symbols.size();
  const auto firstCollection = firstRecord + out.ast.oracleRecordTypes.size();
  const auto bindings = firstCollection + out.ast.oracleCollectionTypes.size();
  std::vector<std::vector<std::size_t>> anchorUsers;
  std::vector<bool> scheduled;
  std::map<ProceduralCursorId, std::vector<std::size_t>> cursorTypeUsers;
  if (out.ast.dialect == Dialect::Oracle && (out.ast.cursors.size() > 1 || !knownRefRows.empty())) {
    if (!charge(bindings * (sizeof(std::vector<std::size_t>) + sizeof(std::size_t) + 1), out.ast.origin)) return;
    anchorUsers.resize(bindings);
    scheduled.resize(bindings);
    const auto dependsOn = [&](std::size_t owner, std::size_t source) {
      if (source && charge(sizeof(source), out.ast.origin))
        anchorUsers[source].push_back(owner);
    };
    const auto dependsOnCursor = [&](std::size_t owner, ProceduralCursorId cursor, SourceRange origin) {
      if (!cursor || !charge(sizeof(owner), origin)) return;
      cursorTypeUsers[cursor].push_back(owner);
      if (completionAt) neededCursors.insert(cursor);
    };
    for (const auto &symbol : out.ast.symbols) {
      dependsOn(symbol.id, symbol.typeSource);
      if (symbol.oracleRecordType) dependsOn(symbol.id, firstRecord + symbol.oracleRecordType);
      if (symbol.oracleCursorRowType) {
        const auto &result = oracleRefShape(symbol.oracleCursorRowType);
        if (result.resultRecord) dependsOn(symbol.id, firstRecord + result.resultRecord);
        if (!result.resultCursor) dependsOn(symbol.id, result.resultSymbol);
      }
    }
    for (OracleRecordTypeId id = 1; id < out.ast.oracleRecordTypes.size(); ++id) {
      for (const auto &field : out.ast.oracleRecordTypes[id].fields) {
        dependsOn(firstRecord + id, field.typeSource);
        if (field.recordType) dependsOn(firstRecord + id, firstRecord + field.recordType);
        dependsOnCursor(firstRecord + id, field.typeCursor, field.origin);
      }
    }
    for (OracleCollectionTypeId id = 1; id < out.ast.oracleCollectionTypes.size(); ++id) {
      const auto &collection = out.ast.oracleCollectionTypes[id];
      dependsOn(firstCollection + id, collection.elementSource);
      dependsOn(firstCollection + id, collection.indexSource);
      if (collection.elementRecord) dependsOn(firstCollection + id, firstRecord + collection.elementRecord);
      dependsOnCursor(firstCollection + id, collection.elementCursor, collection.element.origin);
      if (collection.element.anchor == TypeAnchor::RowType && collection.elementSource) {
        const auto rowType = out.ast.symbols[collection.elementSource].oracleRefCursorType;
        if (!rowType) continue;
        const auto &result = oracleRefShape(rowType);
        dependsOnCursor(firstCollection + id, result.resultCursor, collection.element.origin);
        if (result.resultRecord) dependsOn(firstCollection + id, firstRecord + result.resultRecord);
        if (!result.resultCursor) dependsOn(firstCollection + id, result.resultSymbol);
      }
    }
  }
  const auto anchorOrigin = [&](std::size_t id) {
    if (id < firstRecord) return out.ast.symbols[id].origin;
    if (id < firstCollection) return out.ast.oracleRecordTypes[id - firstRecord].origin;
    return out.ast.oracleCollectionTypes[id - firstCollection].origin;
  };
  const auto refreshAnchors = [&](const std::vector<std::size_t> &roots,
                                  const std::vector<ProceduralSymbolId> &rows) {
    if (anchorUsers.empty()) return;
    std::vector<std::size_t> pending;
    const auto enqueue = [&](std::size_t id) {
      if (!scheduled[id]) {
        scheduled[id] = true;
        pending.push_back(id);
      }
    };
    for (auto id : roots) enqueue(id);
    for (auto id : rows) enqueue(id);
    for (std::size_t i = 0; i < pending.size(); ++i) {
      if ((i & 127u) == 0 && opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
      for (auto user : anchorUsers[pending[i]]) enqueue(user);
    }
    std::sort(pending.begin(), pending.end(), [&](auto a, auto b) {
      return std::make_pair(anchorOrigin(a).begin, a) < std::make_pair(anchorOrigin(b).begin, b);
    });
    for (auto id : pending) {
      scheduled[id] = false;
      if (id >= firstCollection) {
        bindCollection(static_cast<OracleCollectionTypeId>(id - firstCollection));
      } else if (id >= firstRecord) {
        const auto record = static_cast<OracleRecordTypeId>(id - firstRecord);
        oracleRecordShapes[record].reset();
        recordShape(recordShape, record);
      } else {
        auto &symbol = out.ast.symbols[id];
        if (symbol.oracleCursorRowType) {
          if (!oracleRefShape(symbol.oracleCursorRowType).resultCursor)
            out.records[symbol.id] = refRowShape(symbol.oracleCursorRowType);
        } else if (!symbol.typeCursor) {
          bindType(symbol);
        }
      }
    }
  };
  if (!knownRefRows.empty()) refreshAnchors(knownRefRows, {});
  bool completingAssociativeCursor = false;
  if (completionAt && (out.ast.dialect == Dialect::Oracle || out.ast.dialect == Dialect::PostgreSQL)) {
    for (const auto &node : out.ast.nodes) {
      if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
      if (node.cursor && node.cursor->cursor && activeLoop(node, *completionAt))
        neededCursors.insert(node.cursor->cursor);
      if (oracleIteratorCursorSupport && node.expression.begin <= *completionAt && *completionAt < node.expression.end)
        completingAssociativeCursor |= containsOracleIteratorClause(
            std::string_view(source).substr(node.expression.begin, node.expression.end - node.expression.begin));
    }
    if (completingAssociativeCursor)
      for (const auto &cursor : out.ast.cursors) {
        if (!cursor.id || cursor.origin.end > *completionAt) continue;
        const auto &scope = out.ast.scopes.at(cursor.scope).origin;
        if (*completionAt >= scope.begin && (scope.end <= scope.begin || *completionAt <= scope.end))
          neededCursors.insert(cursor.id);
      }
  }
  std::vector<std::pair<std::size_t, std::shared_ptr<const NameResolutionContext::LocalTables>>> tableScopes;
  if (out.ast.dialect == Dialect::SQLServer) {
    names.dialect = Dialect::SQLServer;
    if (!out.ast.anonymousBlock) {
      names.sqlServerTables.reset();
      names.sqlServerTablesComplete = true;
      names.sqlServerScalars.reset();
      // The routine's own binder handles undeclared variables.
      names.sqlServerScalarsComplete = false;
    }
    names.sqlServerScalarCaseSensitive = opts.sqlServerCaseSensitiveIdentifiers;

    auto locals = names;
    const auto tableBinding = [&](ProceduralSymbol &symbol, bool parameter) {
      if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
      const auto &syntax = symbol.type;
      if (!symbol.sqlServerReadOnly &&
          resolveDeclaredType(syntax, Dialect::SQLServer).type.family != TypeFamily::Unknown) return;
      const auto declaration = catalog ? catalog->findSqlServerType(names, syntax.name) : std::nullopt;
      const auto declaredType = declaration ? declaration->sqlServerTableType : nullptr;
      if (parameter && !completionAt) {
        if (declaration && symbol.sqlServerReadOnly && !declaredType)
          report({DiagnosticCode::InvalidQueryShape, syntax.origin, "READONLY requires a SQL Server table type"});
        if (declaredType && !symbol.sqlServerReadOnly)
          report({DiagnosticCode::InvalidQueryShape, syntax.origin, "a table-valued parameter requires READONLY"});
      }
      if (!declaredType && !symbol.sqlServerReadOnly) return;
      if (!parameter && !completionAt && symbol.initializer.end > symbol.initializer.begin)
        report({DiagnosticCode::InvalidQueryShape, symbol.initializer, "a table variable cannot have a scalar initializer"});
      symbol.sqlServerTableVariable = true;
      symbol.sqlServerDeclaredTableType = declaredType;
      auto &modelSymbol = out.model.syntax.symbols[symbol.id];
      modelSymbol.sqlServerTableVariable = true;
      modelSymbol.sqlServerDeclaredTableType = declaredType;
      std::shared_ptr<const TableDefinition> definition = declaredType;
      if (!definition) {
        auto unknown = std::make_shared<TableDefinition>();
        unknown->complete = unknown->arityKnown = false;
        definition = std::move(unknown);
      }
      if (auto issue = declareSqlServerLocalTable(locals,
          {std::move(definition), symbol.origin, declaredType, parameter, "@" + symbol.name}))
        if (!completionAt) report(std::move(*issue));
    };
    for (const auto id : out.ast.parameters)
      tableBinding(out.ast.symbols.at(id), true);
    if (locals.sqlServerTables) tableScopes.emplace_back(0, locals.sqlServerTables);
    std::vector<const ProceduralAstNode *> declarations;
    for (const auto &node : out.ast.nodes)
      if ((node.kind == ProceduralKind::SqlServerTableDeclaration || node.kind == ProceduralKind::Declare) &&
          (!completionAt || node.origin.end <= *completionAt))
        declarations.push_back(&node);
    std::sort(declarations.begin(), declarations.end(),
        [](const auto *a, const auto *b) { return a->origin.begin < b->origin.begin; });
    for (const auto *node : declarations) {
      const auto prior = locals.sqlServerTables;
      if (node->kind == ProceduralKind::Declare) {
        tableBinding(out.ast.symbols.at(node->target), false);
      } else {
        const auto range = node->expression;
        if (!charge(range.end - range.begin, range)) return;
        const auto table = compile(Dialect::SQLServer, source.substr(range.begin, range.end - range.begin), opts);
        if (table->ok() && !table->model.roots.empty())
          if (auto issue = declareSqlServerLocalTable(locals, table->model.front()))
            if (!completionAt) {
              issue->range = range;
              report(std::move(*issue));
            }
      }
      if (prior != locals.sqlServerTables) tableScopes.emplace_back(node->origin.end, locals.sqlServerTables);
    }
    out.sqlServerLocalTables = locals.sqlServerTables;
  }
  std::map<ProceduralCursorId, std::size_t> cursorWidths;
  const auto oracleRefWidth = [&](ProceduralSymbolId symbol) -> std::optional<std::size_t> {
    if (!symbol) return {};
    const auto id = out.ast.symbols[symbol].oracleRefCursorType;
    if (!id) return {};
    const auto &shape = oracleRefShape(id);
    if (shape.resultCursor) {
      const auto found = cursorWidths.find(shape.resultCursor);
      if (found != cursorWidths.end()) return found->second;
    } else if (const auto record = refRowShape(id); record && record->complete) {
      return record->columns.size();
    }
    return {};
  };
  std::map<ProceduralCursorId, std::shared_ptr<const std::vector<RoutineFormalParameter>>> iteratorCursorFormals;
  const auto oracleIteratorCursorContext = [&](ProceduralScopeId scope, std::size_t offset) {
    auto bindings = std::make_shared<std::vector<OracleIteratorCursorBinding>>();
    std::set<std::string> namesSeen, labelsSeen;
    for (; scope; scope = out.ast.scopes.at(scope).parent) {
      const auto &block = out.ast.scopes.at(scope);
      const bool qualified = !block.label.empty() && labelsSeen.insert(block.label).second;
      const auto add = [&](const std::string &name, OracleIteratorCursorBinding binding) {
        if (!charge(sizeof(binding) + name.size() + block.label.size(), block.origin)) throw CompilationAborted{};
        if (qualified) {
          binding.name = {block.label, name};
          bindings->push_back(binding);
        }
        if (namesSeen.insert(name).second) {
          binding.name = {name};
          bindings->push_back(std::move(binding));
        }
      };
      for (const auto id : block.cursors) {
        if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
        const auto &cursor = out.ast.cursors.at(id);
        if (cursor.origin.end > offset) continue;
        auto &formals = iteratorCursorFormals[id];
        if (!formals) {
          auto list = std::make_shared<std::vector<RoutineFormalParameter>>();
          for (const auto &parameter : cursor.parameters) {
            const auto &symbol = out.ast.symbols.at(parameter.symbol);
            list->push_back({symbol.name, parameter.initializer != 0});
          }
          formals = std::move(list);
        }
        const auto row = cursorOutputs.find(id);
        add(cursor.name, {{}, id, 0, false, row == cursorOutputs.end() ? nullptr : row->second, formals});
      }
      for (const auto id : block.symbols) {
        if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
        const auto &symbol = out.ast.symbols.at(id);
        if (!routineSymbolVisible(symbol, offset)) continue;
        if (!oracleRefcursor(symbol)) {
          namesSeen.insert(symbol.name);
          continue;
        }
        const auto type = symbol.oracleRefCursorType;
        bool weak = true;
        OracleRecordTypeId recordType = 0;
        std::shared_ptr<const TableDefinition> row;
        if (type) {
          const auto &shape = oracleRefShape(type);
          weak = !shape.result;
          recordType = shape.resultRecord;
          row = refRowShape(type);
          if (shape.resultCursor) {
            const auto result = cursorOutputs.find(shape.resultCursor);
            if (result != cursorOutputs.end()) row = result->second;
          }
        }
        add(symbol.name, {{}, 0, id, weak, std::move(row), {}, recordType});
      }
    }
    return bindings;
  };
  std::set<ProceduralCursorId> forUpdate;
  const auto checkCursorFields = [&](const TableDefinition &output, SourceRange origin) {
    if (completionAt || out.ast.dialect != Dialect::Oracle) return;
    std::set<std::string> names;
    for (const auto &column : output.columns)
      if (!column.name.empty() && !names.insert(column.name).second)
        report({DiagnosticCode::DuplicateAlias, origin,
                "cursor SELECT requires distinct field names: " + column.name});
  };
  const auto bindOracleCursorIterand = [&](const ProceduralAstNode &node,
                                            const std::shared_ptr<const TableDefinition> &output) {
    if (!output || !node.target) return true;
    const bool explicitType = node.oracleCursorIteration->explicitIterandType;
    const auto target = proceduralRecordType(out, node.loopBodyScope, node.target);
    if (target && !completionAt) {
      if (target->arityKnown && output->arityKnown && target->columns.size() != output->columns.size())
        report({DiagnosticCode::InvalidQueryShape, node.origin,
                "cursor row width does not match the Oracle iterand record"});
      else for (std::size_t i = 0; i < std::min(target->columns.size(), output->columns.size()); ++i) {
        const auto &expected = target->columns[i];
        const auto &actual = output->columns[i];
        if (!explicitType && !expected.name.empty() && !actual.name.empty() && expected.name != actual.name) {
          report({DiagnosticCode::InvalidQueryShape, node.origin,
                  "implicit Oracle iterand field names must match across cursor sources"});
          break;
        }
        if (actual.type != ValueType::Unknown && actual.type != ValueType::Null &&
            expected.type != ValueType::Unknown && expected.type != ValueType::Null && actual.type != expected.type &&
            !(oracleIterationNumeric(actual.type) && oracleIterationNumeric(expected.type))) {
          report({DiagnosticCode::InvalidQueryShape, node.origin,
                  "cursor column type is incompatible with the Oracle iterand record"});
          break;
        }
      }
    }
    if (!target && !explicitType) {
      checkCursorFields(*output, node.origin);
      auto bytes = sizeof(TableDefinition) + output->columns.size() * sizeof(ColumnDefinition);
      for (const auto &column : output->columns) bytes += column.name.size();
      if (!charge(bytes, node.origin)) return false;
      out.queryLoopRecords.emplace(node.loopBodyScope, std::make_pair(node.target, output));
    }
    return true;
  };
  const auto dynamicIteratorDiagnostic = [&](DiagnosticCode code, SourceRange span, std::string message) {
    if (!completionAt && out.runtimeDiagnostics.size() < opts.limits.diagnostics)
      out.runtimeDiagnostics.push_back({code, span, std::move(message)});
  };
  struct StableScope {
    std::size_t declarationsEnd = 0;
    ProceduralScopeId owner = 0;
    std::shared_ptr<const LocalBindingScope> bindings;
  };
  std::vector<StableScope> stableScopes;
  std::map<std::uint32_t, ProceduralSymbolId> cursorArgumentIterands;
  for (const auto &node : out.ast.nodes)
    if (node.oracleCursorIteration && node.cursor && node.target)
      for (const auto &argument : node.cursor->arguments)
        cursorArgumentIterands.emplace(argument.expression, node.target);
  const auto definesLoopRecord = [](const ProceduralAstNode &node) {
    return node.target && node.loopBodyScope && (node.kind == ProceduralKind::QueryForSource ||
                                                 node.kind == ProceduralKind::ArrayForSource);
  };
  // Cursor-derived and loop-derived shapes become available while lowering
  // statements. Declared records already have their final field definitions.
  if (!completionAt && cursorRecords.empty() && cursorTypeUsers.empty() && collectionSources.empty() &&
      std::none_of(out.ast.nodes.begin(), out.ast.nodes.end(), definesLoopRecord)) {
    if (!charge(out.ast.scopes.size() * sizeof(StableScope), out.ast.origin)) return;
    stableScopes.resize(out.ast.scopes.size());
    for (const auto &symbol : out.ast.symbols)
      if (symbol.kind == SymbolKind::Variable) {
        auto &end = stableScopes.at(symbol.scope).declarationsEnd;
        end = std::max(end, symbol.origin.end);
      }
    for (ProceduralScopeId scope = 1; scope < stableScopes.size(); ++scope) {
      const auto &block = out.ast.scopes[scope];
      auto &stable = stableScopes[scope];
      const auto &parent = stableScopes[block.parent];
      stable.declarationsEnd = std::max(stable.declarationsEnd, parent.declarationsEnd);
      stable.owner = block.symbols.empty() ? parent.owner : scope;
    }
  }
  for (const auto &node : out.ast.nodes) {
    const bool triggerCondition = node.kind == ProceduralKind::DamengTriggerCondition;
    const bool queryLoopSource = node.kind == ProceduralKind::QueryForSource;
    const bool arrayLoopSource = node.kind == ProceduralKind::ArrayForSource;
    const bool cursorQuery = node.kind == ProceduralKind::CursorDeclare;
    const bool cursorOpenQuery = node.kind == ProceduralKind::CursorOpen && node.cursor &&
        node.cursor->variable && !node.cursor->cursor &&
        !node.dynamicSqlArguments && !node.oracleDynamicSql;
    if (completionAt && (node.expression.begin > *completionAt || node.expression.end <= *completionAt) &&
        !activeLoop(node, *completionAt) && !(cursorQuery && node.cursor && neededCursors.count(node.cursor->cursor)))
      continue;
    if (out.ast.damengCalculate && !completionAt &&
        (node.kind == ProceduralKind::Sql || node.kind == ProceduralKind::ExecuteDynamic ||
         node.kind == ProceduralKind::ReturnQuery || queryLoopSource || node.cursor))
      report({DiagnosticCode::InvalidQueryShape, node.origin,
              "Dameng FOR CALCULATE functions cannot execute SQL statements or use cursors"});
    ProceduralModelNode lowered;
    lowered.syntax = node;
    bool selectIntoRecord = node.selectInto && node.selectInto->recordTarget;
    bool mariaDbRecordFieldWidth = false;
    std::shared_ptr<const TableDefinition> selectIntoRecordShape;
    if (!completionAt) {
      if (node.cursor && node.cursor->variable) {
        const auto variable = node.cursor->variable;
        const auto &type = symbolTypes.at(variable);
        if (out.ast.dialect == Dialect::PostgreSQL &&
            out.ast.symbols.at(variable).type.anchor != TypeAnchor::None && type &&
            (type->family != TypeFamily::Unknown ||
             (!type->opaqueName.empty() && type->opaqueName.back() != "refcursor")))
          report({DiagnosticCode::InvalidQueryShape, node.cursor->origin,
                  "the anchored cursor variable must have type refcursor"});
      }
      const auto checkField = [&](ProceduralSymbolId id, const std::string &name,
                                  const std::vector<std::string> &tail, SourceRange origin) {
        const auto record = proceduralRecordType(out, node.scope, id);
        if (!record) {
          if (out.ast.dialect == Dialect::PostgreSQL && id && !out.ast.symbols[id].record && symbolTypes[id] &&
              (symbolTypes[id]->family != TypeFamily::Unknown || symbolTypes[id]->arrayDimensions))
            report({DiagnosticCode::InvalidQueryShape, origin, "field assignment requires a composite variable"});
          return;
        }
        std::vector<std::string> path;
        path.reserve(1 + tail.size());
        path.push_back(name);
        path.insert(path.end(), tail.begin(), tail.end());
        if (findProceduralRecordField(record, path.begin(), path.end(), mariaDb || isMySqlTriggerRow(out.ast, id)).missing) {
          const auto &symbol = out.ast.symbols[id];
          report({DiagnosticCode::UnknownColumn, origin,
                  std::string(isPostgresTriggerRow(out.ast, symbol) || isMySqlTriggerRow(out.ast, id) ?
                                  "field not found in trigger row: "
                                                                  : "field not found in procedural record: ") + path.back()});
        }
      };
      if (node.targetField) checkField(node.target, *node.targetField, node.targetFieldPath, node.targetFieldOrigin);
      if (node.selectInto) {
        const auto &assignment = *node.selectInto;
        if (out.ast.dialect == Dialect::PostgreSQL) {
          std::size_t field = 0;
          for (std::size_t i = 0; i < assignment.targets.size(); ++i) {
            const auto id = assignment.targets[i];
            if (field < assignment.fields.size() && assignment.fields[field].target == i) ++field;
            else if (id && out.ast.symbols[id].record) {
              if (assignment.targets.size() == 1) selectIntoRecord = true;
              else report({DiagnosticCode::InvalidQueryShape, assignment.origin,
                           "a record must be the sole SELECT INTO target"});
            }
          }
        }
        if (selectIntoRecord)
          selectIntoRecordShape = proceduralRecordType(out, node.scope, assignment.targets.front());
        for (const auto &field : assignment.fields) {
          const auto id = assignment.targets[field.target];
          if (mariaDb && id && mariaDbVersion == std::pair{11, 4} && mariaDbAnchoredRows[id])
            report({DiagnosticCode::InvalidQueryShape, field.origin,
                    "MariaDB 11.4 cannot use an anchored row field as a SELECT INTO destination"});
          const auto record = proceduralRecordType(out, node.scope, id);
          if (mariaDb && mariaDbVersion == std::pair{13, 0} && assignment.targets.size() == 1) {
            mariaDbRecordFieldWidth = true;
            selectIntoRecordShape = record;
          }
          if (!record) continue;
          const auto resolved = findProceduralRecordField(record, field.path.begin(), field.path.end(), mariaDb);
          if (resolved.missing)
            report({DiagnosticCode::UnknownColumn, field.origin,
                    "field not found in procedural record: " + field.path.back()});
          if (resolved.record && out.ast.dialect == Dialect::Oracle) {
            if (assignment.targets.size() == 1) {
              selectIntoRecord = true;
              selectIntoRecordShape = resolved.nested;
            } else {
              report({DiagnosticCode::InvalidQueryShape, field.origin,
                      "a record field used as a row must be the sole SELECT INTO target"});
            }
          }
        }
      }
      const auto checkTarget = [&](const ProceduralWriteTarget &target) {
        if (target.field) checkField(target.symbol, *target.field, target.fieldPath, target.fieldOrigin);
      };
      if (node.kind == ProceduralKind::CursorFetch && node.cursor) {
        const auto count = cursorWidths.find(node.cursor->cursor);
        const auto expected = count != cursorWidths.end() ? std::optional<std::size_t>{count->second}
                                                          : oracleRefWidth(node.cursor->variable);
        if (const auto &fetch = node.cursor->oracleBulkFetch) {
          checkOracleOutput(node.scope, "FETCH BULK COLLECT INTO", true, fetch->targets.size(), expected,
              [&](std::size_t position) -> OracleOutputBinding {
                const auto &destination = out.model.nodes.at(fetch->targets[position]);
                if (destination.code.roots.empty() || destination.code.front().projections.size() != 1) return {};
                const auto &query = destination.code.front();
                const auto &value = query.expressions.at(query.projections.front().expression);
                return {&value, &destination.code.types.get(value.sqlType), value.origin};
              });
          if (fetch->limit) {
            const auto &limit = out.model.nodes.at(fetch->limit);
            if (!limit.code.roots.empty()) {
              const auto &query = limit.code.front();
              bool numeric = limit.code.roots.size() == 1 && limit.code.queries.size() == 1 &&
                  query.projections.size() == 1 &&
                  (query.projections.front().alias.empty() || query.projections.front().implicitAlias);
              if (numeric) {
                const auto &value = query.expressions.at(query.projections.front().expression);
                const auto &type = limit.code.types.get(value.sqlType);
                numeric = !type.arrayDimensions && (type.family == TypeFamily::Unknown ||
                    type.family == TypeFamily::Integer || type.family == TypeFamily::Numeric || type.family == TypeFamily::Decimal ||
                    type.family == TypeFamily::Floating);
                if (value.localSymbol && !value.localRecordMember && !value.oracleCollectionSubscript &&
                    value.kind != ExprKind::OracleRecordField) {
                  const auto &symbol = out.ast.symbols.at(value.localSymbol);
                  if (symbol.record || collectionBinding(symbol)) numeric = false;
                }
              }
              if (!numeric)
                report({DiagnosticCode::InvalidQueryShape, limit.syntax.origin, "FETCH LIMIT requires a numeric expression"});
            }
          }
        } else if (!node.cursor->destinations.empty()) {
          const auto &destinations = node.cursor->destinations;
          for (const auto &target : destinations) checkTarget(target);
          std::optional<std::size_t> width = destinations.size();
          const auto &destination = destinations.front();
          if (destinations.size() == 1 && destination.symbol && !destination.field &&
              out.ast.symbols[destination.symbol].record) {
            const auto record = proceduralRecordType(out, node.scope, destination.symbol);
            width = record && record->complete ? std::optional<std::size_t>{record->columns.size()}
                                               : std::nullopt;
          }
          if (width && expected && *width != *expected)
            report({DiagnosticCode::InvalidQueryShape, node.origin,
                    "FETCH INTO target count does not match the cursor SELECT"});
        }
      }
      if (node.postgresDynamicInto)
        for (const auto &target : node.postgresDynamicInto->targets) checkTarget(target);
      if (node.arrayFor)
        for (const auto &target : node.arrayFor->targets) checkTarget(target);
      if (node.firebirdForSelect)
        for (const auto &target : node.firebirdForSelect->targets) checkTarget(target);
      if (node.firebirdReturningInto)
        for (const auto &target : node.firebirdReturningInto->targets) checkTarget(target);
      if (node.firebirdDynamicSql)
        for (const auto &target : node.firebirdDynamicSql->targets) checkTarget(target);
      if (node.oracleDynamicSql) {
        using Destination = OracleDynamicDestination;
        const auto destination = node.oracleDynamicSql->destination;
        for (const auto &target : node.oracleDynamicSql->targets) checkTarget(target);
        if (destination == Destination::SelectBulk || destination == Destination::ReturningBulk)
          for (const auto &target : node.oracleDynamicSql->targets) checkBulkTarget(node.scope, target);
        for (const auto &binding : node.oracleDynamicSql->binds)
          if (const auto *destination = std::get_if<ProceduralWriteTarget>(&binding.value))
            checkTarget(*destination);
      }
    }
    if (queryLoopSource && node.cursor && node.oracleCursorIteration && node.cursor->variable) {
      const auto type = out.ast.symbols.at(node.cursor->variable).oracleRefCursorType;
      if (type) {
        auto output = refRowShape(type);
        if (const auto cursor = oracleRefShape(type).resultCursor) {
          const auto found = cursorOutputs.find(cursor);
          if (found != cursorOutputs.end()) output = found->second;
        }
        if (!bindOracleCursorIterand(node, output)) return;
      }
    } else if (queryLoopSource && node.cursor && node.target) {
      const auto found = cursorOutputs.find(node.cursor->cursor);
      const auto &body = out.ast.scopes.at(node.loopBodyScope).origin;
      const auto &writes = recordWrites.at(node.target);
      const auto next = std::lower_bound(writes.begin(), writes.end(), body.begin);
      const auto end = body.end > body.begin ? body.end : source.size();
      if (found != cursorOutputs.end() && node.oracleCursorIteration) {
        if (!bindOracleCursorIterand(node, found->second)) return;
      } else if (found != cursorOutputs.end() &&
          (out.ast.dialect == Dialect::Oracle || next == writes.end() || *next >= end))
        out.queryLoopRecords.emplace(node.loopBodyScope, std::make_pair(node.target, found->second));
    }
    if (node.expression.end > node.expression.begin) {
      const bool returnQuery = node.kind == ProceduralKind::ReturnQuery && !node.dynamicSqlArguments;
      const bool oracleDynamicLoop = queryLoopSource && node.oracleCursorIteration && node.oracleDynamicSql;
      const bool dynamicLoop = queryLoopSource && (node.dynamicSqlArguments || node.firebirdDynamicSql || oracleDynamicLoop);
      const bool scalar = node.kind != ProceduralKind::Sql && node.kind != ProceduralKind::SqlServerTableDeclaration &&
                          !cursorQuery && !cursorOpenQuery && !returnQuery &&
                          (!queryLoopSource || dynamicLoop);
      const bool postgresScalar = scalar && !postgresSql && out.ast.dialect == Dialect::PostgreSQL;
      const bool sqlServerPredicate = out.ast.dialect == Dialect::SQLServer &&
          (node.kind == ProceduralKind::If || node.kind == ProceduralKind::While);
      // SELECT @x = ... is an assignment in T-SQL. The wrapper must bind a predicate.
      const std::string prefix = node.oracleProcedureInvocation ? "CALL " : sqlServerPredicate ? "SELECT ("
                                 : scalar || node.discardRows ? "SELECT " : "";
      const std::string suffix = sqlServerPredicate ? ")" :
                                    node.oracleProcedureInvocation == OracleProcedureInvocation::Bare ? "()"
                                  : scalar && out.ast.dialect == Dialect::Oracle && !dameng ? " FROM SYS.DUAL"
                                  : scalar && out.ast.firebirdModule ? " FROM RDB$DATABASE" : "";
      auto text = source.substr(node.expression.begin,
                                node.expression.end - node.expression.begin);
      if (node.selectInto || node.firebirdReturningInto) {
        // Keep the SQL compiler's offsets aligned with the original body.
        // The procedural clause is parsed and bound separately.
        const auto into = node.selectInto ? node.selectInto->origin : node.firebirdReturningInto->origin;
        for (auto offset = into.begin; offset < into.end; ++offset) {
          auto &ch = text.at(offset - node.expression.begin);
          if (ch != '\n' && ch != '\r') ch = ' ';
        }
      }
      if (!charge(sizeof(NameResolutionContext) +
                      names.routines.size() * sizeof(RoutineDefinition),
                  node.origin))
        return;
      for (const auto &routine : names.routines)
        if (!charge(routine.database.size() + routine.schema.size() +
                        routine.name.size(),
                    node.origin))
          return;
      NameResolutionContext context = names;
      if (!tableScopes.empty()) {
        const auto scope = std::upper_bound(tableScopes.begin(), tableScopes.end(), node.expression.begin,
            [](std::size_t position, const auto &entry) { return position < entry.first; });
        if (scope != tableScopes.begin()) context.sqlServerTables = std::prev(scope)->second;
      }
      context.clearLocalSymbols();
      context.dialect = out.ast.dialect;
      context.firebirdPsql = bool(out.ast.firebirdModule);
      context.firebirdDmlTrigger = firebirdTrigger && !firebirdTrigger->databaseEvent;
      context.oraclePlSql = out.ast.dialect == Dialect::Oracle && out.ast.extension == SqlExtension::None;
      context.edbSpl = out.ast.edbSpl;
      context.edbAutonomous = out.ast.scopes.at(node.scope).edbAutonomous;
      if (oracleIteratorCursorSupport && scalar && containsOracleIteratorClause(text))
        context.oracleIteratorCursors = oracleIteratorCursorContext(node.scope, node.expression.begin);
      context.oracleBulkSelect = context.oraclePlSql && node.kind == ProceduralKind::Sql;
      context.mySqlTriggerRows = mySqlTriggerRows;
      context.damengTrigger = damengTrigger ? triggerCondition ? DamengTriggerContext::Condition
                                                             : DamengTriggerContext::Body
                                           : DamengTriggerContext::None;
      context.environment = !scalar && !node.oracleProcedureInvocation ? SemanticEnvironment::Sql
                            : (triggerCondition || node.kind == ProceduralKind::RangePredicate || node.kind == ProceduralKind::If ||
                               node.kind == ProceduralKind::CaseWhen ||
                               node.kind == ProceduralKind::While ||
                               node.kind == ProceduralKind::Repeat ||
                               node.kind == ProceduralKind::Exit ||
                               node.kind == ProceduralKind::Continue)
                                ? SemanticEnvironment::ProceduralCondition
                                : SemanticEnvironment::ProceduralScalar;
      if (localSignatures.size() > 1 || recordSignatures.size() > 1 || collectionSignatures.size() > 1) {
        forEachOracleLocalCallable(out.ast, node.scope, node.expression.begin,
            [&](auto kind, auto id, bool unqualified) {
          if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
          auto signature = kind == OracleLocalCallable::Subprogram ? localSignatures.at(id) :
              kind == OracleLocalCallable::RecordConstructor ? recordSignatures.at(id) : collectionSignatures.at(id);
          if (kind == OracleLocalCallable::RecordConstructor)
            signature.oracleResultRecord = recordShape(recordShape, id);
          signature.proceduralUnqualified = unqualified;
          if (!charge(sizeof(RoutineDefinition) + signature.name.size() + signature.proceduralLabel.size(), node.origin))
            throw CompilationAborted{};
          context.routines.push_back(std::move(signature));
        });
      }
      if ((scalar || node.oracleProcedureInvocation) && !packageDeclarations.empty()) {
        // PL/SQL can directly call earlier private routines. A SQL query
        // embedded in the package still resolves stored SQL-visible symbols.
        for (const auto &[position, declaration] : packageDeclarations) {
          if (position > node.expression.begin) break;
          if (!charge(sizeof(RoutineDefinition) + declaration.name.size(), node.origin)) return;
          context.routines.push_back(declaration);
        }
      }
      const bool highGoPackage = out.ast.extension == SqlExtension::HighGo && out.ast.oraclePackageBody.has_value();
      if (postgresSql || highGoPackage)
        context.localPolicy = LocalNamePolicy::PreferColumns;
      else if (!scalar || postgresScalar)
        context.localPolicy = (out.ast.dialect == Dialect::Oracle || out.ast.firebirdModule)
                                  ? LocalNamePolicy::PreferColumns
                              : out.ast.dialect == Dialect::PostgreSQL
                                  ? postgresLocalPolicy
                                  : LocalNamePolicy::PreferLocals;
      // Initializers use declaration-time visibility. Cursor declarations
      // also keep their own spelling policy.
      auto *stable = !cursorQuery && !triggerCondition && !stableScopes.empty() &&
          node.expression.begin >= stableScopes[node.scope].declarationsEnd
              ? &stableScopes[stableScopes[node.scope].owner] : nullptr;
      if (stable && stable->bindings) {
        context.localScope = stable->bindings;
      } else {
        std::set<std::string> visible;
        std::set<std::pair<std::string,std::string>> visibleQualified;
        for (auto scope = node.scope; scope; scope = out.ast.scopes[scope].parent) {
          const auto &block = out.ast.scopes[scope];
          for (auto id : block.symbols) {
            if ((++scopeVisits & 127u) == 0 && opts.shouldStop &&
                opts.shouldStop())
              throw CompilationAborted{};
            const auto &symbol = out.ast.symbols[id];
            const auto &label = routineSymbolLabel(out.ast, symbol);
            if (isMySqlTriggerRow(out.ast, id) || !sqlRoutineSymbolVisible(out.ast, symbol) ||
                !routineSymbolVisible(symbol, node.expression.begin))
              continue;
            auto spelling = out.ast.dialect == Dialect::SQLServer
                                ? "@" + symbol.name
                                : symbol.name;
            if (!charge(sizeof(ExternalSymbol) * 2 + sizeof(std::string) * 3 +
                            spelling.size() + symbol.name.size() +
                            label.size(),
                        node.origin))
              return;
            const auto &typed = symbolTypes[id];
            if (!typed) return;
            const auto valueType = valueCategory(*typed);
            const bool record = symbol.record;
            const auto recordDefinition = record ? proceduralRecordType(out, node.scope, id) : nullptr;
            const auto collection = collectionBinding(symbol);
            const bool writable = routineSymbolWritable({out.ast.dialect, out.ast.extension}, symbol);
            if (!spelling.empty() && visible.insert(spelling).second)
              context.locals.push_back({{spelling}, id, valueType, typed, record, recordDefinition,
                                        highGoPackage || (cursorQuery && symbol.kind == SymbolKind::CursorParameter),
                                        writable, collection});
            if (triggerCondition && damengRow(id) && (spelling == ":OLD" || spelling == ":NEW"))
              context.locals.push_back({{spelling.substr(1)}, id, valueType, typed, record, recordDefinition});
            if (!symbol.name.empty() && !label.empty() && visibleQualified.emplace(label, symbol.name).second)
              context.locals.push_back({{label, symbol.name}, id, valueType, typed, record, recordDefinition,
                                        false, writable, collection});
            if (const auto position = positional.find(id); position != positional.end()) {
              if (!charge(sizeof(ExternalSymbol) + sizeof(std::string) + position->second.size(), node.origin))
                return;
              context.locals.push_back({{position->second}, id, valueType, typed, record, recordDefinition});
            }
          }
        }
        if (stable) {
          constexpr auto indexBytesPerSymbol = sizeof(ExternalSymbol) + sizeof(std::vector<std::string>) +
              sizeof(std::uint32_t) + sizeof(const SqlType *) + 6 * sizeof(void *);
          if (!charge(sizeof(LocalBindingScope) + context.locals.size() * indexBytesPerSymbol, node.origin)) return;
          for (const auto &local : context.locals) {
            const auto copies = local.record ? 2u : 1u;
            if (local.record && !charge(sizeof(std::vector<std::string>) + sizeof(std::size_t) +
                                           3 * sizeof(void *), node.origin)) return;
            for (const auto &part : local.name)
              if (!charge(copies * (sizeof(part) + part.size()), node.origin)) return;
          }
          stable->bindings = std::make_shared<const LocalBindingScope>(std::move(context.locals),
              DialectProfile{out.ast.dialect, opts.extension}, [&] {
                if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
              });
          context.localScope = stable->bindings;
        }
      }
      if (!scalar && out.ast.dialect == Dialect::SQLServer)
        text += ';';
      const bool schedule = node.kind == ProceduralKind::EventScheduleExpression;
      if (schedule) context.routines.clear();
      const auto *queryCatalog = schedule ? nullptr : catalog;
      auto queryOptions = opts;
      if (sqlServerLeafResults)
        queryOptions.sqlServerResultAnalysis = node.kind == ProceduralKind::Sql
            ? SqlServerResultAnalysis::Batch : SqlServerResultAnalysis::None;
      const bool checkRecordWidth = (out.ast.dialect == Dialect::Oracle || mariaDb) &&
          selectIntoRecordShape && selectIntoRecordShape->complete;
      queryOptions.describeSelectArity = cursorQuery || cursorOpenQuery || checkRecordWidth || node.oracleBulkSelect ||
          (node.firebirdForSelect && !node.firebirdForSelect->targets.empty()) || (postgresScalar && !completionAt);
      queryOptions.describeQueryOutput = (queryLoopSource && !dynamicLoop) || cursorOpenQuery ||
          (cursorQuery && (out.ast.dialect == Dialect::Oracle || out.ast.dialect == Dialect::PostgreSQL || out.ast.firebirdModule ||
                           (mariaDb && node.cursor && cursorRecords.count(node.cursor->cursor))));
      std::unique_ptr<Compilation> c;
      if (probe && node.expression.begin <= probe->offset && probe->offset < node.expression.end) {
        if (completion && completion->missingParentheses &&
            completion->openExpression.begin == node.expression.begin &&
            completion->openExpression.end == node.expression.end)
          text.append(completion->missingParentheses, ')');
        NameCompletionProbe expressionProbe{prefix.size() + probe->offset - node.expression.begin};
        c = compileWithNameCompletion(out.ast.dialect, prefix + text + suffix, queryOptions,
                                      queryCatalog, context, expressionProbe);
        if (expressionProbe.kind != NameCompletionKind::None || expressionProbe.expression ||
            expressionProbe.callArgument || expressionProbe.sqlServerExecValue ||
            expressionProbe.sqlServerDynamicLiteral || expressionProbe.oracleOutputDestination ||
            expressionProbe.oracleCursorForAttribute ||
            !expressionProbe.oracleBulkAttributeMembers.empty() ||
            expressionProbe.cursorName || expressionProbe.collationName || expressionProbe.collationSuffix ||
            expressionProbe.sqlServerCursorUpdateColumns ||
            expressionProbe.sqlServerTableVariable || expressionProbe.sqlServerOutputIntoColumn ||
            expressionProbe.sqlServerCursorDestination || expressionProbe.postgresReindexTarget ||
            expressionProbe.sqlServerStaticMethod || expressionProbe.sqlServerMethodReceiver ||
            expressionProbe.sqlServerXmlWriteMethod ||
            !expressionProbe.keywords.empty() || !expressionProbe.expressionKeywords.empty() ||
            !expressionProbe.sqlServerExecKeywords.empty() || !expressionProbe.oracleIteratorLocals.empty() ||
            expressionProbe.sqlServerLocalIndexColumns || expressionProbe.oracleIteratorRecord || expressionProbe.oracleIteratorCursors ||
            !expressionProbe.oracleIteratorCursorParameters.empty()) {
          if (auto &receiver = expressionProbe.sqlServerMethodReceiver) {
            receiver->begin = node.expression.begin + (receiver->begin - prefix.size());
            receiver->end = node.expression.begin + (receiver->end - prefix.size());
          }
          expressionProbe.offset = probe->offset;
          *probe = std::move(expressionProbe);
        }
      } else {
        c = compile(out.ast.dialect, prefix + text + suffix, queryOptions, queryCatalog, context);
      }
      if (sqlServerLeafResults && c->ok() && c->sqlServerBatch)
        sqlServerLeafResults->at(&node - out.ast.nodes.data()) = c->sqlServerBatch;
      if (out.ast.dialect == Dialect::SQLServer && c->syntaxValid && !completionAt && !sqlServerLeafResults) {
        const auto available = node.expression.end - node.expression.begin;
        for (const auto range : c->identifierRanges) {
          if (range.begin < prefix.size() || range.end > prefix.size() + available) continue;
          if (!charge(sizeof(SourceRange), node.origin)) return;
          out.sqlServerIdentifiers.push_back({node.expression.begin + range.begin - prefix.size(),
                                               node.expression.begin + range.end - prefix.size()});
        }
      }
      if (out.ast.dialect == Dialect::Oracle && !completionAt && c->ok() &&
          (node.kind == ProceduralKind::Declare || node.kind == ProceduralKind::Assign ||
           node.kind == ProceduralKind::OracleRecordFieldDefault) && c->model.roots.size() == 1) {
        const auto &query = c->model.front();
        if (query.projections.size() == 1 &&
            query.expressions.at(query.projections.front().expression).kind == ExprKind::Null) {
          bool notNull = nonNullFieldDefaults.count(&node - out.ast.nodes.data()) != 0;
          if (node.target && node.targetField && !node.oracleAssignmentTarget) {
            auto path = node.targetFieldPath;
            path.insert(path.begin(), *node.targetField);
            const auto row = proceduralRecordType(out, node.scope, node.target);
            const auto field = findProceduralRecordField(row, path.begin(), path.end());
            notNull = field.column && field.column->nonNullKnown;
          } else if (node.target && !node.oracleAssignmentTarget && !node.oracleCollectionIndex) {
            const auto &type = symbolTypes.at(node.target);
            notNull = type && type->nullability == Nullability::NotNull;
          }
          if (notNull)
            report({DiagnosticCode::InvalidQueryShape, node.expression, "NULL cannot be assigned to a NOT NULL declaration"});
        }
      }
      if (out.ast.dialect == Dialect::PostgreSQL && c->ok()) {
        for (const auto id : c->model.roots) {
          const auto &statement = c->model.queries.at(id - 1);
          if (statement.postgresWalWait)
            report({DiagnosticCode::InvalidQueryShape, node.expression,
                    "WAIT FOR LSN must run as a top-level PostgreSQL command"});
          if (statement.postgresRuntimeSetting && statement.postgresRuntimeSetting->system)
            report({DiagnosticCode::InvalidQueryShape, node.expression,
                    "ALTER SYSTEM cannot run inside a PostgreSQL routine"});
          if (statement.postgresReindex && statement.transactionEffect == TransactionEffect::ForbiddenInTransaction)
            report({DiagnosticCode::InvalidQueryShape, node.expression,
                    "this REINDEX form cannot run inside a PostgreSQL routine"});
          if (statement.postgresRepack && statement.transactionEffect == TransactionEffect::ForbiddenInTransaction)
            report({DiagnosticCode::InvalidQueryShape, node.expression,
                    "this REPACK form cannot run inside a PostgreSQL routine"});
        }
      }
      if (!c->ok() && (!completionAt || !c->syntaxValid || c->model.empty())) {
        for (auto d : c->diagnostics) {
          if (scalar && d.code == DiagnosticCode::UnknownColumn &&
              !c->model.roots.empty()) {
            const auto &root = c->model.queries.at(c->model.roots.front() - 1);
            const bool scalarScope =
                root.tables.empty() ||
                (out.ast.dialect == Dialect::Oracle &&
                 root.tables.size() == 1 && !root.tables[0].name.empty() &&
                 asciiUpper(root.tables[0].name.back()) == "DUAL");
            if (scalarScope)
              for (const auto &e : root.expressions)
                if (e.kind == ExprKind::Name && !e.localRecord &&
                    e.origin.begin == d.range.begin &&
                    e.origin.end == d.range.end)
                  d.message = "undeclared procedural variable: " +
                              std::string(c->source.slice(e.origin));
          }
          const auto originalOffset = [&](std::size_t offset) {
            return node.expression.begin + std::min(
                offset >= prefix.size() ? offset - prefix.size() : 0,
                node.expression.end - node.expression.begin);
          };
          d.range = {originalOffset(d.range.begin), originalOffset(d.range.end)};
          report(std::move(d));
        }
        out.model.nodes.push_back(std::move(lowered));
        continue;
      }
      if (triggerCondition && !completionAt && c->ok()) {
        const auto &query = c->model.at(c->model.roots.front() - 1);
        const auto type = query.projections.size() == 1
            ? query.expressions.at(query.projections.front().expression).type : ValueType::Unknown;
        if (c->model.roots.size() != 1 || c->model.queries.size() != 1 ||
            query.projections.size() != 1 || !query.tables.empty() ||
            (type != ValueType::Boolean && type != ValueType::Unknown && type != ValueType::Null))
          report({DiagnosticCode::InvalidQueryShape, node.expression,
                  "Dameng trigger WHEN requires one Boolean expression without subqueries"});
      }
      if (!completionAt && node.kind == ProceduralKind::CursorExpression) {
        const auto id = static_cast<std::uint32_t>(&node - out.ast.nodes.data());
        if (const auto iterand = cursorArgumentIterands.find(id); iterand != cursorArgumentIterands.end())
          for (const auto &query : c->model.queries)
            if (std::any_of(query.expressions.begin(), query.expressions.end(), [&](const auto &value) {
                  return value.localSymbol == iterand->second;
                })) {
              report({DiagnosticCode::InvalidQueryShape, node.expression,
                      "an explicit Oracle cursor argument cannot refer to its iterand record"});
              break;
            }
      }
      if (!completionAt && node.kind == ProceduralKind::OracleCollectionIndex && c->ok()) {
        const auto shape = collectionBinding(out.ast.symbols.at(node.target));
        const auto &query = c->model.front();
        if (shape && query.projections.size() == 1) {
          const auto &index = query.expressions.at(query.projections.front().expression);
          if (incompatibleOracleCollectionKey(shape->index, c->model.types.get(index.sqlType)))
            report({DiagnosticCode::InvalidQueryShape, node.expression,
                    "index expression is incompatible with the Oracle collection index type"});
        }
      }
      if (!completionAt && node.kind == ProceduralKind::OracleAssignmentTarget && c->ok()) {
        const auto &query = c->model.front();
        if (query.projections.size() != 1 || c->model.roots.size() != 1 ||
            c->model.queries.size() != 1) {
          report({DiagnosticCode::InvalidQueryShape, node.expression, "assignment requires one PL/SQL collection destination"});
        } else {
          const auto &target = query.expressions.at(query.projections.front().expression);
          if (!target.localSymbol || (!target.oracleCollectionSubscript && target.kind != ExprKind::OracleRecordField))
            report({DiagnosticCode::InvalidQueryShape, node.expression, "assignment requires a writable PL/SQL collection destination"});
          else if (!routineSymbolWritable({out.ast.dialect, out.ast.extension}, out.ast.symbols.at(target.localSymbol)))
            report({DiagnosticCode::InvalidQueryShape, node.expression, "assignment cannot write to a read-only collection"});
        }
      }
      if (node.kind == ProceduralKind::IterationCollection && c->ok()) {
        const auto parent = collectionSources.find(static_cast<std::uint32_t>(&node - out.ast.nodes.data()));
        if (parent != collectionSources.end() && c->model.roots.size() == 1) {
          const auto &loop = *parent->second.loop;
          const auto &control = *parent->second.control;
          const auto &query = c->model.front();
          if (query.projections.size() == 1) {
            const auto &value = query.expressions.at(query.projections.front().expression);
            const auto &valueType = c->model.types.get(value.sqlType);
            const bool firstControl = &control == &loop.iterationControls.front();
            const bool selfSource = firstControl && value.localSymbol != 0 &&
                (value.localSymbol == loop.target ||
                 (loop.secondaryIterand && value.localSymbol == loop.secondaryIterand->symbol));
            const auto local = collectionTypeOf(value, node.scope, node.expression.begin);
            auto shape = local ? collectionTypes.at(local) : oracleSystemCollection(valueType.opaqueName);
            if (!shape && value.kind == ExprKind::Call)
              shape = oracleSystemCollection(value.name);
            if (!shape && value.localSymbol && !value.localRecordMember &&
                !value.oracleCollectionSubscript && !value.oracleCollectionMethod)
              shape = collectionBinding(out.ast.symbols.at(value.localSymbol));
            if (selfSource || (!shape && (valueType.family != TypeFamily::Unknown || value.localRecord))) {
              if (!completionAt)
                report({DiagnosticCode::InvalidQueryShape, node.expression, selfSource
                    ? "a collection iteration source cannot be its own uninitialized iterand"
                    : "Oracle collection iteration requires a collection expression"});
            } else if (shape) {
              const auto bindIterand = [&](ProceduralSymbolId id, bool explicitType, const SqlType &inferred,
                                           bool elementIterand) {
                if (firstControl && !explicitType) {
                  symbolTypes.at(id) = std::make_shared<const SqlType>(inferred);
                  if (local && elementIterand) {
                    const auto &definition = out.ast.oracleCollectionTypes.at(local);
                    auto &symbol = out.ast.symbols.at(id);
                    symbol.oracleCollectionType = definition.elementCollection;
                    if (definition.elementRecord) {
                      symbol.record = true;
                      symbol.oracleRecordType = definition.elementRecord;
                      out.records[id] = shape->elementRecord;
                    }
                  }
                }
                if (completionAt || !symbolTypes.at(id)) return;
                const auto &target = *symbolTypes.at(id);
                const auto targetType = valueCategory(target);
                const auto sourceType = valueCategory(inferred);
                const auto temporal = [](TypeFamily family) {
                  return family == TypeFamily::Date || family == TypeFamily::Timestamp;
                };
                if ((!rangeIterands.empty() && rangeIterands.at(id) && !oracleIterationNumeric(targetType)) ||
                    (temporal(target.family) && oracleIterationNumeric(sourceType)) ||
                    (temporal(inferred.family) && oracleIterationNumeric(targetType)))
                  report({DiagnosticCode::InvalidQueryShape, node.expression,
                          "Oracle collection element or index type is incompatible with the iterand"});
              };
              bindIterand(loop.target, loop.explicitIterandType,
                          control.kind == ForIterationKind::Values ? shape->element : shape->index,
                          control.kind == ForIterationKind::Values);
              if (loop.secondaryIterand)
                bindIterand(loop.secondaryIterand->symbol, loop.secondaryIterand->explicitType, shape->element, true);
            }
          } else if (!completionAt) {
            report({DiagnosticCode::InvalidQueryShape, node.expression, "expected one Oracle collection expression"});
          }
        }
      }
      if (!completionAt && out.ast.dialect == Dialect::Oracle &&
          (node.kind == ProceduralKind::RangePredicate || node.kind == ProceduralKind::RangeStep ||
           node.kind == ProceduralKind::IterationValue)) {
        const auto &query = c->model.at(c->model.roots.front() - 1);
        if (c->model.roots.size() != 1 || query.projections.size() != 1) {
          report({DiagnosticCode::InvalidQueryShape, node.expression, "expected one Oracle iteration expression"});
        } else {
          const auto value = query.projections.front().expression;
          if (node.kind == ProceduralKind::RangeStep && oracleIterationStepIsNonPositive(query, value, symbolTypes.at(node.target).get()))
            report({DiagnosticCode::InvalidQueryShape, node.expression,
                    "Oracle FOR step must be positive after conversion to the iterand type"});
          if (node.kind == ProceduralKind::RangePredicate) {
            const auto type = query.expressions.at(value).type;
            if (type != ValueType::Unknown && type != ValueType::Boolean && type != ValueType::Null)
              report({DiagnosticCode::InvalidQueryShape, node.expression, "Oracle FOR predicate must be Boolean"});
          }
        }
      }
      if (!completionAt && node.kind == ProceduralKind::RangeBound && node.target &&
          featureStatus(out.ast.dialect, opts, SqlFeature::OracleExtendedIterators) == FeatureStatus::RequiresNewerVersion) {
        for (const auto &query : c->model.queries)
          for (const auto &value : query.expressions)
            if (value.localSymbol == node.target) {
              report({DiagnosticCode::InvalidQueryShape,
                      {node.expression.begin + (value.origin.begin - prefix.size()),
                       node.expression.begin + (value.origin.end - prefix.size())},
                      "Oracle before 21c cannot read a loop index in its bounds; qualify outer variables with their block label"});
            }
      }
      if (postgresScalar && !completionAt) {
        const auto &root = c->model.at(c->model.roots.front() - 1);
        if (c->model.roots.size() != 1 || root.kind != StatementKind::Select || root.setOperation ||
            root.target || root.selectInto || root.valuesQuery || root.tableQuery != TableQuerySyntax::None ||
            !root.ctes.empty()) {
          report({DiagnosticCode::InvalidQueryShape, node.expression,
                  "PL/pgSQL expression must use a SELECT tail without INTO, WITH, or set operations"});
        } else if (c->selectArity && *c->selectArity != 1) {
          report({DiagnosticCode::InvalidQueryShape, node.expression,
                  "PL/pgSQL expression must return exactly one column"});
        } else {
          lowered.postgresScalarQuery = root.from || root.distinct || !root.distinctOn.empty() ||
              root.where || root.having || !root.groupBy.empty() || !root.groupingSets.empty() ||
              !root.namedWindows.empty() || !root.orderBy.empty() || !root.rowLocks.empty() ||
              root.limitSyntax != LimitSyntax::None || root.limit || root.offset ||
              (!root.projections.empty() && !root.projections.front().alias.empty() &&
               !root.projections.front().implicitAlias);
        }
      }
      if (!completionAt && out.ast.dialect == Dialect::Oracle && node.target && !node.targetField &&
          (node.kind == ProceduralKind::Declare || node.kind == ProceduralKind::Assign)) {
        const auto &root = c->model.at(c->model.roots.front() - 1);
        if (root.projections.size() == 1) {
          const auto &value = root.expressions.at(root.projections.front().expression);
          const auto &destination = out.ast.symbols[node.target];
          if (value.oracleRecordConstructor && destination.oracleRecordType &&
              value.oracleRecordConstructor != destination.oracleRecordType)
            report({DiagnosticCode::InvalidQueryShape, node.expression,
                    "record constructor type differs from the destination's declared type"});
          if (destination.oracleCollectionType && !node.oracleCollectionIndex)
            if (const auto valueCollection = collectionTypeOf(value, node.scope, node.expression.begin);
                valueCollection && valueCollection != destination.oracleCollectionType)
              report({DiagnosticCode::InvalidQueryShape, node.expression,
                      "PL/SQL collection assignment requires matching declared types"});
        }
      }
      if (!completionAt && (node.kind == ProceduralKind::PostgresAssert ||
                            node.kind == ProceduralKind::PostgresDiagnosticValue)) {
        const auto *expression = c->model.roots.size() == 1
            ? &c->model.at(c->model.roots.front() - 1) : nullptr;
        if (!expression || expression->kind != StatementKind::Select ||
            expression->projections.size() != 1 || expression->target || expression->selectInto ||
            expression->setOperation)
          report({DiagnosticCode::InvalidQueryShape, node.expression,
                  "PostgreSQL diagnostic statement requires one expression"});
        else if (node.kind == ProceduralKind::PostgresAssert) {
          const auto id = expression->projections.front().expression;
          const auto &type = c->model.types.get(expression->expressions.at(id).sqlType);
          const auto literal = exactSignedIntegerLiteral(*expression, id);
          // PL/pgSQL uses assignment coercion. The server accepts 0 and 1
          // through its boolean input function.
          if (type.arrayDimensions || (literal && *literal != 0 && *literal != 1))
            report({DiagnosticCode::InvalidQueryShape, node.expression,
                    "ASSERT condition cannot be coerced to boolean"});
        }
      }
      if (arrayLoopSource && !c->model.roots.empty()) {
        const auto &root = c->model.at(c->model.roots.front() - 1);
        if (c->model.roots.size() != 1 || root.kind != StatementKind::Select ||
            root.projections.size() != 1 || root.setOperation || root.selectInto || root.target) {
          if (!completionAt)
            report({DiagnosticCode::InvalidQueryShape, node.expression, "FOREACH IN ARRAY requires one scalar expression"});
        } else if (node.arrayFor) {
          const auto &loop = *node.arrayFor;
          const auto &input = root.expressions.at(root.projections.front().expression);
          const auto &type = c->model.types.get(input.sqlType);
          const auto slice = loop.slice.value_or(0);
          const auto knownScalar = [](const SqlType &value) {
            return !value.arrayDimensions && value.opaqueName.empty() &&
                   value.family != TypeFamily::Unknown && value.family != TypeFamily::Null;
          };
          if (!completionAt) {
            if (knownScalar(type) || input.kind == ExprKind::Null)
              report({DiagnosticCode::InvalidQueryShape, node.expression,
                      "FOREACH IN ARRAY requires an array value"});
            if (slice && loop.targets.size() != 1)
              report({DiagnosticCode::InvalidQueryShape, loop.sliceOrigin,
                      "FOREACH SLICE requires one writable array variable"});
            for (const auto &target : loop.targets) {
              if (!target.symbol) continue;
              const SqlType *destination = symbolTypes.at(target.symbol).get();
              const auto &symbol = out.ast.symbols.at(target.symbol);
              if (target.field) {
                destination = nullptr;
                if (const auto record = proceduralRecordType(out, node.scope, target.symbol))
                  for (const auto &field : record->columns)
                    if (field.name == *target.field) {
                      destination = field.sqlType.get();
                      break;
                    }
              }
              if ((slice && ((destination && knownScalar(*destination)) || (symbol.record && !target.field))) ||
                  (!slice && loop.targets.size() == 1 && destination && destination->arrayDimensions))
                report({DiagnosticCode::InvalidQueryShape, target.origin,
                        slice ? "FOREACH SLICE target must have an array type" :
                                "FOREACH element target must not have an array type"});
            }
            if (!slice && type.arrayDimensions && type.opaqueName.empty() &&
                type.family != TypeFamily::Unknown && (loop.targets.size() > 1 || node.target))
              report({DiagnosticCode::InvalidQueryShape, node.expression,
                      "FOREACH record or target list requires composite array elements"});
          }
          if (node.target && node.loopBodyScope && type.arrayDimensions && catalog && !type.opaqueName.empty()) {
            const auto &body = out.ast.scopes.at(node.loopBodyScope).origin;
            const auto &writes = recordWrites.at(node.target);
            const auto next = std::lower_bound(writes.begin(), writes.end(), body.begin);
            const auto end = body.end > body.begin ? body.end : source.size();
            if (next == writes.end() || *next >= end) {
              if (auto record = catalog->findTable(names, type.opaqueName)) {
                std::size_t bytes = sizeof(TableDefinition) + record->columns.size() * sizeof(ColumnDefinition);
                for (const auto &column : record->columns) bytes += column.name.size();
                if (!charge(bytes, node.origin)) return;
                out.queryLoopRecords.emplace(node.loopBodyScope,
                    std::make_pair(node.target, std::make_shared<const TableDefinition>(std::move(*record))));
              }
            }
          }
        }
      }
      if (schedule && !completionAt) {
        const auto original = [&](SourceRange range) {
          return SourceRange{node.expression.begin + range.begin - prefix.size(),
                             node.expression.begin + range.end - prefix.size()};
        };
        const auto &root = c->model.at(c->model.roots.front() - 1);
        if (c->model.roots.size() != 1 || root.projections.size() != 1 || !root.tables.empty() ||
            root.setOperation || root.selectInto || root.target)
          report({DiagnosticCode::InvalidQueryShape, node.expression,
                  "an event schedule requires a single scalar expression"});
        if (out.ast.mysqlEvent->schedule->every == out.model.nodes.size() &&
            root.projections.size() == 1) {
          const auto value = exactSignedIntegerLiteral(root, root.projections.front().expression);
          if (value && *value <= 0)
            report({DiagnosticCode::InvalidQueryShape, node.expression,
                    "an event interval must be positive"});
        }
        for (auto &query : c->model.queries) {
          for (auto &table : query.tables) {
            const auto range = table.sourceNameOrigin;
            if (table.name.size() == 1 && range.end > range.begin &&
                asciiUpper(c->source.slice(range)) == "DUAL") {
              table.mysqlDual = true;
            } else if (!table.query || range.end > range.begin) {
              report({DiagnosticCode::InvalidQueryShape,
                  range.end > range.begin ? original(range) : node.expression,
                  "an event schedule cannot read a table"});
            }
          }
          for (const auto &expression : query.expressions) {
            if (expression.kind == ExprKind::Call &&
                (expression.name.size() > 1 ||
                 (catalog && !expression.name.empty() &&
                  !builtinOperator(out.ast.dialect, expression.name, expression.nameQuoted,
                                   expression.operands.size()) &&
                  !catalog->findRoutines(context, expression.name, false).empty()))) {
              report({DiagnosticCode::InvalidQueryShape, original(expression.origin),
                      "an event schedule cannot call a stored or loadable function"});
            }
          }
        }
      }
      if (cursorQuery || cursorOpenQuery) {
        const auto &root = c->model.at(c->model.roots.front() - 1);
        const bool postgres = out.ast.dialect == Dialect::PostgreSQL;
        const bool rows = root.kind == StatementKind::Select ? !root.target && !root.selectInto &&
            std::none_of(c->model.queries.begin(), c->model.queries.end(),
                         [](const auto &query) { return query.mysqlFileOutput || query.mysqlSelectInto; })
                            : postgres && (root.postgresExplain || !root.returning.empty());
        if (c->statements.size() != 1 || !rows) {
          report({DiagnosticCode::InvalidQueryShape, node.expression,
                  postgres ? "a cursor query must return rows"
                           : "DECLARE CURSOR requires one SELECT query"});
          out.model.nodes.push_back(std::move(lowered));
          continue;
        }
        lowered.cursorArity = c->selectArity;
        if (!completionAt && cursorOpenQuery && c->selectArity) {
          const auto expected = oracleRefWidth(node.cursor->variable);
          if (expected && *expected != *c->selectArity)
            report({DiagnosticCode::InvalidQueryShape, node.expression,
                    "OPEN FOR query column count does not match the strong REF CURSOR return row"});
        }
        if (node.cursor && !root.rowLocks.empty()) {
          const auto scroll = node.cursor->cursor ? out.ast.cursors.at(node.cursor->cursor).scroll
                                                  : node.cursor->openScroll;
          if (!completionAt && scroll == PgCursorScroll::Yes)
            report({DiagnosticCode::InvalidQueryShape, node.expression, "SCROLL conflicts with row locking"});
          if (node.cursor->cursor) forUpdate.insert(node.cursor->cursor);
        }
        if (c->queryOutput && node.cursor && node.cursor->cursor) {
          checkCursorFields(*c->queryOutput, node.expression);
          auto bytes = sizeof(TableDefinition) + c->queryOutput->columns.size() * sizeof(ColumnDefinition);
          for (const auto &column : c->queryOutput->columns) bytes += column.name.size();
          if (!charge(bytes, node.origin)) return;
          const auto row = oracleRowType(c->queryOutput, node.origin);
          cursorOutputs.emplace(node.cursor->cursor, row);
          if (c->selectArity) cursorWidths.emplace(node.cursor->cursor, *c->selectArity);
          const auto related = cursorRecords.find(node.cursor->cursor);
          if (related != cursorRecords.end())
            for (auto symbol : related->second)
              out.records[symbol] = row;
          const auto types = cursorTypeUsers.find(node.cursor->cursor);
          const std::vector<std::size_t> noTypes;
          const std::vector<ProceduralSymbolId> noRecords;
          refreshAnchors(types == cursorTypeUsers.end() ? noTypes : types->second,
                         related == cursorRecords.end() ? noRecords : related->second);
        }
      }
      if (!completionAt && (out.ast.function || mySqlTrigger) && node.kind == ProceduralKind::Sql &&
          (out.ast.dialect == Dialect::MySQL || out.ast.dialect == Dialect::MariaDB)) {
        const auto &root = c->model.at(c->model.roots.front() - 1);
        const bool redirectsRows = std::any_of(c->model.queries.begin(), c->model.queries.end(),
            [](const auto &query) { return query.mysqlFileOutput || query.mysqlSelectInto; });
        const bool producesRows = (root.kind == StatementKind::Select && !root.target && !node.selectInto &&
                                   !redirectsRows) || root.kind == StatementKind::Inspect ||
            root.kind == StatementKind::Explain || !root.returning.empty();
        if (producesRows)
          report({DiagnosticCode::InvalidQueryShape, node.expression,
                  "a MySQL-family stored function or trigger cannot return a result set directly"});
      }
      if (!completionAt && node.firebirdDynamicSql && c->ok() && c->model.roots.size() == 1) {
        const auto &query = c->model.at(c->model.roots.front() - 1);
        if (query.projections.size() == 1)
          if (auto error = firebirdLiteralBindingError(
              query.expressions.at(query.projections.front().expression), *node.firebirdDynamicSql, opts))
            report({DiagnosticCode::InvalidQueryShape, node.expression, std::move(*error)});
      }
      if (!completionAt && c->ok() && (opts.checkEmbeddedSql || context.oraclePlSql)) {
        std::vector<Diagnostic> warnings;
        if (context.oraclePlSql) warnings = oracleAssociativeIteratorLiteralDiagnostics(*c, queryCatalog);
        if (opts.checkEmbeddedSql) {
          checkStatementSqlLiterals(*c, warnings, queryCatalog);
          if ((node.dynamicSqlArguments || node.oracleDynamicSql || node.firebirdDynamicSql) &&
              c->model.roots.size() == 1) {
            const auto &query = c->model.at(c->model.roots.front() - 1);
            if (query.projections.size() == 1)
              checkSqlLiteral(out.ast.dialect, opts, c->source.text(),
                              query.expressions.at(query.projections.front().expression), warnings);
          }
        }
        const auto originalOffset = [&](std::size_t offset) {
          return node.expression.begin + std::min(
              offset >= prefix.size() ? offset - prefix.size() : 0,
              node.expression.end - node.expression.begin);
        };
        for (auto &warning : warnings)
          if (out.runtimeDiagnostics.size() < opts.limits.diagnostics) {
            warning.range = {originalOffset(warning.range.begin), originalOffset(warning.range.end)};
            out.runtimeDiagnostics.push_back(std::move(warning));
          }
      }
      if (queryLoopSource) {
        auto output = c->queryOutput;
        if (oracleDynamicLoop && c->model.roots.size() == 1) {
          const auto &command = c->model.front();
          if (command.projections.size() == 1) {
            const auto &value = command.expressions.at(command.projections.front().expression);
            if (value.type != ValueType::String && value.type != ValueType::Unknown && value.type != ValueType::Null)
              report({DiagnosticCode::InvalidQueryShape, node.expression, "dynamic Oracle iterator requires a character SQL value"});
            if (value.kind == ExprKind::String && !completionAt) {
              const auto &iterand = out.ast.symbols.at(node.target);
              const auto shape = iterand.record ? proceduralRecordType(out, node.scope, node.target) : nullptr;
              std::optional<std::size_t> width;
              if (shape && shape->arityKnown) width = shape->columns.size();
              else if (!iterand.record) width = 1;
              for (auto &diagnostic : oracleIteratorLiteralDiagnostics(value, node.oracleDynamicSql->binds.size(),
                       width, opts, catalog, names))
                dynamicIteratorDiagnostic(diagnostic.code, node.expression, std::move(diagnostic.message));
            }
          }
          output.reset();
        } else if (dynamicLoop && node.target && c->model.roots.size() == 1) {
          const auto &command = c->model.at(c->model.roots.front() - 1);
          if (command.projections.size() == 1) {
            const auto &value = command.expressions.at(command.projections.front().expression);
            if (value.kind == ExprKind::String) {
              auto payload = names;
              payload.environment = SemanticEnvironment::Sql;
              payload.clearLocalSymbols();
              auto payloadOptions = opts;
              payloadOptions.describeQueryOutput = true;
              auto analysis = compile(out.ast.dialect, value.value, payloadOptions, catalog, std::move(payload));
              if (analysis->ok()) output = std::move(analysis->queryOutput);
            }
          }
        }
        if (!completionAt && node.firebirdForSelect && !node.firebirdForSelect->targets.empty() &&
            c->selectArity && *c->selectArity != node.firebirdForSelect->targets.size())
          report({DiagnosticCode::InvalidQueryShape, node.origin,
                  "FOR SELECT INTO target count does not match the query result"});
        const bool correctShape = output &&
            (out.ast.dialect != Dialect::Oracle ||
             c->model.at(c->model.roots.front() - 1).kind == StatementKind::Select);
        if (!correctShape && !dynamicLoop && !completionAt) {
          report({DiagnosticCode::InvalidQueryShape, node.expression, "FOR loop requires a row-producing query"});
        } else if (correctShape && node.oracleCursorIteration) {
          if (!completionAt && node.target && node.oracleCursorIteration->firstControl)
            for (const auto &query : c->model.queries) {
              if (std::any_of(query.expressions.begin(), query.expressions.end(), [&](const auto &value) {
                    return value.localSymbol == node.target;
                  })) {
                report({DiagnosticCode::InvalidQueryShape, node.expression,
                        "the first cursor source cannot read its uninitialized Oracle iterand"});
                break;
              }
            }
          if (!bindOracleCursorIterand(node, output)) return;
        } else if (correctShape && node.target) {
          checkCursorFields(*output, node.expression);
          const auto &scope = out.ast.scopes.at(node.loopBodyScope).origin;
          const auto &writes = recordWrites.at(node.target);
          const auto next = std::lower_bound(writes.begin(), writes.end(), scope.begin);
          const auto end = scope.end > scope.begin ? scope.end : source.size();
          if (out.ast.symbols[node.target].kind == SymbolKind::LoopRecord ||
              next == writes.end() || *next >= end) {
            auto bytes = sizeof(TableDefinition) + output->columns.size() * sizeof(ColumnDefinition);
            for (const auto &column : output->columns) bytes += column.name.size();
            if (!charge(bytes, node.origin)) return;
            out.queryLoopRecords.emplace(node.loopBodyScope, std::make_pair(node.target, std::move(output)));
          }
        }
      }
      if (mariaDb && !completionAt && c->model.roots.size() == 1) {
        std::shared_ptr<const TableDefinition> shape;
        if ((node.kind == ProceduralKind::Assign || node.kind == ProceduralKind::Declare) &&
            !node.targetField && node.target && out.ast.symbols.at(node.target).record)
          shape = proceduralRecordType(out, node.scope, node.target);
        else if (node.kind == ProceduralKind::Return && out.ast.mariaDbRowResult)
          shape = mariaDbRowShape(*out.ast.mariaDbRowResult);
        const auto &root = c->model.at(c->model.roots.front() - 1);
        if (shape && shape->complete && root.projections.size() == 1) {
          const auto &value = root.expressions.at(root.projections.front().expression);
          if (value.kind == ExprKind::Row && value.operands.size() != shape->columns.size())
            anchorDiagnostic({DiagnosticCode::InvalidQueryShape, node.expression,
                              node.kind == ProceduralKind::Return ? "ROW value width does not match the function result" :
                                                                    "ROW value width does not match the destination record"});
        }
      }
      lowered.code = std::move(c->model);
      if (out.ast.damengCalculate && !completionAt && node.kind != ProceduralKind::Sql) {
        for (const auto &query : lowered.code.queries)
          for (const auto &expression : query.expressions) {
            if (expression.query)
              report({DiagnosticCode::InvalidQueryShape, node.expression,
                      "Dameng FOR CALCULATE functions cannot use subqueries"});
            if (!catalog || expression.kind != ExprKind::Call ||
                builtinOperator(lowered.code.sourceProfile(), expression.name, expression.nameQuoted,
                                expression.argumentCount())) continue;
            const auto functions = catalog->findRoutines(query.context, expression.name, false);
            bool incompatible = false, compatibleOrUnknown = false;
            for (const auto &function : functions) {
              if (expression.argumentCount() < function.minArguments ||
                  (!function.variadic && expression.argumentCount() > function.maxArguments)) continue;
              if (function.damengCalculate == false) incompatible = true;
              else compatibleOrUnknown = true;
            }
            if (incompatible && !compatibleOrUnknown)
              report({DiagnosticCode::InvalidQueryShape, node.expression,
                      "a Dameng FOR CALCULATE function can only call system or calculation functions"});
          }
      }
      if (!completionAt && out.ast.dialect == Dialect::SQLServer && out.ast.function &&
          !lowered.code.roots.empty()) {
        const auto &root = lowered.code.at(lowered.code.roots.front() - 1);
        if (root.sqlServerExecute && root.sqlServerExecute->dynamic)
          report({DiagnosticCode::InvalidQueryShape, node.expression,
                  "T-SQL functions cannot execute dynamic batches"});
      }
      if (!completionAt && postgresSql && out.ast.function &&
          std::any_of(lowered.code.queries.begin(), lowered.code.queries.end(),
                      [](const auto &query) { return bool(query.transaction); }))
        report({DiagnosticCode::InvalidQueryShape, node.expression,
                "SQL functions cannot execute transaction control statements"});
      if (!completionAt && returnQuery) {
        const auto &query = lowered.code.at(lowered.code.roots.front() - 1);
        if (!((query.kind == StatementKind::Select && !query.target) || !query.returning.empty()))
          report({DiagnosticCode::InvalidQueryShape, node.expression,
                  "RETURN QUERY requires a row-producing statement"});
      }
      if (!completionAt && node.kind == ProceduralKind::Sql && !postgresSql && !node.selectInto &&
          !node.oracleBulkSelect &&
          (out.ast.dialect == Dialect::PostgreSQL || out.ast.dialect == Dialect::Oracle)) {
        const auto &query = lowered.code.at(lowered.code.roots.front() - 1);
        const bool damengResultSet = dameng && damengResultSetScopes.at(node.scope).value() &&
                                     !query.selectInto && !query.target;
        if (!damengResultSet && query.kind == StatementKind::Select &&
            (!node.discardRows || query.selectInto || query.target)) {
          const auto start = node.origin.begin;
          const auto keyword = source.find_first_of(" \t\n\r", start);
          report({DiagnosticCode::InvalidQueryShape,
              {start, std::min(node.expression.end, keyword)},
              node.discardRows ? "PERFORM cannot have an INTO destination"
              : out.ast.dialect == Dialect::PostgreSQL
                  ? "PL/pgSQL SELECT requires INTO; use PERFORM to discard its rows"
                  : damengTrigger ? "a Dameng trigger requires SELECT INTO"
                  : dameng ? "a Dameng function or procedure with a cursor output requires SELECT INTO"
                           : "PL/SQL SELECT requires an INTO destination"});
        }
      }
      if (node.selectInto) {
        auto &query = lowered.code.queries.at(lowered.code.roots.front() - 1);
        const bool record = selectIntoRecord;
        if (query.kind != StatementKind::Select || query.setOperation || query.valuesQuery ||
            query.tableQuery != TableQuerySyntax::None ||
            (!record && !mariaDbRecordFieldWidth &&
             std::any_of(query.projections.begin(), query.projections.end(), [&](const auto &column) {
              return query.expressions.at(column.expression).kind == ExprKind::Star;
            }))) {
          report({DiagnosticCode::UnsupportedSyntax, node.selectInto->origin,
                                    "routine SELECT INTO requires an explicit scalar output list"});
        } else if (!record && !mariaDbRecordFieldWidth && query.projections.size() != node.selectInto->targets.size()) {
          report({DiagnosticCode::InvalidQueryShape, node.selectInto->origin,
                                    "SELECT INTO variable count does not match the output columns"});
        } else {
          const bool wrongWidth = checkRecordWidth && c->selectArity && *c->selectArity != selectIntoRecordShape->columns.size();
          if (wrongWidth)
            anchorDiagnostic({DiagnosticCode::InvalidQueryShape, node.selectInto->origin,
                              "SELECT INTO output width does not match the destination record"});
          if ((!wrongWidth || mariaDb) && std::none_of(node.selectInto->targets.begin(), node.selectInto->targets.end(),
                                                      [](auto id) { return id == 0; })) {
            query.selectInto = node.selectInto;
            query.selectInto->recordTarget = record;
            query.selectInto->mariaDbRecordFieldWidth = mariaDbRecordFieldWidth;
          }
        }
      }
      if(!charge(lowered.code.types.accountedBytes(),node.origin))return;
      for (auto &q : lowered.code.queries) {
        if (!charge(sizeof(q) + q.expressions.size() * sizeof(ModelExpression) +
                        q.context.locals.size() * sizeof(ExternalSymbol) +
                        q.context.routines.size() * sizeof(RoutineDefinition),
                    node.origin))
          return;
        for (const auto &local : q.context.locals)
          for (const auto &part : local.name)
            if (!charge(sizeof(part) + part.size(), node.origin))
              return;
        for (const auto &e : q.expressions) {
          if (!charge(e.value.size() + e.operands.size() * sizeof(ExprId)+
                      (e.castType?typeSyntaxBytes(*e.castType):0)+(e.interval?sizeof(IntervalSpec):0),node.origin))
            return;
          for (const auto &part : e.name)
            if (!charge(sizeof(part) + part.size(), node.origin))
              return;
        }
        const auto shiftRange = [&](SourceRange range) {
          const auto absolute = [&](std::size_t offset) {
            return node.expression.begin + std::min(node.expression.end - node.expression.begin,
                offset >= prefix.size() ? offset - prefix.size() : 0);
          };
          return SourceRange{absolute(range.begin), absolute(range.end)};
        };
        if (!completionAt && q.context.oraclePlSql && (!q.returningInto.empty() || !q.oracleBulkSelectInto.empty())) {
          const bool bulkSelect = !q.oracleBulkSelectInto.empty();
          const auto &destinations = bulkSelect ? q.oracleBulkSelectInto : q.returningInto;
          const auto expected = bulkSelect ? c->selectArity : std::optional<std::size_t>{q.returning.size()};
          checkOracleOutput(node.scope, bulkSelect ? "SELECT BULK COLLECT INTO" : "RETURNING INTO",
              bulkSelect || q.oracleBulkReturning, destinations.size(), expected, [&](std::size_t position) {
                const auto &value = q.expressions.at(destinations[position]);
                return OracleOutputBinding{&value, &lowered.code.types.get(value.sqlType), shiftRange(value.origin)};
              });
        }
        const auto declaredBatchScalar = [&](std::string_view name) {
          return out.ast.anonymousBlock && sqlServerScalarIndex(q.context, name).has_value();
        };
        if (q.sqlServerScalarAssignment && !q.sqlServerScalarAssignment->localSymbol && !completionAt) {
          const auto &target = q.sqlServerScalarAssignment->variable;
          if (!declaredBatchScalar(target.name))
            report({DiagnosticCode::UnknownColumn, shiftRange(target.origin),
                    "undeclared procedural variable: " + target.name});
        }
        if (q.sqlServerAssignsFromSelect())
          for (auto &projection : q.projections) {
            const auto &source = *projection.sqlServerAssignment;
            if (!charge(sizeof(source) + source.variable.name.size(), node.origin)) return;
            auto assignment = std::make_shared<ModelSqlServerScalarAssignment>(source);
            auto &target = assignment->variable;
            target.origin = shiftRange(target.origin);
            if (!completionAt && !assignment->localSymbol && !declaredBatchScalar(target.name))
              report({DiagnosticCode::UnknownColumn, target.origin, "undeclared procedural variable: " + target.name});
            projection.sqlServerAssignment = std::move(assignment);
          }
        q.origin = shiftRange(q.origin);
        if (q.sqlServerCursor && !completionAt) {
          const auto &cursor = *q.sqlServerCursor;
          const auto check = [&](std::uint32_t id, SourceRange range, const std::string &name) {
            if (!id)
              report({DiagnosticCode::UnknownColumn, shiftRange(range),
                      "undeclared Transact-SQL cursor operand: " + name});
          };
          if (cursor.reference == CursorReferenceKind::Variable) {
            check(cursor.localSymbol, cursor.nameOrigin, cursor.name);
            if (cursor.localSymbol) {
              const auto &type = out.ast.symbols.at(cursor.localSymbol).type;
              if (type.name.size() != 1 || asciiUpper(type.name[0]) != "CURSOR")
                report({DiagnosticCode::InvalidQueryShape, shiftRange(cursor.nameOrigin),
                        "expected a Transact-SQL variable of type CURSOR"});
            }
          }
          if (cursor.offsetVariable) {
            check(cursor.offsetSymbol, cursor.offsetOrigin, *cursor.offsetVariable);
            if (cursor.offsetSymbol) {
              const auto &type = out.ast.symbols.at(cursor.offsetSymbol).type;
              if (type.name.size() == 1 && asciiUpper(type.name[0]) != "INT" &&
                  asciiUpper(type.name[0]) != "INTEGER" && asciiUpper(type.name[0]) != "SMALLINT" &&
                  asciiUpper(type.name[0]) != "TINYINT")
                report({DiagnosticCode::InvalidQueryShape, shiftRange(cursor.offsetOrigin),
                        "cursor offset variable must be tinyint, smallint, or int"});
            }
          }
          for (std::size_t i = 0; i < cursor.destinations.size(); ++i)
            check(cursor.destinationSymbols.at(i), cursor.destinationOrigins.at(i), cursor.destinations[i]);
        }
        if (q.currentOf) {
          auto &reference = *q.currentOf;
          reference.origin = shiftRange(reference.origin);
          reference.nameOrigin = shiftRange(reference.nameOrigin);
          if (!completionAt && out.ast.firebirdModule) {
            for (auto owner = node.scope; owner && !reference.localSymbol; owner = out.ast.scopes.at(owner).parent)
              for (const auto cursor : out.ast.scopes.at(owner).cursors)
                if (const auto &definition = out.ast.cursors.at(cursor); definition.name == reference.name) {
                  reference.localSymbol = definition.firebirdRecord;
                  break;
                }
            if (!reference.localSymbol)
              report({DiagnosticCode::InvalidQueryShape, reference.nameOrigin,
                      "undeclared Firebird cursor: " + reference.name});
          } else if (!completionAt && out.ast.dialect == Dialect::Oracle) {
            ProceduralCursorId bound = 0;
            for (auto scope = node.scope; scope && !bound; scope = out.ast.scopes[scope].parent)
              for (const auto id : out.ast.scopes[scope].cursors)
                if (out.ast.cursors[id].origin.end <= reference.nameOrigin.begin &&
                    out.ast.cursors[id].name == reference.name) {
                  bound = id;
                  break;
                }
            if (!bound)
              report({DiagnosticCode::InvalidQueryShape, reference.nameOrigin,
                      "undeclared Oracle cursor: " + reference.name});
            else if (!forUpdate.count(bound) && cursorOutputs.count(bound))
              report({DiagnosticCode::InvalidQueryShape, reference.nameOrigin,
                      "WHERE CURRENT OF requires an Oracle FOR UPDATE cursor"});
          }
        }
        if (!completionAt && node.firebirdProcedureCall && node.firebirdReturningInto &&
            q.id == lowered.code.roots.front() && !q.routine.empty()) {
          const auto package = q.routine.size() == 2 ? q.routine.front() : std::string{};
          std::shared_ptr<const TableDefinition> output;
          for (const auto &definition : context.routines)
            if (definition.procedure && definition.name == q.routine.back() && definition.packageName == package)
              output = definition.tableResult;
          if (!output && queryCatalog) {
            const auto definitions = queryCatalog->findRoutines(context, q.routine, true);
            if (definitions.size() == 1) output = definitions.front().tableResult;
          }
          if (output && output->arityKnown && output->columns.size() != node.firebirdReturningInto->targets.size())
            report({DiagnosticCode::InvalidQueryShape, node.firebirdReturningInto->origin,
                    "RETURNING_VALUES target count does not match the Firebird procedure outputs"});
        }
        if (!completionAt && node.firebirdReturningInto && q.id == lowered.code.roots.front() &&
            !q.returning.empty() && std::none_of(q.returning.begin(), q.returning.end(), [&](const auto &projection) {
              return q.expressions.at(projection.expression).kind == ExprKind::Star;
            }) && q.returning.size() != node.firebirdReturningInto->targets.size())
          report({DiagnosticCode::InvalidQueryShape, node.firebirdReturningInto->origin,
                  "RETURNING INTO target count does not match the Firebird write result"});
        for (auto &e : q.expressions) {
          if(e.castType) {
            auto syntax=*e.castType;
            syntax.origin = shiftRange(syntax.origin);
            e.castType=std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(syntax));
          }
          e.origin = shiftRange(e.origin);
          if (e.kind == ExprKind::OracleCursorAttribute && !completionAt) {
            if (q.id != lowered.code.roots.front()) {
              report({DiagnosticCode::InvalidQueryShape, e.origin,
                      "cursor attributes are only available in PL/SQL expressions"});
            } else if (e.name.front() != "SQL") {
              bool visibleCursor = false, shadowed = false;
              for (auto scope = node.scope; scope && !shadowed; scope = out.ast.scopes[scope].parent) {
                for (auto id : out.ast.scopes[scope].symbols) {
                  const auto &symbol = out.ast.symbols[id];
                  if (!routineSymbolVisible(symbol, e.origin.begin) || symbol.name != e.name.front()) continue;
                  shadowed = true;
                  if (oracleRefcursor(symbol)) {
                    e.localSymbol = id;
                    visibleCursor = true;
                  }
                  break;
                }
                if (shadowed) break;
                for (auto id : out.ast.scopes[scope].cursors) {
                  if ((++scopeVisits & 127u) == 0 && opts.shouldStop && opts.shouldStop())
                    throw CompilationAborted{};
                  const auto &cursor = out.ast.cursors[id];
                  if (cursor.origin.end <= e.origin.begin && cursor.name == e.name.front()) {
                    visibleCursor = true;
                    break;
                  }
                }
                if (visibleCursor) break;
              }
              if (!visibleCursor)
                report({DiagnosticCode::InvalidQueryShape, e.origin,
                        std::string(out.ast.edbSpl ? "undeclared SPL cursor or cursor variable: "
                                                   : "undeclared Oracle cursor or cursor variable: ") + e.name.front()});
            }
          }
          if (e.kind != ExprKind::Name && e.kind != ExprKind::Parameter)
            continue;
          const bool tsqlLocal = out.ast.dialect == Dialect::SQLServer &&
              e.kind == ExprKind::Parameter && !e.value.empty() && e.value.front() == '@';
          const bool pgPositional = out.ast.dialect == Dialect::PostgreSQL &&
              e.kind == ExprKind::Parameter && !e.value.empty() && e.value.front() == '$';
          const bool firebirdLocal = q.context.firebirdPsql && e.kind == ExprKind::Parameter;
          if (out.ast.dialect == Dialect::SQLServer &&
              (!tsqlLocal || e.sqlServerScalar || sqlServerLocalTable(q.context, e.value) ||
               (out.ast.anonymousBlock && !q.context.sqlServerScalarsComplete)))
            continue;
          if (e.binding || e.rowBinding || e.localSymbol || e.oracleIteratorSymbol ||
              e.outputColumn || !e.coalescedBindings.empty())
            continue;
          // The SQL binder handles columns in its relation scopes. Missing
          // catalog metadata can leave those names unresolved by design.
          const bool localOnly = out.ast.dialect != Dialect::PostgreSQL ||
              (q.id == lowered.code.roots.front() && q.tables.empty());
          if (tsqlLocal || pgPositional || firebirdLocal ||
              (localOnly && q.context.environment != SemanticEnvironment::Sql && !e.name.empty()))
            report(
                {DiagnosticCode::UnknownColumn, e.origin,
                 "undeclared procedural variable: " +
                 source.substr(e.origin.begin, e.origin.end - e.origin.begin)});
        }
      }
    }
    if (!completionAt && node.oracleForall) checkForall(node);
    out.model.nodes.push_back(std::move(lowered));
  }
  if (!completionAt && postgresSql && out.ast.function &&
      out.ast.postgresBody != PostgresRoutineBody::SqlReturn && out.ast.body &&
      (out.ast.result.name.empty() || out.ast.result.name.back() != "void") &&
      out.diagnostics.empty()) {
    const auto &block = out.ast.nodes.at(out.ast.body);
    bool returnsRows = false;
    if (!block.children.empty()) {
      const auto &last = out.model.nodes.at(block.children.back());
      returnsRows = last.syntax.kind == ProceduralKind::Return;
      if (!returnsRows && !last.code.roots.empty()) {
        const auto &root = last.code.at(last.code.roots.back() - 1);
        returnsRows = (root.kind == StatementKind::Select && !root.target) || !root.returning.empty();
      }
    }
    if (!returnsRows)
      report({DiagnosticCode::InvalidQueryShape, block.origin,
              "a non-void SQL function must end with a row-producing statement"});
  }
}

void checkCursorRuntime(RoutineCompilation &out, const LanguageOptions &options) {
  if (!out.ok() || (!mysql(out.ast.dialect) && !out.ast.firebirdModule) || out.ast.cursors.size() <= 1)
    return;
  using Kind = ProceduralKind;
  auto warn = [&](SourceRange origin, std::string reason) {
    if (out.runtimeDiagnostics.size() < std::max<std::size_t>(1, options.limits.diagnostics))
      out.runtimeDiagnostics.push_back({DiagnosticCode::CursorRuntime, origin, std::move(reason)});
  };
  std::vector<std::optional<std::size_t>> widths(out.ast.cursors.size());
  for (const auto &node : out.model.nodes) {
    if (node.syntax.kind == Kind::CursorDeclare)
      widths.at(node.syntax.cursor->cursor) = node.cursorArity;
    if (node.syntax.kind == Kind::CursorFetch && !out.ast.firebirdModule) {
      const auto &use = *node.syntax.cursor;
      std::optional<std::size_t> targets = use.targets.size();
      const bool row = out.ast.dialect == Dialect::MariaDB && use.targets.size() == 1 &&
          out.ast.symbols.at(use.targets.front()).record;
      if (row) {
        const auto record = proceduralRecordType(out, node.syntax.scope, use.targets.front());
        targets = record && record->complete ? std::optional<std::size_t>{record->columns.size()} : std::nullopt;
      }
      if (const auto width = widths.at(use.cursor); width && targets && *width != *targets)
        warn(use.origin, "FETCH expects " + std::to_string(*width) +
             (row ? " target fields for this cursor, found " : " target variables for this cursor, found ") +
             std::to_string(*targets));
    }
  }

  // Facts describe execution reaching a node. An absent cursor state is unknown.
  // Drop facts at operations or control-flow joins that could change them.
  enum class State { Closed, Open };
  using States = std::map<ProceduralCursorId, State>;
  const auto &nodes = out.ast.nodes;
  std::size_t budget = 250000;
  const auto charge = [&](std::size_t count = 1) {
    if (options.shouldStop && options.shouldStop())
      throw CompilationAborted{};
    if (count > budget) {
      budget = 0;
      return false;
    }
    budget -= count;
    return true;
  };
  const auto affectsSession = [&](std::uint32_t id) {
    for (const auto &q : out.model.nodes.at(id).code.queries)
      if (q.transaction || q.kind == StatementKind::Call ||
          q.transactionEffect == TransactionEffect::ImplicitCommit ||
          q.transactionEffect == TransactionEffect::Dynamic)
        return true;
    return false;
  };
  // Exception handlers can run implicitly, so exclude any cursor they can change.
  const auto invalidate = [&](auto &&self, std::uint32_t id, States &states) -> bool {
    if (!charge()) return false;
    const auto &node = nodes.at(id);
    if (affectsSession(id)) states.clear();
    if (node.kind == Kind::CursorOpen || node.kind == Kind::CursorClose)
      states.erase(node.cursor->cursor);
    for (auto child : node.children)
      if (!self(self, child, states)) return false;
    for (auto child : node.otherwise)
      if (!self(self, child, states)) return false;
    return true;
  };
  States trackable;
  for (const auto &cursor : out.ast.cursors)
    if (cursor.id) trackable.emplace(cursor.id, State::Closed);
  std::vector<bool> hasContinueHandler(out.ast.scopes.size());
  std::vector<bool> hasExitHandler(out.ast.scopes.size());
  for (std::uint32_t id = 1; id < nodes.size(); ++id) {
    const auto &node = nodes[id];
    if (node.kind != Kind::MySqlHandler) continue;
    if (!invalidate(invalidate, id, trackable))
      return;
    if (node.mysqlHandlerMode == MySqlHandlerMode::Continue)
      hasContinueHandler[node.scope] = true;
    else
      hasExitHandler[node.scope] = true;
  }
  for (const auto &scope : out.ast.scopes)
    if (hasContinueHandler[scope.parent]) hasContinueHandler[scope.id] = true;

  const auto intersect = [](States &left, const States &right) {
    for (auto it = left.begin(); it != left.end();) {
      auto other = right.find(it->first);
      if (other == right.end() || other->second != it->second)
        it = left.erase(it);
      else
        ++it;
    }
  };
  std::vector<std::optional<States>> blockExits(out.ast.scopes.size());
  const auto visit = [&](auto &&self, std::uint32_t id, States &states) -> bool {
    if (!charge()) return false;
    const auto &node = nodes.at(id);
    const auto list = [&](const auto &children, States &facts) {
      for (auto child : children)
        if (!self(self, child, facts)) return false;
      return true;
    };
    if (node.cursor) {
      const auto &use = *node.cursor;
      if (!trackable.count(use.cursor)) return true;
      const auto current = states.find(use.cursor);
      const auto &name = out.ast.cursors.at(use.cursor).name;
      if (node.kind == Kind::CursorDeclare) {
        states[use.cursor] = State::Closed;
      } else if (node.kind == Kind::CursorOpen) {
        if (current != states.end() && current->second == State::Open)
          warn(use.origin, "cursor is already open: " + name);
        else if (hasContinueHandler[node.scope])
          // Control could resume at the next statement after a failed OPEN.
          states.erase(use.cursor);
        else
          states[use.cursor] = State::Open;
      } else {
        if (current != states.end() && current->second == State::Closed)
          warn(use.origin, "cursor is not open: " + name);
        if (node.kind == Kind::CursorClose)
          states[use.cursor] = State::Closed;
      }
      return true;
    }
    switch (node.kind) {
    case Kind::Block: {
      bool next=list(node.children,states);
      if (auto &exit=blockExits.at(node.scope);exit) {
        if (next) intersect(states,*exit);
        else states=std::move(*exit);
        exit.reset();
        next=true;
      }
      for (auto cursor : out.ast.scopes.at(node.scope).cursors) states.erase(cursor);
      // An EXIT handler can bypass any cursor operations left in this block.
      return next && (!hasExitHandler[node.scope] || invalidate(invalidate, id, states));
    }
    case Kind::If:
    case Kind::Case: {
      if (!charge(states.size())) return false;
      auto joined = states;
      bool reachable = list(node.otherwise, joined);
      const auto merge = [&](const auto &branch) {
        if (!charge(states.size())) return;
        auto path = states;
        if (!branch(path)) return;
        if (reachable) intersect(joined, path);
        else joined = std::move(path);
        reachable = true;
      };
      if (node.kind == Kind::If)
        merge([&](States &path) { return list(node.children, path); });
      else
        for (auto child : node.children)
          merge([&](States &path) { return self(self, child, path); });
      states = std::move(joined);
      return reachable && budget != 0;
    }
    case Kind::CaseWhen:
      return list(node.children, states);
    case Kind::Loop: case Kind::While: case Kind::Repeat: {
      for (auto child : node.children)
        if (!invalidate(invalidate, child, states)) return false;
      if (!charge(states.size())) return false;
      auto iteration = states;
      list(node.children, iteration);
      return budget != 0;
    }
    case Kind::MySqlHandler:
      return true;
    case Kind::MySqlSignal: case Kind::MySqlResignal:
      states.clear();
      return true;
    case Kind::Exit:
      if (node.blockTarget) {
        if (!charge(states.size()+1)) return false;
        auto &exit=blockExits.at(node.blockTarget);
        if (exit) intersect(*exit,states);
        else exit=states;
      }
      return false;
    case Kind::Return: case Kind::Continue: case Kind::FirebirdExit:
      return false;
    default:
      if (affectsSession(id)) states.clear();
      return true;
    }
  };
  States initial;
  visit(visit, out.ast.body, initial);
}

void checkPreparedRuntime(RoutineCompilation &out,const LanguageOptions &options) {
  using Kind=ProceduralKind;
  if (!out.ok() || (out.ast.dialect!=Dialect::MySQL && out.ast.dialect!=Dialect::MariaDB))
    return;
  const auto rootStatement=[](const ProceduralModelNode &node)->const ModelStatement * {
    return node.code.roots.empty()?nullptr:&node.code.at(node.code.roots.front()-1);
  };
  const auto containsPrepare=std::any_of(out.model.nodes.begin(),out.model.nodes.end(),[&](const auto &node) {
    const auto *query=rootStatement(node);
    return query && bool(query->prepared);
  });
  if (!containsPrepare) return;
  ScriptContext context(out.ast.dialect,nullptr);
  // Session handles can survive CALL, but the details are unknowable if
  // branches, loops or handlers reach an instruction by different paths.
  const auto visit=[&](auto &&self,std::uint32_t id)->bool {
    if (options.shouldStop && options.shouldStop()) throw CompilationAborted{};
    const auto &node=out.model.nodes.at(id);
    const auto &syntax=node.syntax;
    if (syntax.kind==Kind::Block) {
      const bool handlers=std::any_of(syntax.children.begin(),syntax.children.end(),[&](auto child) {
        return out.model.nodes.at(child).syntax.kind==Kind::MySqlHandler;
      });
      if (handlers) context.invalidate();
      else
        for (auto child:syntax.children)
          if (!self(self,child)) return false;
    } else if (syntax.kind==Kind::Sql) {
      const auto *query=rootStatement(node);
      if (!query) return true;
      if (query->prepared) {
        if (auto diagnostic=context.observe(node.code,query->id)) {
          if (diagnostic->code==DiagnosticCode::InvalidQueryShape &&
              out.runtimeDiagnostics.size()<std::max<std::size_t>(1,options.limits.diagnostics)) {
            diagnostic->code=DiagnosticCode::PreparedRuntime;
            diagnostic->range=syntax.expression;
            out.runtimeDiagnostics.push_back(std::move(*diagnostic));
          }
          context.invalidate();
        }
      } else if (query->kind==StatementKind::Call) context.invalidate();
    } else if (syntax.kind==Kind::Return || syntax.kind==Kind::Exit || syntax.kind==Kind::Continue) {
      return false;
    } else if (syntax.kind==Kind::If || syntax.kind==Kind::Case || syntax.kind==Kind::Loop ||
               syntax.kind==Kind::While || syntax.kind==Kind::Repeat ||
               syntax.kind==Kind::MySqlSignal || syntax.kind==Kind::MySqlResignal) {
      context.invalidate();
    }
    return true;
  };
  visit(visit,out.ast.body);
}
} // namespace
bool isRoutineStart(Dialect dialect, const std::vector<Token> &tokens, std::size_t index) {
  return isRoutineStart(DialectProfile{dialect}, tokens, index);
}
bool isRoutineStart(DialectProfile profile, const std::vector<Token> &tokens, std::size_t index) {
  if (hasFeatureGrammar(profile, SqlFeature::DuckDbMacros)) return false;
  const auto dialect = profile.dialect;
  const auto keyword = [&](std::size_t i, std::string_view word) {
    return i < tokens.size() && tokens[i].kind == TokenKind::Word &&
           asciiUpper(tokens[i].value) == word;
  };
  if (dialect == Dialect::PostgreSQL && keyword(index, "DO")) return true;
  if (profile.extension == SqlExtension::EdbAdvancedServer && edbSplBlockStart(tokens, index)) return true;
  if (dialect == Dialect::Firebird && keyword(index, "EXECUTE")) return keyword(index + 1, "BLOCK");
  if (profile.extension == SqlExtension::MariaDbOracle) {
    if (keyword(index, "DECLARE")) return true;
    if (keyword(index, "BEGIN") && index + 1 < tokens.size() &&
        tokens[index + 1].kind != TokenKind::End && tokens[index + 1].value != ";" &&
        !keyword(index + 1, "WORK")) return true;
  }
  if (dialect == Dialect::Oracle) {
    if (keyword(index, "BEGIN") || keyword(index, "DECLARE")) return true;
    const auto symbol = [&](std::size_t i, std::string_view spelling) {
      return i < tokens.size() && tokens[i].kind == TokenKind::Symbol &&
             tokens[i].value == spelling;
    };
    if (symbol(index, "<") && symbol(index + 1, "<") &&
        symbol(index + 3, ">") && symbol(index + 4, ">") &&
        (keyword(index + 5, "BEGIN") || keyword(index + 5, "DECLARE")))
      return true;
  }
  const bool tsql = dialect == Dialect::SQLServer;
  const bool firebird = dialect == Dialect::Firebird;
  const bool alteringEvent = mysqlEventDialect(dialect) && keyword(index, "ALTER");
  if (keyword(index, "CREATE")) {
    ++index;
    if (keyword(index, "OR")) {
      if (!keyword(index + 1, tsql || firebird ? "ALTER" : "REPLACE"))
        return false;
      index += 2;
    }
  } else if (((tsql || firebird) && keyword(index, "ALTER")) ||
             (firebird && keyword(index, "RECREATE")) || alteringEvent) {
    ++index;
  } else {
    return false;
  }
  if (mysql(dialect) && mysqlLoadableFunctionAhead(tokens,index)) return false;
  if (mysql(dialect) && keyword(index,"DEFINER")) {
    const auto symbol=[&](std::size_t i,std::string_view value) {
      return i<tokens.size() && tokens[i].kind==TokenKind::Symbol && tokens[i].value==value;
    };
    const auto accountPart=[&](std::size_t i) {
      return i<tokens.size() && (tokens[i].kind==TokenKind::Word ||
          tokens[i].kind==TokenKind::Identifier || tokens[i].kind==TokenKind::String);
    };
    if (!symbol(++index,"=") || !accountPart(++index)) return false;
    if (keyword(index,"CURRENT_USER")) {
      ++index;
      if (symbol(index,"(") && symbol(index+1,")")) index+=2;
    } else {
      ++index;
      if (symbol(index,"@")) {
        if (!accountPart(++index)) return false;
        ++index;
      }
    }
  }
  if (profile.extension == SqlExtension::EdbAdvancedServer && keyword(index, "PACKAGE") && keyword(index + 1, "BODY"))
    return true;
  if (dialect == Dialect::Oracle || profile.extension == SqlExtension::HighGo) {
    const auto package = index + (keyword(index, "EDITIONABLE") || keyword(index, "NONEDITIONABLE") ? 1 : 0);
    if (keyword(package, "PACKAGE") && keyword(package + 1, "BODY")) return true;
  }
  if (mysqlEventDialect(dialect) && keyword(index, "EVENT")) return true;
  if (alteringEvent) return false;
  if (mysqlEventDialect(dialect) && profile.extension == SqlExtension::None && keyword(index, "TRIGGER")) return true;
  return keyword(index, "FUNCTION") || keyword(index, "PROCEDURE") ||
         ((firebird || profile.extension == SqlExtension::Dameng) && keyword(index, "TRIGGER")) ||
         (tsql && keyword(index, "PROC"));
}
RoutineCompilation parseRoutineForCompletion(Dialect dialect, std::string source,
                                             LanguageOptions options, RoutineCompletionSite *site, bool sqlServerBatch,
                                             const CatalogSnapshot *catalog, const NameResolutionContext *resolution) {
  if (source.size() > options.limits.sourceBytes) {
    RoutineCompilation result;
    result.diagnostics.push_back({DiagnosticCode::ResourceLimit, {}, "routine source limit exceeded"});
    return result;
  }
  if (const auto diagnostic = unavailableRoutine(dialect, options, source.size())) {
    RoutineCompilation result;
    result.diagnostics.push_back(*diagnostic);
    return result;
  }
  return RoutineParser(dialect, std::move(source), std::move(options), true, site, catalog, resolution).parse(sqlServerBatch);
}
RoutineCompilation compileRoutineForCompletion(Dialect dialect, std::string source, LanguageOptions options,
                                              const CatalogSnapshot *catalog, NameResolutionContext names,
                                              std::size_t cursor, RoutineCompletionSite *site, NameCompletionProbe *probe,
                                              bool sqlServerBatch) {
  auto result = parseRoutineForCompletion(dialect, source, options, site, sqlServerBatch, catalog, &names);
  lower(result, source, options, catalog, std::move(names), cursor, probe, site);
  return result;
}
RoutineDefinition oracleRecordSignature(const RoutineAst &ast, OracleRecordTypeId id) {
  const auto &definition = ast.oracleRecordTypes.at(id);
  RoutineDefinition signature;
  signature.name = definition.name;
  signature.kind = RoutineKind::Scalar;
  signature.proceduralScope = definition.scope;
  signature.proceduralLabel = ast.scopes.at(definition.scope).label;
  signature.oracleRecordType = id;
  auto fields = std::make_shared<std::vector<RoutineFormalParameter>>();
  for (const auto &field : definition.fields)
    fields->push_back({field.name, true, false, true,
                      field.type.name.empty() ? std::string{} : field.type.name.back(),
                      false, field.notNull});
  signature.maxArguments = fields->size();
  signature.parameters = std::move(fields);
  return signature;
}

RoutineDefinition oracleCollectionSignature(const RoutineAst &ast, OracleCollectionTypeId id) {
  const auto &definition = ast.oracleCollectionTypes.at(id);
  RoutineDefinition signature;
  signature.name = definition.name;
  signature.kind = RoutineKind::Scalar;
  signature.proceduralScope = definition.scope;
  signature.proceduralLabel = ast.scopes.at(definition.scope).label;
  if (definition.index) signature.oracleAssociativeType = id;
  signature.variadic = true;
  // The VARRAY bound is enforced when the constructor runs.
  signature.maxArguments = std::numeric_limits<std::size_t>::max();
  SqlType result;
  result.opaqueName = {definition.name};
  signature.sqlType = std::make_shared<const SqlType>(std::move(result));
  return signature;
}
RoutineDefinition oracleLocalSignature(const RoutineAst &ast, const OracleLocalSubprogram &local) {
  const auto &member = local.declaration;
  RoutineDefinition signature;
  signature.name = member.name;
  signature.proceduralScope = local.enclosingScope;
  signature.proceduralLabel = ast.scopes.at(local.enclosingScope).label;
  signature.procedure = !member.function;
  signature.kind = signature.procedure ? RoutineKind::Procedure : RoutineKind::Scalar;
  if (member.function && member.result.anchor == TypeAnchor::None) {
    const auto declared = resolveDeclaredType(member.result, Dialect::Oracle, TypeUse::Signature);
    signature.resultType = valueCategory(declared.type);
    signature.sqlType = std::make_shared<const SqlType>(declared.type);
  }
  auto parameters = std::make_shared<std::vector<RoutineFormalParameter>>();
  for (const auto id : member.parameters) {
    const auto &parameter = ast.symbols.at(id);
    const bool optional = parameter.initializer.end > parameter.initializer.begin;
    if (!optional) ++signature.minArguments;
    parameters->push_back({parameter.name, optional, false, true,
        parameter.type.name.empty() ? std::string{} : parameter.type.name.back()});
  }
  signature.maxArguments = parameters->size();
  signature.parameters = std::move(parameters);
  return signature;
}

RoutineDefinition routineSignature(const RoutineAst &ast) {
  RoutineDefinition result;
  result.postgresStrict = ast.postgresStrict;
  result.name = ast.name.empty() ? std::string{} : ast.name.back();
  result.procedure = !ast.function;
  result.kind = ast.function ? RoutineKind::Scalar : RoutineKind::Procedure;
  if (ast.extension == SqlExtension::Dameng && ast.function)
    result.damengCalculate = ast.damengCalculate.has_value();
  if (ast.postgresTrigger)
    result.kind = RoutineKind::TriggerFunction;
  else if (ast.postgresEventTrigger)
    result.kind = RoutineKind::EventTriggerFunction;
  if (ast.postgresSetReturning)
    result.kind = RoutineKind::TableFunction;
  if (ast.oracleSqlMacro)
    result.oracleSqlMacro = ast.oracleSqlMacro->kind;
  result.minArguments = result.maxArguments = 0;
  const bool nativeTypes = ast.extension == SqlExtension::MariaDbOracle || ast.extension == SqlExtension::EdbAdvancedServer;
  const DialectProfile signatureProfile{ast.dialect, nativeTypes ? ast.extension : SqlExtension::None};
  if (ast.function && ast.result.anchor == TypeAnchor::None) {
    result.sqlType = std::make_shared<const SqlType>(
        resolveDeclaredType(ast.result, signatureProfile, TypeUse::Signature).type);
    if (nativeTypes) result.resultType = valueCategory(*result.sqlType);
    else result.resultType = ast.result.arrayDimensions ? ValueType::Unknown : typeCategory(ast.result.name, ast.dialect);
  }
  if (ast.firebirdModule && result.procedure && !ast.firebirdModule->trigger) {
    if (std::any_of(ast.nodes.begin(), ast.nodes.end(), [](const auto &node) {
          return node.kind == ProceduralKind::FirebirdSuspend;
        })) result.kind = RoutineKind::TableFunction;
    auto shape = std::make_shared<TableDefinition>();
    shape->name = result.name;
    for (const auto id : ast.firebirdModule->outputs) {
      const auto &column = ast.symbols.at(id);
      const auto type = resolveDeclaredType(column.type, ast.dialect, TypeUse::Signature).type;
      shape->columns.push_back({column.name, valueCategory(type), std::make_shared<const SqlType>(type)});
    }
    result.tableResult = std::move(shape);
  }
  if (ast.postgresSetReturning) {
    auto shape = std::make_shared<TableDefinition>();
    shape->name = result.name;
    for (const auto &column : ast.postgresOutputColumns) {
      ColumnDefinition definition;
      definition.name = column.name;
      if (column.type.anchor == TypeAnchor::None) {
        const auto type = resolveDeclaredType(column.type, signatureProfile, TypeUse::Signature).type;
        definition.type = valueCategory(type);
        definition.sqlType = std::make_shared<const SqlType>(std::move(type));
      }
      shape->columns.push_back(std::move(definition));
    }
    if (shape->columns.empty() && result.sqlType && result.sqlType->family != TypeFamily::Unknown &&
        result.sqlType->opaqueName.empty())
      shape->columns.push_back({result.name, result.resultType, result.sqlType});
    if (!shape->columns.empty()) result.tableResult = std::move(shape);
  }
  auto parameters = std::make_shared<std::vector<RoutineFormalParameter>>();
  for (auto id : ast.parameters) {
    if (id >= ast.symbols.size()) return result;
    const auto &parameter = ast.symbols[id];
    if (ast.dialect == Dialect::PostgreSQL && ast.function && parameter.mode == ParameterMode::Out)
      continue;
    const bool hasDefault = parameter.initializer.end > parameter.initializer.begin ||
        (parameter.sqlServerReadOnly && result.procedure);
    if (!hasDefault) ++result.minArguments;
    ++result.maxArguments;
    auto &formal = parameters->emplace_back(RoutineFormalParameter{parameter.name, hasDefault, parameter.postgresVariadic});
    result.variadic |= parameter.postgresVariadic;
    if (parameter.sqlServerReadOnly) {
      formal.sqlServerReadOnly = true;
      formal.sqlServerTableType = parameter.sqlServerDeclaredTableType;
      for (const auto &part : parameter.type.name) {
        if (!formal.typeName.empty()) formal.typeName += '.';
        formal.typeName += part;
      }
    }
    if (ast.oracleSqlMacro && parameter.type.anchor == TypeAnchor::None)
      formal.oracleMacroOperand = oracleMacroOperandKind(parameter.type.name);
  }
  result.parameters = std::move(parameters);
  return result;
}
SqlServerControlBatch compileSqlServerControlBatch(const std::string &source, LanguageOptions opts,
                                                  const CatalogSnapshot *catalog, NameResolutionContext names) {
  SqlServerControlBatch result;
  result.procedure = RoutineParser(Dialect::SQLServer, source, opts).parse(true);
  if (result.procedure.ok() && result.procedure.ast.nodes.size() <= 128) {
    result.leafResults.resize(result.procedure.ast.nodes.size());
    lower(result.procedure, source, opts, catalog, std::move(names), {}, nullptr, nullptr, &result.leafResults);
  }
  return result;
}

RoutineCompilation compileRoutinePrefix(Dialect d, std::string source,
                                        LanguageOptions opts,
                                        const CatalogSnapshot *catalog,
                                        NameResolutionContext names, bool sqlServerBatch) {
  RoutineCompilation out;
  if (d == Dialect::SQLServer)
    if (const auto *script = dynamic_cast<const ScriptContext *>(catalog))
      script->applyLanguageOptions(opts);
  if (sqlServerBatch) names.sqlServerScalarsComplete = true;
  if (source.size() > opts.limits.sourceBytes) {
    out.diagnostics.push_back(
        {DiagnosticCode::ResourceLimit, {}, "routine source limit exceeded"});
    return out;
  }
  if (const auto diagnostic = unavailableRoutine(d, opts, source.size())) {
    out.diagnostics.push_back(*diagnostic);
    return out;
  }
  try {
    out = RoutineParser(d, source, opts, false, nullptr, catalog, &names).parse(sqlServerBatch);
    lower(out, source, opts, catalog, names);
    checkCursorRuntime(out, opts);
    checkPreparedRuntime(out,opts);
    std::stable_sort(out.runtimeDiagnostics.begin(),out.runtimeDiagnostics.end(),
        [](const auto &a,const auto &b) { return a.range.begin<b.range.begin; });
    std::stable_sort(out.diagnostics.begin(), out.diagnostics.end(),
        [](const auto &a, const auto &b) { return a.range.begin < b.range.begin; });
  } catch (const CompilationAborted &) {
    out.diagnostics.push_back(
        {DiagnosticCode::Stopped, {}, "routine compilation stopped"});
  } catch (const std::exception &e) {
    out.diagnostics.push_back(
        {DiagnosticCode::InvalidQueryShape, {}, e.what()});
  }
  return out;
}
RoutineCompilation compileRoutine(Dialect d, std::string source,
                                  LanguageOptions opts,
                                  const CatalogSnapshot *catalog,
                                  NameResolutionContext names) {
  if (mysql(d) || d == Dialect::Oracle || d == Dialect::Firebird) {
    RoutineCompilation wrapped;
    auto normalized = normalizeConversionScript(d, source, opts, wrapped.diagnostics);
    if (!wrapped.diagnostics.empty())
      return wrapped;
    source = std::move(normalized);
  }
  auto out = compileRoutinePrefix(d, source, opts, catalog, names);
  if (out.ok()) {
    Compilation tail(d, source.substr(out.ast.origin.end), opts, "<trailing>");
    lex(tail, true, true);
    for (auto &t : tail.tokens)
      if (t.kind != TokenKind::End && t.kind != TokenKind::Comment &&
          t.value != ";") {
        out.diagnostics.push_back({DiagnosticCode::ExpectedToken,
                                   {out.ast.origin.end + t.range.begin,
                                    out.ast.origin.end + t.range.end},
                                   "unexpected statement after routine"});
        break;
      }
  }
  return out;
}
RoutineCompilation compileSqlServerBatch(std::string source, LanguageOptions opts,
                                         const CatalogSnapshot *catalog, NameResolutionContext names) {
  return compileRoutinePrefix(Dialect::SQLServer, std::move(source), std::move(opts), catalog, std::move(names), true);
}
std::string dumpRoutineModel(const RoutineCompilation &c, std::size_t maxBytes,
                             std::function<bool()> shouldStop) {
  BoundedOutputBuffer buffer(maxBytes, shouldStop);
  std::ostream out(&buffer);
  out.exceptions(std::ios::badbit | std::ios::failbit);
  auto quoted = [&](const std::string &text) {
    out << '"';
    for (unsigned char ch : text) {
      if (ch == '"' || ch == '\\')
        out << '\\' << char(ch);
      else if (ch < 32) {
        static const char hex[] = "0123456789abcdef";
        out << "\\u00" << hex[ch >> 4] << hex[ch & 15];
      } else
        out << char(ch);
    }
    out << '"';
  };
  const char *action = "CREATE";
  switch (c.ast.action) {
  case RoutineDefinitionAction::Create: break;
  case RoutineDefinitionAction::CreateOrReplace: action = "CREATE OR REPLACE"; break;
  case RoutineDefinitionAction::CreateOrAlter: action = "CREATE OR ALTER"; break;
  case RoutineDefinitionAction::Alter: action = "ALTER"; break;
  case RoutineDefinitionAction::Recreate: action = "RECREATE"; break;
  }
  if (c.ast.anonymousBlock) action = "EXECUTE";
  out << "{\"action\":\"" << action << "\",\"kind\":\""
      << (c.ast.oraclePackageBody ? "packageBody" : c.ast.anonymousBlock ? "anonymousBlock" :
          c.ast.mysqlEvent ? "event" : c.ast.mySqlTrigger || c.ast.damengTrigger ||
              (c.ast.firebirdModule && c.ast.firebirdModule->trigger) ? "trigger" :
          c.ast.function ? "function" : "procedure")
      << "\",\"sourceDialect\":";
  quoted(std::string(dialectName(c.ast.dialect)));
  if (const auto &macro = c.ast.oracleSqlMacro)
    out << ",\"oracleSqlMacro\":{\"kind\":\""
        << (macro->kind == OracleSqlMacroKind::Table ? "table" : "scalar")
        << "\",\"explicitKind\":" << (macro->explicitKind ? "true" : "false")
        << ",\"range\":[" << macro->origin.begin << ',' << macro->origin.end << "]}";
  if (c.ast.explicitLanguageSql) out << ",\"explicitLanguageSql\":true";
  if (c.ast.postgresStrict) out << ",\"strict\":" << (*c.ast.postgresStrict ? "true" : "false");
  if (const auto &module = c.ast.firebirdModule) {
    out << ",\"firebirdModule\":{\"outputs\":[";
    bool comma = false;
    for (const auto output : module->outputs) {
      if (comma) out << ',';
      comma = true;
      out << output;
    }
    out << "],\"inputMarkers\":[";
    comma = false;
    for (const auto marker : module->inputMarkers) {
      if (comma) out << ',';
      comma = true;
      out << '[' << marker.begin << ',' << marker.end << ']';
    }
    out << ']';
    if (module->securityDefiner) out << ",\"securityDefiner\":" << (*module->securityDefiner ? "true" : "false");
    if (module->resultCollation) {
      out << ",\"resultCollation\":";
      quoted(*module->resultCollation);
    }
    if (const auto &trigger = module->trigger) {
      out << ",\"trigger\":{\"relation\":";
      quoted(trigger->relation);
      out << ",\"relationOrigin\":[" << trigger->relationOrigin.begin << ',' << trigger->relationOrigin.end << ']';
      if (trigger->active) out << ",\"active\":" << (*trigger->active ? "true" : "false");
      if (trigger->timing) { out << ",\"timing\":"; quoted(triggerTimingName(*trigger->timing)); }
      if (trigger->databaseEvent) { out << ",\"databaseEvent\":"; quoted(firebirdDatabaseEventName(*trigger->databaseEvent)); }
      if (trigger->position) out << ",\"position\":" << *trigger->position;
      out << ",\"events\":[";
      for (std::size_t i = 0; i < trigger->events.size(); ++i) {
        if (i) out << ',';
        quoted(triggerEventName(trigger->events[i]));
      }
      out << "],\"oldRow\":" << trigger->oldRow << ",\"newRow\":" << trigger->newRow;
      if (trigger->dropSecurity) out << ",\"dropSecurity\":true";
      out << '}';
    }
    out << '}';
  }
  if (c.ast.edbSpl) out << ",\"edbSpl\":true";
  if (c.ast.postgresBody != PostgresRoutineBody::PlPgSql) {
    out << ",\"postgresBody\":";
    quoted(c.ast.postgresBody == PostgresRoutineBody::SqlAtomic ? "sqlAtomic"
        : c.ast.postgresBody == PostgresRoutineBody::SqlReturn ? "sqlReturn" : "sqlString");
  }
  if (!c.ast.postgresDirectives.empty()) {
    out << ",\"postgresDirectives\":[";
    for (std::size_t i = 0; i < c.ast.postgresDirectives.size(); ++i) {
      if (i) out << ',';
      const auto &directive = c.ast.postgresDirectives[i];
      const auto [key, value] = pgDirectiveSpelling(directive);
      out << "{\"name\":\"" << key << "\",\"value\":\"" << value
          << "\",\"range\":[" << directive.origin.begin << ',' << directive.origin.end << "]}";
    }
    out << ']';
  }
  if (c.ast.postgresSetReturning) out << ",\"setReturning\":true";
  if (c.ast.postgresEventTrigger) out << ",\"eventTriggerFunction\":true";
  if (!c.ast.postgresOutputColumns.empty()) {
    out << ",\"resultColumns\":[";
    for (std::size_t i = 0; i < c.ast.postgresOutputColumns.size(); ++i) {
      if (i) out << ',';
      const auto &column = c.ast.postgresOutputColumns[i];
      out << "{\"name\":";
      quoted(column.name);
      out << ",\"type\":[";
      for (std::size_t part = 0; part < column.type.name.size(); ++part) {
        if (part) out << ',';
        quoted(column.type.name[part]);
      }
      out << "]}";
    }
    out << ']';
  }
  if (const auto &package = c.ast.oraclePackageBody) {
    out << ",\"package\":{\"scope\":" << package->scope << ",\"declarations\":[";
    bool comma = false;
    for (const auto &entry : package->declarations) {
      if (comma) out << ',';
      comma = true;
      if (const auto *node = std::get_if<std::uint32_t>(&entry))
        out << "{\"declaration\":" << *node << '}';
      else {
        const auto &member = std::get<OraclePackageMember>(entry);
        out << "{\"name\":";
        quoted(member.name);
        if (member.oracleSqlMacro) {
          out << ",\"oracleSqlMacro\":";
          quoted(member.oracleSqlMacro->kind == OracleSqlMacroKind::Table ? "table" : "scalar");
        }
        if (const auto &options = member.edbOptions) {
          out << ",\"edbOptions\":{\"strict\":" << (options->strict ? "true" : "false")
              << ",\"leakproof\":" << (options->leakproof ? "true" : "false")
              << ",\"deterministic\":" << (options->deterministic ? "true" : "false");
          if (options->parallel) {
            const auto value = *options->parallel;
            out << ",\"parallel\":";
            quoted(value == EdbPackageParallelism::Safe ? "SAFE" :
                   value == EdbPackageParallelism::Restricted ? "RESTRICTED" : "UNSAFE");
          }
          const auto writeOptionRange = [&](const char *label, const std::optional<SourceRange> &value) {
            if (value) out << ",\"" << label << "\":[" << value->begin << ',' << value->end << ']';
          };
          writeOptionRange("costRange", options->cost);
          writeOptionRange("rowsRange", options->rows);
          if (!options->settings.empty()) {
            out << ",\"settings\":[";
            bool next = false;
            for (const auto &setting : options->settings) {
              if (next) out << ',';
              next = true;
              out << "{\"name\":[";
              for (std::size_t part = 0; part < setting.name.size(); ++part) {
                if (part) out << ',';
                quoted(setting.name[part]);
              }
              out << "],\"fromCurrent\":" << (setting.value ? "false" : "true");
              writeOptionRange("valueRange", setting.value);
              out << '}';
            }
            out << ']';
          }
          out << '}';
        }
        out << ",\"function\":" << (member.function ? "true" : "false")
            << ",\"body\":" << member.body << ",\"range\":[" << member.origin.begin << ',' << member.origin.end
            << "],\"parameters\":[";
        for (std::size_t i = 0; i < member.parameters.size(); ++i) {
          if (i) out << ',';
          out << member.parameters[i];
        }
        out << "]}";
      }
    }
    out << ']';
    if (package->initialization) out << ",\"initialization\":" << *package->initialization;
    out << '}';
  }
  if (const auto &event = c.ast.mysqlEvent) {
    out << ",\"event\":{\"compoundBody\":" << (event->compoundBody ? "true" : "false");
    if (event->schedule) {
      const auto &schedule = *event->schedule;
      out << ",\"schedule\":{\"at\":" << schedule.at << ",\"every\":" << schedule.every
          << ",\"starts\":" << schedule.starts << ",\"ends\":" << schedule.ends << ",\"unit\":";
      quoted(intervalUnitName(schedule.unit));
      out << '}';
    }
    if (event->preserve) out << ",\"preserve\":" << (*event->preserve ? "true" : "false");
    if (event->status) out << ",\"status\":" << static_cast<int>(*event->status);
    if (event->currentRole) out << ",\"currentRole\":true";
    if (!event->renameTo.empty()) {
      out << ",\"renameTo\":[";
      for (std::size_t i = 0; i < event->renameTo.size(); ++i) {
        if (i) out << ',';
        quoted(event->renameTo[i]);
      }
      out << ']';
    }
    out << '}';
  }
  if (const auto &trigger = c.ast.mySqlTrigger) {
    const auto &header = trigger->header;
    out << ",\"mySqlTrigger\":{\"event\":";
    quoted(triggerEventName(header.event));
    if (!header.additionalEvents.empty()) {
      out << ",\"events\":[";
      quoted(triggerEventName(header.event));
      for (const auto event : header.additionalEvents) {
        out << ',';
        quoted(triggerEventName(event));
      }
      out << ']';
    }
    if (!header.updateColumns.empty()) {
      out << ",\"updateColumns\":[";
      for (std::size_t i = 0; i < header.updateColumns.size(); ++i) {
        if (i) out << ',';
        quoted(header.updateColumns[i]);
      }
      out << ']';
    }
    out << ",\"timing\":";
    quoted(triggerTimingName(header.timing));
    if (trigger->currentRole) out << ",\"currentRole\":true";
    out << ",\"oldRow\":" << trigger->oldRow << ",\"newRow\":" << trigger->newRow
        << ",\"target\":[";
    for (std::size_t i = 0; i < header.target.size(); ++i) {
      if (i) out << ',';
      quoted(header.target[i]);
    }
    out << ']';
    if (header.ifGuard) out << ",\"ifNotExists\":true";
    if (header.relativeTrigger) {
      out << ",\"order\":\"" << (header.order == TriggerOrder::Follows ? "FOLLOWS" : "PRECEDES")
          << "\",\"relativeTrigger\":";
      quoted(*header.relativeTrigger);
    }
    out << '}';
  }
  if (c.ast.ifNotExists) out << ",\"ifNotExists\":true";
  if (c.ast.ifNotExistsOrigin)
    out << ",\"ifNotExistsRange\":[" << c.ast.ifNotExistsOrigin->begin << ',' << c.ast.ifNotExistsOrigin->end << ']';
  if (c.ast.damengEncryption)
    out << ",\"damengEncryption\":[" << c.ast.damengEncryption->begin << ',' << c.ast.damengEncryption->end << ']';
  if (c.ast.damengCalculate)
    out << ",\"damengCalculate\":[" << c.ast.damengCalculate->begin << ',' << c.ast.damengCalculate->end << ']';
  if (const auto &trigger = c.ast.damengTrigger) {
    out << ",\"damengTrigger\":{\"timing\":";
    quoted(triggerTimingName(trigger->timing));
    out << ",\"rowLevel\":" << (trigger->rowLevel() ? "true" : "false") << ",\"relation\":[";
    for (std::size_t i = 0; i < trigger->relation.size(); ++i) {
      if (i) out << ',';
      quoted(trigger->relation[i]);
    }
    out << "],\"events\":[";
    for (std::size_t i = 0; i < trigger->events.size(); ++i) {
      if (i) out << ',';
      quoted(triggerEventName(trigger->events[i]));
    }
    out << "],\"updateColumns\":[";
    for (std::size_t i = 0; i < trigger->updateColumns.size(); ++i) {
      if (i) out << ',';
      quoted(trigger->updateColumns[i].name);
    }
    out << "],\"oldRow\":" << trigger->oldRow << ",\"newRow\":" << trigger->newRow
        << ",\"condition\":" << trigger->condition << '}';
  }
  if (c.ast.comment) {
    out << ",\"comment\":";
    quoted(*c.ast.comment);
  }
  if (c.ast.definer) {
    out << ",\"definer\":{\"currentUser\":" << (c.ast.definer->currentUser?"true":"false")
        << ",\"user\":";
    quoted(c.ast.definer->user);
    out << ",\"host\":";
    quoted(c.ast.definer->host);
    out << '}';
  }
  out << ",\"name\":[";
  for (std::size_t i = 0; i < c.ast.name.size(); ++i) {
    if (i)
      out << ',';
    quoted(c.ast.name[i]);
  }
  out << "],\"body\":" << c.ast.body << ",\"origin\":[" << c.ast.origin.begin
      << ',' << c.ast.origin.end << "],\"parameters\":[";
  for (std::size_t i = 0; i < c.ast.parameters.size(); ++i) {
    if (i)
      out << ',';
    out << c.ast.parameters[i];
  }
  out << "],\"scopes\":[";
  for (std::size_t i = 1; i < c.ast.scopes.size(); ++i) {
    if (i > 1)
      out << ',';
    const auto &s = c.ast.scopes[i];
    out << "{\"id\":" << s.id << ",\"parent\":" << s.parent << ",\"origin\":["
        << s.origin.begin << ',' << s.origin.end << "],\"label\":";
    quoted(s.label);
    out << ",\"symbols\":[";
    for (std::size_t j = 0; j < s.symbols.size(); ++j) {
      if (j)
        out << ',';
      out << s.symbols[j];
    }
    out << "]}";
  }
  out << "],\"symbols\":[";
  for (std::size_t i = 1; i < c.ast.symbols.size(); ++i) {
    if (i > 1)
      out << ',';
    const auto &s = c.ast.symbols[i];
    out << "{\"id\":" << s.id << ",\"scope\":" << s.scope << ",\"name\":\"";
    for (char ch : s.name) {
      if (ch == '"' || ch == '\\')
        out << '\\';
      if (static_cast<unsigned char>(ch) < 32) {
        static const char hex[] = "0123456789abcdef";
        out << "\\u00" << hex[(static_cast<unsigned char>(ch) >> 4) & 15]
            << hex[ch & 15];
      } else
        out << ch;
    }
    out << "\",\"kind\":\""
        << (s.kind == SymbolKind::Parameter ? "parameter" :
            s.kind == SymbolKind::Implicit ? "implicit" :
            s.kind == SymbolKind::OutputParameter ? "outputParameter" :
            s.kind == SymbolKind::LoopIndex ? "loopIndex" :
            s.kind == SymbolKind::LoopRecord ? "loopRecord" :
            s.kind == SymbolKind::ExceptionStatus ? "exceptionStatus" : "variable")
        << "\",\"origin\":[" << s.origin.begin << ',' << s.origin.end
        << "],\"type\":[";
    for (std::size_t part = 0; part < s.type.name.size(); ++part) {
      if (part)
        out << ',';
      quoted(s.type.name[part]);
    }
    out << "],\"mode\":" << int(s.mode);
    if (s.postgresVariadic) out << ",\"variadic\":true";
    if (s.record) out << ",\"record\":true";
    if (s.edbPackagePublic) out << ",\"edbPackagePublic\":true";
    if (s.sqlServerTableVariable) out << ",\"sqlServerTableVariable\":true";
    if (s.sqlServerReadOnly) out << ",\"sqlServerReadOnly\":true";
    if (s.oracleIterandMutable)
      out << ",\"mutableIterand\":" << (*s.oracleIterandMutable ? "true" : "false");
    if (s.type.anchor != TypeAnchor::None) {
      const bool scalar = s.type.anchor == TypeAnchor::Type;
      out << ",\"typeAnchor\":\"" << (c.ast.dialect == Dialect::MariaDB ? (scalar ? "TYPE OF" : "ROW TYPE OF") :
                                                                           (scalar ? "%TYPE" : "%ROWTYPE")) << '\"';
    }
    if (s.typeSource) out << ",\"anchorSymbol\":" << s.typeSource;
    if (s.typeCursor) out << ",\"anchorCursor\":" << s.typeCursor;
    if (s.oracleRefCursorType) out << ",\"refCursorType\":" << s.oracleRefCursorType;
    if (s.oracleCursorRowType) out << ",\"refCursorRowType\":" << s.oracleCursorRowType;
    if (s.oracleRecordType) out << ",\"oracleRecordType\":" << s.oracleRecordType;
    if (s.oracleCollectionType) out << ",\"oracleCollectionType\":" << s.oracleCollectionType;
    if (s.firebirdNotNull || s.oracleNotNull) out << ",\"notNull\":true";
    if (s.firebirdCollation) {
      out << ",\"collation\":";
      quoted(*s.firebirdCollation);
    }
    if (!s.typeSourceFields.empty()) {
      out << ",\"anchorFieldPath\":[";
      for (std::size_t part = 0; part < s.typeSourceFields.size(); ++part) {
        if (part) out << ',';
        quoted(s.typeSourceFields[part]);
      }
      out << ']';
    }
    out << '}';
  }
  out << "],\"cursors\":[";
  for (std::size_t i = 1; i < c.ast.cursors.size(); ++i) {
    if (i > 1) out << ',';
    const auto &cursor = c.ast.cursors[i];
    out << "{\"id\":" << cursor.id << ",\"scope\":" << cursor.scope
        << ",\"origin\":[" << cursor.origin.begin << ',' << cursor.origin.end << "],\"name\":";
    quoted(cursor.name);
    if (cursor.postgresVariable) out << ",\"variable\":" << cursor.postgresVariable;
    if (cursor.firebirdRecord) out << ",\"cursorRecord\":" << cursor.firebirdRecord;
    if (cursor.firebirdImplicit) out << ",\"implicit\":true";
    if (cursor.scroll != PgCursorScroll::Default)
      out << ",\"scroll\":" << static_cast<int>(cursor.scroll);
    if (!cursor.parameters.empty()) {
      out << ",\"parameters\":[";
      for (std::size_t j = 0; j < cursor.parameters.size(); ++j) {
        if (j) out << ',';
        const auto &parameter = cursor.parameters[j];
        out << "{\"symbol\":" << parameter.symbol << ",\"initializer\":" << parameter.initializer << '}';
      }
      out << ']';
    }
    out << '}';
  }
  out << ']';
  if (c.ast.oracleRefCursorTypes.size() > 1) {
    out << ",\"refCursorTypes\":[";
    for (std::size_t id = 1; id < c.ast.oracleRefCursorTypes.size(); ++id) {
      if (id > 1) out << ',';
      const auto &definition = c.ast.oracleRefCursorTypes[id];
      out << "{\"id\":" << id << ",\"scope\":" << definition.scope << ",\"name\":";
      quoted(definition.name);
      out << ",\"origin\":[" << definition.origin.begin << ',' << definition.origin.end << ']';
      if (definition.result) {
        out << ",\"returnType\":[";
        for (std::size_t i = 0; i < definition.result->name.size(); ++i) {
          if (i) out << ',';
          quoted(definition.result->name[i]);
        }
        out << ']';
        if (definition.result->anchor != TypeAnchor::None)
          out << ",\"returnAnchor\":\"" << (definition.result->anchor == TypeAnchor::Type ? "%TYPE" : "%ROWTYPE") << '"';
        if (definition.resultSymbol) out << ",\"returnSymbol\":" << definition.resultSymbol;
        if (definition.resultCursor) out << ",\"returnCursor\":" << definition.resultCursor;
        if (definition.resultRecord) out << ",\"returnRecord\":" << definition.resultRecord;
      }
      out << '}';
    }
    out << ']';
  }
  if (c.ast.oracleRecordTypes.size() > 1) {
    out << ",\"oracleRecordTypes\":[";
    for (std::size_t id = 1; id < c.ast.oracleRecordTypes.size(); ++id) {
      if (id > 1) out << ',';
      const auto &definition = c.ast.oracleRecordTypes[id];
      out << "{\"id\":" << id << ",\"scope\":" << definition.scope << ",\"name\":";
      quoted(definition.name);
      out << ",\"fields\":[";
      for (std::size_t i = 0; i < definition.fields.size(); ++i) {
        if (i) out << ',';
        const auto &field = definition.fields[i];
        out << "{\"name\":";
        quoted(field.name);
        out << ",\"type\":[";
        for (std::size_t j = 0; j < field.type.name.size(); ++j) {
          if (j) out << ',';
          quoted(field.type.name[j]);
        }
        out << "],\"notNull\":" << (field.notNull ? "true" : "false");
        if (field.initializer) out << ",\"initializer\":" << field.initializer;
        if (field.catalogDefault) out << ",\"catalogDefault\":true";
        if (field.recordType) out << ",\"recordType\":" << field.recordType;
        if (field.typeCursor) out << ",\"anchorCursor\":" << field.typeCursor;
        if (field.type.anchor != TypeAnchor::None)
          out << ",\"typeAnchor\":\"" << (field.type.anchor == TypeAnchor::Type ? "%TYPE" : "%ROWTYPE") << '"';
        out << '}';
      }
      out << "]}";
    }
    out << ']';
  }
  if (c.ast.oracleCollectionTypes.size() > 1) {
    out << ",\"oracleCollectionTypes\":[";
    for (std::size_t id = 1; id < c.ast.oracleCollectionTypes.size(); ++id) {
      if (id > 1) out << ',';
      const auto &definition = c.ast.oracleCollectionTypes.at(id);
      out << "{\"id\":" << id << ",\"scope\":" << definition.scope << ",\"name\":";
      quoted(definition.name);
      const auto writeType = [&](std::string_view key, const auto &type) {
        out << ",\"" << key << "\":[";
        for (std::size_t i = 0; i < type.name.size(); ++i) {
          if (i) out << ',';
          quoted(type.name[i]);
        }
        out << ']';
      };
      writeType("elementType", definition.element);
      if (definition.index) writeType("indexType", *definition.index);
      if (definition.varrayLimit) out << ",\"varrayLimit\":" << *definition.varrayLimit;
      if (definition.elementNotNull) out << ",\"elementNotNull\":true";
      if (definition.elementRecord) out << ",\"elementRecord\":" << definition.elementRecord;
      if (definition.elementCollection) out << ",\"elementCollection\":" << definition.elementCollection;
      if (definition.elementCursor) out << ",\"elementCursor\":" << definition.elementCursor;
      if (definition.indexSource) out << ",\"indexTypeSource\":" << definition.indexSource;
      if (definition.elementSource) out << ",\"elementTypeSource\":" << definition.elementSource;
      out << '}';
    }
    out << ']';
  }
  const auto runtimeChecks=[&](const char *field,DiagnosticCode code) {
    out << ",\"" << field << "\":[";
    bool comma=false;
    for (const auto &check:c.runtimeDiagnostics) {
      if (check.code!=code) continue;
      if (comma) out << ',';
      comma=true;
      out << "{\"origin\":[" << check.range.begin << ',' << check.range.end << "],\"message\":";
      quoted(check.message);
      out << '}';
    }
    out << ']';
  };
  runtimeChecks("cursorRuntimeChecks",DiagnosticCode::CursorRuntime);
  runtimeChecks("preparedRuntimeChecks",DiagnosticCode::PreparedRuntime);
  runtimeChecks("embeddedSqlChecks", DiagnosticCode::DynamicSqlRuntime);
  out << ",\"nodes\":[";
  for (std::size_t i = 1; i < c.model.nodes.size(); ++i) {
    if (i > 1)
      out << ',';
    const auto &n = c.model.nodes[i];
    out << "{\"id\":" << i << ",\"kind\":" << int(n.syntax.kind)
        << ",\"scope\":" << n.syntax.scope << ",\"origin\":["
        << n.syntax.origin.begin << ',' << n.syntax.origin.end << "]"
        << ",\"targetSymbol\":" << n.syntax.target << ",\"loop\":" << n.syntax.loop << ",\"loopLabel\":";
    quoted(n.syntax.loopLabel);
    if (const auto pragma = n.syntax.edbAutonomousPragma)
      out << ",\"edbAutonomousPragma\":[" << pragma->begin << ',' << pragma->end << ']';
    if (n.syntax.oracleProcedureInvocation)
      out << ",\"oracleProcedureInvocation\":\""
          << (*n.syntax.oracleProcedureInvocation == OracleProcedureInvocation::Bare
                  ? "bare" : "parenthesized") << '\"';
    if (n.syntax.blockTarget) out << ",\"blockTarget\":" << n.syntax.blockTarget;
    if (n.syntax.discardRows) out << ",\"discardRows\":true";
    if (const auto &bulk = n.syntax.oracleForall) {
      out << ",\"oracleForall\":{\"iteration\":";
      quoted(bulk->kind == OracleForallKind::Indices ? "INDICES OF" :
             bulk->kind == OracleForallKind::Values ? "VALUES OF" : "RANGE");
      out << ",\"collection\":" << bulk->collection << ",\"lower\":" << bulk->lower
          << ",\"upper\":" << bulk->upper << ",\"saveExceptions\":"
          << (bulk->saveExceptions ? "true" : "false") << '}';
    }
    if (n.syntax.queryFor) {
      const auto &loop = *n.syntax.queryFor;
      out << ",\"queryFor\":{\"source\":" << loop.source << ",\"targets\":[";
      bool comma = false;
      for (const auto &target : loop.targets) {
        if (comma) out << ',';
        comma = true;
        out << "{\"symbol\":" << target.symbol;
        if (target.field) {
          out << ",\"field\":";
          quoted(*target.field);
        }
        out << '}';
      }
      out << "]}";
    }
    if (n.syntax.pgRaise) {
      const auto &raise = *n.syntax.pgRaise;
      out << ",\"postgresRaise\":{\"level\":";
      if (raise.level) quoted(std::string(postgresRaiseLevels[static_cast<std::size_t>(*raise.level)]));
      else out << "null";
      if (raise.format) {
        out << ",\"format\":";
        quoted(*raise.format);
      }
      if (raise.condition) {
        if (raise.condition->kind == ExceptionConditionKind::SqlState) {
          out << ",\"sqlState\":";
          quoted(raise.condition->sqlState);
        } else {
          out << ",\"condition\":";
          quoted(raise.condition->name.front());
        }
      }
      out << ",\"arguments\":[";
      for (std::size_t i = 0; i < raise.arguments.size(); ++i) {
        if (i) out << ',';
        out << raise.arguments[i];
      }
      out << "],\"options\":[";
      for (std::size_t i = 0; i < raise.options.size(); ++i) {
        if (i) out << ',';
        const auto &[option, expression] = raise.options[i];
        out << "{\"option\":";
        quoted(std::string(postgresRaiseOptions[static_cast<std::size_t>(option)]));
        out << ",\"expression\":" << expression << '}';
      }
      out << "]}";
    }
    if (n.syntax.arrayForSource) out << ",\"arrayForSource\":" << n.syntax.arrayForSource;
    if (n.syntax.arrayFor) {
      const auto &loop = *n.syntax.arrayFor;
      out << ",\"arrayFor\":{\"slice\":";
      if (loop.slice) out << *loop.slice;
      else out << "null";
      out << ",\"targets\":[";
      for (std::size_t index = 0; index < loop.targets.size(); ++index) {
        if (index) out << ',';
        const auto &target = loop.targets[index];
        out << "{\"symbol\":" << target.symbol;
        if (target.field) {
          out << ",\"field\":";
          quoted(*target.field);
        }
        out << '}';
      }
      out << "]}";
    }
    if (n.syntax.oracleDynamicSql) {
      const auto &command = *n.syntax.oracleDynamicSql;
      out << ",\"oracleDynamicSql\":{\"destination\":" << int(command.destination)
          << ",\"targets\":[";
      const auto writeTarget = [&](const ProceduralWriteTarget &target) {
        out << "{\"symbol\":" << target.symbol << ",\"origin\":[" << target.origin.begin << ','
            << target.origin.end << ']';
        if (target.field) {
          out << ",\"field\":";
          quoted(*target.field);
        }
        out << '}';
      };
      bool comma = false;
      for (const auto &target : command.targets) {
        if (comma) out << ',';
        comma = true;
        writeTarget(target);
      }
      out << "],\"using\":[";
      comma = false;
      for (const auto &binding : command.binds) {
        if (comma) out << ',';
        comma = true;
        out << "{\"mode\":" << int(binding.mode);
        if (binding.bulkIndex) out << ",\"bulkIndex\":" << binding.bulkIndex;
        if (const auto *target = std::get_if<ProceduralWriteTarget>(&binding.value)) {
          out << ",\"target\":";
          writeTarget(*target);
        } else {
          out << ",\"value\":" << std::get<std::uint32_t>(binding.value);
        }
        out << '}';
      }
      out << "]}";
    }
    if (n.syntax.postgresDynamicInto) {
      const auto &into = *n.syntax.postgresDynamicInto;
      out << ",\"postgresDynamicInto\":{\"strict\":" << (into.strict ? "true" : "false")
          << ",\"targets\":[";
      bool comma = false;
      for (const auto &target : into.targets) {
        if (comma) out << ',';
        comma = true;
        out << "{\"symbol\":" << target.symbol << ",\"origin\":[" << target.origin.begin << ','
            << target.origin.end << ']';
        if (target.field) {
          out << ",\"field\":";
          quoted(*target.field);
        }
        out << '}';
      }
      out << "]}";
    }
    if (n.syntax.dynamicSqlArguments) {
      out << ",\"dynamicSqlArguments\":[";
      bool comma = false;
      for (const auto id : *n.syntax.dynamicSqlArguments) {
        if (comma) out << ',';
        comma = true;
        out << id;
      }
      out << ']';
    }
    if (n.syntax.targetField) {
      out << ",\"targetField\":";
      quoted(*n.syntax.targetField);
      if (!n.syntax.targetFieldPath.empty()) {
        out << ",\"targetFieldPath\":[";
        for (std::size_t part = 0; part < n.syntax.targetFieldPath.size(); ++part) {
          if (part) out << ',';
          quoted(n.syntax.targetFieldPath[part]);
        }
        out << ']';
      }
      out << ",\"targetFieldOrigin\":[" << n.syntax.targetFieldOrigin.begin << ','
          << n.syntax.targetFieldOrigin.end << ']';
    }
    if (n.syntax.sqlServerOperation != SqlServerScalarOperator::Assign) {
      out << ",\"sqlServerOperation\":";
      quoted(std::string(sqlServerScalarOperatorName(n.syntax.sqlServerOperation)));
    }
    if (n.syntax.mariaDbAssignmentDefault) {
      const auto range = *n.syntax.mariaDbAssignmentDefault;
      out << ",\"mariaDbAssignmentDefault\":[" << range.begin << ',' << range.end << ']';
    }
    if (!n.syntax.handlers.empty()) {
      out << ",\"handlers\":[";
      for (std::size_t j = 0; j < n.syntax.handlers.size(); ++j) {
        if (j) out << ',';
        out << n.syntax.handlers[j];
      }
      out << ']';
    }
    if (n.syntax.mysqlHandlerMode)
      out << ",\"mysqlHandlerMode\":\""
          << (*n.syntax.mysqlHandlerMode == MySqlHandlerMode::Continue ? "CONTINUE" : "EXIT") << '\"';
    if (n.syntax.mysqlSignalField) {
      out << ",\"mysqlSignalField\":";
      const auto *field=mysqlDiagnosticInfo(*n.syntax.mysqlSignalField);
      quoted(field?field->spelling:"");
    }
    if (n.syntax.mysqlDiagnostics) {
      const auto &read=*n.syntax.mysqlDiagnostics;
      out << ",\"mysqlDiagnostics\":{\"stacked\":" << (read.stacked?"true":"false") << ",\"targets\":[";
      for (std::size_t i=0;i<read.targets.size();++i) {
        if (i) out << ',';
        const auto &target=read.targets[i];
        const auto *field=mysqlDiagnosticInfo(target.field);
        out << "{\"field\":";
        quoted(field?field->spelling:"");
        if (const auto symbol=std::get_if<ProceduralSymbolId>(&target.destination))
          out << ",\"symbol\":" << *symbol;
        else {
          out << ",\"userVariable\":";
          quoted(std::get<std::string>(target.destination));
        }
        out << '}';
      }
      out << "]}";
    }
    if (!n.syntax.conditionName.empty()) {
      out << ",\"conditionName\":";
      quoted(n.syntax.conditionName);
    }
    if (!n.syntax.sessionVariable.empty()) {
      out << ",\"sessionVariable\":";
      quoted(n.syntax.sessionVariable);
    }
    if (!n.syntax.conditions.empty()) {
      out << ",\"exceptionConditions\":[";
      for (std::size_t j = 0; j < n.syntax.conditions.size(); ++j) {
        if (j) out << ',';
        const auto &condition = n.syntax.conditions[j];
        out << "{\"kind\":" << int(condition.kind) << ",\"errorCode\":" << condition.errorCode
            << ",\"sqlState\":";
        quoted(condition.sqlState);
        if (condition.kind == ExceptionConditionKind::FirebirdSqlCode)
          out << ",\"firebirdSqlCode\":" << condition.firebirdSqlCode;
        out << ",\"name\":[";
        for (std::size_t k = 0; k < condition.name.size(); ++k) {
          if (k) out << ',';
          quoted(condition.name[k]);
        }
        out << "]}";
      }
      out << ']';
    }
    if (!n.syntax.iterationControls.empty()) {
      const auto &first = n.syntax.iterationControls.front();
      const bool onlyRanges = std::all_of(n.syntax.iterationControls.begin(), n.syntax.iterationControls.end(),
          [](const auto &control) { return control.kind == ForIterationKind::Range; });
      if (onlyRanges) {
        out << ",\"reverseFor\":" << (first.reverse ? "true" : "false")
            << ",\"rangeBounds\":[" << first.first << ',' << first.upper;
        if (first.step) out << ',' << first.step;
        out << "],\"numericRanges\":[";
      } else out << ",\"iterationControls\":[";
      bool comma = false;
      for (const auto &control : n.syntax.iterationControls) {
        if (comma) out << ',';
        comma = true;
        if (control.kind == ForIterationKind::Range) {
          out << "{\"lower\":" << control.first << ",\"upper\":" << control.upper
              << ",\"reverse\":" << (control.reverse ? "true" : "false");
          if (control.step) out << ",\"step\":" << control.step;
        } else {
          out << "{\"value\":" << control.first;
          if (const auto &source = c.ast.nodes.at(control.first).oracleCursorIteration) {
            using Kind = OracleCursorIterationKind;
            const char *name = source->kind == Kind::Query ? "query" :
                source->kind == Kind::ExplicitCursor ? "cursor" :
                source->kind == Kind::RefCursor ? "refCursor" : "dynamicQuery";
            out << ",\"cursorSource\":";
            quoted(name);
          }
          if (control.kind == ForIterationKind::RepeatExpression) out << ",\"repeat\":true";
          if (const auto clause = forCollectionClause(control.kind); !clause.empty()) {
            out << ",\"collection\":";
            quoted(std::string(clause));
            if (control.reverse) out << ",\"reverse\":true";
          }
        }
        if (control.stoppingPredicate) out << ",\"while\":" << control.stoppingPredicate;
        if (control.skippingPredicate) out << ",\"when\":" << control.skippingPredicate;
        out << '}';
      }
      out << ']';
      if (n.syntax.explicitIterandType) out << ",\"explicitIterandType\":true";
      if (const auto &second = n.syntax.secondaryIterand)
        out << ",\"secondaryIterand\":{\"symbol\":" << second->symbol
            << ",\"explicitType\":" << (second->explicitType ? "true" : "false") << '}';
    }
    if (n.syntax.selectInto) {
      const auto &into = *n.syntax.selectInto;
      out << ",\"selectInto\":{\"mode\":" << int(into.mode) << ",\"origin\":["
          << into.origin.begin << ',' << into.origin.end << "],\"targets\":[";
      for (std::size_t j = 0; j < into.targets.size(); ++j) {
        if (j) out << ',';
        out << into.targets[j];
      }
      out << ']';
      if (!into.fields.empty()) {
        out << ",\"fields\":[";
        for (std::size_t j = 0; j < into.fields.size(); ++j) {
          if (j) out << ',';
          const auto &field = into.fields[j];
          out << "{\"target\":" << field.target << ",\"path\":[";
          for (std::size_t part = 0; part < field.path.size(); ++part) {
            if (part) out << ',';
            quoted(field.path[part]);
          }
          out << "]}";
        }
        out << ']';
      }
      out << '}';
    }
    if (n.postgresScalarQuery) out << ",\"postgresScalarQuery\":true";
    if (n.syntax.firebirdReturningInto) {
      const auto &into = *n.syntax.firebirdReturningInto;
      out << ",\"firebirdReturningInto\":{\"procedure\":" << (into.procedure ? "true" : "false")
          << ",\"origin\":["
          << into.origin.begin << ',' << into.origin.end << "],\"targets\":[";
      for (std::size_t j = 0; j < into.targets.size(); ++j) {
        if (j) out << ',';
        out << into.targets[j].symbol;
      }
      out << "]}";
    }
    if (n.syntax.firebirdDynamicSql) {
      const auto &command = *n.syntax.firebirdDynamicSql;
      out << ",\"firebirdDynamicSql\":{\"transaction\":" << int(command.transaction)
          << ",\"callerPrivileges\":" << (command.callerPrivileges ? "true" : "false")
          << ",\"dataSource\":" << command.dataSource << ",\"user\":" << command.user
          << ",\"password\":" << command.password << ",\"role\":" << command.role
          << ",\"bindings\":[";
      for (std::size_t index = 0; index < command.bindings.size(); ++index) {
        if (index) out << ',';
        const auto &binding = command.bindings[index];
        out << "{\"value\":" << binding.value << ",\"excess\":" << (binding.excess ? "true" : "false");
        if (binding.name) {
          out << ",\"name\":";
          quoted(*binding.name);
        }
        out << '}';
      }
      out << "],\"targets\":[";
      for (std::size_t index = 0; index < command.targets.size(); ++index) {
        if (index) out << ',';
        const auto &target = command.targets[index];
        out << "{\"symbol\":" << target.symbol << ",\"origin\":[" << target.origin.begin << ',' << target.origin.end << ']';
        if (target.field) {
          out << ",\"field\":";
          quoted(*target.field);
        }
        out << '}';
      }
      out << "]}";
    }
    if (n.syntax.firebirdForSelect) {
      const auto &loop = *n.syntax.firebirdForSelect;
      out << ",\"firebirdForSelect\":{\"cursor\":" << loop.cursor << ",\"targets\":[";
      for (std::size_t j = 0; j < loop.targets.size(); ++j) {
        if (j) out << ',';
        out << loop.targets[j].symbol;
      }
      out << "]}";
    }
    if (n.syntax.oracleRefCursor) out << ",\"refCursorType\":" << n.syntax.oracleRefCursor;
    if (n.syntax.oracleRecord) out << ",\"oracleRecordType\":" << n.syntax.oracleRecord;
    if (n.syntax.oracleCollection) out << ",\"oracleCollectionType\":" << n.syntax.oracleCollection;
    if (n.syntax.oracleCollectionIndex) out << ",\"oracleCollectionIndex\":" << n.syntax.oracleCollectionIndex;
    if (n.syntax.oracleAssignmentTarget) out << ",\"oracleAssignmentTarget\":" << n.syntax.oracleAssignmentTarget;
    if (n.syntax.oracleSubprogram) {
      const auto &local = c.ast.oracleSubprograms.at(n.syntax.oracleSubprogram);
      out << ",\"localSubprogram\":{\"name\":";
      quoted(local.declaration.name);
      out << ",\"function\":" << (local.declaration.function ? "true" : "false")
          << ",\"scope\":" << local.declaration.scope << ",\"body\":" << local.declaration.body
          << ",\"parameters\":[";
      for (std::size_t i = 0; i < local.declaration.parameters.size(); ++i) {
        if (i) out << ',';
        out << "{\"symbol\":" << local.declaration.parameters[i] << ",\"default\":" << local.defaults[i] << '}';
      }
      out << "]}";
    }
    if (n.syntax.cursor) {
      const auto &use = *n.syntax.cursor;
      const char *operation = n.syntax.kind == ProceduralKind::CursorDeclare ? "declare"
                            : n.syntax.kind == ProceduralKind::CursorOpen ? "open"
                            : n.syntax.kind == ProceduralKind::CursorFetch ? "fetch"
                            : n.syntax.kind == ProceduralKind::CursorMove ? "move"
                            : n.syntax.kind == ProceduralKind::QueryForSource ? "iterate" : "close";
      out << ",\"cursor\":{\"id\":" << use.cursor << ",\"operation\":\"" << operation
          << "\",\"origin\":[" << use.origin.begin << ',' << use.origin.end << ']';
      if (use.variable) out << ",\"variable\":" << use.variable;
      if (!use.oracleQualifier.empty()) {
        out << ",\"qualifier\":";
        quoted(use.oracleQualifier);
      }
      if (use.openScroll != PgCursorScroll::Default) out << ",\"scroll\":" << static_cast<int>(use.openScroll);
      if (use.movement)
        out << ",\"movement\":{\"direction\":\"" << pgCursorDirectionName(use.movement->direction)
            << "\",\"count\":" << use.movement->count << ",\"all\":" << (use.movement->all ? "true" : "false") << '}';
      if (const auto &bulk = use.oracleBulkFetch) {
        out << ",\"bulkCollect\":{\"targets\":[";
        for (std::size_t i = 0; i < bulk->targets.size(); ++i) {
          if (i) out << ',';
          out << bulk->targets[i];
        }
        out << "],\"limit\":" << bulk->limit << ",\"origin\":[" << bulk->origin.begin << ',' << bulk->origin.end << "]}";
      }
      out << ",\"targets\":[";
      for (std::size_t j = 0; j < use.targets.size(); ++j) {
        if (j) out << ',';
        out << use.targets[j];
      }
      out << ']';
      if (!use.arguments.empty()) {
        out << ",\"arguments\":[";
        for (std::size_t j = 0; j < use.arguments.size(); ++j) {
          if (j) out << ',';
          const auto &argument = use.arguments[j];
          out << "{\"name\":";
          quoted(argument.name);
          out << ",\"expression\":" << argument.expression << '}';
        }
        out << ']';
      }
      if (!use.destinations.empty()) {
        out << ",\"destinations\":[";
        bool comma = false;
        for (const auto &destination : use.destinations) {
          if (comma) out << ',';
          comma = true;
          out << "{\"symbol\":" << destination.symbol;
          if (destination.field) {
            out << ",\"field\":";
            quoted(*destination.field);
          }
          out << '}';
        }
        out << ']';
      }
      if (n.cursorArity) out << ",\"columnCount\":" << *n.cursorArity;
      out << '}';
    }
    if (n.syntax.pgDiagnostics) {
      const auto &read = *n.syntax.pgDiagnostics;
      out << ",\"pgDiagnostics\":{\"area\":\""
          << (read.area == PgDiagnosticArea::Stacked ? "stacked" : "current") << "\",\"targets\":[";
      for (std::size_t j = 0; j < read.targets.size(); ++j) {
        if (j) out << ',';
        const auto &item = read.targets[j];
        out << "{\"symbol\":" << item.symbol << ",\"field\":" << int(item.field)
            << ",\"origin\":[" << item.origin.begin << ',' << item.origin.end << "]}";
      }
      out << "]}";
    }
    if (n.syntax.throwArguments) {
      out << ",\"throwArguments\":[";
      const auto &args = *n.syntax.throwArguments;
      for (std::size_t j = 0; j < args.size(); ++j) {
        if (j) out << ',';
        const auto &arg = args[j];
        out << "{\"origin\":[" << arg.origin.begin << ',' << arg.origin.end << ']';
        if (const auto symbol = std::get_if<ProceduralSymbolId>(&arg.value))
          out << ",\"symbol\":" << *symbol;
        else if (const auto integer = std::get_if<std::int64_t>(&arg.value))
          out << ",\"integer\":" << *integer;
        else {
          out << ",\"unicode\":" << (arg.unicode ? "true" : "false") << ",\"message\":";
          quoted(std::get<std::string>(arg.value));
        }
        out << '}';
      }
      out << ']';
    }
    out << ",\"children\":[";
    for (std::size_t j = 0; j < n.syntax.children.size(); ++j) {
      if (j)
        out << ',';
      out << n.syntax.children[j];
    }
    out << "],\"otherwise\":[";
    for (std::size_t j = 0; j < n.syntax.otherwise.size(); ++j) {
      if (j)
        out << ',';
      out << n.syntax.otherwise[j];
    }
    out << "],\"hasElse\":" << (n.syntax.hasElse ? "true" : "false")
        << ",\"caseOperands\":[";
    for (std::size_t j = 0; j < n.syntax.caseOperands.size(); ++j) {
      if (j)
        out << ',';
      out << n.syntax.caseOperands[j];
    }
    out << "],\"boundSymbols\":[";
    bool comma = false;
    for (const auto &q : n.code.queries)
      for (const auto &e : q.expressions)
        if (e.localSymbol) {
          if (comma)
            out << ',';
          comma = true;
          out << e.localSymbol;
        }
    out << "],\"code\":";
    if (n.code.empty())
      out << "null";
    else {
      LanguageOptions options;
      options.shouldStop = shouldStop;
      Compilation embedded(c.ast.dialect, "", options, "<routine report>");
      embedded.syntaxValid = true;
      embedded.model = n.code;
      out << dumpModel(embedded, buffer.remaining());
    }
    out << '}';
  }
  out << "]}";
  return std::move(buffer.value);
}
} // namespace quesail::sql::compiler
