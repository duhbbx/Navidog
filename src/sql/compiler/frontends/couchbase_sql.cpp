#include "frontends.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <set>

namespace quesail::sql::compiler {
namespace {

// Couchbase Query Service 7.6 reserved words. Escaped identifiers bypass
// this check and retain the original field and collection name casing.
constexpr std::string_view reserved[]{
    "ADVISE", "ALL", "ALTER", "ANALYZE", "AND", "ANY", "ARRAY", "AS", "ASC", "AT",
    "BEGIN", "BETWEEN", "BINARY", "BOOLEAN", "BREAK", "BUCKET", "BUILD", "BY",
    "CACHE", "CALL", "CASE", "CAST", "CLUSTER", "COLLATE", "COLLECTION", "COMMIT", "COMMITTED",
    "CONNECT", "CONTINUE", "CORRELATED", "COVER", "CREATE", "CURRENT", "CYCLE",
    "DATABASE", "DATASET", "DATASTORE", "DECLARE", "DECREMENT", "DEFAULT", "DELETE", "DERIVED",
    "DESC", "DESCRIBE", "DISTINCT", "DO", "DROP",
    "EACH", "ELEMENT", "ELSE", "END", "ESCAPE", "EVERY", "EXCEPT", "EXCLUDE", "EXECUTE", "EXISTS", "EXPLAIN",
    "FALSE", "FETCH", "FILTER", "FIRST", "FLATTEN", "FLATTEN_KEYS", "FLUSH", "FOLLOWING", "FOR", "FORCE",
    "FROM", "FTS", "FUNCTION",
    "GOLANG", "GRANT", "GROUP", "GROUPS", "GSI", "HASH", "HAVING",
    "IF", "IGNORE", "ILIKE", "IN", "INCLUDE", "INCREMENT", "INDEX", "INFER", "INLINE", "INNER",
    "INSERT", "INTERSECT", "INTO", "IS", "ISOLATION", "JAVASCRIPT", "JOIN",
    "KEY", "KEYS", "KEYSPACE", "KNOWN",
    "LANGUAGE", "LAST", "LATERAL", "LEFT", "LET", "LETTING", "LEVEL", "LIKE", "LIMIT", "LSM",
    "MAP", "MAPPING", "MATCHED", "MATERIALIZED", "MAXVALUE", "MERGE", "MINVALUE", "MISSING",
    "NAMESPACE", "NEST", "NEXT", "NEXTVAL", "NL", "NO", "NOT", "NTH_VALUE", "NULL", "NULLS", "NUMBER",
    "OBJECT", "OFFSET", "ON", "OPTION", "OPTIONS", "OR", "ORDER", "OTHERS", "OUTER", "OVER",
    "PARSE", "PARTITION", "PASSWORD", "PATH", "POOL", "PRECEDING", "PREPARE", "PREV", "PREVIOUS", "PREVVAL",
    "PRIMARY", "PRIVATE", "PRIVILEGE", "PROBE", "PROCEDURE", "PUBLIC",
    "RANGE", "RAW", "READ", "REALM", "RECURSIVE", "REDUCE", "RENAME", "REPLACE", "RESPECT", "RESTART",
    "RESTRICT", "RETURN", "RETURNING", "REVOKE", "RIGHT", "ROLE", "ROLLBACK", "ROW", "ROWS",
    "SATISFIES", "SAVEPOINT", "SCHEMA", "SCOPE", "SELECT", "SELF", "SEQUENCE", "SET", "SHOW", "SOME",
    "START", "STATISTICS", "STRING", "SYSTEM", "THEN", "TIES", "TO", "TRAN", "TRANSACTION", "TRIGGER", "TRUE",
    "TRUNCATE", "UNBOUNDED", "UNDER", "UNION", "UNIQUE", "UNKNOWN", "UNNEST", "UNSET", "UPDATE", "UPSERT",
    "USE", "USER", "USERS", "USING", "VALIDATE", "VALUE", "VALUED", "VALUES", "VECTOR", "VIA", "VIEW",
    "WHEN", "WHERE", "WHILE", "WINDOW", "WITH", "WITHIN", "WORK", "XOR", "_INDEX_CONDITION", "_INDEX_KEY",
};
} // namespace

bool CouchbaseSqlParser::nameToken() const {
  if (current().kind == TokenKind::Identifier) return true;
  if (current().kind != TokenKind::Word) return false;
  const auto name = asciiUpper(current().value);
  return !std::binary_search(std::begin(reserved), std::end(reserved), name);
}

Parser::DmlGrammar CouchbaseSqlParser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.defaultValues = grammar.defaultExpression = grammar.naturalUsing = grammar.leadingWith = false;
  return grammar;
}

bool CouchbaseSqlParser::dialectRowSourceAhead() const {
  return !(at("(") && queryAhead(1));
}

std::optional<NamePart> CouchbaseSqlParser::namespaceName(bool systemAllowed) {
  if (!at(":", 1)) return {};
  NamePart name;
  if (at("DEFAULT") || at("SYSTEM")) {
    const bool system = at("SYSTEM");
    if (system && !systemAllowed) fail("Couchbase scope and collection DDL uses the default namespace");
    const auto token = take();
    name = {context_.ast.intern(system ? "system" : "default"), false, token.range};
    context_.identifierRanges.push_back(token.range);
  } else {
    name = namePart();
    const auto &spelling = context_.ast.identifier(name.identifier);
    if (spelling != "default" && (!systemAllowed || spelling != "system"))
      fail(systemAllowed ? "Couchbase SQL++ namespace must be default or system"
                         : "Couchbase scope and collection DDL uses the default namespace");
  }
  expect(":");
  return name;
}

