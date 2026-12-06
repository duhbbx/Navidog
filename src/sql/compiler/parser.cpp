#include "navidog/sql/compiler/dialect_features.hpp"
#include "mysql_variables.hpp"
#include "local_scope.hpp"
#include "oracle_collection.hpp"
#include "parser.hpp"
#include "postgresql_keywords.hpp"
#include "sqlserver_session.hpp"
#include "sqlserver_syntax.hpp"
#include "sql_literal.hpp"
#include "trino_binary.hpp"
#include "navidog/sql/compiler/operator_catalog.hpp"
#include <algorithm>
#include <charconv>
#include <limits>
#include <set>
#include <unordered_set>
#include <utility>

namespace navidog::sql::compiler {
namespace {
bool reserved(std::string_view value) {
  static const std::unordered_set<std::string> words = {"SELECT",
                                                        "FROM",
                                                        "WHERE",
                                                        "GROUP",
                                                        "BY",
                                                        "HAVING",
                                                        "ORDER",
                                                        "LIMIT",
                                                        "OFFSET",
                                                        "FETCH",
                                                        "FIRST",
                                                        "NEXT",
                                                        "ROW",
                                                        "ROWS",
                                                        "ONLY",
                                                        "TOP",
                                                        "PERCENT",
                                                        "WITH",
                                                        "TIES",
                                                        "DISTINCT",
                                                        "ALL",
                                                        "AS",
                                                        "JOIN",
                                                        "INNER",
                                                        "LEFT",
                                                        "RIGHT",
                                                        "FULL",
                                                        "OUTER",
                                                        "CROSS",
                                                        "ON",
                                                        "USING",
                                                        "NATURAL",
                                                        "AND",
                                                        "OR",
                                                        "XOR",
                                                        "NOT",
                                                        "IN",
                                                        "IS",
                                                        "NULL",
                                                        "TRUE",
                                                        "FALSE",
                                                        "BETWEEN",
                                                        "LIKE",
                                                        "ILIKE",
                                                        "ASC",
                                                        "DESC",
                                                        "NULLS",
                                                        "LAST",
                                                        "UNION",
                                                        "INTERSECT",
                                                        "EXCEPT",
                                                        "MINUS",
                                                        "OVER",
                                                        "PARTITION",
                                                        "WINDOW",
                                                        "QUALIFY",
                                                        "FOR",
                                                        "UPDATE",
                                                        "INTO",
                                                        "RETURNING",
                                                        "CONNECT",
                                                        "START",
                                                        "MODEL",
                                                        "CASE",
                                                        "WHEN",
                                                        "THEN",
                                                        "ELSE",
                                                        "END",
                                                        "EXISTS",
                                                        "LATERAL",
                                                        "COLLATE",
                                                        "ESCAPE",
                                                        "DIV",
                                                        "MOD",
                                                        "REGEXP",
                                                        "RLIKE",
                                                        "MATCH",
                                                        "GLOB",
                                                        "SIMILAR",
                                                        "ANY",
                                                        "SOME",
                                                        "FILTER",
                                                        "WITHIN",
                                                        "VALUES",
                                                        "INSERT",
                                                        "DELETE",
                                                        "CREATE",
                                                        "DROP",
                                                        "ALTER",
                                                        "CAST",
                                                        "TABLE",
                                                        "DATABASE",
                                                        "SCHEMA",
                                                        "ISNULL",
                                                        "NOTNULL",
                                                        "AT",
                                                        "TIME",
                                                        "ZONE",
                                                        "OPERATOR",
                                                        "SQL_CALC_FOUND_ROWS",
                                                        "STRAIGHT_JOIN",
                                                        "SQL_SMALL_RESULT",
                                                        "SQL_BIG_RESULT",
                                                        "SQL_BUFFER_RESULT",
                                                        "HIGH_PRIORITY",
                                                        "LOW_PRIORITY",
                                                        "SQL_NO_CACHE",
                                                        "SQL_CACHE",
                                                        "PRIOR",
                                                        "NOCYCLE",
                                                        "LOCK",
                                                        "SHARE",
                                                        "SKIP",
                                                        "INSERT",
                                                        "DELETE",
                                                        "SET",
                                                        "VALUES",
                                                        "VALUE",
                                                        "DEFAULT",
                                                        "RETURNING",
                                                        "OUTPUT",
                                                        "CONFLICT",
                                                        "DO",
                                                        "NOTHING",
                                                        "DUPLICATE",
                                                        "KEY",
                                                        "CONSTRAINT",
                                                        "IGNORE",
                                                        "LOW_PRIORITY",
                                                        "HIGH_PRIORITY",
                                                        "QUICK",
                                                        "RECURSIVE",
                                                        "ANY",
                                                        "SOME",
                                                        "TRUNCATE",
                                                        "RENAME",
                                                        "COMMENT",
                                                        "VIEW",
                                                        "INDEX",
                                                        "SEQUENCE",
                                                        "PRIMARY",
                                                        "UNIQUE",
                                                        "FOREIGN",
                                                        "REFERENCES",
                                                        "CHECK",
                                                        "ADD",
                                                        "COLUMN",
                                                        "TO",
                                                        "TYPE",
                                                        "CASCADE",
                                                        "RESTRICT",
                                                        "CONSTRAINTS",
                                                        "ENGINE",
                                                        "CHARSET",
                                                        "TABLESPACE",
                                                        "INCLUDE",
                                                        "OPTION",
                                                        "PURGE",
                                                        "IDENTITY",
                                                        "GENERATED",
                                                        "ALWAYS",
                                                        "STORED",
                                                        "VIRTUAL",
                                                        "AUTO_INCREMENT",
                                                        "PERSISTED",
                                                        "INCREMENT",
                                                        "MINVALUE",
                                                        "MAXVALUE",
                                                        "CACHE",
                                                        "CYCLE"};
  return words.count(asciiUpper(value)) != 0;
}
struct DepthGuard {
  std::size_t &depth;
  explicit DepthGuard(std::size_t &d) : depth(d) { ++depth; }
  ~DepthGuard() { --depth; }
};
} // namespace
Parser::Parser(Compilation &c) : context_(c) {
  for (const auto &token : c.tokens)
    if (token.kind != TokenKind::Comment)
      tokens_.push_back(token);
}
void Parser::setTypeTokenStream(const std::vector<Token> &tokens) {
  if(tokens.empty() || tokens.back().kind!=TokenKind::End || tokens.size()-1>context_.options.limits.tokens)
    throw std::invalid_argument("invalid type token stream");
  tokens_.clear();for(const auto &token:tokens)if(token.kind!=TokenKind::Comment)tokens_.push_back(token);
  mysqlClosingParens_.clear();
  cursor_=0;
}
void Parser::seek(std::size_t byteOffset) {
  checkStop(context_);
  cursor_=std::size_t(std::lower_bound(tokens_.begin(),tokens_.end(),byteOffset,
    [](const Token &token,std::size_t offset){return token.range.begin<offset;})-tokens_.begin());
  if(cursor_>=tokens_.size())cursor_=tokens_.size()-1;
}
BasicTypeSpec<QualifiedName> Parser::parseTypeAt(std::size_t byteOffset) {
  seek(byteOffset);
  return typeSpec();
}
std::pair<TriggerSyntax, std::size_t> Parser::parseMySqlTriggerHeaderAt(std::size_t byteOffset) {
  seek(byteOffset);
  auto trigger = mySqlTriggerHeader(false);
  return {std::move(trigger), current().range.begin};
}
const Token &Parser::current() const { return tokens_.at(cursor_); }
const Token &Parser::previous() const {
  return tokens_.at(cursor_ ? cursor_ - 1 : 0);
}
bool Parser::at(std::string_view value, std::size_t ahead) const {
  const auto &t = tokens_[std::min(cursor_ + ahead, tokens_.size() - 1)];
  return t.kind == TokenKind::Word
             ? asciiUpper(t.value) == value
             : t.kind == TokenKind::Symbol && t.value == value;
}
std::size_t Parser::keywordPhraseLength(std::string_view words) const {
  std::size_t offset = 0;
  while (!words.empty()) {
    const auto space = words.find(' ');
    if (!at(words.substr(0, space), offset++)) return 0;
    if (space == std::string_view::npos) break;
    words.remove_prefix(space + 1);
  }
  return offset;
}
std::optional<std::size_t> Parser::privilegeOnOffset(std::string_view recipient, bool allowOnCommit) const {
  std::size_t depth = 0;
  for (std::size_t offset = 0; cursor_ + offset < tokens_.size(); ++offset) {
    if ((offset & 255u) == 0) checkStop(context_);
    if (tokens_[cursor_ + offset].kind == TokenKind::End || at(";", offset) || (!depth && at(recipient, offset))) break;
    if (!depth && at("ON", offset) && (!allowOnCommit || !at("COMMIT", offset + 1))) return offset;
    if (at("(", offset)) ++depth;
    else if (depth && at(")", offset)) --depth;
  }
  return {};
}
bool Parser::eat(std::string_view value) {
  if (!at(value))
    return false;
  take();
  return true;
}
Token Parser::take() {
  if ((cursor_ & 255u) == 0)
    checkStop(context_);
  auto t = current();
  if (t.kind != TokenKind::End)
    ++cursor_;
  return t;
}
void Parser::expect(std::string_view value) {
  if (!eat(value))
    fail("expected '" + std::string(value) + "'");
}
[[noreturn]] void Parser::fail(std::string message, DiagnosticCode code) const {
  context_.report(code, current().range, std::move(message));
  throw ParseFailure{};
}
bool Parser::nameToken() const {
  return current().kind == TokenKind::Identifier ||
         (current().kind == TokenKind::Word &&
          !(dmlGrammar().mysql && at("XOR")) &&
          (!reserved(current().value) ||
           contextualIdentifier(current().value) ||
           (dmlGrammar().mysql && (at("VALUE") || (at("CHARSET") && at("(", 1)))) ||
           (context_.dialect == Dialect::SQLite && (at("TRUE") || at("FALSE") || at("KEY") || at("VALUE")))));
}
NamePart Parser::namePart(bool qualified) {
  // MySQL qualified identifiers and PostgreSQL attr_name admit keywords after
  // a dot. Keep other dialects conservative until their name rules are modeled.
  const bool qualifiedKeyword =
      qualified && current().kind == TokenKind::Word &&
      (dmlGrammar().mysql || context_.dialect == Dialect::PostgreSQL);
  if (current().kind == TokenKind::Identifier && current().value.empty() && context_.dialect != Dialect::CouchbaseSql)
    fail("empty quoted identifier");
  if (!nameToken() && !qualifiedKeyword) {
    if (qualified && context_.dialect==Dialect::SQLServer && (at("IDENTITYCOL") || at("ROWGUIDCOL")))
      fail("SQL Server implicit identity/rowguid column references require attribute binding",DiagnosticCode::UnsupportedSyntax);
    fail("expected identifier (quote reserved names)");
  }
  auto token = take();
  context_.identifierRanges.push_back(token.range);
  if (context_.options.extension == SqlExtension::Yellowbrick && token.value.size() > 128) {
    std::size_t boundary = 128;
    while ((static_cast<unsigned char>(token.value[boundary]) & 0xc0) == 0x80) --boundary;
    token.value.resize(boundary);
  }
  return {context_.ast.intern(token.value), token.kind == TokenKind::Identifier,
          token.range};
}
QualifiedName Parser::qualifiedName(bool allowStar, NameCompletionKind kind) {
  noteReferencedName(kind);
  QualifiedName name{namePart()};
  const bool trinoPath = context_.dialect == Dialect::Trino && allowStar;
  std::size_t limit = (trinoPath || (context_.dialect == Dialect::CouchbaseSql && allowStar))
      ? std::max<std::size_t>(4, std::min<std::size_t>(64, context_.options.limits.nesting)) : 4;
  bool oracleRecord = false;
  const bool db2iSystemQualification = !allowStar && context_.options.extension == SqlExtension::Db2ForISystem;
  while (eat(".") || (db2iSystemQualification && eat("/"))) {
    if (name.size() == 4 && context_.dialect == Dialect::Oracle && allowStar) {
      oracleRecord = std::any_of(context_.names.localSymbols().begin(), context_.names.localSymbols().end(),
                                [](const auto &local) { return local.record; });
      if (oracleRecord) limit = std::max<std::size_t>(4, std::min<std::size_t>(64, context_.options.limits.nesting));
    }
    if (name.size() >= limit)
      fail(trinoPath ? "Trino row path exceeds the identifier depth limit"
                     : oracleRecord ? "PL/SQL record path exceeds the identifier depth limit"
                                    : "at most four name components are supported",
           trinoPath || oracleRecord ? DiagnosticCode::ResourceLimit : DiagnosticCode::UnsupportedSyntax);
    if (allowStar && eat("*")) {
      name.push_back({context_.ast.intern("*"), false, previous().range});
      break;
    }
    if (context_.dialect == Dialect::Oracle && context_.options.extension == SqlExtension::None &&
        name.size() <= 2 && current().kind == TokenKind::Word && !nameToken() &&
        oracleCollectionMethodSpec(asciiUpper(current().value))) {
      std::vector<std::string> receiver;
      for (const auto &part : name)
        receiver.push_back(canonicalIdentifier(context_.dialect, context_.ast.identifier(part.identifier), part.quoted));
      const auto &names = context_.names;
      const ExternalSymbol *local = nullptr;
      if (names.localScope) {
        local = names.localScope->find(receiver, false);
      } else {
        for (std::size_t i = 0; i < names.locals.size(); ++i) {
          if ((i & 255u) == 0) checkStop(context_);
          if (names.locals[i].name != receiver) continue;
          local = &names.locals[i];
          break;
        }
      }
      if (local && local->oracleCollection) {
        const auto method = take();
        context_.identifierRanges.push_back(method.range);
        name.push_back({context_.ast.intern(method.value), false, method.range});
        break;
      }
    }
    name.push_back(namePart(true));
  }
  return name;
}
bool Parser::completionNameAhead() const {
  if (!nameCompletionProbe_) return false;
  for (std::size_t i = cursor_; i < tokens_.size(); i += 2) {
    if (tokens_[i].range.begin == nameCompletionProbe_->offset) return true;
    if (i + 1 >= tokens_.size() || tokens_[i + 1].kind != TokenKind::Symbol ||
        tokens_[i + 1].value != ".") break;
  }
  return false;
}
void Parser::noteReferencedName(NameCompletionKind kind) {
  if (kind == NameCompletionKind::None || !completionNameAhead()) return;
  nameCompletionProbe_->kind = kind;
  nameCompletionProbe_->ctes = completionCtes_;
}
void Parser::noteTableColumn(const QualifiedName &table, const std::optional<NamePart> &alias) {
  if (table.empty() || !completionNameAhead()) return;
  const auto canonical = [&](const NamePart &name) {
    return canonicalIdentifier(context_.dialect, context_.ast.identifier(name.identifier), name.quoted);
  };
  auto &site = *nameCompletionProbe_;
  site.kind = NameCompletionKind::TableColumn;
  site.columnTable.clear();
  for (const auto &part : table) site.columnTable.push_back(canonical(part));
  site.columnAlias = alias ? canonical(*alias) : site.columnTable.back();
}
void Parser::noteTableColumn(const TableSource &table) {
  noteTableColumn(table.name, table.alias);
  if (!table.informixLocation || !completionNameAhead()) return;
  const auto &location = *table.informixLocation;
  nameCompletionProbe_->informixRemoteRelation = location.server.has_value();
  if (location.database)
    nameCompletionProbe_->informixDatabase = canonicalIdentifier(
        context_.dialect, context_.ast.identifier(location.database->identifier), false);
}

void Parser::groupingClause(Statement &s) {
  using Group=std::vector<ExprId>;using Sets=std::vector<Group>;
  const auto maxSets=std::min<std::size_t>(4096,context_.options.limits.groupingSets);
  const auto maxRefs=std::min<std::size_t>(65536,context_.options.limits.groupingReferences);
  bool advanced=false;
  const bool family=isMySqlDialect(context_.dialect);
  const bool cubrid=context_.dialect==Dialect::Cubrid;

  auto bound=[&](const Sets &sets){
    checkStop(context_);std::size_t refs=0;
    if(sets.size()>maxSets)fail("grouping set expansion limit exceeded",DiagnosticCode::ResourceLimit);
    for(const auto &set:sets){if(set.size()>maxRefs-refs)fail("grouping reference limit exceeded",DiagnosticCode::ResourceLimit);refs+=set.size();}
  };
  auto product=[&](const Sets &left,const Sets &right){
    if(!right.empty() && left.size()>maxSets/right.size())fail("grouping set product limit exceeded",DiagnosticCode::ResourceLimit);
    Sets out;std::size_t refs=0;
    for(const auto &a:left)for(const auto &b:right) {
      checkStop(context_);
      if(a.size()>maxRefs-refs || b.size()>maxRefs-refs-a.size())fail("grouping reference product limit exceeded",DiagnosticCode::ResourceLimit);
      refs+=a.size()+b.size();Group next=a;next.insert(next.end(),b.begin(),b.end());out.push_back(std::move(next));
    }
    return out;
  };
  std::function<Sets(std::size_t)> element;
  element=[&](std::size_t depth)->Sets {
    if(depth>=context_.options.limits.nesting)fail("grouping nesting limit exceeded",DiagnosticCode::ResourceLimit);
    checkStop(context_);
    if(at("GROUPING") && at("SETS",1)) {
      if(cubrid) fail("CUBRID groups with WITH ROLLUP", DiagnosticCode::UnsupportedSyntax);
      if(family)fail("GROUPING SETS is unavailable in the MySQL-family grammar baseline",DiagnosticCode::UnsupportedSyntax);
      advanced=true;take();take();expect("(");Sets out;
      if(at(")"))fail("GROUPING SETS requires at least one grouping set");
      do {auto child=element(depth+1);if(child.size()>maxSets-out.size())fail("grouping set list limit exceeded",DiagnosticCode::ResourceLimit);out.insert(out.end(),child.begin(),child.end());bound(out);}while(eat(","));
      expect(")");return out;
    }
    if((at("ROLLUP") || at("CUBE")) && at("(",1)) {
      if(cubrid) fail("CUBRID groups with WITH ROLLUP", DiagnosticCode::UnsupportedSyntax);
      if(family && at("CUBE"))fail("CUBE is unavailable in the MySQL-family grammar baseline",DiagnosticCode::UnsupportedSyntax);
      advanced=true;const bool cube=eat("CUBE");if(!cube)expect("ROLLUP");expect("(");
      if(at(")"))fail("ROLLUP/CUBE requires a grouping element");
      std::vector<Group> units;
      do {auto child=element(depth+1);if(child.size()!=1)fail("nested expansion inside ROLLUP/CUBE is not supported",DiagnosticCode::UnsupportedSyntax);units.push_back(std::move(child.front()));if(units.size()>maxRefs)fail("grouping element limit exceeded",DiagnosticCode::ResourceLimit);}while(eat(","));
      expect(")");Sets out;
      if(cube) {
        out={{}};
        for(const auto &unit:units){Sets choices{unit,{}};out=product(out,choices);}
      } else {
        Group all;for(const auto &unit:units){if(unit.size()>maxRefs-all.size())fail("ROLLUP reference limit exceeded",DiagnosticCode::ResourceLimit);all.insert(all.end(),unit.begin(),unit.end());}
        out.push_back(all);
        for(auto it=units.rbegin();it!=units.rend();++it){all.resize(all.size()-it->size());out.push_back(all);bound(out);}
      }
      bound(out);return out;
    }
    bool tuple=false;
    if(at("(")) {
      std::size_t level=0;
      for(std::size_t ahead=0;cursor_+ahead<tokens_.size();++ahead) {
        checkStop(context_);
        if(at("(",ahead))++level;
        else if(at(",",ahead) && level==1)tuple=true;
        else if(at(")",ahead) && --level==0) {
          tuple|=ahead==1;
          const auto next=std::min(cursor_+ahead+1,tokens_.size()-1);
          bool boundary=tokens_[next].kind==TokenKind::End;
          for(auto delimiter:{",", ")", ";", "HAVING", "WINDOW", "ORDER", "LIMIT", "OFFSET", "FETCH", "UNION", "EXCEPT", "INTERSECT", "MINUS", "WITH"})
            boundary|=at(delimiter,ahead+1);
          tuple &= boundary;break;
        }
      }
    }
    if(tuple && eat("(")) {
      Group group;
      if(eat(")")){advanced=true;return Sets{{}};}
      do {auto id=expression();requireScalar(id);group.push_back(id);if(group.size()>maxRefs)fail("grouping tuple limit exceeded",DiagnosticCode::ResourceLimit);}while(eat(","));
      expect(")");return Sets{std::move(group)};
    }
    auto id=expression();requireScalar(id);return Sets{{id}};
  };
  Sets expanded{{}};
  do {expanded=product(expanded,element(0));}while(eat(","));
  if(at("WITH") && at("ROLLUP", 1)) {
    take();
    take();
    if(!family && !cubrid)fail("WITH ROLLUP is unavailable in this SQL dialect",DiagnosticCode::UnsupportedSyntax);
    if(advanced || expanded.size()!=1 || expanded.front().empty())fail("WITH ROLLUP requires a plain grouping list");
    advanced=true;auto all=expanded.front();expanded.clear();
    for(;;){expanded.push_back(all);if(all.empty())break;all.pop_back();bound(expanded);}
  }
  if(advanced && context_.dialect==Dialect::SQLite)fail("grouping sets are not supported by SQLite",DiagnosticCode::UnsupportedSyntax);
  if(advanced && family) {
    // Canonical MySQL output uses WITH ROLLUP. Other expanded grouping
    // patterns cannot be represented by that syntax without a relational rewrite.
    bool rollup=expanded.size()>1 && expanded.front().size()+1==expanded.size();
    if(rollup)for(std::size_t i=0;i<expanded.size();++i)
      rollup &= expanded[i].size()==expanded.front().size()-i && std::equal(expanded[i].begin(),expanded[i].end(),expanded.front().begin());
    if(!rollup)fail("this MySQL-family baseline supports prefix ROLLUP only",DiagnosticCode::UnsupportedSyntax);
  }
  std::set<ExprId> seen;
  for(const auto &set:expanded)for(auto id:set)if(seen.insert(id).second)s.groupBy.push_back(id);
  if(advanced) {
    std::size_t refs=0;for(const auto &set:expanded)refs+=set.size();
    if(expanded.size()>maxSets-groupingSetCount_ || refs>maxRefs-groupingReferenceCount_)
      fail("cumulative grouping set/reference budget exceeded",DiagnosticCode::ResourceLimit);
    groupingSetCount_+=expanded.size();groupingReferenceCount_+=refs;s.groupingSets=std::move(expanded);
  }
}
void Parser::syntaxNode() {
  if (syntaxNodes_ + context_.ast.size() + context_.ast.queryCount() >=
      context_.options.limits.nodes)
    fail("syntax node limit exceeded", DiagnosticCode::ResourceLimit);
  ++syntaxNodes_;
}
ExprId Parser::node(Expr expr) {
  if (syntaxNodes_ + context_.ast.size() + context_.ast.queryCount() >=
      context_.options.limits.nodes)
    fail("AST node limit exceeded", DiagnosticCode::ResourceLimit);
  for (auto operand : expr.operands)
    if (expr.kind != ExprKind::Call)
      requireScalar(operand);
  return context_.ast.add(std::move(expr));
}
void Parser::requireScalar(ExprId expression) {
  const auto &syntax = context_.ast.expression(expression);
  if (syntax.kind == ExprKind::PostgresCompositeWildcard || syntax.kind == ExprKind::TrinoRowWildcard ||
      syntax.kind == ExprKind::TrinoRelationOrRowWildcard)
    fail("composite wildcard is only supported as a projection", DiagnosticCode::UnsupportedSyntax);
  if (syntax.kind != ExprKind::Star) return;
  if (postgresTriggerPredicate_ && syntax.name.size() == 2) {
    const auto &first = syntax.name.front();
    const auto name = canonicalIdentifier(context_.dialect, context_.ast.identifier(first.identifier), first.quoted);
    if (name == "old" || name == "new") return;
  }
  fail("wildcard is only supported as a projection or a sole function argument",
       DiagnosticCode::UnsupportedSyntax);
}
std::pair<std::string, int> Parser::binaryOperator() const {
  if (at("OR"))
    return {"OR", precedence("OR")};
  if (at("AND"))
    return {"AND", precedence("AND")};
  for (auto op : {"=", "!=", "<>", "<", ">", "<=", ">=", "LIKE"})
    if (at(op))
      return {std::string(op) == "!=" ? "<>" : op, precedence(op)};
  if (at("+") || at("-"))
    return {current().value, 80};
  if (at("*") || at("/"))
    return {current().value, 90};
  return {"", -1};
}
int Parser::precedence(std::string_view op) const {
  if (op == "OR")
    return 10;
  if (op == "AND")
    return 20;
  if (op == "NOT")
    return 30;
  if (op == "IS" || op == "BETWEEN" || op == "IN" || op == "LIKE" ||
      op == "ILIKE")
    return 40;
  if (op == "UNARY")
    return 110;
  return 50; // comparison
}
int Parser::mysqlExpressionLevel(ExprId id) const {
  // 0=simple_expr, 1=bit_expr, 2=predicate, 3=bool_pri, 4=expr.
  // Parentheses promote any expression to simple_expr. Read previous() before
  // consuming the following operator: grouping parentheses are not AST nodes.
  const auto &e=context_.ast.expression(id);
  if (previous().range.end>e.range.end) return 0;
  if (e.kind==ExprKind::Unary) return e.value=="NOT"?4:0;
  if (e.kind==ExprKind::TruthTest) return context_.dialect==Dialect::MariaDB?3:4;
  if (e.kind==ExprKind::IsNull || e.kind==ExprKind::Quantified) return 3;
  if (e.kind==ExprKind::Between || e.kind==ExprKind::In || e.kind==ExprKind::LikeEscape) return 2;
  if (e.kind!=ExprKind::Binary) return 0;
  if (e.value=="AND" || e.value=="OR" || e.value=="XOR") return 4;
  if (e.value=="=" || e.value=="<>" || e.value=="<" || e.value==">" ||
      e.value=="<=" || e.value==">=" || e.value=="NULL_SAFE_EQUAL") return 3;
  if (e.value=="LIKE" || e.value=="NOT LIKE" || e.value=="REGEXP" || e.value=="NOT REGEXP" ||
      e.value=="MEMBER OF") return 2;
  return e.value=="CONCAT"?0:1;
}
int Parser::postgresqlNonAssociativeLevel(ExprId id) const {
  const auto &e=context_.ast.expression(id);
  if (previous().range.end>e.range.end) return -1;
  if (e.kind==ExprKind::Between || e.kind==ExprKind::LikeEscape) return 60;
  // IN(list), IS NULL/TRUE and quantified comparisons end in a fixed token
  // rather than a recursive a_expr. PostgreSQL permits chains after them.
  if (e.kind!=ExprKind::Binary) return -1;
  if (e.value=="LIKE" || e.value=="NOT LIKE" || e.value=="ILIKE" || e.value=="NOT ILIKE" ||
      postgresSimilarMatchOperator(e.value)) return 60;
  if (e.value=="IS DISTINCT FROM" || e.value=="IS NOT DISTINCT FROM") return 40;
  if (e.value=="=" || e.value=="<>" || e.value=="<" || e.value==">" || e.value=="<=" || e.value==">=") return 50;
  return -1;
}
int Parser::collationPrecedence() const {
  if (dmlGrammar().mysql || context_.dialect == Dialect::SQLServer) return 120;
  if (context_.dialect == Dialect::PostgreSQL || context_.dialect == Dialect::SQLite) return 105;
  return -1;
}
QualifiedName Parser::collationName() {
  if (completionNameAhead()) nameCompletionProbe_->collationName = true;
  if (context_.dialect == Dialect::PostgreSQL) {
    auto name = qualifiedName();
    if (name.size() > 2)
      fail("collation name allows only a schema qualifier");
    return name;
  }
  if (context_.dialect == Dialect::SQLServer && current().kind != TokenKind::Word)
    fail("SQL Server COLLATE requires an unquoted collation name");
  if ((context_.dialect == Dialect::MySQL || context_.dialect == Dialect::MariaDB) && at("BINARY"))
    fail("quote BINARY when it is used as a collation name");
  if ((context_.dialect == Dialect::SQLite || dmlGrammar().mysql) &&
      current().kind == TokenKind::String) {
    const auto literal = take();
    return {{context_.ast.intern(literal.value), true, literal.range}};
  }
  if (context_.dialect == Dialect::SQLite && at("BINARY")) {
    const auto token = take();
    context_.identifierRanges.push_back(token.range);
    return {{context_.ast.intern(token.value), false, token.range}};
  }
  return {namePart()};
}
ExprId Parser::expression(int minimum, bool postgresqlRestricted, bool enclosingCollation) {
  if (depth_ >= context_.options.limits.nesting)
    fail("expression nesting limit exceeded", DiagnosticCode::ResourceLimit);
  DepthGuard guard(depth_);
  auto begin = current().range.begin;
  ExprId left;
  if (postgresqlRestricted && at("NOT")) fail("NOT requires parentheses in a PostgreSQL BETWEEN lower bound");
  if (at("NOT") && context_.dialect!=Dialect::SQLite && minimum>precedence("NOT"))
    fail("NOT in an arithmetic/comparison operand requires parentheses");
  if (eat("NOT")) {
    auto operand = expression(precedence("NOT"),postgresqlRestricted);
    left = node(
        {ExprKind::Unary, {begin, previous().range.end}, "NOT", {}, {operand}});
  } else if (at("+") || at("-") ||
             ((context_.dialect == Dialect::Oracle || context_.dialect == Dialect::Exasol ||
               context_.options.extension == SqlExtension::EdbAdvancedServer) &&
              !at(".", 1) && (at("PRIOR") || at("CONNECT_BY_ROOT")))) {
    if (context_.dialect == Dialect::CouchbaseSql && at("+"))
      fail("Couchbase SQL++ does not support a unary plus");
    auto op = asciiUpper(take().value);
    const bool googleMinimum = context_.dialect == Dialect::GoogleSql && op == "-" &&
        current().kind == TokenKind::Number &&
        googleSqlInteger(current().value, true) == std::numeric_limits<std::int64_t>::min();
    const bool sparkSignedLiteral = context_.dialect == Dialect::SparkSql &&
        context_.options.extension != SqlExtension::Hive && op == "-" && current().kind == TokenKind::Number;
    auto operand = expression(precedence("UNARY"),postgresqlRestricted);
    if ((googleMinimum || sparkSignedLiteral) && context_.ast.expression(operand).kind == ExprKind::Number) {
      // The signed minimum is representable even when its positive magnitude is not.
      auto &literal = context_.ast.mutableExpression(operand);
      literal.value.insert(literal.value.begin(), '-');
      literal.range.begin = begin;
      left = operand;
    } else {
      left = node(
          {ExprKind::Unary, {begin, previous().range.end}, op, {}, {operand}});
    }
  } else
    left = postfix(window(primary()));
  while (true) {
    if (context_.dialect == Dialect::MySQL && context_.options.extension == SqlExtension::None && at(":="))
      fail("MySQL expression assignment requires an unparenthesized user variable");
    if ((context_.dialect == Dialect::MySQL || context_.dialect == Dialect::TiDB) &&
        context_.options.extension == SqlExtension::None && (at("->") || at("->>"))) {
      const auto op = current().value;
      const bool unquote = op == "->>";
      if (context_.dialect == Dialect::MySQL && !context_.options.mySqlAtLeast(5, 7, unquote ? 13 : 9))
        fail(unquote ? "->> requires MySQL 5.7.13 or later" : "-> requires MySQL 5.7.9 or later",
             DiagnosticCode::UnsupportedVersion);
      const auto &document = context_.ast.expression(left);
      if (document.kind != ExprKind::Name || document.range.begin != begin || previous().range.end != document.range.end)
        fail("MySQL JSON path operators require a column reference; use JSON_EXTRACT for general expressions");
      take();
      if (completionNameAhead()) nameCompletionProbe_->mySqlJsonArrowPath = true;
      if (current().kind != TokenKind::String) fail("the JSON path operator expects a quoted path literal");
      auto text = take();
      const auto path = node({ExprKind::String, text.range, std::move(text.value), {}, {}});
      left = node({ExprKind::Binary, {begin, text.range.end}, op, {}, {left, path}});
      continue;
    }
    if (!enclosingCollation && !postgresqlRestricted && minimum <= collationPrecedence() &&
        (at("COLLATE") || (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset))) {
      const auto &input = context_.ast.expression(left);
      const bool repeated = context_.dialect == Dialect::SQLServer && input.kind == ExprKind::Collate &&
                            previous().range.end == input.range.end;
      if (at("COLLATE")) {
        if (repeated)
          fail("a second SQL Server COLLATE requires parentheses around its operand");
        take();
        auto collation = collationName();
        left = node({ExprKind::Collate, {begin, previous().range.end}, {},
                     std::move(collation), {left}});
        if (context_.dialect == Dialect::PostgreSQL) left = postfix(left);
        continue;
      }
      if (!repeated && input.kind != ExprKind::Star && input.kind != ExprKind::Row)
        nameCompletionProbe_->collationSuffix = true;
    }
    if (!postgresqlRestricted && at("AT") && !dmlGrammar().mysql) {
      if (const auto zoned = timeZoneSuffix(left, begin, minimum)) {
        left = *zoned;
        continue;
      }
    }
    if (depth_==projectionExpressionDepth_ && trailingProjectionAlias()) break;
    // Compact PostgreSQL/SQLite null tests share the IS predicate precedence.
    // Keep this in the precedence loop: parsing it in primary()/postfix()
    // would incorrectly bind it more tightly than arithmetic expressions.
    if ((context_.dialect == Dialect::SQLite || (context_.dialect == Dialect::PostgreSQL && !postgresqlRestricted)) &&
        minimum <= precedence("IS") && (at("ISNULL") || at("NOTNULL") ||
          (context_.dialect == Dialect::SQLite && at("NOT") && at("NULL", 1)))) {
      if (context_.dialect==Dialect::PostgreSQL && postgresqlNonAssociativeLevel(left)==precedence("IS"))
        fail("non-associative PostgreSQL predicates require parentheses");
      const bool negate = !eat("ISNULL");
      if (negate && !eat("NOTNULL")) {
        expect("NOT");
        expect("NULL");
      }
      left = node({ExprKind::IsNull, {begin, previous().range.end},
                   negate ? "IS NOT NULL" : "IS NULL", {}, {left}});
      continue;
    }
    if (jsonMembershipDialect(context_.dialect) && context_.options.extension == SqlExtension::None &&
        minimum <= precedence("IN")) {
      const bool mysql = context_.dialect == Dialect::MySQL;
      const bool supported = !mysql || context_.options.mySqlAtLeast(8, 0, 17);
      using Completion = MySqlMemberCompletion;
      const auto note = [&](Completion site) {
        if (supported && completionNameAhead()) nameCompletionProbe_->mySqlMember = site;
      };
      if (supported && at("NOT") && at("MEMBER", 1) && (at("OF", 2) || at("(", 2)))
        fail("write NOT before the JSON membership predicate");
      if (mysqlExpressionLevel(left) <= 1) note(Completion::Lead);
      const bool followingMember = at("MEMBER") && (at("OF", 1) || at("(", 1) ||
          (nameCompletionProbe_ && cursor_ + 1 < tokens_.size() &&
           tokens_[cursor_ + 1].range.begin == nameCompletionProbe_->offset));
      if (followingMember) {
        if (!supported)
          fail("MEMBER OF requires MySQL 8.0.17 or later", DiagnosticCode::UnsupportedVersion);
        if (mysqlExpressionLevel(left) > 1)
          fail("MEMBER OF left operand requires parentheses");
        take();
        note(Completion::Tail);
        if (mysql) eat("OF");
        else expect("OF");
        expect("(");
        note(Completion::Document);
        const auto document = expression(100);
        expect(")");
        left = node({ExprKind::Binary, {begin, previous().range.end}, "MEMBER OF", {}, {left, document}});
        continue;
      }
    }
    const bool pgSimilar = context_.dialect == Dialect::PostgreSQL &&
                           usesCoreSqlGrammar(context_.options.extension) && at("SIMILAR", 1);
    const bool negated =
        at("NOT") &&
        (at("IN", 1) || at("BETWEEN", 1) || at("LIKE", 1) ||
         (dmlGrammar().mysql && (at("REGEXP",1) || at("RLIKE",1))) ||
         (context_.dialect == Dialect::SQLite && at("GLOB",1)) ||
         (context_.dialect == Dialect::PostgreSQL && at("ILIKE", 1)) || pgSimilar);
    // A GBase fragment condition ends at IN dbspace; IN (...) belongs to the condition.
    if (const auto native = dialectPredicate(left, minimum)) {
      left = native;
      continue;
    }
    const bool inPredicate = at("IN") && (!gbaseFragmentPredicate_ || at("(", 1));
    const auto predicate = at("IS") ? "IS"
                           : at("BETWEEN") || (negated && at("BETWEEN", 1))
                               ? "BETWEEN"
                           : inPredicate || (negated && at("IN", 1)) ? "IN"
                           : negated && at("ILIKE", 1)            ? "ILIKE"
                           : negated && at("GLOB", 1)             ? "GLOB"
                                                                  : "LIKE";
    const auto predicatePower = precedence(predicate);
    if (minimum <= predicatePower &&
        (at("IS") || at("BETWEEN") || inPredicate || negated)) {
      if (postgresqlRestricted && (!at("IS") ||
          !(at("DISTINCT",1) || (at("NOT",1) && at("DISTINCT",2)))))
        fail("this predicate requires parentheses in a PostgreSQL BETWEEN lower bound");
      if (context_.dialect==Dialect::PostgreSQL && postgresqlNonAssociativeLevel(left)==predicatePower)
        fail("non-associative PostgreSQL predicates require parentheses");
      if (dmlGrammar().mysql && mysqlExpressionLevel(left)>
          (at("IS")?3:context_.dialect==Dialect::MariaDB?2:1))
        fail("this predicate operand requires parentheses in this dialect");
      if (negated)
        take();
      if (eat("IS")) {
        bool negate = eat("NOT");
        const bool sqlServer = context_.dialect == Dialect::SQLServer;
        const auto distinctStatus = sqlServer
            ? featureStatus(context_.dialect, context_.options, SqlFeature::SqlServerDistinctComparison)
            : FeatureStatus::Unavailable;
        if (sqlServer && completionNameAhead()) {
          auto &choices = nameCompletionProbe_->keywords;
          choices = {"NULL"};
          if (!negate) choices.emplace_back("NOT NULL");
          if (distinctStatus == FeatureStatus::Available) {
            choices.emplace_back("DISTINCT FROM");
            if (!negate) choices.emplace_back("NOT DISTINCT FROM");
          }
        }
        if (context_.dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(context_.options.extension)) {
          if (completionNameAhead() && context_.options.postgresAtLeast(16))
            nameCompletionProbe_->postgresJsonPredicate = PostgresJsonPredicateCompletion::Operator;
          if (at("JSON")) {
            left = postgresJsonPredicate(left, begin, negate);
            continue;
          }
        }
        const bool sqlite = context_.dialect == Dialect::SQLite;
        const bool portableComparison = context_.dialect == Dialect::Firebird ||
                                        context_.dialect == Dialect::Trino;
        if (sqlServer && at("DISTINCT") && distinctStatus != FeatureStatus::Available)
          fail("IS [NOT] DISTINCT FROM requires SQL Server 2022 or later", DiagnosticCode::UnsupportedVersion);
        const bool distinctForm = (sqlite || portableComparison || context_.dialect == Dialect::PostgreSQL || sqlServer) && eat("DISTINCT");
        if (sqlite || distinctForm) {
          if (distinctForm) {
            if (completionNameAhead()) nameCompletionProbe_->keywords = {"FROM"};
            expect("FROM");
          }
          auto right = expression(predicatePower + 1,postgresqlRestricted);
          const bool different = distinctForm != negate;
          if (sqlite && context_.ast.expression(right).kind == ExprKind::Null) {
            left = node({ExprKind::IsNull, {begin, previous().range.end},
                         different ? "IS NOT NULL" : "IS NULL", {}, {left}});
          } else {
            left = node({ExprKind::Binary, {begin, previous().range.end},
                         different ? "IS DISTINCT FROM" : "IS NOT DISTINCT FROM", {}, {left, right}});
          }
          continue;
        }
        const bool hsql = context_.dialect == Dialect::HsqlDb;
        if (hsql && completionNameAhead()) {
          auto &choices = nameCompletionProbe_->keywords;
          choices = {"NULL", "TRUE", "FALSE", "UNKNOWN"};
          if (!negate) {
            choices.insert(choices.end(), {"NOT NULL", "NOT TRUE", "NOT FALSE", "NOT UNKNOWN"});
          }
        }
        if ((hsql || context_.dialect == Dialect::PostgreSQL || context_.dialect == Dialect::Firebird || dmlGrammar().mysql) &&
            (at("TRUE") || at("FALSE") || at("UNKNOWN"))) {
          const auto test = asciiUpper(take().value);
          left = node({ExprKind::TruthTest, {begin, previous().range.end},
                       std::string(negate ? "IS NOT " : "IS ") + test, {}, {left}});
          continue;
        }
        expect("NULL");
        left = node({ExprKind::IsNull,
                     {begin, previous().range.end},
                     negate ? "IS NOT NULL" : "IS NULL",
                     {},
                     {left}});
      } else if (eat("BETWEEN")) {
        bool symmetric = false;
        if (context_.dialect == Dialect::PostgreSQL) {
          symmetric = eat("SYMMETRIC");
          if (!symmetric) eat("ASYMMETRIC");
        }
        // SQLite's first BETWEEN bound is a full expression up to AND;
        // unlike the high bound it can contain equal-precedence comparisons.
        const bool strictMysql=dmlGrammar().mysql && context_.dialect!=Dialect::MariaDB;
        const bool pg=context_.dialect==Dialect::PostgreSQL;
        auto low = expression(context_.dialect==Dialect::SQLite || pg?21:strictMysql?61:
            dmlGrammar().mysql?predicatePower:std::max(51, predicatePower + 1),pg);
        expect("AND");
        auto high = expression(dmlGrammar().mysql?predicatePower:std::max(21, predicatePower + 1));
        left = node({ExprKind::Between,
                     {begin, previous().range.end},
                     std::string(negated ? "NOT BETWEEN" : "BETWEEN") + (symmetric ? " SYMMETRIC" : ""),
                     {},
                     {left, low, high}});
      } else if (eat("IN")) {
        if (context_.dialect == Dialect::GoogleSql) {
          if (completionNameAhead()) nameCompletionProbe_->keywords = {"UNNEST", "("};
          if (at("UNNEST")) {
            const auto array = googleSqlUnnestArgument();
            left = node({ExprKind::In, {begin, previous().range.end},
                         negated ? "NOT IN UNNEST" : "IN UNNEST", {}, {left, array}});
            continue;
          }
        }
        expect("(");
        if (queryAhead()) {
          const auto query = nestedQuery();
          expect(")");
          Expr e{ExprKind::In,
                 {begin, previous().range.end},
                 negated ? "NOT IN" : "IN",
                 {},
                 {left}};
          e.query = query;
          left = node(std::move(e));
          continue;
        }
        std::vector<ExprId> args{left};
        const bool emptyAllowed = context_.dialect == Dialect::SQLite ||
            (context_.dialect == Dialect::H2 &&
             supportsH2ModeFeature(context_.options.extension, H2ModeFeature::EmptyIn));
        if (!emptyAllowed || !at(")"))
          do { args.push_back(expression()); } while (eat(","));
        expect(")");
        left = node({ExprKind::In,
                     {begin, previous().range.end},
                     negated ? "NOT IN" : "IN",
                     {},
                     std::move(args)});
      } else {
        if (context_.dialect==Dialect::SQLite && eat("GLOB")) {
          const auto pattern=expression(predicatePower+1);
          if (at("ESCAPE"))
            fail("SQLite GLOB ESCAPE requires a three-argument function model; unsupported here",DiagnosticCode::UnsupportedSyntax);
          left=node({ExprKind::Binary,{begin,previous().range.end},"NOT GLOB",{}, {left,pattern}});
          continue;
        }
        if (dmlGrammar().mysql && (eat("REGEXP") || eat("RLIKE"))) {
          const auto pattern=expression(context_.dialect==Dialect::TiDB?100:predicatePower+1);
          left=node({ExprKind::Binary,{begin,previous().range.end},"NOT REGEXP",{}, {left,pattern}});
          continue;
        }
        const bool similar = pgSimilar && eat("SIMILAR");
        if (similar) {
          if (completionNameAhead()) nameCompletionProbe_->keywords = {"TO"};
          expect("TO");
        }
        const bool insensitive = !similar &&
            context_.dialect == Dialect::PostgreSQL && eat("ILIKE");
        if (!similar && !insensitive)
          expect("LIKE");
        const auto patternMinimum=dmlGrammar().mysql && context_.dialect!=Dialect::MariaDB?100:predicatePower+1;
        auto right = expression(patternMinimum);
        std::vector<ExprId> operands{left, right};
        const bool escaped = eat("ESCAPE");
        if (escaped) operands.push_back(patternEscapeOperand(std::max(51, patternMinimum)));
        left = node({escaped ? ExprKind::LikeEscape : ExprKind::Binary,
                     {begin, previous().range.end},
                     similar ? "NOT SIMILAR TO" : insensitive ? "NOT ILIKE" : "NOT LIKE",
                     {},
                     std::move(operands)});
      }
      continue;
    }
    if (qualifyComparison_ == cursor_) break;
    auto [op, precedence] = binaryOperator();
    if (precedence < minimum || precedence < 0)
      break;
    if (postgresqlRestricted && (op=="LIKE" || op=="ILIKE" || op=="AND" || op=="OR" ||
                                 postgresSimilarMatchOperator(op)))
      fail("this operator requires parentheses in a PostgreSQL BETWEEN lower bound");
    if (context_.dialect==Dialect::PostgreSQL && postgresqlNonAssociativeLevel(left)==precedence)
      fail("non-associative PostgreSQL operators require parentheses");
    if (context_.dialect == Dialect::CouchbaseSql) {
      const auto &operand = context_.ast.expression(left);
      const auto comparison = [](std::string_view value) {
        return value == "=" || value == "<>" || value == "<" || value == ">" || value == "<=" || value == ">=";
      };
      if (comparison(op) && operand.kind == ExprKind::Binary && comparison(operand.value) &&
          operand.range.end == previous().range.end && this->precedence(operand.value) == precedence)
        fail("Couchbase SQL++ comparison operators at the same precedence require parentheses");
    }

    if (dmlGrammar().mysql && op!="AND" && op!="OR" && op!="XOR") {
      const bool comparison=op=="=" || op=="<>" || op=="<" || op==">" ||
          op=="<=" || op==">=" || op=="NULL_SAFE_EQUAL";
      const bool predicate=op=="LIKE" || op=="REGEXP";
      const bool simpleConcat = op == "CONCAT" && context_.options.extension != SqlExtension::MariaDbOracle;
      const auto maximum = comparison ? 3 : predicate && context_.dialect == Dialect::MariaDB ? 2 : simpleConcat ? 0 : 1;
      if (mysqlExpressionLevel(left)>maximum)
        fail("this operator operand requires parentheses in this dialect");
    }
    take();
    if (op == "SIMILAR TO") {
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"TO"};
      expect("TO");
    }
    if ((op == "=" || op == "<>" || op == "<" || op == ">" || op == "<=" ||
         op == ">=" || (context_.dialect == Dialect::PostgreSQL && postgresRegexMatchOperator(op))) &&
        (at("ANY") || at("ALL") || at("SOME"))) {
      if (postgresqlRestricted)
        fail("quantified comparisons require parentheses in a PostgreSQL BETWEEN lower bound");
      if (context_.dialect == Dialect::SQLite)
        fail("quantified comparison is unavailable in SQLite",
             DiagnosticCode::UnsupportedSyntax);
      auto quantifier = asciiUpper(take().value);
      expect("(");
      QueryId query=0;
      std::vector<ExprId> operands{left};
      if (context_.dialect==Dialect::PostgreSQL && !queryAhead())
        operands.push_back(expression());
      else
        query=nestedQuery();
      expect(")");
      Expr e{ExprKind::Quantified,
             {begin, previous().range.end},
             op + " " + quantifier,
             {},
             std::move(operands)};
      e.query = query;
      left = node(std::move(e));
      continue;
    }
    const auto operandMinimum=dmlGrammar().mysql &&
        ((op=="LIKE" && context_.dialect!=Dialect::MariaDB) ||
         (op=="REGEXP" && context_.dialect==Dialect::TiDB))?100:precedence+1;
    auto right = expression(operandMinimum,postgresqlRestricted);
    if (context_.dialect==Dialect::SQLite && op=="GLOB" && at("ESCAPE"))
      fail("SQLite GLOB ESCAPE requires a three-argument function model; unsupported here",DiagnosticCode::UnsupportedSyntax);
    std::vector<ExprId> operands{left, right};
    const bool escaped = (op == "LIKE" || op == "ILIKE" || postgresSimilarMatchOperator(op)) && eat("ESCAPE");
    if (escaped) operands.push_back(patternEscapeOperand(std::max(51, operandMinimum)));
    left = node({escaped ? ExprKind::LikeEscape : ExprKind::Binary,
                 {begin, previous().range.end},
                 std::move(op),
                 {},
                 std::move(operands)});
  }
  return left;
}
const RoutineDefinition *Parser::oracleAssociativeType(const QualifiedName &type) const {
  if (context_.dialect != Dialect::Oracle || context_.options.extension != SqlExtension::None ||
      context_.names.environment == SemanticEnvironment::Sql || type.size() > 2 ||
      context_.names.routines.empty()) return nullptr;
  std::vector<std::string> spelling;
  for (const auto &part : type)
    spelling.push_back(canonicalIdentifier(context_.dialect, context_.ast.identifier(part.identifier), part.quoted));
  const auto &routines = context_.names.routines;
  for (std::size_t i = 0; i < routines.size(); ++i) {
    if ((i & 255u) == 0) checkStop(context_);
    if (oracleLocalRoutineMatches(routines[i], spelling))
      return routines[i].oracleAssociativeType ? &routines[i] : nullptr;
  }
  return nullptr;
}
ExprId Parser::oracleAssociativeExpression(QualifiedName type, std::size_t begin, const RoutineDefinition &definition) {
  if (!context_.options.oracleAtLeast(18))
    fail("associative-array qualified expressions require Oracle 18 or later", DiagnosticCode::UnsupportedVersion);
  std::vector<ExprId> choices;
  bool indexed = false;
  if (!at(")")) do {
    if (choices.size() >= context_.options.limits.columnsPerQuery)
      fail("associative array choice limit exceeded", DiagnosticCode::ResourceLimit);
    if (at("FOR")) {
      const auto choice = oracleAssociativeIterator(definition, indexed);
      indexed |= context_.ast.expression(choice).oracleAssociativeIteration->association != OracleIteratorAssociation::Sequence;
      choices.push_back(choice);
      continue;
    }
    const auto first = current().range.begin;
    auto choice = expression();
    requireScalar(choice);
    if (completionNameAhead()) {
      nameCompletionProbe_->keywords.emplace_back("=>");
      nameCompletionProbe_->keywordPunctuation = true;
    }
    if (eat("=>")) {
      const auto element = expression();
      requireScalar(element);
      choice = node({ExprKind::OracleAssociativeChoice, {first, previous().range.end}, {}, {}, {choice, element}});
      indexed = true;
    } else if (indexed || (definition.oracleAssociativeIndex &&
                           valueCategory(*definition.oracleAssociativeIndex) == ValueType::String)) {
      const auto message = indexed ? "positional choices cannot follow indexed choices"
                                   : "a string-indexed associative array requires an explicit index";
      context_.report(DiagnosticCode::InvalidQueryShape, context_.ast.expression(choice).range, message);
      throw ParseFailure{};
    }
    choices.push_back(choice);
  } while (eat(","));
  expect(")");
  return node({ExprKind::Call, {begin, previous().range.end}, {}, std::move(type), std::move(choices)});
}

