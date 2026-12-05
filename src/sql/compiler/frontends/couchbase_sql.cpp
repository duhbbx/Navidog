#include "frontends.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace navidog::sql::compiler {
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
  grammar.defaultValues = grammar.defaultExpression = grammar.naturalUsing = false;
  return grammar;
}

bool CouchbaseSqlParser::dialectRowSourceAhead() const {
  return !(at("(") && queryAhead(1));
}

TableSource CouchbaseSqlParser::dialectRowSource() {
  TableSource source;
  const auto begin = current().range.begin;
  auto &detail = source.couchbaseSource.emplace();
  const bool namespacePrefix = at(":", 1) && (nameToken() || at("DEFAULT") || at("SYSTEM"));
  const bool dotted = at(".", 1);
  const bool fullPath = dotted && at(".", 3) && !at("[", 5) && !at(".", 5);
  const bool expressionFollows = at("(", 1) || at("[", 1) || at("+", 1) || at("-", 1) ||
      at("*", 1) || at("/", 1) || at("%", 1) || at("||", 1);
  if (namespacePrefix || (nameToken() && !expressionFollows && (!dotted || fullPath))) {
    if (namespacePrefix) {
      if (at("DEFAULT") || at("SYSTEM")) {
        const bool system = at("SYSTEM");
        const auto token = take();
        detail.nameSpace = NamePart{context_.ast.intern(system ? "system" : "default"), false, token.range};
        context_.identifierRanges.push_back(token.range);
      } else {
        detail.nameSpace = namePart();
        const auto &name = context_.ast.identifier(detail.nameSpace->identifier);
        if (name != "default" && name != "system")
          fail("Couchbase SQL++ namespace must be default or system");
      }
      expect(":");
    }
    source.name = referencedName(NameCompletionKind::RowSource);
    if (source.name.size() != 1 && source.name.size() != 3)
      fail("Couchbase SQL++ keyspaces use a collection or bucket.scope.collection");
  } else {
    detail.kind = CouchbaseSourceKind::Expression;
    detail.expression = expression();
    requireScalar(detail.expression);
  }
  source.alias = alias(true);
  if (eat("USE")) {
    if (detail.kind != CouchbaseSourceKind::Keyspace) fail("USE KEYS requires a named keyspace");
    expect("KEYS");
    detail.keys = expression();
    requireScalar(detail.keys);
  }
  source.range = detail.origin = {begin, previous().range.end};
  return source;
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

void CouchbaseSqlParser::selectPrefix(SelectStatement &query) {
  if (completionNameAhead())
    nameCompletionProbe_->keywords = {"RAW", "VALUE", "ELEMENT"};
  if (eat("RAW")) query.couchbaseProjection = CouchbaseProjectionMode::Raw;
  else if (eat("VALUE")) query.couchbaseProjection = CouchbaseProjectionMode::Value;
  else if (eat("ELEMENT")) query.couchbaseProjection = CouchbaseProjectionMode::Element;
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

void CouchbaseSqlParser::validateDialectStatement(const Statement &statement) {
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

} // namespace navidog::sql::compiler