TableSource CouchbaseSqlParser::keyspace(NameCompletionKind completion, bool allowAlias) {
  TableSource source;
  const auto begin = current().range.begin;
  auto &detail = source.couchbaseSource.emplace();
  detail.nameSpace = namespaceName(true);
  source.name = referencedName(completion);
  if (source.name.size() != 1 && source.name.size() != 3)
    fail("Couchbase SQL++ keyspaces use a collection or bucket.scope.collection");
  if (allowAlias) source.alias = alias(true);
  source.range = detail.origin = {begin, previous().range.end};
  return source;
}

TableSource CouchbaseSqlParser::dialectRowSource() {
  TableSource source;
  const auto begin = current().range.begin;
  const bool namespacePrefix = at(":", 1) && (nameToken() || at("DEFAULT") || at("SYSTEM"));
  const bool dotted = at(".", 1);
  const bool fullPath = dotted && at(".", 3) && !at("[", 5) && !at(".", 5);
  const bool expressionFollows = at("(", 1) || at("[", 1) || at("+", 1) || at("-", 1) ||
      at("*", 1) || at("/", 1) || at("%", 1) || at("||", 1);
  if (namespacePrefix || (nameToken() && !expressionFollows && (!dotted || fullPath))) {
    source = keyspace(NameCompletionKind::RowSource);
  } else {
    auto &expressionSource = source.couchbaseSource.emplace();
    expressionSource.kind = CouchbaseSourceKind::Expression;
    expressionSource.expression = expression();
    requireScalar(expressionSource.expression);
    source.alias = alias(true);
  }
  useKeyspaceHint(source);
  source.range = source.couchbaseSource->origin = {begin, previous().range.end};
  return source;
}

CouchbaseIndexEngine CouchbaseSqlParser::indexEngine() {
  if (!eat("USING")) return CouchbaseIndexEngine::ImplicitGsi;
  if (eat("GSI")) return CouchbaseIndexEngine::Gsi;
  expect("FTS");
  return CouchbaseIndexEngine::Fts;
}

void CouchbaseSqlParser::useKeyspaceHint(TableSource &source) {
  if (!eat("USE")) return;
  auto &detail = *source.couchbaseSource;
  if (detail.kind != CouchbaseSourceKind::Keyspace) fail("Couchbase SQL++ hints require a named keyspace");
  if (eat("INDEX")) {
    auto &indexes = detail.indexes.emplace();
    expect("(");
    if (!eat(")")) {
      do {
        const auto begin = current().range.begin;
        std::optional<NamePart> name;
        if (!at("USING")) name = namePart();
        const auto engine = indexEngine();
        syntaxNode();
        indexes.push_back({name, engine, {begin, previous().range.end}});
      } while (eat(","));
      expect(")");
    }
  } else {
    detail.primaryKeysKeyword = eat("PRIMARY");
    expect("KEYS");
    detail.keys = expression();
    requireScalar(detail.keys);
  }
  if (at("USE")) fail("Couchbase SQL++ accepts one USE hint per keyspace");
  source.range.end = detail.origin.end = previous().range.end;
}

std::optional<TableSource> CouchbaseSqlParser::dialectLateralJoin() {
  const auto unnest = [&](std::size_t offset) { return at("UNNEST", offset) || at("FLATTEN", offset); };
  const bool left = at("LEFT") && (unnest(1) || (at("OUTER", 1) && unnest(2)));
  const bool inner = at("INNER") && unnest(1);
  if (!left && !inner && !unnest(0)) return {};
  const auto begin = current().range.begin;
  if (left || inner) take();
  if (left) eat("OUTER");
  TableSource source;
  source.join = left ? JoinKind::Left : JoinKind::Inner;
  auto &detail = source.couchbaseSource.emplace();
  detail.kind = CouchbaseSourceKind::Unnest;
  detail.flatten = eat("FLATTEN");
  if (!detail.flatten) expect("UNNEST");
  detail.expression = expression();
  requireScalar(detail.expression);
  source.alias = alias(true);
  if (!source.alias) {
    const auto &value = context_.ast.expression(detail.expression);
    if ((value.kind == ExprKind::Name || value.kind == ExprKind::CouchbaseField) && !value.name.empty())
      source.alias = value.name.back();
  }
  source.range = detail.origin = {begin, previous().range.end};
  return source;
}

ExprId CouchbaseSqlParser::specializedValue() {
  const auto begin = current().range.begin;
  if (eat("MISSING")) return node({ExprKind::CouchbaseMissing, previous().range, {}, {}, {}});
  const bool object = at("{");
  if (!object && !at("[")) return 0;
  take();
  const auto end = object ? "}" : "]";
  std::vector<ExprId> elements;
  if (!at(end)) {
    do {
      if (at(end)) fail("Couchbase SQL++ constructors require an expression after a comma");
      elements.push_back(expression());
      if (object) {
        expect(":");
        elements.push_back(expression());
      }
    } while (eat(","));
  }
  expect(end);
  return node({object ? ExprKind::CouchbaseObject : ExprKind::ArrayConstructor,
               {begin, previous().range.end}, object ? "{}" : "[]", {}, std::move(elements)});
}

ExprId CouchbaseSqlParser::postfix(ExprId base) {
  const auto begin = context_.ast.expression(base).range.begin;
  while (true) {
    if (eat(".")) {
      auto field = namePart();
      base = node({ExprKind::CouchbaseField, {begin, field.range.end}, {}, {field}, {base}});
    } else if (eat("[")) {
      const bool all = at("]");
      const auto lower = all || at(":") ? ExprId{0} : expression();
      const bool slice = all || eat(":");
      const auto upper = slice && !at("]") ? expression() : ExprId{0};
      std::vector<ExprId> operands{base};
      if (lower) operands.push_back(lower);
      if (upper) operands.push_back(upper);
      const auto shape = all ? "[]" : !slice ? "" : lower && upper ? "[start:end]" :
          lower ? "[start:]" : upper ? "[:end]" : "[:]";
      expect("]");
      base = node({slice ? ExprKind::CouchbaseSlice : ExprKind::Subscript,
                   {begin, previous().range.end}, shape, {}, std::move(operands)});
    } else {
      return base;
    }
  }
}