ExprId Parser::callArgument(const QualifiedName &routine, std::size_t index,
                            std::unordered_set<std::string> &usedNames, bool procedure) {
  if (index >= context_.options.limits.columnsPerQuery)
    fail("routine argument limit exceeded", DiagnosticCode::ResourceLimit);
  const bool postgres = context_.dialect == Dialect::PostgreSQL;
  const bool oracle = context_.dialect == Dialect::Oracle;
  const bool association = (postgres || oracle) && nameToken() &&
      (at("=>", 1) || (postgres && at(":=", 1)));
  const bool sqlServerFunction = context_.dialect == Dialect::SQLServer && !procedure && routine.size() >= 2;
  if ((postgres || oracle || sqlServerFunction) && completionNameAhead()) {
    CallArgumentSite site{{}, index, usedNames, procedure, association};
    for (const auto &part : routine)
      site.routine.push_back(canonicalIdentifier(context_.dialect,
          context_.ast.identifier(part.identifier), part.quoted));
    if (!procedure && index == 1 && context_.options.extension == SqlExtension::DuckDb)
      nameCompletionProbe_->duckDbLambdaArgument = duckDbLambdaFunction(site.routine);
    nameCompletionProbe_->callArgument = std::move(site);
  }
  if (association) {
    const auto parameter = namePart();
    const auto spelling = canonicalIdentifier(context_.dialect,
        context_.ast.identifier(parameter.identifier), parameter.quoted);
    if (!usedNames.insert(spelling).second)
      fail("duplicate named routine argument " + spelling);
    const auto notation = take().value;
    const auto value = expression();
    requireScalar(value);
    return node({ExprKind::NamedArgument, {parameter.range.begin, previous().range.end},
                 notation, {parameter}, {value}});
  }
  if (!usedNames.empty())
    fail("a positional argument cannot follow a named argument");
  return procedure ? expression() : functionArgument(routine, index);
}