int CouchbaseSqlParser::precedence(std::string_view op) const {
  if (op == "IS") return 75;
  if (op == "IN" || op == "WITHIN") return 70;
  if (op == "BETWEEN") return 65;
  if (op == "LIKE" || op == "ILIKE") return 60;
  if (op == "<" || op == ">" || op == "<=" || op == ">=") return 55;
  return Parser::precedence(op);
}

std::pair<std::string, int> CouchbaseSqlParser::binaryOperator() const {
  if (at("%") || at("^")) return {current().value, 90};
  if (at("||")) return {"||", 77};
  if (at("==")) return {"=", 50};
  return Parser::binaryOperator();
}

ExprId CouchbaseSqlParser::dialectPredicate(ExprId left, int minimum) {
  const auto begin = context_.ast.expression(left).range.begin;
  if (minimum <= precedence("IS") && eat("IS")) {
    const bool negate = eat("NOT");
    if (eat("DISTINCT")) {
      expect("FROM");
      const auto right = expression(precedence("IS") + 1);
      return node({ExprKind::Binary, {begin, previous().range.end},
                   negate ? "IS NOT DISTINCT FROM" : "IS DISTINCT FROM", {}, {left, right}});
    }
    if (completionNameAhead())
      nameCompletionProbe_->keywords = {"MISSING", "NULL", "VALUED", "KNOWN", "UNKNOWN", "DISTINCT FROM"};
    if (!at("MISSING") && !at("NULL") && !at("VALUED") && !at("KNOWN") && !at("UNKNOWN"))
      fail("expected a Couchbase SQL++ presence test");
    const auto test = std::string(negate ? "IS NOT " : "IS ") + asciiUpper(take().value);
    return node({ExprKind::CouchbasePresenceTest, {begin, previous().range.end}, test, {}, {left}});
  }
  const bool negate = at("NOT") && (at("IN", 1) || at("WITHIN", 1));
  if (minimum > precedence("IN") || (!negate && !at("IN") && !at("WITHIN"))) return 0;
  if (negate) take();
  const auto operation = std::string(negate ? "NOT " : "") + asciiUpper(take().value);
  const auto right = expression(precedence("IN") + 1);
  if (context_.ast.expression(right).kind == ExprKind::Row)
    fail("Couchbase SQL++ membership takes an array expression");
  return node({ExprKind::Binary, {begin, previous().range.end}, operation, {}, {left, right}});
}

std::optional<CouchbaseProjectionMode> CouchbaseSqlParser::projectionMode() {
  if (completionNameAhead())
    nameCompletionProbe_->keywords = {"RAW", "VALUE", "ELEMENT"};
  if (eat("RAW")) return CouchbaseProjectionMode::Raw;
  if (eat("VALUE")) return CouchbaseProjectionMode::Value;
  if (eat("ELEMENT")) return CouchbaseProjectionMode::Element;
  return {};
}

void CouchbaseSqlParser::selectPrefix(SelectStatement &query) {
  query.couchbaseProjection = projectionMode();
}

void CouchbaseSqlParser::selectAfterProjections(SelectStatement &query, bool) {
  if (!query.couchbaseProjection) return;
  if (query.projections.size() != 1)
    fail("Couchbase SQL++ raw projection takes one expression");
  if (context_.ast.expression(query.projections.front().expression).kind == ExprKind::Star)
    fail("Couchbase SQL++ raw projection requires an expression before wildcard expansion");
}

void CouchbaseSqlParser::bindings(SelectStatement &query, CouchbaseBindingKind kind) {
  do {
    const auto name = namePart();
    expect("=");
    const auto value = expression();
    requireScalar(value);
    syntaxNode();
    query.couchbaseBindings.push_back({kind, name, value, {name.range.begin, previous().range.end}});
  } while (eat(","));
}

void CouchbaseSqlParser::afterSelectFrom(SelectStatement &query) {
  if (!eat("LET")) return;
  bindings(query, CouchbaseBindingKind::Let);
  if (at("LET")) fail("write multiple Couchbase SQL++ LET declarations in one comma-separated clause");
}

bool CouchbaseSqlParser::dialectGroupingClause(SelectStatement &query) {
  do {
    const auto key = expression();
    requireScalar(key);
    syntaxNode();
    query.groupBy.push_back(key);
    if (eat("AS")) {
      const auto name = namePart();
      query.couchbaseBindings.push_back({CouchbaseBindingKind::GroupKey, name, key,
                                        {context_.ast.expression(key).range.begin, name.range.end}});
    }
  } while (eat(","));
  if (eat("GROUP")) {
    const auto begin = previous().range.begin;
    expect("AS");
    const auto name = namePart();
    syntaxNode();
    query.couchbaseBindings.push_back({CouchbaseBindingKind::GroupRows, name, 0, {begin, name.range.end}});
  }
  return true;
}

void CouchbaseSqlParser::beforeSelectHaving(SelectStatement &query) {
  const bool letting = eat("LETTING");
  if (letting) {
    bindings(query, CouchbaseBindingKind::Letting);
    if (at("WHERE")) fail("Couchbase SQL++ WHERE must precede LETTING");
    if (at("LETTING")) fail("write multiple Couchbase SQL++ LETTING declarations in one comma-separated clause");
  }
  if (at("HAVING") && query.groupBy.empty() && !letting)
    fail("Couchbase SQL++ HAVING requires GROUP BY or LETTING");
}

void CouchbaseSqlParser::pagination(SelectStatement &query) {
  while (at("LIMIT") || at("OFFSET")) {
    const bool limit = eat("LIMIT");
    if (!limit) expect("OFFSET");
    auto &value = limit ? query.limit.count : query.limit.offset;
    if (value) fail("duplicate Couchbase SQL++ pagination clause");
    value = expression();
    requireScalar(value);
    query.limit.syntax = LimitSyntax::LimitOffset;
  }
}

std::optional<Statement> CouchbaseSqlParser::dialectStatement() {
  if (at("INSERT") || at("UPSERT")) return insertDocuments();
  if (at("UPDATE")) return modifyDocuments(true);
  if (at("DELETE")) return modifyDocuments(false);
  if ((at("CREATE") || at("DROP")) && (at("SCOPE", 1) || at("COLLECTION", 1)))
    return namespaceDdl();
  if (((at("CREATE") || at("DROP")) && (at("INDEX", 1) || (at("PRIMARY", 1) && at("INDEX", 2)))) ||
      (at("BUILD") && at("INDEX", 1)))
    return indexDdl();
  if (at("ALTER") && at("COLLECTION", 1))
    fail("Couchbase Server 7.6 SQL++ does not accept ALTER COLLECTION");
  return {};
}

void CouchbaseSqlParser::returningDocuments(Statement &statement) {
  if (!eat("RETURNING")) return;
  statement.couchbaseReturning = projectionMode();
  if (!statement.couchbaseReturning) {
    projections(statement.returning);
    return;
  }
  if (at("*")) fail("Couchbase SQL++ RETURNING RAW, VALUE or ELEMENT requires a scalar expression");
  const auto value = expression();
  requireScalar(value);
  if (at(",") || at("AS"))
    fail("Couchbase SQL++ RETURNING RAW, VALUE or ELEMENT requires one unnamed expression");
  statement.returning.push_back({value, {}});
}

Statement CouchbaseSqlParser::insertDocuments() {
  Statement statement;
  statement.kind = StatementKind::Insert;
  auto &insert = statement.couchbaseInsert.emplace();
  insert.upsert = eat("UPSERT");
  if (!insert.upsert) expect("INSERT");
  const auto begin = previous().range.begin;
  expect("INTO");
  statement.target = keyspace(NameCompletionKind::Relation);
  const auto scalar = [&] {
    const auto id = expression();
    requireScalar(id);
    return id;
  };
  if (eat("(")) {
    insert.primaryKeyword = eat("PRIMARY");
    expect("KEY");
    if (eat(",")) {
      insert.valuesRolesWritten = true;
      expect("VALUE");
      if (eat(",")) {
        insert.valuesOptionsWritten = true;
        expect("OPTIONS");
      }
    } else {
      insert.key = scalar();
      if (at(",") && at("VALUE", 1)) {
        take();
        take();
        insert.value = scalar();
      }
      if (eat(",")) {
        expect("OPTIONS");
        insert.options = scalar();
      }
    }
    expect(")");
  }
  if (insert.key) {
    if (!at("SELECT") && !at("WITH"))
      fail("Couchbase SQL++ INSERT with a key expression requires SELECT");
    statement.insertSource = InsertSource::Query;
    statement.source = storeQuery(select(false, true));
  } else {
    expect("VALUES");
    statement.insertSource = InsertSource::Values;
    do {
      expect("(");
      const auto key = scalar();
      expect(",");
      const auto value = scalar();
      std::vector<ExprId> document{key, value};
      if (eat(",")) document.push_back(scalar());
      expect(")");
      syntaxNode();
      statement.rows.push_back(std::move(document));
      if (!eat(",")) break;
      eat("VALUES");
    } while (true);
  }
  insert.origin = {begin, previous().range.end};
  returningDocuments(statement);
  return statement;
}

ExprId CouchbaseSqlParser::updatePath() {
  const auto name = namePart();
  const auto path = postfix(node({ExprKind::Name, name.range, {}, {name}, {}}));
  auto cursor = path;
  while (true) {
    checkStop(context_);
    const auto &component = context_.ast.expression(cursor);
    if (component.kind == ExprKind::Name) break;
    if (component.kind == ExprKind::CouchbaseSlice) {
      context_.report(DiagnosticCode::ExpectedToken, component.range,
                      "Couchbase SQL++ update paths take a single index in brackets");
      throw ParseFailure{};
    }
    cursor = component.operands.front();
  }
  return path;
}

ExprId CouchbaseSqlParser::expirationPath() {
  const auto base = primary();
  const auto &meta = context_.ast.expression(base);
  if (meta.kind != ExprKind::Call || meta.operands.size() > 1)
    fail("Couchbase SQL++ META takes at most one expression");
  expect(".");
  const auto field = namePart();
  if (context_.ast.identifier(field.identifier) != "expiration") {
    context_.report(DiagnosticCode::ExpectedToken, field.range,
                    "only META().expiration can be assigned in Couchbase SQL++ UPDATE");
    throw ParseFailure{};
  }
  const auto begin = meta.range.begin;
  return node({ExprKind::CouchbaseField, {begin, field.range.end}, {}, {field}, {base}});
}