ExprId Parser::functionArgument(const QualifiedName &name,std::size_t index) {
  if (context_.dialect == Dialect::SQLServer && name.size() >= 2 && eat("DEFAULT"))
    return node({ExprKind::Default, previous().range, {}, {}, {}});
  if (!dmlGrammar().mysql || name.size()!=1 || name.front().quoted) return expression();
  const auto function=asciiUpper(context_.ast.identifier(name.front().identifier));
  const bool offset=(function=="NTILE" && index==0) ||
      ((function=="LAG" || function=="LEAD") && index==1);
  if (context_.dialect==Dialect::MySQL && offset) {
    const auto token=current();
    if (token.kind==TokenKind::Number) {
      std::uint64_t value=0;
      const auto converted=std::from_chars(token.value.data(),token.value.data()+token.value.size(),value);
      if (token.value.empty() || converted.ec!=std::errc{} || converted.ptr!=token.value.data()+token.value.size())
        fail("this MySQL window argument requires an unsigned integer literal, parameter or routine variable");
      return primary();
    }
    if (token.kind==TokenKind::Parameter ||
        (token.kind==TokenKind::Variable && token.value.size()>1 && token.value[1]!='@')) return primary();
    if (nameToken()) {
      if (at("(",1) || at(".",1)) fail("this MySQL window argument requires a bare routine variable");
      const auto begin=cursor_;
      const auto id=primary();
      auto &argument=context_.ast.mutableExpression(id);
      if (cursor_!=begin+1 || argument.kind!=ExprKind::Name || argument.name.size()!=1)
        fail("this MySQL window argument requires a bare routine variable");
      argument.value="MYSQL_ROUTINE_INTEGER";
      return id;
    }
    fail("this MySQL window argument requires an unsigned integer literal, parameter or routine variable");
  }
  if (context_.dialect==Dialect::TiDB && (function=="LAG" || function=="LEAD") && index==1) {
    if (current().kind!=TokenKind::Number && current().kind!=TokenKind::Parameter)
      fail("TiDB LAG/LEAD offsets require a numeric literal or parameter");
    return primary();
  }
  if ((function=="NTH_VALUE" && index==1 && context_.dialect!=Dialect::MariaDB) ||
      (function=="NTILE" && index==0 && context_.dialect==Dialect::TiDB)) return expression(100);
  return expression();
}
ExprId Parser::patternEscapeOperand(int minimum) {
  const bool tidb=context_.dialect==Dialect::TiDB;
  if (tidb && current().kind!=TokenKind::String)
    fail("TiDB ESCAPE requires a string literal");
  const auto id=expression(minimum);
  if (tidb && context_.ast.expression(id).kind!=ExprKind::String)
    fail("TiDB ESCAPE requires a string literal");
  return id;
}
// Look ahead without consuming tokens or creating AST nodes. PostgreSQL's
// type 'text' syntax overlaps function calls with string aliases; other
// frontends only recognize their supported direct temporal prefixes.
bool Parser::typedLiteralAhead() const {
  if (context_.dialect == Dialect::GoogleSql &&
      (at("NUMERIC") || (context_.options.extension != SqlExtension::Spanner &&
                         (at("DECIMAL") || at("BIGNUMERIC") || at("BIGDECIMAL") || at("DATETIME")))) &&
      cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::String)
    return true;
  if (context_.dialect == Dialect::H2 && at("JSON") &&
      cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::String)
    return true;
  if (ddlGrammar().postgres) {
    if (!typeNameToken() && !(nameToken() && at(".",1))) return false;
    if (at(".",1) && !nameToken()) return false;
  } else if(!nameToken() && !at("TIME") && !at("TIMESTAMP") && !at("DATE"))return false;
  auto word=[&](std::size_t at){return at<tokens_.size()?asciiUpper(tokens_[at].value):std::string{};};
  const auto base=word(cursor_);
  if (!ddlGrammar().postgres) {
    if (base != "DATE" && base != "TIME" && base != "TIMESTAMP") return false;
    auto next = cursor_ + 1;
    if ((ddlGrammar().h2 || context_.dialect == Dialect::Firebird) && base != "DATE" &&
        (word(next) == "WITH" || word(next) == "WITHOUT") &&
        word(next + 1) == "TIME" && word(next + 2) == "ZONE")
      next += 3;
    return next < tokens_.size() && tokens_[next].kind == TokenKind::String;
  }
  auto i=cursor_+1;
  auto identifier=[&](std::size_t index){return index<tokens_.size() &&
    (tokens_[index].kind==TokenKind::Word || tokens_[index].kind==TokenKind::Identifier);};
  while(word(i)=="." && identifier(i+1))i+=2;
  if((base=="DOUBLE" && word(i)=="PRECISION") ||
     ((base=="CHAR" || base=="CHARACTER" || base=="BIT") && word(i)=="VARYING"))++i;
  if(word(i)=="(") {
    ++i;
    // Type arguments are a flat list, never expressions. Let typeSpec report
    // precise errors after the shape has been established.
    while(i<tokens_.size() && tokens_[i].kind!=TokenKind::End && word(i)!=")") {
      if(tokens_[i].kind!=TokenKind::Number && tokens_[i].kind!=TokenKind::String &&
         word(i)!="," && word(i)!="-" && word(i)!="+" && word(i)!="*" && word(i)!="MAX")return false;
      ++i;
    }
    if(word(i)!=")")return false;
    ++i;
  }
  if((base=="TIME" || base=="TIMESTAMP") && (word(i)=="WITH" || word(i)=="WITHOUT")) {
    ++i;if(word(i)=="LOCAL")++i;
    if(word(i)!="TIME" || word(i+1)!="ZONE")return false;
    i+=2;
  }
  while(word(i)=="[" && word(i+1)=="]")i+=2;
  return i<tokens_.size() && tokens_[i].kind==TokenKind::String;
}
ExprId Parser::typedLiteral() {
  const auto begin=current().range.begin;
  const auto base=asciiUpper(current().value);
  if(ddlGrammar().sqlserver || ddlGrammar().sqlite || (ddlGrammar().oracle && base=="TIME"))
    fail("typed temporal literal is unavailable in this dialect",DiagnosticCode::ExpectedToken);
  if (context_.dialect == Dialect::Firebird && (at("WITH", 1) || at("WITHOUT", 1))) {
    take();
    fail("Firebird temporal literals specify the zone inside the string. Use CAST for a type modifier");
  }
  auto type=typeSpec(true);
  if(current().kind!=TokenKind::String)fail("typed literal requires a string value");
  if(type.arrayDimensions)fail("array typed literals require CAST or :: syntax",DiagnosticCode::ExpectedToken);
  auto value = context_.dialect == Dialect::GoogleSql ? googleSqlLiteralChunks(true) : take();
  Expr result{ExprKind::TypedLiteral,{begin,value.range.end},std::move(value.value),{}, {}};
  result.castType=std::make_shared<const BasicTypeSpec<QualifiedName>>(std::move(type));
  return node(std::move(result));
}
ExprId Parser::arrayConstructor(bool named) {
  const auto start=current().range.begin;
  if (depth_>=context_.options.limits.nesting)
    fail("array constructor nesting limit exceeded",DiagnosticCode::ResourceLimit);
  DepthGuard guard(depth_);
  if (named) expect("ARRAY");
  expect("[");
  std::vector<ExprId> elements;
  if (!eat("]")) {
    const bool duckDb = context_.options.extension == SqlExtension::DuckDb;
    const bool unrestrictedElements = duckDb || context_.dialect == Dialect::Snowflake;
    const bool bracketRows = !unrestrictedElements && at("[");
    if (bracketRows && context_.dialect == Dialect::H2)
      fail("H2 nested arrays require ARRAY before each nested array");
    do {
      if (context_.dialect == Dialect::GoogleSql && at("]")) fail("expected an array element after ','");
      if (!unrestrictedElements && at("[") != bracketRows) fail("nested bracket arrays require a list of bracket rows");
      elements.push_back(bracketRows?arrayConstructor(false):expression());
    } while (eat(",") && !(duckDb && at("]")));
    expect("]");
  }
  return node({ExprKind::ArrayConstructor,{start,previous().range.end},named?"ARRAY":"[]",{},std::move(elements)});
}
bool isOracleCursorAttribute(std::string_view name) {
  return std::find(std::begin(oracleCursorAttributes), std::end(oracleCursorAttributes), name) !=
         std::end(oracleCursorAttributes);
}
ExprId Parser::mySqlLiteral(std::string introducer) {
  const auto begin = current().range.begin;
  if (!introducer.empty()) take();
  auto token = current();
  if (token.kind != TokenKind::String && token.kind != TokenKind::BinaryLiteral)
    fail("a MySQL character-set introducer requires a string, bit or hexadecimal literal");
  const bool binary = token.kind == TokenKind::BinaryLiteral;
  if (binary && !mySqlBinaryLiteral(token.value))
    fail("invalid MySQL binary literal; quoted hexadecimal digits must occur in pairs");
  take();
  if (!binary && (introducer.empty() || context_.dialect != Dialect::TiDB))
    while (current().kind == TokenKind::String) token.value += take().value;
  Expr value{binary ? ExprKind::BinaryLiteral : ExprKind::String,
             {begin, previous().range.end}, std::move(token.value), {}, {}};
  value.mySqlLiteralIntroducer = std::move(introducer);
  return node(std::move(value));
}
ExprId Parser::primary() {
  if (!oracleIteratorScopes_.empty()) noteOracleIteratorLocals();
  if (postgresPublicationFilterTable_ && completionNameAhead()) {
    noteTableColumn(*postgresPublicationFilterTable_);
    nameCompletionProbe_->postgresPublicationFilter = true;
  }
  if (const auto *index = mysqlExpressionIndex_ ? mysqlExpressionIndex_ : tiDbPartialIndex_;
      index && completionNameAhead()) {
    const auto &owner = *index;
    noteTableColumn(owner.object == ObjectKind::Index ? owner.indexedTable : owner.name);
    auto &site = *nameCompletionProbe_;
    site.kind = NameCompletionKind::MySqlIndexColumn;
    if (!site.mysqlIndexExpression)
      for (const auto &column : owner.definitions)
        site.mysqlInlineIndexColumns.push_back(canonicalIdentifier(context_.dialect,
            context_.ast.identifier(column.name.identifier), column.name.quoted));
    site.mysqlIndexExpression = true;
    site.tiDbPartialIndexColumn = tiDbPartialIndex_ != nullptr;
  }
  if (tiDbSnapshotExpression_ && completionNameAhead())
    tiDbSnapshotNote(TiDbSnapshotCompletion::Value, {});
  if (oracleFlashbackExpression_ != OracleFlashbackCompletion::None && completionNameAhead())
    nameCompletionProbe_->oracleFlashback = oracleFlashbackExpression_;
  if (oraclePaginationExpression_ && completionNameAhead()) {
    nameCompletionProbe_->oraclePagination = true;
    nameCompletionProbe_->oraclePaginationValue = true;
    nameCompletionProbe_->keywordPunctuation = true;
  }
  if (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset &&
      nameToken())
    nameCompletionProbe_->expression = true;
  if (const auto expression = specializedValue()) return expression;
  if (oracleReturning_) {
    const auto available = featureStatus(context_.dialect, context_.options, SqlFeature::OracleReturningRowVersion);
    if (completionNameAhead() && available == FeatureStatus::Available &&
        current().range.begin == nameCompletionProbe_->offset) {
      nameCompletionProbe_->keywords.emplace_back("OLD");
      nameCompletionProbe_->keywords.emplace_back("NEW");
    }
    const bool rowKeyword = at("OLD") || at("NEW");
    if (rowKeyword && !at(".", 1)) {
      const auto &next = tokens_.at(std::min(cursor_ + 1, tokens_.size() - 1));
      const bool nextIsName = next.kind == TokenKind::Identifier ||
          (next.kind == TokenKind::Word && !reserved(next.value));
      if (available != FeatureStatus::Available && nextIsName)
        fail("explicit OLD and NEW values in RETURNING require Oracle 23ai or later",
             DiagnosticCode::UnsupportedVersion);
      if (available == FeatureStatus::Available) {
        const auto version = take();
        if (completionNameAhead()) {
          nameCompletionProbe_->expression = true;
          nameCompletionProbe_->oracleReturningColumn = true;
        }
        auto name = qualifiedName();
        const SourceRange columnRange{name.front().range.begin, name.back().range.end};
        const auto column = node({ExprKind::Name, columnRange, {}, std::move(name), {}});
        return node({ExprKind::OracleReturningColumn, {version.range.begin, previous().range.end},
                     asciiUpper(version.value), {}, {column}});
      }
    }
  }
  if (context_.options.extension == SqlExtension::DuckDb) {
    noteDuckDbLambdaLocals();
    if (at("[")) return arrayConstructor(false);
    if (duckDbLambdaAhead()) return duckDbLambda();
    if (at("LAMBDA")) fail("DuckDB expects a lambda declaration or a quoted column name");
    if (at("COLUMNS") && at("(", 1)) return duckDbColumnSelector();
  }
  if (jsonMembershipDialect(context_.dialect) && context_.options.extension == SqlExtension::None &&
      (context_.dialect != Dialect::MySQL || context_.options.mySqlAtLeast(8, 0, 17)) &&
      at("MEMBER") && at("(", 1))
    fail("use MEMBER OF as an infix JSON predicate");
  if (context_.dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(context_.options.extension) &&
      at("JSON_TABLE") && at("(", 1))
    fail("PostgreSQL JSON_TABLE requires a relational source");
  if (context_.dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(context_.options.extension) &&
      at("(", 1) && (at("JSON_EXISTS") || at("JSON_VALUE") || at("JSON_QUERY"))) {
    const auto function = take();
    expect("(");
    return postgresJsonFunction({{context_.ast.intern(function.value), false, function.range}}, function.range.begin);
  }
  if (context_.dialect == Dialect::Db2)
    if (const auto value = readDb2Register()) return *value;
  auto token = current();
  if (isMySqlDialect(context_.dialect)) {
    if (token.kind == TokenKind::Word && !at(".", 1)) {
      if (at("N") && cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::String &&
          token.range.end == tokens_[cursor_ + 1].range.begin &&
          context_.source.slice(tokens_[cursor_ + 1].range).front() == '\'')
        return mySqlLiteral("N");
      if (!token.value.empty() && token.value.front() == '_' && !mySqlLiteralCharacterSet(token.value).empty())
        return mySqlLiteral(token.value);
    }
    if (token.kind == TokenKind::String || token.kind == TokenKind::BinaryLiteral) return mySqlLiteral();
  }
  if (sqliteJsonWalkAhead())
    fail("SQLite JSON walkers require a FROM source");
  if (context_.dialect == Dialect::SQLServer && at("(", 1) &&
      (at("CONTAINSTABLE") || at("FREETEXTTABLE")))
    fail("SQL Server ranked full-text functions require a FROM source");
  if (context_.dialect == Dialect::Trino && token.kind == TokenKind::BinaryLiteral) {
    const auto payload = std::string_view(token.value).substr(2, token.value.size() - 3);
    const auto status = featureStatus(context_.dialect, context_.options, SqlFeature::TrinoUnicodeBinaryWhitespace);
    const bool unicodeWhitespace = status == FeatureStatus::Available;
    auto bytes = trinoBinaryLiteralDigits(payload, unicodeWhitespace);
    if (!bytes) {
      if (!unicodeWhitespace && trinoBinaryLiteralDigits(payload, true))
        fail("this binary literal whitespace requires Trino 377 or later",
             status == FeatureStatus::Unavailable ? DiagnosticCode::UnsupportedSyntax : DiagnosticCode::UnsupportedVersion);
      fail("binary literals require pairs of hexadecimal digits");
    }
    take();
    return node({ExprKind::BinaryLiteral, token.range, std::move(*bytes), {}, {}});
  }
  if ((context_.dialect == Dialect::SQLite || context_.dialect == Dialect::H2) &&
      token.kind == TokenKind::BinaryLiteral) {
    auto bytes = token.value.substr(2, token.value.size() - 3);
    if (context_.dialect == Dialect::H2)
      bytes.erase(std::remove(bytes.begin(), bytes.end(), ' '), bytes.end());
    if (bytes.size() % 2 || bytes.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)
      fail("binary literals require pairs of hexadecimal digits");
    take();
    return node({ExprKind::BinaryLiteral, token.range, asciiUpper(bytes), {}, {}});
  }
  if (context_.dialect == Dialect::SQLServer && token.kind == TokenKind::BinaryLiteral) {
    const auto bytes = token.value.substr(2);
    if (bytes.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)
      fail("invalid SQL Server binary literal");
    take();
    return node({ExprKind::BinaryLiteral, token.range, asciiUpper(bytes), {}, {}});
  }
  if ((context_.dialect == Dialect::Firebird || context_.dialect == Dialect::MonetDb) &&
      token.kind == TokenKind::BinaryLiteral) {
    auto bytes = take();
    return node({ExprKind::BinaryLiteral, bytes.range, std::move(bytes.value), {}, {}});
  }
  if (context_.dialect == Dialect::Oracle && !at(".", 1) &&
      (at("LEVEL") || (!at("(", 1) && (at("CONNECT_BY_ISLEAF") || at("CONNECT_BY_ISCYCLE"))))) {
    take();
    return node({ExprKind::HierarchyValue, token.range, asciiUpper(token.value), {}, {}});
  }
  if ((token.kind==TokenKind::Word || token.kind==TokenKind::Identifier) && at("(",1) &&
      nativeFunctionNeedsAdjacentParen(context_.dialect,token.value)) {
    if (token.kind==TokenKind::Identifier)
      fail("quoted native-function spellings require deployed routine binding",DiagnosticCode::UnsupportedSyntax);
    const auto gap=context_.source.slice({token.range.end,tokens_[cursor_+1].range.begin});
    const bool whitespace=std::all_of(gap.begin(),gap.end(),[](unsigned char ch) {
      return ch==' ' || ch=='\t' || ch=='\n' || ch=='\r' || ch=='\f' || ch=='\v';
    });
    const bool commentTrivia=context_.dialect==Dialect::MariaDB && context_.options.mysqlIgnoreSpace;
    if (!gap.empty() && (!context_.options.mysqlIgnoreSpace || (!whitespace && !commentTrivia)))
      fail("separated native-function names require IGNORE_SPACE or generic routine binding",DiagnosticCode::UnsupportedSyntax);
  }
  if (context_.dialect==Dialect::SQLServer && token.kind==TokenKind::Symbol &&
      !token.value.empty() && token.value.front()=='$' && asciiUpper(token.value)=="$ACTION") {
    if (!mergeOutput_) fail("$action is only available in SQL Server MERGE OUTPUT");
    take();
    return node({ExprKind::MergeAction,token.range,{}, {}, {}});
  }
  if (context_.dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(context_.options.extension) &&
      at("MERGE_ACTION") && at("(", 1)) {
    if (!context_.options.postgresAtLeast(17))
      fail("MERGE_ACTION() requires PostgreSQL 17 or later", DiagnosticCode::UnsupportedVersion);
    take();
    expect("(");
    expect(")");
    if (!mergeOutput_)
      fail("MERGE_ACTION() requires the RETURNING list of a PostgreSQL MERGE", DiagnosticCode::InvalidQueryShape);
    return node({ExprKind::MergeAction,{token.range.begin,previous().range.end},"MERGE_ACTION",{}, {}});
  }
  const bool redshift = context_.options.extension == SqlExtension::Redshift;
  const bool nativeArray = (context_.dialect == Dialect::PostgreSQL && !redshift) ||
                           context_.dialect == Dialect::H2;
  const bool trino = context_.dialect == Dialect::Trino;
  if ((nativeArray || trino) && at("ARRAY") && at("[",1))
    return arrayConstructor(true);
  if ((trino || context_.dialect == Dialect::Snowflake) && at("[")) return arrayConstructor(false);
  if (nativeArray && at("ARRAY") && at("(",1)) {
    take();
    expect("(");
    if (!queryAhead()) fail("ARRAY(...) requires a query");
    const auto query=nestedQuery();
    expect(")");
    Expr value{ExprKind::ArrayConstructor,{token.range.begin,previous().range.end},"ARRAY",{}, {}};
    value.query=query;
    return node(std::move(value));
  }
  const bool mariaDb = context_.dialect == Dialect::MariaDB;
  if ((nativeArray || trino || mariaDb || context_.dialect == Dialect::HsqlDb) && at("ROW") && at("(",1)) {
    take();
    expect("(");
    std::vector<ExprId> fields;
    if (!eat(")")) {
      do {
        if (fields.size() >= context_.options.limits.columnsPerQuery)
          fail("row constructor field count exceeds the list limit", DiagnosticCode::ResourceLimit);
        fields.push_back(expression());
      } while (eat(","));
      expect(")");
    }
    if (mariaDb && fields.size() < 2) fail("MariaDB ROW requires at least two fields");
    return node({ExprKind::Row,{token.range.begin,previous().range.end},"ROW",{},std::move(fields)});
  }
  if (context_.dialect == Dialect::H2 && h2RowFunctionAhead())
    fail("this H2 row function requires a FROM source");
  if (eat("CASE"))
    return caseExpression(token.range.begin);
  if (at("EXISTS") && at("(",1)) {
    take();
    expect("(");
    const auto query = nestedQuery();
    expect(")");
    Expr e{ExprKind::Exists,
           {token.range.begin, previous().range.end},
           "",
           {},
           {}};
    e.query = query;
    return node(std::move(e));
  }
  if (eat("(")) {
    if (at("SELECT") || at("WITH") || mysqlParenthesizedScalarQueryAhead()) {
      const auto query = nestedQuery();
      expect(")");
      Expr e{ExprKind::Subquery,
             {token.range.begin, previous().range.end},
             "",
             {},
             {}};
      e.query = query;
      return node(std::move(e));
    }
    auto inner = expression();
    if (eat(",")) {
      std::vector<ExprId> row{inner};
      do {
        row.push_back(expression());
      } while (eat(","));
      expect(")");
      return node({ExprKind::Row,
                   {token.range.begin, previous().range.end},
                   "",
                   {},
                   std::move(row)});
    }
    expect(")");
    return inner;
  }
  if(intervalAhead())return intervalExpression();
  if(at("EXTRACT") && at("(",1))return extractExpression();
  if(typedLiteralAhead())return typedLiteral();
  if (eat("CAST")) {
    expect("(");
    auto base = expression();
    if (dmlGrammar().mysql) {
      if (at("AT")) return mySqlUtcCast(base, token.range.begin);
      if (completionNameAhead() && featureStatus(context_.dialect, context_.options, SqlFeature::MySqlUtcCast) == FeatureStatus::Available)
        nameCompletionProbe_->keywords = {"AS", "AT TIME ZONE"};
    }
    expect("AS");
    return castType(base, token.range.begin, true);
  }
  if (eat("*"))
    return node({ExprKind::Star, token.range, "", {}, {}});
  if (context_.dialect == Dialect::Firebird && context_.names.firebirdPsql && eat(":")) {
    auto name = qualifiedName();
    if (name.size() > 2) fail("Firebird PSQL variable needs a name or one cursor field");
    const SourceRange range{token.range.begin, name.back().range.end};
    return node({ExprKind::Parameter, range, std::string(context_.source.slice(range)), std::move(name), {}});
  }
  if (context_.dialect == Dialect::Firebird && context_.names.firebirdPsql &&
      token.kind == TokenKind::Parameter)
    fail("use a named PSQL variable in the Firebird module body");
  if (context_.options.extension == SqlExtension::Dameng &&
      context_.names.damengTrigger != DamengTriggerContext::None &&
      token.kind == TokenKind::Parameter && !token.value.empty() && token.value.front() == ':') {
    take();
    expect(".");
    QualifiedName rowField{{context_.ast.intern(token.value), false, token.range}, namePart(true)};
    const auto end = rowField.back().range.end;
    return node({ExprKind::Parameter, {token.range.begin, end}, token.value, std::move(rowField), {}});
  }
  if (token.kind == TokenKind::Number || token.kind == TokenKind::String ||
      token.kind == TokenKind::Parameter || token.kind == TokenKind::Variable) {
    take();
    if (context_.dialect == Dialect::MySQL && context_.options.extension == SqlExtension::None &&
        token.kind == TokenKind::Variable && isCanonicalMySqlUserVariable(token.value) && eat(":=")) {
      // MySQL parses this at a user-variable reference, then reads a full
      // expression on its right, even inside another operator's operand.
      const auto assigned = expression();
      requireScalar(assigned);
      if (context_.ast.expression(assigned).kind == ExprKind::Default)
        fail("a MySQL user variable requires an expression value");
      return node({ExprKind::MySqlUserVariableAssignment,
                  {token.range.begin, previous().range.end}, std::move(token.value), {}, {assigned}});
    }
    auto kind = token.kind == TokenKind::Number     ? ExprKind::Number
                : token.kind == TokenKind::String   ? ExprKind::String
                : token.kind == TokenKind::Variable ? ExprKind::Variable
                                                    : ExprKind::Parameter;
    return node({kind, token.range, std::move(token.value), {}, {}});
  }
  if (eat("NULL"))
    return node({ExprKind::Null, token.range, "", {}, {}});
  if ((at("TRUE") || at("FALSE")) && context_.dialect!=Dialect::SQLServer) {
    if (context_.dialect == Dialect::Oracle &&
        context_.names.environment == SemanticEnvironment::Sql)
      fail("boolean literals require version/type support not enabled in this "
           "frontend",
           DiagnosticCode::UnsupportedSyntax);
    take();
    return node(
        {ExprKind::Boolean, token.range, asciiUpper(token.value), {}, {}});
  }
  const bool openGaussValues = openGaussConflict_ && at("VALUES");
  if ((openGaussValues || (dmlGrammar().mysql && (at("VALUES") || at("DEFAULT")))) && at("(", 1)) {
    auto part = take();
    expect("(");
    if (openGaussValues) noteTableColumn(openGaussConflict_->target.name);
    auto arg = namePart();
    expect(")");
    auto id = node({ExprKind::Name, arg.range, "", {arg}, {}});
    Expr call{ExprKind::Call,
         {part.range.begin, previous().range.end},
         "",
         {{context_.ast.intern(asciiUpper(part.value)), false, part.range}},
         {id}};
    call.openGaussIncomingValue = openGaussValues;
    const auto result = node(std::move(call));
    if (openGaussValues) openGaussConflict_->values.push_back(result);
    return result;
  }
  if (current().kind == TokenKind::Word && !at("(", 1)) {
    const auto word = asciiUpper(current().value);
    if ((context_.dialect==Dialect::PostgreSQL || context_.dialect==Dialect::SQLServer) &&
        word=="USER") {
      const auto part=take();
      return node({ExprKind::Call,part.range,"KEYWORD",{{context_.ast.intern(word),false,part.range}}, {}});
    }
    if (context_.dialect==Dialect::SQLServer && word=="CURRENT_TIME")
      fail("SQL Server does not have a bare CURRENT_TIME expression in this parser profile");
    if (context_.dialect==Dialect::SQLServer && (word=="IDENTITYCOL" || word=="ROWGUIDCOL"))
      fail("SQL Server implicit identity/rowguid column references require attribute binding",DiagnosticCode::UnsupportedSyntax);
    if ((context_.dialect == Dialect::PostgreSQL &&
         (word == "CURRENT_CATALOG" || word == "CURRENT_ROLE" || word == "CURRENT_SCHEMA")) ||
        (context_.dialect == Dialect::MonetDb && word == "CURRENT_SCHEMA")) {
      const auto part=take();
      return node({ExprKind::Call,part.range,"KEYWORD",{{context_.ast.intern(word),false,part.range}}, {}});
    }
    // UTC keyword forms permit omitted parentheses. CURDATE/CURTIME/NOW
    // also occur in native productions, but their function-name lexer tokens
    // require parentheses; bare spellings must remain column references.
    if (dmlGrammar().mysql && !at(".",1) &&
        (word=="UTC_DATE" || word=="UTC_TIME" || word=="UTC_TIMESTAMP")) {
      const auto part=take();
      return node({ExprKind::Call,part.range,"",
                   {{context_.ast.intern(word),false,part.range}}, {}});
    }
    const bool ordinarySqlServerTimeName=context_.dialect==Dialect::SQLServer &&
        (word=="LOCALTIME" || word=="LOCALTIMESTAMP");
    if (!ordinarySqlServerTimeName && (word == "CURRENT_TIMESTAMP" || word == "CURRENT_DATE" ||
        word == "CURRENT_TIME" || word == "CURRENT_USER" ||
        word == "SESSION_USER" || word == "SYSTEM_USER" ||
        word == "LOCALTIME" || word == "LOCALTIMESTAMP" ||
        (ddlGrammar().oracle &&
         (word == "SYSDATE" || word == "SYSTIMESTAMP" ||
          (!at(".", 1) && (word == "SESSIONTIMEZONE" || word == "DBTIMEZONE")))))) {
      const auto token = take();
      return node({ExprKind::Call,
                   token.range,
                   "KEYWORD",
                   {{context_.ast.intern(word), false, token.range}},
                   {}});
    }
  }
  if (dmlGrammar().mysql && (at("DATABASE") || at("SCHEMA")) && at("(", 1)) {
    const auto function = take();
    expect("(");
    expect(")");
    return node({ExprKind::Call, {function.range.begin, previous().range.end}, "",
                 {{context_.ast.intern(function.value), false, function.range}}, {}});
  }
  if (dmlGrammar().mysql && at("INSERT") && !at("(",1))
    fail("INSERT string function requires an opening parenthesis",DiagnosticCode::ExpectedToken);
  if (dmlGrammar().mysql && at("MATCH") && at("(", 1)) {
    if (!hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::MySqlFullTextSearch))
      fail("MATCH AGAINST requires a database profile with native full-text search", DiagnosticCode::UnsupportedSyntax);
    return mySqlFullTextSearch();
  }
  const bool mysqlKeywordCall=dmlGrammar().mysql && (at("TIME") || at("INSERT")) && at("(",1);
  const auto redshiftFunction = redshift && current().kind == TokenKind::Word && at("(", 1)
      ? builtinOperator(context_.model.sourceProfile(), {asciiUpper(current().value)}, {}, 0) : std::nullopt;
  const bool redshiftNativeCall = redshiftFunction && redshiftFunction->nativeProfile == SqlExtension::Redshift;
  const bool postgresFunction=context_.dialect==Dialect::PostgreSQL &&
      (functionNameToken() || redshiftNativeCall) && at("(",1);
  const bool sqlServerKeywordFunction=context_.dialect==Dialect::SQLServer && current().kind==TokenKind::Word &&
      !nameToken() && functionNameToken() && at("(",1);
  const bool postgresSpecial=context_.dialect==Dialect::PostgreSQL && !redshiftNativeCall && nameToken() &&
      !functionNameToken() && at("(",1) && current().kind==TokenKind::Word;
  const bool oracleMod = context_.dialect == Dialect::Oracle && at("MOD") && at("(", 1);
  if (nameToken() || mysqlKeywordCall || postgresFunction || sqlServerKeywordFunction || oracleMod) {
    QualifiedName name;
    if(sqlServerKeywordFunction || oracleMod) {
      const auto part=take();context_.identifierRanges.push_back(part.range);
      name.push_back({context_.ast.intern(part.value),false,part.range});
    }
    else if(mysqlKeywordCall) {const auto part=take();name.push_back({context_.ast.intern(asciiUpper(part.value)),false,part.range});}
    else if (postgresFunction && !nameToken()) name.push_back(namePart(true));
    else name=qualifiedName(true);
    if (context_.dialect == Dialect::Oracle && context_.options.extension == SqlExtension::None && eat("@")) {
      const auto &member = name.back();
      const auto value = canonicalIdentifier(context_.dialect, context_.ast.identifier(member.identifier), member.quoted);
      if (name.size() < 2 || name.size() > 3 || !isOracleSequenceMember(value))
        fail("database links on this expression require an Oracle sequence reference", DiagnosticCode::UnsupportedSyntax);
      name.pop_back();
      auto link = std::make_shared<QualifiedName>();
      do {
        if (link->size() >= 32) fail("database link name exceeds the local name limit", DiagnosticCode::ResourceLimit);
        link->push_back(namePart(true));
      } while (eat("."));
      Expr sequence{ExprKind::OracleSequenceValue, {token.range.begin, previous().range.end}, value, std::move(name), {}};
      sequence.oracleSequenceDatabaseLink = std::move(link);
      return node(std::move(sequence));
    }
    if (context_.dialect == Dialect::Oracle && at("%") &&
        context_.names.environment != SemanticEnvironment::Sql) {
      if (name.size() != 1)
        fail("qualified cursor attributes require a qualified cursor binding",
             DiagnosticCode::UnsupportedSyntax);
      take();
      const auto owner = canonicalIdentifier(context_.dialect,
          context_.ast.identifier(name.front().identifier), name.front().quoted);
      if (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset)
        nameCompletionProbe_->oracleCursorForAttribute = owner;
      if (at("BULK_ROWCOUNT") || at("BULK_EXCEPTIONS")) {
        const auto bulk = take();
        if (owner != "SQL" || context_.options.extension != SqlExtension::None) {
          context_.report(DiagnosticCode::InvalidQueryShape, bulk.range,
                          "bulk cursor attributes belong to the native Oracle implicit SQL cursor");
          throw ParseFailure{};
        }
        std::vector<ExprId> operands;
        const bool exceptions = asciiUpper(bulk.value) == "BULK_EXCEPTIONS";
        std::string attribute = exceptions ? "BULK_EXCEPTIONS" : "BULK_ROWCOUNT";
        if (!exceptions || at("(")) {
          expect("(");
          operands.push_back(expression());
          expect(")");
        }
        if (exceptions) {
          expect(".");
          const bool count = operands.empty();
          if (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset) {
            auto &members = nameCompletionProbe_->oracleBulkAttributeMembers;
            if (count) members.emplace_back("COUNT");
            else members.assign(std::begin(oracleBulkExceptionFields), std::end(oracleBulkExceptionFields));
          }
          const bool quoted = current().kind == TokenKind::Identifier;
          const auto member = canonicalIdentifier(context_.dialect, current().value, quoted);
          if ((!quoted && current().kind != TokenKind::Word) || (count ? member != "COUNT" :
              std::find(std::begin(oracleBulkExceptionFields), std::end(oracleBulkExceptionFields), member) ==
                  std::end(oracleBulkExceptionFields)))
            fail(count ? "expected COUNT after SQL%BULK_EXCEPTIONS" :
                         "expected ERROR_INDEX or ERROR_CODE after a bulk exception subscript");
          take();
          attribute += "." + member;
          if (count && eat("(")) expect(")");
        }
        return node({ExprKind::OracleCursorAttribute, {token.range.begin, previous().range.end},
                     std::move(attribute), std::move(name), std::move(operands)});
      }
      if (current().kind != TokenKind::Word || !isOracleCursorAttribute(asciiUpper(current().value)))
        fail("expected FOUND, ISOPEN, NOTFOUND or ROWCOUNT after the cursor's %");
      const auto attribute = take();
      return node({ExprKind::OracleCursorAttribute, {token.range.begin, attribute.range.end},
                   asciiUpper(attribute.value), std::move(name), {}});
    }
    if (eat("(")) {
      if (const auto *type = oracleAssociativeType(name))
        return oracleAssociativeExpression(std::move(name), token.range.begin, *type);
      if (postgresSpecial) {
        const auto word=asciiUpper(context_.ast.identifier(name.front().identifier));
        static const std::unordered_set<std::string> calls={"COALESCE","NULLIF","GREATEST","LEAST","GROUPING","SUBSTRING","TRIM"};
        if (!calls.count(word))
          fail("this PostgreSQL keyword function requires a specialized expression grammar",DiagnosticCode::UnsupportedSyntax);
      }
      if (!name.back().quoted &&
          context_.ast.identifier(name.back().identifier) == "*")
        fail("wildcard cannot be called");
      if (name.size() == 1 && !name.front().quoted &&
          asciiUpper(context_.ast.identifier(name.front().identifier)) == "TRIM" &&
          hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::StandardTrim))
        return sqlTrim(token.range.begin);
      if (isMySqlDialect(context_.dialect) && context_.options.extension == SqlExtension::None &&
          name.size() == 1 && !name.front().quoted &&
          asciiUpper(context_.ast.identifier(name.front().identifier)) == "GROUP_CONCAT")
        return mysqlGroupConcat(std::move(name), token.range.begin);
      if (context_.dialect == Dialect::MySQL && context_.options.extension == SqlExtension::None &&
          name.size() == 1 && !name.front().quoted &&
          asciiUpper(context_.ast.identifier(name.front().identifier)) == "JSON_VALUE")
        return mySqlJsonValue(std::move(name), token.range.begin);
      if (context_.dialect == Dialect::Oracle && name.size() == 1 && !name.front().quoted &&
          asciiUpper(context_.ast.identifier(name.front().identifier)) == "LISTAGG")
        return oracleListAgg(std::move(name), token.range.begin);
      if (context_.dialect==Dialect::SQLServer && name.size()==1 && !name.front().quoted) {
        const auto function=asciiUpper(context_.ast.identifier(name.front().identifier));
        if (function == "STRING_AGG") return sqlServerStringAgg(std::move(name), token.range.begin);
        if (function=="CONTAINS" || function=="FREETEXT")
          return sqlServerFullTextPredicate(std::move(name), token.range.begin);
        if (const auto json = sqlServerJsonSyntax(function))
          return sqlServerJsonConstructor(std::move(name), token.range.begin, *json);
        if (function=="CONVERT" || function=="TRY_CONVERT" || function=="TRY_CAST")
          return sqlServerConversion(function,token.range.begin);
        if (function=="AI_GENERATE_EMBEDDINGS")
          fail("this SQL Server function requires a specialized grammar not implemented yet",DiagnosticCode::UnsupportedSyntax);
      }
      std::vector<ExprId> args;
      const bool distinct = eat("DISTINCT") || (dmlGrammar().mysql && eat("DISTINCTROW"));
      if (distinct && at("ALL")) {
        if (name.size()!=1 || name.front().quoted ||
            !builtinAcceptsDistinctAll(context_.dialect,context_.ast.identifier(name.front().identifier)))
          fail("DISTINCT ALL is unavailable for this function/dialect");
        take();
      }
      const bool all=!distinct && eat("ALL");
      if (sqlServerKeywordFunction && (distinct || all))
        fail("this SQL Server keyword function has no aggregate quantifier production");
      if (all && (at("DISTINCT") || at("DISTINCTROW")))
        fail("function quantifier cannot combine DISTINCT and ALL");
      const auto nativeName=name.size()==1 && !name.front().quoted?
          asciiUpper(context_.ast.identifier(name.front().identifier)):std::string{};
      const bool nativeWindow=dmlGrammar().mysql &&
          (nativeName=="NTILE" || nativeName=="NTH_VALUE" || nativeName=="LAG" || nativeName=="LEAD");
      if (nativeWindow && (distinct || all)) fail("this window function has no aggregate quantifier production");
      struct LambdaVisibility {
        std::size_t &active;
        std::size_t original;
        ~LambdaVisibility() { active = original; }
      } visibility{duckDbLambdaVisibleFrom_, duckDbLambdaVisibleFrom_};
      if (!duckDbLambdaScopes_.empty() && !name.empty()) {
        const auto &function = context_.ast.identifier(name.back().identifier);
        for (std::size_t count : {0u, 1u, 2u}) {
          const auto builtin = builtinOperator(Dialect::PostgreSQL, {function}, {false}, count);
          if (builtin && builtin->kind == RoutineKind::Aggregate) {
            duckDbLambdaVisibleFrom_ = duckDbLambdaScopes_.size();
            break;
          }
        }
      }
      std::shared_ptr<AggregateInputOrder> aggregateOrder;
      std::optional<WindowNullTreatmentSyntax> innerNullTreatment;
      std::vector<ExprId> orderKeys;
      if (!eat(")")) {
        const bool oracleInnerWindow = context_.dialect == Dialect::Oracle &&
            context_.options.extension == SqlExtension::None && !distinct && !all &&
            (nativeName == "FIRST_VALUE" || nativeName == "LAST_VALUE");
        struct WindowValueArgument {
          bool &active;
          bool original;
          ~WindowValueArgument() { active = original; }
        } windowArgument{oracleWindowValueArgument_, oracleWindowValueArgument_};
        oracleWindowValueArgument_ |= oracleInnerWindow;
        std::unordered_set<std::string> namedArguments;
        const bool postgresSubstring = postgresSpecial && usesCoreSqlGrammar(context_.options.extension) &&
                                       nativeName == "SUBSTRING" && !distinct && !all;
        {
          struct RestoreSubstringDepth {
            std::size_t &depth;
            std::size_t original;
            ~RestoreSubstringDepth() { depth = original; }
          } restore{postgresSubstringInputDepth_, postgresSubstringInputDepth_};
          if (postgresSubstring) postgresSubstringInputDepth_ = depth_ + 1;
          args.push_back(callArgument(name, args.size(), namedArguments, false));
        }
        if (postgresSubstring && namedArguments.empty()) {
          if (completionNameAhead()) nameCompletionProbe_->keywords = {"FROM", "FOR", "SIMILAR"};
          if (at("FROM") || at("FOR") || at("SIMILAR")) {
            std::string form;
            if (eat("SIMILAR")) {
              form = "SIMILAR";
              args.push_back(expression());
              if (completionNameAhead()) nameCompletionProbe_->keywords = {"ESCAPE"};
              expect("ESCAPE");
              args.push_back(expression());
            } else {
              ExprId start = 0, count = 0;
              if (eat("FROM")) {
                start = expression();
                if (completionNameAhead()) nameCompletionProbe_->keywords = {"FOR"};
                if (eat("FOR")) count = expression();
              } else {
                expect("FOR");
                count = expression();
                if (completionNameAhead()) nameCompletionProbe_->keywords = {"FROM"};
                if (eat("FROM")) start = expression();
              }
              form = start && count ? "FROM FOR" : start ? "FROM" : "FOR";
              if (start) args.push_back(start);
              if (count) args.push_back(count);
            }
            for (const auto argument : args) requireScalar(argument);
            expect(")");
            return node({ExprKind::PostgresSubstring, {token.range.begin, previous().range.end},
                         std::move(form), std::move(name), std::move(args)});
          }
        }
        while (eat(","))
          args.push_back(callArgument(name, args.size(), namedArguments, false));
        if (context_.dialect == Dialect::PostgreSQL && eat("ORDER")) {
          expect("BY");
          if (postgresSpecial || std::any_of(args.begin(), args.end(), [&](ExprId id) {
                return context_.ast.expression(id).kind == ExprKind::Star;
              }))
            fail("this argument list cannot have aggregate ORDER BY");
          aggregateOrder = std::make_shared<AggregateInputOrder>();
          aggregateOrder->arguments = args.size();
          do {
            if (orderKeys.size() >= context_.options.limits.columnsPerQuery)
              fail("aggregate ORDER BY key limit exceeded", DiagnosticCode::ResourceLimit);
            auto order = orderItem();
            if (at("USING"))
              fail("aggregate ORDER BY USING needs an explicit operator-family model", DiagnosticCode::UnsupportedSyntax);
            orderKeys.push_back(order.expression);
            aggregateOrder->ordering.push_back({order.descending, std::move(order.nulls), order.explicitAscending});
          } while (eat(","));
        }
        if (oracleInnerWindow && args.size() == 1) {
          // Oracle accepts the SQL-standard suffix and this legacy inner form.
          if (windowProbeHere()) noteWindowModifiers({"IGNORE NULLS", "RESPECT NULLS"});
          if (windowNullTreatmentAhead()) innerNullTreatment = readWindowNullTreatment();
        }
        expect(")");
        if (!namedArguments.empty() && context_.dialect == Dialect::Oracle &&
            name.size() == 1 && !name.front().quoted &&
            builtinOperator(context_.dialect, {nativeName}, {false}, args.size()))
          fail("Oracle SQL built-in functions use positional arguments");
      }
      if (sqlServerKeywordFunction &&
          ((nativeName=="COALESCE" && args.size()<2) || (nativeName=="NULLIF" && args.size()!=2)))
        fail("SQL Server COALESCE/NULLIF argument list does not match its keyword production");
      if (nativeWindow &&
          ((nativeName=="NTILE" && args.size()!=1) || (nativeName=="NTH_VALUE" && args.size()!=2) ||
           ((nativeName=="LAG" || nativeName=="LEAD") && (args.empty() ||
            (context_.dialect==Dialect::MariaDB && args.size()>2) ||
            (context_.dialect!=Dialect::OceanBase && context_.dialect!=Dialect::MariaDB && args.size()>3)))))
        fail("window argument list does not match this dialect's native production");
      const bool snowflakeObjectConstructor = context_.dialect == Dialect::Snowflake &&
          (nativeName == "OBJECT_CONSTRUCT" || nativeName == "OBJECT_CONSTRUCT_KEEP_NULL");
      for (auto arg : args)
        if (const auto &argument = context_.ast.expression(arg);
            argument.kind == ExprKind::Star && !(postgresReturning_ && !argument.name.empty()) &&
            (distinct || args.size() != 1 || (!argument.name.empty() && !snowflakeObjectConstructor)))
          fail("only a bare sole wildcard argument is supported",
               DiagnosticCode::UnsupportedSyntax);
      if (distinct && args.empty())
        fail("DISTINCT requires a function argument");
      if (all) {
        if (args.empty() && context_.dialect!=Dialect::SQLite)
          fail("ALL requires a function argument");
        std::vector<std::string> spelling;
        std::vector<bool> quoted;
        for (const auto &part:name) {
          spelling.push_back(canonicalIdentifier(context_.dialect,context_.ast.identifier(part.identifier),part.quoted));
          quoted.push_back(part.quoted);
        }
        const auto op=builtinOperator(context_.model.sourceProfile(),spelling,quoted,args.size());
        if (dmlGrammar().mysql && context_.dialect!=Dialect::TiDB && op && op->name=="GROUP_CONCAT")
          fail("GROUP_CONCAT has no ALL quantifier production in this dialect");
        if (context_.dialect==Dialect::MariaDB && op &&
            (op->name=="JSON_ARRAYAGG" || op->name=="JSON_OBJECTAGG"))
          fail("MariaDB JSON aggregates do not have an ALL quantifier production");
        if (context_.dialect!=Dialect::PostgreSQL && context_.dialect!=Dialect::SQLite &&
            (!op || op->kind!=RoutineKind::Aggregate))
          fail("ALL on this function requires a dialect-specific signature",DiagnosticCode::UnsupportedSyntax);
        for (const auto arg:args)
          if (context_.ast.expression(arg).kind==ExprKind::Star &&
              (!dmlGrammar().mysql || context_.dialect==Dialect::TiDB || !op || op->name!="COUNT"))
            fail("ALL wildcard is unavailable for this function/dialect");
        // ALL is the default for these calls. Normalize it away rather than
        // turning it into DISTINCT or a spurious identifier operand.
      }
      if (dmlGrammar().mysql && name.size()==1 && !name.front().quoted) {
        const auto function=asciiUpper(context_.ast.identifier(name.front().identifier));
        if (function=="INSERT" && args.size()!=4)
          fail("INSERT string function requires four expressions",DiagnosticCode::ExpectedToken);
        const bool bit=function=="BIT_AND" || function=="BIT_OR" || function=="BIT_XOR";
        const bool statistics=function=="STD" || function=="STDDEV" || function=="STDDEV_POP" ||
          function=="STDDEV_SAMP" || function=="VARIANCE" || function=="VAR_POP" || function=="VAR_SAMP";
        const bool jsonArray=function=="JSON_ARRAYAGG",jsonObject=function=="JSON_OBJECTAGG";
        if (distinct && !builtinAcceptsDistinct(context_.dialect,function))
          fail("DISTINCT is unavailable for this function in the selected dialect");
        if (((bit || statistics || (jsonArray && context_.dialect!=Dialect::MariaDB)) && args.size()!=1) ||
            (jsonObject && args.size()!=2))
          fail("aggregate argument list does not match its native grammar");
        if (bit || statistics || jsonArray || jsonObject)
          for (const auto arg:args) if (context_.ast.expression(arg).kind==ExprKind::Star)
            fail("this aggregate requires an expression rather than a wildcard");
        const bool precision=(function=="NOW" && context_.dialect!=Dialect::TiDB) || function=="CURTIME" || function=="UTC_TIME" ||
          function=="UTC_TIMESTAMP" || function=="CURRENT_TIME" || function=="CURRENT_TIMESTAMP" ||
          function=="LOCALTIME" || function=="LOCALTIMESTAMP";
        if ((function=="CURDATE" || function=="UTC_DATE" || function=="CURRENT_DATE") &&
            (distinct || !args.empty()))
          fail("date keyword function requires an empty argument list",DiagnosticCode::ExpectedToken);
        if (precision) {
          if (distinct || args.size()>1)
            fail("temporal function permits at most one integer precision",DiagnosticCode::ExpectedToken);
          if (!args.empty()) {
            const auto &argument=context_.ast.expression(args.front());
            if (argument.kind!=ExprKind::Number || argument.value.empty() ||
                argument.value.find_first_not_of("0123456789")!=std::string::npos)
              fail("temporal precision requires an unsigned integer literal",DiagnosticCode::ExpectedToken);
          }
        }
      }
      args.insert(args.end(), orderKeys.begin(), orderKeys.end());
      Expr call{ExprKind::Call,
                {token.range.begin, previous().range.end},
                "",
                std::move(name),
                std::move(args)};
      call.distinct = distinct;
      call.aggregateInputOrder = std::move(aggregateOrder);
      call.windowNullTreatment = innerNullTreatment;
      return node(std::move(call));
    }
    const auto kind = !name.back().quoted && context_.ast.identifier(
                                                 name.back().identifier) == "*"
                          ? ExprKind::Star
                          : ExprKind::Name;
    const auto symbol = kind == ExprKind::Name && !duckDbLambdaScopes_.empty() ? duckDbLambdaReference(name) : 0;
    Expr reference{kind, {token.range.begin, previous().range.end}, "", std::move(name), {}};
    reference.duckDbLambdaSymbol = symbol;
    reference.duckDbLambdaBodyName = !duckDbLambdaScopes_.empty();
    if (kind == ExprKind::Name && !oracleIteratorScopes_.empty())
      reference.oracleIteratorSymbol = oracleIteratorReference(reference.name);
    return node(std::move(reference));
  }
  if (context_.dialect == Dialect::PostgreSQL && at("`") && at("`", 2) &&
      tokens_[cursor_ + 1].kind == TokenKind::Word &&
      current().range.end == tokens_[cursor_ + 1].range.begin &&
      tokens_[cursor_ + 1].range.end == tokens_[cursor_ + 2].range.begin &&
      (cursor_ + 3 == tokens_.size() - 1 || at("FROM", 3) || at("WHERE", 3) ||
       at("AS", 3) || at(",", 3) || at(")", 3) || at(";", 3)))
    fail("PostgreSQL quoted identifiers require double quotes");
  if (current().kind == TokenKind::End || at(";") || at(")") || at(",") ||
      at("FROM") || at("WHERE") || at("THEN") || at("ELSE") || at("END") ||
      at("GROUP") || at("HAVING") || at("ORDER") || at("ESCAPE") ||
      (context_.dialect==Dialect::SQLite && at("GLOB")) ||
      (dmlGrammar().mysql && (at("XOR") || at("REGEXP") || at("RLIKE"))))
    fail("expected expression");
  if (context_.dialect==Dialect::PostgreSQL && current().kind==TokenKind::Word &&
      (postgresKeywordClass(asciiUpper(current().value))==PostgreSqlKeywordClass::Reserved ||
       postgresKeywordClass(asciiUpper(current().value))==PostgreSqlKeywordClass::TypeFunction))
    fail("this PostgreSQL keyword cannot be used as an unquoted scalar column name");
  fail("expected expression; unsupported or incomplete syntax",
       DiagnosticCode::UnsupportedSyntax);
}
ExprId Parser::castType(ExprId base, std::size_t begin, bool closeParenthesis) {
  BasicTypeSpec<QualifiedName> type;
  if(dmlGrammar().mysql && (at("SIGNED") || at("UNSIGNED"))) {
    const auto token=take();type.origin=token.range;
    type.name.push_back({context_.ast.intern(asciiUpper(token.value)),false,token.range});
    if(eat("INTEGER"))type.origin.end=previous().range.end;
  } else type=typeSpec();
  // Keep the compatibility name field, but the structured syntax owns modifiers,
  // lengths, signed scales and arrays. No SQL fragment is hidden in a string.
  auto name = type.name;
  if (closeParenthesis) expect(")");
  Expr result{ExprKind::Cast,{begin,previous().range.end},{},std::move(name),{base}};
  result.castType=std::make_shared<const BasicTypeSpec<QualifiedName>>(std::move(type));
  return node(std::move(result));
}
ExprId Parser::postfix(ExprId base) { return base; }
ExprId Parser::sqlServerConversion(std::string function, std::size_t begin) {
  BasicTypeSpec<QualifiedName> type;
  std::vector<ExprId> operands;
  if (function=="TRY_CAST") {
    operands.push_back(expression());
    expect("AS");
    type=typeSpec();
  } else {
    type=typeSpec();
    expect(",");
    operands.push_back(expression());
    if (eat(",")) operands.push_back(expression());
  }
  expect(")");
  for (const auto id:operands)
    if (context_.ast.expression(id).kind==ExprKind::Star)
      fail("type conversions require scalar value and style expressions");
  auto name=type.name;
  Expr result{ExprKind::Convert,{begin,previous().range.end},std::move(function),std::move(name),std::move(operands)};
  result.castType=std::make_shared<const BasicTypeSpec<QualifiedName>>(std::move(type));
  return node(std::move(result));
}
ExprId Parser::sqlServerFullTextPredicate(QualifiedName name, std::size_t begin) {
  using Target = SqlServerFullTextTarget;
  using Site = SqlServerFullTextCompletion;
  SqlServerFullTextPredicate syntax;
  QualifiedName firstColumn;
  const auto complete = [&](Site site) {
    if (!completionNameAhead()) return;
    nameCompletionProbe_->sqlServerFullText = site;
    for (const auto &part : firstColumn)
      nameCompletionProbe_->sqlServerFullTextFirstColumn.push_back(
          canonicalIdentifier(context_.dialect, context_.ast.identifier(part.identifier), part.quoted));
  };
  const auto column = [&](Site site, bool allowWildcard) {
    complete(site);
    const auto start = current().range.begin;
    if (allowWildcard && eat("*"))
      return node({ExprKind::Star, previous().range, "", {}, {}});
    QualifiedName parts{namePart()};
    if (site != Site::PropertyColumn)
      while (eat(".")) {
        if (parts.size() == 5)
          fail("SQL Server full-text column references support at most five name components");
        if (allowWildcard && eat("*")) {
          parts.push_back({context_.ast.intern("*"), false, previous().range});
          return node({ExprKind::Star, {start, previous().range.end}, "", std::move(parts), {}});
        }
        parts.push_back(namePart(true));
      }
    if (firstColumn.empty()) firstColumn = parts;
    return node({ExprKind::Name, {start, previous().range.end}, "", std::move(parts), {}});
  };
  ExprId target;
  if (at("PROPERTY") && at("(", 1)) {
    take();
    expect("(");
    syntax.target = Target::Property;
    target = column(Site::PropertyColumn, false);
    expect(",");
    if (current().kind != TokenKind::String)
      fail("SQL Server full-text property requires a string literal");
    auto property = take();
    const auto raw = context_.source.slice(property.range);
    syntax.property = SqlServerFullTextProperty{std::move(property.value), property.range,
        !raw.empty() && (raw.front() == 'N' || raw.front() == 'n')};
    expect(")");
  } else if (eat("(")) {
    syntax.target = Target::Columns;
    const auto start = previous().range.begin;
    std::vector<ExprId> columns;
    do {
      if (columns.size() >= context_.options.limits.columnsPerQuery)
        fail("SQL Server full-text column limit exceeded", DiagnosticCode::ResourceLimit);
      columns.push_back(column(Site::Column, false));
    } while (eat(","));
    expect(")");
    target = node({ExprKind::Row, {start, previous().range.end}, "", {}, std::move(columns)});
  } else {
    target = column(Site::Target, true);
    if (context_.ast.expression(target).kind == ExprKind::Star)
      syntax.target = Target::AllColumns;
  }
  expect(",");
  complete(Site::Search);
  std::vector<ExprId> arguments{target, sqlServerFullTextSearchTerm()};
  if (eat(",")) {
    complete(Site::LanguageKeyword);
    expect("LANGUAGE");
    complete(Site::LanguageValue);
    arguments.push_back(sqlServerFullTextLanguageTerm());
  }
  expect(")");
  Expr call{ExprKind::Call, {begin, previous().range.end}, "", std::move(name), std::move(arguments)};
  call.sqlServerFullText = std::make_shared<const SqlServerFullTextPredicate>(std::move(syntax));
  return node(std::move(call));
}
void Parser::selectPrefix(SelectStatement &) {}
void Parser::distinctOnClause(SelectStatement &s) {
  if (!s.distinct || !eat("ON")) return;
  expect("(");
  do {
    syntaxNode();
    if (s.distinctOn.size() >= context_.options.limits.columnsPerQuery)
      fail("DISTINCT ON expression limit exceeded", DiagnosticCode::ResourceLimit);
    if (at(")") || at(",")) fail("DISTINCT ON requires an expression");
    const auto key = expression();
    requireScalar(key);
    s.distinctOn.push_back(key);
  } while (eat(","));
  expect(")");
}
void Parser::pagination(SelectStatement &) {}
bool Parser::trailingProjectionAlias() const {
  if (context_.dialect!=Dialect::PostgreSQL || !bareProjectionAliasToken()) return false;
  if (cursor_+1>=tokens_.size() || tokens_[cursor_+1].kind==TokenKind::End) return true;
  for (const auto boundary:{";",",",")","FROM","WHERE","GROUP","HAVING","WINDOW",
                            "ORDER","LIMIT","OFFSET","FETCH","UNION","INTERSECT","EXCEPT"})
    if (at(boundary,1)) return true;
  return false;
}
std::optional<NamePart> Parser::alias(bool isTable) {
  const auto extension = context_.options.extension;
  if ((extension == SqlExtension::ClickHouse && (at("PREWHERE") || (isTable && (at("FINAL") || at("SAMPLE"))))) ||
      (extension == SqlExtension::EdbAdvancedServer && at("MINUS")) ||
      (at("QUALIFY") && hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::Qualify)) ||
      (isTable && historicalReadAhead()) || customAliasBoundary()) return {};
  if (isTable && (pivotAhead() || unpivotAhead())) return {};
  auto aliasName=[&]() {
    if(!isTable && (dmlGrammar().mysql || context_.dialect==Dialect::SQLServer ||
                    context_.dialect==Dialect::Impala) && current().kind==TokenKind::String) {
      const auto token=take();
      if(token.value.empty())fail("empty string aliases cannot be represented by this output model",DiagnosticCode::UnsupportedSyntax);
      return NamePart{context_.ast.intern(token.value),true,token.range};
    }
    return namePart();
  };
  if (eat("AS")) {
    if (isTable && !tableAliasWithAS())
      fail("AS is not allowed for table aliases in this dialect");
    if (!isTable && context_.dialect == Dialect::PostgreSQL)
      return namePart(true);
    return aliasName();
  }
  if (!isTable && context_.dialect==Dialect::PostgreSQL) {
    if (bareProjectionAliasToken()) return namePart(true);
    if (current().kind==TokenKind::Word && cursor_+1<tokens_.size() &&
        (tokens_[cursor_+1].kind==TokenKind::End || at(";",1) || at(")",1) || at(",",1)))
      fail("keyword requires AS for a projection label, or the following clause is incomplete");
    return {};
  }
  if (isTable && context_.dialect==Dialect::PostgreSQL && !nameToken() &&
      current().kind==TokenKind::Word && cursor_+1<tokens_.size() &&
      (tokens_[cursor_+1].kind==TokenKind::End || at(";",1) || at(")",1) || at(",",1)))
    fail("a PostgreSQL table alias requires a permitted identifier or quotes; the following clause may be incomplete");
  if (nameToken() || (!isTable && (dmlGrammar().mysql || context_.dialect==Dialect::SQLServer) && current().kind==TokenKind::String))
    return aliasName();
  return {};
}
ClickHouseSampleRatio Parser::clickHouseSampleRatio() {
  const auto begin = current().range.begin;
  const auto number = [&]() {
    const auto &token = current();
    if (token.kind != TokenKind::Number || token.value.empty() ||
        token.value.front() == '.' || token.value.find_first_not_of("0123456789.eE+-") != std::string::npos)
      fail("SAMPLE requires an unsigned number or a ratio");
    if (token.value.size() > 128)
      fail("SAMPLE number exceeds local size limit", DiagnosticCode::ResourceLimit);
    return take().value;
  };
  ClickHouseSampleRatio ratio;
  ratio.numerator = number();
  if (eat("/")) ratio.denominator = number();
  ratio.origin = {begin, previous().range.end};
  return ratio;
}