void CouchbaseSqlParser::documentUpdateFor(Statement &statement, CouchbaseUpdateTerm &term) {
  do {
    bool startsGroup = true;
    do {
      const auto first = namePart();
      const bool namedPosition = eat(":");
      const auto item = namedPosition ? namePart() : first;
      const bool within = eat("WITHIN");
      if (!within) expect("IN");
      const auto input = expression();
      requireScalar(input);
      CouchbaseUpdateIterator iterator{statement.couchbaseBindings.size(), {}, input, within, startsGroup,
                                       {first.range.begin, previous().range.end}};
      syntaxNode();
      statement.couchbaseBindings.push_back({CouchbaseBindingKind::IterationItem, item, input, item.range});
      if (namedPosition) {
        syntaxNode();
        iterator.position = statement.couchbaseBindings.size();
        statement.couchbaseBindings.push_back({CouchbaseBindingKind::IterationPosition, first, 0, first.range});
      }
      term.iterators.push_back(std::move(iterator));
      startsGroup = false;
    } while (eat(","));
  } while (eat("FOR"));
  if (eat("WHEN")) {
    term.when = expression();
    requireScalar(term.when);
  }
  expect("END");
}

void CouchbaseSqlParser::documentUpdateTerms(Statement &statement, bool set) {
  do {
    const auto begin = current().range.begin;
    const bool meta = (nameToken() && asciiUpper(current().value) == "META") && at("(", 1);
    if (!set && meta) fail("Couchbase SQL++ UNSET takes a document path");
    const auto target = meta ? expirationPath() : updatePath();
    ExprId value = 0;
    if (set) {
      expect("=");
      value = expression();
      requireScalar(value);
    }
    const auto kind = meta ? CouchbaseUpdateKind::SetExpiration : set ? CouchbaseUpdateKind::Set : CouchbaseUpdateKind::Unset;
    CouchbaseUpdateTerm term{kind, target, value, {}, {}};
    if (eat("FOR")) {
      if (meta) fail("Couchbase SQL++ metadata assignment cannot have FOR");
      documentUpdateFor(statement, term);
    }
    term.origin = {begin, previous().range.end};
    syntaxNode();
    statement.couchbaseUpdates.push_back(std::move(term));
  } while (eat(","));
}

Statement CouchbaseSqlParser::modifyDocuments(bool update) {
  Statement statement;
  statement.kind = update ? StatementKind::Update : StatementKind::Delete;
  if (update) {
    expect("UPDATE");
  } else {
    expect("DELETE");
    expect("FROM");
  }
  statement.target = keyspace(NameCompletionKind::Relation);
  useKeyspaceHint(*statement.target);
  if (update) {
    if (eat("SET")) documentUpdateTerms(statement, true);
    if (eat("UNSET")) documentUpdateTerms(statement, false);
    if (statement.couchbaseUpdates.empty()) fail("Couchbase SQL++ UPDATE requires SET or UNSET");
    if (at("SET") || at("UNSET")) fail("Couchbase SQL++ UPDATE accepts SET followed by UNSET");
  }
  if (eat("WHERE")) {
    statement.where = expression();
    requireScalar(statement.where);
  }
  pagination(statement);
  if (update && statement.limit.offset) fail("Couchbase SQL++ UPDATE does not accept OFFSET");
  if (at("ORDER")) fail("Couchbase SQL++ document writes do not accept ORDER BY");
  returningDocuments(statement);
  return statement;
}

void CouchbaseSqlParser::requireStaticOption(ExprId root) {
  std::vector<ExprId> work{root};
  while (!work.empty()) {
    checkStop(context_);
    const auto id = work.back();
    work.pop_back();
    const auto &value = context_.ast.expression(id);
    const auto operation = value.kind == ExprKind::Call && value.name.size() == 1
        ? builtinOperator(Dialect::CouchbaseSql, {context_.ast.identifier(value.name.front().identifier)},
                          {value.name.front().quoted}, value.operands.size()) : std::nullopt;
    const bool dynamicCall = operation && (operation->volatility != FunctionVolatility::Immutable ||
                                           operation->kind != RoutineKind::Scalar);
    if (value.query || value.kind == ExprKind::Name || value.kind == ExprKind::Parameter ||
        value.kind == ExprKind::Window || dynamicCall) {
      context_.report(DiagnosticCode::ExpectedToken, value.range,
                      "Couchbase SQL++ DDL WITH values require static expressions");
      throw ParseFailure{};
    }
    work.insert(work.end(), value.operands.begin(), value.operands.end());
  }
}

Statement CouchbaseSqlParser::namespaceDdl() {
  const auto begin = current().range.begin;
  const bool create = eat("CREATE");
  if (!create) expect("DROP");
  const bool scope = eat("SCOPE");
  if (!scope) expect("COLLECTION");
  Statement statement;
  statement.kind = create ? StatementKind::Create : StatementKind::Drop;
  auto &ddl = statement.ddl.emplace();
  ddl.object = scope ? ObjectKind::Schema : ObjectKind::Table;
  auto &command = ddl.couchbaseNamespace.emplace();
  command.object = scope ? CouchbaseNamespaceObject::Scope : CouchbaseNamespaceObject::Collection;
  const auto guard = [&] {
    if (create) ifNotExists(ddl);
    else ifExists(ddl);
  };
  if (at("IF")) {
    guard();
    command.guard = CouchbaseExistencePlacement::Prefix;
  }
  const auto nameBegin = current().range.begin;
  command.nameSpace = namespaceName(false);
  ddl.name = referencedName(NameCompletionKind::Relation);
  if (scope ? ddl.name.size() != 2 :
              ddl.name.size() != 3 && (ddl.name.size() != 1 || command.nameSpace))
    fail(scope ? "Couchbase SQL++ scope paths use bucket.scope" :
                 "Couchbase SQL++ collection paths use bucket.scope.collection or a query-context name");
  command.nameOrigin = {nameBegin, previous().range.end};
  if (at("IF")) {
    if (command.guard != CouchbaseExistencePlacement::None)
      fail("a Couchbase SQL++ existence guard may only be specified once");
    guard();
    command.guard = CouchbaseExistencePlacement::Suffix;
  }
  if (create && !scope && eat("WITH")) {
    const auto &version = context_.options.nativeProductVersion;
    if (version && !version->couldMeet(7, 6))
      fail("Couchbase SQL++ collection options require Server 7.6 or later", DiagnosticCode::UnsupportedVersion);
    command.options = expression();
    requireScalar(command.options);
    requireStaticOption(command.options);
  }
  command.origin = {begin, previous().range.end};
  return statement;
}