void Parser::namedTableReference(TableSource &table, bool allowWildcard, NameCompletionKind role) {
  table.name = qualifiedName(allowWildcard, role);
}

TableSource Parser::table(JoinKind kind, bool updateTarget, bool allowDeleteWildcard,
                         SqlServerHintSite hintSite, bool rowSource) {
  auto start = current().range.begin;
  TableSource source;
  source.join = kind;
  const auto relationAlias = [&]() -> std::optional<NamePart> {
    if (hintSite == SqlServerHintSite::Delete && context_.dialect == Dialect::Oracle &&
        context_.options.extension == SqlExtension::None && at("RETURN") &&
        cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].kind != TokenKind::End &&
        !at(";", 1) && !at("WHERE", 1) && !at("FROM", 1) && !at("USING", 1) &&
        !at("RETURN", 1) && !at("RETURNING", 1))
      return {};
    return alias(true);
  };
  if (context_.dialect == Dialect::H2 && rowSource)
    if (const auto function = h2RowFunctionAhead()) return h2RowFunctionSource(kind, *function);
  if (eat("(")) {
    const bool constructor = context_.dialect == Dialect::SQLServer && at("VALUES");
    if (constructor) {
      Statement values;
      values.range.begin = current().range.begin;
      values.sqlServerValueConstructor = true;
      valueRows(values);
      values.range.end = previous().range.end;
      source.query = storeQuery(std::move(values));
    } else {
      source.query = nestedQuery();
    }
    expect(")");
    oracleFlashbackClause(source, rowSource);
    source.alias = relationAlias();
    tableRevisionAfterAlias(source, rowSource);
    const bool aliasAfterTransform=context_.dialect==Dialect::Oracle ||
        (context_.dialect==Dialect::PostgreSQL && context_.options.calciteExtensions);
    if (!source.alias && context_.dialect != Dialect::SQLite && context_.dialect != Dialect::Oracle &&
        context_.dialect != Dialect::PostgreSQL && context_.dialect != Dialect::H2 && context_.dialect != Dialect::Trino &&
        !isWarehouseSql(context_.dialect) && !isLakehouseSql(context_.dialect) && context_.dialect != Dialect::Snowflake &&
        context_.dialect != Dialect::Kylin && context_.dialect != Dialect::SapHana && context_.dialect != Dialect::Phoenix &&
        context_.dialect != Dialect::QuestDb &&
        context_.dialect != Dialect::Informix && !isMppSql(context_.dialect) &&
        !(aliasAfterTransform && (pivotAhead() || unpivotAhead())))
      fail("derived tables require an alias in this supported subset");
    if (at("(")) {
      if (!source.alias) fail("derived column alias lists require a relation alias");
      if (!allowsDerivedColumnAliases(context_.dialect))
        fail("derived table column aliases are unavailable for this dialect baseline",
             DiagnosticCode::UnsupportedSyntax);
      take();
      do {
        if (source.columnAliases.size() >= context_.options.limits.columnsPerQuery)
          fail("derived column alias limit exceeded", DiagnosticCode::ResourceLimit);
        source.columnAliases.push_back(namePart());
      } while (eat(","));
      expect(")");
    }
    if (constructor && source.columnAliases.empty())
      fail("SQL Server derived VALUES requires a name for each output column",
           DiagnosticCode::InvalidQueryShape);
    if (tableIndexHintAhead()) fail("index hints require a named table source");
    if (context_.dialect == Dialect::SQLServer && at("WITH") && at("(", 1))
      fail("SQL Server table hints require a named source");
    pivotClause(source);
    unpivotClause(source);
    source.range = {start, previous().range.end};
    return source;
  }
  const bool only = context_.dialect == Dialect::PostgreSQL && eat("ONLY");
  const bool parenthesized = only && eat("(");
  const auto nameRole = rowSource ? NameCompletionKind::RowSource : NameCompletionKind::Relation;
  if (!sqlServerTableVariableName(source, nameRole))
    namedTableReference(source, allowDeleteWildcard, nameRole);
  oracleDatabaseLinkReference(source);
  const bool deletePartitionAfterAlias = allowDeleteWildcard && context_.dialect == Dialect::MySQL &&
      context_.options.extension == SqlExtension::None;
  if (!deletePartitionAfterAlias) mysqlPartitionSelection(source);
  if (parenthesized)
    expect(")");
  if (only)
    source.inheritance = TableInheritance::Only;
  else if (context_.dialect == Dialect::PostgreSQL && eat("*"))
    source.inheritance = TableInheritance::IncludeDescendants;
  if (hintSite == SqlServerHintSite::Merge) sqlServerTableHints(source, hintSite);
  oracleFlashbackClause(source, rowSource);
  tableRevision(source, rowSource);
  if (rowSource) tiDbTableSnapshot(source, true);
  if (context_.dialect!=Dialect::PostgreSQL || !at("TABLESAMPLE"))
    if (context_.dialect!=Dialect::Oracle || !at("MATCH_RECOGNIZE"))
      if ((!updateTarget || context_.dialect!=Dialect::PostgreSQL || !at("SET")) &&
          !(deletePartitionAfterAlias && at("PARTITION")) && !tableIndexHintAhead() &&
          !(context_.dialect == Dialect::SQLServer && at("WITH")) && !tiDbSnapshotAhead())
        source.alias = relationAlias();
  tableRevisionAfterAlias(source, rowSource);
  if (rowSource) tiDbTableSnapshot(source, false);
  if (deletePartitionAfterAlias) {
    mysqlPartitionSelection(source);
    if (!source.partitionSelection.empty() && (at("AS") || nameToken()))
      fail("single-table DELETE aliases must precede PARTITION");
  }
  tableIndexHints(source, allowDeleteWildcard);
  if (!source.indexHints.empty() && at("AS"))
    fail("table aliases must precede index hints");
  if (context_.dialect == Dialect::SQLServer && hintSite != SqlServerHintSite::Merge) {
    const bool legacy = sqlServerLegacyHintAhead();
    sqlServerTableHints(source, hintSite);
    if (legacy && !source.alias && !source.sqlServerHints.empty()) source.alias = relationAlias();
    if (!source.sqlServerHints.empty() && at("AS")) fail("SQL Server aliases precede WITH table hints");
  }
  if (hintSite == SqlServerHintSite::From || hintSite == SqlServerHintSite::Update) dialectTableHints();
  if (!updateTarget && context_.options.extension == SqlExtension::ClickHouse) {
    source.finalRead = eat("FINAL");
    if (eat("SAMPLE")) {
      ClickHouseSampling sampling{clickHouseSampleRatio(), {}};
      if (eat("OFFSET")) sampling.offset = clickHouseSampleRatio();
      if (at("+") || at("-") || at("*") || at("/"))
        fail("SAMPLE accepts a numeric literal or ratio, not an arithmetic expression");
      source.clickHouseSampling = std::move(sampling);
    }
  }
  if (context_.dialect==Dialect::PostgreSQL && eat("TABLESAMPLE")) {
    const auto method = eat("SYSTEM") ? TableSamplingMethod::System : TableSamplingMethod::Bernoulli;
    if (method == TableSamplingMethod::Bernoulli && !eat("BERNOULLI"))
      fail("supported TABLESAMPLE methods are BERNOULLI and SYSTEM", DiagnosticCode::UnsupportedSyntax);
    if (method == TableSamplingMethod::System && !usesCoreSqlGrammar(context_.options.extension))
      fail("SYSTEM sampling is only modeled for PostgreSQL", DiagnosticCode::UnsupportedSyntax);
    expect("(");
    const auto token=current();
    if (token.kind!=TokenKind::Number || token.value.size()>7)
      fail("TABLESAMPLE requires a constant percentage in the range 0 to 100");
    const auto point=token.value.find('.');
    const auto whole=token.value.substr(0,point);
    auto fraction=point==std::string::npos?std::string{}:token.value.substr(point+1);
    if (whole.size()>3 || fraction.size()>3 ||
        whole.find_first_not_of("0123456789")!=std::string::npos ||
        fraction.find_first_not_of("0123456789")!=std::string::npos)
      fail("TABLESAMPLE requires a decimal percentage with at most three fractional digits");
    fraction.resize(3,'0');
    const auto rate=static_cast<std::uint32_t>((whole.empty()?0:std::stoi(whole))*1000+std::stoi(fraction));
    if (rate>TableSampling::full) fail("TABLESAMPLE percentage exceeds 100");
    source.sampling=TableSampling{rate,{},method};
    take();
    expect(")");
    if (eat("REPEATABLE")) {
      expect("(");
      const bool negative=eat("-");
      if (!negative) eat("+");
      if (current().kind!=TokenKind::Number || current().value.size()>9 ||
          current().value.find_first_not_of("0123456789")!=std::string::npos)
        fail("REPEATABLE requires a bounded signed integer seed");
      const auto seed=std::stoll(take().value);
      source.sampling->repeatable=negative?-seed:seed;
      expect(")");
    }
  }
  rowMatchClause(source);
  pivotClause(source);
  unpivotClause(source);
  source.range = {start, previous().range.end};
  return source;
}
std::string tableSamplePercent(std::uint32_t rate) {
  auto whole=std::to_string(rate/1000);
  if (rate%1000) {
    auto fraction=std::to_string(1000+rate%1000).substr(1);
    while (fraction.back()=='0') fraction.pop_back();
    whole+='.'+fraction;
  }
  return whole;
}
void Parser::valueRows(Statement &s) {
  expect("VALUES");
  s.valuesQuery = true;
  do {
    if (context_.dialect == Dialect::MySQL) expect("ROW");
    const bool enclosed = eat("(");
    if (!enclosed && context_.dialect != Dialect::Db2 && context_.dialect != Dialect::Trino && context_.dialect != Dialect::Derby)
      fail("expected '('");
    std::vector<ExprId> row;
    do {
      const auto cell = expression();
      requireScalar(cell);
      row.push_back(cell);
    } while (enclosed && eat(","));
    if (enclosed) expect(")");
    s.rows.push_back(std::move(row));
  } while (eat(","));
}
QueryId Parser::nestedCteBody() {
  if (context_.options.extension == SqlExtension::FabricWarehouse && at("WITH")) {
    const auto begin = current().range.begin;
    bool recursive = false;
    DepthGuard guard(depth_);
    if (depth_ >= context_.options.limits.nesting)
      fail("query nesting limit exceeded", DiagnosticCode::ResourceLimit);
    CompletionCteScope completionCtes(completionCtes_);
    auto ctes = withClause(recursive);
    auto body = select(true, false, false, false, std::string::npos,
                       SelectWith{begin, recursive, std::move(ctes)});
    return storeQuery(std::move(body));
  }
  if (context_.dialect!=Dialect::PostgreSQL || (queryAhead() && !at("WITH")))
    return nestedQuery();
  if (depth_>=context_.options.limits.nesting)
    fail("CTE statement nesting limit exceeded",DiagnosticCode::ResourceLimit);
  if (at("MERGE") && !context_.options.postgresAtLeast(17))
    fail("MERGE in a CTE requires PostgreSQL 17 or later", DiagnosticCode::UnsupportedVersion);
  DepthGuard guard(depth_);
  auto body=statement(true);
  if (body.kind!=StatementKind::Select && body.kind!=StatementKind::Insert &&
      body.kind!=StatementKind::Update && body.kind!=StatementKind::Delete &&
      (body.kind!=StatementKind::Merge || !usesCoreSqlGrammar(context_.options.extension)))
    fail("PostgreSQL CTE body requires SELECT or a data-modifying statement",
         DiagnosticCode::UnsupportedSyntax);
  return storeQuery(std::move(body));
}
SelectStatement Parser::select(bool nested, bool embedded, bool setOperand, bool mysqlParenthesizedResult,
                               std::size_t mySqlCteBase, std::optional<SelectWith> prefix, bool setDestinationAllowed) {
  if (depth_ >= context_.options.limits.nesting)
    fail("query nesting limit exceeded", DiagnosticCode::ResourceLimit);
  DepthGuard guard(depth_);
  windowScopes_.push_back(std::make_unique<WindowScope>());
  struct LeaveScope {
    decltype(windowScopes_) &scopes;
    ~LeaveScope() { scopes.pop_back(); }
  } leave{windowScopes_};
  const auto begin = prefix ? prefix->begin : current().range.begin;
  if (nested && !prefix && at("WITH") && context_.options.extension == SqlExtension::FabricWarehouse)
    fail("a Fabric Warehouse nested WITH belongs inside another CTE", DiagnosticCode::UnsupportedSyntax);
  const bool nativeMysql = context_.dialect == Dialect::MySQL && context_.options.extension == SqlExtension::None;
  const bool mysqlOuterResult = (!nested && !embedded) || mysqlParenthesizedResult;
  SelectStatement s;
  bool recursive = prefix && prefix->recursive;
  CompletionCteScope completionCtes(completionCtes_, mySqlCteBase != std::string::npos);
  if (nativeMysql && mySqlCteBase == std::string::npos) mySqlCteBase = completionCtes.size;
  auto outerCtes = prefix ? std::move(prefix->ctes) : withClause(recursive, mySqlCteBase);
  const bool supportsLayeredTail = nativeMysql &&
      featureStatus(context_.dialect, context_.options, SqlFeature::MySqlLayeredQueryTail) == FeatureStatus::Available;
  if (specializedSelect(s)) {
    if (!outerCtes.empty() || setOperand)
      fail("Vitess SELECT NEXT requires a query without a preceding WITH or a direct set operator");
    if (!embedded && current().kind != TokenKind::End && !at(";") && !(nested && at(")")))
      fail("unexpected clause after Vitess SELECT NEXT");
    s.range = {begin, previous().range.end};
    return s;
  }
  const bool parenthesized = eat("(");
  if (parenthesized) {
    const auto open = previous().range.begin;
    s = select(true, false, false, mysqlOuterResult, mySqlCteBase);
    expect(")");
    const bool innerTailBoundary = s.mySqlQueryGroup && s.mySqlQueryGroup->layeredTail;
    const bool layeredTail = (at("ORDER") && (!s.orderBy.empty() || s.limit.count || s.limit.offset || innerTailBoundary)) ||
        (at("LIMIT") && (s.limit.count || s.limit.offset || !s.rowLocks.empty() || innerTailBoundary));
    const bool outsideLock = at("FOR") || at("LOCK");
    const bool withBoundary = !outerCtes.empty() && !s.ctes.empty();
    const bool tailBoundary = layeredTail || outsideLock || (supportsLayeredTail && mySqlSelectIntoAhead());
    if (nativeMysql && (withBoundary || tailBoundary)) {
      if (tailBoundary && !supportsLayeredTail)
        fail("defined semantics for layered query tails require MySQL 8.0.31", DiagnosticCode::UnsupportedVersion);
      if (withBoundary && !context_.options.mySqlAtLeast(8, 0, 22))
        fail("nested WITH on a parenthesized query requires MySQL 8.0.22", DiagnosticCode::UnsupportedVersion);
      const auto into = s.mysqlSelectInto;
      const auto file = s.mysqlFileOutput;
      if ((into && into->placement != MySqlIntoPlacement::Projection) ||
          (file && file->placement != MySqlFileOutputPlacement::Projection))
        fail("a trailing INTO must follow the outermost query tail");
      s.mysqlFileOutput.reset();
      s.mysqlSelectInto.reset();
      auto queryCtes = withBoundary ? std::vector<CommonTableExpression>{} : std::move(s.ctes);
      const bool queryRecursive = !withBoundary && std::exchange(s.recursiveWith, false);
      const SourceRange group{open, previous().range.end};
      TableSource input;
      input.query = storeQuery(std::move(s));
      input.range = group;
      input.alias = NamePart{context_.ast.intern("__navidog_query_result"), false, {}};
      s = {};
      s.mySqlQueryGroup = MySqlQueryGroup{group, 0, tailBoundary};
      s.mysqlSelectInto = into;
      s.mysqlFileOutput = file;
      s.ctes = std::move(queryCtes);
      s.recursiveWith = queryRecursive;
      s.tables.push_back(std::move(input));
      Relation leaf;
      leaf.range = group;
      s.from = relation(s, std::move(leaf));
      s.projections.push_back({node({ExprKind::Star, group, {}, {}, {}}), {}});
    }
    auto *scope = windowScopes_.back().get();
    for (const auto &w : s.namedWindows) {
      PendingWindow value;
      value.spec = w.specification;
      value.keys = w.keys;
      scope->definitions.emplace(windowName(w.name), value);
      scope->names.push_back(w.name);
    }
    s.namedWindows.clear();
  } else if (valuesQueryAhead()) {
    valueRows(s);
  } else if (tableQueryAhead()) {
    const auto tableToken = take();
    const bool postgres = context_.dialect == Dialect::PostgreSQL;
    const bool only = postgres && eat("ONLY");
    const bool enclosed = only && eat("(");
    TableSource source;
    source.range.begin = current().range.begin;
    source.name = referencedName(NameCompletionKind::TableQuery);
    source.range.end = previous().range.end;
    if (enclosed) expect(")");
    s.tableQuery = only ? TableQuerySyntax::Only : TableQuerySyntax::Table;
    if (postgres && !only && eat("*")) s.tableQuery = TableQuerySyntax::IncludeDescendants;
    Relation leaf;
    leaf.range = source.range;
    s.tables.push_back(std::move(source));
    s.from = relation(s, std::move(leaf));
    s.projections.push_back({node({ExprKind::Star, tableToken.range, {}, {}, {}}), {}});
    if (at("WHERE") || at("GROUP") || at("HAVING") || at("WINDOW") || at("JOIN"))
      fail("TABLE query accepts a relation, ordering, and pagination; use SELECT for this clause");
  } else {
    const auto extension = context_.options.extension;
    const bool fabric = extension == SqlExtension::FabricWarehouse;
    const bool fromFirst = (extension == SqlExtension::DuckDb || fabric) && eat("FROM");
    const auto fromRange = previous().range;
    if (fromFirst) {
      if (fabric) s.fabricWarehouseFromFirst = fromRange;
      fromClause(s);
    }
    if (fromFirst && !at("SELECT")) {
      s.projections.push_back({node({ExprKind::Star, fromRange, {}, {}, {}}), {}});
    } else {
      expect("SELECT");
      selectBeforeQuantifier(s);
      s.distinct = s.distinct || eat("DISTINCT") || (context_.options.extension == SqlExtension::Dameng && eat("UNIQUE"));
      if (!s.distinct) eat("ALL");
      s.fixedJoinOrder = dmlGrammar().mysql && eat("STRAIGHT_JOIN");
      selectPrefix(s);
      const bool emptyPostgresTarget=context_.dialect==Dialect::PostgreSQL &&
        extension != SqlExtension::DuckDb && !s.distinct &&
        (at("FROM") || at("WHERE") || at("GROUP") || at("HAVING") || at("WINDOW") ||
         at("ORDER") || at("LIMIT") || at("OFFSET") || at("FETCH") || at("UNION") ||
         at("INTERSECT") || at("EXCEPT") || at(";") || (nested && at(")")) ||
         current().kind==TokenKind::End);
      if (!emptyPostgresTarget) projections(s.projections,true);
      selectAfterProjections(s, nested || ((embedded || setOperand) && !setDestinationAllowed));
      if (oracleBulkSelectAhead()) {
        if (nested || embedded || setOperand)
          fail("SELECT BULK COLLECT INTO requires the outer PL/SQL query", DiagnosticCode::InvalidQueryShape);
        expect("BULK");
        oracleOutputTargets(s.oracleBulkSelectInto, true);
      }
      if (mySqlSelectIntoAhead()) mySqlSelectDestination(s, MySqlIntoPlacement::Projection);
    }
    if (fromFirst && at("FROM")) fail("FROM-first query cannot declare a second FROM");
    if (!fromFirst && eat("FROM"))
      fromClause(s);
    historicalReadClause(s);
    afterSelectFrom(s);
    if (s.tables.empty() && !requiredFromMessage().empty())
      fail(std::string(requiredFromMessage()));
    if (context_.options.extension == SqlExtension::ClickHouse && eat("PREWHERE")) {
      if (s.tables.empty()) fail("PREWHERE requires FROM");
      s.prewhere = expression();
      requireScalar(s.prewhere);
    }
    if (eat("WHERE")) {
      s.where = expression();
      requireScalar(s.where);
    }
    hierarchyClause(s);
    rowPreferenceClause(s);
    const auto havingClause = [&] {
      if (!eat("HAVING")) return;
      if (s.having) fail("duplicate HAVING clause");
      s.having = expression();
      requireScalar(s.having);
    };
    if (context_.dialect == Dialect::Oracle) havingClause();
    if (eat("GROUP")) {
      expect("BY");
      if (context_.dialect == Dialect::Oracle && at("ALL")) {
        if (featureStatus(context_.dialect, context_.options, SqlFeature::OracleGroupingAll) != FeatureStatus::Available)
          fail("GROUP BY ALL requires Oracle 26ai", DiagnosticCode::UnsupportedVersion);
        s.groupByAll = eat("ALL");
      } else {
        s.groupByAll = (extension == SqlExtension::DuckDb || extension == SqlExtension::ClickHouse || fabric) && eat("ALL");
      }
      if ((at("ALL") || at("DISTINCT")) &&
          hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::PostgresGroupingQuantifier)) {
        if (featureStatus(context_.dialect, context_.options, SqlFeature::PostgresGroupingQuantifier) ==
            FeatureStatus::RequiresNewerVersion)
          fail("GROUP BY ALL or DISTINCT requires PostgreSQL 14 or later", DiagnosticCode::UnsupportedVersion);
        const auto quantifier = at("ALL") ? GroupingQuantifier::All : GroupingQuantifier::Distinct;
        s.groupQuantifier = GroupingSetQuantifier{quantifier, take().range};
      }
      if (!s.groupByAll) {
        if (!dialectGroupingClause(s)) groupingClause(s);
      } else if (at(",")) {
        fail("GROUP BY ALL cannot be mixed with explicit grouping keys");
      }
    }
    beforeSelectHaving(s);
    havingClause();
    const auto qualifyClause = [&] {
      if (!hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::Qualify) || !eat("QUALIFY")) return;
      s.qualify = extension == SqlExtension::StarRocks ? starRocksQualify(s) : expression();
      requireScalar(s.qualify);
    };
    if (context_.dialect == Dialect::GoogleSql) qualifyClause();
    windowClause(s);
    if (context_.dialect != Dialect::GoogleSql) qualifyClause();
    selectAfterBody(s);
  }
  s.range.begin = begin;
  s.range.end = previous().range.end;
  const bool compound = !setOperand && setPrecedence() != 0;
  if (context_.dialect == Dialect::Firebird && (setOperand || compound) &&
      s.limit.syntax == LimitSyntax::FirebirdRows)
    fail("Firebird UNION operands require FIRST/SKIP or OFFSET/FETCH; ROWS applies to the whole UNION");
  if ((setOperand || compound) && s.limit.withTies && s.orderBy.empty() &&
      context_.dialect == Dialect::SQLServer)
    fail("TOP WITH TIES in a set operand requires its own ORDER BY");
  if (compound) {
    resolveWindows(s);
    const bool allowDestination = !nested && !embedded && context_.options.extension == SqlExtension::FabricWarehouse;
    s = setTail(std::move(s), 0, mysqlOuterResult, mySqlCteBase, allowDestination);
  }
  if (!outerCtes.empty()) {
    if (!s.ctes.empty())
      fail("nested WITH scopes on a parenthesized query require a separate "
           "wrapper",
           DiagnosticCode::UnsupportedSyntax);
    s.ctes = std::move(outerCtes);
    s.recursiveWith = recursive;
  }
  if (setOperand) {
    resolveWindows(s);
    return s;
  }
  if (!nativeMysql && parenthesized && !compound &&
      (!s.orderBy.empty() || s.fabricWarehouseOrderAll || s.limit.count || s.limit.offset || s.limit.rowNumberRange ||
       (context_.dialect == Dialect::MySQL && !s.rowLocks.empty())) &&
      (at("ORDER") || at("LIMIT") || at("OFFSET") || at("FETCH") ||
       (context_.dialect == Dialect::Firebird && at("ROWS"))))
    fail("outer clauses on an already limited parenthesized query require a "
         "wrapper",
         DiagnosticCode::UnsupportedSyntax);
  const bool writtenOuterPage = at("ORDER") || at("LIMIT");
  beforeSelectOrder(s);
  orderBy(s);
  if (context_.dialect == Dialect::Firebird && s.setOperation)
    for (const auto &order : s.orderBy) {
      const auto &value = context_.ast.expression(order.expression);
      if (value.kind == ExprKind::Number && value.value.find_first_not_of("0123456789") == std::string::npos)
        continue;
      context_.report(DiagnosticCode::InvalidQueryShape, value.range,
                      "Firebird UNION ORDER BY requires a column position");
      throw ParseFailure{};
    }
  if (context_.dialect == Dialect::MySQL && parenthesized && !s.rowLocks.empty() &&
      (at("FOR") || at("LOCK")))
    fail("outer locking on an already locked query requires a separate query block");
  if (nativeMysql) {
    pagination(s);
    // MySQL binds a compound query's trailing lock to its last SELECT,
    // including when the final operand was parenthesized.
    auto *last = &s;
    while (const auto input = mySqlRowLockInput(*last)) last = &context_.ast.queries_.at(input - 1);
    if (mySqlSelectIntoAhead()) mySqlSelectDestination(s, MySqlIntoPlacement::Trailing);
    if (parenthesized && !compound && !writtenOuterPage && !supportsLayeredTail && (at("FOR") || at("LOCK")))
      fail("an external locking suffix on a parenthesized query requires MySQL 8.0.31", DiagnosticCode::UnsupportedVersion);
    const auto previousLocks = last->rowLocks.size();
    lockingRead(*last);
    const auto newLocks = last->rowLocks.size() - previousLocks;
    if (s.setOperation) s.setOperation->mySqlTrailingRowLocks += newLocks;
    if (s.mySqlQueryGroup) s.mySqlQueryGroup->trailingRowLocks += newLocks;
    if (mySqlSelectIntoAhead()) {
      const auto trailingLocks = last == &s ? s.rowLocks.size() : mySqlRowLockSuffixCount(s);
      if (trailingLocks && !context_.options.mySqlAtLeast(8, 0, 20))
        fail("INTO after a row lock requires MySQL 8.0.20 or later", DiagnosticCode::UnsupportedVersion);
      mySqlSelectDestination(s, MySqlIntoPlacement::Trailing);
    }
    if ((s.mysqlFileOutput || s.mysqlSelectInto) && !mysqlOuterResult) {
      const auto range = s.mysqlFileOutput ? s.mysqlFileOutput->origin : s.mysqlSelectInto->origin;
      context_.report(DiagnosticCode::InvalidQueryShape, range,
                      "INTO belongs to the outer SELECT result");
      throw ParseFailure{};
    }
  } else if (context_.dialect == Dialect::Db2 && embedded) {
    pagination(s); // An INSERT source's isolation suffix belongs to the INSERT.
  } else {
    queryTail(s);
  }
  if (s.fabricWarehouseSnapshot && (nested || setOperand || setPrecedence() != 0)) {
    context_.report(DiagnosticCode::UnsupportedSyntax, s.fabricWarehouseSnapshot->origin,
                    "Fabric Warehouse time travel requires the outer query");
    throw ParseFailure{};
  }
  if (s.derbyCursor && (nested || embedded || setPrecedence() != 0)) {
    context_.report(DiagnosticCode::ExpectedToken, s.derbyCursor->origin,
                    "Derby cursor and isolation clauses require the outer query");
    throw ParseFailure{};
  }
  if (s.db2Read && (nested || embedded || setPrecedence() != 0)) {
    context_.report(DiagnosticCode::UnsupportedSyntax, s.db2Read->origin,
                    "Db2 cursor and isolation clauses require the outer SELECT statement");
    throw ParseFailure{};
  }
  if (!s.rowLocks.empty() && setPrecedence() != 0)
    fail("parenthesize a locked SELECT when using it as a set operand");
  if (s.sqlServerOutput && setPrecedence() != 0)
    fail("FOR output must follow the final SELECT in a set operation");
  if (context_.dialect == Dialect::Oracle && (nested || embedded) && !s.rowLocks.empty())
    fail("Oracle FOR UPDATE is allowed only on a top-level SELECT");
  if (s.setOperation && s.limitBy)
    fail("LIMIT BY on a set operation requires an outer SELECT", DiagnosticCode::UnsupportedSyntax);
  if (s.limit.withTies && s.orderBy.empty() && !s.fabricWarehouseOrderAll && context_.dialect != Dialect::Oracle)
    fail("WITH TIES requires ORDER BY in this query");
  if (context_.dialect == Dialect::SQLite &&
      (!s.orderBy.empty() || s.limit.count || s.limit.offset)) {
    const auto *last = &s;
    while (last->setOperation) last = &context_.ast.query(last->setOperation->right);
    if (last->valuesQuery)
      fail("SQLite queries ending in VALUES cannot have ORDER BY or LIMIT");
  }
  if (!compound)
    resolveWindows(s);
  s.range.end = previous().range.end;
  if (!embedded)
    endStatement(nested);
  return s;
}
ExprId Parser::limitValue() {
  if (current().kind != TokenKind::Number &&
      current().kind != TokenKind::Parameter)
    fail("expected nonnegative integer or parameter for row limit");
  if (current().kind == TokenKind::Number &&
      current().value.find_first_not_of("0123456789") != std::string::npos)
    fail("row limit must be an integer");
  return primary();
}
void Parser::limitOffset(SelectStatement &s, bool comma, bool all) {
  if (eat("LIMIT")) {
    s.limit.syntax = LimitSyntax::LimitOffset;
    if (!(all && eat("ALL")))
      s.limit.count = limitValue();
    if (comma && eat(",")) {
      s.limit.offset = s.limit.count;
      s.limit.count = limitValue();
      s.limit.syntax = LimitSyntax::CommaLimit;
    } else if (eat("OFFSET"))
      s.limit.offset = limitValue();
    if (context_.options.extension == SqlExtension::ClickHouse && eat("BY")) {
      if (s.limitBy) fail("duplicate LIMIT BY clause");
      GroupedRowLimit grouped;
      grouped.count = s.limit.count;
      grouped.offset = s.limit.offset;
      grouped.all = eat("ALL");
      if (!grouped.all) do {
        if (grouped.keys.size() >= context_.options.limits.columnsPerQuery)
          fail("LIMIT BY expression limit exceeded", DiagnosticCode::ResourceLimit);
        const auto key = expression();
        requireScalar(key);
        grouped.keys.push_back(key);
      } while (eat(","));
      s.limitBy = std::move(grouped);
      s.limit = {};
      if (at("LIMIT")) limitOffset(s, comma, all);
    }
  } else if (all && eat("OFFSET")) {
    s.limit.offset = limitValue();
    if (!eat("ROW"))
      eat("ROWS");
    s.limit.syntax = LimitSyntax::LimitOffset;
    if (eat("LIMIT")) {
      if (!eat("ALL"))
        s.limit.count = limitValue();
    }
  }
}
void Parser::offsetFetch(SelectStatement &s, bool requireOrder) {
  if (eat("OFFSET")) {
    if (requireOrder && s.orderBy.empty() && !s.fabricWarehouseOrderAll)
      fail("OFFSET requires ORDER BY in SQL Server");
    s.limit.offset = limitValue();
    if (!eat("ROW"))
      expect("ROWS");
    s.limit.syntax = LimitSyntax::Fetch;
  }
  if (eat("FETCH")) {
    if (requireOrder && !s.limit.offset)
      fail("FETCH requires OFFSET in SQL Server");
    if (!eat("FIRST"))
      expect("NEXT");
    if (!requireOrder && (at("ROW") || at("ROWS")))
      s.limit.count = node({ExprKind::Number, current().range, "1", {}, {}});
    else
      s.limit.count = limitValue();
    if (!eat("ROW"))
      expect("ROWS");
    if (!requireOrder && eat("WITH")) {
      expect("TIES");
      s.limit.withTies = true;
    } else {
      expect("ONLY");
    }
    s.limit.syntax = LimitSyntax::Fetch;
  }
}
void Parser::parse() {
  struct RestoreExtension {
    SqlExtension &active;
    SqlExtension initial;
    ~RestoreExtension() { active = initial; }
  } restoreExtension{context_.options.extension, context_.options.extension};
  std::size_t count = 0;
  bool batchExclusive=false;
  const bool initialQuotedIdentifier = context_.options.tsqlQuotedIdentifier();
  bool quotedIdentifier = initialQuotedIdentifier;
  std::size_t quotesClassifiedThrough = 0;
  auto sourceToken = context_.tokens.begin();
  const auto quoteSetting = [&](std::size_t index) {
    const auto word = [&](std::size_t offset, std::string_view name) {
      return offset < tokens_.size() && tokens_[offset].kind == TokenKind::Word &&
             asciiUpper(tokens_[offset].value) == name;
    };
    if (!word(index, "SET")) return false;
    bool changesQuoting = false;
    for (++index; index + 1 < tokens_.size() && tokens_[index].kind == TokenKind::Word; index += 2) {
      if ((index & 255u) == 0) checkStop(context_);
      const auto *setting = sqlServerSetSpelling(tokens_[index].value, false);
      if (!setting) return false;
      changesQuoting |= setting->option == SqlServerSetOption::QuotedIdentifier ||
                        setting->option == SqlServerSetOption::AnsiDefaults;
      if (word(index + 1, "ON") || word(index + 1, "OFF")) return changesQuoting;
      if (tokens_[index + 1].kind != TokenKind::Symbol || tokens_[index + 1].value != ",") return false;
    }
    return false;
  };
  while (current().kind != TokenKind::End) {
    if (eat(";"))
      continue;
    if (++count > context_.options.limits.statements) {
      context_.report(DiagnosticCode::ResourceLimit, current().range,
                      "statement limit exceeded");
      break;
    }
    try {
      // Double quotes have the same lexical extent in either mode. Scan each
      // interval once and stop before the next SET that can change its mode.
      if (quotedIdentifier != initialQuotedIdentifier && cursor_ >= quotesClassifiedThrough && !quoteSetting(cursor_)) {
        const auto quotedKind = quotedIdentifier ? TokenKind::Identifier : TokenKind::String;
        auto i = cursor_;
        for (; i < tokens_.size(); ++i) {
          if ((i & 255u) == 0) checkStop(context_);
          auto &token = tokens_[i];
          if (token.kind == TokenKind::End || quoteSetting(i)) break;
          if ((token.kind != TokenKind::String && token.kind != TokenKind::Identifier) ||
              context_.source.text()[token.range.begin] != '"') continue;
          token.kind = quotedKind;
          while (sourceToken->range.begin < token.range.begin) ++sourceToken;
          sourceToken->kind = quotedKind;
        }
        quotesClassifiedThrough = i;
      }
      if (batchExclusive && at("GO"))
        fail("SQL Server GO client batch boundaries require a separate script model",DiagnosticCode::UnsupportedSyntax);
      if (batchExclusive)
        fail("SQL Server schema/view definition requires a separate batch");
      beforeStatementParsed();
      auto parsed=statement();
      if (context_.dialect==Dialect::SQLServer && parsed.ddl &&
          sqlServerDefinitionRequiresBatch(parsed.kind,parsed.ddl->object)) {
        if (!context_.statements.empty())
          fail("SQL Server schema/view definition must begin a separate batch");
        if (parsed.ddl->object==ObjectKind::Schema &&
            (at("CREATE") || at("GRANT") || at("DENY") || at("REVOKE")))
          fail("SQL Server CREATE SCHEMA elements require a nested definition model",DiagnosticCode::UnsupportedSyntax);
        batchExclusive=true;
      }
      if (parsed.sqlServerSet && context_.options.extension != SqlExtension::Babelfish)
        quotedIdentifier = sqlServerSessionChange(*parsed.sqlServerSet, SqlServerSetOption::QuotedIdentifier)
                               .value_or(quotedIdentifier);
      if (context_.dialect == Dialect::H2) {
        parsed.h2ActiveMode = context_.options.extension;
        if (parsed.h2SetMode) context_.options.extension = parsed.h2SetMode->extension;
      }
      afterStatementParsed(parsed);
      context_.statements.push_back(std::move(parsed));
    } catch (const ParseFailure &) {
      // Recover at statement boundaries; never treat a partial statement as
      // valid.
      while (current().kind != TokenKind::End && !at(";"))
        take();
      if (context_.diagnostics.size() >=
          std::max<std::size_t>(1, context_.options.limits.diagnostics))
        break;
    }
    eat(";");
  }
}
} // namespace navidog::sql::compiler