void CouchbaseSqlParser::createIndexKeys(Statement &statement) {
  auto &ddl = *statement.ddl;
  auto &index = *ddl.couchbaseIndex;
  if (index.primary && at("("))
    fail("a Couchbase SQL++ primary index does not take a key list");
  if (!index.primary) {
    expect("(");
    do {
      StandaloneIndexElement<QualifiedName> key;
      key.expression = expression();
      requireScalar(key.expression);
      bool direction = false, missing = false;
      while (at("ASC") || at("DESC") || at("INCLUDE")) {
        if (eat("INCLUDE")) {
          const auto begin = previous().range.begin;
          expect("MISSING");
          if (missing) fail("Couchbase SQL++ index key may specify INCLUDE MISSING once");
          missing = true;
          const SourceRange range{begin, previous().range.end};
          index.includeMissing.emplace_back(ddl.keys.size(), range);
        } else {
          if (direction) fail("Couchbase SQL++ index key may specify a direction once");
          key.descending = eat("DESC");
          if (!key.descending) expect("ASC");
          direction = true;
        }
      }
      syntaxNode();
      ddl.keys.push_back(std::move(key));
    } while (eat(","));
    expect(")");
  }
  if (eat("PARTITION")) {
    expect("BY");
    expect("HASH");
    expect("(");
    do {
      const auto key = expression();
      requireScalar(key);
      index.hashPartitionKeys.push_back(key);
    } while (eat(","));
    expect(")");
  }
  if (!index.primary && eat("WHERE")) {
    ddl.predicate = expression();
    requireScalar(ddl.predicate);
  }
}

void CouchbaseSqlParser::buildIndexList(DdlSyntax &ddl) {
  expect("(");
  auto &names = ddl.couchbaseIndex->build;
  do {
    const auto begin = current().range.begin;
    syntaxNode();
    if (nameToken() && (at(",", 1) || at(")", 1))) {
      const auto name = namePart();
      names.push_back({name, name.range});
    } else {
      const auto value = expression();
      requireScalar(value);
      names.push_back({value, {begin, previous().range.end}});
    }
  } while (eat(","));
  expect(")");
}

Statement CouchbaseSqlParser::indexDdl() {
  const auto begin = current().range.begin;
  const bool create = eat("CREATE");
  const bool build = !create && eat("BUILD");
  if (!create && !build) expect("DROP");
  Statement statement;
  statement.kind = create ? StatementKind::Create : build ? StatementKind::Alter : StatementKind::Drop;
  auto &ddl = statement.ddl.emplace();
  ddl.object = ObjectKind::Index;
  auto &index = ddl.couchbaseIndex.emplace();
  index.action = create ? CouchbaseIndexAction::Create : build ? CouchbaseIndexAction::Build : CouchbaseIndexAction::Drop;
  index.primary = !build && eat("PRIMARY");
  expect("INDEX");
  const auto guard = [&] {
    if (create) ifNotExists(ddl);
    else ifExists(ddl);
  };
  if (!build && at("IF")) {
    guard();
    index.guard = CouchbaseExistencePlacement::Prefix;
  }
  if (!build && !(index.primary && (at("ON") || at("IF")))) {
    if (!create) index.nameSpace = namespaceName(false);
    ddl.name = referencedName(NameCompletionKind::Relation);
    if (!create && !at("ON") && ddl.name.size() == 2 && !index.primary) {
      index.legacyDropTarget = true;
      ddl.indexedTable.push_back(ddl.name.front());
      ddl.name.erase(ddl.name.begin());
    } else if (ddl.name.size() != 1 || index.nameSpace) {
      fail("Couchbase SQL++ expects an unqualified index name before ON");
    }
  }
  if (!build && at("IF")) {
    if (index.guard != CouchbaseExistencePlacement::None || (index.legacyDropTarget && index.nameSpace))
      fail("invalid placement of Couchbase SQL++ index existence guard");
    guard();
    index.guard = CouchbaseExistencePlacement::Suffix;
  }
  if (!index.legacyDropTarget) {
    expect("ON");
    auto target = keyspace(NameCompletionKind::Relation, false);
    if (target.couchbaseSource->nameSpace &&
        context_.ast.identifier(target.couchbaseSource->nameSpace->identifier) == "system")
      fail("Couchbase SQL++ indexes require a collection in the default namespace");
    index.nameSpace = target.couchbaseSource->nameSpace;
    ddl.indexedTable = std::move(target.name);
  }
  if (create) createIndexKeys(statement);
  if (build) buildIndexList(ddl);
  if (at("IF")) fail("write the existence guard before the Couchbase SQL++ index target");
  index.engine = indexEngine();
  if (create && eat("WITH")) {
    index.options = expression();
    requireScalar(index.options);
    requireStaticOption(index.options);
  }
  index.origin = {begin, previous().range.end};
  return statement;
}

void CouchbaseSqlParser::validateDialectStatement(const Statement &statement) {
  if (statement.ddl && (statement.ddl->couchbaseNamespace || statement.ddl->couchbaseIndex)) return;
  if (statement.target && statement.target->couchbaseSource &&
      (statement.couchbaseInsert || !statement.couchbaseUpdates.empty() || statement.kind == StatementKind::Delete))
    return;
  if (statement.kind == StatementKind::Select && !statement.valuesQuery && statement.tableQuery == TableQuerySyntax::None) {
    for (const auto &relation : statement.relations)
      if (relation.join == JoinKind::Cross && !relation.comma) {
        context_.report(DiagnosticCode::UnsupportedSyntax, relation.range,
                        "Couchbase SQL++ has comma joins and ANSI JOIN with ON");
        throw ParseFailure{};
      }
    return;
  }
  context_.report(DiagnosticCode::UnsupportedSyntax, statement.range,
                  "this Couchbase SQL++ statement is outside the local frontend's current coverage");
  throw ParseFailure{};
}

void validateCouchbaseIndex(Compilation &c, const ModelStatement &query) {
  const auto &ddl = *query.ddl;
  const auto &command = *ddl.couchbaseIndex;
  const auto issue = [&](SourceRange origin, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, origin, std::move(message));
  };
  if (command.action == CouchbaseIndexAction::Create) {
    constexpr std::string_view valid = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789#_-";
    if (!ddl.name.empty() && (ddl.name.front().empty() || ddl.name.front().find_first_not_of(valid) != std::string::npos))
      issue(command.origin, "invalid Couchbase SQL++ index name");
    if (command.engine == CouchbaseIndexEngine::Fts)
      issue(command.origin, "Couchbase SQL++ CREATE INDEX requires GSI");
    for (const auto &[key, origin] : command.includeMissing)
      if (key) issue(origin, "Couchbase SQL++ INCLUDE MISSING is only valid on the leading index key");

    const auto indexable = [&](ExprId id, bool requireDocument) {
      if (!id) return;
      bool document = false, dynamic = false;
      std::vector<ExprId> work{id};
      while (!work.empty()) {
        checkStop(c);
        const auto &value = query.expressions.at(work.back());
        work.pop_back();
        document |= value.couchbaseName && value.couchbaseName->kind == CouchbaseNameBinding::Kind::Document;
        const auto op = value.kind == ExprKind::Call
            ? builtinOperator(c.dialect, value.name, value.nameQuoted, value.argumentCount()) : std::nullopt;
        const bool metadata = op && op->name == "META";
        document |= metadata;
        dynamic |= value.query || value.kind == ExprKind::Parameter || value.kind == ExprKind::Window ||
            (op && !metadata && (op->kind != RoutineKind::Scalar || op->volatility != FunctionVolatility::Immutable));
        work.insert(work.end(), value.operands.begin(), value.operands.end());
      }
      if (dynamic || (requireDocument && !document))
        issue(query.expressions.at(id).origin, "Couchbase index expression must be indexable and depend on the document");
    };
    for (const auto &key : ddl.keys) indexable(key.expression, true);
    for (const auto key : command.hashPartitionKeys) indexable(key, true);
    indexable(ddl.predicate, true);
    if (command.options) {
      const auto &options = query.expressions.at(command.options);
      if (options.kind != ExprKind::CouchbaseObject && options.kind != ExprKind::Null &&
          (options.type != ValueType::Unknown || options.kind == ExprKind::CouchbaseMissing ||
           options.kind == ExprKind::ArrayConstructor))
        issue(options.origin, "Couchbase index WITH requires a JSON options object");
      if (options.kind == ExprKind::CouchbaseObject)
        for (std::size_t i = 0; i < options.operands.size(); i += 2) {
          const auto &name = query.expressions.at(options.operands[i]);
          const auto &value = query.expressions.at(options.operands[i + 1]);
          const bool nonnegative = name.kind == ExprKind::String &&
              (name.value == "num_replica" || name.value == "num_partition");
          if (nonnegative && value.kind == ExprKind::Unary && value.value == "-" &&
              query.expressions.at(value.operands.front()).kind == ExprKind::Number &&
              std::strtod(query.expressions.at(value.operands.front()).value.c_str(), nullptr) > 0)
            issue(value.origin, "Couchbase index replica and partition counts cannot be negative");
        }
    }
  }
  for (const auto &entry : command.build) {
    const auto *id = std::get_if<ExprId>(&entry.value);
    if (!id) continue;
    const auto &value = query.expressions.at(*id);
    if (value.kind == ExprKind::ArrayConstructor) {
      for (const auto element : value.operands)
        if (const auto &item = query.expressions.at(element); item.type != ValueType::String && item.type != ValueType::Unknown)
          issue(item.origin, "Couchbase BUILD INDEX arrays must contain index names as strings");
    } else if (value.kind != ExprKind::String && value.type != ValueType::Unknown) {
      issue(value.origin, "Couchbase BUILD INDEX requires a string or an array of index names");
    }
  }
}

void validateCouchbaseNamespace(Compilation &c, const ModelStatement &query) {
  const auto &ddl = *query.ddl;
  const auto &command = *ddl.couchbaseNamespace;
  const auto &name = ddl.name.back();
  constexpr std::string_view valid =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-%";
  if (query.kind == StatementKind::Create && (name.empty() || name.size() > 251 ||
      name.find_first_not_of(valid) != std::string::npos || name.front() == '_' || name.front() == '%'))
    c.report(DiagnosticCode::InvalidQueryShape, command.nameOrigin,
             "invalid Couchbase scope or collection name");
  if (command.object == CouchbaseNamespaceObject::Collection && ddl.name.size() == 1 &&
      (query.context.database.empty() || query.context.schema.empty()))
    c.report(DiagnosticCode::InvalidQueryShape, command.nameOrigin,
             "an unqualified Couchbase collection requires the bucket and scope query context");
  if (!command.options) return;
  const auto &options = query.expressions.at(command.options);
  if (options.kind != ExprKind::CouchbaseObject) {
    if (options.type != ValueType::Unknown || options.kind == ExprKind::CouchbaseMissing ||
        options.kind == ExprKind::ArrayConstructor || options.kind == ExprKind::CouchbaseSlice)
      c.report(DiagnosticCode::InvalidQueryShape, options.origin,
               "Couchbase collection WITH requires an object containing maxTTL");
    return;
  }
  const ModelExpression *ttl = nullptr;
  bool dynamicField = false;
  for (std::size_t i = 0; i < options.operands.size(); i += 2) {
    checkStop(c);
    const auto &key = query.expressions.at(options.operands[i]);
    if (key.kind != ExprKind::String) {
      if (key.kind == ExprKind::Number || key.kind == ExprKind::Boolean || key.kind == ExprKind::Null ||
          key.kind == ExprKind::CouchbaseMissing || key.kind == ExprKind::ArrayConstructor ||
          key.kind == ExprKind::CouchbaseObject || key.kind == ExprKind::CouchbaseSlice)
        c.report(DiagnosticCode::InvalidQueryShape, key.origin, "Couchbase collection option names must be strings");
      dynamicField = true;
      continue;
    }
    if (key.value != "maxTTL")
      c.report(DiagnosticCode::InvalidQueryShape, key.origin, "unknown Couchbase collection option: " + key.value);
    else
      ttl = &query.expressions.at(options.operands[i + 1]);
  }
  if (!ttl) {
    if (!dynamicField)
      c.report(DiagnosticCode::InvalidQueryShape, options.origin, "Couchbase collection WITH requires maxTTL");
    return;
  }
  if (dynamicField) return; // A computed object key can override the literal.
  const auto *literal = ttl;
  const bool negative = ttl->kind == ExprKind::Unary && ttl->value == "-";
  if (negative) literal = &query.expressions.at(ttl->operands.front());
  const auto type = ttl->type;
  bool invalid = (type != ValueType::Unknown && type != ValueType::Integer && type != ValueType::Decimal) ||
      ttl->kind == ExprKind::CouchbaseMissing || ttl->kind == ExprKind::CouchbaseObject ||
      ttl->kind == ExprKind::ArrayConstructor;
  if (literal->kind == ExprKind::Number) {
    const auto value = (negative ? -1 : 1) * std::strtod(literal->value.c_str(), nullptr);
    invalid |= !std::isfinite(value) || value < -1 || value > 2147483647 || std::trunc(value) != value;
  }
  if (invalid)
    c.report(DiagnosticCode::InvalidQueryShape, ttl->origin,
             "Couchbase collection maxTTL must be an integer between -1 and 2147483647");
}

void validateCouchbaseInserts(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (!query.couchbaseInsert) continue;
    const auto &insert = *query.couchbaseInsert;
    if (query.target && query.target->couchbaseSource && query.target->couchbaseSource->nameSpace == "system")
      c.report(DiagnosticCode::InvalidQueryShape, query.target->sourceNameOrigin,
               "Couchbase SQL++ cannot write documents to the system namespace");
    const auto checkKey = [&](ExprId id) {
      const auto &key = query.expressions.at(id);
      const auto &type = c.model.types.get(key.sqlType);
      const bool knownScalar = type.family != TypeFamily::Unknown;
      if (type.arrayDimensions || type.structured || type.flavor == "json-object" ||
          type.flavor == "missing" || (knownScalar && valueCategory(type) != ValueType::String) ||
          (key.kind == ExprKind::String && key.value.empty()))
        c.report(DiagnosticCode::InvalidQueryShape, key.origin, "a Couchbase document key must be a nonempty string");
    };
    const auto checkOptions = [&](ExprId id) {
      if (!id) return;
      const auto &options = query.expressions.at(id);
      const auto &type = c.model.types.get(options.sqlType);
      if (type.arrayDimensions || type.flavor == "missing" || type.family != TypeFamily::Unknown)
        c.report(DiagnosticCode::InvalidQueryShape, options.origin, "Couchbase document OPTIONS must be a JSON object");
    };
    if (insert.key) {
      checkKey(insert.key);
      checkOptions(insert.options);
    }
    std::set<std::string_view> writtenKeys;
    for (const auto &row : query.rows) {
      checkStop(c);
      checkKey(row.front());
      const auto &key = query.expressions.at(row.front());
      if (key.kind == ExprKind::String && !key.value.empty() && !writtenKeys.insert(key.value).second)
        c.report(DiagnosticCode::InvalidQueryShape, key.origin,
                 "a Couchbase statement cannot write the same document key more than once");
      if (row.size() == 3) checkOptions(row[2]);
    }
  }
}

void validateCouchbaseSqlPagination(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    const auto validate = [&](ExprId id, std::string_view clause) {
      if (!id) return;
      const auto &expression = query.expressions.at(id);
      const auto &literal = expression.kind == ExprKind::Unary && expression.value == "-"
          ? query.expressions.at(expression.operands.front()) : expression;
      const auto &type = c.model.types.get(expression.sqlType);
      const auto family = type.family;
      bool invalid = type.arrayDimensions || expression.kind == ExprKind::CouchbaseObject ||
          expression.kind == ExprKind::CouchbaseMissing ||
          (family != TypeFamily::Unknown && family != TypeFamily::Integer && family != TypeFamily::Numeric &&
           family != TypeFamily::Decimal && family != TypeFamily::Floating);
      if (literal.kind == ExprKind::Number) {
        char *end = nullptr;
        const auto value = std::strtod(literal.value.c_str(), &end);
        if (end == literal.value.c_str() + literal.value.size())
          invalid |= !std::isfinite(value) || std::trunc(value) != value;
      }
      if (invalid)
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                 "Couchbase SQL++ " + std::string(clause) + " requires a numeric value with no fractional part");
    };
    validate(query.limit, "LIMIT");
    validate(query.offset, "OFFSET");
  }
}

} // namespace quesail::sql::compiler
