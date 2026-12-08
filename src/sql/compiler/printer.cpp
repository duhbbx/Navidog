#include "cockroach_explain.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "sqlserver_alter_index.hpp"
#include "sqlserver_local_scalar.hpp"
#include "conversion_internal.hpp"
#include "mysql_online_ddl.hpp"
#include "mysql_file_transfer.hpp"
#include "mysql_variables.hpp"
#include "db2_registers.hpp"
#include "db2_merge.hpp"
#include "oracle_collection.hpp"
#include "firebird_context.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "parser.hpp"
#include "firebird_numeric.hpp"
#include "firebird_session.hpp"
#include "firebird_temporal.hpp"
#include "sql_literal.hpp"
#include "sqlserver_syntax.hpp"
#include "sqlserver_permissions.hpp"
#include "sqlserver_session.hpp"
#include "postgres_explain.hpp"
#include "postgres_maintenance.hpp"
#include "postgres_privileges.hpp"
#include "postgres_role.hpp"
#include "postgres_namespace.hpp"
#include "oracle_privileges.hpp"
#include "mysql_privileges.hpp"
#include "mysql_replication.hpp"
#include "tidb_index.hpp"
#include <algorithm>
#include <limits>
#include <stdexcept>
#include <unordered_set>

namespace quesail::sql::compiler {
namespace {
struct PrintFailure {
  DiagnosticCode code;
  std::string message;
};
class Printer {
  const ModelProgram &program;
  Dialect dialect;
  SqlExtension targetExtension;
  GenerationOptions options;
  ExpressionColumnResolver columns;
  ExpressionQueryResolver subqueries;
  std::string sql;
  std::size_t visits = 0, lastPoll = 0;
  std::vector<QueryId> active;
  std::size_t duckDbMacroParameterCount = 0;
  bool allowNamedWindowReferences = true;
  SourceRange origin;
  enum class ExpressionRoot { Default, Delimited, MySqlListBound, MySqlIndexKey };
  bool mysql() const {
    return isMySqlDialect(dialect);
  }
  bool pg() const { return dialect == Dialect::PostgreSQL; }
  bool h2() const { return dialect == Dialect::H2; }
  bool db2() const { return dialect == Dialect::Db2; }
  bool firebird() const { return dialect == Dialect::Firebird; }
  bool dameng() const { return targetExtension == SqlExtension::Dameng; }
  bool trino() const { return dialect == Dialect::Trino; }
  bool oracle() const { return dialect == Dialect::Oracle; }
  bool mssql() const { return dialect == Dialect::SQLServer; }
  bool sqlite() const { return dialect == Dialect::SQLite; }
  void mysqlSpecialIndexPrefix(const BasicMySqlSpecialIndex<std::string> &index) {
    if (program.sourceDialect != dialect ||
        !hasFeatureGrammar(program.sourceProfile(), SqlFeature::MySqlSpecialIndex))
      fail("FULLTEXT and SPATIAL index semantics require the native source engine");
    put(index.kind == MySqlIndexKind::FullText ? "FULLTEXT " : "SPATIAL ");
  }
  void mysqlIndexParser(const BasicMySqlSpecialIndex<std::string> &index) {
    if (!index.parser) return;
    if (index.kind != MySqlIndexKind::FullText) fail("WITH PARSER requires FULLTEXT");
    put(" WITH PARSER ");
    identifier(*index.parser);
  }
  void mysqlIndexVisibility(const MySqlIndexVisibility &visibility) {
    if (program.sourceDialect != dialect ||
        !hasFeatureGrammar(program.sourceProfile(), SqlFeature::MySqlIndexVisibility))
      fail("index visibility requires an explicit target optimizer policy");
    if (dialect == Dialect::MariaDB)
      put(visibility.visible ? " NOT IGNORED" : " IGNORED");
    else
      put(visibility.visible ? " VISIBLE" : " INVISIBLE");
  }
  void indexExpression(const ModelStatement &q, const IndexElement &key, bool parenthesized = false) {
    if (key.mysqlExpressionKey) {
      if (program.sourceDialect != dialect ||
          !hasFeatureGrammar(program.sourceProfile(), SqlFeature::MySqlExpressionIndex))
        fail("expression indexes require an explicit mapping to the target engine");
      if (key.prefixLength)
        fail("functional index keys do not accept prefix lengths", DiagnosticCode::InvalidQueryShape);
    }
    const bool wrapped = parenthesized || key.mysqlExpressionKey;
    if (wrapped) put("(");
    expr(q, key.expression, key.mysqlExpressionKey ? ExpressionRoot::MySqlIndexKey : ExpressionRoot::Default);
    if (wrapped) put(")");
  }
  void tiDbIndexPredicate(const ModelStatement &q, ExprId predicate) {
    if (dialect != Dialect::TiDB || program.sourceDialect != Dialect::TiDB ||
        !hasFeatureGrammar(program.sourceProfile(), SqlFeature::TiDbPartialIndex))
      fail("TiDB partial indexes require an explicit target index mapping");
    if (!tiDbIndexPredicateParts(predicate, [&](ExprId id) -> const ModelExpression & { return expression(q, id); }))
      fail("invalid TiDB partial index predicate", DiagnosticCode::InvalidQueryShape);
    const auto &value = expression(q, predicate);
    put(" WHERE ");
    expr(q, value.operands.front());
    put(" ");
    put(value.value);
    if (value.kind == ExprKind::Binary) {
      put(" ");
      expr(q, value.operands.back());
    }
  }
  void tiDbIndexComment(const std::string &comment) {
    if (dialect != Dialect::TiDB || program.sourceDialect != Dialect::TiDB)
      fail("TiDB index comments require an explicit target index mapping");
    put(" COMMENT ");
    literal(comment);
  }
  void tableIndex(const ModelStatement &q, const BasicTableIndex<std::string> &definition, bool guard = false) {
    if (definition.mysqlSpecialIndex) mysqlSpecialIndexPrefix(*definition.mysqlSpecialIndex);
    put(definition.unique?"UNIQUE KEY":"KEY");
    if (guard) put(" IF NOT EXISTS");
    if (definition.name) {
      put(" ");
      identifier(*definition.name);
    }
    put(" (");
    if (definition.keys.empty()) fail("table index has no keys",DiagnosticCode::InvalidQueryShape);
    separated(definition.keys,[&](const auto &part) {
      indexExpression(q, part);
      if (part.prefixLength) {
        put("(");
        expr(q,part.prefixLength);
        put(")");
      }
      if (part.descending) put(" DESC");
    });
    put(")");
    if (definition.method!=TableIndexMethod::Default)
      put(definition.method==TableIndexMethod::Btree?" USING BTREE":" USING HASH");
    if (definition.mysqlSpecialIndex) mysqlIndexParser(*definition.mysqlSpecialIndex);
    if (definition.comment) tiDbIndexComment(*definition.comment);
    if (definition.predicate) tiDbIndexPredicate(q, definition.predicate);
    if (definition.visibility) mysqlIndexVisibility(*definition.visibility);
  }
  [[noreturn]] void
  fail(std::string message,
       DiagnosticCode code = DiagnosticCode::UnsupportedSyntax) const {
    throw PrintFailure{code, std::move(message)};
  }
  void poll() {
    if (options.shouldStop && options.shouldStop())
      fail("SQL generation stopped", DiagnosticCode::Stopped);
  }
  void tick() {
    if (++visits > options.maxVisits)
      fail("SQL generation visit limit exceeded",
           DiagnosticCode::ResourceLimit);
    if ((visits & 255u) == 0)
      poll();
  }
  void put(std::string_view text) {
    if (text.size() > options.maxBytes - sql.size())
      fail("generated SQL byte limit exceeded", DiagnosticCode::ResourceLimit);
    sql.append(text.data(), text.size());
    if (sql.size() - lastPoll >= 4096) {
      lastPoll = sql.size();
      poll();
    }
  }
  std::string quotedIdentifier(const std::string &name) const {
    if (name.empty() || name.find('\0') != std::string::npos)
      fail("invalid empty/NUL identifier", DiagnosticCode::InvalidQueryShape);
    if (name.size() > options.maxBytes)
      fail("identifier exceeds output budget", DiagnosticCode::ResourceLimit);
    const char open = mysql() ? '`' : mssql() ? '[' : '"';
    const char close = mssql() ? ']' : open;
    std::string out(1, open);
    for (char ch : name) {
      if (ch == close)
        out.push_back(close);
      out.push_back(ch);
    }
    out.push_back(close);
    return out;
  }
  void identifier(const std::string &name) { put(quotedIdentifier(name)); }
  void parameter(std::string_view value, bool userVariable = false) {
    if (userVariable && isCanonicalMySqlUserVariable(value)) {
      put(value);
      return;
    }
    if (value.empty() || std::string_view("?@:$").find(value.front())==std::string_view::npos)
      fail("invalid parameter prefix",DiagnosticCode::InvalidQueryShape);
    for (std::size_t i=1;i<value.size();++i) {
      const auto ch=static_cast<unsigned char>(value[i]);
      if (!((ch>='a' && ch<='z') || (ch>='A' && ch<='Z') ||
            (ch>='0' && ch<='9') || ch=='_' || ch=='$' || ch>=128 ||
            (mssql() && value.front() == '@' && (ch == '#' || ch == '@')) ||
            (userVariable && ((i==1 && ch=='@') || (value[1]=='@' && ch=='.')))))
        fail("invalid parameter spelling",DiagnosticCode::InvalidQueryShape);
    }
    put(value);
  }
  void sqlServerAssignmentHead(const ModelSqlServerScalarAssignment &assignment) {
    if (!mssql() || dialect != program.sourceDialect)
      fail("scalar assignments require Transact-SQL batch semantics");
    const auto operation = sqlServerScalarOperatorName(assignment.operation);
    if (operation.empty()) fail("unrecognized Transact-SQL assignment operator");
    if (const auto local = assignment.localSymbol) {
      if (local >= options.localNames.size() || options.localNames[local].name.empty())
        fail("unresolved SQL Server routine assignment target");
      parameter("@" + options.localNames[local].name);
    } else {
      parameter(assignment.variable.name);
    }
    if (assignment.operation == SqlServerScalarOperator::XmlModify) put(".modify(");
    else put(" " + std::string(operation) + " ");
  }
  void name(const std::vector<std::string> &parts, bool allowOmittedSchema = false) {
    if (parts.empty())
      fail("missing qualified name", DiagnosticCode::InvalidQueryShape);
    for (std::size_t i = 0; i < parts.size(); ++i) {
      if (i)
        put(".");
      if (allowOmittedSchema && i == 1 && parts.size() == 3 && parts[i].empty()) continue;
      identifier(parts[i]);
    }
  }
  std::string collationName(const std::vector<std::string> &parts) const {
    if (parts.empty() || parts.size() > ((pg() || oracle()) ? 2u : 1u))
      fail("invalid collation name", DiagnosticCode::InvalidQueryShape);
    if (mssql()) {
      const auto &n = parts.front();
      if (n.empty() || (n.front() >= '0' && n.front() <= '9') ||
          n.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_") != std::string::npos)
        fail("SQL Server COLLATE requires an unquoted collation name");
      return n;
    }
    std::string result;
    for (const auto &part : parts) {
      if (!result.empty()) result += '.';
      result += quotedIdentifier(part);
    }
    return result;
  }
  bool numeric(std::string_view value) const {
    std::size_t i = mssql() && !value.empty() && value.front() == '-' ? 1 : 0, digits = 0;
    while (i < value.size() && value[i] >= '0' && value[i] <= '9') {
      ++i;
      ++digits;
    }
    if (i < value.size() && value[i] == '.') {
      ++i;
      while (i < value.size() && value[i] >= '0' && value[i] <= '9') {
        ++i;
        ++digits;
      }
    }
    if (!digits)
      return false;
    if (i < value.size() && (value[i] == 'e' || value[i] == 'E')) {
      ++i;
      if (i < value.size() && (value[i] == '+' || value[i] == '-'))
        ++i;
      std::size_t start = i;
      while (i < value.size() && value[i] >= '0' && value[i] <= '9')
        ++i;
      if (i == start)
        return false;
    }
    return i == value.size();
  }
  bool signedNumeric(std::string_view value) const {
    if (!value.empty() && (value.front() == '+' || value.front() == '-')) value.remove_prefix(1);
    return numeric(value);
  }
  void literal(const std::string &value, bool unicode = false) {
    const bool postgresEscapeString = pg() && value.find('\\') != std::string::npos;
    if (unicode) {
      if (!mssql())
        fail("Unicode literal prefix is SQL Server-specific");
      put("N");
    } else if (postgresEscapeString) put("E");
    put("'");
    for (char ch : value) {
      if (ch == '\0') {
        if (!mysql() || program.mysqlNoBackslashEscapes)
          fail("NUL literal needs a dialect-specific encoder");
        put("\\0");
      } else if (ch == '\\' && (postgresEscapeString || (mysql() && !program.mysqlNoBackslashEscapes)))
        put("\\\\");
      else {
        if (ch == '\'')
          put("'");
        put(std::string(1, ch));
      }
    }
    put("'");
  }
  void mySqlLiteralPrefix(std::string_view spelling, bool binaryLiteral) {
    if (spelling.empty()) return;
    if (!mysql() || program.sourceDialect != dialect || mySqlLiteralCharacterSet(spelling).empty() ||
        (binaryLiteral && spelling == "N"))
      fail("character-set introducer requires its native MySQL dialect");
    put(std::string(spelling));
    if (binaryLiteral) put(" ");
  }
  void firebirdLiteralPrefix(const std::shared_ptr<const FirebirdLiteralCharset> &charset) {
    if (!charset) return;
    if (!firebird() || program.sourceDialect != dialect || !validFirebirdCharsetName(charset->name))
      fail("Firebird character-set introducer requires its native dialect");
    put("_");
    put(charset->name);
    put(" ");
  }
  template <class T, class Emit>
  void separated(const std::vector<T> &values, Emit emit) {
    for (std::size_t i = 0; i < values.size(); ++i) {
      if (i)
        put(", ");
      emit(values[i]);
    }
  }
  const ModelStatement &query(QueryId id) const {
    if (!id || id > program.queries.size())
      fail("invalid query reference", DiagnosticCode::InvalidQueryShape);
    return program.queries[id - 1];
  }
  const ModelExpression &expression(const ModelStatement &q, ExprId id) const {
    if (!id || id >= q.expressions.size())
      fail("invalid expression reference", DiagnosticCode::InvalidQueryShape);
    return q.expressions[id];
  }
  bool operatorAllowed(const std::string &op) const {
    static const std::unordered_set<std::string> operators = {
        "+", "-",  "*",  "/",   "%",  "=",    "<>",   "<",
        ">", "<=", ">=", "AND", "OR", "LIKE", "ILIKE"};
    if (op == "DIV") return mysql();
    if (op == "//") return targetExtension == SqlExtension::DuckDb && program.sourceExtension == targetExtension;
    if (op == "XOR") return mysql();
    if (op == "REGEXP" || op == "NOT REGEXP")
      return mysql() && program.sourceDialect==dialect;
    if (op == "GLOB" || op == "NOT GLOB")
      return sqlite() && program.sourceDialect==dialect;
    if (op == "NOT ILIKE") return pg();
    if (postgresRegexMatchOperator(op) || postgresSimilarMatchOperator(op))
      return pg() && usesCoreSqlGrammar(program.sourceProfile().extension) &&
             program.sourceDialect == dialect;
    if (op == "IS DISTINCT FROM" || op == "IS NOT DISTINCT FROM") return pg() || sqlite() || mssql() || firebird() || trino();
    return operators.count(op);
  }
  static int portableBinaryPriority(std::string_view op) {
    if (op == "OR") return 1;
    if (op == "AND") return 2;
    if (op == "=" || op == "<>" || op == "<" || op == ">" ||
        op == "<=" || op == ">=") return 3;
    if (op == "+" || op == "-") return 4;
    if (op == "*" || op == "/" || op == "//" || op == "%" || op == "DIV") return 5;
    return 0;
  }
  void expressionQuery(QueryId id) {
    if (!subqueries) {
      statement(id);
      return;
    }
    const auto rendered=subqueries(id);
    if (!rendered || rendered->empty())
      fail("expression subquery has no accepted relational input",DiagnosticCode::InvalidQueryShape);
    put(*rendered);
  }
  struct ExpressionAction {
    ExprId id = 0;
    std::string text;
    QueryId query = 0;
    ExprId cast = 0;
    bool noOuter = false;
  };
  bool sameWindow(const WindowSpec &a,const WindowSpec &b) const {
    if(a.partitions!=b.partitions || a.ordering.size()!=b.ordering.size() || a.frameUnit!=b.frameUnit ||
       a.between!=b.between || a.start!=b.start || a.end!=b.end || a.exclusion!=b.exclusion) return false;
    for(std::size_t i=0;i<a.ordering.size();++i)
      if(a.ordering[i].descending!=b.ordering[i].descending || a.ordering[i].nulls!=b.ordering[i].nulls ||
         a.ordering[i].explicitAscending!=b.ordering[i].explicitAscending) return false;
    return true;
  }
  bool sourceWindowMatches(const ModelStatement &q,const WindowSpec &resolved,
                           const std::vector<ExprId> &keys,const WindowSource &source,
                           std::size_t definitionLimit) {
    if(source.keys>keys.size() || source.specification.partitions>source.keys ||
       source.specification.ordering.size()>source.keys-source.specification.partitions) return false;
    std::size_t slots=source.specification.partitions+source.specification.ordering.size();
    const auto offset=[](WindowBound b){return b==WindowBound::Preceding || b==WindowBound::Following;};
    if(!source.specification.frameUnit.empty()) {
      if(offset(source.specification.start)) ++slots;
      if(source.specification.between && offset(source.specification.end)) ++slots;
    }
    if(slots!=source.keys) return false;
    if(source.reference.empty()) return !source.bare && source.keys==keys.size() && sameWindow(source.specification,resolved);
    const auto last=q.namedWindows.begin()+std::min(definitionLimit,q.namedWindows.size());
    const auto found=std::find_if(q.namedWindows.begin(),last,[&](const auto &w){return w.name==source.reference;});
    if(found==last) return false;
    if(source.bare)
      return !source.keys && sameWindow(found->specification,resolved) && found->keys==keys;
    if(source.specification.partitions || !found->specification.frameUnit.empty() ||
       (!source.specification.ordering.empty() && !found->specification.ordering.empty()) ||
       found->keys.size()!=keys.size()-source.keys || !std::equal(found->keys.begin(),found->keys.end(),keys.begin())) return false;
    auto merged=found->specification;
    if(!source.specification.ordering.empty()) merged.ordering=source.specification.ordering;
    merged.frameUnit=source.specification.frameUnit;merged.between=source.specification.between;
    merged.start=source.specification.start;merged.end=source.specification.end;merged.exclusion=source.specification.exclusion;
    return sameWindow(merged,resolved);
  }
  std::vector<ExpressionAction> windowSequence(const WindowSpec &spec,
                    const std::vector<ExprId> &keys,const std::string &reference={}) {
        if (spec.frameUnit == "GROUPS" &&
            (mysql() || mssql() || dialect == Dialect::Oracle))
          fail("GROUPS window frames unavailable in target dialect");
        std::vector<ExpressionAction> sequence;
        if(!reference.empty()) sequence.push_back({0,quotedIdentifier(reference)+" "});
        std::size_t index = 0;
        auto expressionItem = [&] {
          tick();
          if (index >= keys.size())
            fail("missing window operand", DiagnosticCode::InvalidQueryShape);
          sequence.push_back({keys[index++], {}});
        };
        if (spec.partitions) {
          sequence.push_back({0, "PARTITION BY "});
          for (std::size_t i = 0; i < spec.partitions; ++i) {
            if (i)
              sequence.push_back({0, ", "});
            expressionItem();
          }
        }
        if (!spec.ordering.empty()) {
          sequence.push_back({0, spec.partitions ? " ORDER BY " : "ORDER BY "});
          for (std::size_t i = 0; i < spec.ordering.size(); ++i) {
            if (i)
              sequence.push_back({0, ", "});
            expressionItem();
            const auto &order = spec.ordering[i];
            if (order.descending)
              sequence.push_back({0, " DESC"});
            if (!order.descending && order.explicitAscending && pg() && program.sourceDialect==Dialect::PostgreSQL)
              sequence.push_back({0, " ASC"});
            if (!order.nulls.empty()) {
              if ((mysql() || mssql()) ||
                  (order.nulls != "FIRST" && order.nulls != "LAST"))
                fail("invalid window null ordering");
              sequence.push_back({0, " NULLS " + order.nulls});
            }
          }
        }
        auto bound = [&](WindowBound kind) {
          switch (kind) {
          case WindowBound::UnboundedPreceding:
            sequence.push_back({0, "UNBOUNDED PRECEDING"});
            break;
          case WindowBound::CurrentRow:
            sequence.push_back({0, "CURRENT ROW"});
            break;
          case WindowBound::UnboundedFollowing:
            sequence.push_back({0, "UNBOUNDED FOLLOWING"});
            break;
          case WindowBound::Preceding:
          case WindowBound::Following:
            expressionItem();
            sequence.push_back({0, kind == WindowBound::Preceding
                                       ? " PRECEDING"
                                       : " FOLLOWING"});
            break;
          default:
            fail("invalid window frame bound",
                 DiagnosticCode::InvalidQueryShape);
          }
        };
        if (!spec.frameUnit.empty()) {
          if (spec.frameUnit != "ROWS" && spec.frameUnit != "RANGE" &&
              spec.frameUnit != "GROUPS")
            fail("invalid window frame unit",
                 DiagnosticCode::InvalidQueryShape);
          sequence.push_back(
              {0, (spec.partitions || !spec.ordering.empty() ? " " : "") +
                      spec.frameUnit + " "});
          if (spec.between)
            sequence.push_back({0, "BETWEEN "});
          bound(spec.start);
          if (spec.between) {
            sequence.push_back({0, " AND "});
            bound(spec.end);
          }
        }
        if(static_cast<unsigned>(spec.exclusion)>static_cast<unsigned>(WindowExclusion::Ties))
          fail("invalid window exclusion",DiagnosticCode::InvalidQueryShape);
        if(spec.exclusion!=WindowExclusion::None) {
          if(spec.frameUnit.empty())fail("window exclusion requires a frame",DiagnosticCode::InvalidQueryShape);
          if(dialect!=Dialect::PostgreSQL && dialect!=Dialect::SQLite)fail("window EXCLUDE is unavailable in target dialect");
          sequence.push_back({0,std::string(" EXCLUDE ")+windowExclusionName(spec.exclusion)});
        }
        if (index != keys.size())
          fail("unexpected window operand", DiagnosticCode::InvalidQueryShape);
        return sequence;
  }
  void namedWindowClause(const ModelStatement &q) {
    if(!pg() || program.sourceDialect!=Dialect::PostgreSQL || q.namedWindows.empty()) return;
    put(" WINDOW ");
    for(std::size_t i=0;i<q.namedWindows.size();++i) {
      tick();if(i) put(", ");const auto &w=q.namedWindows[i];
      identifier(w.name);put(" AS (");
      auto spec=w.specification;auto keys=w.keys;std::string reference;
      if(w.source && !w.source->bare && sourceWindowMatches(q,w.specification,w.keys,*w.source,i)) {
        spec=w.source->specification;reference=w.source->reference;
        keys.erase(keys.begin(),keys.end()-w.source->keys);
      }
      for(const auto &action:windowSequence(spec,keys,reference)) {
        if(action.id) expr(q,action.id);else put(action.text);
      }
      put(")");
    }
  }
  void expr(const ModelStatement &q, ExprId root, ExpressionRoot position = ExpressionRoot::Default) {
    using Action=ExpressionAction;
    const bool mysqlListBound = position == ExpressionRoot::MySqlListBound;
    const bool indexKey = position == ExpressionRoot::MySqlIndexKey;
    std::vector<Action> work{{root, {}, 0, 0,
        mysqlListBound || indexKey || (options.compactExpressions && position == ExpressionRoot::Delimited)}};
    auto text = [&](std::string value) {
      work.push_back({0, std::move(value)});
    };
    auto child = [&](ExprId id) { work.push_back({id, {}}); };
    auto operands = [&](const ModelExpression &e) {
      for (std::size_t i = e.operands.size(); i > 0; --i) {
        child(e.operands[i - 1]);
        if (i > 1)
          text(", ");
      }
    };
    while (!work.empty()) {
      tick();
      auto action = std::move(work.back());
      work.pop_back();
      if (action.query) {
        expressionQuery(action.query);
        continue;
      }
      if (action.cast) {
        const auto &e = expression(q, action.cast);
        if(e.castType) {
          const auto resolved=resolveDeclaredType(*e.castType,dialect,TypeUse::Cast);
          if(!resolved.error.empty())fail(resolved.error,DiagnosticCode::InvalidQueryShape);
          type(*e.castType);continue;
        }
        BasicTypeSpec<std::vector<std::string>> t;
        t.name = e.name;
        t.nameQuoted = e.nameQuoted;
        if (!e.value.empty()) {
          if (e.value.front() != '(' || e.value.back() != ')' ||
              e.value.find_first_not_of("0123456789,()") != std::string::npos)
            fail("unsupported cast type arguments");
          auto args = e.value.substr(1, e.value.size() - 2);
          std::size_t start = 0;
          while (start < args.size()) {
            auto comma = args.find(',', start);
            auto part = args.substr(
                start, comma == std::string::npos ? comma : comma - start);
            if (!numeric(part))
              fail("invalid cast type argument");
            t.arguments.push_back({TokenKind::Number, part});
            if (comma == std::string::npos)
              break;
            start = comma + 1;
          }
        }
        const auto resolved=resolveDeclaredType(t,dialect,TypeUse::Cast);
        if(!resolved.error.empty())fail(resolved.error,DiagnosticCode::InvalidQueryShape);
        type(t);
        continue;
      }
      if (!action.id) {
        put(action.text);
        continue;
      }
      const auto &e = expression(q, action.id);
      if (e.informixLocation) fail("Informix distributed column reference requires native name resolution");
      if (columns && (e.kind == ExprKind::Name || e.outputColumn)) {
        const auto resolved = columns(q.id, action.id);
        if (!resolved)
          fail("expression column has no unique relational slot", DiagnosticCode::InvalidQueryShape);
        name(*resolved);
        continue;
      }
      if (e.localSymbol && e.kind != ExprKind::OracleCursorAttribute &&
          e.kind != ExprKind::OracleRecordField && e.kind != ExprKind::OracleNestedCollectionElement) {
        if (duckDbMacroParameterCount && e.kind == ExprKind::Name &&
            e.localSymbol <= duckDbMacroParameterCount && e.name.size() == 1) {
          identifier(e.name.front());
          continue;
        }
        if(q.package && oracle()) {
          if(e.localSymbol>q.package->declarations.size())
            fail("unbound package state symbol",DiagnosticCode::InvalidQueryShape);
          identifier(q.package->declarations[e.localSymbol-1].name);
          continue;
        }
        if (e.localSymbol >= options.localNames.size())
          fail("unbound procedural symbol in target backend", DiagnosticCode::InvalidQueryShape);
        if (e.oracleCollectionSubscript && (!oracle() || targetExtension != SqlExtension::None ||
                                           e.operands.size() != 1))
          fail("collection subscripts require native Oracle PL/SQL");
        const auto &local = options.localNames[e.localSymbol];
        if (local.positional && pg()) {
          put("$" + std::to_string(local.positional));
          continue;
        }
        if (local.name.empty())
          fail("unbound procedural symbol in target backend", DiagnosticCode::InvalidQueryShape);
        if (mssql()) {
          if (local.name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHI"
                                           "JKLMNOPQRSTUVWXYZ0123456789_") !=
              std::string::npos)
            fail("invalid local variable name");
          put("@");
          put(local.name);
        } else {
          if (firebird() && q.context.firebirdPsql && e.kind == ExprKind::Parameter) put(":");
          const bool damengRow = targetExtension == SqlExtension::Dameng &&
              q.context.damengTrigger != DamengTriggerContext::None && local.name.front() == ':';
          if (damengRow) {
            if (!e.localRecordMember || !damengTriggerAliasToken(std::string_view(local.name).substr(1)))
              fail("invalid Dameng trigger row field", DiagnosticCode::InvalidQueryShape);
            put(local.name);
          } else {
            if (!local.scope.empty()) {
              identifier(local.scope);
              put(".");
            }
            identifier(local.name);
          }
          if (e.localRecordMember) {
            const auto count = std::max<std::size_t>(1, e.localRecordMembers);
            if (count > e.name.size()) fail("invalid procedural record path", DiagnosticCode::InvalidQueryShape);
            for (std::size_t i = e.name.size() - count; i < e.name.size(); ++i) {
              put(".");
              if (e.kind == ExprKind::Star && i + 1 == e.name.size()) put("*");
              else identifier(e.name[i]);
            }
          }
        }
        if (e.oracleCollectionMethod) {
          const auto &method = nativeOracleCollectionMethod(*e.oracleCollectionMethod, false);
          put(".");
          put(method.name);
          if (e.kind == ExprKind::Call) {
            put("(");
            text(")");
            operands(e);
          }
        } else if (e.oracleCollectionSubscript) {
          put("(");
          text(")");
          child(e.operands.front());
        }
        continue;
      }
      if (e.oracleMacroExpansion && (!oracle() || program.sourceExtension != targetExtension))
        fail("Oracle SQL macro expansion requires its native dialect");
      if ((e.oracleAssociativeConstructor || e.kind == ExprKind::OracleAssociativeChoice ||
           e.oracleAssociativeIteration || e.kind == ExprKind::OracleIteratorQuery ||
           e.kind == ExprKind::OracleIteratorDynamicQuery || e.oracleIteratorCursor || e.oracleIteratorSymbol) &&
          (!oracle() || program.sourceDialect != Dialect::Oracle ||
           program.sourceExtension != SqlExtension::None || targetExtension != SqlExtension::None))
        fail("associative-array qualified expressions require native Oracle PL/SQL");
      switch (e.kind) {
      case ExprKind::Db2SpecialRegister: {
        const auto *reg = db2SpecialRegister(e.value);
        if (!db2() || program.sourceDialect != dialect || !reg)
          fail("Db2 special registers require the source session semantics");
        put(reg->name);
        if (!e.operands.empty()) {
          const auto &precision = q.expressions.at(e.operands.front());
          if (reg->type != TypeFamily::Timestamp || e.operands.size() != 1 ||
              precision.kind != ExprKind::Number || precision.value.empty() || precision.value.size() > 2 ||
              precision.value.find_first_not_of("0123456789") != std::string::npos ||
              std::stoi(precision.value) > 12)
            fail("invalid Db2 CURRENT TIMESTAMP precision", DiagnosticCode::InvalidQueryShape);
          put("(");
          put(precision.value);
          put(")");
        }
        break;
      }
      case ExprKind::MergeAction:
        if (pg() && program.sourceDialect == dialect && e.value == "MERGE_ACTION")
          put("MERGE_ACTION()");
        else if (mssql() && q.kind == StatementKind::Merge && e.value.empty())
          put("$action");
        else fail("MERGE action expression requires its native output clause", DiagnosticCode::InvalidQueryShape);
        break;
      case ExprKind::Name:
        if (e.exasolLocalAlias) {
          if (dialect != Dialect::Exasol || program.sourceDialect != dialect || e.name.size() != 1)
            fail("Exasol LOCAL alias references require their query scope");
          put("LOCAL.");
          identifier(e.name.front());
          break;
        }
        if (e.trinoRowColumnParts && (!trino() || program.sourceDialect != dialect))
          fail("Trino ROW field access requires a compatible row type");
        if (e.redshiftSuperColumnParts && targetExtension != SqlExtension::Redshift)
          fail("Redshift SUPER attribute navigation requires the source dialect");
        if (e.redshiftSuperColumnParts && q.context.redshiftSuperSettings &&
            q.context.redshiftSuperSettings->caseSensitiveAttributes)
          fail("case-sensitive Redshift SUPER paths require the original attribute spelling");
        if (e.duckDbLambdaSymbol && (!pg() || program.sourceDialect != dialect))
          fail("DuckDB lambda bindings require the native lexical scope");
        if (!oracle() && program.sourceDialect == Dialect::Oracle && e.name.size() == 3) {
          const std::vector<std::string> qualifier{e.name[0], e.name[1]};
          const auto &scope = e.binding ? query(e.binding->scope) : q;
          const auto target = std::find_if(scope.tables.begin(), scope.tables.end(), [&](const auto &table) {
            return !table.alias.empty() && oracleSchemaQualifiedRelation(table, qualifier);
          });
          if (target != scope.tables.end()) {
            name({target->alias, e.name.back()});
            break;
          }
        }
        name(e.name);
        break;
      case ExprKind::DuckDbLambda:
        if (!pg() || program.sourceDialect != dialect || !e.duckDbLambda || e.duckDbLambda->empty() ||
            e.operands.size() != 1)
          fail("DuckDB lambdas require the native higher-order expression grammar");
        put("LAMBDA ");
        separated(*e.duckDbLambda, [&](const auto &parameter) { identifier(parameter.name); });
        put(": ");
        child(e.operands.front());
        break;
      case ExprKind::PostgresMultiUnnest:
        if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) ||
            e.operands.size() < 2 || e.operands.size() > 64)
          fail("multiple-array UNNEST requires PostgreSQL row zip semantics");
        put("UNNEST(");
        text(")");
        operands(e);
        break;
      case ExprKind::PostgresSubstring: {
        const bool range = e.value == "FROM FOR" || e.value == "SIMILAR";
        if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) ||
            (!range && e.value != "FROM" && e.value != "FOR") || e.operands.size() != (range ? 3 : 2))
          fail("keyword SUBSTRING requires PostgreSQL substring overloads");
        put("SUBSTRING(");
        text(")");
        if (range) {
          child(e.operands[2]);
          text(e.value == "SIMILAR" ? " ESCAPE " : " FOR ");
        }
        child(e.operands[1]);
        text(e.value == "FOR" ? " FOR " : e.value == "SIMILAR" ? " SIMILAR " : " FROM ");
        child(e.operands[0]);
        break;
      }
      case ExprKind::SqlTrim:
        if (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::StandardTrim) ||
            program.sourceExtension != targetExtension ||
            e.operands.empty() || e.operands.size() > 2 ||
            (e.value != "BOTH" && e.value != "LEADING" && e.value != "TRAILING"))
          fail("TRIM requires an emitter for the selected dialect and trim semantics");
        put("TRIM(");
        text(")");
        child(e.operands.front());
        if (e.operands.size() == 2) {
          if (!mssql() || e.value != "BOTH") put(e.value + " ");
          text(" FROM ");
          child(e.operands.back());
        } else if (e.value != "BOTH") {
          put(e.value + (mssql() ? " ' ' FROM " : " FROM "));
        }
        break;
      case ExprKind::Star:
        if (!e.name.empty()) {
          if (e.name.back() != "*")
            fail("invalid wildcard name", DiagnosticCode::InvalidQueryShape);
          if (e.name.size() > 1) {
            name({e.name.begin(), e.name.end() - 1});
            put(".");
          }
        }
        put("*");
        break;
      case ExprKind::Number:
        if (!numeric(e.value) && !(firebird() && firebirdHexInteger(e.value)))
          fail("invalid numeric literal", DiagnosticCode::InvalidQueryShape);
        put(e.value);
        break;
      case ExprKind::BinaryLiteral:
        if (mysql() && program.sourceDialect == dialect && mySqlBinaryLiteral(e.value)) {
          mySqlLiteralPrefix(e.mySqlLiteralIntroducer, true);
          put(e.value);
          break;
        }
        if ((sqlite() || trino() || firebird()) && program.sourceDialect == dialect && e.value.size() % 2 == 0 &&
            e.value.find_first_not_of("0123456789ABCDEFabcdef") == std::string::npos) {
          firebirdLiteralPrefix(e.firebirdLiteralCharset);
          put("X'");
          put(e.value);
          put("'");
          break;
        }
        if (!mssql() || program.sourceDialect != dialect ||
            e.value.find_first_not_of("0123456789ABCDEFabcdef") != std::string::npos)
          fail("binary literal requires its source encoding and dialect");
        put("0x");
        put(e.value);
        break;
      case ExprKind::Interval: {
        if (!e.interval || ((program.sourceDialect == Dialect::Trino || trino()) && program.sourceDialect != dialect) ||
            (!mysql() && !oracle() && !h2() && !trino() && dialect != Dialect::PostgreSQL && dialect != Dialect::HsqlDb))
          fail("invalid interval expression",DiagnosticCode::InvalidQueryShape);
        const auto &s=*e.interval;
        if(const auto error=validateIntervalSpec(s,dialect);!error.empty())fail(error,DiagnosticCode::InvalidQueryShape);
        if ((program.sourceDialect == Dialect::HsqlDb || dialect == Dialect::HsqlDb) &&
            program.sourceDialect != dialect) fail("HyperSQL interval arithmetic uses native semantics");
        const bool hsql = dialect == Dialect::HsqlDb;
        if (trino() && (s.leadingPrecision || s.fractionalPrecision) &&
            !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::TrinoIntervalPrecision))
          fail("Trino interval precision requires release 484 or newer", DiagnosticCode::UnsupportedVersion);
        put("INTERVAL ");
        if(mysql()) {
          if(e.operands.size()!=1 || s.mysqlUnit==IntervalUnit::None || !*intervalUnitName(s.mysqlUnit))fail("invalid MySQL interval shape");
          text(std::string(" ")+intervalUnitName(s.mysqlUnit));child(e.operands[0]);
        } else {
          if(!e.operands.empty() || s.mysqlUnit!=IntervalUnit::None)fail("invalid interval literal shape");
          if(s.prefixPrecision) {if(oracle() || h2() || !s.fractionalPrecision)fail("invalid interval prefix precision");put("("+std::to_string(*s.fractionalPrecision)+") ");}
          literal(e.value,false);
          if(s.leading!=IntervalField::None) {
            put(std::string(" ")+intervalFieldName(s.leading));
            if((oracle() || h2() || trino() || hsql) && s.leadingPrecision) {
              put("("+std::to_string(*s.leadingPrecision));
              if(s.leading==IntervalField::Second && s.fractionalPrecision)put(","+std::to_string(*s.fractionalPrecision));
              put(")");
            }
            if(s.trailing!=IntervalField::None)put(std::string(" TO ")+intervalFieldName(s.trailing));
            if(s.fractionalPrecision && !s.prefixPrecision && (!(oracle() || h2() || trino() || hsql) || s.leading!=IntervalField::Second))
              put("("+std::to_string(*s.fractionalPrecision)+")");
          }
        }
        break;
      }
      case ExprKind::Extract:
        if(e.operands.size()!=1 || mssql() || sqlite())fail("invalid EXTRACT target shape");
        // Parser supplied a dialect-validated field; reject malformed external IR.
        if(!validExtractField(e.value,dialect))fail("invalid EXTRACT field");
        put("EXTRACT("+e.value+" FROM ");text(")");child(e.operands[0]);
        break;
      case ExprKind::TypedLiteral:
        if(!e.castType || mssql() || dialect==Dialect::SQLite)
          fail("typed literal has no valid target type",DiagnosticCode::InvalidQueryShape);
        type(*e.castType);put(" ");literal(e.value,false);
        break;
      case ExprKind::String:
        mySqlLiteralPrefix(e.mySqlLiteralIntroducer, false);
        firebirdLiteralPrefix(e.firebirdLiteralCharset);
        literal(e.value, e.unicodeString);
        break;
      case ExprKind::Null:
        put("NULL");
        break;
      case ExprKind::Default:
        put("DEFAULT");
        break;
      case ExprKind::Boolean:
        if ((oracle() && q.context.environment == SemanticEnvironment::Sql) ||
            mssql() || (e.value != "TRUE" && e.value != "FALSE"))
          fail("boolean literal needs target version/type support");
        put(e.value);
        break;
      case ExprKind::Variable:
        if (mssql() && program.sourceDialect == dialect && e.value.rfind("@@", 0) == 0 &&
            e.value.size() > 2 && e.value.find_first_not_of(
                "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_$", 2) == std::string::npos) {
          put(e.value);
          break;
        }
        if (!mysql() || e.value.empty() || e.value[0] != '@')
          fail("unsupported user variable");
        [[fallthrough]];
      case ExprKind::Parameter:
        parameter(e.value,e.kind==ExprKind::Variable);
        break;
      case ExprKind::MySqlUserVariableAssignment: {
        if (dialect != Dialect::MySQL || program.sourceDialect != dialect || targetExtension != SqlExtension::None ||
            e.operands.size() != 1 || !isCanonicalMySqlUserVariable(e.value))
          fail("user variable assignments require native MySQL expression semantics");
        const bool wrapped = action.id != root;
        if (wrapped) put("(");
        put(e.value);
        put(" := ");
        if (wrapped) text(")");
        child(e.operands.front());
        break;
      }
      case ExprKind::OracleCursorAttribute: {
        const bool bulk = oracleBulkCursorAttribute(e.value);
        const bool indexed = bulk && e.value != "BULK_EXCEPTIONS.COUNT";
        if (!oracle() || program.sourceDialect != dialect ||
            q.context.environment == SemanticEnvironment::Sql ||
            e.name.size() != 1 || e.operands.size() != (indexed ? 1u : 0u) ||
            (bulk ? e.name.front() != "SQL" || targetExtension != SqlExtension::None
                  : !isOracleCursorAttribute(e.value)))
          fail("cursor attributes require the source Oracle PL/SQL context");
        if (e.localSymbol) {
          if (e.localSymbol >= options.localNames.size())
            fail("Oracle cursor variable is missing its local binding");
          const auto &local = options.localNames[e.localSymbol];
          identifier(local.name);
        } else if (e.name.front() == "SQL") put("SQL");
        else name(e.name);
        if (indexed) {
          const auto dot = e.value.find('.');
          put("%" + e.value.substr(0, dot) + "(");
          text(dot == std::string::npos ? ")" : ")" + e.value.substr(dot));
          child(e.operands.front());
        } else {
          put("%" + e.value);
        }
        break;
      }
      case ExprKind::OracleReturningColumn:
        if (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::OracleReturningRowVersion) ||
            program.sourceDialect != dialect || program.sourceExtension != targetExtension)
          fail("explicit Oracle OLD and NEW values require the native RETURNING clause");
        if (e.operands.size() != 1 || expression(q, e.operands.front()).kind != ExprKind::Name ||
            (e.value != "OLD" && e.value != "NEW"))
          fail("invalid Oracle RETURNING row version", DiagnosticCode::InvalidQueryShape);
        put(e.value + " ");
        child(e.operands.front());
        break;
      case ExprKind::OracleRecordField:
      case ExprKind::OracleNestedCollectionElement:
        if (!oracle() || program.sourceDialect != dialect || program.sourceExtension != SqlExtension::None ||
            targetExtension != SqlExtension::None || (!e.localSymbol && !e.oracleSubscriptReceiver && !e.localRecord))
          fail("collection and record access requires native Oracle PL/SQL");
        if (e.kind == ExprKind::OracleRecordField) {
          if (e.name.size() != 1 || e.operands.size() != 1) fail("invalid PL/SQL record field");
          text("." + quotedIdentifier(e.name.front()));
        } else {
          if (!e.oracleCollectionSubscript || e.operands.size() != 2) fail("invalid PL/SQL collection index");
          text(")");
          child(e.operands.back());
          text("(");
        }
        child(e.operands.front());
        break;
      case ExprKind::MariaDbTriggerPredicate: {
        bool matched = false;
        if (dialect == Dialect::MariaDB && program.sourceDialect == Dialect::MariaDB &&
            q.context.mySqlTriggerRows && e.operands.empty()) {
          const auto events = q.context.mySqlTriggerRows->events;
          for (const auto event : {TriggerEvent::Insert, TriggerEvent::Update, TriggerEvent::Delete})
            matched |= (events & triggerEventBit(event)) && e.value == mariaDbTriggerPredicateName(event);
        }
        if (!matched) fail("trigger event predicates require their native MariaDB trigger context");
        put(e.value);
        break;
      }
      case ExprKind::OracleExceptionStatus:
        if (!oracle() || program.sourceDialect != dialect || targetExtension != SqlExtension::None ||
            q.context.environment == SemanticEnvironment::Sql ||
            oracleExceptionStatusName(e.name) != e.value || e.value.empty() ||
            e.operands.size() > (e.value == "SQLCODE" ? 0u : 1u))
          fail("exception status access requires native Oracle PL/SQL");
        for (std::size_t i = 0; i < e.name.size(); ++i) {
          if (i) put(".");
          put(e.name[i]);
        }
        if (!e.operands.empty()) {
          put("(");
          text(")");
          child(e.operands.front());
        }
        break;
      case ExprKind::HierarchyValue:
        if (!oracle() || program.sourceDialect != dialect || !q.hierarchy ||
            !q.hierarchy->connectBy || !e.operands.empty() ||
            (e.value != "LEVEL" && e.value != "CONNECT_BY_ISLEAF" &&
             (e.value != "CONNECT_BY_ISCYCLE" || !q.hierarchy->noCycle)))
          fail("invalid Oracle hierarchical pseudocolumn", DiagnosticCode::InvalidQueryShape);
        put(e.value);
        break;
      case ExprKind::OracleSequenceValue:
        if (!oracle() || program.sourceDialect != dialect || program.sourceExtension != SqlExtension::None ||
            e.name.empty() || e.name.size() > 2 || !isOracleSequenceMember(e.value) || !e.operands.empty())
          fail("Oracle sequence values require the native sequence and session semantics");
        name(e.name);
        put("." + e.value);
        if (e.oracleSequenceDatabaseLink) {
          put("@");
          name(*e.oracleSequenceDatabaseLink);
        }
        break;
      case ExprKind::SequenceValue: {
        if (dialect != Dialect::MariaDB || program.sourceDialect != dialect || e.name.empty() || e.name.size() > 2)
          fail("sequence evaluation requires native MariaDB statement and session semantics");
        const bool keyword = e.value == "NEXT VALUE FOR" || e.value == "PREVIOUS VALUE FOR";
        if (e.value == "SETVAL" ? e.operands.empty() || e.operands.size() > 2 :
            (!keyword && e.value != "NEXTVAL" && e.value != "LASTVAL") || !e.operands.empty())
          fail("invalid MariaDB sequence operation", DiagnosticCode::InvalidQueryShape);
        put(e.value + (keyword ? " " : "("));
        name(e.name);
        if (!keyword) {
          for (std::size_t i = 0; i < e.operands.size(); ++i) {
            put(", ");
            const auto *argument = &expression(q, e.operands[i]);
            if (i == 0 && argument->kind == ExprKind::Unary && argument->operands.size() == 1 &&
                (argument->value == "+" || argument->value == "-")) {
              put(argument->value);
              argument = &expression(q, argument->operands.front());
            }
            if ((argument->kind == ExprKind::Number && !argument->value.empty() &&
                 argument->value.find_first_not_of("0123456789") == std::string::npos) ||
                (i == 1 && argument->kind == ExprKind::Boolean &&
                 (argument->value == "TRUE" || argument->value == "FALSE")))
              put(argument->value);
            else
              fail("SETVAL requires native integer or flag literals", DiagnosticCode::InvalidQueryShape);
          }
          put(")");
        }
        break;
      }
      case ExprKind::Unary:
        if (e.operands.size() != 1 ||
            (e.value != "+" && e.value != "-" && e.value != "NOT" &&
             !(oracle() && program.sourceDialect == dialect && q.hierarchy &&
               q.hierarchy->connectBy && (e.value == "PRIOR" || e.value == "CONNECT_BY_ROOT"))))
          fail("invalid unary expression", DiagnosticCode::InvalidQueryShape);
        if ((!mysqlListBound && !indexKey) || !action.noOuter) {
          put("(");
          text(")");
        }
        put(e.value);
        put(" ");
        child(e.operands[0]);
        break;
      case ExprKind::LikeEscape: {
        const bool similar = postgresSimilarMatchOperator(e.value);
        if (e.operands.size()!=3 ||
            (!similar && e.value!="LIKE" && e.value!="NOT LIKE" && e.value!="ILIKE" && e.value!="NOT ILIKE"))
          fail("invalid pattern ESCAPE model",DiagnosticCode::InvalidQueryShape);
        if (similar && !operatorAllowed(e.value))
          fail("SIMILAR TO ESCAPE requires native PostgreSQL pattern semantics");
        if (program.sourceDialect!=dialect)
          fail("LIKE/ILIKE ESCAPE requires an explicit target escape and collation policy");
        if ((e.value=="ILIKE" || e.value=="NOT ILIKE") && !pg())
          fail("ILIKE ESCAPE requires PostgreSQL semantics");
        if (const auto &escape=expression(q,e.operands[2]);
            escape.kind==ExprKind::String && escape.value.empty() && !pg() && !oracle() && !mysql())
          fail("target does not support an empty ESCAPE character");
        put("(");
        text(")");
        child(e.operands[2]);
        text(" ESCAPE ");
        child(e.operands[1]);
        text(" " + e.value + " ");
        child(e.operands[0]);
        break;
      }
      case ExprKind::Binary: {
        if (e.operands.size() != 2)
          fail("invalid binary arity", DiagnosticCode::InvalidQueryShape);
        const bool postgresOperators = hasFeatureGrammar(program.sourceProfile(), SqlFeature::PostgresJsonOperators);
        const bool postgresRangeOperator = program.sourceDialect == Dialect::PostgreSQL &&
            usesCoreSqlGrammar(program.sourceExtension) && postgresOverlapOrRangeOperator(e.value);
        const bool postgresNativeOperator = (postgresOperators && bool(postgresJsonOperator(e.value))) ||
            postgresRangeOperator;
        const auto &left = expression(q, e.operands[0]);
        const auto &right = expression(q, e.operands[1]);
        if (!pg() && (postgresNativeOperator || (postgresOperators && e.value == "-" &&
                     postgresNativeType(program.types.get(left.sqlType), "jsonb"))))
          fail("operator " + e.value + " needs explicit PostgreSQL operand and result semantics for conversion");
        if (mysql() && (e.value == "->" || e.value == "->>")) {
          const auto &document = expression(q, e.operands[0]);
          const auto &path = expression(q, e.operands[1]);
          if ((dialect != Dialect::MySQL && dialect != Dialect::TiDB) || program.sourceDialect != dialect ||
              document.kind != ExprKind::Name || path.kind != ExprKind::String || !path.mySqlLiteralIntroducer.empty())
            fail("JSON column-path syntax requires its native dialect and operand types");
          if (!action.noOuter) { put("("); text(")"); }
          child(e.operands[1]);
          text(" " + e.value + " ");
          child(e.operands[0]);
          break;
        }
        if (isMySqlDialect(program.sourceDialect) && (e.value == "->" || e.value == "->>"))
          fail("MySQL JSON column-path operators cannot be mapped to the target JSON path semantics");
        if (e.value == "MEMBER OF") {
          if (!jsonMembershipDialect(dialect) || program.sourceDialect != dialect)
            fail("JSON membership requires its native operand conversion semantics");
          put("(");
          text("))");
          child(e.operands[1]);
          text(" MEMBER OF (");
          child(e.operands[0]);
          break;
        }
        auto op = e.value;
        if (op == "CONCAT") {
          if (dialect != program.sourceDialect && (db2() || program.sourceDialect == Dialect::Db2))
            fail("Db2 concatenation requires explicit mapping of implicit casts and string units");
          if (mysql() && !program.mysqlPipesAsConcat)
            fail("MySQL concat operator requires PIPES_AS_CONCAT");
          op = "||";
        } else if (op == "NULL_SAFE_EQUAL") {
          if (!mysql())
            fail("null-safe equality is MySQL-specific");
          op = "<=>";
        } else if (op == "NOT LIKE") {
        } else if (!postgresNativeOperator && !operatorAllowed(op))
          fail("unsupported operator: " + op);
        if (sqlite()) {
          if (op == "IS DISTINCT FROM") op = "IS NOT";
          else if (op == "IS NOT DISTINCT FROM") op = "IS";
        }
        if (!action.noOuter) {
          put("(");
          text(")");
        }
        const auto binaryPriority = [&](std::string_view value) {
          if (pg() && postgresOperators) {
            if (value == "CONCAT" || postgresJsonOperator(value) || postgresRegexMatchOperator(value) ||
                postgresOverlapOrRangeOperator(value)) return 4;
            const auto portable = portableBinaryPriority(value);
            return portable >= 4 ? portable + 1 : portable;
          }
          if (firebird() && value == "CONCAT") return 6;
          if (mysqlListBound && (value == "DIV" || value == "MOD"))
            return portableBinaryPriority("*");
          return portableBinaryPriority(value);
        };
        const auto priority = options.compactExpressions || mysqlListBound ? binaryPriority(e.value) : 0;
        const bool compactRight = priority && right.kind == ExprKind::Binary &&
                                  binaryPriority(right.value) > priority;
        const bool compactLeft = priority && left.kind == ExprKind::Binary &&
                                 (binaryPriority(left.value) > priority ||
                                  (priority != 3 && binaryPriority(left.value) == priority));
        const bool signedLeft = mysqlListBound && left.kind == ExprKind::Unary &&
                                (left.value == "-" || left.value == "+");
        work.push_back({e.operands[1], {}, 0, 0, compactRight});
        text(" " + op + " ");
        work.push_back(
            {e.operands[0],
             {},
             0,
             0,
             compactLeft || signedLeft || (left.kind == ExprKind::Binary && left.value == e.value &&
                 (e.value == "+" || e.value == "-" || e.value == "*" ||
                  e.value == "/" || e.value == "%" || e.value == "AND" ||
                  e.value == "OR" || e.value == "CONCAT"))});
        break;
      }
      case ExprKind::AggregateFilter: {
        if (!pg() && !sqlite() && !h2())
          fail("FILTER is unavailable in target dialect");
        if (e.operands.size() != 2 ||
            expression(q, e.operands[0]).kind != ExprKind::Call)
          fail("invalid aggregate FILTER model",
               DiagnosticCode::InvalidQueryShape);
        text(")");
        child(e.operands[1]);
        text(" FILTER (WHERE ");
        child(e.operands[0]);
        break;
      }
      case ExprKind::Window: {
        if (!e.window || e.operands.empty())
          fail("invalid window model", DiagnosticCode::InvalidQueryShape);
        if (expression(q, e.operands[0]).kind != ExprKind::Call &&
            expression(q, e.operands[0]).kind != ExprKind::AggregateFilter)
          fail("window requires a function", DiagnosticCode::InvalidQueryShape);
        auto spec=*e.window;
        std::vector<ExprId> keys(e.operands.begin()+1,e.operands.end());
        std::string reference;bool bare=false;
        if(allowNamedWindowReferences && pg() && program.sourceDialect==Dialect::PostgreSQL && e.windowSource &&
           sourceWindowMatches(q,spec,keys,*e.windowSource,q.namedWindows.size())) {
          spec=e.windowSource->specification;reference=e.windowSource->reference;bare=e.windowSource->bare;
          keys.erase(keys.begin(),keys.end()-e.windowSource->keys);
        }
        std::vector<Action> sequence{{e.operands.front(),{}}};
        if (e.windowValuePosition) {
          if (program.sourceDialect != dialect ||
              !hasFeatureGrammar(program.sourceProfile(), SqlFeature::WindowValuePosition) ||
              (e.windowValuePosition->direction == WindowValuePosition::Last && !windowSupportsLastPosition(dialect)))
            fail("target does not have verified NTH_VALUE position semantics");
          const auto position = windowValuePositionName(e.windowValuePosition->direction);
          if (position.empty()) fail("invalid NTH_VALUE position", DiagnosticCode::InvalidQueryShape);
          sequence.push_back({0, " " + std::string(position)});
        }
        if (e.windowNullTreatment) {
          if (program.sourceDialect != dialect ||
              !hasFeatureGrammar(program.sourceProfile(), SqlFeature::WindowNullTreatment) ||
              (e.windowNullTreatment->mode == WindowNullTreatment::Ignore && !windowSupportsIgnoringNulls(dialect)))
            fail("target does not have verified window NULL treatment semantics");
          const auto treatment = windowNullTreatmentName(e.windowNullTreatment->mode);
          if (treatment.empty()) fail("invalid window NULL treatment", DiagnosticCode::InvalidQueryShape);
          sequence.push_back({0, " " + std::string(treatment)});
        }
        if(bare) sequence.push_back({0," OVER "+quotedIdentifier(reference)});
        else {
          sequence.push_back({0," OVER ("});
          auto body=windowSequence(spec,keys,reference);
          sequence.insert(sequence.end(),body.begin(),body.end());
          sequence.push_back({0,")"});
        }
        for(auto it=sequence.rbegin();it!=sequence.rend();++it) work.push_back(std::move(*it));
        break;
      }
      case ExprKind::NamedArgument:
        if (program.sourceDialect != dialect || e.name.size() != 1 || e.operands.size() != 1)
          fail("invalid or non-native named argument", DiagnosticCode::InvalidQueryShape);
        if (mssql() && q.sqlServerExecute && e.value == "=") {
          parameter("@" + e.name.front());
        } else if ((pg() || oracle()) && (e.value == "=>" || (pg() && e.value == ":="))) {
          if (oracle() && e.oracleRecordOthers) put("OTHERS");
          else name(e.name);
        } else {
          fail("invalid or non-native parameter association", DiagnosticCode::InvalidQueryShape);
        }
        put(" ");
        put(e.value);
        put(" ");
        child(e.operands.front());
        break;
      case ExprKind::OracleAssociativeIterator: {
        if (!e.oracleAssociativeIteration || e.operands.empty() || e.oracleAssociativeIteration->controls.empty())
          fail("invalid Oracle associative-array iterator", DiagnosticCode::InvalidQueryShape);
        const auto &iteration = *e.oracleAssociativeIteration;
        const auto iterand = [&](const auto &binding) {
          identifier(binding.name);
          if (binding.writable) put(*binding.writable ? " MUTABLE" : " IMMUTABLE");
          if (binding.declaredType) {
            put(" ");
            const auto &declared = *binding.declaredType;
            if (declared.anchor == TypeAnchor::RowType) {
              const auto cursors = q.context.oracleIteratorCursors;
              const auto cursor = cursors ? std::find_if(cursors->begin(), cursors->end(), [&](const auto &entry) {
                return entry.variable && entry.name == declared.name;
              }) : std::vector<OracleIteratorCursorBinding>::const_iterator{};
              if (cursors && cursor != cursors->end() && cursor->variable < options.localNames.size() &&
                  !options.localNames[cursor->variable].name.empty()) {
                const auto &local = options.localNames[cursor->variable];
                if (!local.scope.empty()) {
                  identifier(local.scope);
                  put(".");
                }
                identifier(local.name);
              } else {
                name(declared.name);
              }
              put("%ROWTYPE");
            } else {
              type(declared);
            }
          }
        };
        put("FOR ");
        iterand(iteration.iterand);
        if (iteration.valueIterand) {
          put(", ");
          iterand(*iteration.valueIterand);
        }
        put(" IN ");
        child(e.operands.back());
        text(" => ");
        if (iteration.index) {
          child(e.operands.at(*iteration.index));
          text(" INDEX ");
        } else if (iteration.association == OracleIteratorAssociation::Sequence) {
          text(" SEQUENCE");
        }
        for (std::size_t i = iteration.controls.size(); i > 0; --i) {
          const auto &control = iteration.controls[i - 1];
          if (control.filter) {
            child(e.operands.at(*control.filter));
            text(" WHEN ");
          }
          if (control.stoppingPredicate) {
            child(e.operands.at(*control.stoppingPredicate));
            text(" WHILE ");
          }
          if (control.step) {
            child(e.operands.at(*control.step));
            text(" BY ");
          }
          if (control.upper) {
            child(e.operands.at(*control.upper));
            text(" .. ");
          }
          child(e.operands.at(control.first));
          switch (control.source) {
          case OracleIteratorSource::Scalar: break;
          case OracleIteratorSource::Values: text("VALUES OF "); break;
          case OracleIteratorSource::Indices: text("INDICES OF "); break;
          case OracleIteratorSource::Pairs: text("PAIRS OF "); break;
          }
          if (control.repeat) text("REPEAT ");
          if (control.reverse) text("REVERSE ");
          if (i > 1) text(", ");
        }
        break;
      }
      case ExprKind::OracleAssociativeChoice:
        if (e.operands.size() != 2)
          fail("invalid Oracle associative array choice", DiagnosticCode::InvalidQueryShape);
        child(e.operands.at(1));
        text(" => ");
        child(e.operands.front());
        break;
      case ExprKind::OutputArgument:
        if (!mssql() || !q.sqlServerExecute || e.operands.size() != 1 ||
            expression(q, e.operands.front()).kind != ExprKind::Parameter)
          fail("invalid EXECUTE OUTPUT argument", DiagnosticCode::InvalidQueryShape);
        text(" OUTPUT");
        child(e.operands.front());
        break;
      case ExprKind::SqlServerTypeMethod: {
        const bool scoped = e.value == "::";
        if (!mssql() || program.sourceDialect != dialect ||
            (scoped ? e.name.size() < 2 : e.name.size() != 1 || e.operands.empty()))
          fail("CLR type methods require native SQL Server emission");
        const auto first = scoped ? 0u : 1u;
        text(")");
        for (auto i = e.operands.size(); i > first; --i) {
          child(e.operands[i - 1]);
          if (i - 1 > first) text(", ");
        }
        if (scoped) {
          name(std::vector<std::string>(e.name.begin(), std::prev(e.name.end())));
          put("::" + quotedIdentifier(e.name.back()) + "(");
        } else if (e.value == "column") {
          text("." + quotedIdentifier(e.name.back()) + "(");
          child(e.operands.front());
        } else {
          put("(");
          text(")." + quotedIdentifier(e.name.back()) + "(");
          child(e.operands.front());
        }
        break;
      }
      case ExprKind::Call: {
        if (e.name.empty())
          fail("call has no name", DiagnosticCode::InvalidQueryShape);
        if (program.sourceExtension != SqlExtension::None && program.sourceExtension != targetExtension &&
            (!e.routineResolved || e.routineSchema == "pg_catalog")) {
          const auto builtin = builtinOperator(program.sourceProfile(), e.name, e.nameQuoted, e.argumentCount());
          if (builtin && builtin->nativeProfile != SqlExtension::None)
            fail(builtin->name + " requires the source product or an explicit function mapping");
        }
        if (e.oracleMacroOperand && e.oracleMacroOperand->kind == OracleMacroOperandKind::ColumnNames) {
          if (!oracle() || program.sourceDialect != Dialect::Oracle || program.sourceExtension != targetExtension ||
              e.operands.empty())
            fail("COLUMNS requires native Oracle SQL macro operand semantics");
          put("COLUMNS(");
          text(")");
          operands(e);
          break;
        }
        if (e.openGaussIncomingValue) {
          if (targetExtension != SqlExtension::OpenGauss || program.sourceExtension != targetExtension ||
              e.operands.size() != 1 || expression(q, e.operands.front()).kind != ExprKind::Name)
            fail("invalid openGauss incoming VALUES column", DiagnosticCode::InvalidQueryShape);
          put("VALUES(");
          text(")");
          // Native VALUES takes an unqualified name even when binding resolved its target relation.
          identifier(expression(q, e.operands.front()).name.back());
          break;
        }
        if (!pg() && program.sourceDialect == Dialect::PostgreSQL &&
            usesCoreSqlGrammar(program.sourceExtension) && (!e.routineResolved || e.routineSchema == "pg_catalog")) {
          const auto op = builtinOperator(program.sourceDialect, e.name, e.nameQuoted, e.argumentCount());
          if (op && (op->name == "RANDOM_NORMAL" || (op->name == "RANDOM" && e.argumentCount() == 2)))
            fail("target cannot preserve PostgreSQL RANDOM distribution and bound types");
        }
        if (e.mySqlFullText) {
          if (program.sourceDialect != dialect || !hasFeatureGrammar(program.sourceProfile(), SqlFeature::MySqlFullTextSearch))
            fail("MATCH AGAINST requires native full-text index and parser semantics");
          if (e.name.size() != 1 || asciiUpper(e.name.front()) != "MATCH" ||
              e.operands.size() < 2 || e.distinct || e.withinGroup || e.window)
            fail("invalid MATCH AGAINST expression", DiagnosticCode::InvalidQueryShape);
          put("MATCH(");
          text(")");
          const auto mode = mySqlFullTextModeName(*e.mySqlFullText);
          if (!mode.empty()) text(" " + std::string(mode));
          child(e.operands.back());
          text(") AGAINST(");
          for (std::size_t i = e.operands.size() - 1; i > 0; --i) {
            if (expression(q, e.operands[i - 1]).kind != ExprKind::Name)
              fail("MATCH requires column references", DiagnosticCode::InvalidQueryShape);
            child(e.operands[i - 1]);
            if (i > 1) text(", ");
          }
          break;
        }
        if (e.mySqlJsonValue) {
          using Response = JsonValueResponse;
          const auto &syntax = *e.mySqlJsonValue;
          const auto expected = 2u + unsigned(syntax.onEmpty == Response::Default) +
                                unsigned(syntax.onError == Response::Default);
          if (dialect != Dialect::MySQL || program.sourceDialect != dialect || e.name.size() != 1 ||
              asciiUpper(e.name.front()) != "JSON_VALUE" || e.operands.size() != expected ||
              expression(q, e.operands[1]).kind != ExprKind::String || e.distinct || e.withinGroup)
            fail("JSON_VALUE needs native MySQL path and fallback semantics");
          if (!syntax.characterSet.empty() &&
              (!e.castType || e.castType->name.size() != 1 || asciiUpper(e.castType->name.front()) != "CHAR"))
            fail("unexpected JSON_VALUE character set", DiagnosticCode::InvalidQueryShape);
          if (!syntax.pathIntroducer.empty() && asciiUpper(syntax.pathIntroducer) != "N" &&
              (syntax.pathIntroducer.front() != '_' || syntax.pathIntroducer.size() == 1 ||
               syntax.pathIntroducer.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_") != std::string::npos))
            fail("invalid JSON_VALUE string introducer", DiagnosticCode::InvalidQueryShape);
          put("JSON_VALUE(");
          text(")");
          std::size_t argument = e.operands.size();
          const auto response = [&](Response mode, std::string event) {
            if (mode == Response::Unspecified) return;
            if (mode == Response::Null) text(" NULL ON " + event);
            else if (mode == Response::Error) text(" ERROR ON " + event);
            else if (mode == Response::Default) {
              const auto id = e.operands[--argument];
              const auto &value = expression(q, id);
              text(" ON " + event);
              if (value.kind == ExprKind::Unary) {
                if ((value.value != "+" && value.value != "-") || value.operands.size() != 1 ||
                    expression(q, value.operands.front()).kind != ExprKind::Number)
                  fail("invalid JSON_VALUE signed default", DiagnosticCode::InvalidQueryShape);
                child(value.operands.front());
                text(value.value);
              } else {
                if (value.kind != ExprKind::String && value.kind != ExprKind::Number &&
                    value.kind != ExprKind::Boolean && value.kind != ExprKind::BinaryLiteral &&
                    value.kind != ExprKind::TypedLiteral)
                  fail("JSON_VALUE default must be a literal", DiagnosticCode::InvalidQueryShape);
                child(id);
              }
              text(" DEFAULT ");
            }
          };
          response(syntax.onError, "ERROR");
          response(syntax.onEmpty, "EMPTY");
          if (e.castType) {
            if (!syntax.characterSet.empty()) text(" CHARACTER SET " + quotedIdentifier(syntax.characterSet));
            work.push_back({0, {}, 0, action.id});
            text(" RETURNING ");
          }
          child(e.operands[1]);
          if (!syntax.pathIntroducer.empty()) text(syntax.pathIntroducer);
          text(", ");
          child(e.operands[0]);
          break;
        }
        if (e.postgresJson) {
          using Function = PostgresJsonFunction;
          using Format = PostgresJsonFormat;
          using Wrapper = PostgresJsonWrapper;
          using Quotes = PostgresJsonQuotes;
          using Response = PostgresJsonResponse;
          const auto &syntax = *e.postgresJson;
          const auto format = [](Format value) {
            return value == Format::Default ? "" :
                   value == Format::Json ? " FORMAT JSON" : " FORMAT JSON ENCODING UTF8";
          };
          const bool emptyDefault = syntax.onEmpty == Response::Default;
          const bool errorDefault = syntax.onError == Response::Default;
          const auto count = 2 + syntax.passing.size();
          const auto *function = syntax.function == Function::Exists ? "JSON_EXISTS" :
                                 syntax.function == Function::Value ? "JSON_VALUE" : "JSON_QUERY";
          if (!pg() || program.sourceDialect != dialect || columns)
            fail("PostgreSQL SQL/JSON requires native JSON path and response semantics");
          if (e.name.size() != 1 || asciiUpper(e.name.front()) != function ||
              e.operands.size() != count + emptyDefault + errorDefault)
            fail("invalid PostgreSQL SQL/JSON expression", DiagnosticCode::InvalidQueryShape);
          put(std::string(function) + "(");
          text(")");
          const auto respond = [&](Response response, const char *event, std::size_t operand) {
            if (response == Response::Unspecified) return;
            text(event);
            switch (response) {
            case Response::Null: text(" NULL"); break;
            case Response::Error: text(" ERROR"); break;
            case Response::Default: child(e.operands[operand]); text(" DEFAULT "); break;
            case Response::True: text(" TRUE"); break;
            case Response::False: text(" FALSE"); break;
            case Response::Unknown: text(" UNKNOWN"); break;
            case Response::EmptyArray: text(" EMPTY ARRAY"); break;
            case Response::EmptyObject: text(" EMPTY OBJECT"); break;
            case Response::Unspecified: break;
            }
          };
          respond(syntax.onError, " ON ERROR", count + emptyDefault);
          respond(syntax.onEmpty, " ON EMPTY", count);
          if (syntax.quotes == Quotes::Keep) text(" KEEP QUOTES");
          if (syntax.quotes == Quotes::Omit) text(" OMIT QUOTES");
          switch (syntax.wrapper) {
          case Wrapper::Default: break;
          case Wrapper::Without: text(" WITHOUT WRAPPER"); break;
          case Wrapper::Conditional: text(" WITH CONDITIONAL WRAPPER"); break;
          case Wrapper::Unconditional: text(" WITH UNCONDITIONAL WRAPPER"); break;
          }
          if (e.castType) {
            if (syntax.outputFormat != Format::Default) text(format(syntax.outputFormat));
            work.push_back({0, {}, 0, action.id});
            text(" RETURNING ");
          }
          for (std::size_t i = syntax.passing.size(); i > 0; --i) {
            const auto &argument = syntax.passing[i - 1];
            text(" AS " + quotedIdentifier(argument.name));
            if (argument.format != Format::Default) text(format(argument.format));
            child(e.operands[i + 1]);
            text(i == 1 ? " PASSING " : ", ");
          }
          child(e.operands[1]);
          text(", ");
          if (syntax.inputFormat != Format::Default) text(format(syntax.inputFormat));
          child(e.operands[0]);
          break;
        }
        if (e.sqlServerFullText) {
          using Target = SqlServerFullTextTarget;
          const auto function = asciiUpper(e.name.front());
          const auto &syntax = *e.sqlServerFullText;
          const bool property = syntax.target == Target::Property;
          if (!mssql() || program.sourceDialect != dialect || columns || e.name.size() != 1 ||
              (function != "CONTAINS" && function != "FREETEXT") || e.distinct || e.withinGroup ||
              e.operands.size() < 2 || e.operands.size() > 3 || property != syntax.property.has_value())
            fail("full-text predicate requires its native SQL Server syntax");
          const auto &target = expression(q, e.operands[0]);
          const auto &search = expression(q, e.operands[1]);
          const auto variable = [](const ModelExpression &argument) {
            return (argument.kind == ExprKind::Parameter || argument.kind == ExprKind::Variable) &&
                   argument.value.size() > 1 && argument.value.front() == '@';
          };
          if (search.kind != ExprKind::String && !variable(search))
            fail("invalid full-text search argument", DiagnosticCode::InvalidQueryShape);
          if ((syntax.target == Target::AllColumns && target.kind != ExprKind::Star) ||
              (syntax.target == Target::Columns && (target.kind != ExprKind::Row || target.operands.empty())) ||
              ((syntax.target == Target::Column || property) && target.kind != ExprKind::Name) ||
              (property && target.name.size() != 1))
            fail("invalid full-text column selection", DiagnosticCode::InvalidQueryShape);
          put(function + "(");
          text(")");
          if (e.operands.size() == 3) {
            const auto &language = expression(q, e.operands[2]);
            if (language.kind != ExprKind::String && !variable(language) &&
                language.kind != ExprKind::BinaryLiteral &&
                (language.kind != ExprKind::Number ||
                 language.value.find_first_not_of("0123456789") != std::string::npos))
              fail("invalid full-text LANGUAGE argument", DiagnosticCode::InvalidQueryShape);
            child(e.operands[2]);
            text(", LANGUAGE ");
          }
          child(e.operands[1]);
          if (property) {
            put("PROPERTY(");
            name(target.name);
            put(", ");
            literal(syntax.property->name, syntax.property->unicodeString);
            put("), ");
          } else {
            text(", ");
            child(e.operands[0]);
          }
          break;
        }
        if (e.duckDbColumns)
          fail("DuckDB COLUMNS needs native column expansion; no equivalent target SQL is guaranteed");
        if (e.jsonConstructor) {
          const auto function = asciiUpper(e.name.back());
          const auto &syntax = *e.jsonConstructor;
          const auto form = sqlServerJsonSyntax(function);
          const bool object = form && form->object;
          const auto count = e.argumentCount();
          if (!mssql() || e.name.size() != 1 || (!e.nameQuoted.empty() && e.nameQuoted[0]) ||
              !form || syntax.aggregate != (form->feature == SqlFeature::SqlServerJsonAggregate) ||
              e.distinct || e.withinGroup || (object && count % 2) ||
              (syntax.aggregate && count != (object ? 2u : 1u)) ||
              (syntax.ordering && (object || !syntax.aggregate || !count || syntax.ordering->empty())))
            fail("invalid SQL Server JSON argument or ordering shape", DiagnosticCode::InvalidQueryShape);
          if (syntax.returningJson && !count && syntax.nullPolicy == JsonNullPolicy::Default)
            fail("empty JSON constructor with RETURNING requires an explicit null policy");
          std::string suffix;
          switch (syntax.nullPolicy) {
          case JsonNullPolicy::Default: break;
          case JsonNullPolicy::NullOnNull: suffix = "NULL ON NULL"; break;
          case JsonNullPolicy::AbsentOnNull: suffix = "ABSENT ON NULL"; break;
          default: fail("invalid JSON constructor null policy", DiagnosticCode::InvalidQueryShape);
          }
          if (syntax.returningJson) {
            if (!suffix.empty()) suffix += " ";
            suffix += "RETURNING JSON";
          }
          put(function + "(");
          text(suffix + ")");
          if (!suffix.empty() && count) text(" ");
          if (syntax.ordering) {
            for (auto index = syntax.ordering->size(); index > 0; --index) {
              const auto &key = syntax.ordering->at(index - 1);
              if (!key.nulls.empty()) fail("SQL Server JSON array ordering has no NULLS FIRST/LAST clause");
              if (key.descending) text(" DESC");
              else if (key.explicitAscending) text(" ASC");
              child(e.operands[count + index - 1]);
              if (index > 1) text(", ");
            }
            text(" ORDER BY ");
          }
          for (std::size_t i = count; i > 0; --i) {
            if (expression(q, e.operands[i - 1]).kind == ExprKind::Star)
              fail("JSON expressions cannot emit wildcard arguments", DiagnosticCode::InvalidQueryShape);
            child(e.operands[i - 1]);
            if (i > 1) text(object && i % 2 == 0 ? ": " : ", ");
          }
          break;
        }
        if (e.value == "KEYWORD") {
          static const std::unordered_set<std::string> keywords = {
              "CURRENT_TIMESTAMP", "CURRENT_DATE",   "CURRENT_TIME",
              "CURRENT_USER",      "SESSION_USER",   "SYSTEM_USER",
              "LOCALTIME",         "LOCALTIMESTAMP", "SYSDATE",
              "SYSTIMESTAMP",      "CURRENT_CATALOG", "CURRENT_ROLE",
              "CURRENT_SCHEMA",    "USER",           "SESSIONTIMEZONE", "DBTIMEZONE", "CURRENT_PATH"};
          auto keyword = e.name[0];
          for (auto &ch : keyword)
            if (ch >= 'a' && ch <= 'z')
              ch -= 32;
          if (program.sourceDialect == Dialect::Firebird && keyword == "RDB$ERROR") {
            if (!firebird() || !q.context.firebirdPsql || e.name.size() != 2 ||
                !firebirdErrorField(e.name.back()) || !e.operands.empty())
              fail("RDB$ERROR requires a valid Firebird PSQL context field");
            put("RDB$ERROR(" + e.name.back() + ")");
            break;
          }
          if (program.sourceDialect == Dialect::Firebird)
            if (const auto *value = firebirdContextVariable(keyword)) {
              if (e.name.size() != 1 || !e.operands.empty() || (value->psqlOnly && !q.context.firebirdPsql) ||
                  (value->relationTriggerOnly && !q.context.firebirdDmlTrigger) ||
                  (!firebird() && keyword != "CURRENT_DATE"))
                fail("Firebird context variable requires its native session or procedural semantics");
              if (firebird()) {
                put(keyword);
                break;
              }
            }
          if (e.name.size() != 1 || !e.operands.empty() ||
              !keywords.count(keyword))
            fail("invalid SQL value keyword",
                 DiagnosticCode::InvalidQueryShape);
          const bool namespaceKeyword = keyword == "CURRENT_CATALOG" || keyword == "CURRENT_SCHEMA";
          if ((program.sourceDialect == Dialect::Trino && (namespaceKeyword || keyword == "CURRENT_PATH")) ||
              (trino() && namespaceKeyword)) {
            if (!trino() || program.sourceDialect != Dialect::Trino)
              fail("Trino session namespace values require their native SQL representation");
            if (namespaceKeyword && !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::TrinoCurrentNamespace))
              fail("current catalog and schema values require Trino 357 or newer", DiagnosticCode::UnsupportedVersion);
          } else if (keyword == "CURRENT_SCHEMA" && program.sourceDialect == Dialect::MonetDb) {
            if (dialect != Dialect::MonetDb)
              fail("MonetDB CURRENT_SCHEMA requires its native session semantics");
          } else if (!pg() && (namespaceKeyword || keyword == "CURRENT_ROLE" || (keyword == "USER" && !mssql())))
            fail("PostgreSQL session value keyword requires an explicit target mapping");
          if ((keyword == "SESSIONTIMEZONE" || keyword == "DBTIMEZONE") && !oracle())
            fail("Oracle time-zone value keyword requires an explicit target mapping");
          put(keyword);
          break;
        }
        for (std::size_t i = 0; i < e.name.size(); ++i) {
          if (i)
            put(".");
          if (i < e.nameQuoted.size() && e.nameQuoted[i])
            identifier(e.name[i]);
          else {
            for (unsigned char ch : e.name[i])
              if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                    (ch >= '0' && ch <= '9') || ch == '_' || ch == '$' ||
                    ch >= 128))
                fail("invalid unquoted function identifier",
                     DiagnosticCode::InvalidQueryShape);
            put(e.name[i]);
          }
        }
        if (e.mysqlGroupConcat) {
          const auto &aggregate = *e.mysqlGroupConcat;
          const auto separator = aggregate.arguments + aggregate.ordering.size();
          const auto limit = separator + std::size_t(aggregate.separator == GroupConcatSeparator::Text);
          const auto limitArguments = aggregate.limitOperandCount();
          if (!mysql() || program.sourceDialect != dialect || e.name.size() != 1 ||
              asciiUpper(e.name.front()) != "GROUP_CONCAT" || !aggregate.arguments ||
              e.operands.size() != limit + limitArguments ||
              (limitArguments && dialect != Dialect::MariaDB))
            fail("invalid or non-native GROUP_CONCAT shape", DiagnosticCode::InvalidQueryShape);
          put(e.distinct ? "(DISTINCT " : "(");
          text(")");
          if (limitArguments == 2) {
            child(e.operands[limit + 1]);
            text(aggregate.limit == GroupConcatLimit::CountOffset ? " OFFSET " : ", ");
          }
          if (limitArguments) {
            child(e.operands[limit]);
            text(" LIMIT ");
          }
          if (aggregate.separator == GroupConcatSeparator::Text) {
            if (expression(q, e.operands[separator]).kind != ExprKind::String)
              fail("GROUP_CONCAT separator must be a string literal", DiagnosticCode::InvalidQueryShape);
            child(e.operands[separator]);
            text(" SEPARATOR ");
          } else if (aggregate.separator == GroupConcatSeparator::Hexadecimal) {
            const auto &hex = aggregate.hexSeparator;
            if ((dialect != Dialect::MySQL && dialect != Dialect::MariaDB) || hex.size() % 2 ||
                hex.find_first_not_of("0123456789ABCDEFabcdef") != std::string::npos)
              fail("invalid hexadecimal GROUP_CONCAT separator", DiagnosticCode::InvalidQueryShape);
            text(" SEPARATOR X'" + hex + "'");
          }
          for (std::size_t i = aggregate.ordering.size(); i > 0; --i) {
            const auto &order = aggregate.ordering[i - 1];
            if (order.descending) text(" DESC");
            else if (order.explicitAscending) text(" ASC");
            if (order.parenthesizedLiteral) text(")");
            child(e.operands[aggregate.arguments + i - 1]);
            if (order.parenthesizedLiteral) text("(");
            if (i > 1) text(", ");
          }
          if (!aggregate.ordering.empty()) text(" ORDER BY ");
          for (std::size_t i = aggregate.arguments; i > 0; --i) {
            child(e.operands[i - 1]);
            if (i > 1) text(", ");
          }
          break;
        }
        if (e.oracleListAgg) {
          const auto &list = *e.oracleListAgg;
          const auto keys = list.arguments + std::size_t(list.indicator);
          if (!oracle() || program.sourceDialect != Dialect::Oracle || e.name.size() != 1 ||
              asciiUpper(e.name.front()) != "LISTAGG" || list.arguments < 1 || list.arguments > 2 ||
              e.operands.size() != keys + list.ordering.size() ||
              (list.overflow != ListAggOverflow::Truncate &&
               (list.indicator || list.count != ListAggOverflowCount::Default)))
            fail("invalid or non-native Oracle LISTAGG shape", DiagnosticCode::InvalidQueryShape);
          put(e.distinct ? "(DISTINCT " : "(");
          text(")");
          for (std::size_t i = list.ordering.size(); i > 0; --i) {
            const auto &order = list.ordering[i - 1];
            std::string suffix = order.descending ? " DESC" : order.explicitAscending ? " ASC" : "";
            if (!order.nulls.empty()) {
              if (order.nulls != "FIRST" && order.nulls != "LAST")
                fail("invalid LISTAGG null ordering", DiagnosticCode::InvalidQueryShape);
              suffix += " NULLS " + order.nulls;
            }
            text(std::move(suffix));
            child(e.operands[keys + i - 1]);
            if (i > 1) text(", ");
          }
          if (!list.ordering.empty()) text(") WITHIN GROUP (ORDER BY ");
          if (list.overflow == ListAggOverflow::Error) text(" ON OVERFLOW ERROR");
          if (list.overflow == ListAggOverflow::Truncate) {
            if (list.count == ListAggOverflowCount::WithCount) text(" WITH COUNT");
            if (list.count == ListAggOverflowCount::WithoutCount) text(" WITHOUT COUNT");
            if (list.indicator) { child(e.operands[list.arguments]); text(" "); }
            text(" ON OVERFLOW TRUNCATE");
          }
          for (std::size_t i = list.arguments; i > 0; --i) {
            child(e.operands[i - 1]);
            if (i > 1) text(", ");
          }
          break;
        }
        if (e.aggregateInputOrder) {
          const auto &aggregate = *e.aggregateInputOrder;
          const bool withinGroup = aggregate.placement == AggregateOrderPlacement::WithinGroup;
          if (program.sourceDialect != dialect || (withinGroup ? !mssql() : !pg()))
            fail("aggregate ORDER BY requires its native input ordering semantics");
          const auto count = aggregate.arguments;
          if (withinGroup && (e.name.size() != 1 || asciiUpper(e.name.front()) != "STRING_AGG" ||
                              count != 2 || e.distinct))
            fail("invalid ordered SQL Server STRING_AGG shape", DiagnosticCode::InvalidQueryShape);
          if (!count || count > e.operands.size() || aggregate.ordering.empty() ||
              aggregate.ordering.size() != e.operands.size() - count || e.withinGroup)
            fail("invalid aggregate ORDER BY shape", DiagnosticCode::InvalidQueryShape);
          put(e.distinct ? "(DISTINCT " : "(");
          text(")");
          for (std::size_t i = aggregate.ordering.size(); i > 0; --i) {
            const auto &order = aggregate.ordering[i - 1];
            std::string direction = order.descending ? " DESC" : order.explicitAscending ? " ASC" : "";
            if (!order.nulls.empty()) {
              if (withinGroup || (order.nulls != "FIRST" && order.nulls != "LAST"))
                fail("invalid aggregate NULL ordering", DiagnosticCode::InvalidQueryShape);
              direction += " NULLS " + order.nulls;
            }
            if (!direction.empty()) text(std::move(direction));
            child(e.operands[count + i - 1]);
            if (i > 1) text(", ");
          }
          text(withinGroup ? ") WITHIN GROUP (ORDER BY " : " ORDER BY ");
          for (std::size_t i = count; i > 0; --i) {
            child(e.operands[i - 1]);
            if (i > 1) text(", ");
          }
          break;
        }
        if (e.withinGroup) {
          const auto op=builtinOperator(dialect,e.name,e.nameQuoted,e.operands.size());
          const bool sqlServer = mssql() && program.sourceDialect == dialect && op &&
              (sqlServerApproxPercentile(op->name) || sqlServerExactPercentile(op->name));
          if (!pg() && !sqlServer) fail("target cannot preserve this ordered-set aggregate");
          if (e.distinct || !op || !op->requiresWithinGroup || e.operands.size()!=op->minArguments)
            fail("invalid ordered-set arguments",DiagnosticCode::InvalidQueryShape);
          const auto &order=*e.withinGroup;
          if (!order.nulls.empty() && (sqlServer || (order.nulls!="FIRST" && order.nulls!="LAST")))
            fail("invalid ordered-set NULL ordering",DiagnosticCode::InvalidQueryShape);
          put("(");
          std::string suffix=order.descending?" DESC":"";
          if (!order.nulls.empty()) suffix+=" NULLS "+order.nulls;
          text(suffix+")");
          child(e.operands.back());
          text(") WITHIN GROUP (ORDER BY ");
          if (e.operands.size()==2) child(e.operands.front());
          break;
        }
        if (mysql() && e.name.size()==1 && (e.nameQuoted.empty() || !e.nameQuoted[0]) &&
            e.distinct && !builtinAcceptsDistinct(dialect,e.name[0]))
          fail("target aggregate does not accept DISTINCT");
        put("(");
        if (e.distinct)
          put("DISTINCT ");
        text(")");
        operands(e);
        break;
      }
      case ExprKind::Collate: {
        if (program.sourceDialect != dialect || (!pg() && !sqlite() && !mysql() && !mssql()))
          fail("COLLATE requires the source dialect and collation rules");
        if (e.operands.size() != 1)
          fail("invalid COLLATE expression", DiagnosticCode::InvalidQueryShape);
        put("(");
        text(" COLLATE " + collationName(e.name) + ")");
        child(e.operands.front());
        break;
      }
      case ExprKind::AtTimeZone: {
        const bool local = e.value == "AT LOCAL";
        const auto feature = e.castType ? SqlFeature::MySqlUtcCast : local ? SqlFeature::AtLocalTimeZone : SqlFeature::AtTimeZone;
        if (program.sourceDialect != dialect || program.sourceExtension != targetExtension ||
            !hasFeatureGrammar({dialect, targetExtension}, feature))
          fail("time zone conversion requires the source dialect and session semantics");
        if (e.castType) {
          const bool interval = e.value == "AT TIME ZONE INTERVAL";
          if (e.operands.size() != 2 || (!interval && e.value != "AT TIME ZONE") ||
              e.castType->name.size() != 1 || asciiUpper(e.castType->name.front()) != "DATETIME" ||
              (!e.castType->nameQuoted.empty() && e.castType->nameQuoted.front()) ||
              e.castType->arrayDimensions || !e.castType->modifiers.empty())
            fail("invalid MySQL UTC CAST shape", DiagnosticCode::InvalidQueryShape);
          const auto &zone = expression(q, e.operands.back());
          if (zone.kind != ExprKind::String || (zone.value != "+00:00" && (interval || zone.value != "UTC")))
            fail("invalid MySQL UTC CAST zone", DiagnosticCode::InvalidQueryShape);
          put("CAST(");
          text(")");
          work.push_back({0, {}, 0, action.id});
          text(" AS ");
          child(e.operands.back());
          text(interval ? " AT TIME ZONE INTERVAL " : " AT TIME ZONE ");
          child(e.operands.front());
          break;
        }
        if (e.operands.size() != (local ? 1u : 2u) || (!local && e.value != "AT TIME ZONE"))
          fail("invalid time zone conversion shape", DiagnosticCode::InvalidQueryShape);
        put("(");
        text(")");
        if (!local) child(e.operands.back());
        text(local ? " AT LOCAL" : " AT TIME ZONE ");
        child(e.operands.front());
        break;
      }
      case ExprKind::Cast:
        if (e.operands.size() != 1)
          fail("invalid cast", DiagnosticCode::InvalidQueryShape);
        put("CAST(");
        text(")");
        work.push_back({0, {}, 0, action.id});
        text(" AS ");
        child(e.operands[0]);
        break;
      case ExprKind::Convert: {
        const bool cast=e.value=="TRY_CAST";
        if (!mssql() || !e.castType || (e.value!="CONVERT" && e.value!="TRY_CONVERT" && !cast) ||
            e.operands.empty() || e.operands.size()>(cast?1u:2u) || e.distinct || e.window)
          fail("invalid SQL Server conversion shape or target",DiagnosticCode::InvalidQueryShape);
        for (const auto id:e.operands)
          if (expression(q,id).kind==ExprKind::Star)
            fail("SQL Server conversion cannot emit wildcard arguments",DiagnosticCode::InvalidQueryShape);
        put(e.value+"(");
        text(")");
        if (cast) {
          work.push_back({0,{},0,action.id});
          text(" AS ");
          child(e.operands.front());
        } else {
          if (e.operands.size()==2) {
            child(e.operands.back());
            text(", ");
          }
          child(e.operands.front());
          text(", ");
          work.push_back({0,{},0,action.id});
        }
        break;
      }
      case ExprKind::HsqlDbPeriodPredicate:
      case ExprKind::HsqlDbRowOverlaps:
        fail("HyperSQL temporal predicates require the original statement");
      case ExprKind::Between:
        if (e.operands.size() != 3 ||
            (e.value != "BETWEEN" && e.value != "NOT BETWEEN" &&
             (!pg() || (e.value != "BETWEEN SYMMETRIC" && e.value != "NOT BETWEEN SYMMETRIC"))))
          fail("invalid BETWEEN", DiagnosticCode::InvalidQueryShape);
        put("(");
        text(")");
        child(e.operands[2]);
        text(" AND ");
        child(e.operands[1]);
        text(" " + e.value + " ");
        child(e.operands[0]);
        break;
      case ExprKind::IsNull:
        if (e.operands.size() != 1 ||
            (e.value != "IS NULL" && e.value != "IS NOT NULL"))
          fail("invalid IS NULL", DiagnosticCode::InvalidQueryShape);
        put("(");
        text(" " + e.value + ")");
        child(e.operands[0]);
        break;
      case ExprKind::PostgresJsonPredicate: {
        if (!pg() || program.sourceDialect != dialect || !e.postgresJsonPredicate || e.operands.size() != 1)
          fail("IS JSON requires the native PostgreSQL JSON predicate semantics");
        const auto &predicate = *e.postgresJsonPredicate;
        std::string suffix = predicate.negated ? " IS NOT JSON" : " IS JSON";
        const auto kind = postgresJsonPredicateKindName(predicate.kind);
        if (!kind.empty()) suffix += " " + std::string(kind);
        if (predicate.keys == PostgresJsonKeys::WithUnique) suffix += " WITH UNIQUE KEYS";
        else if (predicate.keys == PostgresJsonKeys::WithoutUnique) suffix += " WITHOUT UNIQUE KEYS";
        put("(");
        text(suffix + ")");
        child(e.operands.front());
        break;
      }
      case ExprKind::TruthTest:
        if ((program.sourceDialect == Dialect::HsqlDb || dialect == Dialect::HsqlDb) &&
            program.sourceDialect != dialect)
          fail("HyperSQL truth tests have distinct null and type semantics");
        if ((!pg() && !mysql() && dialect != Dialect::HsqlDb) || e.operands.size() != 1 ||
            (e.value != "IS TRUE" && e.value != "IS FALSE" && e.value != "IS UNKNOWN" &&
             e.value != "IS NOT TRUE" && e.value != "IS NOT FALSE" && e.value != "IS NOT UNKNOWN"))
          fail("invalid truth test for target dialect", DiagnosticCode::InvalidQueryShape);
        put("(");
        text(" " + e.value + ")");
        child(e.operands[0]);
        break;
      case ExprKind::In:
        if (e.operands.empty() || (e.value != "IN" && e.value != "NOT IN"))
          fail("invalid IN", DiagnosticCode::InvalidQueryShape);
        put("(");
        text("))");
        if (e.query)
          work.push_back({0, {}, e.query});
        else {
          if (e.operands.size() < 2 && !sqlite())
            fail("empty IN list", DiagnosticCode::InvalidQueryShape);
          for (std::size_t i = e.operands.size(); i > 1; --i) {
            child(e.operands[i - 1]);
            if (i > 2)
              text(", ");
          }
        }
        text(" " + e.value + " (");
        child(e.operands[0]);
        break;
      case ExprKind::Exists:
      case ExprKind::Subquery:
      case ExprKind::OracleIteratorQuery:
        if (e.kind == ExprKind::Exists)
          put("EXISTS ");
        put("(");
        expressionQuery(e.query);
        put(")");
        break;
      case ExprKind::OracleIteratorDynamicQuery:
        if (e.operands.empty()) fail("missing Oracle iterator SQL text", DiagnosticCode::InvalidQueryShape);
        put("(EXECUTE IMMEDIATE ");
        text(")");
        for (std::size_t i = e.operands.size(); i > 1; --i) {
          child(e.operands[i - 1]);
          text(i == 2 ? " USING IN " : ", IN ");
        }
        child(e.operands.front());
        break;
      case ExprKind::OracleIteratorCursor:
        if (!e.oracleIteratorCursor) fail("unbound Oracle iterator cursor", DiagnosticCode::InvalidQueryShape);
        if (e.oracleIteratorCursor->variable) {
          if (e.operands.size() != 1) fail("invalid Oracle REF CURSOR iterator", DiagnosticCode::InvalidQueryShape);
          child(e.operands.front());
        } else {
          name(e.name);
          if (!e.operands.empty()) {
            put("(");
            text(")");
            operands(e);
          }
        }
        break;
      case ExprKind::Quantified: {
        if (sqlite() || (e.query?e.operands.size()!=1:!pg() || e.operands.size()!=2))
          fail("unsupported quantified comparison");
        const auto space = e.value.find(' ');
        if (space == std::string::npos ||
            !operatorAllowed(e.value.substr(0, space)))
          fail("invalid quantified comparison",
               DiagnosticCode::InvalidQueryShape);
        const auto quantifier = e.value.substr(space + 1);
        if (quantifier != "ANY" && quantifier != "ALL" && quantifier != "SOME")
          fail("invalid quantifier");
        put("(");
        text("))");
        if (e.query) work.push_back({0, {}, e.query});
        else child(e.operands[1]);
        text(" " + e.value + " (");
        child(e.operands[0]);
        break;
      }
      case ExprKind::Row:
        if (e.value=="ROW") {
          const bool nativeRow = (dialect == Dialect::H2 || dialect == Dialect::MariaDB || trino()) &&
                                 program.sourceDialect == dialect;
          if (!pg() && !nativeRow)
            fail("explicit row constructor requires compatible target row semantics");
          put("ROW");
        }
        put("(");
        text(")");
        operands(e);
        break;
      case ExprKind::TrinoRowField:
        if (!trino() || program.sourceDialect != dialect || e.name.size() != 1 || e.operands.size() != 1)
          fail("Trino ROW field access requires native semantics");
        put("(");
        text(")." + quotedIdentifier(e.name.front()));
        child(e.operands.front());
        break;
      case ExprKind::PostgresCompositeField:
      case ExprKind::PostgresCompositeWildcard: {
        const bool wildcard = e.kind == ExprKind::PostgresCompositeWildcard;
        if (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::PostgresCompositeFields) ||
            program.sourceDialect != dialect || program.sourceExtension != targetExtension ||
            e.name.size() != (wildcard ? 0 : 1) || e.operands.size() != 1)
          fail("composite field selection requires a source-compatible target");
        put("(");
        text(wildcard ? ").*" : ")." + quotedIdentifier(e.name.front()));
        child(e.operands.front());
        break;
      }
      case ExprKind::CubridCollection:
        if (dialect != Dialect::Cubrid || program.sourceDialect != dialect)
          fail("CUBRID collection constructors require native emission");
        if (e.value != "" && e.value != "SET" && e.value != "MULTISET" &&
            e.value != "LIST" && e.value != "SEQUENCE")
          fail("invalid CUBRID collection kind", DiagnosticCode::InvalidQueryShape);
        put(e.value);
        if (e.query) {
          put("(");
          expressionQuery(e.query);
          put(")");
        } else {
          put("{");
          text("}");
          operands(e);
        }
        break;
      case ExprKind::CubridCollectionPredicate:
        if (dialect != Dialect::Cubrid || program.sourceDialect != dialect)
          fail("CUBRID collection predicates require native emission");
        if (e.operands.size() != 2)
          fail("invalid CUBRID collection predicate", DiagnosticCode::InvalidQueryShape);
        put("(");
        text(")");
        child(e.operands.back());
        text(" " + e.value + " ");
        child(e.operands.front());
        break;
      case ExprKind::CrateObject:
        if (targetExtension != SqlExtension::CrateDb || program.sourceExtension != targetExtension)
          fail("CrateDB object literals require native emission");
        if (e.name.size() != e.operands.size())
          fail("invalid CrateDB object literal", DiagnosticCode::InvalidQueryShape);
        put("{");
        text("}");
        for (std::size_t index = e.name.size(); index > 0; --index) {
          child(e.operands[index - 1]);
          text(" = ");
          text(quotedIdentifier(e.name[index - 1]));
          if (index > 1) text(", ");
        }
        break;
      case ExprKind::ArrayConstructor:
        if (!pg() && ((dialect != Dialect::H2 && !trino()) || program.sourceDialect != dialect))
          fail("array constructors require a target array-type mapping");
        if (e.query) {
          put("ARRAY(");
          expressionQuery(e.query);
          put(")");
        } else {
          put(e.value=="[]"?"[":"ARRAY[");
          text("]");
          operands(e);
        }
        break;
      case ExprKind::Subscript: {
        if (program.sourceExtension == SqlExtension::Redshift && e.value == ".")
          fail("Redshift SUPER paths require the original attribute spelling");
        const bool firebird = dialect == Dialect::Firebird;
        if ((firebird || program.sourceDialect == Dialect::Firebird) && program.sourceDialect != dialect)
          fail("Firebird subscripting requires the source array bounds and dimensionality");
        if (!pg() && !firebird && ((dialect != Dialect::H2 && !trino()) || program.sourceDialect != dialect))
          fail("subscripting requires a target array or document mapping");
        if (e.operands.empty() || e.value.empty())
          fail("invalid subscript expression",DiagnosticCode::InvalidQueryShape);
        std::vector<Action> sequence;
        const auto base=q.expressions.at(e.operands.front()).kind;
        const bool wrap=base!=ExprKind::Name && base!=ExprKind::Parameter && base!=ExprKind::Subquery;
        if (wrap) put("(");
        sequence.push_back({e.operands.front(),{}});
        if (wrap) sequence.push_back({0,")"});
        std::size_t part=1;
        const auto bound=[&] {
          if (part==e.operands.size())
            fail("missing subscript bound",DiagnosticCode::InvalidQueryShape);
          sequence.push_back({e.operands[part++],{}});
        };
        if (firebird) sequence.push_back({0, "["});
        for (const auto syntax:e.value) {
          if (!firebird) sequence.push_back({0, "["});
          if (firebird && part > 1) sequence.push_back({0, ", "});
          if (firebird && syntax != static_cast<char>(SubscriptKind::Index))
            fail("Firebird subscripts address individual elements");

          switch (static_cast<SubscriptKind>(syntax)) {
          case SubscriptKind::Index: bound(); break;
          case SubscriptKind::Range: bound(); sequence.push_back({0,":"}); bound(); break;
          case SubscriptKind::Lower: bound(); sequence.push_back({0,":"}); break;
          case SubscriptKind::Upper: sequence.push_back({0,":"}); bound(); break;
          case SubscriptKind::Full: sequence.push_back({0,":"}); break;
          default: fail("invalid subscript dimension",DiagnosticCode::InvalidQueryShape);
          }
          if (!firebird) sequence.push_back({0, "]"});
        }
        if (firebird) sequence.push_back({0, "]"});
        if (part!=e.operands.size())
          fail("extra subscript bound",DiagnosticCode::InvalidQueryShape);
        work.insert(work.end(),sequence.rbegin(),sequence.rend());
        break;
      }
      case ExprKind::Case: {
        const bool simple = e.value == "simple";
        const auto start = simple ? 1u : 0u;
        if ((!simple && e.value != "searched") ||
            e.operands.size() < start + 3 ||
            (e.operands.size() - start) % 2 != 1)
          fail("invalid CASE shape", DiagnosticCode::InvalidQueryShape);
        put("CASE ");
        std::vector<Action> sequence;
        if (simple) {
          sequence.push_back({e.operands[0], {}});
          sequence.push_back({0, " "});
        }
        for (std::size_t i = start; i + 1 < e.operands.size() - 1; i += 2) {
          sequence.push_back({0, "WHEN "});
          sequence.push_back({e.operands[i], {}});
          sequence.push_back({0, " THEN "});
          sequence.push_back({e.operands[i + 1], {}});
          sequence.push_back({0, " "});
        }
        if (!(pg() && program.sourceDialect==Dialect::PostgreSQL && e.implicitCaseElse &&
              expression(q,e.operands.back()).kind==ExprKind::Null)) {
          sequence.push_back({0, "ELSE "});
          sequence.push_back({e.operands.back(), {}});
        }
        sequence.push_back({0, " END"});
        for (auto i = sequence.rbegin(); i != sequence.rend(); ++i)
          work.push_back(*i);
        break;
      }
      }
    }
  }
  void integerLiteral(const ModelStatement &q, ExprId id) {
    const auto *e = &expression(q, id);
    if (e->kind == ExprKind::Unary && (e->value == "+" || e->value == "-") &&
        e->operands.size() == 1) {
      put(e->value);
      e = &expression(q, e->operands[0]);
    }
    if (e->kind != ExprKind::Number || e->value.empty() ||
        e->value.find_first_not_of("0123456789") != std::string::npos)
      fail("sequence/identity option requires a signed integer literal");
    put(e->value);
  }
  void partitionSelection(const ModelTable &table) {
    if (table.partitionSelection.empty()) return;
    if ((dialect != Dialect::MySQL && dialect != Dialect::TiDB) || program.sourceDialect != dialect)
      fail("partition selection requires explicit mapping for this target");
    put(" PARTITION (");
    separated(table.partitionSelection, [&](const auto &entry) { identifier(entry); });
    put(")");
  }
  void tableName(const ModelTable &table, bool partitionAfterAlias = false) {
    if (table.inheritance != TableInheritance::Default && !pg())
      fail("explicit table inheritance requires PostgreSQL scan semantics");
    if (table.inheritance == TableInheritance::Only)
      put("ONLY ");
    if (table.sqlServerTableVariable) {
      if (!mssql() || dialect != program.sourceDialect || table.name.size() != 1)
        fail("a table variable requires the source Transact-SQL batch semantics");
      parameter(table.name.front());
    } else {
      if (table.informixLocation)
        fail("Informix database and server qualifiers require the original statement");
      name(table.name);
    }
    if (table.oracleDatabaseLink) {
      if (!oracle() || program.sourceDialect != dialect || program.sourceExtension != SqlExtension::None)
        fail("remote table references require Oracle database link semantics");
      put("@");
      identifier(table.oracleDatabaseLink->name);
    }
    if (table.inheritance == TableInheritance::IncludeDescendants)
      put(" *");
    if (!partitionAfterAlias) partitionSelection(table);
  }
  void indexHints(const ModelTable &table) {
    if (!table.indexHints.empty() && dialect != program.sourceDialect)
      fail("table index hints require the original dialect and physical indexes");
    for (const auto &hint : table.indexHints) {
      switch (hint.kind) {
      case IndexHintKind::IndexedBy:
        if (!sqlite() || hint.indexes.size() != 1)
          fail("INDEXED BY requires one SQLite index", DiagnosticCode::InvalidQueryShape);
        put(" INDEXED BY ");
        identifier(hint.indexes.front());
        continue;
      case IndexHintKind::NotIndexed:
        if (!sqlite()) fail("NOT INDEXED requires SQLite");
        put(" NOT INDEXED");
        continue;
      case IndexHintKind::Use: put(" USE INDEX"); break;
      case IndexHintKind::Force: put(" FORCE INDEX"); break;
      case IndexHintKind::Ignore: put(" IGNORE INDEX"); break;
      }
      if (!mysql()) fail("this index hint requires a MySQL-family dialect");
      switch (hint.scope) {
      case IndexHintScope::Default: break;
      case IndexHintScope::Join: put(" FOR JOIN"); break;
      case IndexHintScope::OrderBy: put(" FOR ORDER BY"); break;
      case IndexHintScope::GroupBy: put(" FOR GROUP BY"); break;
      }
      put(" (");
      separated(hint.indexes, [&](const auto &entry) { identifier(entry); });
      put(")");
    }
  }
  void sqlServerTableHints(const ModelTable &table) {
    if (table.sqlServerHints.empty()) return;
    if (!mssql() || program.sourceDialect != dialect)
      fail("SQL Server table hints require native locking and access-path semantics");
    using H = SqlServerTableHintKind;
    const auto index = [&](const auto &entry) {
      if (const auto *number = std::get_if<std::uint32_t>(&entry)) put(std::to_string(*number));
      else identifier(std::get<std::string>(entry));
    };
    put(" WITH (");
    separated(table.sqlServerHints, [&](const auto &hint) {
      put(sqlServerTableHintName(hint.kind));
      if (hint.kind == H::Index) {
        put(" (");
        separated(hint.indexes, index);
        put(")");
      } else if (hint.kind == H::ForceSeek && !hint.indexes.empty()) {
        put(" (");
        index(hint.indexes.front());
        put(" (");
        separated(hint.seekColumns, [&](const auto &name) { identifier(name); });
        put("))");
      } else if (hint.spatialCells) {
        put(" = ");
        put(std::to_string(*hint.spatialCells));
      }
    });
    put(")");
  }
  void transaction(const ModelStatement &q) {
    if (!q.transaction || program.sourceDialect != dialect)
      fail("transaction control requires the original dialect and session policy");
    const auto &control = *q.transaction;
    if (mysql() && control.chain==TransactionEndOption::Yes && control.release==TransactionEndOption::Yes)
      fail("AND CHAIN cannot be combined with RELEASE",DiagnosticCode::InvalidQueryShape);
    if (control.tiDbSnapshot) {
      if (dialect != Dialect::TiDB || control.access != TransactionAccess::ReadOnly ||
          (control.action != TransactionAction::Begin && control.action != TransactionAction::SetSnapshot))
        fail("invalid TiDB historical transaction control", DiagnosticCode::InvalidQueryShape);
      if (control.action == TransactionAction::Begin)
        put("START TRANSACTION");
      else
        put(control.tiDbExplicitSession ? "SET SESSION TRANSACTION" : "SET TRANSACTION");
      put(" READ ONLY AS OF TIMESTAMP ");
      expr(q, control.tiDbSnapshot->timestamp);
      return;
    }
    const bool nativeCockroach = targetExtension == SqlExtension::CockroachDb &&
                                 program.sourceExtension == SqlExtension::CockroachDb;
    if ((control.cockroachTimestamp || control.cockroachPriority != TransactionPriority::Default ||
         control.action == TransactionAction::SetCharacteristics) && !nativeCockroach)
      fail("CockroachDB transaction characteristics require the original product profile");
    if (control.cockroachTimestamp && control.access == TransactionAccess::ReadWrite)
      fail("AS OF SYSTEM TIME cannot be combined with READ WRITE", DiagnosticCode::InvalidQueryShape);
    switch (control.action) {
    case TransactionAction::SetConstraintTiming:
      fail("Aurora DSQL SET CONSTRAINTS is available for local analysis");
    case TransactionAction::OracleSet: {
      const bool access = control.access != TransactionAccess::Default;
      const bool isolation = control.isolation != TransactionIsolation::Default;
      const auto modes = unsigned(access) + unsigned(isolation) + unsigned(bool(control.oracleRollbackSegment));
      if (!oracle() || modes > 1 || (!modes && !control.oracleTransactionName) ||
          (isolation && control.isolation != TransactionIsolation::Serializable &&
           control.isolation != TransactionIsolation::ReadCommitted))
        fail("invalid Oracle SET TRANSACTION options", DiagnosticCode::InvalidQueryShape);
      put("SET TRANSACTION");
      if (access) put(control.access == TransactionAccess::ReadOnly ? " READ ONLY" : " READ WRITE");
      if (isolation) put(control.isolation == TransactionIsolation::Serializable
                            ? " ISOLATION LEVEL SERIALIZABLE" : " ISOLATION LEVEL READ COMMITTED");
      if (control.oracleRollbackSegment) {
        put(" USE ROLLBACK SEGMENT ");
        identifier(*control.oracleRollbackSegment);
      }
      if (control.oracleTransactionName) {
        put(control.oracleNationalName ? " NAME N" : " NAME ");
        literal(*control.oracleTransactionName);
      }
      break;
    }
    case TransactionAction::SetSnapshot:
      fail("TiDB transaction snapshot timestamp is missing", DiagnosticCode::InvalidQueryShape);
    case TransactionAction::SetCharacteristics:
    case TransactionAction::Begin: {
      if (oracle()) fail("Oracle does not have a standalone BEGIN transaction");
      if (control.action == TransactionAction::SetCharacteristics) put("SET TRANSACTION");
      else put(mysql() ? "START TRANSACTION" : (mssql() || dialect == Dialect::MonetDb) ? "BEGIN TRANSACTION" : "BEGIN");
      switch (control.mode) {
      case TransactionStartMode::Default: break;
      case TransactionStartMode::Deferred: put(" DEFERRED"); break;
      case TransactionStartMode::Immediate: put(" IMMEDIATE"); break;
      case TransactionStartMode::Exclusive: put(" EXCLUSIVE"); break;
      }
      if (control.name) { put(" "); identifier(*control.name); }
      std::vector<std::string> options;
      if (control.consistentSnapshot) options.push_back("WITH CONSISTENT SNAPSHOT");
      switch (control.isolation) {
      case TransactionIsolation::Default: break;
      case TransactionIsolation::ReadUncommitted: options.push_back("ISOLATION LEVEL READ UNCOMMITTED"); break;
      case TransactionIsolation::ReadCommitted: options.push_back("ISOLATION LEVEL READ COMMITTED"); break;
      case TransactionIsolation::RepeatableRead: options.push_back("ISOLATION LEVEL REPEATABLE READ"); break;
      case TransactionIsolation::Serializable: options.push_back("ISOLATION LEVEL SERIALIZABLE"); break;
      case TransactionIsolation::Snapshot:
        if (dialect != Dialect::MonetDb) fail("cannot preserve MonetDB snapshot isolation in the target dialect");
        options.push_back("ISOLATION LEVEL SNAPSHOT");
        break;
      }
      if (control.access == TransactionAccess::ReadOnly) options.push_back("READ ONLY");
      if (control.access == TransactionAccess::ReadWrite) options.push_back("READ WRITE");
      if (control.deferrable) options.push_back(*control.deferrable ? "DEFERRABLE" : "NOT DEFERRABLE");
      switch (control.cockroachPriority) {
      case TransactionPriority::Default: break;
      case TransactionPriority::Low: options.emplace_back("PRIORITY LOW"); break;
      case TransactionPriority::Normal: options.emplace_back("PRIORITY NORMAL"); break;
      case TransactionPriority::High: options.emplace_back("PRIORITY HIGH"); break;
      }
      if (!options.empty()) {
        put(" ");
        separated(options, [&](const auto &value) { put(value); });
      }
      if (control.cockroachTimestamp) {
        put(options.empty() ? " AS OF SYSTEM TIME " : ", AS OF SYSTEM TIME ");
        expr(q, control.cockroachTimestamp, ExpressionRoot::Delimited);
      }
      break;
    }
    case TransactionAction::Savepoint:
    case TransactionAction::RollbackTo:
    case TransactionAction::NamedRollback:
    case TransactionAction::Release:
      if (!control.name) fail("transaction control requires a name", DiagnosticCode::InvalidQueryShape);
      if (control.action == TransactionAction::Savepoint) put(mssql() ? "SAVE TRANSACTION " : "SAVEPOINT ");
      else if (control.action == TransactionAction::RollbackTo) {
        put("ROLLBACK");
        if (dialect == Dialect::MonetDb && control.chain != TransactionEndOption::Default)
          put(control.chain == TransactionEndOption::Yes ? " AND CHAIN" : " AND NO CHAIN");
        put(" TO SAVEPOINT ");
      }
      else if (control.action == TransactionAction::NamedRollback) put("ROLLBACK TRANSACTION ");
      else put("RELEASE SAVEPOINT ");
      identifier(*control.name);
      break;
    case TransactionAction::Commit:
    case TransactionAction::Rollback:
      put(control.action == TransactionAction::Commit ? "COMMIT" : "ROLLBACK");
      if (control.name) { put(" TRANSACTION "); identifier(*control.name); }
      if (control.chain != TransactionEndOption::Default)
        put(control.chain == TransactionEndOption::Yes ? " AND CHAIN" : " AND NO CHAIN");
      if (control.release != TransactionEndOption::Default)
        put(control.release == TransactionEndOption::Yes ? " RELEASE" : " NO RELEASE");
      break;
    }
  }
  void prepared(const ModelStatement &q) {
    if (!q.prepared || (!mysql() && !pg() && !trino()) || program.sourceDialect != dialect)
      fail("prepared statement controls require the original dialect");
    const auto &command = *q.prepared;
    switch (command.action) {
    case PreparedAction::Prepare:
      put("PREPARE ");
      identifier(command.name);
      if (pg()) {
        if (!q.source || command.source || command.all)
          fail("PostgreSQL PREPARE requires a statement body");
        if (!command.parameterTypes.empty()) {
          put(" (");
          separated(command.parameterTypes, [&](const auto &spec) { type(spec); });
          put(")");
        }
        put(" AS ");
        statement(q.source);
      } else {
        put(" FROM ");
        if (trino()) {
          if (!q.source || command.source || command.all || !command.parameterTypes.empty())
            fail("Trino PREPARE requires an inline statement body");
          statement(q.source);
        } else {
          expr(q, command.source);
        }
      }
      break;
    case PreparedAction::Execute:
      put("EXECUTE ");
      identifier(command.name);
      if (!command.arguments.empty()) {
        put(pg() ? "(" : " USING ");
        separated(command.arguments, [&](auto argument) { expr(q, argument); });
        if (pg()) put(")");
      }
      break;
    case PreparedAction::ExecuteImmediate:
      if (!trino() || !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::TrinoExecuteImmediate) ||
          !command.source || expression(q, command.source).kind != ExprKind::String)
        fail("EXECUTE IMMEDIATE requires a Trino SQL string literal");
      put("EXECUTE IMMEDIATE ");
      expr(q, command.source);
      if (!command.arguments.empty()) {
        put(" USING ");
        separated(command.arguments, [&](auto argument) { expr(q, argument); });
      }
      break;
    case PreparedAction::Deallocate:
      put("DEALLOCATE PREPARE ");
      if (pg() && command.all) put("ALL");
      else identifier(command.name);
      break;
    case PreparedAction::DescribeInput:
    case PreparedAction::DescribeOutput:
      if (!trino() || command.all) fail("prepared input and output inspection requires Trino");
      put(command.action == PreparedAction::DescribeInput ? "DESCRIBE INPUT " : "DESCRIBE OUTPUT ");
      identifier(command.name);
      break;
    }
  }
  void role(const ModelStatement &q) {
    if (!q.role || dialect != Dialect::MySQL || program.sourceDialect != dialect)
      fail("role controls require the original MySQL account semantics");
    const auto &command = *q.role;
    const bool accountDefault = command.scope == RoleScope::AccountDefault;
    put(accountDefault ? "SET DEFAULT ROLE " : "SET ROLE ");
    mySqlRoleSelection(command.mode, command.roles);
    if (accountDefault) {
      put(" TO ");
      mySqlAccounts(command.recipients);
    }
  }
  void mySqlAccount(const RoleAccount &account) {
    if (account.currentUser) {
      put("CURRENT_USER");
      return;
    }
    literal(account.name);
    if (account.host) {
      put("@");
      literal(*account.host);
    }
  }
  void mySqlAccounts(const std::vector<RoleAccount> &accounts) {
    separated(accounts, [&](const RoleAccount &account) { mySqlAccount(account); });
  }
  void mySqlRoleSelection(RoleMode mode, const std::vector<RoleAccount> &roles) {
    switch (mode) {
    case RoleMode::Default: put("DEFAULT"); break;
    case RoleMode::None: put("NONE"); break;
    case RoleMode::All: put("ALL"); break;
    case RoleMode::AllExcept:
      put("ALL EXCEPT ");
      mySqlAccounts(roles);
      break;
    case RoleMode::Named:
      mySqlAccounts(roles);
      break;
    }
  }
  void mySqlAccountAuthentication(const MySqlAuthentication &auth) {
    using Method = MySqlAuthenticationMethod;
    if (auth.method == Method::DiscardOldPassword) {
      put(" DISCARD OLD PASSWORD");
      return;
    }
    put(" IDENTIFIED");
    if (auth.plugin) {
      put(" WITH ");
      literal(*auth.plugin);
    }
    if (auth.method == Method::RandomPassword) {
      put(" BY RANDOM PASSWORD");
    } else if (auth.method != Method::Plugin) {
      if (!auth.credential) fail("missing MySQL authentication value", DiagnosticCode::InvalidQueryShape);
      put(auth.method == Method::PluginCredential ? " AS " : auth.method == Method::LegacyHash ? " BY PASSWORD " : " BY ");
      if (auth.binaryCredential) {
        if (!mySqlBinaryLiteral(*auth.credential)) fail("invalid binary MySQL authentication value");
        put(*auth.credential);
      } else literal(*auth.credential);
    }
    mySqlPasswordChangeOptions(auth);
  }
  void mySqlPasswordChangeOptions(const MySqlAuthentication &auth) {
    if (auth.priorPassword) {
      put(" REPLACE ");
      literal(*auth.priorPassword);
    }
    if (auth.retainPassword) put(" RETAIN CURRENT PASSWORD");
  }
  void mySqlSetPassword(const MySqlAccountManagement &command) {
    using Method = MySqlAuthenticationMethod;
    if (command.targets.size() != 1 || command.targets.front().authentication.size() != 1)
      fail("invalid MySQL password change", DiagnosticCode::InvalidQueryShape);
    const auto &target = command.targets.front();
    const auto &auth = target.authentication.front();
    put("SET PASSWORD");
    if (command.explicitPasswordAccount) {
      put(" FOR ");
      mySqlAccount(target.account);
    }
    if (auth.method == Method::RandomPassword) put(" TO RANDOM");
    else if (auth.credential && (auth.method == Method::Password || auth.method == Method::LegacyPasswordFunction)) {
      const bool legacy = auth.method == Method::LegacyPasswordFunction;
      put(legacy ? " = PASSWORD(" : " = ");
      literal(*auth.credential);
      if (legacy) put(")");
    } else fail("invalid MySQL password change value", DiagnosticCode::InvalidQueryShape);
    mySqlPasswordChangeOptions(auth);
  }
  void mySqlFactorChange(const MySqlFactorChange &change) {
    using Action = MySqlFactorAction;
    switch (change.action) {
    case Action::Add: put(" ADD "); break;
    case Action::Modify: put(" MODIFY "); break;
    case Action::Drop: put(" DROP "); break;
    default: put(" "); break;
    }
    put(std::to_string(change.factor));
    put(" FACTOR");
    switch (change.action) {
    case Action::Add:
    case Action::Modify:
      if (!change.authentication) fail("missing MySQL factor authentication", DiagnosticCode::InvalidQueryShape);
      mySqlAccountAuthentication(*change.authentication);
      break;
    case Action::Drop: break;
    case Action::InitiateRegistration: put(" INITIATE REGISTRATION"); break;
    case Action::FinishRegistration:
      if (!change.challengeResponse) fail("missing MySQL registration response", DiagnosticCode::InvalidQueryShape);
      put(" FINISH REGISTRATION SET CHALLENGE_RESPONSE AS ");
      if (change.binaryChallenge) {
        if (!mySqlBinaryLiteral(*change.challengeResponse)) fail("invalid binary MySQL registration response");
        put(*change.challengeResponse);
      } else literal(*change.challengeResponse);
      break;
    case Action::Unregister: put(" UNREGISTER"); break;
    }
  }
  void mySqlAccountManagement(const ModelStatement &q) {
    if (dialect != Dialect::MySQL || program.sourceDialect != dialect || !q.mySqlAccount)
      fail("account changes require MySQL's native authentication and authorization semantics");
    using Action = MySqlAccountAction;
    using Tls = MySqlTlsRequirement;
    using Resource = MySqlAccountResource;
    using Policy = MySqlPasswordPolicy;
    using Value = MySqlPolicyValue;
    const auto &command = *q.mySqlAccount;
    switch (command.action) {
    case Action::CreateUser: put("CREATE USER "); break;
    case Action::AlterUser: put("ALTER USER "); break;
    case Action::DropUser: put("DROP USER "); break;
    case Action::RenameUser: put("RENAME USER "); break;
    case Action::CreateRole: put("CREATE ROLE "); break;
    case Action::DropRole: put("DROP ROLE "); break;
    case Action::SetPassword: mySqlSetPassword(command); return;
    }
    if (command.guarded)
      put(command.action == Action::CreateUser || command.action == Action::CreateRole ? "IF NOT EXISTS " : "IF EXISTS ");
    separated(command.targets, [&](const MySqlAccountManagement::Target &target) {
      if (target.currentSessionFunction) put("USER()");
      else mySqlAccount(target.account);
      if (target.renameTo) {
        put(" TO ");
        mySqlAccount(*target.renameTo);
      }
      for (std::size_t i = 0; i < target.authentication.size(); ++i) {
        if (i) put(" AND");
        mySqlAccountAuthentication(target.authentication[i]);
      }
      if (target.initialAuthentication) {
        put(" INITIAL AUTHENTICATION");
        mySqlAccountAuthentication(*target.initialAuthentication);
      }
      for (const auto &change : target.factorChanges) mySqlFactorChange(change);
    });
    if (command.defaultRoleMode) {
      put(" DEFAULT ROLE ");
      mySqlRoleSelection(*command.defaultRoleMode, command.defaultRoles);
    }
    if (!command.tls.empty()) put(" REQUIRE ");
    for (std::size_t i = 0; i < command.tls.size(); ++i) {
      if (i) put(" AND ");
      const auto &rule = command.tls[i];
      switch (rule.kind) {
      case Tls::None: put("NONE"); break;
      case Tls::Ssl: put("SSL"); break;
      case Tls::X509: put("X509"); break;
      case Tls::Cipher: put("CIPHER "); literal(rule.value); break;
      case Tls::Issuer: put("ISSUER "); literal(rule.value); break;
      case Tls::Subject: put("SUBJECT "); literal(rule.value); break;
      }
    }
    if (!command.resources.empty()) put(" WITH");
    for (const auto &rule : command.resources) {
      switch (rule.kind) {
      case Resource::QueriesPerHour: put(" MAX_QUERIES_PER_HOUR "); break;
      case Resource::UpdatesPerHour: put(" MAX_UPDATES_PER_HOUR "); break;
      case Resource::ConnectionsPerHour: put(" MAX_CONNECTIONS_PER_HOUR "); break;
      case Resource::UserConnections: put(" MAX_USER_CONNECTIONS "); break;
      }
      put(std::to_string(rule.count));
    }
    for (const auto &rule : command.passwordPolicy) {
      switch (rule.kind) {
      case Policy::Expire: put(" PASSWORD EXPIRE"); break;
      case Policy::History: put(" PASSWORD HISTORY"); break;
      case Policy::ReuseInterval: put(" PASSWORD REUSE INTERVAL"); break;
      case Policy::RequireCurrent: put(" PASSWORD REQUIRE CURRENT"); break;
      case Policy::FailedLoginAttempts: put(" FAILED_LOGIN_ATTEMPTS"); break;
      case Policy::LockTime: put(" PASSWORD_LOCK_TIME"); break;
      case Policy::AccountLock: put(" ACCOUNT"); break;
      }
      switch (rule.value) {
      case Value::Unspecified: break;
      case Value::Default: put(" DEFAULT"); break;
      case Value::Never: put(" NEVER"); break;
      case Value::Optional: put(" OPTIONAL"); break;
      case Value::Unbounded: put(" UNBOUNDED"); break;
      case Value::Lock: put(" LOCK"); break;
      case Value::Unlock: put(" UNLOCK"); break;
      case Value::Count:
        put(rule.kind == Policy::Expire ? " INTERVAL " : " ");
        put(std::to_string(rule.count));
        if (rule.kind == Policy::Expire || rule.kind == Policy::ReuseInterval) put(" DAY");
        break;
      }
    }
    if (command.comment) { put(" COMMENT "); literal(*command.comment); }
    if (command.attribute) { put(" ATTRIBUTE "); literal(*command.attribute); }
  }
  void mySqlReplicationControl(const ModelStatement &q) {
    if (dialect != Dialect::MySQL || program.sourceDialect != dialect || !q.mySqlReplication)
      fail("replication control requires MySQL's native replication semantics");
    using Action = MySqlReplicationAction;
    using Until = MySqlReplicationStopAt;
    const auto &command = *q.mySqlReplication;
    const auto channel = [&](const std::optional<std::string> &name) {
      if (!name) return;
      put(" FOR CHANNEL ");
      literal(*name);
    };
    const auto option = [&](const MySqlReplicationOption &entry) {
      const auto spelling = mySqlReplicationOptionSpelling(entry);
      if (spelling.empty()) fail("unknown MySQL replication option", DiagnosticCode::InvalidQueryShape);
      put(spelling);
      put(" = ");
      if (const auto *value = std::get_if<std::string>(&entry.value)) {
        if (entry.quotedValue) literal(*value);
        else if (numeric(*value) || *value == "ON" || *value == "OFF" || *value == "STREAM" ||
                 *value == "GENERATE" || *value == "LOCAL") put(*value);
        else fail("invalid MySQL replication option value", DiagnosticCode::InvalidQueryShape);
      } else if (const auto *value = std::get_if<std::uint64_t>(&entry.value)) put(std::to_string(*value));
      else if (const auto *account = std::get_if<RoleAccount>(&entry.value)) mySqlAccount(*account);
      else if (const auto *ids = std::get_if<std::vector<std::uint64_t>>(&entry.value)) {
        put("(");
        separated(*ids, [&](const auto value) { put(std::to_string(value)); });
        put(")");
      } else put("NULL");
    };
    put(mySqlReplicationHead(command));
    switch (command.action) {
    case Action::FlushPrivileges:
      return;
    case Action::Reset:
      put(" ");
      separated(command.resets, [&](const MySqlReplication::Reset &entry) {
        put(mySqlReplicationResetSpelling(entry));
        if (entry.binaryLogs) {
          if (entry.nextLogIndex) { put(" TO "); put(std::to_string(*entry.nextLogIndex)); }
        } else {
          if (entry.all) put(" ALL");
          channel(entry.channel);
        }
      });
      return;
    case Action::PurgeBinaryLogs:
      if (command.logFile) { put(" TO "); literal(*command.logFile); }
      else if (q.arguments.size() == 1) { put(" BEFORE "); expr(q, q.arguments.front(), ExpressionRoot::Delimited); }
      else fail("PURGE BINARY LOGS requires a cutoff", DiagnosticCode::InvalidQueryShape);
      return;
    case Action::ChangeSource:
      put(" ");
      separated(command.options, option);
      break;
    case Action::Start: case Action::Stop: {
      if (command.ioThread) put(" IO_THREAD");
      if (command.sqlThread) put(command.ioThread ? ", SQL_THREAD" : " SQL_THREAD");
      std::size_t offset = 0;
      switch (command.until) {
      case Until::None: break;
      case Until::AfterParallelGaps: put(" UNTIL SQL_AFTER_MTS_GAPS"); break;
      case Until::BeforeGtid: case Until::AfterGtid:
        if (!command.gtidSet) fail("replication UNTIL requires a GTID set", DiagnosticCode::InvalidQueryShape);
        put(command.until == Until::BeforeGtid ? " UNTIL SQL_BEFORE_GTIDS = " : " UNTIL SQL_AFTER_GTIDS = ");
        literal(*command.gtidSet);
        break;
      case Until::SourcePosition: case Until::RelayPosition:
        if (command.options.size() < 2) fail("replication UNTIL requires a file and position", DiagnosticCode::InvalidQueryShape);
        put(" UNTIL "); option(command.options[0]); put(", "); option(command.options[1]);
        offset = 2;
        break;
      }
      for (; offset < command.options.size(); ++offset) { put(" "); option(command.options[offset]); }
      break;
    }
    }
    channel(command.channel);
  }
  void oracleStorageCommand(const ModelStatement &query) {
    if (!oracle() || program.sourceDialect != dialect || program.sourceExtension != SqlExtension::None || !query.oracleStorage)
      fail("storage changes require native Oracle file and tablespace semantics");
    using Action = OracleStorageAction;
    using State = OracleStorageState;
    using Extents = OracleExtentManagement;
    using Space = OracleStorageKind;
    const auto &storage = *query.oracleStorage;
    const auto size = [&](const OracleStorageSize &value) {
      if (value.unit > 6 || value.amount > (std::numeric_limits<std::uint64_t>::max() >> (10 * value.unit)))
        fail("invalid Oracle storage size", DiagnosticCode::InvalidQueryShape);
      put(oracleStorageSizeText(value));
    };
    const auto requiredSize = [&](const std::optional<OracleStorageSize> &value) {
      if (!value) fail("missing Oracle storage size", DiagnosticCode::InvalidQueryShape);
      size(*value);
    };
    const auto requiredName = [&](const std::optional<std::string> &value) {
      if (!value) fail("missing Oracle tablespace or group name", DiagnosticCode::InvalidQueryShape);
      identifier(*value);
    };
    const auto autoextend = [&](const std::optional<OracleFileAutoextend> &setting) {
      if (!setting) fail("missing Oracle AUTOEXTEND setting", DiagnosticCode::InvalidQueryShape);
      put(setting->enabled ? " AUTOEXTEND ON" : " AUTOEXTEND OFF");
      if (setting->next) { put(" NEXT "); size(*setting->next); }
      if (setting->unlimited) put(" MAXSIZE UNLIMITED");
      else if (setting->maximum) { put(" MAXSIZE "); size(*setting->maximum); }
    };
    const auto reference = [&] {
      if (!storage.reference) fail("missing Oracle file reference", DiagnosticCode::InvalidQueryShape);
      if (const auto *file = std::get_if<std::string>(&*storage.reference)) literal(*file, false);
      else put(std::to_string(std::get<std::uint64_t>(*storage.reference)));
    };
    const auto files = [&] {
      if (storage.files.empty()) fail("missing Oracle file specification", DiagnosticCode::InvalidQueryShape);
      separated(storage.files, [&](const auto &file) {
        if (file.name) { put(" "); literal(*file.name, false); }
        if (file.size) { put(" SIZE "); size(*file.size); }
        if (file.reuse) put(" REUSE");
        if (file.autoextend) autoextend(file.autoextend);
      });
    };
    const auto group = [&] {
      put(" TABLESPACE GROUP ");
      if (storage.clearGroup) literal("", false);
      else requiredName(storage.group);
    };
    const auto state = [&] {
      switch (storage.state) {
      case State::Default: break;
      case State::Online: put(" ONLINE"); break;
      case State::Offline: put(" OFFLINE"); break;
      case State::OfflineNormal: put(" OFFLINE NORMAL"); break;
      case State::OfflineTemporary: put(" OFFLINE TEMPORARY"); break;
      case State::OfflineImmediate: put(" OFFLINE IMMEDIATE"); break;
      case State::ReadOnly: put(" READ ONLY"); break;
      case State::ReadWrite: put(" READ WRITE"); break;
      }
    };
    const auto action = storage.action;
    if (action == Action::DatabaseFileResize || action == Action::DatabaseFileAutoextend) {
      put(storage.tempfile ? "ALTER DATABASE TEMPFILE " : "ALTER DATABASE DATAFILE ");
      reference();
      if (action == Action::DatabaseFileResize) { put(" RESIZE "); requiredSize(storage.size); }
      else autoextend(storage.autoextend);
      return;
    }
    if (action == Action::DefaultPermanent || action == Action::DefaultTemporary) {
      put(action == Action::DefaultTemporary ? "ALTER DATABASE DEFAULT TEMPORARY TABLESPACE "
                                             : "ALTER DATABASE DEFAULT TABLESPACE ");
      requiredName(storage.name);
      return;
    }
    if (action == Action::Create) {
      put("CREATE ");
      if (storage.bigfile) put(*storage.bigfile ? "BIGFILE " : "SMALLFILE ");
      if (storage.kind == Space::Temporary) put("TEMPORARY ");
      if (storage.kind == Space::Undo) put("UNDO ");
    } else put(action == Action::Drop ? "DROP " : "ALTER ");
    put("TABLESPACE ");
    if (storage.guarded) put(action == Action::Create ? "IF NOT EXISTS " : "IF EXISTS ");
    requiredName(storage.name);
    switch (action) {
    case Action::Create:
      if (!storage.files.empty()) {
        put(storage.kind == Space::Temporary ? " TEMPFILE" : " DATAFILE");
        files();
      }
      if (storage.group || storage.clearGroup) group();
      if (storage.minimumExtent) { put(" MINIMUM EXTENT "); size(*storage.minimumExtent); }
      if (storage.blockSize) { put(" BLOCKSIZE "); size(*storage.blockSize); }
      if (storage.logging) put(*storage.logging ? " LOGGING" : " NOLOGGING");
      if (storage.forceLogging) put(" FORCE LOGGING");
      state();
      if (storage.extents != Extents::Default) {
        put(storage.extents == Extents::Dictionary ? " EXTENT MANAGEMENT DICTIONARY" : " EXTENT MANAGEMENT LOCAL");
        if (storage.extents == Extents::Autoallocate) put(" AUTOALLOCATE");
        if (storage.extents == Extents::Uniform) put(" UNIFORM");
        if (storage.uniformSize) { put(" SIZE "); size(*storage.uniformSize); }
      }
      if (storage.segmentAuto) put(*storage.segmentAuto ? " SEGMENT SPACE MANAGEMENT AUTO" : " SEGMENT SPACE MANAGEMENT MANUAL");
      if (storage.flashback) put(*storage.flashback ? " FLASHBACK ON" : " FLASHBACK OFF");
      if (storage.retention) put(*storage.retention ? " RETENTION GUARANTEE" : " RETENTION NOGUARANTEE");
      break;
    case Action::Drop:
      if (storage.includingContents) put(" INCLUDING CONTENTS");
      if (storage.removeFiles) put(*storage.removeFiles ? " AND DATAFILES" : " KEEP DATAFILES");
      if (storage.cascadeConstraints) put(" CASCADE CONSTRAINTS");
      break;
    case Action::AddFile: put(storage.tempfile ? " ADD TEMPFILE" : " ADD DATAFILE"); files(); break;
    case Action::DropFile: put(storage.tempfile ? " DROP TEMPFILE " : " DROP DATAFILE "); reference(); break;
    case Action::Rename: put(" RENAME TO "); requiredName(storage.rename); break;
    case Action::Resize: put(" RESIZE "); requiredSize(storage.size); break;
    case Action::Autoextend: autoextend(storage.autoextend); break;
    case Action::Shrink:
      put(" SHRINK SPACE");
      if (storage.size) { put(" KEEP "); size(*storage.size); }
      break;
    case Action::Coalesce: put(" COALESCE"); break;
    case Action::Group: group(); break;
    case Action::Retention: put(storage.retention == true ? " RETENTION GUARANTEE" : " RETENTION NOGUARANTEE"); break;
    case Action::Logging: put(storage.logging == true ? " LOGGING" : " NOLOGGING"); break;
    case Action::Status: state(); break;
    default: fail("invalid Oracle storage operation", DiagnosticCode::InvalidQueryShape);
    }
  }
  void table(const ModelStatement &q, std::size_t index) {
    if (index >= q.tables.size())
      fail("invalid table reference", DiagnosticCode::InvalidQueryShape);
    const auto &t = q.tables[index];
    if (t.spannerChangeRead)
      fail("Spanner change streams require their native streaming request");
    if (t.mysqlDual) {
      if (!mysql() || dialect != program.sourceDialect) fail("DUAL requires MySQL event schedule semantics");
      put("DUAL");
      return;
    }
    if (t.pseudo)
      fail("pseudo-table cannot be a FROM source");
    if (const auto &series = t.integerSeries) {
      if ((!pg() && !mssql()) || program.sourceDialect != dialect || t.alias.empty() ||
          !t.definition || t.definition->columns.size() != 1 ||
          (series->bits != 32 && series->bits != 64) || series->step == 0)
        fail("invalid portable integer series", DiagnosticCode::InvalidQueryShape);
      const auto &output = t.definition->columns.front().name;
      const bool wrapped = mssql() && output != "value";
      if (wrapped) {
        put("(SELECT [value] AS ");
        identifier(output);
        put(" FROM ");
      }
      put(pg() ? "pg_catalog.generate_series(" : "GENERATE_SERIES(");
      const auto bound = [&](const auto &value) {
        if (series->bits == 32 && value && (*value < std::numeric_limits<std::int32_t>::min() ||
                                           *value > std::numeric_limits<std::int32_t>::max()))
          fail("integer series argument exceeds its type", DiagnosticCode::InvalidQueryShape);
        put("CAST(");
        put(value ? std::to_string(*value) : "NULL");
        put(series->bits == 64 ? " AS BIGINT)" : " AS INT)");
      };
      bound(series->start);
      put(", ");
      bound(series->stop);
      put(", ");
      bound(series->step);
      put(wrapped ? ")) AS " : ") AS ");
      identifier(t.alias);
      if (pg()) {
        put("(");
        identifier(output);
        put(")");
      }
      return;
    }
    if (t.pivot && pg() && program.sourceDialect==Dialect::PostgreSQL) {
      postgresPivot(q,t);
      return;
    }
    if (t.unpivot && pg() && program.sourceDialect==Dialect::PostgreSQL) {
      postgresUnpivot(q,t);
      return;
    }
    if (t.derbyTableFunction)
      fail("Derby table functions require the original statement");
    if (t.firebirdProcedure) {
      if (!firebird() || program.sourceDialect != Dialect::Firebird)
        fail("Firebird selectable procedures require native row-source semantics");
      name(t.name);
      if (!t.firebirdProcedure->arguments.empty()) {
        put("(");
        separated(t.firebirdProcedure->arguments, [&](auto id) { expr(q, id, ExpressionRoot::Delimited); });
        put(")");
      }
      if (!t.alias.empty()) {
        put(" AS ");
        identifier(t.alias);
      }
      return;
    }
    if (t.trinoUnnest) {
      const auto &unnest = t.trinoUnnest->syntax;
      const auto &elementTypes = t.trinoUnnest->postgresElementTypes;
      const bool postgresZip = !elementTypes.empty() && pg() &&
          program.sourceDialect == Dialect::PostgreSQL && usesCoreSqlGrammar(targetExtension);
      const bool nativeUnnest = elementTypes.empty() && trino() && program.sourceDialect == Dialect::Trino;
      if (!nativeUnnest && !postgresZip)
        fail("Trino UNNEST requires native row-source semantics");
      if (unnest.arguments.empty() || (t.alias.empty() && !t.columnAliases.empty()))
        fail("invalid Trino UNNEST row source", DiagnosticCode::InvalidQueryShape);
      if (postgresZip) {
        if (elementTypes.size() != unnest.arguments.size() || t.alias.empty() ||
            t.columnAliases.size() != unnest.arguments.size() + std::size_t(unnest.withOrdinality))
          fail("the PostgreSQL UNNEST mapping requires explicit output names", DiagnosticCode::InvalidQueryShape);
        const bool zip = unnest.arguments.size() > 1;
        if (zip) put("ROWS FROM (");
        for (std::size_t i = 0; i < unnest.arguments.size(); ++i) {
          if (i) put(", ");
          const auto argument = unnest.arguments[i];
          const auto &element = elementTypes[i];
          if (element != "BOOLEAN" && element != "SMALLINT" && element != "INTEGER" && element != "BIGINT" &&
              element != "BYTEA")
            fail("invalid PostgreSQL UNNEST array element type", DiagnosticCode::InvalidQueryShape);
          put("pg_catalog.unnest(");
          const bool cast = expression(q, argument).kind == ExprKind::ArrayConstructor;
          if (cast) put("CAST(");
          expr(q, argument, ExpressionRoot::Delimited);
          if (cast) { put(" AS "); put(element == "BYTEA" ? "pg_catalog.bytea" : element); put("[])"); }
          put(")");
        }
        if (zip) put(")");
      } else {
        put("UNNEST(");
        separated(unnest.arguments, [&](auto argument) { expr(q, argument, ExpressionRoot::Delimited); });
        put(")");
      }
      if (unnest.withOrdinality) put(" WITH ORDINALITY");
      if (!t.alias.empty()) {
        put(" AS ");
        identifier(t.alias);
        if (!t.columnAliases.empty()) {
          put("(");
          separated(t.columnAliases, [&](const auto &column) { identifier(column); });
          put(")");
        }
      }
      return;
    }
    if (t.snowflakeFlatten)
      fail("Snowflake FLATTEN SQL generation requires native row-source support");
    if (t.h2RowFunction) {
      if (dialect != Dialect::H2 || program.sourceDialect != dialect)
        fail("H2 row functions require native row-source semantics");
      const auto &function = *t.h2RowFunction;
      if (function.rangeSchema) {
        identifier(*function.rangeSchema);
        put(".");
      }
      put(h2RowFunctionName(function.kind));
      put("(");
      if (h2TypedTable(function.kind)) {
        if (function.columns.empty() || function.columns.size() != function.arguments.size() ||
            function.withOrdinality || function.rangeSchema)
          fail("invalid H2 typed table declaration", DiagnosticCode::InvalidQueryShape);
        for (std::size_t i = 0; i < function.columns.size(); ++i) {
          if (i) put(", ");
          const auto &column = function.columns[i];
          identifier(column.name);
          put(" ");
          type(*column.type);
          put(" = ");
          expr(q, function.arguments[i]);
        }
      } else {
        separated(function.arguments, [&](const auto &argument) { expr(q, argument); });
      }
      put(")");
      if (function.withOrdinality) put(" WITH ORDINALITY");
      if (!t.alias.empty()) {
        put(" AS ");
        identifier(t.alias);
        if (!t.columnAliases.empty()) {
          put("(");
          separated(t.columnAliases, [&](const auto &column) { identifier(column); });
          put(")");
        }
      }
      return;
    }
    if (t.oracleRowSource) {
      const auto &row = t.oracleRowSource->syntax;
      if (!oracle() || program.sourceDialect != Dialect::Oracle || program.sourceExtension != targetExtension)
        fail("Oracle row sources need native table function and collection semantics");
      const bool wrapper = row.form == OracleRowSource::Form::Collection;
      if (wrapper) put("TABLE(");
      const auto &input = q.expressions.at(row.value);
      if (wrapper && input.kind == ExprKind::Subquery) expressionQuery(input.query);
      else expr(q, row.value);
      if (wrapper) put(")");
      if (!t.alias.empty()) {
        put(" ");
        identifier(t.alias);
      }
      return;
    }
    if (t.postgresTableFunction) {
      if (!pg() || program.sourceDialect != Dialect::PostgreSQL)
        fail("PostgreSQL functions in FROM require native row-source semantics");
      const auto &function = *t.postgresTableFunction;
      if (function.members.empty() || (!function.rowsFrom && function.members.size() != 1))
        fail("invalid PostgreSQL function members", DiagnosticCode::InvalidQueryShape);
      const auto columns = [&](const auto &items) {
        put("(");
        separated(items, [&](const auto &column) {
          identifier(column.name);
          put(" ");
          type(column.type);
        });
        put(")");
      };
      if (t.sourceLateralKeyword) put("LATERAL ");
      if (function.rowsFrom) put("ROWS FROM(");
      separated(function.members, [&](const auto &member) {
        expr(q, member.call);
        if (function.rowsFrom && !member.columns.empty()) {
          put(" AS ");
          columns(member.columns);
        }
      });
      if (function.rowsFrom) put(")");
      if (function.withOrdinality) put(" WITH ORDINALITY");
      const auto &typed = function.members.front().columns;
      if (!t.inferredFunctionAlias || (!function.rowsFrom && !typed.empty()) || !t.columnAliases.empty()) {
        put(" AS ");
        if (!t.inferredFunctionAlias) identifier(t.alias);
        if (!function.rowsFrom && !typed.empty()) columns(typed);
        if (!t.columnAliases.empty()) {
          put("(");
          separated(t.columnAliases, [&](const auto &column) { identifier(column); });
          put(")");
        }
      }
      return;
    }
    if (t.postgresFunction!=PostgresRowFunction::None) {
      if (t.sourceLateralKeyword) put("LATERAL ");
      if (!pg() || program.sourceDialect!=Dialect::PostgreSQL || !t.query || t.alias.empty())
        fail("set-returning function requires compatible PostgreSQL semantics");
      const auto &rows=query(t.query);
      if (rows.projections.size()!=1 || rows.projections.front().alias.empty())
        fail("set-returning function has an incomplete output shape",DiagnosticCode::InvalidQueryShape);
      const auto &projection=rows.projections.front();
      expr(rows,projection.expression);
      if (t.ordinalityColumn) put(" WITH ORDINALITY");
      const auto defaultAlias=t.postgresFunction==PostgresRowFunction::Unnest?"unnest":"generate_series";
      const bool omitAlias=t.sourceFunctionColumnAliases && t.inferredFunctionAlias && t.alias==defaultAlias;
      const auto effectiveColumn=omitAlias?std::string(defaultAlias):t.alias;
      auto aliases=t.sourceFunctionColumnAliases.value_or(t.ordinalityColumn?2:1);
      if((!aliases && projection.alias!=effectiveColumn) || (t.ordinalityColumn && *t.ordinalityColumn!="ordinality" && aliases<2))
        aliases=t.ordinalityColumn?2:1;
      if(aliases>2 || (aliases==2 && !t.ordinalityColumn))
        fail("invalid PostgreSQL function column alias count",DiagnosticCode::InvalidQueryShape);
      if(!omitAlias || aliases) {
        put(" AS ");identifier(t.alias);
      }
      if(aliases) {
        put("(");identifier(projection.alias);
        if (aliases==2) {put(", ");identifier(*t.ordinalityColumn);}
        put(")");
      }
      return;
    }
    if (t.sqlServerFunction) {
      if (!mssql() || program.sourceDialect != dialect)
        fail("SQL Server table-valued functions require native row-source semantics");
      const auto &function = *t.sqlServerFunction;
      const auto builtin = sqlServerRowFunctionName(function.kind);
      if (function.kind != SqlServerRowFunction::XmlNodes && !builtin.empty() && !t.columnAliases.empty())
        fail("built-in SQL Server table functions do not accept output column alias lists");
      if (function.kind == SqlServerRowFunction::XmlNodes) {
        if (!function.xmlReceiver || t.alias.empty() || t.columnAliases.size() != 1 ||
            function.arguments.size() != 1 || q.expressions.at(function.arguments.front()).kind != ExprKind::String)
          fail("invalid SQL Server XML nodes row source", DiagnosticCode::InvalidQueryShape);
        expr(q, function.xmlReceiver);
        put(".nodes");
      } else if (builtin.empty()) name(t.name);
      else put(builtin);
      put("(");
      if (const auto &fts = function.fullText) {
        using Target = SqlServerFullTextTarget;
        const auto property = fts->target.target == Target::Property;
        const auto list = fts->target.target == Target::Columns;
        const auto all = fts->target.target == Target::AllColumns;
        if (!sqlServerRankedFullText(function.kind) || fts->relation.empty() || fts->relation.size() > 4 ||
            fts->relation.back().empty() || (fts->relation.size() == 4 && !fts->relation.front().empty()) ||
            function.arguments.size() != 1u + std::size_t(fts->language) + std::size_t(fts->limit) ||
            (all ? !fts->columns.empty() : list ? fts->columns.empty() : fts->columns.size() != 1) ||
            property != fts->target.property.has_value())
          fail("invalid SQL Server ranked full-text row source", DiagnosticCode::InvalidQueryShape);
        for (std::size_t i = 0; i < fts->relation.size(); ++i) {
          if (i) put(".");
          if (!fts->relation[i].empty()) identifier(fts->relation[i]);
        }
        put(", ");
        if (all) {
          put("*");
        } else if (property) {
          put("PROPERTY(");
          identifier(fts->columns.front().name);
          put(", ");
          literal(fts->target.property->name, fts->target.property->unicodeString);
          put(")");
        } else {
          if (list) put("(");
          separated(fts->columns, [&](const auto &column) { identifier(column.name); });
          if (list) put(")");
        }
        put(", ");
        expr(q, function.arguments.front());
        if (fts->language) {
          put(", LANGUAGE ");
          expr(q, function.arguments.at(1));
        }
        if (fts->limit) {
          put(", ");
          expr(q, function.arguments.back());
        }
      } else {
        separated(function.arguments, [&](const auto id) { expr(q, id); });
      }
      put(")");
      if (!function.columns.empty()) {
        put(" WITH (");
        separated(function.columns, [&](const auto &column) {
          identifier(column.name);
          put(" ");
          type(column.type);
          if (column.path) {
            if (q.expressions.at(column.path).kind != ExprKind::String)
              fail("OPENJSON output path must be a string literal", DiagnosticCode::InvalidQueryShape);
            put(" ");
            expr(q, column.path);
          }
          if (column.asJson) put(" AS JSON");
        });
        put(")");
      }
    } else if (t.postgresJsonTable) {
      if (!pg() || program.sourceDialect != dialect)
        fail("PostgreSQL JSON_TABLE requires native path evaluation and row expansion");
      const auto &json = *t.postgresJsonTable;
      if (t.sourceLateralKeyword) put("LATERAL ");
      put("JSON_TABLE(");
      expr(q, json.document);
      postgresJsonFormat(json.format);
      put(", ");
      literal(json.path);
      if (json.pathName) {
        put(" AS ");
        identifier(*json.pathName);
      }
      if (!json.passing.empty()) {
        put(" PASSING ");
        separated(json.passing, [&](const auto &argument) {
          expr(q, argument.value);
          postgresJsonFormat(argument.declaration.format);
          put(" AS ");
          identifier(argument.declaration.name);
        });
      }
      postgresJsonColumns(q, json.columns, 0);
      postgresJsonResponse(q, json.onError, " ON ERROR");
      put(")");
    } else if (t.sqliteJsonWalk) {
      if (!sqlite() || program.sourceDialect != dialect)
        fail("SQLite JSON walkers require the native virtual-table semantics");
      tableName(t);
      if (t.sqliteJsonWalk->explicitCall) {
        put("(");
        separated(t.sqliteJsonWalk->arguments, [&](const auto argument) { expr(q, argument); });
        put(")");
      }
    } else if (t.jsonTable) {
      if (dialect != Dialect::MySQL || program.sourceDialect != dialect || t.alias.empty())
        fail("JSON_TABLE requires a native MySQL document and relation alias");
      put("JSON_TABLE(");
      expr(q, t.jsonTable->document);
      put(", ");
      literal(t.jsonTable->path);
      jsonTableColumns(t.jsonTable->columns, 0);
      put(")");
    } else if (t.name.empty()) {
      if (t.sourceLateralKeyword && pg()) put("LATERAL ");
      put("(");
      statement(t.query);
      put(")");
    } else
      tableName(t);
    if (t.oracleFlashback) {
      if (!oracle() || program.sourceDialect != dialect)
        fail("Oracle flashback requires native historical row-source semantics");
      const auto &flashback = *t.oracleFlashback;
      const auto unit = [&](OracleFlashbackUnit value) {
        put(value == OracleFlashbackUnit::Scn ? " SCN " : " TIMESTAMP ");
      };
      if (flashback.versions) {
        const auto &range = *flashback.versions;
        put(" VERSIONS BETWEEN");
        unit(range.unit);
        if (range.lower) expr(q, range.lower);
        else put("MINVALUE");
        put(" AND ");
        if (range.upper) expr(q, range.upper);
        else put("MAXVALUE");
      }
      if (flashback.asOf) {
        put(" AS OF");
        unit(flashback.asOf->unit);
        expr(q, flashback.asOf->value);
      }
    }
    if (t.doltRevision)
      fail("Dolt table revisions require the original versioned row source");
    if (t.snowflakeTimeTravel)
      fail("Snowflake Time Travel requires the original historical row source");
    if (t.hsqlDbHistory) {
      if (dialect != Dialect::HsqlDb || program.sourceDialect != dialect)
        fail("HyperSQL system-time reads need native history semantics");
      const auto &history = *t.hsqlDbHistory;
      put(" FOR SYSTEM_TIME ");
      switch (history.mode) {
      case HsqlDbHistoricalReadMode::AsOf: put("AS OF "); break;
      case HsqlDbHistoricalReadMode::FromTo: put("FROM "); break;
      case HsqlDbHistoricalReadMode::Between: put("BETWEEN "); break;
      }
      expr(q, history.lower);
      if (history.upper) {
        put(history.mode == HsqlDbHistoricalReadMode::FromTo ? " TO " : " AND ");
        expr(q, history.upper);
      }
    }
    if (t.rowMatch) rowMatch(*t.rowMatch);
    std::string inputAlias=t.alias;
    if (t.pivot) inputAlias=t.pivot->inputAlias.value_or(std::string{});
    if (t.unpivot) inputAlias=t.unpivot->inputAlias.value_or(std::string{});
    if (t.name.empty() && t.query && inputAlias.empty() && !sqlite() && !oracle() && !pg() && !trino())
      fail("target requires an explicit derived table alias");
    if (!inputAlias.empty()) {
      put(oracle() ? " " : " AS ");
      identifier(inputAlias);
    }
    if (t.tiDbSnapshot) {
      if (dialect != Dialect::TiDB || program.sourceDialect != dialect)
        fail("TiDB stale reads require the native historical snapshot");
      put(" AS OF TIMESTAMP ");
      expr(q, t.tiDbSnapshot->timestamp);
    }
    indexHints(t);
    sqlServerTableHints(t);
    if (!t.columnAliases.empty()) {
      if (!allowsDerivedColumnAliases(dialect) || inputAlias.empty() ||
          (!t.sqlServerFunction && !t.postgresJsonTable && (!t.query || !t.name.empty())))
        fail("target does not support this derived table column alias list");
      if (dialect != program.sourceDialect && !pg() &&
          (!t.definition || !t.definition->arityKnown || t.definition->columns.size() != t.columnAliases.size()))
        fail("target requires one derived alias per column; source has a partial alias list");
      put(" (");
      separated(t.columnAliases, [&](const auto &name) { identifier(name); });
      put(")");
    }
    if (t.sampling) {
      if (!pg() || program.sourceDialect!=Dialect::PostgreSQL || t.query ||
          t.sampling->milliPercent>TableSampling::full)
        fail("TABLESAMPLE requires native PostgreSQL scan and sampling semantics");
      put(t.sampling->method == TableSamplingMethod::System ? " TABLESAMPLE SYSTEM (" : " TABLESAMPLE BERNOULLI (");
      put(tableSamplePercent(t.sampling->milliPercent));
      put(")");
      if (t.sampling->repeatable) {
        put(" REPEATABLE (");
        put(std::to_string(*t.sampling->repeatable));
        put(")");
      }
    }
    if (t.pivot) pivot(q, *t.pivot);
    if (t.unpivot) unpivot(q,*t.unpivot);
  }
  void rowMatch(const ModelRowMatch &match) {
    if (!oracle() || dialect!=program.sourceDialect ||
        (match.comparison!="=" && match.comparison!="<>" && match.comparison!="<" &&
         match.comparison!=">" && match.comparison!="<=" && match.comparison!=">=") ||
        (!match.nullOrdering.empty() && match.nullOrdering!="FIRST" && match.nullOrdering!="LAST"))
      fail("MATCH_RECOGNIZE requires native Oracle row pattern semantics");
    put(" MATCH_RECOGNIZE (");
    if (match.partition) {
      put("PARTITION BY ");
      identifier(*match.partition);
      put(" ");
    }
    put("ORDER BY ");
    identifier(match.order);
    put(match.descending?" DESC":" ASC");
    if (!match.nullOrdering.empty()) {
      put(" NULLS ");
      put(match.nullOrdering);
    }
    put(" MEASURES COUNT(*) AS ");
    identifier(match.measure);
    put(" ONE ROW PER MATCH AFTER MATCH SKIP PAST LAST ROW PATTERN (");
    identifier(match.variable);
    put("+) DEFINE ");
    identifier(match.variable);
    put(" AS ");
    identifier(match.variable);
    put(".");
    identifier(match.testColumn);
    put(" ");
    put(match.comparison);
    put(" ");
    put(std::to_string(match.threshold));
    put(")");
  }
  void postgresTransformSource(const ModelTable &table,std::string_view alias,std::size_t width) {
    put(" FROM (");
    if (table.name.empty()) statement(table.query);
    else {
      put("SELECT * FROM ");
      tableName(table);
    }
    put(") AS ");
    identifier(std::string(alias));
    put(" (");
    for (std::size_t i=0;i<width;++i) {
      if (i) put(", ");
      identifier("__nvd_col_"+std::to_string(i));
    }
    put(")");
  }
  void postgresPivot(const ModelStatement &query,const ModelTable &table) {
    const auto &shape=*table.pivot;
    if (table.sampling || !shape.relationAlias || !table.pivotInput || !table.definition ||
        !table.definition->complete || shape.axisOrdinals.empty() || shape.buckets.empty() ||
        table.definition->columns.size()!=shape.groupingOrdinals.size()+shape.buckets.size())
      fail("Calcite PIVOT emission needs resolved columns and an output alias");
    const auto aggregate=asciiUpper(shape.aggregate);
    if (aggregate!="COUNT" && aggregate!="SUM" && aggregate!="MIN" && aggregate!="MAX" && aggregate!="AVG")
      fail("unsupported PostgreSQL PIVOT aggregate");
    if (!shape.argumentOrdinal && aggregate!="COUNT")
      fail("PostgreSQL PIVOT aggregate is missing its input",DiagnosticCode::InvalidQueryShape);
    constexpr auto source="__nvd_pivot_input";
    const auto field=[&](std::size_t ordinal) {
      if (ordinal>=table.pivotInput->columns.size())
        fail("invalid PostgreSQL PIVOT input ordinal",DiagnosticCode::InvalidQueryShape);
      identifier(source);
      put(".");
      identifier("__nvd_col_"+std::to_string(ordinal));
    };
    put("(SELECT ");
    for (std::size_t i=0;i<shape.groupingOrdinals.size();++i) {
      field(shape.groupingOrdinals[i]);
      put(" AS ");
      identifier(table.definition->columns[i].name);
      put(", ");
    }
    for (std::size_t i=0;i<shape.buckets.size();++i) {
      const auto &bucket=shape.buckets[i];
      if (i) put(", ");
      put("pg_catalog.");
      put(aggregate);
      put("(");
      if (shape.argumentOrdinal) field(*shape.argumentOrdinal);
      else put("*");
      put(") FILTER (WHERE ");
      if (bucket.values.size()!=shape.axisOrdinals.size())
        fail("invalid PostgreSQL PIVOT bucket width",DiagnosticCode::InvalidQueryShape);
      for (std::size_t j=0;j<bucket.values.size();++j) {
        if (j) put(" AND ");
        field(shape.axisOrdinals[j]);
        put(" = ");
        expr(query,bucket.values[j]);
      }
      put(") AS ");
      identifier(table.definition->columns[shape.groupingOrdinals.size()+i].name);
    }
    postgresTransformSource(table,source,table.pivotInput->columns.size());
    put(" GROUP BY ");
    if (shape.groupingOrdinals.empty()) put("()");
    else separated(shape.groupingOrdinals,field);
    put(") AS ");
    identifier(*shape.relationAlias);
  }
  void postgresUnpivot(const ModelStatement &query,const ModelTable &table) {
    const auto &shape=*table.unpivot;
    if (!table.query || table.sampling || !shape.relationAlias || !table.unpivotInput ||
        !table.definition || !table.definition->complete || shape.measures.empty() ||
        shape.descriptors.empty() || shape.inputOrdinals.empty() || shape.inputOrdinals.size()!=shape.inputs.size())
      fail("Calcite UNPIVOT emission needs a derived input with resolved columns");
    const std::string source="__nvd_unpivot_input",values="__nvd_unpivot_values";
    const auto sourceColumn=[&](std::size_t ordinal) { return "__nvd_col_"+std::to_string(ordinal); };
    const auto field=[&](const std::string &alias,const std::string &column) {
      identifier(alias);
      put(".");
      identifier(column);
    };
    put("(SELECT ");
    for (auto ordinal:shape.retainedOrdinals) {
      field(source,sourceColumn(ordinal));
      put(" AS ");
      identifier(table.unpivotInput->columns.at(ordinal).name);
      put(", ");
    }
    for (const auto &label:shape.descriptors) {
      field(values,label);
      put(", ");
    }
    separated(shape.measures,[&](const auto &measure) { field(values,measure); });
    postgresTransformSource(table,source,table.unpivotInput->columns.size());
    put(" CROSS JOIN LATERAL (VALUES ");
    for (std::size_t i=0;i<shape.inputs.size();++i) {
      const auto &input=shape.inputs[i];
      if (shape.inputOrdinals[i].size()!=shape.measures.size() || input.columns.size()!=shape.measures.size() ||
          (!input.labels.empty() && input.labels.size()!=shape.descriptors.size()))
        fail("invalid Calcite UNPIVOT row mapping",DiagnosticCode::InvalidQueryShape);
      if (i) put(", ");
      put("(");
      const auto defaultLabel=input.labels.empty()?unpivotDefaultLabel(input.columns):std::string{};
      for (std::size_t j=0;j<shape.descriptors.size();++j) {
        put("CAST(");
        if (input.labels.empty()) literal(defaultLabel);
        else expr(query,input.labels[j]);
        put(" AS text), ");
      }
      separated(shape.inputOrdinals[i],[&](auto ordinal) { field(source,sourceColumn(ordinal)); });
      put(")");
    }
    put(") AS ");
    identifier(values);
    put(" (");
    for (const auto &label:shape.descriptors) {
      identifier(label);
      put(", ");
    }
    separated(shape.measures,[&](const auto &measure) { identifier(measure); });
    put(")");
    if (!shape.includeNulls.value_or(false)) {
      put(" WHERE ");
      for (std::size_t i=0;i<shape.measures.size();++i) {
        if (i) put(" OR ");
        field(values,shape.measures[i]);
        put(" IS NOT NULL");
      }
    }
    put(") AS ");
    identifier(*shape.relationAlias);
  }
  void unpivot(const ModelStatement &query,const ModelUnpivot &unpivot) {
    if (dialect!=program.sourceDialect || (!oracle() && !mssql()))
      fail("UNPIVOT requires an explicit target mapping");
    if (unpivot.inputs.empty() || unpivot.measures.empty() || unpivot.descriptors.empty() ||
        (mssql() && (!unpivot.relationAlias || unpivot.includeNulls ||
                     unpivot.measures.size()!=1 || unpivot.descriptors.size()!=1)))
      fail("invalid UNPIVOT model",DiagnosticCode::InvalidQueryShape);
    const auto names=[&](const std::vector<std::string> &columns) {
      if (columns.size()>1) put("(");
      separated(columns,[&](const auto &column) { identifier(column); });
      if (columns.size()>1) put(")");
    };
    put(" UNPIVOT");
    if (unpivot.includeNulls)
      put(*unpivot.includeNulls?" INCLUDE NULLS":" EXCLUDE NULLS");
    put(" (");
    names(unpivot.measures);
    put(" FOR ");
    names(unpivot.descriptors);
    put(" IN (");
    separated(unpivot.inputs,[&](const auto &input) {
      if (input.columns.size()!=unpivot.measures.size()) fail("invalid UNPIVOT input tuple");
      names(input.columns);
      if (!input.labels.empty()) {
        if (!oracle() || input.labels.size()!=unpivot.descriptors.size()) fail("invalid UNPIVOT label tuple");
        put(" AS ");
        if (input.labels.size()>1) put("(");
        separated(input.labels,[&](auto label) { expr(query,label); });
        if (input.labels.size()>1) put(")");
      }
    });
    put("))");
    if (unpivot.relationAlias) {
      put(oracle()?" ":" AS ");
      identifier(*unpivot.relationAlias);
    }
  }
  void pivot(const ModelStatement &q, const ModelPivot &pivot) {
    if (dialect != program.sourceDialect || (!oracle() && !mssql()))
      fail("PIVOT requires proven target grouping and output column semantics");
    const auto &fn = pivot.aggregate;
    if ((fn != "SUM" && fn != "AVG" && fn != "MIN" && fn != "MAX" && fn != "COUNT" &&
         !(mssql() && fn == "COUNT_BIG")) || pivot.axes.size()!=1 || pivot.buckets.empty() ||
        (pivot.argument.empty() && !(oracle() && fn == "COUNT")) ||
        (mssql() && (!pivot.relationAlias || pivot.aggregateAlias)))
      fail("invalid PIVOT model", DiagnosticCode::InvalidQueryShape);
    put(" PIVOT (");
    put(fn);
    put("(");
    if (pivot.argument.empty()) put("*");
    else name(pivot.argument);
    put(")");
    if (pivot.aggregateAlias) { put(" AS "); identifier(*pivot.aggregateAlias); }
    put(" FOR ");
    identifier(pivot.axes.front());
    put(" IN (");
    separated(pivot.buckets, [&](const auto &bucket) {
      if (mssql()) {
        if (!bucket.name || !bucket.values.empty()) fail("invalid SQL Server PIVOT output column");
        identifier(*bucket.name);
      } else {
        if (bucket.values.size()!=1) fail("Oracle PIVOT needs a static IN value");
        expr(q,bucket.values.front());
        if (bucket.name) { put(" AS "); identifier(*bucket.name); }
      }
    });
    put("))");
    if (pivot.relationAlias) {
      put(oracle() ? " " : " AS ");
      identifier(*pivot.relationAlias);
    }
  }
  void postgresJsonFormat(PostgresJsonFormat format) {
    if (format == PostgresJsonFormat::Default) return;
    put(" FORMAT JSON");
    if (format == PostgresJsonFormat::JsonUtf8) put(" ENCODING UTF8");
  }
  void postgresJsonResponse(const ModelStatement &q, const PostgresJsonBehavior &behavior, const char *event) {
    using Response = PostgresJsonResponse;
    switch (behavior.response) {
    case Response::Unspecified: return;
    case Response::Null: put(" NULL"); break;
    case Response::Error: put(" ERROR"); break;
    case Response::Default: put(" DEFAULT "); expr(q, behavior.fallback); break;
    case Response::True: put(" TRUE"); break;
    case Response::False: put(" FALSE"); break;
    case Response::Unknown: put(" UNKNOWN"); break;
    case Response::EmptyArray: put(" EMPTY ARRAY"); break;
    case Response::EmptyObject: put(" EMPTY OBJECT"); break;
    }
    put(event);
  }
  void postgresJsonColumns(const ModelStatement &q,
      const std::vector<BasicPostgresJsonTableColumn<std::string, std::vector<std::string>>> &columns,
      std::size_t depth) {
    using Kind = JsonTableColumnKind;
    using Wrapper = PostgresJsonWrapper;
    if (columns.empty()) fail("JSON_TABLE requires at least one column", DiagnosticCode::InvalidQueryShape);
    if (depth >= 128)
      fail("JSON_TABLE column nesting exceeds output limit", DiagnosticCode::ResourceLimit);
    put(" COLUMNS (");
    separated(columns, [&](const auto &column) {
      if (column.kind == Kind::Nested) {
        if (!column.path) fail("NESTED PATH requires a path literal", DiagnosticCode::InvalidQueryShape);
        put("NESTED PATH ");
        literal(*column.path);
        if (column.pathName) {
          put(" AS ");
          identifier(*column.pathName);
        }
        postgresJsonColumns(q, column.children, depth + 1);
        return;
      }
      if (!column.name) fail("JSON_TABLE column lacks a name", DiagnosticCode::InvalidQueryShape);
      identifier(*column.name);
      if (column.kind == Kind::Ordinality) {
        put(" FOR ORDINALITY");
        return;
      }
      put(" ");
      type(column.type);
      if (column.kind == Kind::Exists) put(" EXISTS");
      postgresJsonFormat(column.format);
      if (column.path) {
        put(" PATH ");
        literal(*column.path);
      }
      switch (column.wrapper) {
      case Wrapper::Default: break;
      case Wrapper::Without: put(" WITHOUT WRAPPER"); break;
      case Wrapper::Conditional: put(" WITH CONDITIONAL WRAPPER"); break;
      case Wrapper::Unconditional: put(" WITH UNCONDITIONAL WRAPPER"); break;
      }
      if (column.quotes == PostgresJsonQuotes::Keep) put(" KEEP QUOTES");
      if (column.quotes == PostgresJsonQuotes::Omit) put(" OMIT QUOTES");
      postgresJsonResponse(q, column.onEmpty, " ON EMPTY");
      postgresJsonResponse(q, column.onError, " ON ERROR");
    });
    put(")");
  }
  void jsonTableColumns(const std::vector<BasicJsonTableColumn<std::string,std::vector<std::string>>> &columns,
                        std::size_t depth) {
    if (columns.empty() || depth >= options.maxNesting)
      fail("invalid or over-budget JSON_TABLE column structure", DiagnosticCode::ResourceLimit);
    auto response = [&](const JsonTableResponse &behavior, const char *event) {
      switch (behavior.kind) {
      case JsonTableResponseKind::Unspecified: return;
      case JsonTableResponseKind::Null: put(" NULL"); break;
      case JsonTableResponseKind::Error: put(" ERROR"); break;
      case JsonTableResponseKind::Default: put(" DEFAULT "); literal(behavior.json); break;
      }
      put(event);
    };
    put(" COLUMNS (");
    separated(columns, [&](const auto &column) {
      tick();
      if (column.kind == JsonTableColumnKind::Nested) {
        put("NESTED PATH ");
        literal(column.path);
        jsonTableColumns(column.children, depth + 1);
        return;
      }
      if (!column.name) fail("JSON_TABLE output column name is missing", DiagnosticCode::InvalidQueryShape);
      identifier(*column.name);
      if (column.kind == JsonTableColumnKind::Ordinality) {
        put(" FOR ORDINALITY");
        return;
      }
      put(" ");
      type(column.type);
      put(column.kind == JsonTableColumnKind::Exists ? " EXISTS PATH " : " PATH ");
      literal(column.path);
      response(column.onEmpty, " ON EMPTY");
      response(column.onError, " ON ERROR");
    });
    put(")");
  }
  void relation(const ModelStatement &q, RelationId root) {
    struct Action {
      RelationId relation = 0;
      ExprId expression = 0;
      std::string text;
      bool allowComma = true;
    };
    std::vector<Action> work{{root, 0, {}}};
    auto text = [&](std::string t) { work.push_back({0, 0, std::move(t)}); };
    while (!work.empty()) {
      tick();
      auto a = std::move(work.back());
      work.pop_back();
      if (a.expression) {
        expr(q, a.expression, ExpressionRoot::Delimited);
        continue;
      }
      if (!a.relation) {
        put(a.text);
        continue;
      }
      if (a.relation > q.relations.size())
        fail("invalid relation reference", DiagnosticCode::InvalidQueryShape);
      const auto &r = q.relations[a.relation - 1];
      if (!r.left) {
        table(q, r.table);
        continue;
      }
      if (!r.right)
        fail("join missing right operand", DiagnosticCode::InvalidQueryShape);
      const bool nativeTrino = trino() && program.sourceDialect == Dialect::Trino;
      const bool nativeComma = r.comma && (nativeTrino || (pg() && program.sourceDialect == Dialect::PostgreSQL));
      const bool sqliteSource = program.sourceDialect == Dialect::SQLite;
      const bool sqliteComma = sqlite() && sqliteSource && r.comma;
      if (sqliteSource && !sqlite() && ((r.comma && (r.condition || !r.usingColumns.empty())) ||
          (!r.natural && r.join != JoinKind::Cross && !r.condition && r.usingColumns.empty())))
        fail("SQLite join precedence or omitted condition requires a target rewrite");
      if(nativeComma) {
        if(!a.allowComma || r.join!=JoinKind::Cross || r.condition || r.natural || !r.usingColumns.empty())
          fail("comma source list cannot be used as a joined-table operand",DiagnosticCode::InvalidQueryShape);
        work.push_back({r.right,0,{}});text(", ");work.push_back({r.left,0,{}});
        continue;
      }
      const bool sourceInner=pg() && program.sourceDialect==Dialect::PostgreSQL &&
          r.sourceJoinKind==JoinKind::Inner && r.join==JoinKind::Cross && r.lateral &&
          !r.implicitLateral && !r.condition && !r.natural && r.usingColumns.empty();
      std::string join;
      if (r.fixedOrder && sqlite() && sqliteSource && r.join == JoinKind::Cross) {
        join = "CROSS JOIN";
      } else if (r.fixedOrder) {
        if (!mysql() || (r.lateral && !r.implicitLateral) || r.join != JoinKind::Inner || r.natural)
          fail("fixed join order requires a native STRAIGHT_JOIN");
        join = "STRAIGHT_JOIN";
      } else if (r.lateral && !r.implicitLateral && !nativeTrino) {
        const bool postgresPredicate = pg() && program.sourceDialect == Dialect::PostgreSQL;
        if ((!mssql() && !oracle() && !pg()) ||
            (r.join != JoinKind::Cross && r.join != JoinKind::Left &&
             !(postgresPredicate && r.join == JoinKind::Inner)) ||
            (!postgresPredicate && (r.condition || r.natural || !r.usingColumns.empty())))
          fail("invalid lateral relation");
        if (pg()) {
          const bool keyword=program.sourceDialect!=Dialect::PostgreSQL || r.sourceLateralKeyword.value_or(true);
          join = r.join == JoinKind::Left ? "LEFT JOIN" :
                 sourceInner || r.join == JoinKind::Inner ? "INNER JOIN" : "CROSS JOIN";
          if(keyword) join+=" LATERAL";
        }
        else join = r.join == JoinKind::Left ? "OUTER APPLY" : "CROSS APPLY";
      } else switch (r.join) {
      case JoinKind::Inner:
        if (mysql() && isMySqlDialect(program.sourceDialect) && r.sourceJoinKind == JoinKind::Cross)
          join = "CROSS JOIN";
        else join = r.natural && dialect==Dialect::TiDB ? "JOIN" : "INNER JOIN";
        break;
      case JoinKind::Left:
        join = "LEFT JOIN";
        break;
      case JoinKind::Right:
        join = "RIGHT JOIN";
        break;
      case JoinKind::Full:
        join = "FULL JOIN";
        break;
      case JoinKind::Cross:
        join = "CROSS JOIN";
        break;
      default:
        fail("invalid JOIN kind", DiagnosticCode::InvalidQueryShape);
      }
      if (pg() && !r.lateral && r.sourceLateralKeyword.value_or(false)) join += " LATERAL";
      put("(");
      text(")");
      if (pg() && r.lateral && !r.condition && !r.natural && r.usingColumns.empty() &&
          (r.join == JoinKind::Left || sourceInner)) {
        text(" ON TRUE");
      } else if (r.condition) {
        work.push_back({0, r.condition, {}});
        text(" ON ");
      } else if (!r.usingColumns.empty()) {

        text(")");
        for (std::size_t i = r.usingColumns.size(); i > 0; --i) {
          text(quotedIdentifier(r.usingColumns[i - 1]));
          if (i > 1)
            text(", ");
        }
        text(" USING (");
      }
      work.push_back({r.right, 0, {},false});
      text(sqliteComma ? ", " : " " + std::string(r.natural ? "NATURAL " : "") + join + " ");
      work.push_back({r.left, 0, {},false});
    }
  }
  void projections(const ModelStatement &q,
                   const std::vector<ModelProjection> &projections) {
    if (projections.empty())
      fail("empty projection list", DiagnosticCode::InvalidQueryShape);
    separated(projections, [&](const auto &p) {
      if (!p.trinoWildcardAliases.empty() || expression(q, p.expression).kind == ExprKind::TrinoRowWildcard)
        fail("Trino ROW wildcard expansion requires native output shape semantics");
      if (!p.excludedColumns.empty())
        fail("wildcard exclusions require a verified target-specific rewrite");
      if (!p.replacements.empty() || !p.renames.empty())
        fail("wildcard replacements or renames require a verified target-specific rewrite");
      if (p.sqlServerAssignment) sqlServerAssignmentHead(*p.sqlServerAssignment);
      expr(q, p.expression, ExpressionRoot::Delimited);
      bool nativeDefault=false;
      if(pg() && program.sourceDialect==Dialect::PostgreSQL && p.implicitAlias) {
        auto field=p.expression;
        while(expression(q,field).kind==ExprKind::Subscript && !expression(q,field).operands.empty()) {
          tick();field=expression(q,field).operands.front();
        }
        const auto &base=expression(q,field);
        nativeDefault=(base.kind==ExprKind::ArrayConstructor && p.alias=="array") ||
            (field!=p.expression && base.kind==ExprKind::Name && !base.name.empty() && p.alias==base.name.back()) ||
            (field==p.expression && base.kind==ExprKind::Call && !base.name.empty() &&
             base.name.back()=="generate_series" && p.alias==base.name.back());
      }
      if (!p.alias.empty() && !nativeDefault) {
        put(" AS ");
        identifier(p.alias);
      }
    });
  }
  void assignments(const ModelStatement &q,
                   const std::vector<Assignment> &assignments) {
    if (assignments.empty())
      fail("empty SET assignments", DiagnosticCode::InvalidQueryShape);
    separated(assignments, [&](const auto &a) {
      if (a.targets.empty() && !a.sqlServerVariable)
        fail("assignment has no target", DiagnosticCode::InvalidQueryShape);
      if ((a.sqlServerVariable || a.sqlServerOperation != SqlServerScalarOperator::Assign) &&
          (!mssql() || dialect != program.sourceDialect))
        fail("compound or variable column assignments require native SQL Server semantics");
      if (a.sqlServerOperation == SqlServerScalarOperator::XmlModify) {
        if (a.sqlServerVariable || a.targets.size() != 1 || expression(q,a.value).kind != ExprKind::String)
          fail("XML modify requires one column and an XML DML literal", DiagnosticCode::InvalidQueryShape);
        expr(q, a.targets.front());
        put(".modify(");
        expr(q, a.value, ExpressionRoot::Delimited);
        put(")");
        return;
      }
      if (a.sqlServerVariable) {
        expr(q, a.sqlServerVariable);
        if (!a.targets.empty()) put(" = ");
      }
      if (a.targets.size() > 1)
        put("(");
      separated(a.targets, [&](auto id) { expr(q, id); });
      if (a.targets.size() > 1)
        put(")");
      const auto operation = sqlServerScalarOperatorName(a.sqlServerOperation);
      if (operation.empty()) fail("unrecognized assignment operator");
      put(" " + std::string(operation) + " ");
      expr(q, a.value, ExpressionRoot::Delimited);
    });
  }
  void order(const ModelStatement &q) {
    if (q.orderBy.empty())
      return;
    put(q.hierarchy && q.hierarchy->orderSiblingsRange.end ? " ORDER SIBLINGS BY " : " ORDER BY ");
    separated(q.orderBy, [&](const auto &o) {
      expr(q, o.expression, ExpressionRoot::Delimited);
      if (o.descending)
        put(" DESC");
      else if (o.explicitAscending && pg() && program.sourceDialect==Dialect::PostgreSQL)
        put(" ASC");
      if (!o.nulls.empty()) {
        if (o.nulls != "FIRST" && o.nulls != "LAST")
          fail("invalid NULL ordering");
        put(" NULLS ");
        put(o.nulls);
      }
    });
  }
  void where(const ModelStatement &q) {
    if (q.currentOf) {
      const auto &cursor = *q.currentOf;
      if (q.where || program.sourceDialect != dialect || (!pg() && !oracle() && !mssql() && !firebird()) ||
          (cursor.kind != CursorReferenceKind::Named && !mssql()))
        fail("positioned writes require the source cursor semantics");
      put(" WHERE CURRENT OF ");
      if (cursor.kind == CursorReferenceKind::Global) put("GLOBAL ");
      const auto local = cursor.localSymbol;
      if (local && (local >= options.localNames.size() || options.localNames[local].positional))
        fail("positioned write requires its named procedure cursor");
      if (cursor.kind == CursorReferenceKind::Variable)
        parameter(local ? "@" + options.localNames[local].name : cursor.name);
      else
        identifier(local ? options.localNames[local].name : cursor.name);
    } else if (q.where) {
      put(" WHERE ");
      expr(q, q.where, ExpressionRoot::Delimited);
    }
  }
  void exasolSkyline(const ModelStatement &q) {
    if (!q.exasolSkyline) return;
    if (dialect != Dialect::Exasol || program.sourceDialect != Dialect::Exasol ||
        (q.kind != StatementKind::Select && q.kind != StatementKind::Update && q.kind != StatementKind::Delete))
      fail("PREFERRING requires the native Exasol Skyline semantics");
    const auto &skyline = *q.exasolSkyline;
    using Kind = ExasolPreferenceKind;
    enum class Token { Term, Close, Plus, PriorTo };
    std::vector<std::pair<Token, std::size_t>> pending{{Token::Term, skyline.root}};
    put(" PREFERRING ");
    while (!pending.empty()) {
      tick();
      const auto [token, index] = pending.back();
      pending.pop_back();
      if (token == Token::Close) { put(")"); continue; }
      if (token == Token::Plus) { put(" PLUS "); continue; }
      if (token == Token::PriorTo) { put(" PRIOR TO "); continue; }
      if (!index || index > skyline.terms.size())
        fail("invalid Exasol preference term", DiagnosticCode::InvalidQueryShape);
      const auto &term = skyline.terms[index - 1];
      if (term.left >= index || term.right >= index)
        fail("cyclic Exasol preference term", DiagnosticCode::InvalidQueryShape);
      switch (term.kind) {
      case Kind::Group:
      case Kind::Inverse:
        put(term.kind == Kind::Inverse ? "INVERSE(" : "(");
        pending.emplace_back(Token::Close, 0);
        pending.emplace_back(Token::Term, term.left);
        break;
      case Kind::Plus:
      case Kind::PriorTo:
        pending.emplace_back(Token::Term, term.right);
        pending.emplace_back(term.kind == Kind::Plus ? Token::Plus : Token::PriorTo, 0);
        pending.emplace_back(Token::Term, term.left);
        break;
      case Kind::High:
      case Kind::Low:
      case Kind::Predicate:
        if (term.kind == Kind::High) put("HIGH ");
        else if (term.kind == Kind::Low) put("LOW ");
        expr(q, term.expression, ExpressionRoot::Delimited);
        break;
      }
    }
    if (!skyline.partitionBy.empty()) {
      put(" PARTITION BY ");
      separated(skyline.partitionBy, [&](auto key) { expr(q, key, ExpressionRoot::Delimited); });
    }
  }
  void sqlServerCursor(const ModelStatement &q) {
    if (!mssql() || program.sourceDialect != dialect)
      fail("Transact-SQL cursors require the source cursor semantics");
    const auto &cursor = *q.sqlServerCursor;
    using Action = SqlServerCursorAction;
    using Scope = SqlServerCursorScope;
    using Scroll = SqlServerCursorScroll;
    using Storage = SqlServerCursorStorage;
    using Access = SqlServerCursorAccess;
    using Tail = SqlServerCursorTail;
    const auto variable = [&](std::string_view original, std::uint32_t id) {
      if (id) {
        if (id >= options.localNames.size() || options.localNames[id].name.empty())
          fail("cursor operation has an unresolved local variable");
        parameter("@" + options.localNames[id].name);
      } else {
        parameter(original);
      }
    };
    const auto name = [&] {
      if (cursor.reference == CursorReferenceKind::Global) put("GLOBAL ");
      if (cursor.reference == CursorReferenceKind::Variable) variable(cursor.name, cursor.localSymbol);
      else identifier(cursor.name);
    };
    if (cursor.action == Action::DeclareVariable) {
      put("DECLARE ");
      name();
      put(" CURSOR");
      return;
    }
    if (cursor.action == Action::Declare || cursor.action == Action::Assign) {
      if (!q.source || query(q.source).kind != StatementKind::Select)
        fail("cursor declaration is missing its SELECT");
      put(cursor.action == Action::Declare ? "DECLARE " : "SET ");
      name();
      if (cursor.action == Action::Assign) put(" =");
      if (cursor.insensitive) put(" INSENSITIVE");
      if (cursor.isoScroll) put(" SCROLL");
      put(" CURSOR");
      if (cursor.scope == Scope::Local) put(" LOCAL");
      if (cursor.scope == Scope::Global) put(" GLOBAL");
      if (cursor.scroll == Scroll::ForwardOnly) put(" FORWARD_ONLY");
      if (cursor.scroll == Scroll::Scroll) put(" SCROLL");
      switch (cursor.storage) {
      case Storage::Default: break;
      case Storage::Static: put(" STATIC"); break;
      case Storage::Keyset: put(" KEYSET"); break;
      case Storage::Dynamic: put(" DYNAMIC"); break;
      case Storage::FastForward: put(" FAST_FORWARD"); break;
      }
      switch (cursor.access) {
      case Access::Default: break;
      case Access::ReadOnly: put(" READ_ONLY"); break;
      case Access::ScrollLocks: put(" SCROLL_LOCKS"); break;
      case Access::Optimistic: put(" OPTIMISTIC"); break;
      }
      if (cursor.typeWarning) put(" TYPE_WARNING");
      put(" FOR ");
      statement(q.source);
      if (cursor.tail == Tail::ReadOnly) put(" FOR READ ONLY");
      if (cursor.tail == Tail::Update) {
        put(" FOR UPDATE");
        if (!cursor.updateColumns.empty()) {
          put(" OF ");
          separated(cursor.updateColumns, [&](const auto &column) { this->name(column); });
        }
      }
      return;
    }
    switch (cursor.action) {
    case Action::Open: put("OPEN "); break;
    case Action::Close: put("CLOSE "); break;
    case Action::Deallocate: put("DEALLOCATE "); break;
    case Action::Fetch:
      put("FETCH ");
      if (cursor.fetch) {
        const auto *direction = pgCursorDirectionName(*cursor.fetch);
        if (!direction) fail("invalid cursor fetch direction");
        put(direction);
        if (cursor.offset) put(" " + std::to_string(*cursor.offset));
        if (cursor.offsetVariable) {
          put(" ");
          variable(*cursor.offsetVariable, cursor.offsetSymbol);
        }
        put(" FROM ");
      }
      break;
    default: fail("invalid cursor command");
    }
    name();
    if (!cursor.destinations.empty()) {
      if (cursor.destinationSymbols.size() != cursor.destinations.size())
        fail("invalid cursor destinations");
      put(" INTO ");
      for (std::size_t i = 0; i < cursor.destinations.size(); ++i) {
        if (i) put(", ");
        variable(cursor.destinations[i], cursor.destinationSymbols[i]);
      }
    }
  }
  void returning(const ModelStatement &q) {
    if (q.cockroachReturningNothing) {
      if (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::CockroachReturningNothing) ||
          program.sourceExtension != targetExtension || !q.returning.empty() || q.outputInto)
        fail("RETURNING NOTHING requires native CockroachDB write output");
      put(" RETURNING NOTHING");
      return;
    }
    if (q.outputInto) {
      if (!mssql()) fail("target cannot preserve OUTPUT INTO");
      const auto &sink=*q.outputInto;
      put(" OUTPUT ");
      projections(q,sink.projections);
      put(" INTO ");
      if (!sink.tableVariable.empty()) {
        if (!sink.table.empty() || sink.tableVariable.size()<2 || sink.tableVariable.front()!='@')
          fail("invalid OUTPUT table variable",DiagnosticCode::InvalidQueryShape);
        parameter(sink.tableVariable);
      } else {
        if (sink.table.empty() || sink.table.size()>3)
          fail("invalid OUTPUT INTO table",DiagnosticCode::InvalidQueryShape);
        name(sink.table);
      }
      if (!sink.columns.empty()) {
        put(" (");
        separated(sink.columns,[&](const auto &column) { identifier(column); });
        put(")");
      }
    }
    if (q.returning.empty())
      return;
    if ((dialect == Dialect::MariaDB || program.sourceDialect == Dialect::MariaDB) &&
        dialect != program.sourceDialect)
      fail("MariaDB RETURNING requires the original write and result-set semantics");
    if (q.postgresReturning && (!pg() || dialect != program.sourceDialect))
      fail("PostgreSQL RETURNING requires the source row-version output semantics");
    if (q.firebirdReturning && (!firebird() || program.sourceDialect != dialect))
      fail("Firebird RETURNING requires native row-version output semantics");
    put(mssql() ? " OUTPUT " : " RETURNING ");
    if (q.postgresReturning && !q.postgresReturning->aliases.empty()) {
      const auto &aliases = q.postgresReturning->aliases;
      if (aliases.size() > 2 || (aliases.size() == 2 && (aliases[0].version == aliases[1].version || aliases[0].name == aliases[1].name)))
        fail("duplicate PostgreSQL RETURNING row alias", DiagnosticCode::InvalidQueryShape);
      put("WITH (");
      separated(aliases, [&](const auto &alias) {
        put(alias.version == DmlRowVersion::Old ? "OLD AS " : "NEW AS ");
        identifier(alias.name);
      });
      put(") ");
    }
    projections(q, q.returning);
    if (!q.returningInto.empty() && !oracle())
      fail("Oracle RETURNING destinations require native PL/SQL or client bind semantics");
    if (oracle()) {
      if (q.returningInto.empty())
        fail("Oracle RETURNING needs INTO bindings");
      put(q.oracleBulkReturning ? " BULK COLLECT INTO " : " INTO ");
      separated(q.returningInto, [&](auto e) { expr(q, e); });
    }
  }
  void target(const ModelStatement &q, bool withAlias = true) {
    const auto &t = q.targetReference ? q.targetReference : q.target;
    if (!t)
      fail("statement has no target", DiagnosticCode::InvalidQueryShape);
    if (t->name.empty() && oracle() && program.sourceDialect == dialect && withAlias &&
        q.kind == StatementKind::Update && q.targetTable && q.tables.at(*q.targetTable).query) {
      table(q, *q.targetTable);
      return;
    }
    const bool partitionAfterAlias = dialect == Dialect::MySQL && q.kind == StatementKind::Delete;
    tableName(*t, partitionAfterAlias);
    if (q.kind == StatementKind::Merge) sqlServerTableHints(*t);
    if (withAlias && !t->alias.empty()) {
      put(oracle() ? " " : " AS ");
      identifier(t->alias);
    }
    if (partitionAfterAlias) partitionSelection(*t);
    indexHints(*t);
    if (q.kind != StatementKind::Merge) sqlServerTableHints(*t);
  }
  void mySqlFileFormat(const MySqlFileFormat &format) {
    if (format.characterSet) {
      put(" CHARACTER SET ");
      identifier(*format.characterSet);
    }
    bool emittedFields = false, emittedLines = false;
    for (const auto &delimiter : format.delimiters) {
      const auto clause = mySqlFileDelimiterName(delimiter.kind);
      const bool lines = mySqlLineDelimiter(delimiter.kind);
      if (clause.empty() || (!lines && emittedLines))
        fail("invalid MySQL file delimiter order", DiagnosticCode::InvalidQueryShape);
      put(lines && !emittedLines ? " LINES " : !lines && !emittedFields ? " FIELDS " : " ");
      put(clause);
      put(" ");
      literal(delimiter.value);
      emittedLines |= lines;
      emittedFields |= !lines;
    }
  }
  void mySqlFileOutput(const ModelStatement &q, MySqlFileOutputPlacement placement) {
    if (!q.mysqlFileOutput) return;
    const auto &output = *q.mysqlFileOutput;
    const auto destination = (q.setOperation || q.mySqlQueryGroup) && output.placement == MySqlFileOutputPlacement::Projection
        ? MySqlFileOutputPlacement::Trailing : output.placement;
    if (destination != placement) return;
    put(output.dumpFile ? " INTO DUMPFILE " : " INTO OUTFILE ");
    literal(output.filePath);
    if (!output.dumpFile) mySqlFileFormat(output.format);
  }
  void mySqlVariableDestination(const ModelStatement &q, MySqlIntoPlacement placement) {
    if (!q.mysqlSelectInto) return;
    const auto &into = *q.mysqlSelectInto;
    const auto destination = (q.setOperation || q.mySqlQueryGroup) && into.placement == MySqlIntoPlacement::Projection
        ? MySqlIntoPlacement::Trailing : into.placement;
    if (destination != placement) return;
    put(" INTO ");
    separated(into.targets, [&](const auto &target) {
      if (target.userVariable) {
        if (target.localSymbol || !isCanonicalMySqlUserVariable(target.name))
          fail("invalid MySQL user variable destination", DiagnosticCode::InvalidQueryShape);
        put(target.name);
        return;
      }
      if (!target.localSymbol || target.localSymbol >= options.localNames.size() ||
          options.localNames[target.localSymbol].name.empty())
        fail("unbound MySQL local destination", DiagnosticCode::InvalidQueryShape);
      identifier(options.localNames[target.localSymbol].name);
    });
  }
  void mySqlLoadData(const ModelStatement &q) {
    if (dialect != Dialect::MySQL || program.sourceDialect != dialect || !q.mysqlLoadData)
      fail("LOAD DATA requires native MySQL file and row handling");
    const auto &load = *q.mysqlLoadData;
    put("LOAD DATA");
    if (load.priority == MySqlLoadPriority::Low) put(" LOW_PRIORITY");
    else if (load.priority == MySqlLoadPriority::Concurrent) put(" CONCURRENT");
    if (load.local) put(" LOCAL");
    put(" INFILE ");
    literal(load.filePath);
    if (load.duplicates == MySqlLoadDuplicates::Replace) put(" REPLACE");
    else if (load.duplicates == MySqlLoadDuplicates::Ignore) put(" IGNORE");
    put(" INTO TABLE ");
    target(q, false);
    mySqlFileFormat(load.format);
    if (load.skipRows) {
      put(" IGNORE ");
      put(std::to_string(*load.skipRows));
      put(" ROWS");
    }
    if (load.inputFields) {
      put(" (");
      separated(*load.inputFields, [&](const MySqlLoadField &field) {
        if (field.column && *field.column < q.columns.size() && field.userVariable.empty())
          identifier(q.columns[*field.column]);
        else if (!field.column && isCanonicalMySqlUserVariable(field.userVariable))
          parameter(field.userVariable, true);
        else fail("invalid LOAD DATA input field", DiagnosticCode::InvalidQueryShape);
      });
      put(")");
    }
    if (!q.assignments.empty()) {
      put(" SET ");
      assignments(q, q.assignments);
    }
  }
  void top(const ModelStatement &q) {
    if (dameng() && q.kind == StatementKind::Select && q.limitSyntax == LimitSyntax::Top) {
      put("TOP (");
      expr(q, q.limit, ExpressionRoot::Delimited);
      put(")");
      if (q.limitUnit == RowLimitUnit::Percent) put(" PERCENT");
      if (q.limitWithTies) put(" WITH TIES");
      put(" ");
    } else if (mssql() && q.limit && !q.offset) {
      put("TOP (");
      expr(q, q.limit);
      put(q.limitWithTies ? ") WITH TIES " : ") ");
    }
  }
  int setPriority(SetKind kind) const {
    return kind == SetKind::Intersect && intersectBindsTighter(dialect) ? 20 : 10;
  }
  void mySqlTrailingLocks(const ModelStatement &q, std::size_t outerLocks) {
    const auto count = mySqlRowLockSuffixCount(q);
    if (!count) return;
    if (dialect != Dialect::MySQL || program.sourceDialect != dialect || targetExtension != SqlExtension::None)
      fail("query tail locks require their native MySQL scope");
    const auto *leaf = &q;
    std::size_t depth = 0;
    while (const auto input = mySqlRowLockInput(*leaf)) {
      tick();
      if (++depth >= options.maxNesting) fail("excessive query nesting for row locks", DiagnosticCode::ResourceLimit);
      leaf = &query(input);
    }
    if (outerLocks > leaf->rowLocks.size() || count > leaf->rowLocks.size() - outerLocks)
      fail("invalid MySQL locking suffix", DiagnosticCode::InvalidQueryShape);
    const auto end = leaf->rowLocks.size() - outerLocks;
    emitRowLocks(leaf->rowLocks, end - count, end);
  }
  void setQuery(const ModelStatement &q, std::size_t outerLocks) {
    const auto &set = *q.setOperation;
    const auto tailLocks = set.mySqlTrailingRowLocks;
    if (set.mySqlSharedCtes && (dialect != Dialect::MySQL || targetExtension != SqlExtension::None))
      fail("shared MySQL WITH bindings between set operands require native output semantics");
    if (set.recursive && (q.limit || q.offset) && dialect != program.sourceDialect &&
        hasFeatureGrammar(program.sourceProfile(), SqlFeature::BoundedRecursiveUnion))
      fail("recursive CTE LIMIT needs the source engine's bounded recursion semantics");
    const DialectProfile target{dialect, targetExtension};
    if (set.all && !supportsSetAll(target, set.kind))
      fail("target does not support ALL for this set operator");
    auto operand = [&](QueryId id, bool right) {
      const auto &child = query(id);
      const auto skippedLocks = right ? outerLocks + tailLocks : 0;
      const bool prefixLimit = firebird() && child.limitSyntax == LimitSyntax::FirebirdFirstSkip;
      bool grouped = !child.ctes.empty() || !child.orderBy.empty() ||
                     child.rowNumberRange || (!prefixLimit && (child.offset || (child.limit && !mssql()))) ||
                     child.rowLocks.size() > skippedLocks || child.damengReadOnly || child.sqlServerOutput.has_value() ||
                     mySqlRowLockSuffixCount(child) != 0;
      if (child.setOperation) {
        const auto priority = setPriority(child.setOperation->kind),
                   parent = setPriority(set.kind);
        grouped |= right ? priority <= parent : priority < parent;
      }
      if (grouped && sqlite())
        fail("grouped set operand needs an explicit SQLite derived-query "
             "wrapper");
      if (grouped)
        put("(");
      statement(id, skippedLocks);
      if (grouped)
        put(")");
    };
    operand(set.left, false);
    put(set.kind == SetKind::Union       ? " UNION "
        : set.kind == SetKind::Intersect ? " INTERSECT "
        : ((oracle() && !dameng()) || dialect == Dialect::OceanBase) ? " MINUS "
                                         : " EXCEPT ");
    if (set.all)
      put("ALL ");
    operand(set.right, true);
    order(q);
    if (mssql() && q.limit && !q.offset)
      fail("SQL Server set LIMIT/TOP requires an explicit derived-query "
           "wrapper");
    pagination(q);
    mySqlFileOutput(q, MySqlFileOutputPlacement::BeforeLock);
    mySqlVariableDestination(q, MySqlIntoPlacement::BeforeLock);
    lockingRead(q);
    mySqlTrailingLocks(q, outerLocks);
    mySqlFileOutput(q, MySqlFileOutputPlacement::Trailing);
    mySqlVariableDestination(q, MySqlIntoPlacement::Trailing);
    sqlServerOutput(q);
    db2ReadOptions(q);
  }
  void rankedDistinctSelection(const ModelStatement &q) {
    const auto &ranking = *q.distinctSelection;
    if ((!oracle() && !mssql() && dialect != Dialect::MySQL) || !q.from ||
        ranking.partitionKeys.empty() || ranking.orderKeys.empty() || ranking.orderKeys.size() != q.orderBy.size())
      fail("invalid target ranking rewrite for DISTINCT ON", DiagnosticCode::InvalidQueryShape);
    const std::string derived = "nvd_ranked_rows";
    const std::string rank = "nvd_row_rank";
    const auto projectionName = [](std::size_t index) { return "nvd_result_" + std::to_string(index + 1); };
    const auto orderName = [](std::size_t index) { return "nvd_order_" + std::to_string(index + 1); };
    const auto qualifiedColumn = [&](const std::string &column) {
      identifier(derived);
      put(".");
      identifier(column);
    };
    const auto orderBy = [&](const auto &emitKey) {
      put(" ORDER BY ");
      for (std::size_t index = 0; index < q.orderBy.size(); ++index) {
        tick();
        if (index) put(", ");
        const auto &item = q.orderBy[index];
        const bool nullFirst = item.nulls.empty() ? item.descending : item.nulls == "FIRST";
        if (!oracle() && nullFirst == item.descending) {
          put("CASE WHEN ");
          emitKey(index);
          put(nullFirst ? " IS NULL THEN 0 ELSE 1 END, " : " IS NULL THEN 1 ELSE 0 END, ");
        }
        emitKey(index);
        if (item.descending) put(" DESC");
        if (oracle() && !item.nulls.empty()) put(nullFirst ? " NULLS FIRST" : " NULLS LAST");
      }
    };
    put("SELECT ");
    top(q);
    for (std::size_t index = 0; index < q.projections.size(); ++index) {
      tick();
      if (index) put(", ");
      const auto &entry = q.projections[index];
      const auto &value = expression(q, entry.expression);
      if (value.kind != ExprKind::Name || value.name.empty())
        fail("invalid DISTINCT ON output binding", DiagnosticCode::InvalidQueryShape);
      qualifiedColumn(projectionName(index));
      put(" AS ");
      identifier(entry.alias.empty() ? value.name.back() : entry.alias);
    }
    put(" FROM (SELECT ");
    for (std::size_t index = 0; index < q.projections.size(); ++index) {
      if (index) put(", ");
      expr(q, q.projections[index].expression, ExpressionRoot::Delimited);
      put(" AS ");
      identifier(projectionName(index));
    }
    for (std::size_t index = 0; index < ranking.orderKeys.size(); ++index) {
      put(", ");
      expr(q, ranking.orderKeys[index], ExpressionRoot::Delimited);
      put(" AS ");
      identifier(orderName(index));
    }
    put(", ROW_NUMBER() OVER (PARTITION BY ");
    separated(ranking.partitionKeys, [&](auto key) { expr(q, key, ExpressionRoot::Delimited); });
    orderBy([&](std::size_t index) { expr(q, ranking.orderKeys[index], ExpressionRoot::Delimited); });
    put(") AS ");
    identifier(rank);
    put(" FROM ");
    relation(q, q.from);
    where(q);
    put(") ");
    identifier(derived);
    put(" WHERE ");
    qualifiedColumn(rank);
    put(" = 1");
    orderBy([&](std::size_t index) { qualifiedColumn(orderName(index)); });
    pagination(q);
  }
  void selectAssignment(const ModelStatement &q) {
    if (!q.oracleBulkSelectInto.empty()) {
      if (!oracle() || program.sourceDialect != dialect || targetExtension != SqlExtension::None ||
          program.sourceExtension != SqlExtension::None || q.selectInto)
        fail("SELECT BULK COLLECT INTO requires native Oracle PL/SQL");
      put(" BULK COLLECT INTO ");
      separated(q.oracleBulkSelectInto, [&](auto id) { expr(q, id); });
      return;
    }
    if (!q.selectInto) return;
    const auto &assignment = *q.selectInto;
    put(pg() && assignment.mode == SelectIntoMode::ExactlyOne ? " INTO STRICT " : " INTO ");
    auto field = assignment.fields.begin();
    std::size_t index = 0;
    separated(assignment.targets, [&](auto id) {
      if (!id || id >= options.localNames.size() || options.localNames[id].name.empty())
        fail("unbound SELECT INTO target in routine generation", DiagnosticCode::InvalidQueryShape);
      identifier(options.localNames[id].name);
      if (field != assignment.fields.end() && field->target == index) {
        const bool mariaDbField = dialect == Dialect::MariaDB && program.sourceDialect == dialect &&
                                  field->path.size() == 1;
        const bool firebirdField = firebird() && q.context.firebirdDmlTrigger && field->path.size() == 1;
        if ((!oracle() && !pg() && !mariaDbField && !firebirdField) || field->path.empty())
          fail("invalid SELECT INTO record field for target", DiagnosticCode::InvalidQueryShape);
        for (const auto &member : field->path) {
          put(".");
          identifier(member);
        }
        ++field;
      }
      ++index;
    });
    if (field != assignment.fields.end())
      fail("invalid SELECT INTO field target position", DiagnosticCode::InvalidQueryShape);
  }
  void select(const ModelStatement &q, std::size_t outerLocks) {
    if (q.distinctSelection) {
      rankedDistinctSelection(q);
      return;
    }
    if (q.h2TableCall) {
      if (dialect != Dialect::H2 || program.sourceDialect != dialect || q.tables.size() != 1 ||
          !q.tables.front().h2RowFunction || !h2TypedTable(q.tables.front().h2RowFunction->kind))
        fail("H2 CALL TABLE requires native row-source semantics");
      put("CALL ");
      table(q, 0);
      return;
    }
    if (q.setOperation) {
      setQuery(q, outerLocks);
      return;
    }
    if (q.mySqlQueryGroup) {
      if (dialect != Dialect::MySQL || program.sourceDialect != dialect || targetExtension != SqlExtension::None)
        fail("grouped query tails and WITH scopes require native MySQL output semantics");
      if (q.tables.size() != 1 || !q.tables.front().query || !q.rowLocks.empty())
        fail("invalid parenthesized query input or locking placement", DiagnosticCode::InvalidQueryShape);
      put("(");
      statement(q.tables.front().query, outerLocks + q.mySqlQueryGroup->trailingRowLocks);
      put(")");
      order(q);
      pagination(q);
      mySqlFileOutput(q, MySqlFileOutputPlacement::BeforeLock);
      mySqlVariableDestination(q, MySqlIntoPlacement::BeforeLock);
      mySqlTrailingLocks(q, outerLocks);
      mySqlFileOutput(q, MySqlFileOutputPlacement::Trailing);
      mySqlVariableDestination(q, MySqlIntoPlacement::Trailing);
      return;
    }
    if (q.valuesQuery) {
      if (q.rows.empty() || (q.sqlServerValueConstructor && (!mssql() || q.limit || q.offset || !q.orderBy.empty())) ||
          (!q.sqlServerValueConstructor && dialect != Dialect::MySQL && !pg() && !sqlite() && !h2() && !db2() && !trino() && dialect != Dialect::Derby))
        fail("invalid VALUES query or dialect");
      put("VALUES ");
      separated(q.rows, [&](const auto &row) {
        if (dialect == Dialect::MySQL) put("ROW");
        put("(");
        separated(row, [&](auto cell) { expr(q, cell); });
        put(")");
      });
      order(q);
      pagination(q);
      mySqlFileOutput(q, MySqlFileOutputPlacement::BeforeLock);
      mySqlVariableDestination(q, MySqlIntoPlacement::BeforeLock);
      lockingRead(q, outerLocks);
      mySqlFileOutput(q, MySqlFileOutputPlacement::Trailing);
      mySqlVariableDestination(q, MySqlIntoPlacement::Trailing);
      db2ReadOptions(q);
      return;
    }
    if (q.tableQuery != TableQuerySyntax::None) {
      if (q.tables.size() != 1 || q.tables.front().name.empty() ||
          (dialect != Dialect::MySQL && !pg() && !h2() && !trino()) ||
          (!pg() && q.tableQuery != TableQuerySyntax::Table))
        fail("invalid TABLE-query relation or dialect");
      put(q.tableQuery == TableQuerySyntax::Only ? "TABLE ONLY " : "TABLE ");
      name(q.tables.front().name);
      if (q.tableQuery == TableQuerySyntax::IncludeDescendants) put(" *");
      order(q);
      pagination(q);
      mySqlFileOutput(q, MySqlFileOutputPlacement::BeforeLock);
      mySqlVariableDestination(q, MySqlIntoPlacement::BeforeLock);
      lockingRead(q, outerLocks);
      mySqlFileOutput(q, MySqlFileOutputPlacement::Trailing);
      mySqlVariableDestination(q, MySqlIntoPlacement::Trailing);
      return;
    }
    put("SELECT ");
    firebirdSelectPrefix(q);
    if (q.distinct) {
      put("DISTINCT ");
      if (!q.distinctOn.empty()) {
        if ((!pg() && !h2()) || program.sourceDialect != dialect)
          fail("DISTINCT ON requires its native row-selection semantics");
        put("ON (");
        separated(q.distinctOn, [&](auto key) { expr(q, key, ExpressionRoot::Delimited); });
        put(") ");
      }
    }
    if (q.fixedJoinOrder) {
      if (!mysql()) fail("SELECT STRAIGHT_JOIN is unavailable in the target dialect");
      put("STRAIGHT_JOIN ");
    }
    top(q);
    if (!q.projections.empty() || !pg() || q.distinct)
      projections(q, q.projections);
    mySqlFileOutput(q, MySqlFileOutputPlacement::Projection);
    mySqlVariableDestination(q, MySqlIntoPlacement::Projection);
    if (!firebird()) selectAssignment(q);
    if (q.from) {
      put(" FROM ");
      relation(q, q.from);
    }
    if (q.systemTime) {
      if (!q.from || !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::CockroachHistoricalRead) ||
          program.sourceExtension != targetExtension || !q.rowLocks.empty())
        fail("AS OF SYSTEM TIME requires a native CockroachDB read");
      put(" AS OF SYSTEM TIME ");
      expr(q, q.systemTime, ExpressionRoot::Delimited);
    }
    where(q);
    if (q.hierarchy) {
      const auto &tree = *q.hierarchy;
      const auto startWith = [&] {
        if (!tree.startWith) return;
        put(" START WITH ");
        expr(q, tree.startWith, ExpressionRoot::Delimited);
      };
      const bool startFirst = tree.startWithRange.begin < tree.connectByRange.begin;
      if (startFirst) startWith();
      put(tree.noCycle ? " CONNECT BY NOCYCLE " : " CONNECT BY ");
      expr(q, tree.connectBy, ExpressionRoot::Delimited);
      if (!startFirst) startWith();
    }
    exasolSkyline(q);
    if (q.groupQuantifier && (!pg() || program.sourceDialect != dialect || q.groupByAll ||
                              (q.groupBy.empty() && q.groupingSets.empty())))
      fail("explicit grouping-set quantifiers require PostgreSQL 14 or an equivalent target rewrite");
    const auto grouping = q.groupQuantifier ?
        (q.groupQuantifier->value == GroupingQuantifier::All ? " GROUP BY ALL " : " GROUP BY DISTINCT ") :
        " GROUP BY ";
    if (q.groupByAll) {
      if (!oracle() || program.sourceDialect != dialect || !q.groupingSets.empty())
        fail("GROUP BY ALL requires native Oracle semantics or explicit inferred group keys");
      put(" GROUP BY ALL");
    } else if(!q.groupingSets.empty()) {
      if(q.groupingSets.size()>4096)fail("grouping set generation limit exceeded",DiagnosticCode::ResourceLimit);
      if(sqlite())fail("SQLite cannot represent grouping sets");
      if(mysql()) {
        bool rollup=q.groupingSets.size()==q.groupBy.size()+1 && !q.groupBy.empty();
        if(rollup)for(std::size_t i=0;i<q.groupingSets.size();++i)
          rollup &= q.groupingSets[i].size()==q.groupBy.size()-i && std::equal(q.groupingSets[i].begin(),q.groupingSets[i].end(),q.groupBy.begin());
        if(!rollup)fail("target MySQL-family syntax cannot represent these grouping sets without a relational rewrite");
        put(" GROUP BY ");separated(q.groupBy,[&](auto e){expr(q,e);});put(" WITH ROLLUP");
      } else {
        put(grouping);put("GROUPING SETS (");separated(q.groupingSets,[&](const auto &set){tick();put("(");separated(set,[&](auto e){expr(q,e);});put(")");});put(")");
      }
    } else if (!q.groupBy.empty()) {
      put(grouping);
      separated(q.groupBy, [&](auto e) { expr(q, e); });
    }
    if (q.having) {
      put(" HAVING ");
      expr(q, q.having, ExpressionRoot::Delimited);
    }
    namedWindowClause(q);
    if (q.qualify) {
      put(" QUALIFY ");
      expr(q, q.qualify, ExpressionRoot::Delimited);
    }
    order(q);
    pagination(q);
    mySqlFileOutput(q, MySqlFileOutputPlacement::BeforeLock);
    mySqlVariableDestination(q, MySqlIntoPlacement::BeforeLock);
    lockingRead(q, outerLocks);
    mySqlFileOutput(q, MySqlFileOutputPlacement::Trailing);
    mySqlVariableDestination(q, MySqlIntoPlacement::Trailing);
    sqlServerOutput(q);
    db2ReadOptions(q);
    if (firebird()) selectAssignment(q);
  }
  void db2ReadOptions(const ModelStatement &q) {
    if (!q.db2Read) return;
    const auto &read = *q.db2Read;
    if (read.readOnly) put(" FOR READ ONLY");
    if (read.optimizeForRows) {
      put(" OPTIMIZE FOR ");
      if (!*read.optimizeForRows || *read.optimizeForRows > 2147483647u)
        fail("invalid Db2 optimization row count", DiagnosticCode::InvalidQueryShape);
      put(std::to_string(*read.optimizeForRows));
      put(*read.optimizeForRows == 1 ? " ROW" : " ROWS");
    }
    if (read.isolation) {
      const auto level = db2IsolationName(*read.isolation);
      if (level.empty()) fail("invalid Db2 isolation level", DiagnosticCode::InvalidQueryShape);
      put(" WITH ");
      put(level);
    }
    if (read.keepLocks) {
      const auto mode = db2KeepLocksName(*read.keepLocks);
      if (mode.empty() || (read.isolation != Db2Isolation::RepeatableRead &&
                           read.isolation != Db2Isolation::ReadStability))
        fail("invalid Db2 retained-lock request", DiagnosticCode::InvalidQueryShape);
      put(" USE AND KEEP ");
      put(mode);
      put(" LOCKS");
    }
  }
  void sqlServerOutput(const ModelStatement &q) {
    if (!q.sqlServerOutput) return;
    const auto &output = *q.sqlServerOutput;
    if (!mssql() || program.sourceDialect != dialect)
      fail("SQL Server FOR output requires native serialization or cursor semantics");
    put(" FOR ");
    put(sqlServerOutputName(output.mode));
    const auto name = [&](ExprId id) {
      if (!id) return;
      if (q.expressions.at(id).kind != ExprKind::String)
        fail("invalid SQL Server FOR output name", DiagnosticCode::InvalidQueryShape);
      put("(");
      expr(q, id);
      put(")");
    };
    name(output.rowName);
    if (output.root) {
      put(", ROOT");
      name(output.rootName);
    }
    if (output.includeNullValues) put(", INCLUDE_NULL_VALUES");
    if (output.withoutArrayWrapper) put(", WITHOUT_ARRAY_WRAPPER");
    if (output.binaryBase64) put(", BINARY BASE64");
    if (output.typedXml) put(", TYPE");
    if (output.xmlData) put(", XMLDATA");
    if (output.xmlSchema) {
      put(", XMLSCHEMA");
      name(output.schemaNamespace);
    }
    if (output.elements != XmlElementPolicy::None) {
      put(", ELEMENTS");
      if (output.elements == XmlElementPolicy::Absent) put(" ABSENT");
      else if (output.elements == XmlElementPolicy::XsiNil) put(" XSINIL");
    }
  }
  void lockingRead(const ModelStatement &q, std::size_t outerLocks = 0) {
    if (q.damengReadOnly) {
      if (targetExtension != SqlExtension::Dameng || program.sourceExtension != targetExtension ||
          q.kind != StatementKind::Select || !q.rowLocks.empty())
        fail("FOR READ ONLY requires Dameng cursor semantics");
      put(" FOR READ ONLY");
    }
    if (outerLocks > q.rowLocks.size())
      fail("invalid MySQL locking suffix", DiagnosticCode::InvalidQueryShape);
    emitRowLocks(q.rowLocks, 0, q.rowLocks.size() - outerLocks);
  }
  void emitRowLocks(const std::vector<ModelRowLock> &locks, std::size_t begin, std::size_t end) {
    for (auto i = begin; i < end; ++i) {
      const auto &lock = locks[i];
      tick();
      const bool extended = lock.wait == RowLockWait::Forever || lock.explicitWait;
      if (extended && (!oracle() ||
          !hasFeatureGrammar({dialect, program.sourceExtension}, SqlFeature::OracleExtendedRowLockWait) ||
          lock.waitSeconds ||
          (lock.explicitWait && lock.wait != RowLockWait::Wait)))
        fail("invalid Oracle extended row locking wait", DiagnosticCode::InvalidQueryShape);
      if (lock.legacyShare) put(" LOCK IN SHARE MODE");
      else {
        put(" FOR ");
        put(rowLockStrengthName(lock.strength));
        if (!lock.targets.empty()) {
          put(" OF ");
          separated(lock.targets, [&](const auto &target) { name(target); });
        }
      }
      if (lock.wait == RowLockWait::NoWait) put(" NOWAIT");
      else if (lock.wait == RowLockWait::SkipLocked) put(" SKIP LOCKED");
      else if (lock.wait == RowLockWait::Forever) put(" WAIT FOREVER");
      else if (lock.explicitWait) {
        const auto &duration = *lock.explicitWait;
        const auto unit = rowLockWaitUnitName(duration.unit);
        if (unit.empty() || duration.interval.empty() ||
            duration.interval.find_first_not_of("0123456789") != std::string::npos ||
            duration.interval.size() > 10 ||
            (duration.interval.size() == 10 && duration.interval > "4294967295"))
          fail("invalid Oracle row locking wait interval", DiagnosticCode::InvalidQueryShape);
        put(" WAIT ");
        put(duration.interval);
        put(" ");
        put(unit);
      } else if (lock.waitSeconds) {
        if (!numeric(*lock.waitSeconds)) fail("invalid row locking wait interval", DiagnosticCode::InvalidQueryShape);
        put(" WAIT ");
        put(*lock.waitSeconds);
      }
    }
  }
  void firebirdSelectPrefix(const ModelStatement &q) {
    if (!firebird() || q.limitSyntax != LimitSyntax::FirebirdFirstSkip) return;
    const auto bound = [&](std::string_view keyword, ExprId id) {
      if (!id) return;
      const auto &value = q.expressions.at(id);
      const bool parenthesize = value.kind != ExprKind::Parameter &&
          (value.kind != ExprKind::Number || value.value.find_first_not_of("0123456789") != std::string::npos);
      put(keyword);
      if (parenthesize) put("(");
      expr(q, id, ExpressionRoot::Delimited);
      if (parenthesize) put(")");
      put(" ");
    };
    bound("FIRST ", q.limit);
    bound("SKIP ", q.offset);
  }
  void pagination(const ModelStatement &q) {
    if (q.rowNumberRange) {
      if (!firebird()) fail("inclusive ROWS TO bounds require Firebird row-number semantics");
      put(" ROWS ");
      expr(q, q.rowNumberRange->first, ExpressionRoot::Delimited);
      put(" TO ");
      expr(q, q.rowNumberRange->last, ExpressionRoot::Delimited);
      return;
    }
    if (dameng() && q.limitSyntax == LimitSyntax::Top) return;
    if (dameng() && (q.limitSyntax == LimitSyntax::LimitOffset || q.limitSyntax == LimitSyntax::CommaLimit)) {
      const auto bound = [&](ExprId id) {
        const auto kind = q.expressions.at(id).kind;
        const bool enclosed = kind != ExprKind::Number && kind != ExprKind::Parameter;
        if (enclosed) put("(");
        expr(q, id, ExpressionRoot::Delimited);
        if (enclosed) put(")");
      };
      put(" LIMIT ");
      bound(q.limit);
      if (q.offset) {
        put(" OFFSET ");
        bound(q.offset);
      }
      return;
    }
    if (firebird() && q.limitSyntax == LimitSyntax::FirebirdFirstSkip) return;
    if (firebird() && q.limitSyntax == LimitSyntax::FirebirdRows) {
      if (!q.limit || q.offset) fail("invalid Firebird ROWS count", DiagnosticCode::InvalidQueryShape);
      put(" ROWS ");
      expr(q, q.limit, ExpressionRoot::Delimited);
      return;
    }
    if (trino()) {
      if (q.offset) {
        put(" OFFSET ");
        expr(q, q.offset);
      }
      if (q.limitWithTies) {
        put(" FETCH FIRST ");
        expr(q, q.limit);
        put(" ROWS WITH TIES");
      } else if (q.limit) {
        put(" LIMIT ");
        expr(q, q.limit);
      }
      return;
    }
    if (q.limitWithTies && (pg() || oracle() || h2())) {
      if (q.offset) {
        put(" OFFSET ");
        expr(q, q.offset);
        put(" ROWS");
      }
      put(" FETCH FIRST ");
      expr(q, q.limit);
      put(q.limitUnit == RowLimitUnit::Percent ? " PERCENT ROWS WITH TIES" : " ROWS WITH TIES");
      return;
    }
    if (mysql() || pg() || sqlite() || h2()) {
      if (q.limit) {
        put(" LIMIT ");
        expr(q, q.limit);
      } else if (q.offset && sqlite())
        put(" LIMIT -1");
      if (q.offset) {
        put(" OFFSET ");
        expr(q, q.offset);
      }
    } else if (oracle() || mssql() || db2() || firebird()) {
      if (q.offset) {
        put(" OFFSET ");
        expr(q, q.offset);
        put(" ROWS");
      }
      if (q.limit && (oracle() || db2() || firebird() || q.offset)) {
        put((db2() || firebird()) && !q.offset ? " FETCH FIRST " : " FETCH NEXT ");
        expr(q, q.limit);
        put(q.limitUnit == RowLimitUnit::Percent ? " PERCENT ROWS ONLY" : " ROWS ONLY");
      }
    }
  }
  void insert(const ModelStatement &q) {
    if (q.firebirdUpsert && (!firebird() || program.sourceDialect != dialect ||
        q.insertSource != InsertSource::Values || q.rows.size() != 1 || !q.conflicts.empty() ||
        q.replaceExisting || q.cockroachUpsert))
      fail("UPDATE OR INSERT requires Firebird matching and write semantics");
    if (q.replaceExisting && (!mysql() || !q.conflicts.empty()))
      fail("REPLACE requires native delete/insert and unique-key semantics");
    if (q.cockroachUpsert && (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::CockroachUpsert) ||
        program.sourceExtension != targetExtension || q.replaceExisting || !q.conflicts.empty() ||
        q.identityOverride != IdentityOverride::None))
      fail("UPSERT requires native CockroachDB primary-key conflict semantics");
    put(q.firebirdUpsert ? "UPDATE OR INSERT " :
        q.cockroachUpsert ? "UPSERT " : q.replaceExisting ? "REPLACE " : "INSERT ");
    if (q.mySqlDelayed) {
      if (dialect != Dialect::MySQL || program.sourceDialect != dialect)
        fail("DELAYED requires its original MySQL insert semantics");
      put("DELAYED ");
    }
    for (const auto &modifier : q.modifiers) {
      static const std::unordered_set<std::string> allowed = {
          "IGNORE",     "LOW_PRIORITY", "HIGH_PRIORITY", "OR IGNORE",
          "OR REPLACE", "OR ABORT",     "OR ROLLBACK",   "OR FAIL"};
      if (!allowed.count(modifier))
        fail("unsupported INSERT modifier");
      put(modifier);
      put(" ");
    }
    top(q);
    put("INTO ");
    target(q);
    if (!q.columns.empty()) {
      put(" (");
      separated(q.columns, [&](const auto &col) { identifier(col); });
      put(")");
    }
    if (mssql())
      returning(q);
    identityOverride(q.identityOverride, q.insertSource == InsertSource::DefaultValues);
    switch (q.insertSource) {
    case InsertSource::Values:
      writeValues(q);
      break;
    case InsertSource::Query:
      put(" ");
      statement(q.source);
      break;
    case InsertSource::DefaultValues:
      put(" DEFAULT VALUES");
      break;
    case InsertSource::Assignments:
      put(" SET ");
      assignments(q, q.assignments);
      break;
    default:
      fail("INSERT source missing", DiagnosticCode::InvalidQueryShape);
    }
    if (q.firebirdUpsert) {
      if (!q.firebirdUpsert->matching.empty()) {
        put(" MATCHING (");
        separated(q.firebirdUpsert->matching, [&](const auto &column) { identifier(column); });
        put(")");
      }
      order(q);
      pagination(q);
    }
    if ((!sqlite() && q.conflicts.size() > 1) || (sqlite() && !q.conflicts.empty() &&
        (program.sourceDialect != Dialect::SQLite || q.insertSource == InsertSource::DefaultValues)))
      fail("UPSERT branches require their native dialect and a supported INSERT source");
    for (std::size_t i = 0; i < q.conflicts.size(); ++i) {
      tick();
      const auto &arm = q.conflicts[i];
      if (arm.targets.empty() && i + 1 != q.conflicts.size())
        fail("only the final SQLite ON CONFLICT clause may omit its target", DiagnosticCode::InvalidQueryShape);
      conflictArm(q, arm);
    }
    if (!mssql())
      returning(q);
  }
  void conflictArm(const ModelStatement &q, const ModelConflict &conflict) {
    if (!conflict.rowAlias.empty()) {
      if (dialect != Dialect::MySQL || q.replaceExisting ||
          (q.insertSource != InsertSource::Values && q.insertSource != InsertSource::Assignments))
        fail("incoming row aliases require native MySQL VALUES or SET");
      put(" AS ");
      identifier(conflict.rowAlias);
      if (!conflict.columnAliases.empty()) {
        put("(");
        separated(conflict.columnAliases, [&](const auto &col) { identifier(col); });
        put(")");
      }
    }
    if (isDuplicateKeyAction(conflict.action)) {
      const bool openGauss = targetExtension == SqlExtension::OpenGauss && program.sourceExtension == targetExtension;
      if (!mysql() && !openGauss) fail("ON DUPLICATE KEY UPDATE requires a compatible native target");
      put(" ON DUPLICATE KEY UPDATE ");
      if (conflict.action == ConflictClause::Action::DuplicateKeyNothing) {
        if (!openGauss) fail("ON DUPLICATE KEY UPDATE NOTHING requires openGauss");
        put("NOTHING");
      } else assignments(q, conflict.assignments);
      if (conflict.where) {
        if (!openGauss) fail("ON DUPLICATE KEY UPDATE WHERE requires openGauss");
        put(" WHERE ");
        expr(q, conflict.where);
      }
    } else if (conflict.action != ConflictClause::Action::None) {
      if ((!pg() && !sqlite()) || program.sourceDialect != dialect)
        fail("ON CONFLICT requires the same dialect's uniqueness behavior");
      const auto select = conflict.action == ConflictClause::Action::Select;
      if (select && (!hasFeatureGrammar(program.sourceProfile(), SqlFeature::PostgresConflictSelect) ||
                     (conflict.targets.empty() && conflict.constraint.empty()) || q.returning.empty() ||
                     !conflict.assignments.empty()))
        fail("ON CONFLICT DO SELECT needs a native PostgreSQL conflict target and RETURNING");
      if (!select && conflict.selectLock)
        fail("conflict row locking requires DO SELECT", DiagnosticCode::InvalidQueryShape);
      put(" ON CONFLICT");
      if (!conflict.targets.empty()) {
        put(" (");
        separated(conflict.targets, [&](const auto &target) {
          if (target.parenthesized) put("(");
          expr(q, target.expression, target.parenthesized ? ExpressionRoot::Delimited : ExpressionRoot::Default);
          if (target.parenthesized) put(")");
          if (!target.collation.empty()) {
            put(" COLLATE ");
            put(collationName(target.collation));
          }
          if (!target.operatorClass.empty()) {
            if (!pg()) fail("operator classes require a native PostgreSQL conflict target");
            put(" ");
            name(target.operatorClass);
            if (!target.operatorClassOptions.empty())
              postgresIndexOptions(target.operatorClassOptions, false);
          }
          if (target.sort == ConflictSort::Ascending) put(" ASC");
          else if (target.sort == ConflictSort::Descending) put(" DESC");
        });
        put(")");
      } else if (!conflict.constraint.empty()) {
        put(" ON CONSTRAINT ");
        identifier(conflict.constraint);
      }
      if (conflict.targetWhere) {
        put(" WHERE ");
        expr(q, conflict.targetWhere);
      }
      if (conflict.action == ConflictClause::Action::Nothing)
        put(" DO NOTHING");
      else {
        if (select) {
          put(" DO SELECT");
          if (conflict.selectLock) {
            put(" FOR ");
            put(rowLockStrengthName(*conflict.selectLock));
          }
        } else {
          put(" DO UPDATE SET ");
          assignments(q, conflict.assignments);
        }
        if (conflict.where) {
          put(" WHERE ");
          expr(q, conflict.where);
        }
      }
    }
  }
  void identityOverride(IdentityOverride mode, bool defaults) {
    if (mode == IdentityOverride::None) return;
    if ((!pg() && !firebird() && dialect != Dialect::HsqlDb) || program.sourceDialect != dialect || defaults)
      fail("OVERRIDING requires native identity semantics");
    if (mode == IdentityOverride::System) put(" OVERRIDING SYSTEM VALUE");
    else if (mode == IdentityOverride::User) put(" OVERRIDING USER VALUE");
    else fail("unknown identity override mode", DiagnosticCode::InvalidQueryShape);
  }
  void db2BusinessPortion(const ModelStatement &q, const std::optional<Db2BusinessPortion> &portion) {
    if (!portion) return;
    if (!db2() || targetExtension != SqlExtension::None)
      fail("Db2 BUSINESS_TIME period writes require native application-time semantics");
    put(" FOR PORTION OF BUSINESS_TIME FROM ");
    expr(q, portion->from);
    put(" TO ");
    expr(q, portion->to);
  }
  void update(const ModelStatement &q) {
    put("UPDATE ");
    for (const auto &modifier : q.modifiers) {
      if (modifier != "LOW_PRIORITY" && modifier != "IGNORE" &&
          modifier.rfind("OR ", 0) != 0)
        fail("unsupported UPDATE modifier");
      put(modifier);
      put(" ");
    }
    top(q);
    if (mysql())
      relation(q, q.sourceFrom);
    else
      target(q, !mssql());
    db2BusinessPortion(q, q.db2BusinessPortion);
    put(" SET ");
    assignments(q, q.assignments);
    if (mssql())
      returning(q);
    if (!mysql() && q.sourceFrom) {
      put(" FROM ");
      relation(q, q.sourceFrom);
    }
    where(q);
    exasolSkyline(q);
    if (firebird()) {
      order(q);
      pagination(q);
    } else if (mysql()) {
      order(q);
      if (q.limit) {
        put(" LIMIT ");
        expr(q, q.limit);
      }
    }
    if (!mssql())
      returning(q);
  }
  void deleteStatement(const ModelStatement &q) {
    const auto &deletionTarget=q.targetReference?q.targetReference:q.target;
    if (dialect == Dialect::MariaDB && program.sourceDialect != Dialect::MariaDB &&
        q.deleteTargets.empty() && deletionTarget && !deletionTarget->alias.empty())
      fail("MariaDB single-table DELETE aliases require a version-aware source");
    if (!mysql() && !q.modifiers.empty()) fail("DELETE modifiers require a MySQL-family target");
    put("DELETE ");
    for (const auto &modifier : q.modifiers) {
      if (modifier != "LOW_PRIORITY" && modifier != "QUICK" &&
          modifier != "IGNORE")
        fail("unsupported DELETE modifier");
    }
    const std::vector<std::string_view> modifierOrder=dialect==Dialect::OceanBase?
        std::vector<std::string_view>{"IGNORE","LOW_PRIORITY","QUICK"}:
        std::vector<std::string_view>{"LOW_PRIORITY","QUICK","IGNORE"};
    for (const auto modifier:modifierOrder)
      if (std::find(q.modifiers.begin(),q.modifiers.end(),modifier)!=q.modifiers.end()) {
        put(modifier);
        put(" ");
      }
    top(q);
    if (mysql() && !q.deleteTargets.empty()) {
      separated(q.deleteTargets, [&](const auto &n) { name(n); });
      put(" FROM ");
      relation(q, q.sourceFrom);
    } else if (mssql() && q.sourceFrom) {
      target(q, false);
      returning(q);
      put(" FROM ");
      relation(q, q.sourceFrom);
    } else {
      put("FROM ");
      target(q);
      db2BusinessPortion(q, q.db2BusinessPortion);
      if (mssql())
        returning(q);
      if (q.sourceFrom) {
        put(oracle() ? " FROM " : " USING ");
        relation(q, q.sourceFrom);
      }
    }
    where(q);
    exasolSkyline(q);
    if (firebird()) {
      order(q);
      pagination(q);
    } else if (mysql()) {
      order(q);
      if (q.limit) {
        put(" LIMIT ");
        expr(q, q.limit);
      }
    }
    if (!mssql())
      returning(q);
  }
  void writeValues(const ModelStatement &q) {
    if (q.rows.empty()) fail("VALUES has no rows", DiagnosticCode::InvalidQueryShape);
    put(" VALUES ");
    separated(q.rows, [&](const auto &row) {
      put("(");
      separated(row, [&](auto value) { expr(q, value); });
      put(")");
    });
  }
  void h2KeyedMerge(const ModelStatement &q) {
    put("MERGE INTO ");
    target(q, false);
    if (!q.columns.empty()) {
      put(" (");
      separated(q.columns, [&](const auto &column) { identifier(column); });
      put(")");
    }
    if (!q.h2MergeKeys->empty()) {
      put(" KEY (");
      separated(*q.h2MergeKeys, [&](const auto &column) { identifier(column); });
      put(")");
    }
    if (q.insertSource == InsertSource::Values)
      writeValues(q);
    else if (q.insertSource == InsertSource::Query) {
      put(" ");
      statement(q.source);
    } else {
      fail("H2 MERGE requires VALUES or a source query", DiagnosticCode::InvalidQueryShape);
    }
  }
  void sqlServerStatisticsOptions(const std::vector<SqlServerStatisticsOption> &options) {
    if (options.empty()) return;
    put(" WITH ");
    separated(options, [&](const auto &option) {
      put(sqlServerStatisticsOptionName(option.kind));
      if (const auto *sample = std::get_if<SqlServerStatisticsSample>(&option.value)) {
        put(" " + std::to_string(sample->size));
        put(sample->percent ? " PERCENT" : " ROWS");
      } else if (const auto *partitions = std::get_if<SqlServerStatisticsPartitions>(&option.value)) {
        put(" ON PARTITIONS (");
        separated(*partitions, [&](const auto &partition) {
          put(std::to_string(partition.first));
          if (partition.second) put(" TO " + std::to_string(*partition.second));
        });
        put(")");
      } else if (const auto *value = std::get_if<bool>(&option.value)) {
        put(*value ? " = ON" : " = OFF");
      } else if (const auto *value = std::get_if<std::uint64_t>(&option.value)) {
        put(" = " + std::to_string(*value));
      }
    });
  }
  const OracleCollectionMethodSpec &nativeOracleCollectionMethod(OracleCollectionMethod method, bool procedure) {
    const auto *spec = oracleCollectionMethodSpec(method);
    if (!oracle() || program.sourceDialect != Dialect::Oracle || targetExtension != SqlExtension::None ||
        program.sourceExtension != SqlExtension::None || !spec || spec->procedure() != procedure)
      fail("collection methods require native Oracle PL/SQL");
    return *spec;
  }
  void merge(const ModelStatement &q) {
    if ((dialect == Dialect::Derby || program.sourceDialect == Dialect::Derby) && dialect != program.sourceDialect)
      fail("Derby MERGE requires native branch binding and generated column semantics");
    if ((db2() || program.sourceDialect == Dialect::Db2) && dialect != program.sourceDialect)
      fail("Db2 MERGE requires native row matching and update semantics");
    if (q.db2MergeElseIgnore && !db2())
      fail("ELSE IGNORE is specific to Db2 LUW MERGE");
    if ((h2() || program.sourceDialect == Dialect::H2) && dialect != program.sourceDialect)
      fail("H2 MERGE requires native row matching and update semantics");
    if (q.h2MergeKeys) {
      if (!h2()) fail("KEY-based MERGE requires H2");
      h2KeyedMerge(q);
      return;
    }
    const bool oracleReturning = hasFeatureGrammar({dialect, targetExtension}, SqlFeature::OracleMergeReturning) &&
        program.sourceDialect == dialect && program.sourceExtension == targetExtension;
    if ((!mssql() && q.outputInto) || (!mssql() && !pg() && !oracleReturning && !q.returning.empty()) ||
        (!oracleReturning && !q.returningInto.empty()))
      fail("MERGE output clauses are not covered");
    if (mysql() || sqlite())
      fail("MERGE is unavailable in target dialect");
    if (!q.mergeOn || !q.sourceFrom || q.mergeClauses.empty())
      fail("incomplete MERGE model", DiagnosticCode::InvalidQueryShape);
    put("MERGE ");
    top(q);
    put("INTO ");
    target(q);
    put(" USING ");
    relation(q, q.sourceFrom);
    put(" ON ");
    if (oracle())
      put("(");
    expr(q, q.mergeOn);
    if (oracle())
      put(")");
    for (const auto &clause : q.mergeClauses) {
      put(" WHEN ");
      if (clause.match == MergeMatch::Matched)
        put("MATCHED");
      else if (clause.match == MergeMatch::NotMatchedTarget)
        put("NOT MATCHED");
      else {
        if (!mssql() && !(pg() && program.sourceDialect == dialect))
          fail("NOT MATCHED BY SOURCE is unavailable in target baseline");
        put("NOT MATCHED BY SOURCE");
      }
      if (!oracle() && clause.condition) {
        put(" AND ");
        expr(q, clause.condition);
      }
      put(" THEN ");
      if (clause.db2Signal && clause.action != MergeAction::Signal)
        fail("invalid Db2 MERGE SIGNAL action", DiagnosticCode::InvalidQueryShape);
      switch (clause.action) {
      case MergeAction::Update:
        put("UPDATE SET ");
        assignments(q, clause.assignments);
        db2BusinessPortion(q, clause.db2BusinessPortion);
        break;
      case MergeAction::Delete:
        if (oracle())
          fail("Oracle MERGE DELETE must follow UPDATE");
        put("DELETE");
        db2BusinessPortion(q, clause.db2BusinessPortion);
        break;
      case MergeAction::Nothing:
        if (dialect != Dialect::PostgreSQL)
          fail("DO NOTHING is PostgreSQL-specific");
        put("DO NOTHING");
        break;
      case MergeAction::Signal:
        if (!db2() || !clause.db2Signal || !validDb2MergeSqlState(clause.db2Signal->sqlState))
          fail("invalid Db2 MERGE SIGNAL action", DiagnosticCode::InvalidQueryShape);
        put("SIGNAL SQLSTATE ");
        literal(clause.db2Signal->sqlState);
        if (clause.db2Signal->message) {
          put(" SET MESSAGE_TEXT = ");
          expr(q, clause.db2Signal->message, ExpressionRoot::Delimited);
        }
        break;
      case MergeAction::Insert:
        put("INSERT");
        if (!clause.columns.empty()) {
          put(" (");
          separated(clause.columns,
                    [&](const auto &column) { identifier(column); });
          put(")");
        }
        identityOverride(clause.identityOverride, clause.defaultValues);
        if (clause.defaultValues) {
          if (oracle() || db2())
            fail("this MERGE dialect requires an explicit VALUES list");
          put(" DEFAULT VALUES");
        } else {
          put(" VALUES (");
          separated(clause.values, [&](auto id) { expr(q, id); });
          put(")");
        }
        break;
      }
      if (oracle() && clause.condition) {
        put(" WHERE ");
        expr(q, clause.condition);
      }
      if (clause.deleteWhere) {
        if (!oracle() || clause.action != MergeAction::Update)
          fail("post-update DELETE predicate is Oracle-specific");
        put(" DELETE WHERE ");
        expr(q, clause.deleteWhere);
      }
    }
    if (q.db2MergeElseIgnore) put(" ELSE IGNORE");
    writeIsolation(q);
    if (mssql() || pg() || oracleReturning) returning(q);
  }
  void ddl(const ModelStatement &);
  void postgresPrivilege(const ModelStatement &);
  void postgresSearchPathSetting(const PgSearchPath &);
  void postgresParameterSetting(const PgRuntimeSetting &);
  void postgresPersistedSetting(const PgRoleSetting &);
  void postgresNamespace(const ModelStatement &, const ModelDdl &);
  void postgresRole(const ModelStatement &);
  void postgresForeignData(const ModelStatement &);
  void postgresEventTrigger(const ModelStatement &);
  void postgresForeignOptions(const std::vector<PgForeignOption> &, bool leadingSpace = true);
  void oraclePrivilege(const ModelStatement &);
  void mySqlPrivilege(const ModelStatement &);
  void sqlServerPermission(const ModelStatement &);
  void postgresRepack(const ModelStatement &);
  void postgresReindex(const ModelStatement &);
  void postgresPublication(const ModelStatement &);
  void postgresSubscription(const ModelStatement &);
  void postgresPartitionBounds(const ModelStatement &, const PgPartitionBounds &);
  void oraclePartition(const ModelStatement &, const BasicOraclePartitionSpec<std::string> &);
  void oraclePartitionValues(const ModelStatement &, const std::vector<std::vector<OraclePartitionBound>> &, bool grouped);
  void oraclePartitionDescriptor(const ModelStatement &, const OraclePartitionDescriptor<std::string> &,
                                 bool subpartition, bool grouped);
  void oraclePartitionOperation(const ModelStatement &,
                                const BasicOraclePartitionOperation<std::string, std::vector<std::string>> &);
  void postgresWalWait(const ModelStatement &);
  void postgresRoutineIdentity(const BasicRoutineIdentity<std::string, std::vector<std::string>> &);
  void oracleIndexOptions(const ModelOracleIndex &);
  void oracleMaterializedOptions(const ModelOracleView &);
  void oracleDomainIndex(const ModelStatement &,
                         const BasicOracleDomainIndex<std::string, std::vector<std::string>> &);
  void writeIsolation(const ModelStatement &q) {
    if (!q.db2WriteIsolation) return;
    const auto level = db2IsolationName(*q.db2WriteIsolation->level);
    if (level.empty()) fail("invalid Db2 write isolation level", DiagnosticCode::InvalidQueryShape);
    put(" WITH ");
    put(level);
  }

public:
  Printer(const ModelProgram &p,Dialect d,GenerationOptions opts,ExpressionColumnResolver resolver={},
          ExpressionQueryResolver queries={})
      : Printer(p, DialectProfile{d}, std::move(opts), std::move(resolver), std::move(queries)) {}
  Printer(const ModelProgram &p, DialectProfile target, GenerationOptions opts,
          ExpressionColumnResolver resolver = {}, ExpressionQueryResolver queries = {})
      : program(p), dialect(target.dialect), targetExtension(target.extension),
        options(std::move(opts)), columns(std::move(resolver)), subqueries(std::move(queries)) {}
  void statement(QueryId id, std::size_t outerLocks = 0) {
    tick();
    if (active.size() >= options.maxNesting ||
        std::find(active.begin(), active.end(), id) != active.end())
      fail("cyclic or excessive query nesting", DiagnosticCode::ResourceLimit);
    const auto &q = query(id);
    const auto oldOrigin = origin;
    origin = q.origin;
    if (targetExtension == SqlExtension::PrestoSql && (q.kind == StatementKind::Update ||
        q.kind == StatementKind::Merge || q.kind == StatementKind::Truncate))
      fail("this statement is unavailable in PrestoSQL 350", DiagnosticCode::UnsupportedVersion);
    if (active.empty() && !usesCoreSqlGrammar(targetExtension)) {
      const DialectProfile target{dialect, targetExtension};
      const bool tableGroup = q.ddl && q.ddl->object == ObjectKind::TableGroup &&
          hasFeatureGrammar(target, SqlFeature::OceanBaseTableGroup) &&
          (q.kind == StatementKind::Create || q.kind == StatementKind::Alter || q.kind == StatementKind::Drop);
      const bool oceanBaseOracleDdl = targetExtension == SqlExtension::OceanBaseOracle && q.ddl &&
          (q.ddl->object == ObjectKind::Table || q.ddl->object == ObjectKind::Sequence) &&
          (q.kind == StatementKind::Create || q.kind == StatementKind::Alter || q.kind == StatementKind::Drop);
      const bool macro = q.ddl && q.ddl->duckDbMacro && hasFeatureGrammar(target, SqlFeature::DuckDbMacros) &&
          (q.kind == StatementKind::Create || q.kind == StatementKind::Drop);
      const bool duckDbTimeZoneSelect = targetExtension == SqlExtension::DuckDb && q.kind == StatementKind::Select &&
          q.tables.empty() && q.ctes.empty() && !q.selectInto && !q.where && !q.having && !q.qualify &&
          !q.setOperation && !q.valuesQuery && !q.projections.empty() &&
          std::all_of(q.projections.begin(), q.projections.end(), [&](const auto &field) {
            return expression(q, field.expression).kind == ExprKind::AtTimeZone;
          }) && std::none_of(q.expressions.begin(), q.expressions.end(), [](const auto &value) { return value.query; });
      const bool openGaussQuery = targetExtension == SqlExtension::OpenGauss &&
          (q.kind == StatementKind::Select || q.kind == StatementKind::Insert);
      const bool openGaussDatabase = targetExtension == SqlExtension::OpenGauss &&
          q.ddl && q.ddl->object == ObjectKind::Database &&
          (q.kind == StatementKind::Create || q.kind == StatementKind::Alter || q.kind == StatementKind::Drop);
      const bool cockroachStatement = targetExtension == SqlExtension::CockroachDb &&
          (q.kind == StatementKind::Select || q.kind == StatementKind::Transaction ||
           q.cockroachUpsert || q.cockroachReturningNothing || q.cockroachExplain);
      const bool yugabyteStatement = targetExtension == SqlExtension::YugabyteDb &&
          (q.postgresExplain || q.kind == StatementKind::Select || q.kind == StatementKind::Transaction ||
           (q.ddl && q.ddl->object == ObjectKind::Type));
      const bool damengStatement = dameng() &&
          (q.kind == StatementKind::Select || q.kind == StatementKind::Insert ||
           q.kind == StatementKind::Update || q.kind == StatementKind::Delete ||
           q.kind == StatementKind::Transaction || q.kind == StatementKind::Call || q.damengIdentityInsert ||
           (q.ddl && (q.ddl->object == ObjectKind::Table || q.ddl->object == ObjectKind::View ||
                      q.ddl->object == ObjectKind::Index || q.ddl->object == ObjectKind::Sequence)));
      const bool prestoStatement = targetExtension == SqlExtension::PrestoSql && program.sourceDialect == Dialect::Trino &&
          (q.kind == StatementKind::Select || q.kind == StatementKind::Insert || q.kind == StatementKind::Delete ||
           q.kind == StatementKind::Call || q.kind == StatementKind::Transaction || q.trinoSession ||
           q.inspection || q.trinoExplain || q.prepared || (q.ddl &&
               (q.ddl->object == ObjectKind::Table || q.ddl->object == ObjectKind::View ||
                q.ddl->object == ObjectKind::Schema || q.ddl->object == ObjectKind::MaterializedView)));
      if (!prestoStatement && (program.sourceDialect != dialect || program.sourceExtension != targetExtension ||
          (!q.oceanBaseExplain && !q.damengExplain && !damengStatement && !tableGroup && !oceanBaseOracleDdl &&
           !macro && !duckDbTimeZoneSelect && !openGaussQuery && !openGaussDatabase &&
           !cockroachStatement && !yugabyteStatement)))
        fail("the target compatibility profile has no verified emitter for this statement");
    }
    if (q.prewhere || (q.qualify && (!h2() || program.sourceDialect != dialect)) ||
        q.limitBy || (q.groupByAll && (!oracle() || program.sourceDialect != dialect)) ||
        q.clickHouseInterpolation ||
        std::any_of(q.orderBy.begin(), q.orderBy.end(), [](const auto &item) {
          return bool(item.clickHouseFill);
        }) ||
        std::any_of(q.tables.begin(), q.tables.end(), [](const auto &table) { return table.finalRead || table.clickHouseSampling; }))
      fail("target has no proven mapping for the source query modifier");
    if (q.db2Read && (!db2() || program.sourceDialect != dialect || q.kind != StatementKind::Select))
      fail("Db2 isolation, cursor and optimization clauses have no proven target mapping");
    if (q.db2WriteIsolation &&
        (!db2() || program.sourceDialect != dialect || !q.db2WriteIsolation->level ||
         (q.kind != StatementKind::Insert && q.kind != StatementKind::Update &&
          q.kind != StatementKind::Delete && q.kind != StatementKind::Merge)))
      fail("Db2 write isolation requires a native INSERT, UPDATE, DELETE or MERGE");
    if (db2() && q.kind == StatementKind::Select && !q.from && !q.setOperation && !q.valuesQuery)
      fail("Db2 SELECT requires a FROM relation; a FROM-less query needs an explicit rewrite");
    if (db2() && (q.insertSource == InsertSource::DefaultValues ||
                  ((q.kind == StatementKind::Update || q.kind == StatementKind::Delete) && q.sourceFrom)))
      fail("target Db2 requires an explicit rewrite of this write statement");
    if (!q.rowLocks.empty() &&
        (dialect != program.sourceDialect || program.sourceExtension != targetExtension ||
         (!mysql() && !pg() && !oracle() && !h2()) || (q.setOperation && !h2() && (!mysql() || dialect == Dialect::MySQL)) ||
         (q.valuesQuery && dialect != Dialect::MySQL) || q.kind != StatementKind::Select))
      fail("cannot generate row locking for the target dialect or statement");
    const auto emittedLocks = q.setOperation || q.mySqlQueryGroup ? mySqlRowLockSuffixCount(q) : q.rowLocks.size();
    if (!q.distinctOn.empty() && (!q.distinct || q.kind != StatementKind::Select ||
                                 q.setOperation || q.valuesQuery))
      fail("invalid DISTINCT ON query shape", DiagnosticCode::InvalidQueryShape);
    if (q.sqlServerOutput && (q.kind != StatementKind::Select || q.valuesQuery))
      fail("FOR output requires a SELECT query", DiagnosticCode::InvalidQueryShape);
    if (q.mysqlFileOutput) {
      const auto &output = *q.mysqlFileOutput;
      if (dialect != Dialect::MySQL || program.sourceDialect != dialect)
        fail("SELECT INTO file output requires native MySQL file semantics");
      if (q.kind != StatementKind::Select || q.selectInto ||
          (!q.setOperation && output.placement == MySqlFileOutputPlacement::Projection &&
           (q.valuesQuery || q.tableQuery != TableQuerySyntax::None)) ||
          (output.placement == MySqlFileOutputPlacement::BeforeLock && !emittedLocks) ||
          (output.dumpFile && (!output.format.delimiters.empty() || output.format.characterSet)))
        fail("invalid MySQL file output shape", DiagnosticCode::InvalidQueryShape);
    }
    if (q.mysqlSelectInto) {
      const auto &into = *q.mysqlSelectInto;
      if (dialect != Dialect::MySQL || program.sourceDialect != dialect)
        fail("SELECT INTO variables require native MySQL assignment semantics");
      if (q.kind != StatementKind::Select || q.selectInto || q.mysqlFileOutput || into.targets.empty() ||
          (!q.setOperation && into.placement == MySqlIntoPlacement::Projection &&
           (q.valuesQuery || q.tableQuery != TableQuerySyntax::None)) ||
          (into.placement == MySqlIntoPlacement::BeforeLock && !emittedLocks))
        fail("invalid MySQL SELECT INTO variable destination", DiagnosticCode::InvalidQueryShape);
    }
    if (q.hierarchy && (!oracle() || program.sourceDialect != dialect || !q.hierarchy->connectBy ||
                        q.kind != StatementKind::Select || q.setOperation || !q.from))
      fail("Oracle hierarchical clauses require a native SELECT query block", DiagnosticCode::InvalidQueryShape);
    active.push_back(id);
    const bool mariaDbRecordFieldWidth = q.selectInto && q.selectInto->mariaDbRecordFieldWidth &&
        dialect == Dialect::MariaDB && program.sourceDialect == dialect &&
        q.selectInto->fields.size() == 1 && q.selectInto->fields.front().target == 0;
    if (q.selectInto && (q.kind != StatementKind::Select || q.setOperation || q.valuesQuery ||
        q.tableQuery != TableQuerySyntax::None || q.selectInto->targets.empty() ||
        (q.selectInto->recordTarget || mariaDbRecordFieldWidth ? q.selectInto->targets.size() != 1
                                                               : q.selectInto->targets.size() != q.projections.size()) ||
        (pg() && q.selectInto->mode == SelectIntoMode::SingleRowOrUnchanged) ||
        (oracle() && q.selectInto->mode != SelectIntoMode::ExactlyOne) ||
        ((mysql() || firebird()) && q.selectInto->mode != SelectIntoMode::SingleRowOrUnchanged) ||
        (firebird() && !q.context.firebirdPsql) ||
        (!pg() && !oracle() && !mysql() && !firebird())))
      fail("invalid SELECT INTO assignment for target dialect", DiagnosticCode::InvalidQueryShape);
    if (q.limitUnit == RowLimitUnit::Percent &&
        (!oracle() || program.sourceDialect != Dialect::Oracle || q.kind != StatementKind::Select ||
         !q.limit || (q.limitSyntax != LimitSyntax::Fetch &&
          !(dameng() && q.limitSyntax == LimitSyntax::Top))))
      fail("percentage pagination requires native row-limit semantics");
    if (q.limitWithTies && (q.kind != StatementKind::Select || !q.limit ||
        (q.orderBy.empty() && !oracle()) || (!pg() && !oracle() && !h2() && !trino() &&
         (!mssql() || q.offset || q.setOperation))))
      fail("target cannot express this WITH TIES row limit");
    if (!q.ctes.empty()) {
      put(q.recursiveWith ? "WITH RECURSIVE " : "WITH ");
      separated(q.ctes, [&](const auto &cte) {
        if (query(cte.query).kind!=StatementKind::Select &&
            (!pg() || program.sourceDialect!=Dialect::PostgreSQL))
          fail("target cannot represent a PostgreSQL data-modifying CTE");
        identifier(cte.name);
        if (!cte.columns.empty()) {
          put(" (");
          separated(cte.columns, [&](const auto &n) { identifier(n); });
          put(")");
        }
        put(" AS ");
        if (cte.materialization != CteMaterialization::Default) {
          if (program.sourceDialect != dialect || (!pg() && dialect != Dialect::SQLite))
            fail("target cannot preserve this CTE materialization directive");
          switch (cte.materialization) {
          case CteMaterialization::Materialized: put("MATERIALIZED "); break;
          case CteMaterialization::NotMaterialized: put("NOT MATERIALIZED "); break;
          default: fail("invalid CTE materialization directive", DiagnosticCode::InvalidQueryShape);
          }
        }
        put("(");
        statement(cte.query);
        put(")");
        if ((cte.search || cte.cycle) && (!pg() || program.sourceDialect != Dialect::PostgreSQL || !q.recursiveWith))
          fail("CTE SEARCH and CYCLE require native PostgreSQL recursive traversal semantics");
        if (cte.search) {
          const auto &search = *cte.search;
          put(search.order == CteSearchOrder::DepthFirst ? " SEARCH DEPTH FIRST BY " : " SEARCH BREADTH FIRST BY ");
          separated(search.keys, [&](const auto &key) { identifier(key); });
          put(" SET ");
          identifier(search.sequenceColumn);
        }
        if (cte.cycle) {
          const auto &cycle = *cte.cycle;
          put(" CYCLE ");
          separated(cycle.keys, [&](const auto &key) { identifier(key); });
          put(" SET ");
          identifier(cycle.markColumn);
          if (cycle.markValue && cycle.defaultValue) {
            put(" TO ");
            expr(q, cycle.markValue);
            put(" DEFAULT ");
            expr(q, cycle.defaultValue);
          }
          put(" USING ");
          identifier(cycle.pathColumn);
        }
      });
      put(" ");
    }
    switch (q.kind) {
    case StatementKind::TiDbRecovery: {
      if (dialect != Dialect::TiDB || program.sourceDialect != dialect || !q.tiDbRecovery)
        fail("recovery requires the original TiDB DDL history semantics");
      using Action = TiDbRecoveryAction;
      const auto &command = *q.tiDbRecovery;
      const bool byJob = command.action == Action::RecoverJob;
      const bool recover = byJob || command.action == Action::RecoverTable;
      if ((byJob && (!command.job || !command.historicalName.empty())) ||
          (!recover && command.job) || (recover && command.newName) ||
          (command.job && *command.job > static_cast<std::uint64_t>(INT64_MAX)))
        fail("invalid TiDB recovery command arguments", DiagnosticCode::InvalidQueryShape);
      put(tiDbRecoveryName(command.action));
      if (command.action != Action::RecoverJob) {
        if (command.historicalName.empty() || command.historicalName.size() >
            (command.action == Action::FlashbackDatabase ? 1u : 2u))
          fail("invalid historical recovery name", DiagnosticCode::InvalidQueryShape);
        put(" ");
        name(command.historicalName);
      }
      if (command.job) put(" " + std::to_string(*command.job));
      if (command.newName) {
        put(" TO ");
        identifier(*command.newName);
      }
      break;
    }
    case StatementKind::TiDbIndexAdvisor: {
      if (dialect != Dialect::TiDB || program.sourceDialect != dialect || !q.tiDbIndexAdvisor)
        fail("the index advisor requires native TiDB workload and settings semantics");
      const auto &command = *q.tiDbIndexAdvisor;
      const auto action = tiDbAdvisorActionName(command.action);
      if (action.empty() || (command.action != TiDbAdvisorAction::Run && command.queryText) ||
          (command.action == TiDbAdvisorAction::Show && !command.options.empty()) ||
          (command.action == TiDbAdvisorAction::Set && command.options.empty()))
        fail("invalid TiDB index advisor action or arguments", DiagnosticCode::InvalidQueryShape);
      put("RECOMMEND INDEX ");
      put(action);
      if (command.queryText) {
        const auto &text = expression(q, command.queryText);
        if (text.kind != ExprKind::String)
          fail("TiDB index advisor FOR expects quoted SQL text", DiagnosticCode::InvalidQueryShape);
        put(" FOR ");
        literal(text.value);
      }
      if (!command.options.empty()) put(command.action == TiDbAdvisorAction::Run ? " WITH " : " ");
      bool comma = false;
      for (const auto &option : command.options) {
        const auto name = tiDbAdvisorOptionName(option.kind);
        if (name.empty() || (option.kind == TiDbAdvisorOptionKind::Timeout) != std::holds_alternative<std::string>(option.value))
          fail("invalid TiDB index advisor option", DiagnosticCode::InvalidQueryShape);
        if (comma) put(", ");
        comma = true;
        put(name);
        put(" = ");
        if (const auto *duration = std::get_if<std::string>(&option.value))
          literal(*duration);
        else
          put(std::to_string(std::get<std::uint64_t>(option.value)));
      }
      break;
    }
    case StatementKind::Explain: {
      if (q.db2Explain) {
        const auto &explain = *q.db2Explain;
        if (!db2() || program.sourceDialect != dialect || !q.source || !db2ExplainStatementKind(query(q.source).kind))
          fail("Db2 EXPLAIN requires its native planner and a supported SQL statement");
        put("EXPLAIN ");
        switch (explain.plan) {
        case Db2ExplainPlan::Selection: put("PLAN SELECTION"); break;
        case Db2ExplainPlan::All: put("ALL"); break;
        case Db2ExplainPlan::Plan: put("PLAN"); break;
        }
        switch (explain.snapshot) {
        case Db2ExplainSnapshot::None: break;
        case Db2ExplainSnapshot::Include: put(" WITH SNAPSHOT"); break;
        case Db2ExplainSnapshot::Only: put(" FOR SNAPSHOT"); break;
        }
        if (explain.reoptOnce) put(" WITH REOPT ONCE");
        if (explain.queryNumber) {
          if (!*explain.queryNumber || *explain.queryNumber > 2147483647u)
            fail("invalid Db2 EXPLAIN query number", DiagnosticCode::InvalidQueryShape);
          put(" SET QUERYNO = " + std::to_string(*explain.queryNumber));
        }
        if (explain.queryTag) {
          if (explain.queryTag->size() > 20 || explain.queryTag->find('\0') != std::string::npos)
            fail("invalid Db2 EXPLAIN query tag", DiagnosticCode::InvalidQueryShape);
          put(" SET QUERYTAG = ");
          literal(*explain.queryTag);
        }
        put(" FOR ");
        statement(q.source);
        break;
      }
      if (q.trinoExplain) {
        if (!trino() || program.sourceDialect != Dialect::Trino || !q.source)
          fail("Trino EXPLAIN requires the native planner and a source statement");
        const auto &explain = *q.trinoExplain;
        if (const auto error = trinoExplainError(explain, targetExtension); !error.empty())
          fail(std::string(error), DiagnosticCode::InvalidQueryShape);
        put(explain.analyze ? "EXPLAIN ANALYZE " : "EXPLAIN ");
        if (explain.verbose) put("VERBOSE ");
        if (!explain.options.empty()) {
          put("(");
          separated(explain.options, [&](const TrinoExplainOption &option) {
            const auto name = trinoExplainOptionName(option.value);
            if (name.empty()) fail("invalid Trino EXPLAIN option", DiagnosticCode::InvalidQueryShape);
            put(std::holds_alternative<TrinoExplainType>(option.value) ? "TYPE " : "FORMAT ");
            put(name);
          });
          put(") ");
        }
        statement(q.source);
        break;
      }
      if (q.damengExplain) {
        const auto &command = *q.damengExplain;
        if (targetExtension != SqlExtension::Dameng || program.sourceExtension != targetExtension || !q.source ||
            (command.planName && !command.structured) ||
            (command.structured && query(q.source).kind == StatementKind::Merge))
          fail("Dameng EXPLAIN requires its native execution-plan form");
        put("EXPLAIN ");
        if (command.planName) {
          put("AS ");
          identifier(*command.planName);
          put(" ");
        }
        if (command.structured) put("FOR ");
        statement(q.source);
        break;
      }
      if (q.oceanBaseExplain) {
        if (program.sourceDialect != dialect || program.sourceExtension != targetExtension ||
            !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::OceanBaseExplainNative) || !q.source)
          fail("OceanBase EXPLAIN requires the source tenant mode");
        const auto &command = *q.oceanBaseExplain;
        put("EXPLAIN ");
        if (!command.into.empty()) {
          if (command.into.size() > 2) fail("invalid OceanBase EXPLAIN destination");
          put("INTO ");
          name(command.into);
          put(" ");
        }
        if (command.statementId) {
          put("SET STATEMENT_ID = ");
          literal(*command.statementId);
          put(" ");
        }
        const auto mode = oceanBaseExplainModeName(command.mode);
        if (!mode.empty()) { put(mode); put(" "); }
        const auto pretty = oceanBaseExplainPrettyName(command.pretty);
        if (!pretty.empty()) { put(pretty); put(" "); }
        statement(q.source);
        break;
      }
      if (q.cockroachExplain) {
        if (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::CockroachExplain) ||
            program.sourceExtension != targetExtension || !q.source)
          fail("CockroachDB EXPLAIN requires the original product profile and a source statement");
        const auto &explain = *q.cockroachExplain;
        if (const auto error = cockroachExplainError(explain); !error.empty())
          fail(std::string(error), DiagnosticCode::InvalidQueryShape);
        put(explain.analyze ? "EXPLAIN ANALYZE " : "EXPLAIN ");
        auto options = cockroachExplainFlagNames(explain);
        if (const auto mode = cockroachExplainModeName(explain.mode); !mode.empty())
          options.insert(options.begin(), mode);
        if (!options.empty()) {
          put("(");
          separated(options, [&](std::string_view option) { put(option); });
          put(") ");
        }
        if (explain.mode == CockroachExplainMode::Fingerprint) {
          if (!explain.fingerprintSource || explain.fingerprintSource->empty())
            fail("EXPLAIN (FINGERPRINT) requires the original statement text", DiagnosticCode::InvalidQueryShape);
          put(*explain.fingerprintSource);
        } else {
          statement(q.source);
        }
        break;
      }
      if (q.mysqlExplain) {
        if (dialect != Dialect::MySQL || program.sourceDialect != dialect ||
            program.sourceExtension != SqlExtension::None)
          fail("MySQL EXPLAIN requires the source MySQL plan semantics");
        const auto &explain = *q.mysqlExplain;
        const auto kind = q.source ? query(q.source).kind : StatementKind::Explain;
        if ((explain.connection && (q.source || explain.analyze || explain.schema || explain.intoVariable)) ||
            (!explain.connection && kind != StatementKind::Select && kind != StatementKind::Insert &&
             kind != StatementKind::Update && kind != StatementKind::Delete) ||
            (explain.analyze && explain.format == MySqlExplainFormat::Traditional) ||
            (explain.intoVariable && (explain.analyze || explain.format != MySqlExplainFormat::Json ||
             explain.intoVariable->size() < 2 || explain.intoVariable->front() != '@' || (*explain.intoVariable)[1] == '@')))
          fail("invalid MySQL EXPLAIN statement", DiagnosticCode::InvalidQueryShape);
        put(explain.analyze ? "EXPLAIN ANALYZE " : "EXPLAIN ");
        if (explain.format) {
          const auto format = mySqlExplainFormatName(*explain.format);
          if (format.empty()) fail("invalid MySQL EXPLAIN format", DiagnosticCode::InvalidQueryShape);
          put("FORMAT = ");
          put(format);
          put(" ");
        }
        if (explain.intoVariable) {
          put("INTO ");
          parameter(*explain.intoVariable, true);
          put(" ");
        }
        if (explain.schema) {
          put("FOR SCHEMA ");
          identifier(*explain.schema);
          put(" ");
        }
        if (explain.connection)
          put("FOR CONNECTION " + std::to_string(*explain.connection));
        else
          statement(q.source);
        break;
      }
      if (q.tiDbExplain) {
        if (dialect != Dialect::TiDB || program.sourceDialect != dialect)
          fail("TiDB EXPLAIN requires the native plan semantics");
        const auto &explain = *q.tiDbExplain;
        put(explain.analyze ? "EXPLAIN ANALYZE " : "EXPLAIN ");
        if (explain.format) {
          const auto format = tiDbExplainFormatName(*explain.format);
          if (format.empty()) fail("invalid TiDB EXPLAIN format", DiagnosticCode::InvalidQueryShape);
          put("FORMAT = ");
          literal(std::string(format));
          put(" ");
        }
        if (explain.connection) {
          if (explain.analyze || q.source)
            fail("invalid TiDB EXPLAIN FOR CONNECTION shape", DiagnosticCode::InvalidQueryShape);
          put("FOR CONNECTION " + std::to_string(*explain.connection));
        } else {
          if (!q.source) fail("TiDB EXPLAIN requires a query", DiagnosticCode::InvalidQueryShape);
          statement(q.source);
        }
        break;
      }
      if (q.h2Explain) {
        if (dialect != Dialect::H2 || program.sourceDialect != dialect || !q.source)
          fail("H2 EXPLAIN requires the original dialect and explained statement");
        using Kind = StatementKind;
        const auto kind = query(q.source).kind;
        if (kind != Kind::Select && kind != Kind::Insert && kind != Kind::Update &&
            kind != Kind::Delete && kind != Kind::Merge)
          fail("invalid H2 EXPLAIN statement", DiagnosticCode::InvalidQueryShape);
        put("EXPLAIN ");
        if (*q.h2Explain == H2ExplainMode::PlanFor) put("PLAN FOR ");
        if (*q.h2Explain == H2ExplainMode::Analyze) put("ANALYZE ");
        statement(q.source);
        break;
      }
      if (!pg() || program.sourceDialect != dialect || program.sourceExtension != targetExtension ||
          !q.postgresExplain || !q.source || query(q.source).kind == StatementKind::Explain)
        fail("EXPLAIN requires the source product's query and option semantics");
      put("EXPLAIN ");
      if (!q.postgresExplain->options.empty()) {
        put("(");
        separated(q.postgresExplain->options, [&](const auto &option) {
          using Kind = PgExplainOptionKind;
          const auto key = pgExplainOptionName(option.kind);
          if (key.empty()) fail("invalid EXPLAIN option");
          put(std::string(key) + " ");
          if (const auto *value = std::get_if<PgExplainFormat>(&option.value);
              value && option.kind == Kind::Format && !pgExplainFormatName(*value).empty()) {
            put(std::string(pgExplainFormatName(*value)));
          } else if (const auto *serialization = std::get_if<PgExplainSerialize>(&option.value);
                     serialization && option.kind == Kind::Serialize &&
                     !pgExplainSerializeName(*serialization).empty()) {
            put(std::string(pgExplainSerializeName(*serialization)));
          } else if (const auto *enabled = std::get_if<bool>(&option.value);
                     enabled && option.kind != Kind::Serialize && option.kind != Kind::Format) {
            put(*enabled ? "ON" : "OFF");
          } else {
            fail("EXPLAIN option value does not match its declared type", DiagnosticCode::InvalidQueryShape);
          }
        });
        put(") ");
      }
      if (q.postgresExplain->sourceForIdentifiers)
        put(*q.postgresExplain->sourceForIdentifiers);
      else
        statement(q.source);
      break;
    }
    case StatementKind::Cursor: {
      if (q.sqlServerCursor) {
        sqlServerCursor(q);
        break;
      }
      if (!pg() || program.sourceDialect != dialect || !q.postgresCursor)
        fail("cursor controls require the source PostgreSQL session semantics");
      const auto &cursor = *q.postgresCursor;
      switch (cursor.action) {
      case PgCursorAction::Declare:
        if (!q.source || query(q.source).kind != StatementKind::Select || cursor.name.empty())
          fail("DECLARE CURSOR requires a name and query");
        put("DECLARE ");
        identifier(cursor.name);
        if (cursor.binary) put(" BINARY");
        if (cursor.sensitivity != PgCursorSensitivity::Default)
          put(cursor.sensitivity == PgCursorSensitivity::Asensitive ? " ASENSITIVE" : " INSENSITIVE");
        if (cursor.scroll != PgCursorScroll::Default)
          put(cursor.scroll == PgCursorScroll::Yes ? " SCROLL" : " NO SCROLL");
        put(" CURSOR");
        if (cursor.hold) put(*cursor.hold ? " WITH HOLD" : " WITHOUT HOLD");
        put(" FOR ");
        statement(q.source);
        break;
      case PgCursorAction::Fetch:
      case PgCursorAction::Move: {
        const auto *direction = pgCursorDirectionName(cursor.direction);
        if (cursor.name.empty() || !direction)
          fail("FETCH or MOVE requires a cursor and a valid direction");
        put(cursor.action == PgCursorAction::Fetch ? "FETCH " : "MOVE ");
        put(direction);
        if (cursor.count) put(" " + std::to_string(*cursor.count));
        if (cursor.all) put(" ALL");
        put(" FROM ");
        identifier(cursor.name);
        break;
      }
      case PgCursorAction::Close:
        put("CLOSE ");
        if (cursor.all) put("ALL");
        else identifier(cursor.name);
        break;
      }
      break;
    }
    case StatementKind::MultiInsert: {
      if (!oracle() || program.sourceDialect != dialect || !q.oracleMultiInsert ||
          q.oracleMultiInsert->branches.empty() || !q.source ||
          query(q.source).kind != StatementKind::Select)
        fail("multi-table INSERT requires Oracle row routing semantics");
      const auto &insert = *q.oracleMultiInsert;
      put(insert.first ? "INSERT FIRST" : "INSERT ALL");
      for (const auto &branch : insert.branches) {
        if (branch.condition) {
          put(" WHEN ");
          expr(q, branch.condition);
          put(" THEN");
        } else if (branch.fallback) {
          put(" ELSE");
        }
        for (const auto &destination : branch.targets) {
          put(" INTO ");
          name(destination.table);
          if (!destination.columns.empty()) {
            put(" (");
            separated(destination.columns, [&](const auto &column) { identifier(column); });
            put(")");
          }
          if (!destination.values.empty()) {
            put(" VALUES (");
            separated(destination.values, [&](auto value) { expr(q, value, ExpressionRoot::Delimited); });
            put(")");
          }
        }
      }
      put(" ");
      statement(q.source);
      break;
    }
    case StatementKind::Db2SetIsolation: {
      if (!db2() || program.sourceDialect != dialect || !q.db2SetIsolation)
        fail("Db2 SET CURRENT ISOLATION requires the native session semantics");
      const auto level = q.db2SetIsolation->level;
      const auto value = level ? db2IsolationName(*level) : std::string_view("RESET");
      if (value.empty()) fail("invalid Db2 session isolation level", DiagnosticCode::InvalidQueryShape);
      put("SET CURRENT ISOLATION = ");
      put(value);
      break;
    }
    case StatementKind::Db2SetLockTimeout: {
      if (!db2() || program.sourceDialect != dialect || !q.db2SetLockTimeout)
        fail("Db2 SET CURRENT LOCK TIMEOUT requires native session semantics");
      const auto &setting = *q.db2SetLockTimeout;
      put("SET CURRENT LOCK TIMEOUT = ");
      if (!setting.hostVariable.empty()) {
        if (setting.seconds || !db2SchemaHostVariable(setting.hostVariable))
          fail("invalid Db2 timeout host variable", DiagnosticCode::InvalidQueryShape);
        put(setting.hostVariable);
      } else if (!setting.seconds) {
        put("NULL");
      } else if (*setting.seconds == -1) {
        put("WAIT");
      } else if (*setting.seconds == 0) {
        put("NOT WAIT");
      } else {
        if (*setting.seconds < 1 || *setting.seconds > 32767)
          fail("invalid Db2 lock timeout", DiagnosticCode::InvalidQueryShape);
        put("WAIT " + std::to_string(*setting.seconds));
      }
      break;
    }
    case StatementKind::FirebirdSession: {
      if (!firebird() || program.sourceDialect != dialect || !q.firebirdSession)
        fail("Firebird session management requires native session semantics");
      const auto &action = q.firebirdSession->action;
      if (const auto *rounding = std::get_if<FirebirdDecFloatRounding>(&action)) {
        const auto mode = firebirdDecFloatRoundingName(*rounding);
        if (mode.empty()) fail("invalid Firebird DECFLOAT rounding mode", DiagnosticCode::InvalidQueryShape);
        put("SET DECFLOAT ROUND ");
        put(mode);
      } else if (const auto *traps = std::get_if<FirebirdDecFloatTraps>(&action)) {
        if (traps->mask & ~allFirebirdDecFloatTraps)
          fail("invalid Firebird DECFLOAT trap mask", DiagnosticCode::InvalidQueryShape);
        put("SET DECFLOAT TRAPS TO");
        const char *separator = " ";
        for (std::size_t i = 0; i < firebirdDecFloatTrapNames.size(); ++i) {
          if (!(traps->mask & firebirdDecFloatTrapBit(i))) continue;
          put(separator);
          put(firebirdDecFloatTrapNames[i]);
          separator = ", ";
        }
      } else if (const auto *zone = std::get_if<FirebirdTimeZoneSetting>(&action)) {
        put("SET TIME ZONE ");
        if (zone->zone) {
          if (!firebirdTimeZoneError(*zone->zone).empty())
            fail("invalid Firebird session time zone", DiagnosticCode::InvalidQueryShape);
          firebirdLiteralPrefix(zone->charset);
          if (zone->binary) {
            put("X'");
            put(encodeHexOctets(*zone->zone));
            put("'");
          } else {
            literal(*zone->zone);
          }
        } else {
          put("LOCAL");
        }
      } else {
        put("ALTER SESSION RESET");
      }
      break;
    }
    case StatementKind::Db2SetPath: {
      if (!db2() || program.sourceDialect != dialect || !q.db2SetPath || q.db2SetPath->terms.empty())
        fail("Db2 SET PATH requires the native routine search path");
      put("SET PATH = ");
      separated(q.db2SetPath->terms, [&](const auto &term) {
        switch (term.kind) {
        case Db2PathTermKind::Identifier: identifier(term.value); break;
        case Db2PathTermKind::String: literal(term.value); break;
        case Db2PathTermKind::HostVariable:
          if (!db2SchemaHostVariable(term.value)) fail("invalid Db2 path host variable");
          put(term.value);
          break;
        case Db2PathTermKind::SystemPath: put("SYSTEM PATH"); break;
        case Db2PathTermKind::CurrentPath: put("CURRENT PATH"); break;
        case Db2PathTermKind::PackagePath: put("CURRENT PACKAGE PATH"); break;
        case Db2PathTermKind::User: put("USER"); break;
        }
      });
      break;
    }
    case StatementKind::H2SetMode: {
      if (dialect != Dialect::H2 || !q.h2SetMode || h2ModeName(q.h2SetMode->extension).empty())
        fail("H2 SET MODE requires a supported native compatibility mode");
      put("SET MODE ");
      put(h2ModeName(q.h2SetMode->extension));
      break;
    }
    case StatementKind::InformixDatabaseSession:
      fail("Informix database session commands require native database selection");
    case StatementKind::UseSchema:
      if (program.sourceDialect != Dialect::MonetDb || dialect != Dialect::MonetDb || !q.useSchema)
        fail("schema selection requires native session semantics");
      put("SET SCHEMA ");
      identifier(*q.useSchema);
      break;
    case StatementKind::MySqlDo:
      if (program.sourceDialect != dialect || program.sourceExtension != targetExtension ||
          !hasFeatureGrammar(program.sourceProfile(), SqlFeature::MySqlDo))
        fail("DO requires native expression execution without a result set");
      put("DO ");
      projections(q, q.projections);
      break;
    case StatementKind::MySqlSignal: {
      if ((dialect != Dialect::MySQL && dialect != Dialect::MariaDB) || program.sourceDialect != dialect ||
          !q.mysqlSignal || q.mysqlSignal->resignal || q.mysqlSignal->conditionName ||
          !validMySqlSignalState(q.mysqlSignal->sqlState) || q.mysqlSignal->assignments.size() != q.arguments.size())
        fail("standalone SIGNAL requires a native MySQL-compatible diagnostic context");
      put("SIGNAL SQLSTATE ");
      literal(q.mysqlSignal->sqlState);
      if (!q.arguments.empty()) put(" SET ");
      for (std::size_t i = 0; i < q.arguments.size(); ++i) {
        const auto *field = mysqlDiagnosticInfo(q.mysqlSignal->assignments[i].field);
        if (!field || field->use != MySqlDiagnosticUse::SignalAndCondition)
          fail("invalid MySQL SIGNAL condition information field", DiagnosticCode::InvalidQueryShape);
        if (i) put(", ");
        put(field->spelling);
        put(" = ");
        expr(q, q.arguments[i], ExpressionRoot::Delimited);
      }
      break;
    }
    case StatementKind::MySqlSetVariables: {
      if (!mysql() || program.sourceDialect != dialect || !q.mysqlSetTargets ||
          q.mysqlSetTargets->empty() || q.mysqlSetTargets->size() != q.arguments.size())
        fail("MySQL SET requires the native session and server variable semantics");
      put("SET ");
      for (std::size_t i = 0; i < q.mysqlSetTargets->size(); ++i) {
        if (i) put(", ");
        const auto &target = q.mysqlSetTargets->at(i);
        const auto scope = mySqlSetScopeName(target.scope);
        const auto value = q.arguments[i];
        if (target.kind == MySqlSetTargetKind::UserVariable) {
          if (target.name.size() != 1 || !scope.empty() || !isCanonicalMySqlUserVariable(target.name.front()) || !value)
            fail("invalid user variable assignment", DiagnosticCode::InvalidQueryShape);
          put(target.name.front());
        } else {
          if (target.name.empty() || target.name.size() > 2)
            fail("invalid system variable assignment name", DiagnosticCode::InvalidQueryShape);
          if (target.kind == MySqlSetTargetKind::DoubleAtSystemVariable) {
            if (target.scope == MySqlSetScope::Persist || target.scope == MySqlSetScope::PersistOnly)
              fail("invalid qualified system variable scope", DiagnosticCode::InvalidQueryShape);
            put("@@");
            if (!scope.empty()) {
              put(scope);
              put(".");
            }
            for (std::size_t part = 0; part < target.name.size(); ++part) {
              const auto &spelling = target.name[part];
              if (spelling.empty() || std::any_of(spelling.begin(), spelling.end(), [](const unsigned char ch) {
                    return ch == '.' || !mySqlVariableWordCharacter(ch);
                  }))
                fail("invalid qualified system variable name", DiagnosticCode::InvalidQueryShape);
              if (part) put(".");
              put(spelling);
            }
          } else {
            if (!scope.empty()) {
              put(scope);
              put(" ");
            }
            name(target.name);
          }
        }
        put(" = ");
        if (value) expr(q, value, ExpressionRoot::Delimited);
        else put("DEFAULT");
      }
      break;
    }
    case StatementKind::PostgresSearchPath: {
      if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) || !q.postgresSearchPath)
        fail("search_path requires PostgreSQL session and namespace semantics");
      postgresSearchPathSetting(*q.postgresSearchPath);
      break;
    }
    case StatementKind::PostgresRole:
      postgresRole(q);
      break;
    case StatementKind::MySqlAccount:
      mySqlAccountManagement(q);
      break;
    case StatementKind::MySqlReplication:
      mySqlReplicationControl(q);
      break;
    case StatementKind::OracleStorage:
      oracleStorageCommand(q);
      break;
    case StatementKind::PostgresEventTrigger:
      postgresEventTrigger(q);
      return;
    case StatementKind::PostgresForeignData:
      postgresForeignData(q);
      return;
    case StatementKind::OracleDatabaseLink: {
      if (!oracle() || program.sourceDialect != dialect || program.sourceExtension != SqlExtension::None ||
          !q.oracleDatabaseLink) fail("database links require Oracle remote connection semantics");
      using Action = OracleDatabaseLinkAction;
      using Mode = OracleDatabaseLinkMode;
      const auto &link = *q.oracleDatabaseLink;
      const bool create = link.action == Action::Create;
      put(create ? "CREATE " : link.action == Action::Alter ? "ALTER " : "DROP ");
      if (link.shared) put("SHARED ");
      if (link.publicLink) put("PUBLIC ");
      put("DATABASE LINK ");
      if (link.guarded) put(create ? "IF NOT EXISTS " : "IF EXISTS ");
      identifier(link.name);
      const auto identity = [&](const auto &value, const char *keyword, const char *fixedKeyword) {
        put(keyword);
        if (!value.credential.empty()) {
          put(" WITH ");
          name(value.credential);
        } else if (value.password) {
          put(fixedKeyword);
          identifier(value.user);
          put(" IDENTIFIED BY ");
          const auto &password = *value.password;
          if (password.quoted) identifier(password.value);
          else {
            if (password.value.empty() ||
                password.value.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_$#") != std::string::npos)
              fail("invalid unquoted database link password", DiagnosticCode::InvalidQueryShape);
            put(password.value);
          }
        } else {
          fail("database link identity requires a credential or password", DiagnosticCode::InvalidQueryShape);
        }
      };
      if (link.mode == Mode::CurrentUser) put(" CONNECT TO CURRENT_USER");
      if (link.connection) identity(*link.connection, " CONNECT", " TO ");
      if (link.authentication) identity(*link.authentication, " AUTHENTICATED", " BY ");
      if (link.service) {
        put(" USING ");
        literal(*link.service);
      }
      return;
    }
    case StatementKind::OracleSynonym: {
      if (!oracle() || program.sourceDialect != dialect || program.sourceExtension != SqlExtension::None || !q.oracleSynonym)
        fail("Oracle synonyms require the native namespace, database link and editioning semantics");
      using Action = OracleSynonymAction;
      const auto &synonym = *q.oracleSynonym;
      const bool create = synonym.action == Action::Create;
      const bool drop = synonym.action == Action::Drop;
      put(create ? "CREATE " : drop ? "DROP " : "ALTER ");
      if (create && synonym.replace) put("OR REPLACE ");
      if (create && synonym.editionable) put(*synonym.editionable ? "EDITIONABLE " : "NONEDITIONABLE ");
      if (synonym.publicSynonym) put("PUBLIC ");
      put("SYNONYM ");
      if (synonym.guarded) put(create ? "IF NOT EXISTS " : "IF EXISTS ");
      name(synonym.name);
      if (create) {
        if (synonym.sharing != OracleSynonymSharing::Default)
          put(synonym.sharing == OracleSynonymSharing::Metadata ? " SHARING = METADATA" : " SHARING = NONE");
        put(" FOR ");
        name(synonym.target);
        if (!synonym.databaseLink.empty()) {
          put("@");
          name(synonym.databaseLink);
        }
      } else if (drop) {
        if (synonym.force) put(" FORCE");
      } else if (synonym.action == Action::Compile) {
        put(" COMPILE");
      } else {
        if (!synonym.editionable) fail("Oracle synonym editioning mode is missing", DiagnosticCode::InvalidQueryShape);
        put(*synonym.editionable ? " EDITIONABLE" : " NONEDITIONABLE");
      }
      break;
    }
    case StatementKind::Grant:
    case StatementKind::Revoke:
    case StatementKind::Deny:
      if (q.sqlServerPermission) sqlServerPermission(q);
      else if (q.oraclePrivilege) oraclePrivilege(q);
      else if (q.mySqlPrivilege) mySqlPrivilege(q);
      else postgresPrivilege(q);
      break;
    case StatementKind::PostgresReindex:
      postgresReindex(q);
      break;
    case StatementKind::PostgresPublication:
      postgresPublication(q);
      break;
    case StatementKind::PostgresSubscription:
      postgresSubscription(q);
      break;
    case StatementKind::PostgresRepack:
      postgresRepack(q);
      break;
    case StatementKind::PostgresWalWait:
      postgresWalWait(q);
      break;
    case StatementKind::SqlServerSet: {
      if (dialect != Dialect::SQLServer || program.sourceDialect != dialect ||
          !q.sqlServerSet || q.sqlServerSet->options.empty())
        fail("the SET statement requires native SQL Server session semantics");
      const auto &setting = *q.sqlServerSet;
      const auto *first = sqlServerSetSpelling(setting.options.front());
      if (!first) fail("unknown SQL Server SET option", DiagnosticCode::InvalidQueryShape);
      put(first->statistics ? "SET STATISTICS " : "SET ");
      separated(setting.options, [&](SqlServerSetOption option) {
        const auto *spelling = sqlServerSetSpelling(option);
        if (!spelling || spelling->statistics != first->statistics)
          fail("incompatible SQL Server SET options", DiagnosticCode::InvalidQueryShape);
        put(spelling->name);
      });
      put(setting.enabled ? " ON" : " OFF");
      break;
    }
    case StatementKind::PostgresListen:
    case StatementKind::PostgresNotify:
    case StatementKind::PostgresUnlisten: {
      if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) ||
          !q.postgresNotification)
        fail("the notification statement requires native PostgreSQL session semantics");
      const auto &notification = *q.postgresNotification;
      put(statementKindName(q.kind));
      put(" ");
      if (notification.channel) identifier(*notification.channel);
      else if (q.kind == StatementKind::PostgresUnlisten) put("*");
      else fail("missing PostgreSQL notification channel", DiagnosticCode::InvalidQueryShape);
      if (notification.payload) {
        if (q.kind != StatementKind::PostgresNotify)
          fail("unexpected PostgreSQL notification payload", DiagnosticCode::InvalidQueryShape);
        put(", ");
        literal(*notification.payload);
      }
      break;
    }
    case StatementKind::PostgresRuntimeSetting: {
      if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) || !q.postgresRuntimeSetting)
        fail("the run-time setting requires native PostgreSQL session semantics");
      if (q.postgresRuntimeSetting->polarPartitionValidation &&
          !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::PolarDbSkipPartitionConstraintValidation))
        fail("this partition validation parameter requires a compatible PolarDB target");
      postgresParameterSetting(*q.postgresRuntimeSetting);
      break;
    }
    case StatementKind::Db2SetSchema: {
      if (!db2() || program.sourceDialect != dialect || !q.db2Schema)
        fail("Db2 SET SCHEMA requires the native session namespace");
      const auto &setting = *q.db2Schema;
      put("SET SCHEMA = ");
      if (setting.kind != Db2SchemaValueKind::HostVariable && !db2SchemaValueFits(setting.value))
        fail("invalid Db2 schema setting", DiagnosticCode::InvalidQueryShape);
      switch (setting.kind) {
      case Db2SchemaValueKind::Identifier:
        identifier(setting.value);
        break;
      case Db2SchemaValueKind::String:
        literal(setting.value);
        break;
      case Db2SchemaValueKind::HostVariable:
        if (!db2SchemaHostVariable(setting.value)) fail("invalid Db2 schema host variable");
        put(setting.value);
        break;
      case Db2SchemaValueKind::Authorization:
        if (!db2SchemaAuthorization(setting.value)) fail("invalid Db2 schema authorization register");
        put(setting.value);
        break;
      case Db2SchemaValueKind::Default:
        fail("Db2 for i default schema changes have their own session semantics");
      }
      break;
    }
    case StatementKind::DamengIdentityInsert: {
      if (!dameng() || program.sourceExtension != SqlExtension::Dameng || !q.damengIdentityInsert)
        fail("SET IDENTITY_INSERT requires Dameng session semantics");
      const auto &command = *q.damengIdentityInsert;
      put("SET IDENTITY_INSERT ");
      name(command.table);
      put(command.enabled ? " ON" : " OFF");
      if (command.replaceNull) put(" WITH REPLACE NULL");
      break;
    }
    case StatementKind::TrinoSession: {
      if (!trino() || program.sourceDialect != dialect || !q.trinoSession)
        fail("Trino session statements require the native catalog and session semantics");
      const auto &command = *q.trinoSession;
      using Action = TrinoSessionAction;
      put(trinoSessionActionName(command.action));
      put(" ");
      switch (command.action) {
      case Action::Use:
      case Action::ResetProperty:
        name(command.name);
        break;
      case Action::SetProperty:
        name(command.name);
        put(" = ");
        expr(q, command.value);
        break;
      case Action::SetPath:
        if (command.path.empty()) fail("SET PATH requires at least one entry", DiagnosticCode::InvalidQueryShape);
        separated(command.path, [&](const auto &entry) { name(entry); });
        break;
      case Action::SetRole:
        if (program.sourceExtension != targetExtension)
          fail("Trino and legacy PrestoSQL use different implicit role scopes");
        if (command.role == TrinoRoleSelection::All) put("ALL");
        else if (command.role == TrinoRoleSelection::None) put("NONE");
        else name(command.name);
        if (!command.roleCatalog.empty()) {
          put(" IN ");
          name(command.roleCatalog);
        }
        break;
      case Action::SetTimeZone:
        if (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::TrinoSetTimeZone))
          fail("SET TIME ZONE requires Trino 359 or newer", DiagnosticCode::UnsupportedVersion);
        if (command.value) expr(q, command.value);
        else put("LOCAL");
        break;
      }
      break;
    }
    case StatementKind::OracleSession: {
      if (!oracle() || program.sourceDialect != dialect || !q.oracleSession || q.oracleSession->empty())
        fail("ALTER SESSION SET requires Oracle session settings");
      put("ALTER SESSION SET");
      for (const auto &setting : *q.oracleSession) {
        if (const auto issue = validateOracleSessionSetting(setting))
          fail(*issue, DiagnosticCode::InvalidQueryShape);
        put(" ");
        put(setting.parameter);
        put(" = ");
        switch (setting.kind) {
        case OracleSessionValueKind::Identifier: identifier(setting.value); break;
        case OracleSessionValueKind::String: literal(setting.value); break;
        case OracleSessionValueKind::Keyword:
        case OracleSessionValueKind::Number: put(setting.value); break;
        }
      }
      break;
    }
    case StatementKind::Transaction:
      transaction(q);
      break;
    case StatementKind::Prepared:
      prepared(q);
      break;
    case StatementKind::Role:
      role(q);
      break;
    case StatementKind::MySqlLoadData:
      mySqlLoadData(q);
      break;
    case StatementKind::Copy: {
      if (q.sqlServerBulkInsert)
        fail("BULK INSERT SQL generation requires the original source location");
      if (!pg() || program.sourceDialect != dialect || !q.copy)
        fail("COPY requires PostgreSQL client stream semantics");
      const auto &copy = *q.copy;
      const bool from = copy.direction == CopyDirection::From;
      if ((copy.direction != CopyDirection::From && copy.direction != CopyDirection::To) ||
          bool(q.source) == bool(q.target) || (q.source && (from || !copy.columns.empty())) ||
          (!from && q.where) || (copy.forceQuoteAll && !copy.forceQuote.empty()))
        fail("invalid PostgreSQL COPY transfer shape", DiagnosticCode::InvalidQueryShape);
      if ((copy.format == CopyFormat::Json || copy.forceArray) &&
          !hasFeatureGrammar(program.sourceProfile(), SqlFeature::PostgresCopyJson))
        fail("COPY JSON options require the native PostgreSQL profile");
      if (const auto error = copyOptionError(copy)) fail(error->message, error->code);
      const auto names = [&](const auto &columns) {
        put("(");
        separated(columns, [&](const auto &column) { identifier(column); });
        put(")");
      };
      put("COPY ");
      if (q.source) {
        put("(");
        statement(q.source);
        put(")");
      } else {
        name(q.target->name);
        if (!copy.columns.empty()) { put(" "); names(copy.columns); }
      }
      put(from ? " FROM STDIN" : " TO STDOUT");
      bool first = true;
      const auto option = [&](std::string_view label) {
        put(first ? " WITH (" : ", ");
        first = false;
        put(label);
        put(" ");
      };
      if (copy.format) {
        if (!*copyFormatName(*copy.format)) fail("invalid COPY format", DiagnosticCode::InvalidQueryShape);
        option("FORMAT"); put(copyFormatName(*copy.format));
      }
      if (copy.header) {
        if (!*copyHeaderName(*copy.header)) fail("invalid COPY header mode", DiagnosticCode::InvalidQueryShape);
        option("HEADER"); put(copyHeaderName(*copy.header));
      }
      if (copy.freeze) { option("FREEZE"); put(*copy.freeze ? "TRUE" : "FALSE"); }
      if (copy.forceArray) { option("FORCE_ARRAY"); put(*copy.forceArray ? "TRUE" : "FALSE"); }
      const auto stringOption = [&](std::string_view label, const std::optional<std::string> &value) {
        if (value) { option(label); literal(*value); }
      };
      stringOption("DELIMITER", copy.delimiter);
      stringOption("NULL", copy.nullMarker);
      stringOption("QUOTE", copy.quote);
      stringOption("ESCAPE", copy.escape);
      stringOption("ENCODING", copy.encoding);
      if (copy.forceQuoteAll) { option("FORCE_QUOTE"); put("*"); }
      else if (!copy.forceQuote.empty()) { option("FORCE_QUOTE"); names(copy.forceQuote); }
      if (!copy.forceNotNull.empty()) { option("FORCE_NOT_NULL"); names(copy.forceNotNull); }
      if (!copy.forceNull.empty()) { option("FORCE_NULL"); names(copy.forceNull); }
      if (!first) put(")");
      if (q.where) { put(" WHERE "); expr(q, q.where); }
      break;
    }
    case StatementKind::Trigger: {
      if (program.sourceDialect != dialect || !q.trigger)
        fail("trigger generation requires its original dialect");
      const auto &trigger = *q.trigger;
      if (const auto &native = trigger.derby) {
        if (dialect != Dialect::Derby || trigger.name.empty())
          fail("invalid Derby trigger declaration", DiagnosticCode::InvalidQueryShape);
        put(trigger.drop ? "DROP TRIGGER " : "CREATE TRIGGER ");
        name(trigger.name);
        if (!trigger.drop) {
          if (trigger.target.empty() || trigger.body.size() != 1 ||
              (trigger.timing != TriggerTiming::Before && trigger.timing != TriggerTiming::After))
            fail("incomplete Derby trigger declaration", DiagnosticCode::InvalidQueryShape);
          put(trigger.timing == TriggerTiming::Before ? " NO CASCADE BEFORE " : " AFTER ");
          put(triggerEventName(trigger.event));
          if (!trigger.updateColumns.empty()) {
            put(" OF ");
            separated(trigger.updateColumns, [&](const auto &column) { identifier(column); });
          }
          put(" ON ");
          name(trigger.target);
          if (!native->transitions.empty()) {
            put(" REFERENCING");
            for (const auto &transition : native->transitions) {
              put(transition.oldValue ? " OLD" : " NEW");
              if (transition.table) put("_TABLE");
              put(" AS ");
              identifier(transition.name);
            }
          }
          if (trigger.explicitRow) put(" FOR EACH ROW");
          else if (native->explicitStatement) put(" FOR EACH STATEMENT");
          if (native->db2SqlMode) put(" MODE DB2SQL");
          if (trigger.when) {
            put(" WHEN (");
            expr(q, trigger.when);
            put(")");
          }
          put(" ");
          statement(trigger.body.front());
        }
        break;
      }
      if (trigger.postgres) {
        if (!pg() || trigger.name.size() != 1 || trigger.target.empty())
          fail("invalid PostgreSQL trigger declaration", DiagnosticCode::InvalidQueryShape);
        const auto &native = *trigger.postgres;
        if (trigger.drop) {
          put("DROP TRIGGER ");
          if (trigger.ifGuard) put("IF EXISTS ");
          name(trigger.name);
          put(" ON ");
          name(trigger.target);
          if (native.cascade) put(*native.cascade ? " CASCADE" : " RESTRICT");
        } else {
          if (native.events.empty() || native.function.empty())
            fail("missing PostgreSQL trigger event or handler", DiagnosticCode::InvalidQueryShape);
          put(native.replace ? "CREATE OR REPLACE " : "CREATE ");
          if (native.constraint) put("CONSTRAINT ");
          put("TRIGGER ");
          name(trigger.name);
          put(" ");
          put(triggerTimingName(trigger.timing));
          put(" ");
          for (std::size_t i = 0; i < native.events.size(); ++i) {
            if (i) put(" OR ");
            put(triggerEventName(native.events[i]));
            if (native.events[i] == TriggerEvent::Update && !trigger.updateColumns.empty()) {
              put(" OF ");
              separated(trigger.updateColumns, [&](const auto &column) { identifier(column); });
            }
          }
          put(" ON ");
          name(trigger.target);
          if (!native.referencedTable.empty()) {
            put(" FROM ");
            name(native.referencedTable);
          }
          if (native.deferrable) put(*native.deferrable ? " DEFERRABLE" : " NOT DEFERRABLE");
          if (native.initiallyDeferred)
            put(*native.initiallyDeferred ? " INITIALLY DEFERRED" : " INITIALLY IMMEDIATE");
          if (!native.transitionTables.empty()) {
            put(" REFERENCING");
            for (const auto &entry : native.transitionTables) {
              put(entry.oldRow ? " OLD TABLE AS " : " NEW TABLE AS ");
              identifier(entry.name);
            }
          }
          put(trigger.explicitRow ? " FOR EACH ROW" : " FOR EACH STATEMENT");
          if (trigger.when) { put(" WHEN ("); expr(q, trigger.when); put(")"); }
          put(native.useProcedureKeyword ? " EXECUTE PROCEDURE " : " EXECUTE FUNCTION ");
          name(native.function);
          put("(");
          separated(native.arguments, [&](const auto &argument) { literal(argument); });
          put(")");
        }
        break;
      }
      if (!sqlite() && !mysql()) fail("trigger model requires MySQL-family or SQLite syntax");
      if (trigger.name.empty() || trigger.name.size() > 2)
        fail("invalid trigger name", DiagnosticCode::InvalidQueryShape);
      if (trigger.drop) {
        put("DROP TRIGGER ");
        if (trigger.ifGuard) put("IF EXISTS ");
        name(trigger.name);
        break;
      }
      const auto *timing = triggerTimingName(trigger.timing);
      const auto *event = triggerEventName(trigger.event);
      if (!*event || (!*timing && trigger.timing != TriggerTiming::Default) || trigger.target.empty() ||
          trigger.target.size() > 2 || trigger.body.empty() ||
          (!trigger.updateColumns.empty() && trigger.event != TriggerEvent::Update) ||
          (sqlite() && (!trigger.compound || trigger.definer || trigger.relativeTrigger)) ||
          (mysql() && (!trigger.explicitRow || trigger.temporary || trigger.when ||
             !trigger.updateColumns.empty() || (trigger.timing!=TriggerTiming::Before &&
             trigger.timing!=TriggerTiming::After))) ||
          (trigger.order!=TriggerOrder::None)!=trigger.relativeTrigger.has_value() ||
          (!trigger.compound && trigger.body.size()!=1))
        fail("invalid trigger header or empty body", DiagnosticCode::InvalidQueryShape);
      put(trigger.temporary ? "CREATE TEMP " : "CREATE ");
      if(trigger.definer) {
        put("DEFINER = ");
        if(trigger.definer->currentUser)put("CURRENT_USER");
        else {literal(trigger.definer->user);put("@");literal(trigger.definer->host);}
        put(" ");
      }
      put("TRIGGER ");
      if (trigger.ifGuard) put("IF NOT EXISTS ");
      name(trigger.name);
      if (*timing) { put(" "); put(timing); }
      put(" ");
      put(event);
      if (!trigger.updateColumns.empty()) {
        put(" OF ");
        separated(trigger.updateColumns, [&](const auto &column) { identifier(column); });
      }
      put(" ON ");
      name(trigger.target);
      if (trigger.explicitRow) put(" FOR EACH ROW");
      if(trigger.relativeTrigger) {
        if(trigger.order==TriggerOrder::Follows)put(" FOLLOWS ");
        else if(trigger.order==TriggerOrder::Precedes)put(" PRECEDES ");
        else fail("invalid trigger ordering",DiagnosticCode::InvalidQueryShape);
        identifier(*trigger.relativeTrigger);
      }
      if (trigger.when) { put(" WHEN "); expr(q, trigger.when); }
      put(trigger.compound?" BEGIN ":" ");
      for (const auto step : trigger.body) {
        tick();
        if (!step || step > program.queries.size())
          fail("invalid trigger step reference", DiagnosticCode::InvalidQueryShape);
        const auto &body = program.queries.at(step - 1);
        const bool modification = body.kind == StatementKind::Insert || body.kind == StatementKind::Update ||
                                  body.kind == StatementKind::Delete;
        if (!modification && body.kind != (sqlite()?StatementKind::Select:StatementKind::TriggerSet) &&
            !(mysql() && body.kind == StatementKind::MySqlDo))
          fail("invalid trigger step kind",DiagnosticCode::InvalidQueryShape);
        if(sqlite() && (!body.ctes.empty() || !body.returning.empty() ||
           body.insertSource == InsertSource::DefaultValues ||
           (modification && (!body.target || body.target->name.size()!=1 || !body.orderBy.empty() ||
                             body.limit || body.offset))))
          fail("invalid SQLite trigger body shape",DiagnosticCode::InvalidQueryShape);
        statement(step);
        if(trigger.compound)put("; ");
      }
      if(trigger.compound)put("END");
      break;
    }
    case StatementKind::TriggerSet: {
      if(!mysql() || !q.scope.parent || !query(*q.scope.parent).trigger)
        fail("trigger SET requires a MySQL-family trigger scope",DiagnosticCode::InvalidQueryShape);
      put("SET ");
      assignments(q,q.assignments);
      break;
    }
    case StatementKind::Package: {
      using Kind=PackageDeclarationKind;
      if(!oracle() || program.sourceDialect!=dialect || !q.package)
        fail("Oracle packages require the original dialect");
      const auto &package=*q.package;
      if(package.name.empty() || package.name.size()>2)
        fail("invalid package name",DiagnosticCode::InvalidQueryShape);
      if(package.drop) {
        put(package.bodyOnly ? "DROP PACKAGE BODY " : "DROP PACKAGE ");
        name(package.name);
        break;
      }
      put(package.replace?"CREATE OR REPLACE ":"CREATE ");
      if(package.edition==PackageEdition::Editionable)put("EDITIONABLE ");
      if(package.edition==PackageEdition::NonEditionable)put("NONEDITIONABLE ");
      put("PACKAGE ");name(package.name);
      if(package.auth==PackageAuth::CurrentUser)put(" AUTHID CURRENT_USER");
      if(package.auth==PackageAuth::Definer)put(" AUTHID DEFINER");
      put(" AS ");
      for(const auto &member:package.declarations) {
        tick();
        const bool routine=member.kind==Kind::Procedure || member.kind==Kind::Function;
        if(member.kind==Kind::Procedure)put("PROCEDURE ");
        if(member.kind==Kind::Function)put("FUNCTION ");
        identifier(member.name);
        if(routine) {
          if(!member.parameters.empty()) {
            put("(");
            separated(member.parameters,[&](const auto &parameter) {
              identifier(parameter.name);
              if(parameter.mode==ParameterMode::In)put(" IN ");
              if(parameter.mode==ParameterMode::InOut)put(" IN OUT ");
              if(parameter.mode==ParameterMode::Out)put(" OUT ");
              if(parameter.noCopy)put("NOCOPY ");
              type(parameter.type);
              if(parameter.defaultValue) {put(" DEFAULT ");expr(q,parameter.defaultValue);}
            });
            put(")");
          }
          if(member.kind==Kind::Function) {
            put(" RETURN ");type(member.type);
            if(member.deterministic)put(" DETERMINISTIC");
            if(member.oracleSqlMacro) {
              put(" ");
              put(oracleMacroSpelling(*member.oracleSqlMacro));
            }
          }
        } else if(member.kind==Kind::Exception) {
          put(" EXCEPTION");
        } else {
          put(member.kind==Kind::Constant?" CONSTANT ":" ");
          type(member.type);
          if(member.initializer) {put(" := ");expr(q,member.initializer);}
        }
        put("; ");
      }
      put("END");
      if(package.endName) {put(" ");identifier(*package.endName);}
      break;
    }
    case StatementKind::PostgresExtension: {
      if (!pg() || program.sourceDialect != Dialect::PostgreSQL || !usesCoreSqlGrammar(program.sourceExtension) ||
          !q.postgresExtension || q.postgresExtension->names.empty())
        fail("extension deployment requires native PostgreSQL extension semantics");
      using Action = PgExtensionAction;
      using Kind = PgExtensionMemberKind;
      const auto &edit = *q.postgresExtension;
      if (edit.action != Action::Drop && edit.names.size() != 1)
        fail("this PostgreSQL extension action requires a single name", DiagnosticCode::InvalidQueryShape);
      if (edit.action == Action::Create) {
        put("CREATE EXTENSION ");
        if (edit.hasExistenceGuard) put("IF NOT EXISTS ");
        identifier(edit.names.front());
        if (edit.schema) {
          put(" SCHEMA ");
          identifier(*edit.schema);
        }
        if (edit.version) {
          put(" VERSION ");
          literal(*edit.version);
        }
        if (edit.cascade) put(" CASCADE");
      } else if (edit.action == Action::Drop) {
        put("DROP EXTENSION ");
        if (edit.hasExistenceGuard) put("IF EXISTS ");
        separated(edit.names, [&](const auto &item) { identifier(item); });
        if (edit.dropBehavior == DropBehavior::Cascade) put(" CASCADE");
        else if (edit.dropBehavior == DropBehavior::Restrict) put(" RESTRICT");
      } else {
        put("ALTER EXTENSION ");
        identifier(edit.names.front());
        if (edit.action == Action::Update) {
          put(" UPDATE");
          if (edit.version) {
            put(" TO ");
            literal(*edit.version);
          }
        } else if (edit.action == Action::SetSchema) {
          if (!edit.schema) fail("missing target schema for extension relocation", DiagnosticCode::InvalidQueryShape);
          put(" SET SCHEMA ");
          identifier(*edit.schema);
        } else {
          if (!edit.member) fail("missing PostgreSQL extension member", DiagnosticCode::InvalidQueryShape);
          const auto &member = *edit.member;
          put(edit.action == Action::AddMember ? " ADD " : " DROP ");
          put(postgresExtensionMemberName(member.kind));
          if (member.kind == Kind::Cast) {
            if (!member.sourceType || !member.targetType)
              fail("extension cast membership requires both cast types", DiagnosticCode::InvalidQueryShape);
            put(" (");
            type(*member.sourceType);
            put(" AS ");
            type(*member.targetType);
            put(")");
          } else if (member.kind == Kind::Transform) {
            if (!member.sourceType || !member.language)
              fail("extension transform membership requires a type and language", DiagnosticCode::InvalidQueryShape);
            put(" FOR ");
            type(*member.sourceType);
            put(" LANGUAGE ");
            identifier(*member.language);
          } else {
            put(" ");
            name(member.name);
            if (member.signature) postgresRoutineIdentity(*member.signature);
            if (member.accessMethod) {
              put(" USING ");
              identifier(*member.accessMethod);
            }
          }
        }
      }
      break;
    }
    case StatementKind::RowPolicy: {
      if (!pg() || program.sourceDialect != dialect || !q.rowPolicy || !q.targetReference)
        fail("row policies require the original PostgreSQL security semantics");
      const auto &policy = *q.rowPolicy;
      const bool create = policy.action == RowPolicyAction::Create;
      const bool drop = policy.action == RowPolicyAction::Drop;
      put(create ? "CREATE POLICY " : drop ? "DROP POLICY " : "ALTER POLICY ");
      if (policy.ifExists) put("IF EXISTS ");
      identifier(policy.name);
      put(" ON ");
      name(q.targetReference->name);
      if (drop) {
        if (policy.dropBehavior == DropBehavior::Cascade) put(" CASCADE");
        else if (policy.dropBehavior == DropBehavior::Restrict) put(" RESTRICT");
        break;
      }
      if (policy.action == RowPolicyAction::Rename) {
        if (!policy.newName) fail("policy rename requires a new name", DiagnosticCode::InvalidQueryShape);
        put(" RENAME TO ");
        identifier(*policy.newName);
        break;
      }
      if (policy.behavior) put(*policy.behavior == RowPolicyBehavior::Permissive
          ? " AS PERMISSIVE" : " AS RESTRICTIVE");
      if (policy.command) {
        put(" FOR ");
        put(rowPolicyCommandName(*policy.command));
      }
      if (!policy.roles.empty()) {
        put(" TO ");
        separated(policy.roles, [&](const auto &role) {
          if (role.kind == RowPolicyRoleKind::Named) {
            if (!role.name) fail("policy role name is missing", DiagnosticCode::InvalidQueryShape);
            identifier(*role.name);
          } else put(rowPolicyRoleName(role.kind));
        });
      }
      if (q.where) {
        put(" USING (");
        expr(q, q.where);
        put(")");
      }
      if (policy.check) {
        put(" WITH CHECK (");
        expr(q, policy.check);
        put(")");
      }
      break;
    }
    case StatementKind::MySqlHandler: {
      if ((dialect != Dialect::MySQL && dialect != Dialect::MariaDB) ||
          program.sourceDialect != dialect || !q.mysqlHandler)
        fail("HANDLER requires its original MySQL or MariaDB session");
      const auto &handler = *q.mysqlHandler;
      put("HANDLER ");
      name(handler.name);
      switch (handler.action) {
      case MySqlHandlerAction::Open:
        put(" OPEN");
        if (handler.alias) { put(" AS "); identifier(*handler.alias); }
        break;
      case MySqlHandlerAction::Read:
        put(" READ ");
        if (handler.index) { identifier(*handler.index); put(" "); }
        put(mysqlHandlerAccess(handler.access));
        if (!q.arguments.empty()) {
          put(" (");
          separated(q.arguments, [&](auto value) { expr(q, value); });
          put(")");
        }
        where(q);
        pagination(q);
        break;
      case MySqlHandlerAction::Close:
        put(" CLOSE");
        break;
      }
      break;
    }
    case StatementKind::UnlockTables:
      if (program.sourceDialect != dialect || (dialect != Dialect::MySQL && dialect != Dialect::MariaDB))
        fail("UNLOCK TABLES requires the original MySQL or MariaDB session semantics");
      put("UNLOCK TABLES");
      break;
    case StatementKind::LockTable: {
      if (program.sourceDialect != dialect || !q.tableLock)
        fail("LOCK TABLE requires the original dialect's lock semantics");
      const auto &lock = *q.tableLock;
      if (dialect == Dialect::MySQL || dialect == Dialect::MariaDB) {
        const bool maria = dialect == Dialect::MariaDB;
        if (lock.targets.empty() || lock.mode || lock.waitSeconds ||
            (!maria && (lock.nowait || lock.decimalWaitSeconds)) ||
            (lock.nowait && lock.decimalWaitSeconds))
          fail("invalid MySQL-family table lock model", DiagnosticCode::InvalidQueryShape);
        put("LOCK TABLES ");
        separated(lock.targets, [&](const auto &entry) {
          using Mode = TableLockMode;
          if (entry.name.empty() || entry.name.size() > 2 || !entry.sessionMode || entry.partition ||
              entry.inheritance != TableInheritance::Default)
            fail("invalid MySQL-family lock target", DiagnosticCode::InvalidQueryShape);
          const auto mode = *entry.sessionMode;
          if (mode != Mode::Read && mode != Mode::ReadLocal && mode != Mode::Write &&
              mode != Mode::LowPriorityWrite && !(maria && mode == Mode::WriteConcurrent))
            fail("invalid MySQL-family lock mode", DiagnosticCode::InvalidQueryShape);
          name(entry.name);
          if (entry.alias) {
            put(" AS ");
            identifier(*entry.alias);
          }
          put(" ");
          put(tableLockModeName(mode));
        });
        if (lock.nowait) put(" NOWAIT");
        if (lock.decimalWaitSeconds) {
          if (!numeric(*lock.decimalWaitSeconds))
            fail("invalid MariaDB WAIT value", DiagnosticCode::InvalidQueryShape);
          put(" WAIT ");
          put(*lock.decimalWaitSeconds);
        }
        break;
      }
      if (!pg() && !oracle() && !db2()) fail("LOCK TABLE requires a supported native dialect");
      if (db2() && (lock.targets.size() != 1 ||
          (lock.mode != TableLockMode::Share && lock.mode != TableLockMode::Exclusive) ||
          lock.nowait || lock.waitSeconds || lock.targets.front().partition ||
          lock.targets.front().inheritance != TableInheritance::Default))
        fail("invalid Db2 LUW LOCK TABLE model", DiagnosticCode::InvalidQueryShape);
      if (lock.targets.empty() || (oracle() && !lock.mode) ||
          lock.decimalWaitSeconds || (lock.waitSeconds && (pg() || lock.nowait)) ||
          std::any_of(lock.targets.begin(), lock.targets.end(),
              [](const auto &entry) { return bool(entry.sessionMode) || bool(entry.alias); }))
        fail("invalid LOCK TABLE model", DiagnosticCode::InvalidQueryShape);
      put("LOCK TABLE ");
      separated(lock.targets, [&](const auto &target) {
        if (target.inheritance == TableInheritance::Only) put("ONLY ");
        name(target.name);
        if (target.inheritance == TableInheritance::IncludeDescendants) put(" *");
        if (target.partition) {
          put(target.subpartition ? " SUBPARTITION (" : " PARTITION (");
          identifier(*target.partition);
          put(")");
        }
      });
      if (lock.mode) {
        put(" IN ");
        put(tableLockModeName(*lock.mode));
        put(" MODE");
      }
      if (lock.nowait) put(" NOWAIT");
      if (lock.waitSeconds) {
        put(" WAIT ");
        put(std::to_string(*lock.waitSeconds));
      }
      break;
    }
    case StatementKind::Vacuum: {
      if (!pg() || program.sourceDialect != dialect || !q.vacuum)
        fail("VACUUM requires the original PostgreSQL dialect");
      put("VACUUM");
      if (!q.vacuum->options.empty()) {
        put(" (");
        separated(q.vacuum->options, [&](const auto &option) {
          const auto *spelling = vacuumOptionName(option.kind);
          if (!*spelling) fail("invalid VACUUM option", DiagnosticCode::InvalidQueryShape);
          put(spelling);
          if (option.kind == VacuumOptionKind::Parallel) {
            const auto workers = std::get_if<int>(&option.argument);
            if (!workers || *workers < 0 || *workers > 1024)
              fail("invalid VACUUM PARALLEL value", DiagnosticCode::InvalidQueryShape);
            put(" " + std::to_string(*workers));
          } else if (!std::holds_alternative<std::monostate>(option.argument)) {
            if (option.kind == VacuumOptionKind::IndexCleanup) {
              const auto cleanup = std::get_if<VacuumIndexCleanup>(&option.argument);
              if (!cleanup || !*vacuumIndexCleanupName(*cleanup))
                fail("invalid VACUUM INDEX_CLEANUP value", DiagnosticCode::InvalidQueryShape);
              put(" ");
              put(vacuumIndexCleanupName(*cleanup));
            } else {
              const auto enabled = std::get_if<bool>(&option.argument);
              if (!enabled) fail("invalid VACUUM boolean value", DiagnosticCode::InvalidQueryShape);
              put(*enabled ? " TRUE" : " FALSE");
            }
          }
        });
        put(")");
      }
      if (!q.vacuum->targets.empty()) {
        put(" ");
        separated(q.vacuum->targets, [&](const auto &target) {
          if (target.name.empty() || target.name.size() > 3)
            fail("invalid VACUUM relation name", DiagnosticCode::InvalidQueryShape);
          name(target.name);
          if (!target.columns.empty()) {
            put(" (");
            separated(target.columns, [&](const auto &column) { identifier(column); });
            put(")");
          }
        });
      }
      break;
    }
    case StatementKind::SqlServerUpdateStatistics: {
      if (!mssql() || program.sourceDialect != Dialect::SQLServer || !q.sqlServerUpdateStatistics)
        fail("UPDATE STATISTICS requires native SQL Server statistics");
      const auto &statistics = *q.sqlServerUpdateStatistics;
      if (statistics.table.empty() || statistics.table.size() > 3)
        fail("UPDATE STATISTICS requires a valid target", DiagnosticCode::InvalidQueryShape);
      put("UPDATE STATISTICS ");
      name(statistics.table, true);
      if (!statistics.statistics.empty()) {
        const bool list = statistics.parenthesized || statistics.statistics.size() > 1;
        put(list ? " (" : " ");
        separated(statistics.statistics, [&](const auto &statistic) { identifier(statistic); });
        if (list) put(")");
      }
      sqlServerStatisticsOptions(statistics.options);
      break;
    }
    case StatementKind::SqlServerCreateStatistics: {
      if (!mssql() || program.sourceDialect != Dialect::SQLServer || !q.sqlServerCreateStatistics)
        fail("CREATE STATISTICS requires native SQL Server statistics");
      const auto &statistics = *q.sqlServerCreateStatistics;
      if (statistics.table.empty() || statistics.table.size() > 3 || statistics.columns.empty())
        fail("CREATE STATISTICS requires a table and columns", DiagnosticCode::InvalidQueryShape);
      put("CREATE STATISTICS ");
      identifier(statistics.name);
      put(" ON ");
      name(statistics.table, true);
      put(" (");
      separated(statistics.columns, [&](const auto &column) { identifier(column); });
      put(")");
      if (statistics.filter) {
        if (!validSqlServerIndexFilter(statistics.filter, [&](ExprId id) -> const ModelExpression & {
            return expression(q, id);
          }))
          fail("invalid SQL Server statistics filter", DiagnosticCode::InvalidQueryShape);
        put(" WHERE ");
        expr(q, statistics.filter);
      }
      sqlServerStatisticsOptions(statistics.options);
      break;
    }
    case StatementKind::SqlServerDropStatistics: {
      if (!mssql() || program.sourceDialect != Dialect::SQLServer || q.sqlServerDropStatistics.empty())
        fail("DROP STATISTICS requires native SQL Server statistics");
      put("DROP STATISTICS ");
      separated(q.sqlServerDropStatistics, [&](const auto &statistic) {
        if (statistic.table.empty() || statistic.table.size() > 3)
          fail("DROP STATISTICS requires a table and name", DiagnosticCode::InvalidQueryShape);
        name(statistic.table, true);
        put(".");
        identifier(statistic.name);
      });
      break;
    }
    case StatementKind::PostgresStatistics: {
      if (!pg() || program.sourceDialect != Dialect::PostgreSQL || !q.postgresStatistics)
        fail("extended statistics require PostgreSQL");
      const auto &statistics = *q.postgresStatistics;
      using Action = PostgresStatisticsAction;
      if (statistics.action == Action::Create) {
        if (q.tables.empty() || statistics.elements.empty())
          fail("statistics are missing a relation or dimension", DiagnosticCode::InvalidQueryShape);
        put("CREATE STATISTICS");
        if (statistics.ifNotExists) put(" IF NOT EXISTS");
        if (!statistics.names.empty()) { put(" "); name(statistics.names.front()); }
        if (!statistics.kinds.empty()) {
          put(" (");
          separated(statistics.kinds, [&](const auto kind) { put(postgresStatisticsKindName(kind)); });
          put(")");
        }
        put(" ON ");
        separated(statistics.elements, [&](const auto &element) {
          if (element.parenthesized) put("(");
          expr(q, element.expression);
          if (element.parenthesized) put(")");
        });
        const auto &table = q.tables.front();
        put(" FROM ");
        if (table.inheritance == TableInheritance::Only) put("ONLY ");
        name(table.name);
        if (table.inheritance == TableInheritance::IncludeDescendants) put("*");
        if (statistics.relationAlias) { put(" AS "); identifier(*statistics.relationAlias); }
        break;
      }
      if (statistics.names.empty())
        fail("expected a statistics object name", DiagnosticCode::InvalidQueryShape);
      if (statistics.action == Action::Drop) {
        put("DROP STATISTICS ");
        if (statistics.ifExists) put("IF EXISTS ");
        separated(statistics.names, [&](const auto &entry) { name(entry); });
        if (statistics.dropBehavior == DropBehavior::Cascade) put(" CASCADE");
        else if (statistics.dropBehavior == DropBehavior::Restrict) put(" RESTRICT");
        break;
      }
      put("ALTER STATISTICS ");
      if (statistics.ifExists) put("IF EXISTS ");
      name(statistics.names.front());
      if (statistics.action == Action::Target) {
        put(" SET STATISTICS ");
        put(statistics.target ? std::to_string(*statistics.target) : "DEFAULT");
      } else if (statistics.action == Action::Owner) {
        put(" OWNER TO ");
        if (statistics.owner.name) identifier(*statistics.owner.name);
        else put(rowPolicyRoleName(statistics.owner.kind));
      } else {
        if (!statistics.newName)
          fail("statistics are missing an alteration target", DiagnosticCode::InvalidQueryShape);
        put(statistics.action == Action::Rename ? " RENAME TO " : " SET SCHEMA ");
        identifier(*statistics.newName);
      }
      break;
    }
    case StatementKind::SqliteMaintenance: {
      if (!sqlite() || program.sourceDialect != dialect || !q.sqliteMaintenance)
        fail("SQLite maintenance requires the original storage engine and file semantics");
      const auto &operation = *q.sqliteMaintenance;
      const bool vacuum = operation.action == SqliteMaintenanceAction::Vacuum;
      if (operation.target.size() > (vacuum ? 1u : 2u) || (!vacuum && operation.filename))
        fail("invalid SQLite maintenance argument shape", DiagnosticCode::InvalidQueryShape);
      const auto action = sqliteMaintenanceName(operation.action);
      if (!*action) fail("unknown SQLite maintenance action", DiagnosticCode::InvalidQueryShape);
      put(action);
      if (!operation.target.empty()) {
        put(" ");
        name(operation.target);
      }
      if (operation.filename) {
        put(" INTO ");
        expr(q, operation.filename);
      }
      break;
    }
    case StatementKind::Pragma: {
      if (!sqlite() || program.sourceDialect != dialect || !q.pragma)
        fail("PRAGMA requires the original SQLite dialect");
      const auto &pragma = *q.pragma;
      if (pragma.name.empty() || pragma.name.size() > 2 ||
          static_cast<unsigned>(pragma.style) > static_cast<unsigned>(PragmaArgumentStyle::Parenthesized) ||
          bool(pragma.argument) != (pragma.style != PragmaArgumentStyle::None))
        fail("invalid PRAGMA argument shape", DiagnosticCode::InvalidQueryShape);
      put("PRAGMA ");
      name(pragma.name);
      if (pragma.argument) {
        const bool parens = pragma.style == PragmaArgumentStyle::Parenthesized;
        put(parens ? "(" : " = ");
        auto value = pragma.argument;
        const auto &argument = q.expressions.at(value);
        if (argument.kind == ExprKind::Unary && argument.operands.size() == 1 &&
            (argument.value == "-" || argument.value == "+") &&
            argument.operands.front() &&
            q.expressions.at(argument.operands.front()).kind == ExprKind::Number) {
          // PRAGMA's signed-number production accepts a sign directly before
          // the number. General SQL unary expressions add parentheses.
          put(argument.value);
          value = argument.operands.front();
        } else if (argument.kind != ExprKind::Number && argument.kind != ExprKind::String) {
          fail("PRAGMA argument must be a name or signed number", DiagnosticCode::InvalidQueryShape);
        }
        expr(q, value);
        if (parens) put(")");
      }
      break;
    }
    case StatementKind::Inspect: {
      const bool cnosDb = dialect == Dialect::CnosDb;
      if ((!mysql() && !trino() && !cnosDb) || program.sourceDialect != dialect || !q.inspection)
        fail("inspection statements require the source database's metadata semantics");
      const auto &inspection = *q.inspection;
      if (cnosDb) {
        if (inspection.kind == InspectionKind::Describe) {
          put("DESCRIBE "); put(inspectionObjectName(inspection.object));
          put(" "); name(inspection.target);
        } else {
          put("SHOW "); put(inspectionKindName(inspection.kind));
        }
        break;
      }
      if (trino()) {
        if (targetExtension == SqlExtension::PrestoSql &&
            ((inspection.kind == InspectionKind::Functions && !inspection.target.empty()) ||
             (inspection.kind == InspectionKind::CreateDefinition && inspection.object == InspectionObject::Function) ||
             (inspection.kind == InspectionKind::Grants && inspection.object == InspectionObject::Schema)))
          fail("PrestoSQL 350 lacks this form of metadata inspection", DiagnosticCode::UnsupportedVersion);
        if (inspection.kind == InspectionKind::Describe) {
          put("DESCRIBE "); name(inspection.target);
          break;
        }
        put("SHOW ");
        put(inspectionKindName(inspection.kind));
        if (inspection.kind == InspectionKind::CreateDefinition) {
          put(" "); put(inspectionObjectName(inspection.object));
          put(" "); name(inspection.target);
        } else if (inspection.kind == InspectionKind::TableStatistics) {
          put(" FOR ");
          if (q.source) { put("("); statement(q.source); put(")"); }
          else name(inspection.target);
        } else if (inspection.kind == InspectionKind::Grants && !inspection.target.empty()) {
          put(" ON "); put(inspectionObjectName(inspection.object));
          put(" "); name(inspection.target);
        } else if (!inspection.target.empty()) {
          put(" FROM "); name(inspection.target);
        }
        if (inspection.pattern) { put(" LIKE "); expr(q, inspection.pattern); }
        if (inspection.escape) { put(" ESCAPE "); expr(q, inspection.escape); }
        break;
      }
      if (inspection.kind == InspectionKind::DdlStatus ||
          inspection.kind == InspectionKind::DdlJobs) {
        if (dialect != Dialect::TiDB) fail("ADMIN SHOW DDL requires TiDB");
        put(inspectionKindName(inspection.kind));
        if (inspection.jobCount) put(" " + std::to_string(*inspection.jobCount));
        if (q.where) { put(" WHERE "); expr(q, q.where); }
        break;
      }
      if (inspection.kind == InspectionKind::Warnings || inspection.kind == InspectionKind::Errors) {
        if (!inspection.diagnosticOptions || (dialect != Dialect::MySQL && dialect != Dialect::MariaDB))
          fail("diagnostic inspection requires native MySQL or MariaDB diagnostics");
        const auto &options = *inspection.diagnosticOptions;
        if ((options.countOnly && options.count) || (options.offset && !options.count))
          fail("invalid diagnostic inspection limit", DiagnosticCode::InvalidQueryShape);
        put(options.countOnly ? "SHOW COUNT(*) " : "SHOW ");
        put(inspectionKindName(inspection.kind));
        if (options.count) {
          put(" LIMIT ");
          if (options.offset) {
            put(std::to_string(*options.offset));
            put(", ");
          }
          put(std::to_string(*options.count));
        }
        break;
      }
      if (inspection.kind == InspectionKind::Describe) {
        put("DESCRIBE "); name(inspection.target);
        if (inspection.column) { put(" "); identifier(*inspection.column); }
        if (inspection.pattern) { put(" "); expr(q, inspection.pattern); }
        break;
      }
      if (const auto replication = mysqlReplicationInspectionName(inspection.kind, inspection.legacyReplicationTerminology)) {
        if (dialect != Dialect::MySQL || program.sourceExtension != SqlExtension::None)
          fail("replication inspection requires native MySQL");
        put("SHOW ");
        put(replication);
        if (inspection.replicationChannel) {
          if (inspection.kind != InspectionKind::ReplicaStatus)
            fail("FOR CHANNEL requires replica status", DiagnosticCode::InvalidQueryShape);
          put(" FOR CHANNEL ");
          literal(*inspection.replicationChannel);
        }
        break;
      }
      put("SHOW ");
      if (inspection.extended) put("EXTENDED ");
      if (inspection.full) put("FULL ");
      if (inspection.scope == InspectionScope::Global) put("GLOBAL ");
      if (inspection.scope == InspectionScope::Session) put("SESSION ");
      put(inspectionKindName(inspection.kind));
      if (inspection.kind == InspectionKind::CreateDefinition) {
        put(" "); put(inspectionObjectName(inspection.object));
        if (inspection.ifNotExists) put(" IF NOT EXISTS");
        put(" "); name(inspection.target);
      } else if (!inspection.target.empty()) { put(" FROM "); name(inspection.target); }
      if (inspection.database) { put(" FROM "); identifier(*inspection.database); }
      if (inspection.pattern) { put(" LIKE "); expr(q, inspection.pattern); }
      if (q.where) { put(" WHERE "); expr(q, q.where); }
      break;
    }
    case StatementKind::Merge:
      merge(q);
      break;
    case StatementKind::Call:
      if (const auto &call = q.oracleCollectionProcedure) {
        const auto &method = nativeOracleCollectionMethod(call->method, true);
        if (!call->receiver || call->receiver >= options.localNames.size() ||
            options.localNames[call->receiver].name.empty())
          fail("unbound collection receiver in target backend", DiagnosticCode::InvalidQueryShape);
        const auto &receiver = options.localNames[call->receiver];
        put("CALL ");
        if (!receiver.scope.empty()) {
          identifier(receiver.scope);
          put(".");
        }
        identifier(receiver.name);
        put(".");
        put(method.name);
        put("(");
        separated(q.arguments, [&](auto argument) { expr(q, argument); });
        put(")");
        break;
      }
      if (program.sourceDialect == Dialect::Firebird || firebird()) {
        if (!firebird() || program.sourceDialect != Dialect::Firebird)
          fail("Firebird EXECUTE PROCEDURE requires a matching output parameter policy");
        if (q.routine.empty() || q.routine.size() > 2)
          fail("invalid Firebird procedure name", DiagnosticCode::InvalidQueryShape);
        put("EXECUTE PROCEDURE ");
        name(q.routine);
        if (!q.arguments.empty()) {
          put("(");
          separated(q.arguments, [&](auto id) { expr(q, id); });
          put(")");
        }
      } else if (q.sqlServerExecute) {
        if (!mssql() || program.sourceDialect != dialect)
          fail("EXECUTE requires SQL Server module and return-value semantics");
        const auto &execute = *q.sqlServerExecute;
        put("EXEC ");
        if (execute.returnStatus) {
          expr(q, execute.returnStatus);
          put(" = ");
        }
        if (execute.dynamic) {
          const auto &dynamic = *execute.dynamic;
          put("(");
          for (std::size_t i = 0; i < dynamic.command.size(); ++i) {
            if (i) put(" + ");
            expr(q, dynamic.command[i]);
          }
          if (!q.arguments.empty()) {
            put(", ");
            separated(q.arguments, [&](auto id) { expr(q, id); });
          }
          put(")");
          if (dynamic.principalKind != SqlServerExecutionPrincipal::None) {
            put(dynamic.principalKind == SqlServerExecutionPrincipal::User ? " AS USER = " : " AS LOGIN = ");
            expr(q, dynamic.principal);
          }
          if (dynamic.linkedServer) {
            put(" AT ");
            identifier(*dynamic.linkedServer);
          }
        } else if (execute.moduleVariable) {
          expr(q, execute.moduleVariable);
        } else {
          if (q.routine.empty() || q.routine.front().empty() || q.routine.back().empty())
            fail("missing EXECUTE module name", DiagnosticCode::InvalidQueryShape);
          for (std::size_t i = 0; i < q.routine.size(); ++i) {
            if (i) put(".");
            if (!q.routine[i].empty()) identifier(q.routine[i]);
          }
        }
        if (!execute.dynamic && !q.arguments.empty()) {
          put(" ");
          separated(q.arguments, [&](auto id) { expr(q, id); });
        }
        if (execute.recompile) put(" WITH RECOMPILE");
        if (execute.resultSets != SqlServerResultSets::Default) {
          put(execute.recompile ? ", RESULT SETS " : " WITH RESULT SETS ");
          if (execute.resultSets == SqlServerResultSets::None) put("NONE");
          else if (execute.resultSets == SqlServerResultSets::Undefined) put("UNDEFINED");
          else {
            if (!execute.resultDefinitions || execute.resultDefinitions->empty())
              fail("EXECUTE result definitions are missing", DiagnosticCode::InvalidQueryShape);
            put("(");
            separated(*execute.resultDefinitions, [&](const auto &definition) {
              if (const auto *columns = std::get_if<std::vector<SqlServerResultColumn>>(&definition.shape)) {
                if (columns->empty()) fail("an EXECUTE result set requires at least one column", DiagnosticCode::InvalidQueryShape);
                put("(");
                separated(*columns, [&](const SqlServerResultColumn &column) {
                  identifier(column.name);
                  put(" ");
                  type(column.type);
                  if (column.collation) { put(" COLLATE "); put(collationName({*column.collation})); }
                  if (column.nullable) put(*column.nullable ? " NULL" : " NOT NULL");
                });
                put(")");
              } else if (const auto *reference = std::get_if<SqlServerResultReference>(&definition.shape)) {
                put(reference->kind == SqlServerResultReference::Kind::Object ? "AS OBJECT " : "AS TYPE ");
                const auto &name = reference->name;
                if (name.empty() || name.front().empty() || name.back().empty())
                  fail("missing EXECUTE result reference name", DiagnosticCode::InvalidQueryShape);
                for (std::size_t i = 0; i < name.size(); ++i) {
                  if (i) put(".");
                  if (!name[i].empty()) identifier(name[i]);
                }
              } else {
                put("AS FOR XML");
              }
            });
            put(")");
          }
        }
      } else {
        put("CALL ");
        name(q.routine);
        put("(");
        separated(q.arguments, [&](auto id) { expr(q, id); });
        put(")");
      }
      break;
    case StatementKind::Select:
      select(q, outerLocks);
      break;
    case StatementKind::Insert:
      insert(q);
      writeIsolation(q);
      break;
    case StatementKind::Update:
      update(q);
      writeIsolation(q);
      break;
    case StatementKind::Delete:
      deleteStatement(q);
      writeIsolation(q);
      break;
    case StatementKind::RefreshMaterializedView: {
      if (trino() && program.sourceDialect == Dialect::Trino && q.ddl && !q.ddl->postgresRefresh &&
          q.ddl->object == ObjectKind::MaterializedView) {
        put("REFRESH MATERIALIZED VIEW ");
        name(q.ddl->name);
        break;
      }
      if (!pg() || program.sourceDialect != Dialect::PostgreSQL || !usesCoreSqlGrammar(program.sourceExtension) ||
          !q.ddl || !q.ddl->postgresRefresh || q.ddl->object != ObjectKind::MaterializedView)
        fail("REFRESH MATERIALIZED VIEW requires native PostgreSQL materialization semantics");
      const auto &refresh = *q.ddl->postgresRefresh;
      if (refresh.concurrently && refresh.withData == false)
        fail("CONCURRENTLY cannot be combined with WITH NO DATA", DiagnosticCode::InvalidQueryShape);
      put("REFRESH MATERIALIZED VIEW ");
      if (refresh.concurrently) put("CONCURRENTLY ");
      name(q.ddl->name);
      if (refresh.withData) put(*refresh.withData ? " WITH DATA" : " WITH NO DATA");
      break;
    }
    case StatementKind::SqlServerDeclareScalar: {
      if (!mssql() || dialect != program.sourceDialect || !q.sqlServerScalarDeclarations ||
          q.sqlServerScalarDeclarations->size() != q.arguments.size() || q.arguments.empty())
        fail("scalar declarations require Transact-SQL batch semantics");
      put("DECLARE ");
      for (std::size_t i = 0; i < q.arguments.size(); ++i) {
        if (i) put(", ");
        const auto &declaration = (*q.sqlServerScalarDeclarations)[i];
        parameter(declaration.binding.variable.name);
        put(" ");
        type(declaration.type);
        if (q.arguments[i]) {
          put(" = ");
          expr(q, q.arguments[i]);
        }
      }
      break;
    }
    case StatementKind::SqlServerAssignScalar: {
      if (!q.sqlServerScalarAssignment || q.arguments.size() != 1 || !q.arguments.front())
        fail("scalar assignments require Transact-SQL batch semantics");
      put("SET ");
      sqlServerAssignmentHead(*q.sqlServerScalarAssignment);
      expr(q, q.arguments.front());
      if (q.sqlServerScalarAssignment->operation == SqlServerScalarOperator::XmlModify) put(")");
      break;
    }
    case StatementKind::DeclareTableVariable: {
      if (!mssql() || dialect != program.sourceDialect || !q.ddl || q.ddl->name.size() != 1 ||
          q.ddl->definitions.empty())
        fail("a table variable declaration requires Transact-SQL batch semantics");
      put("DECLARE ");
      parameter(q.ddl->name.front());
      put(" TABLE ");
      sqlServerLocalTableDefinition(q, *q.ddl);
      break;
    }
    default:
      ddl(q);
    }
    active.pop_back();
    origin = oldOrigin;
  }
  GeneratedSql runExpression(QueryId queryId, ExprId value) {
    // The caller owns the surrounding SELECT and its declarations. Standalone
    // expressions must carry their resolved window instead of a source name.
    allowNamedWindowReferences=false;
    GeneratedSql result;
    try {
      poll();
      origin = query(queryId).origin;
      const auto &statement = query(queryId);
      expr(statement, value, firebird() && statement.context.firebirdPsql
          ? ExpressionRoot::Delimited : ExpressionRoot::Default);
      result.sql = std::move(sql);
    } catch (const PrintFailure &e) {
      result.diagnostics.push_back({e.code, origin, e.message});
    } catch (const std::exception &) {
      result.diagnostics.push_back(
          {DiagnosticCode::InvalidQueryShape, origin, "invalid expression IR"});
    }
    return result;
  }
  GeneratedSql runType(const BasicTypeSpec<std::vector<std::string>> &spec) {
    GeneratedSql result;
    try {
      type(spec);
      result.sql = std::move(sql);
    } catch (const PrintFailure &e) {
      result.diagnostics.push_back({e.code, spec.origin, e.message});
    }
    return result;
  }
  GeneratedSql run() {
    GeneratedSql result;
    try {
      poll();
      if (program.roots.empty())
        fail("IR has no top-level statements",
             DiagnosticCode::InvalidQueryShape);
      if (dialect != program.sourceDialect)
        fail("cross-dialect generation requires semantic capability checks; "
             "this backend currently emits the source dialect only");
      if (mssql() && program.roots.size()>1)
        for (const auto id:program.roots) {
          const auto &root=query(id);
          if (root.ddl && sqlServerDefinitionRequiresBatch(root.kind,root.ddl->object))
            fail("SQL Server schema/view definitions require explicit separate batch boundaries");
        }
      for (std::size_t i = 0; i < program.roots.size(); ++i) {
        if (i)
          put("\n");
        statement(program.roots[i]);
        put(";");
      }
      result.sql = std::move(sql);
    } catch (const PrintFailure &e) {
      result.diagnostics.push_back({e.code, origin, e.message});
    } catch (const std::exception &) {
      result.diagnostics.push_back(
          {DiagnosticCode::InvalidQueryShape, origin, "invalid canonical IR"});
    }
    return result;
  }
  void postgresIndexOptions(const std::vector<ConflictTarget<std::vector<std::string>>::Option> &, bool storage);
  void type(const BasicTypeSpec<std::vector<std::string>> &, std::size_t depth = 0);
  void duckDbMacro(const ModelStatement &, const ModelDdl &);
  void sqlServerLocalTableDefinition(const ModelStatement &, const ModelDdl &);
  void column(const ModelStatement &,
              const BasicColumnSpec<std::string, std::vector<std::string>> &,
              bool allowMissingType = false);
  void
  constraint(const ModelStatement &,
             const BasicConstraint<std::string, std::vector<std::string>> &,
             bool inlineColumn = false);
  void sequence(const ModelStatement &, const ModelDdl &);
  void distributionOptions(const ModelDdl &, bool alter = false);
  void tablePartition(const ModelStatement &, const BasicTablePartition<std::string> &);
  void partitionDefinitions(const ModelStatement &, const std::vector<PartitionDefinition<std::string>> &,
                            PartitionMethod, std::size_t width, bool allowSubpartitions);
  void tableOptions(const ModelStatement &, const ModelDdl &);
  void trinoDdl(const ModelStatement &, const ModelDdl &);
  void tiDbTtlOptions(const ModelStatement &, const BasicTiDbTtl<std::string> &);
};
void Printer::postgresIndexOptions(
    const std::vector<ConflictTarget<std::vector<std::string>>::Option> &options, bool storage) {
  put(" (");
  separated(options, [&](const auto &option) {
    if (option.name.size() > 2) fail("invalid PostgreSQL index option name", DiagnosticCode::InvalidQueryShape);
    name(option.name);
    if (storage && option.argument.kind == TokenKind::End) return;
    put(" = ");
    const auto value = std::string_view(option.argument.value);
    switch (option.argument.kind) {
    case TokenKind::Number: {
      const auto absolute = !value.empty() && (value.front() == '+' || value.front() == '-') ? value.substr(1) : value;
      if (!numeric(absolute)) fail("invalid PostgreSQL index option number", DiagnosticCode::InvalidQueryShape);
      put(value);
      break;
    }
    case TokenKind::String: literal(option.argument.value); break;
    case TokenKind::Word: identifier(canonicalIdentifier(dialect, option.argument.value, false)); break;
    case TokenKind::Identifier: identifier(option.argument.value); break;
    default: fail("invalid PostgreSQL index option", DiagnosticCode::InvalidQueryShape);
    }
  });
  put(")");
}
void Printer::type(const BasicTypeSpec<std::vector<std::string>> &t, std::size_t depth) {
  if (t.arrayDimensions < 0 || t.arrayDimensions > 128)
    fail("invalid array dimensions", DiagnosticCode::ResourceLimit);
  if ((!t.firebirdArrayBounds.empty() && dialect != Dialect::Firebird) ||
      (t.arrayDimensions && dialect == Dialect::Firebird && t.firebirdArrayBounds.empty()))
    fail("Firebird array declarations require native lower and upper bounds");
  if (trino())
    for (int i = 0; i < t.arrayDimensions; ++i) put("ARRAY(");
  if (t.name.empty()) {
    if (sqlite())
      return;
    fail("column type is missing", DiagnosticCode::InvalidQueryShape);
  }
  if (t.structured) {
    if (isCubridCollection(t.structured->kind)) {
      if (dialect != Dialect::Cubrid || program.sourceDialect != dialect)
        fail("CUBRID collection types require native emission");
      if (depth >= std::min<std::size_t>(32, options.maxNesting))
        fail("collection type generation nesting limit exceeded", DiagnosticCode::ResourceLimit);
      put(asciiUpper(structuredTypeKindName(t.structured->kind)));
      if (!t.structured->fields.empty()) {
        put("(");
        for (std::size_t index = 0; index < t.structured->fields.size(); ++index) {
          tick();
          if (index) put(", ");
          type(t.structured->fields[index], depth + 1);
        }
        put(")");
      }
      return;
    }
    if (!trino() || program.sourceDialect != Dialect::Trino)
      fail("structured MAP and ROW types require Trino emission");
    if (depth >= std::min<std::size_t>(32, options.maxNesting))
      fail("structured type generation nesting limit exceeded", DiagnosticCode::ResourceLimit);
    const auto &shape = *t.structured;
    const bool map = shape.kind == StructuredTypeKind::Map;
    if ((map && (shape.fields.size() != 2 || !shape.names.empty())) ||
        (!map && (shape.fields.empty() || shape.fields.size() != shape.names.size())))
      fail("invalid Trino structured type", DiagnosticCode::InvalidQueryShape);
    put(map ? "MAP(" : "ROW(");
    for (std::size_t index = 0; index < shape.fields.size(); ++index) {
      tick();
      if (index) put(", ");
      if (!map && !shape.names[index].empty()) {
        identifier(shape.names[index].front());
        put(" ");
      }
      type(shape.fields[index], depth + 1);
    }
    put(")");
    for (int i = 0; i < t.arrayDimensions; ++i) put(")");
    return;
  }
  static const std::unordered_set<std::string> builtins = {"INT",
                                                           "INTEGER",
                                                           "SMALLINT",
                                                           "BIGINT",
                                                           "TINYINT",
                                                           "MEDIUMINT",
                                                           "DECIMAL",
                                                           "NUMERIC",
                                                           "NUMBER",
                                                           "FLOAT",
                                                           "REAL",
                                                           "DOUBLE",
                                                           "BOOLEAN",
                                                           "BOOL",
                                                           "BIT",
                                                           "CHAR",
                                                           "CHARACTER",
                                                           "VARCHAR",
                                                           "VARCHAR2",
                                                           "NVARCHAR",
                                                           "NVARCHAR2",
                                                           "NCHAR",
                                                           "TEXT",
                                                           "TINYTEXT",
                                                           "MEDIUMTEXT",
                                                           "LONGTEXT",
                                                           "BINARY",
                                                           "VARBINARY",
                                                           "BLOB",
                                                           "TINYBLOB",
                                                           "MEDIUMBLOB",
                                                           "LONGBLOB",
                                                           "BYTEA",
                                                           "DATE",
                                                           "TIME",
                                                           "TIMESTAMP",
                                                           "TIMESTAMPTZ",
                                                           "DATETIME",
                                                           "DATETIME2",
                                                           "SMALLDATETIME",
                                                           "DATETIMEOFFSET",
                                                           "INTERVAL",
                                                           "JSON",
                                                           "JSONB",
                                                           "UUID",
                                                           "UNIQUEIDENTIFIER",
                                                           "XML",
                                                           "MONEY",
                                                           "SMALLMONEY",
                                                           "SERIAL",
                                                           "BIGSERIAL",
                                                           "SMALLSERIAL",
                                                           "ENUM",
                                                           "SET",
                                                           "CLOB",
                                                           "NCLOB",
                                                           "RAW",
                                                           "LONG",
                                                           "YEAR", "POINT", "LINESTRING", "POLYGON", "MULTIPOINT", "MULTILINESTRING", "MULTIPOLYGON", "GEOMETRYCOLLECTION", "INTERVAL", "ROWVERSION", "SIGNED", "UNSIGNED", "INT2", "INT4", "INT8", "DEC", "TIMETZ", "BINARY_FLOAT", "BINARY_DOUBLE", "PLS_INTEGER", "BINARY_INTEGER", "SIMPLE_INTEGER"};
  auto upper = [](std::string value) {
    for (auto &ch : value)
      if (ch >= 'a' && ch <= 'z')
        ch -= 32;
    return value;
  };
  static const std::unordered_set<std::string> tidbNames{
      "MIDDLEINT","INT1","INT3","FIXED","FLOAT4","FLOAT8","VARCHARACTER","VECTOR","SQL_TSI_YEAR"};
  const auto spelling=t.name.size()==1?upper(t.name.front()):std::string{};
  const bool plainName = t.name.size() == 1 && (t.nameQuoted.empty() || !t.nameQuoted.front());
  const bool nativeFloatPrecision = firebird() && plainName && spelling == "FLOAT" && !t.arguments.empty();
  if (nativeFloatPrecision) {
    const auto resolved = resolveDeclaredType(t, dialect);
    if (!resolved.error.empty() || !resolved.type.bits) fail("invalid Firebird FLOAT precision", DiagnosticCode::InvalidQueryShape);
    put(resolved.type.bits == 32 ? "FLOAT" : "DOUBLE PRECISION");
  } else if (plainName &&
      (builtins.count(spelling) || (dialect==Dialect::PostgreSQL && (spelling=="FLOAT4" || spelling=="FLOAT8")) ||
       (firebird() && (spelling == "INT128" || spelling == "DECFLOAT")) ||
       (dialect==Dialect::TiDB && tidbNames.count(spelling))))
    put(spelling);
  else {
    auto resolved=t.name;
    for(std::size_t i=0;i<resolved.size();++i)resolved[i]=canonicalIdentifier(dialect,resolved[i],i<t.nameQuoted.size() && t.nameQuoted[i]);
    name(resolved);
  }
  if (t.sqlServerXml) {
    const auto &xml = *t.sqlServerXml;
    if (!mssql() || program.sourceDialect != dialect)
      fail("typed XML schema collections require native SQL Server emission");
    put("(");
    if (xml.mode == SqlServerXmlMode::Document) put("DOCUMENT ");
    else if (xml.mode == SqlServerXmlMode::Content) put("CONTENT ");
    name(xml.collection);
    put(")");
  }
  if(t.intervalType) {
    const auto &s=*t.intervalType;
    if(upper(t.name.back())!="INTERVAL" || t.name.size()!=1 || (!t.nameQuoted.empty() && t.nameQuoted[0]) || !t.arguments.empty())fail("invalid structured interval type");
    if(const auto error=validateIntervalSpec(s,dialect);!error.empty())fail(error,DiagnosticCode::InvalidQueryShape);
    if ((trino() || program.sourceDialect == Dialect::Trino) && program.sourceDialect != dialect)
      fail("Trino interval types require native field range and precision semantics");
    if (trino() && (s.leadingPrecision || s.fractionalPrecision) &&
        !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::TrinoIntervalPrecision))
      fail("Trino interval precision requires release 484 or newer", DiagnosticCode::UnsupportedVersion);
    if(oracle() && !((s.leading==IntervalField::Year && s.trailing==IntervalField::Month) || (s.leading==IntervalField::Day && s.trailing==IntervalField::Second)))fail("invalid Oracle interval type range");
    if(s.prefixPrecision)put("("+std::to_string(*s.fractionalPrecision)+")");
    if(s.leading!=IntervalField::None) {
      put(std::string(" ")+intervalFieldName(s.leading));
      const bool combined = (h2() || trino()) && s.leading == IntervalField::Second && s.leadingPrecision && s.fractionalPrecision;
      if(s.leadingPrecision) {
        put("("+std::to_string(*s.leadingPrecision));
        if(combined)put(","+std::to_string(*s.fractionalPrecision));
        put(")");
      }
      if(s.trailing!=IntervalField::None)put(std::string(" TO ")+intervalFieldName(s.trailing));
      if(s.fractionalPrecision && !s.prefixPrecision && !combined)put("("+std::to_string(*s.fractionalPrecision)+")");
    }
  }
  for (const auto &modifier : t.modifiers)
    if (modifier == "PRECISION" || modifier == "VARYING") {
      put(" ");
      put(modifier);
    }
  if (!nativeFloatPrecision && !t.arguments.empty()) {
    put("(");
    separated(t.arguments, [&](const auto &a) {
      if (a.kind == TokenKind::String)
        literal(a.value);
      else if (a.kind == TokenKind::Number && (numeric(a.value) ||
               (!a.value.empty() && (a.value.front()=='-' || a.value.front()=='+') && numeric(std::string_view(a.value).substr(1)))))
        put(a.value);
      else if ((upper(a.value) == "MAX" && mssql()) ||
               (a.value == "*" && oracle()))
        put(upper(a.value));
      else
        fail("unsupported type argument");
    });
    if (t.lengthSemantics) {
      if (!oracle() ||
          (*t.lengthSemantics != "CHAR" && *t.lengthSemantics != "BYTE"))
        fail("invalid Oracle length semantics");
      put(" ");
      put(*t.lengthSemantics);
    }
    put(")");
  }
  for (const auto &modifier : t.modifiers)
    if (modifier != "PRECISION" && modifier != "VARYING") {
      static const std::unordered_set<std::string> allowed = {
          "UNSIGNED", "ZEROFILL", "WITH TIME ZONE", "WITHOUT TIME ZONE",
          "WITH LOCAL TIME ZONE"};
      if (!allowed.count(modifier) && !(dialect == Dialect::MariaDB && modifier == "SIGNED"))
        fail("unsupported type modifier");
      put(" ");
      put(modifier);
    }
  if (!t.h2ArrayCardinalities.empty() && dialect != Dialect::H2)
    fail("H2 array declarations require native cardinality and element semantics");
  if (!t.firebirdArrayBounds.empty()) {
    const char *separator = "[";
    for (const auto &bounds : t.firebirdArrayBounds) {
      put(separator);
      put(std::to_string(bounds.first) + ":" + std::to_string(bounds.second));
      separator = ", ";
    }
    put("]");
    return;
  }
  for (int i = 0; i < t.arrayDimensions; ++i) {
    if (trino()) {
      put(")");
    } else if (dialect == Dialect::H2) {
      put(" ARRAY");
      if (std::size_t(i) < t.h2ArrayCardinalities.size() && t.h2ArrayCardinalities[i]) {
        put("[" + std::to_string(*t.h2ArrayCardinalities[i]) + "]");
      }
    } else {
      put("[]");
    }
  }
}
void Printer::constraint(
    const ModelStatement &q,
    const BasicConstraint<std::string, std::vector<std::string>> &k,
    bool inlineColumn) {
  if (!k.yugabyteKeyOrder.empty())
    fail("target has no proven mapping for YugabyteDB primary key sharding");
  const auto &postgres = k.postgres;
  if (postgres && (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension)))
    fail("constraint options require native PostgreSQL semantics");
  const auto keyColumns = [&](const auto &columns, bool withoutOverlaps, bool period) {
    put(" (");
    for (std::size_t i = 0; i < columns.size(); ++i) {
      if (i) put(", ");
      const bool last = i + 1 == columns.size();
      if (last && period) put("PERIOD ");
      identifier(columns[i]);
      if (last && withoutOverlaps) put(" WITHOUT OVERLAPS");
    }
    put(")");
  };
  if (k.name) {
    put("CONSTRAINT ");
    identifier(*k.name);
    put(" ");
  }
  switch (k.kind) {
  case ConstraintKind::PrimaryKey:
    if (dameng() && k.clustering != PrimaryKeyClustering::Unspecified) {
      if (program.sourceExtension != SqlExtension::Dameng)
        fail("target cannot preserve source primary key clustering");
      put(k.clustering == PrimaryKeyClustering::Clustered ? "CLUSTER " : "NOT CLUSTER ");
    }
    put("PRIMARY KEY");
    break;
  case ConstraintKind::Unique:
    put("UNIQUE");
    if (postgres && postgres->nullsNotDistinct)
      put(*postgres->nullsNotDistinct ? " NULLS NOT DISTINCT" : " NULLS DISTINCT");
    break;
  case ConstraintKind::ForeignKey:
    if (!inlineColumn)
      put("FOREIGN KEY");
    break;
  case ConstraintKind::Check:
    put("CHECK (");
    expr(q, k.check);
    put(")");
    break;
  }
  if (mssql() && k.clustering != PrimaryKeyClustering::Unspecified) {
    if (program.sourceDialect != Dialect::SQLServer)
      fail("target cannot preserve the source primary key clustering");
    put(k.clustering == PrimaryKeyClustering::Clustered ? " CLUSTERED" : " NONCLUSTERED");
  }
  if (k.sqlServerHashBuckets) {
    if (!mssql() || program.sourceDialect != dialect) fail("hash constraints require native Transact-SQL");
    put(" HASH");
  }
  if (!k.sqlServerKeyDescending.empty()) {
    if (!mssql() || inlineColumn || k.columns.size() != k.sqlServerKeyDescending.size())
      fail("ordered constraint keys require native Transact-SQL");
    put(" (");
    for (std::size_t i = 0; i < k.columns.size(); ++i) {
      if (i) put(", ");
      identifier(k.columns[i]);
      if (const auto order = k.sqlServerKeyDescending[i]) put(*order ? " DESC" : " ASC");
    }
    put(")");
  } else if (k.kind != ConstraintKind::Check && !inlineColumn) {
    if (k.columns.empty())
      fail("constraint has no columns", DiagnosticCode::InvalidQueryShape);
    keyColumns(k.columns, postgres && postgres->withoutOverlaps, postgres && postgres->period);
  }
  if (k.sqlServerHashBuckets) put(" WITH (BUCKET_COUNT = " + std::to_string(k.sqlServerHashBuckets->count) + ")");
  if (k.sqlServerIgnoreDuplicateKeys) {
    if (!mssql() || program.sourceDialect != dialect) fail("IGNORE_DUP_KEY requires native Transact-SQL");
    put(*k.sqlServerIgnoreDuplicateKeys ? " WITH (IGNORE_DUP_KEY = ON)" : " WITH (IGNORE_DUP_KEY = OFF)");
  }
  if (!mssql() && !dameng() && k.clustering != PrimaryKeyClustering::Unspecified) {
    if (dialect != Dialect::TiDB || k.kind != ConstraintKind::PrimaryKey || program.sourceExtension == SqlExtension::Dameng)
      fail("target cannot preserve source primary key clustering");
    put(k.clustering == PrimaryKeyClustering::Clustered ? " CLUSTERED" : " NONCLUSTERED");
  }
  if (k.kind == ConstraintKind::ForeignKey) {
    if (!inlineColumn)
      put(" ");
    put("REFERENCES ");
    name(k.referencedTable);
    if (!k.referencedColumns.empty()) keyColumns(k.referencedColumns, false, postgres && postgres->referencedPeriod);
    if (postgres && postgres->match != PgForeignKeyMatch::Default)
      put(postgres->match == PgForeignKeyMatch::Full ? " MATCH FULL" : " MATCH SIMPLE");
    auto action = [&](ReferenceAction a, const char *event) {
      if (a == ReferenceAction::None)
        return;
      put(" ON ");
      put(event);
      put(" ");
      switch (a) {
      case ReferenceAction::NoAction:
        put("NO ACTION");
        break;
      case ReferenceAction::Restrict:
        put("RESTRICT");
        break;
      case ReferenceAction::Cascade:
        put("CASCADE");
        break;
      case ReferenceAction::SetNull:
        put("SET NULL");
        break;
      case ReferenceAction::SetDefault:
        put("SET DEFAULT");
        break;
      default:
        fail("invalid reference action", DiagnosticCode::InvalidQueryShape);
      }
    };
    action(k.onDelete, "DELETE");
    action(k.onUpdate, "UPDATE");
  }
  if (postgres && !postgres->includedColumns.empty()) {
    put(" INCLUDE");
    keyColumns(postgres->includedColumns, false, false);
  }
  if (k.deferrable) {
    put(*k.deferrable ? " DEFERRABLE" : " NOT DEFERRABLE");
  }
  if (k.initiallyDeferred)
    put(*k.initiallyDeferred ? " INITIALLY DEFERRED" : " INITIALLY IMMEDIATE");
}
void Printer::column(
    const ModelStatement &q,
    const BasicColumnSpec<std::string, std::vector<std::string>> &col,
    bool allowMissingType) {
  identifier(col.name);
  if (mssql() && col.generated) {
    put(" AS ");
    expr(q, col.generated);
    if (col.stored)
      put(" PERSISTED");
    return;
  }
  if (!col.type.name.empty()) {
    put(" ");
    type(col.type);
  } else if (!sqlite() && !allowMissingType)
    fail("missing column type", DiagnosticCode::InvalidQueryShape);
  if (col.visibility && (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::InvisibleColumns) ||
      program.sourceDialect != dialect || program.sourceExtension != targetExtension))
    fail("column visibility requires its native wildcard and write semantics");
  if (col.visibility && oracle()) put(col.visibility->visible ? " VISIBLE" : " INVISIBLE");
  postgresForeignOptions(col.postgresForeignOptions);
  if (!col.characterSet.empty()) {
    if (!mysql())
      fail("column charset is MySQL-specific");
    put(" CHARACTER SET ");
    name(col.characterSet);
  }
  if (!col.collation.empty()) {
    put(" COLLATE ");
    put(collationName(col.collation));
  }
  // Preserve PostgreSQL's ordered constraint nodes without changing the bound column.
  if (pg() && program.sourceDialect==Dialect::PostgreSQL &&
      col.nullabilityOrigin.end>col.nullabilityOrigin.begin && col.nullable &&
      col.identity==IdentityKind::None && !col.generated && !col.autoRandom && !col.comment &&
      std::all_of(col.constraints.begin(),col.constraints.end(),[](const auto &k) { return k.origin.end>k.origin.begin; })) {
    struct Clause { std::size_t position; unsigned kind; std::size_t index; };
    std::vector<Clause> clauses{{col.nullabilityOrigin.begin,0,0}};
    if (col.defaultValue) clauses.push_back({expression(q,col.defaultValue).origin.begin,1,0});
    for (std::size_t i=0;i<col.constraints.size();++i)
      clauses.push_back({col.constraints[i].origin.begin,2,i});
    std::stable_sort(clauses.begin(),clauses.end(),[](const auto &a,const auto &b) { return a.position<b.position; });
    for (const auto &clause:clauses) {
      tick();
      if (clause.kind==0) put(*col.nullable ? " NULL" : " NOT NULL");
      else if (clause.kind==1) {
        put(" DEFAULT ");
        if (col.defaultParenthesized) put("(");
        expr(q,col.defaultValue);
        if (col.defaultParenthesized) put(")");
      } else { put(" "); constraint(q,col.constraints[clause.index],true); }
    }
    return;
  }
  if (col.defaultValue) {
    put(" DEFAULT ");
    if (col.defaultParenthesized) put("(");
    expr(q, col.defaultValue);
    if (col.defaultParenthesized) put(")");
  }
  if (col.autoRandom) {
    if (dialect != Dialect::TiDB) fail("target cannot preserve TiDB AUTO_RANDOM");
    put(" AUTO_RANDOM");
    if (col.autoRandom->shardBits) {
      put("(" + std::to_string(*col.autoRandom->shardBits));
      if (col.autoRandom->rangeBits) put(", " + std::to_string(*col.autoRandom->rangeBits));
      put(")");
    }
  }
  if (col.identity == IdentityKind::AutoIncrement) {
    if (dameng() != (program.sourceExtension == SqlExtension::Dameng))
      fail("the target cannot preserve source AUTO_INCREMENT semantics");
    put(" AUTO_INCREMENT");
  } else if (col.identity == IdentityKind::Identity) {
    const bool sourceDameng = program.sourceExtension == SqlExtension::Dameng;
    if ((!dameng() && !mssql()) || sourceDameng != dameng())
      fail("the target cannot preserve source IDENTITY semantics");
    put(" IDENTITY");
    if (col.identityStart || col.identityIncrement) {
      if (!col.identityStart || !col.identityIncrement)
        fail("incomplete IDENTITY options", DiagnosticCode::InvalidQueryShape);
      put("(");
      integerLiteral(q, col.identityStart);
      put(", ");
      integerLiteral(q, col.identityIncrement);
      put(")");
    }
  } else if (col.identity == IdentityKind::GeneratedAlways ||
             col.identity == IdentityKind::GeneratedByDefault) {
    if (!pg() && !oracle() && !h2())
      fail("generated identity unsupported in this dialect");
    put(col.identity == IdentityKind::GeneratedAlways
            ? " GENERATED ALWAYS AS IDENTITY"
            : " GENERATED BY DEFAULT AS IDENTITY");
    if (col.identityStart || col.identityIncrement) {
      put("(");
      if (col.identityStart) {
        put("START WITH ");
        integerLiteral(q, col.identityStart);
      }
      if (col.identityIncrement) {
        if (col.identityStart)
          put(" ");
        put("INCREMENT BY ");
        integerLiteral(q, col.identityIncrement);
      }
      put(")");
    }
  }
  if (col.generated) {
    if (pg() && !col.stored &&
        (program.sourceDialect != dialect || !hasFeatureGrammar(program.sourceProfile(), SqlFeature::PostgresVirtualGenerated)))
      fail("virtual generated columns require the native PostgreSQL storage semantics");
    put(" GENERATED ALWAYS AS (");
    expr(q, col.generated);
    put(")");
    if (col.stored)
      put(" STORED");
    else
      put(" VIRTUAL");
  }
  if (col.visibility && !oracle()) put(col.visibility->visible ? " VISIBLE" : " INVISIBLE");
  if (col.nullable)
    put(*col.nullable ? " NULL" : " NOT NULL");
  for (const auto &k : col.constraints) {
    put(" ");
    constraint(q, k, true);
  }
  if (col.comment) {
    if (!mysql())
      fail("inline column comment is MySQL-specific");
    put(" COMMENT ");
    literal(*col.comment);
  }
}
void Printer::sequence(const ModelStatement &q, const ModelDdl &d) {
  const bool maria = dialect == Dialect::MariaDB;
  if ((maria || program.sourceDialect == Dialect::MariaDB) && dialect != program.sourceDialect)
    fail("MariaDB sequences require native storage and allocation semantics");
  const bool oceanBase = dialect == Dialect::OceanBase;
  if ((oceanBase || program.sourceDialect == Dialect::OceanBase) && dialect != program.sourceDialect)
    fail("OceanBase sequences require native storage and allocation semantics");
  if (!d.postgresSequenceType.empty()) {
    if (!pg() || !usesCoreSqlGrammar(targetExtension))
      fail("PostgreSQL typed sequences require a compatible target");
    put(" AS ");
    put(d.postgresSequenceType);
  }
  if (d.mariaDbSequenceType) {
    if (!maria) fail("MariaDB typed sequences require native integer bounds");
    put(" AS ");
    type(*d.mariaDbSequenceType);
  }
  if (mssql() && q.kind==StatementKind::Alter)
    for (const auto &option:d.sequenceOptions)
      if (option.first==SequenceOptionKind::Start)
        fail("SQL Server ALTER SEQUENCE requires RESTART rather than START");
  for (const auto &opt : d.sequenceOptions) {
    put(" ");
    switch (opt.first) {
    case SequenceOptionKind::Start:
      put("START WITH ");
      break;
    case SequenceOptionKind::Increment:
      put("INCREMENT BY ");
      break;
    case SequenceOptionKind::Minimum:
      put("MINVALUE ");
      break;
    case SequenceOptionKind::Maximum:
      put("MAXVALUE ");
      break;
    case SequenceOptionKind::Cache:
      if (!opt.second && !mssql()) fail("target requires an explicit sequence CACHE size");
      put(opt.second?"CACHE ":"CACHE");
      break;
    case SequenceOptionKind::Cycle:
      put("CYCLE");
      break;
    case SequenceOptionKind::NoMinimum:
      put(oracle() || maria || oceanBase ? "NOMINVALUE" : "NO MINVALUE");
      break;
    case SequenceOptionKind::NoMaximum:
      put(oracle() || maria || oceanBase ? "NOMAXVALUE" : "NO MAXVALUE");
      break;
    case SequenceOptionKind::NoCache:
      if (!oracle() && !mssql() && !maria && !oceanBase)
        fail("target cannot preserve sequence NO CACHE");
      put(oracle() || maria || oceanBase ? "NOCACHE" : "NO CACHE");
      break;
    case SequenceOptionKind::NoCycle:
      put(oracle() || maria || oceanBase ? "NOCYCLE" : "NO CYCLE");
      break;
    case SequenceOptionKind::Restart:
      if (targetExtension == SqlExtension::OceanBaseOracle && q.kind == StatementKind::Alter && !opt.second) {
        put("RESTART");
        break;
      }
      if (!maria || q.kind != StatementKind::Alter) fail("target cannot preserve sequence RESTART semantics");
      put(opt.second ? "RESTART WITH " : "RESTART");
      break;
    case SequenceOptionKind::Order:
    case SequenceOptionKind::NoOrder:
      if (targetExtension != SqlExtension::OceanBaseOracle)
        fail("target cannot preserve OceanBase sequence ordering semantics");
      put(opt.first == SequenceOptionKind::Order ? "ORDER" : "NOORDER");
      break;
    }
    if (opt.second)
      integerLiteral(q, opt.second);
  }
  if (maria && q.kind == StatementKind::Create) tableOptions(q, d);
}
void Printer::distributionOptions(const ModelDdl &d, bool alter) {
  using Option = DistributionOptionKind;
  for (const auto &option : d.distribution) {
    const bool oceanbase = option.kind == Option::TableGroup || option.kind == Option::Sharding;
    if (oceanbase ?
          !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::OceanBaseTableGroup) :
          dialect != Dialect::TiDB)
      fail("target cannot preserve " + std::string(distributionOptionName(option.kind)));
    put(alter && option.kind == Option::TableGroup ? " SET " : " ");
    put(distributionOptionName(option.kind));
    put(" = ");
    if (const auto *number = std::get_if<std::uint64_t>(&option.value)) {
      put(std::to_string(*number));
    } else if (const auto *value = std::get_if<std::string>(&option.value)) {
      if (option.kind == Option::Sharding) literal(*value);
      else identifier(*value);
    } else if (option.kind == Option::PlacementPolicy) {
      put("DEFAULT");
    } else {
      literal("");
    }
  }
}
void Printer::tiDbTtlOptions(const ModelStatement &q, const BasicTiDbTtl<std::string> &ttl) {
  if (dialect != Dialect::TiDB || program.sourceDialect != Dialect::TiDB)
    fail("table TTL requires native TiDB deletion semantics");
  if (ttl.remove) {
    put(" REMOVE TTL");
    return;
  }
  if (ttl.rule) {
    put(" TTL = ");
    identifier(ttl.rule->column);
    put(" + INTERVAL ");
    expr(q, ttl.rule->amount);
    put(" ");
    put(intervalUnitName(ttl.rule->unit));
  }
  if (ttl.enabled) {
    put(" TTL_ENABLE = ");
    literal(*ttl.enabled ? "ON" : "OFF");
  }
  if (ttl.jobInterval) {
    put(" TTL_JOB_INTERVAL = ");
    expr(q, ttl.jobInterval);
  }
}
void Printer::tableOptions(const ModelStatement &q, const ModelDdl &d) {
  if (!d.engine.empty()) {
    if (!mysql())
      fail("ENGINE is MySQL-specific");
    put(" ENGINE=");
    identifier(d.engine);
  }
  if (!d.characterSet.empty()) {
    if (!mysql())
      fail("table charset is MySQL-specific");
    put(" DEFAULT CHARACTER SET=");
    identifier(d.characterSet);
  }
  if (!d.collation.empty()) {
    put(" COLLATE=");
    identifier(d.collation);
  }
  if (d.tableComment) {
    if (!mysql())
      fail("table comment option is MySQL-specific");
    put(" COMMENT=");
    literal(*d.tableComment);
  }
  for (const auto &[name, kind, value] : d.mysqlStorageOptions) {
    if (!mysql() || (dialect != Dialect::OceanBase && name != "ROW_FORMAT" && name != "COMPRESSION"))
      fail("the target cannot preserve the table storage option " + name);
    put(" ");
    put(name);
    put(name == "ORGANIZATION" ? " " : "=");
    if (kind == TokenKind::String) literal(value);
    else if (kind == TokenKind::Word || kind == TokenKind::Number) put(value);
    else fail("invalid table storage option", DiagnosticCode::InvalidQueryShape);
  }
  if (!d.tablespace.empty()) {
    put(" TABLESPACE ");
    identifier(d.tablespace);
  }
  if (!d.onCommit.empty()) {
    if (d.onCommit != "PRESERVE ROWS" && d.onCommit != "DELETE ROWS" &&
        d.onCommit != "DROP")
      fail("invalid ON COMMIT action", DiagnosticCode::InvalidQueryShape);
    put(" ON COMMIT ");
    put(d.onCommit);
  }
  distributionOptions(d);
  if (d.tiDbTtl) tiDbTtlOptions(q, *d.tiDbTtl);
  if (d.partition) tablePartition(q, *d.partition);
  if (d.oraclePartition) oraclePartition(q, *d.oraclePartition);
  if (d.damengAutoIncrementStart) {
    if (!dameng() || program.sourceExtension != SqlExtension::Dameng)
      fail("the target cannot preserve the Dameng AUTO_INCREMENT boundary");
    put(" AUTO_INCREMENT=" + std::to_string(*d.damengAutoIncrementStart));
  }
}
void Printer::oraclePartitionValues(const ModelStatement &q, const std::vector<std::vector<OraclePartitionBound>> &bounds,
                                    bool grouped) {
  put("(");
  separated(bounds, [&](const auto &tuple) {
    if (grouped) put("(");
    separated(tuple, [&](const auto &datum) {
      if (datum.maximum) put("MAXVALUE");
      else expr(q, datum.expression, ExpressionRoot::Delimited);
    });
    if (grouped) put(")");
  });
  put(")");
}
void Printer::oraclePartitionDescriptor(const ModelStatement &q, const OraclePartitionDescriptor<std::string> &part,
                                        bool subpartition, bool grouped) {
  put(subpartition ? "SUBPARTITION" : "PARTITION");
  if (part.name) {
    put(" ");
    identifier(*part.name);
  }
  if (part.defaultPartition) put(" VALUES (DEFAULT)");
  else if (!part.bounds.empty()) {
    put(part.rangeUpperBound ? " VALUES LESS THAN " : " VALUES ");
    oraclePartitionValues(q, part.bounds, grouped);
  }
  if (part.tablespace) {
    put(" TABLESPACE ");
    identifier(*part.tablespace);
  }
}
void Printer::oraclePartition(const ModelStatement &q, const BasicOraclePartitionSpec<std::string> &partition) {
  if (!oracle() || program.sourceDialect != Dialect::Oracle)
    fail("Oracle partition layout requires an explicit target deployment policy");
  const auto key = [&](const auto &value) {
    put(oraclePartitionMethodName(value.method));
    if (!value.columns.empty()) {
      put(" (");
      separated(value.columns, [&](const auto &column) { identifier(column); });
      put(")");
    }
  };
  const auto tablespaces = [&](const auto &names) {
    if (names.empty()) return;
    put(" STORE IN (");
    separated(names, [&](const auto &space) { identifier(space); });
    put(")");
  };
  const auto quantity = [&](const auto &value) {
    put(std::to_string(value.count));
    tablespaces(value.tablespaces);
  };
  const auto children = [&](const auto &definitions) {
    put("(");
    const auto &layout = *partition.subpartitionKey;
    separated(definitions, [&](const auto &child) {
      oraclePartitionDescriptor(q, child, true, layout.method == OraclePartitionMethod::List && layout.columns.size() > 1);
    });
    put(")");
  };
  put(" PARTITION BY ");
  key(partition.key);
  if (partition.interval) {
    put(" INTERVAL (");
    expr(q, partition.interval, ExpressionRoot::Delimited);
    put(")");
  }
  if (partition.automaticList) put(" AUTOMATIC");
  tablespaces(partition.tablespaces);
  if (partition.subpartitionKey) {
    put(" SUBPARTITION BY ");
    key(*partition.subpartitionKey);
    if (partition.subpartitionQuantity) {
      put(partition.subpartitionQuantityIsTemplate ? " SUBPARTITION TEMPLATE " : " SUBPARTITIONS ");
      quantity(*partition.subpartitionQuantity);
    }
    if (!partition.subpartitionTemplate.empty()) {
      put(" SUBPARTITION TEMPLATE ");
      children(partition.subpartitionTemplate);
    }
  }
  if (partition.quantity) {
    put(" PARTITIONS ");
    quantity(*partition.quantity);
  } else if (!partition.partitions.empty()) {
    put(" (");
    separated(partition.partitions, [&](const auto &part) {
      const auto &layout = partition.key;
      oraclePartitionDescriptor(q, part, false, layout.method == OraclePartitionMethod::List && layout.columns.size() > 1);
      if (part.subpartitionQuantity) {
        put(" SUBPARTITIONS ");
        quantity(*part.subpartitionQuantity);
      }
      if (!part.subpartitions.empty()) {
        put(" ");
        children(part.subpartitions);
      }
    });
    put(")");
  }
  if (partition.rowMovement) put(*partition.rowMovement ? " ENABLE ROW MOVEMENT" : " DISABLE ROW MOVEMENT");
}
void Printer::oraclePartitionOperation(const ModelStatement &q,
    const BasicOraclePartitionOperation<std::string, std::vector<std::string>> &operation) {
  if (!oracle() || program.sourceDialect != Dialect::Oracle)
    fail("Oracle partition maintenance requires the native deployment policy");
  using Action = OraclePartitionOperationKind;
  const auto kind = operation.kind;
  const auto target = [&](const auto &entry) {
    if (entry.name) identifier(*entry.name);
    else {
      put("FOR (");
      separated(entry.keyValues, [&](const auto &value) { expr(q, value.expression, ExpressionRoot::Delimited); });
      put(")");
    }
  };
  const auto definition = [&](const auto &part) {
    oraclePartitionDescriptor(q, part, operation.subpartition, part.groupedValues);
  };
  put(" ");
  put(oraclePartitionOperationName(kind));
  put(" ");
  if (kind == Action::Add) separated(operation.definitions, definition);
  else {
    put(operation.subpartition ? "SUBPARTITION" : "PARTITION");
    if (operation.plural) put("S");
    if (!operation.targets.empty()) {
      put(" ");
      if (operation.mergeThrough) {
        target(operation.targets.front());
        put(" TO ");
        target(operation.targets.back());
      } else separated(operation.targets, target);
    }
  }
  switch (kind) {
  case Action::Add:
  case Action::Drop:
  case Action::Coalesce:
    break;
  case Action::Truncate:
    switch (operation.storage) {
    case OraclePartitionStorage::Default: break;
    case OraclePartitionStorage::Drop: put(" DROP STORAGE"); break;
    case OraclePartitionStorage::DropAll: put(" DROP ALL STORAGE"); break;
    case OraclePartitionStorage::Reuse: put(" REUSE STORAGE"); break;
    }
    break;
  case Action::Exchange:
    put(" WITH TABLE ");
    name(operation.exchangeTable);
    if (operation.includeIndexes) put(*operation.includeIndexes ? " INCLUDING INDEXES" : " EXCLUDING INDEXES");
    if (operation.validate) put(*operation.validate ? " WITH VALIDATION" : " WITHOUT VALIDATION");
    break;
  case Action::Rename:
    if (!operation.renamed) fail("missing Oracle partition rename destination", DiagnosticCode::InvalidQueryShape);
    put(" TO ");
    identifier(*operation.renamed);
    break;
  case Action::Move:
    if (operation.tablespace) {
      put(" TABLESPACE ");
      identifier(*operation.tablespace);
    }
    break;
  case Action::Split:
    if (!operation.splitValues.empty()) {
      put(operation.splitKind == OraclePartitionSplitKind::At ? " AT " : " VALUES ");
      oraclePartitionValues(q, operation.splitValues, operation.splitGroupedValues);
    }
    if (!operation.definitions.empty()) {
      put(" INTO (");
      separated(operation.definitions, definition);
      put(")");
    }
    break;
  case Action::Merge:
    if (!operation.definitions.empty()) {
      put(" INTO ");
      definition(operation.definitions.front());
    }
    break;
  }
  if (operation.indexes == OraclePartitionIndexes::Global) put(" UPDATE GLOBAL INDEXES");
  else if (operation.indexes == OraclePartitionIndexes::All) put(" UPDATE INDEXES");
  if (operation.parallel) {
    put(" PARALLEL");
    if (*operation.parallel) {
      put(" ");
      put(std::to_string(*operation.parallel));
    }
  }
  if (operation.online) put(" ONLINE");
  if (operation.cascade) put(" CASCADE");
}
void Printer::tablePartition(const ModelStatement &q, const BasicTablePartition<std::string> &partition) {
  if (!mysql() || program.sourceDialect != dialect)
    fail("native partition layout requires an explicit target mapping");
  const bool hash = partition.method == PartitionMethod::Hash;
  const bool key = partition.method == PartitionMethod::Key;
  const bool range = partition.method == PartitionMethod::Range;
  const bool list = partition.method == PartitionMethod::List;
  if ((!hash && !key && !range && !list) ||
      (partition.algorithm && !key) ||
      ((range || list) && (partition.linear || partition.definitions.empty())) ||
      (partition.columnList && (!(range || list) || partition.columns.empty())) ||
      (partition.keyExpression && (key || partition.columnList || !partition.columns.empty())) ||
      (!key && !partition.keyExpression && !partition.columnList && partition.columns.size() != 1) ||
      (partition.algorithm && *partition.algorithm != 1 && *partition.algorithm != 2) ||
      partition.definitions.size() > 8192 ||
      (partition.count && (!*partition.count || *partition.count > 8192 ||
        (!partition.definitions.empty() && *partition.count != partition.definitions.size()))))
    fail("invalid partition specification", DiagnosticCode::InvalidQueryShape);
  put(" PARTITION BY ");
  if (partition.linear) put("LINEAR ");
  put(hash ? "HASH" : key ? "KEY" : range ? "RANGE" : "LIST");
  if (partition.columnList) put(" COLUMNS");
  if (partition.algorithm) put(" ALGORITHM=" + std::to_string(*partition.algorithm));
  put(" (");
  if (partition.keyExpression) expr(q, partition.keyExpression);
  else separated(partition.columns, [&](const auto &column) { identifier(column); });
  put(")");
  if (partition.count) put(" PARTITIONS " + std::to_string(*partition.count));
  if (partition.subpartition) {
    const auto &sub = *partition.subpartition;
    const bool subKey = sub.method == PartitionMethod::Key;
    if (dialect != Dialect::MySQL || (!range && !list) ||
        (!subKey && sub.method != PartitionMethod::Hash) ||
        (subKey ? sub.keyExpression || sub.columns.empty()
                : sub.keyExpression ? !sub.columns.empty() : sub.columns.size() != 1) ||
        (sub.algorithm && (!subKey || (*sub.algorithm != 1 && *sub.algorithm != 2))) ||
        (sub.count && (!*sub.count || partition.definitions.size() > 8192 / *sub.count)))
      fail("invalid subpartition specification", DiagnosticCode::InvalidQueryShape);
    put(" SUBPARTITION BY ");
    if (sub.linear) put("LINEAR ");
    put(subKey ? "KEY" : "HASH");
    if (sub.algorithm) put(" ALGORITHM=" + std::to_string(*sub.algorithm));
    put(" (");
    if (sub.keyExpression) expr(q, sub.keyExpression);
    else separated(sub.columns, [&](const auto &column) { identifier(column); });
    put(")");
    if (sub.count) put(" SUBPARTITIONS " + std::to_string(*sub.count));
  }
  if (!partition.definitions.empty())
    partitionDefinitions(q, partition.definitions, partition.method, partition.columnList ? partition.columns.size() : 1,
                         bool(partition.subpartition));
}
void Printer::partitionDefinitions(const ModelStatement &q,
                                   const std::vector<PartitionDefinition<std::string>> &definitions,
                                   PartitionMethod method, std::size_t width, bool allowSubpartitions) {
  const bool range = method == PartitionMethod::Range;
  const bool list = method == PartitionMethod::List;
  const auto putStorage = [&](const auto &definition) {
    if (definition.engine) { put(" ENGINE="); identifier(*definition.engine); }
    if (definition.comment) { put(" COMMENT="); literal(*definition.comment); }
  };
  put(" (");
  separated(definitions, [&](const auto &definition) {
    tick();
    put("PARTITION ");
    identifier(definition.name);
    if ((range && definition.values.size() != 1) || (list && definition.values.empty()) ||
        (!range && !list && !definition.values.empty()))
      fail("invalid partition definition bounds", DiagnosticCode::InvalidQueryShape);
    if (range || list) {
      put(range ? " VALUES LESS THAN (" : " VALUES IN (");
      separated(definition.values, [&](const auto &tuple) {
        if (tuple.size() != width) fail("partition bound width differs from its key", DiagnosticCode::InvalidQueryShape);
        if (list && width > 1) put("(");
        separated(tuple, [&](const auto &value) {
          if (value.maximum && range && !value.expression) put("MAXVALUE");
          else if (!value.maximum && value.expression)
            expr(q, value.expression, list && width == 1 ? ExpressionRoot::MySqlListBound : ExpressionRoot::Default);
          else fail("invalid partition bound value", DiagnosticCode::InvalidQueryShape);
        });
        if (list && width > 1) put(")");
      });
      put(")");
    }
    putStorage(definition);
    if (!definition.subpartitions.empty()) {
      if (!allowSubpartitions)
        fail("subpartition definitions require SUBPARTITION BY", DiagnosticCode::InvalidQueryShape);
      put(" (");
      separated(definition.subpartitions, [&](const auto &sub) {
        tick();
        put("SUBPARTITION ");
        identifier(sub.name);
        putStorage(sub);
      });
      put(")");
    }
  });
  put(")");
}
void Printer::sqlServerPermission(const ModelStatement &q) {
  if (!mssql() || program.sourceDialect != dialect || program.sourceExtension != SqlExtension::None)
    fail("SQL Server permission changes require the native authorization hierarchy");
  const auto &command = *q.sqlServerPermission;
  if (command.permissions.empty() || command.principals.empty())
    fail("missing SQL Server permissions or principals", DiagnosticCode::InvalidQueryShape);
  const bool revoke = q.kind == StatementKind::Revoke;
  if (revoke) put(command.grantOptionFor ? "REVOKE GRANT OPTION FOR " : "REVOKE ");
  else put(q.kind == StatementKind::Grant ? "GRANT " : "DENY ");
  const auto writeColumns = [&](const auto &columns) {
    if (columns.empty()) return;
    put(" (");
    separated(columns, [&](const auto &column) { identifier(column); });
    put(")");
  };
  separated(command.permissions, [&](const auto &permission) {
    if (!sqlServerPermissionPhrase(permission.name))
      fail("invalid SQL Server permission name", DiagnosticCode::InvalidQueryShape);
    put(permission.name);
    if (permission.privilegesSpelling) put(" PRIVILEGES");
    writeColumns(permission.columns);
  });
  if (!command.target.empty()) {
    put(" ON ");
    if (command.explicitSecurable) {
      const auto scope = sqlServerSecurableName(command.securable);
      if (scope.empty()) fail("invalid SQL Server securable kind", DiagnosticCode::InvalidQueryShape);
      put(scope);
      put("::");
    }
    name(command.target);
    writeColumns(command.targetColumns);
  }
  put(revoke && !command.revokeTo ? " FROM " : " TO ");
  separated(command.principals, [&](const auto &principal) {
    switch (principal.kind) {
    case SqlServerPrincipalKind::Named:
      if (!principal.name) fail("missing SQL Server principal name", DiagnosticCode::InvalidQueryShape);
      identifier(*principal.name);
      break;
    case SqlServerPrincipalKind::Public: put("PUBLIC"); break;
    case SqlServerPrincipalKind::Null: put("NULL"); break;
    }
  });
  if (command.grantOption) put(" WITH GRANT OPTION");
  if (command.cascade) put(" CASCADE");
  if (command.asPrincipal) {
    put(" AS ");
    identifier(*command.asPrincipal);
  }
}
void Printer::postgresPartitionBounds(const ModelStatement &q, const PgPartitionBounds &bounds) {
  using Kind = PgPartitionBoundKind;
  if (bounds.kind == Kind::Default) {
    put(" DEFAULT");
    return;
  }
  put(" FOR VALUES ");
  if (bounds.kind == Kind::Hash) {
    put("WITH (MODULUS ");
    put(std::to_string(bounds.modulus));
    put(", REMAINDER ");
    put(std::to_string(bounds.remainder));
    put(")");
    return;
  }
  const auto values = [&](const auto &list) {
    put("(");
    separated(list, [&](const auto &datum) {
      if (datum.kind == PgPartitionDatumKind::Minimum) put("MINVALUE");
      else if (datum.kind == PgPartitionDatumKind::Maximum) put("MAXVALUE");
      else expr(q, datum.expression, ExpressionRoot::Delimited);
    });
    put(")");
  };
  if (bounds.kind == Kind::List) {
    put("IN ");
    values(bounds.lower);
    return;
  }
  put("FROM ");
  values(bounds.lower);
  put(" TO ");
  values(bounds.upper);
}
void Printer::postgresReindex(const ModelStatement &q) {
  if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) || !q.postgresReindex)
    fail("REINDEX requires PostgreSQL index-storage and locking semantics");
  const auto &command = *q.postgresReindex;
  put("REINDEX");
  bool opened = false;
  const auto option = [&](std::string_view spelling) {
    put(opened ? ", " : " (");
    opened = true;
    put(spelling);
  };
  if (command.verbose) {
    option("VERBOSE");
    if (!*command.verbose) put(" OFF");
  }
  if (command.concurrently) {
    option("CONCURRENTLY");
    if (!*command.concurrently) put(" OFF");
  }
  if (command.tablespace) {
    option("TABLESPACE ");
    identifier(*command.tablespace);
  }
  if (opened) put(")");
  put(" ");
  put(pgReindexTargetName(command.target));
  if (command.concurrentlyKeyword) put(" CONCURRENTLY");
  if (!command.name.empty()) {
    put(" ");
    name(command.name);
  }
}
void Printer::postgresPublication(const ModelStatement &q) {
  using Action = PgPublicationAction;
  using Kind = PgPublicationMemberKind;
  if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) || !q.postgresPublication)
    fail("publication SQL requires native PostgreSQL logical replication");
  const auto &command = *q.postgresPublication;
  if (command.names.empty()) fail("publication statement has no name");
  const auto action = command.action;
  const bool create = action == Action::Create, drop = action == Action::Drop;
  put(create ? "CREATE PUBLICATION " : drop ? "DROP PUBLICATION " : "ALTER PUBLICATION ");
  if (command.ifExists) put("IF EXISTS ");
  separated(command.names, [&](const auto &value) { identifier(value); });
  if (drop) {
    if (command.dropBehavior == DropBehavior::Cascade) put(" CASCADE");
    else if (command.dropBehavior == DropBehavior::Restrict) put(" RESTRICT");
    return;
  }
  const auto members = [&](const auto &list) {
    std::optional<bool> tables;
    for (const auto &member : list) {
      const bool isTable = member.kind == Kind::Table;
      if (tables) put(", ");
      if (!tables || *tables != isTable) put(isTable ? "TABLE " : "TABLES IN SCHEMA ");
      tables = isTable;
      if (member.kind == Kind::CurrentSchema) put("CURRENT_SCHEMA");
      else {
        if (member.inheritance == TableInheritance::Only) put("ONLY ");
        name(member.name);
        if (member.inheritance == TableInheritance::IncludeDescendants) put("*");
        if (!member.columns.empty()) {
          put(" (");
          separated(member.columns, [&](const auto &column) { identifier(column); });
          put(")");
        }
        if (member.filter) {
          put(" WHERE (");
          expr(program.at(member.filter->scope - 1), member.filter->expression, ExpressionRoot::Delimited);
          put(")");
        }
      }
    }
  };
  if (action == Action::Owner) {
    put(" OWNER TO ");
    if (!command.owner) fail("publication owner is missing");
    if (command.owner->name) identifier(*command.owner->name);
    else put(postgresRoleReferenceName(command.owner->kind));
  } else if (action == Action::Rename) {
    if (!command.rename) fail("publication replacement name is missing");
    put(" RENAME TO ");
    identifier(*command.rename);
  } else if (!command.members.empty() || command.allTables || command.allSequences) {
    put(" ");
    put(create ? "FOR" : pgPublicationActionName(action));
    put(" ");
    if (command.allTables) {
      put("ALL TABLES");
      if (!command.exclusions.empty()) {
        put(" EXCEPT (");
        members(command.exclusions);
        put(")");
      }
    }
    if (command.allSequences) put(command.allTables ? ", ALL SEQUENCES" : "ALL SEQUENCES");
    if (!command.members.empty()) members(command.members);
  }
  if (command.options) {
    put(create ? " WITH (" : " SET (");
    const auto &options = *command.options;
    bool hasOption = false;
    const auto option = [&](std::string_view name) {
      if (hasOption) put(", ");
      put(name);
      put(" = ");
      hasOption = true;
    };
    if (options.publish) {
      option("publish");
      literal(pgPublicationOperationsText(*options.publish));
    }
    if (options.viaPartitionRoot) {
      option("publish_via_partition_root");
      put(*options.viaPartitionRoot ? "TRUE" : "FALSE");
    }
    if (options.generatedColumns) {
      option("publish_generated_columns");
      literal(*options.generatedColumns == PgPublicationGeneratedColumns::Stored ? "stored" : "none");
    }
    put(")");
  }
}
void Printer::postgresSubscription(const ModelStatement &q) {
  using Action = PgSubscriptionAction;
  if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) || !q.postgresSubscription)
    fail("subscription SQL requires native PostgreSQL logical replication");
  const auto &command = *q.postgresSubscription;
  const auto action = command.action;
  put(action == Action::Create ? "CREATE SUBSCRIPTION " : action == Action::Drop ? "DROP SUBSCRIPTION " : "ALTER SUBSCRIPTION ");
  if (command.ifExists) put("IF EXISTS ");
  identifier(command.name);
  if (action == Action::Drop) {
    if (command.dropBehavior == DropBehavior::Cascade) put(" CASCADE");
    else if (command.dropBehavior == DropBehavior::Restrict) put(" RESTRICT");
    return;
  }
  if (action != Action::Create && action != Action::Connection && action != Action::Server) {
    put(" ");
    put(pgSubscriptionActionName(action));
  }
  if (command.connection) {
    put(" CONNECTION ");
    literal(*command.connection);
  } else if (command.server) {
    put(" SERVER ");
    identifier(*command.server);
  }
  if (!command.publications.empty()) {
    put(action == Action::Create ? " PUBLICATION " : " ");
    separated(command.publications, [&](const auto &publication) { identifier(publication); });
  }
  if (action == Action::Skip) {
    put(" (lsn = ");
    if (command.skipLsn) literal(pgWalPositionText(*command.skipLsn));
    else put("NONE");
    put(")");
  }
  if (action == Action::Owner) {
    if (!command.owner) fail("subscription owner is missing");
    put(" ");
    if (command.owner->name) identifier(*command.owner->name);
    else put(postgresRoleReferenceName(command.owner->kind));
  }
  if (action == Action::Rename) {
    if (!command.rename) fail("subscription replacement name is missing");
    put(" ");
    identifier(*command.rename);
  }
  if (!command.settings.empty()) {
    put(action == Action::SetOptions ? " (" : " WITH (");
    separated(command.settings, [&](const auto &option) {
      put(pgSubscriptionOptionName(option.option));
      put(" = ");
      if (const auto *boolean = std::get_if<bool>(&option.value)) put(*boolean ? "TRUE" : "FALSE");
      else if (const auto *integer = std::get_if<std::int32_t>(&option.value)) put(std::to_string(*integer));
      else if (const auto *duration = std::get_if<PgSubscriptionDuration>(&option.value)) literal(duration->setting);
      else literal(std::get<std::string>(option.value));
    });
    put(")");
  }
}
void Printer::postgresRepack(const ModelStatement &q) {
  if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) || !q.postgresRepack)
    fail("REPACK requires PostgreSQL storage and locking semantics");
  const auto &command = *q.postgresRepack;
  put("REPACK");
  bool opened = false;
  const auto option = [&](PgRepackOption kind, const std::optional<bool> &enabled) {
    if (!enabled) return;
    put(opened ? ", " : " (");
    opened = true;
    put(pgRepackOptionName(kind));
    if (!*enabled) put(" OFF");
  };
  option(PgRepackOption::Verbose, command.settings.verbose);
  option(PgRepackOption::Analyze, command.settings.analyze);
  option(PgRepackOption::Concurrently, command.settings.concurrently);
  if (opened) put(")");
  if (!command.table.empty()) {
    put(" ");
    name(command.table);
    if (!command.columns.empty()) {
      put(" (");
      separated(command.columns, [&](const auto &column) { identifier(column); });
      put(")");
    }
  }
  if (command.usingIndex) {
    put(" USING INDEX");
    if (command.index) {
      put(" ");
      identifier(*command.index);
    }
  }
}
void Printer::postgresWalWait(const ModelStatement &q) {
  if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) || !q.postgresWalWait)
    fail("WAIT FOR LSN requires the native PostgreSQL WAL protocol");
  const auto &command = *q.postgresWalWait;
  put("WAIT FOR LSN ");
  literal(pgWalPositionText(command.lsn));
  bool opened = false;
  const auto option = [&](std::string_view keyword) {
    put(opened ? ", " : " WITH (");
    opened = true;
    put(keyword);
  };
  if (command.mode) {
    option("MODE ");
    literal(std::string(pgWalWaitModeName(*command.mode)));
  }
  if (command.timeoutMilliseconds) {
    option("TIMEOUT ");
    literal(std::to_string(*command.timeoutMilliseconds));
  }
  if (command.noThrow) {
    option("NO_THROW");
    if (!*command.noThrow) put(" OFF");
  }
  if (opened) put(")");
}
void Printer::mySqlPrivilege(const ModelStatement &q) {
  if (dialect != Dialect::MySQL || program.sourceDialect != dialect ||
      program.sourceExtension != SqlExtension::None)
    fail("MySQL privileges require native account, grant and authorization semantics");
  const auto &grant = *q.mySqlPrivilege;
  if (grant.grantees.empty()) fail("missing MySQL grantees", DiagnosticCode::InvalidQueryShape);
  const bool revoke = q.kind == StatementKind::Revoke;
  put(revoke ? "REVOKE " : "GRANT ");
  if (grant.ifExists) put("IF EXISTS ");
  switch (grant.form) {
  case MySqlPrivilegeForm::Objects:
    if (grant.items.empty()) fail("missing MySQL privileges", DiagnosticCode::InvalidQueryShape);
    separated(grant.items, [&](const auto &item) {
      if (!mySqlPrivilegeName(item.privilege)) fail("invalid MySQL privilege name", DiagnosticCode::InvalidQueryShape);
      put(item.privilege);
      if (item.privilege == "ALL") put(" PRIVILEGES");
      if (!item.columns.empty()) {
        put(" (");
        separated(item.columns, [&](const auto &column) { identifier(column); });
        put(")");
      }
    });
    put(" ON ");
    switch (grant.scope) {
    case MySqlPrivilegeScope::CurrentDatabase: put("*"); break;
    case MySqlPrivilegeScope::Global: put("*.*"); break;
    case MySqlPrivilegeScope::Database: name(grant.target); put(".*"); break;
    case MySqlPrivilegeScope::Table: name(grant.target); break;
    case MySqlPrivilegeScope::Function: put("FUNCTION "); name(grant.target); break;
    case MySqlPrivilegeScope::Procedure: put("PROCEDURE "); name(grant.target); break;
    }
    break;
  case MySqlPrivilegeForm::Roles:
    if (grant.roles.empty()) fail("missing MySQL role list", DiagnosticCode::InvalidQueryShape);
    mySqlAccounts(grant.roles);
    break;
  case MySqlPrivilegeForm::Proxy:
    if (!grant.proxyTarget) fail("missing MySQL proxy target", DiagnosticCode::InvalidQueryShape);
    put("PROXY ON ");
    mySqlAccount(*grant.proxyTarget);
    break;
  case MySqlPrivilegeForm::RevokeAll:
    put("ALL PRIVILEGES, GRANT OPTION");
    break;
  }
  put(revoke ? " FROM " : " TO ");
  mySqlAccounts(grant.grantees);
  if (grant.grantOption) put(" WITH GRANT OPTION");
  if (grant.adminOption) put(" WITH ADMIN OPTION");
  if (grant.grantor) {
    put(" AS ");
    mySqlAccount(*grant.grantor);
    if (grant.grantorRoleMode) {
      put(" WITH ROLE ");
      mySqlRoleSelection(*grant.grantorRoleMode, grant.grantorRoles);
    }
  }
  if (grant.ignoreUnknownUser) put(" IGNORE UNKNOWN USER");
}
void Printer::oraclePrivilege(const ModelStatement &q) {
  if (!oracle() || program.sourceDialect != dialect || program.sourceExtension != SqlExtension::None || !q.oraclePrivilege)
    fail("Oracle privileges require native scope, ownership and delegation semantics");
  const auto &grant = *q.oraclePrivilege;
  const bool revoke = q.kind == StatementKind::Revoke;
  if (grant.items.empty() || grant.grantees.empty()) fail("missing Oracle privileges or grantees", DiagnosticCode::InvalidQueryShape);
  put(revoke ? "REVOKE " : "GRANT ");
  separated(grant.items, [&](const auto &item) {
    if (item.role) identifier(*item.role);
    else {
      if (!oraclePrivilegeKeyword(item.keyword, grant.targetKind)) fail("invalid Oracle privilege name", DiagnosticCode::InvalidQueryShape);
      put(item.keyword);
      if (item.keyword == "ALL") put(" PRIVILEGES");
    }
    if (!item.columns.empty()) {
      if (revoke) fail("Oracle revokes require the object privilege", DiagnosticCode::InvalidQueryShape);
      put(" (");
      separated(item.columns, [&](const auto &column) { identifier(column); });
      put(")");
    }
  });
  if (grant.targetKind) {
    put(" ON ");
    if (const auto target = oraclePrivilegeTargetName(*grant.targetKind); !target.empty()) {
      put(target);
      put(" ");
    }
    name(grant.target);
  }
  put(revoke ? " FROM " : " TO ");
  separated(grant.grantees, [&](const auto &grantee) {
    if (grantee.name) identifier(*grantee.name);
    else put("PUBLIC");
  });
  if (grant.hierarchy) put(" WITH HIERARCHY OPTION");
  if (const auto option = oraclePrivilegeDelegationName(grant.delegation); !option.empty()) {
    put(" WITH ");
    put(option);
    put(" OPTION");
  }
  if (grant.cascadeConstraints) put(" CASCADE CONSTRAINTS");
  if (grant.force) put(" FORCE");
  if (grant.container == OraclePrivilegeContainer::Current) put(" CONTAINER = CURRENT");
  else if (grant.container == OraclePrivilegeContainer::All) put(" CONTAINER = ALL");
}
void Printer::postgresRoutineIdentity(const BasicRoutineIdentity<std::string, std::vector<std::string>> &signature) {
  if (!pg()) fail("target cannot express PostgreSQL routine signatures");
  put("(");
  separated(signature.arguments, [&](const auto &argument) {
    switch (argument.mode) {
    case RoutineIdentityMode::Implicit: break;
    case RoutineIdentityMode::In: put("IN "); break;
    case RoutineIdentityMode::Out: put("OUT "); break;
    case RoutineIdentityMode::InOut: put("INOUT "); break;
    case RoutineIdentityMode::Variadic: put("VARIADIC "); break;
    }
    if (argument.name) {
      identifier(*argument.name);
      put(" ");
    }
    if (argument.type.anchor == TypeAnchor::Type) {
      name(argument.type.name);
      put("%TYPE");
    } else {
      type(argument.type);
    }
  });
  put(")");
}
void Printer::postgresSearchPathSetting(const PgSearchPath &setting) {
  if (setting.action == PgSearchPathAction::Show) put("SHOW search_path");
  else if (setting.action == PgSearchPathAction::Reset) put("RESET search_path");
  else {
    put(setting.action == PgSearchPathAction::SetLocal ? "SET LOCAL search_path TO " : "SET search_path TO ");
    if (setting.useDefault) put("DEFAULT");
    else if (setting.schemas.empty()) put("NULL");
    else separated(setting.schemas, [&](const auto &entry) {
      if (!entry.numeric) literal(entry.name);
      else if (signedNumeric(entry.name)) put(entry.name);
      else fail("invalid numeric search_path value", DiagnosticCode::InvalidQueryShape);
    });
  }
}

void Printer::postgresParameterSetting(const PgRuntimeSetting &setting) {
  if (setting.redshiftAssignment && targetExtension != SqlExtension::Redshift)
    fail("Redshift SUPER configuration requires the source dialect");

  const bool set = setting.action == PgSettingAction::Set || setting.action == PgSettingAction::SetLocal;
  const bool zone = setting.form == PgSettingForm::TimeZone;
  if (const auto &system = setting.system) {
    if (program.sourceExtension != targetExtension || !usesCoreSqlGrammar(targetExtension))
      fail("ALTER SYSTEM requires the same PostgreSQL product and configuration scope");
    if (zone || (setting.action != PgSettingAction::Set && setting.action != PgSettingAction::Reset))
      fail("ALTER SYSTEM requires a persistent SET or RESET", DiagnosticCode::InvalidQueryShape);
    if ((system->cluster || system->reload || system->force) &&
        !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::PolarDbAlterSystemOptions))
      fail("ALTER SYSTEM options require PolarDB PostgreSQL");
    put("ALTER SYSTEM ");
    if (system->cluster) put("FOR CLUSTER ");
    if (system->reload) put("RELOAD ");
    if (system->force) put("FORCE ");
  }
  if (setting.action == PgSettingAction::Show) put("SHOW ");
  else if (setting.action == PgSettingAction::Reset) put("RESET ");
  else put(setting.action == PgSettingAction::SetLocal ? "SET LOCAL " : "SET ");
  if (setting.form == PgSettingForm::All) {
    if (set) fail("invalid PostgreSQL ALL assignment", DiagnosticCode::InvalidQueryShape);
    put("ALL");
    return;
  }
  if (zone) put("TIME ZONE");
  else {
    if (setting.parameter.empty()) fail("missing PostgreSQL parameter name", DiagnosticCode::InvalidQueryShape);
    name(setting.parameter);
  }
  if (!set) return;
  put(zone ? " " : " TO ");
  if (setting.values.empty() || (zone && setting.values.size() != 1))
    fail("invalid PostgreSQL parameter value count", DiagnosticCode::InvalidQueryShape);
  separated(setting.values, [&](const PgSettingValue &value) {
    switch (value.kind) {
    case PgSettingValueKind::Text:
      literal(value.value);
      break;
    case PgSettingValueKind::Number:
      if (!signedNumeric(value.value)) fail("invalid PostgreSQL setting number", DiagnosticCode::InvalidQueryShape);
      put(value.value);
      break;
    case PgSettingValueKind::Default:
    case PgSettingValueKind::EmptyList:
      if (setting.values.size() != 1 || (zone && value.kind == PgSettingValueKind::EmptyList))
        fail("invalid PostgreSQL default or empty-list setting", DiagnosticCode::InvalidQueryShape);
      put(value.kind == PgSettingValueKind::Default ? "DEFAULT" : "NULL");
      break;
    case PgSettingValueKind::Interval:
      if (!zone) fail("interval setting requires SET TIME ZONE", DiagnosticCode::InvalidQueryShape);
      put("INTERVAL");
      if (value.intervalPrecision) {
        if (*value.intervalPrecision < 0 || value.intervalFields != PgSettingIntervalFields::Unspecified)
          fail("invalid PostgreSQL time zone interval precision", DiagnosticCode::InvalidQueryShape);
        put("(" + std::to_string(*value.intervalPrecision) + ")");
      }
      put(" ");
      literal(value.value);
      if (value.intervalFields == PgSettingIntervalFields::Hour) put(" HOUR");
      else if (value.intervalFields == PgSettingIntervalFields::HourToMinute) put(" HOUR TO MINUTE");
      break;
    }
  });
}

void Printer::postgresEventTrigger(const ModelStatement &query) {
  if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) ||
      !query.postgresEventTrigger)
    fail("event triggers require PostgreSQL event and function semantics");
  using Action = PgEventTriggerAction;
  const auto &trigger = *query.postgresEventTrigger;
  const auto action = trigger.action;
  put(action == Action::Create ? "CREATE " : action == Action::Drop ? "DROP " :
      action == Action::Comment ? "COMMENT ON " : "ALTER ");
  put("EVENT TRIGGER ");
  if (trigger.guarded) put("IF EXISTS ");
  identifier(trigger.name);
  switch (action) {
  case Action::Create:
    put(" ON ");
    put(postgresEventTriggerEventName(trigger.event));
    if (!trigger.tags.empty()) {
      put(" WHEN TAG IN (");
      separated(trigger.tags, [&](const auto &tag) { literal(tag); });
      put(")");
    }
    put(trigger.executeProcedure ? " EXECUTE PROCEDURE " : " EXECUTE FUNCTION ");
    name(trigger.function);
    put("()");
    break;
  case Action::FireMode:
    switch (trigger.fireMode) {
    case PgTableFireMode::Origin: put(" ENABLE"); break;
    case PgTableFireMode::Disabled: put(" DISABLE"); break;
    case PgTableFireMode::Replica: put(" ENABLE REPLICA"); break;
    case PgTableFireMode::Always: put(" ENABLE ALWAYS"); break;
    }
    break;
  case Action::Rename:
    if (!trigger.rename) fail("missing event trigger rename destination", DiagnosticCode::InvalidQueryShape);
    put(" RENAME TO ");
    identifier(*trigger.rename);
    break;
  case Action::Owner:
    if (!trigger.owner) fail("missing event trigger owner", DiagnosticCode::InvalidQueryShape);
    put(" OWNER TO ");
    if (trigger.owner->name) identifier(*trigger.owner->name);
    else if (const auto role = postgresRoleReferenceName(trigger.owner->kind); !role.empty()) put(role);
    else fail("unknown event trigger owner", DiagnosticCode::InvalidQueryShape);
    break;
  case Action::Comment:
    put(" IS ");
    if (trigger.comment) literal(*trigger.comment);
    else put("NULL");
    break;
  case Action::Drop:
    if (trigger.dropBehavior == DropBehavior::Cascade) put(" CASCADE");
    else if (trigger.dropBehavior == DropBehavior::Restrict) put(" RESTRICT");
    break;
  }
}

void Printer::postgresForeignOptions(const std::vector<PgForeignOption> &options, bool leadingSpace) {
  if (options.empty()) return;
  if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension))
    fail("foreign-data options require the native wrapper validator");
  put(leadingSpace ? " OPTIONS (" : "OPTIONS (");
  separated(options, [&](const auto &option) {
    using Action = PgForeignOptionAction;
    switch (option.action) {
    case Action::Implicit: break;
    case Action::Add: put("ADD "); break;
    case Action::Set: put("SET "); break;
    case Action::Drop: put("DROP "); break;
    }
    identifier(option.name);
    if (option.value) {
      put(" ");
      literal(*option.value);
    }
  });
  put(")");
}

void Printer::postgresForeignData(const ModelStatement &q) {
  if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) || !q.postgresForeignData)
    fail("foreign-data commands require PostgreSQL wrapper and connection semantics");
  using Action = PgForeignDataAction;
  using Object = PgForeignDataObject;
  using Filter = PgForeignTableFilter;
  const auto &command = *q.postgresForeignData;
  const auto id = [&](const auto &value) {
    if (!value) fail("missing PostgreSQL foreign-data identifier", DiagnosticCode::InvalidQueryShape);
    identifier(*value);
  };
  const auto principal = [&](const auto &role) {
    if (!role) fail("missing foreign-data role", DiagnosticCode::InvalidQueryShape);
    if (role->kind == PgRoleReferenceKind::Named) id(role->name);
    else if (const auto spelling = postgresRoleReferenceName(role->kind); !spelling.empty()) put(spelling);
    else fail("unknown foreign-data role", DiagnosticCode::InvalidQueryShape);
  };
  if (command.action == Action::Import) {
    put("IMPORT FOREIGN SCHEMA ");
    id(command.name);
    if (command.filter != Filter::All) {
      put(command.filter == Filter::Limit ? " LIMIT TO (" : " EXCEPT (");
      separated(command.tables, [&](const auto &entry) { identifier(entry); });
      put(")");
    }
    put(" FROM SERVER ");
    id(command.server);
    put(" INTO ");
    id(command.namespaceTarget);
    postgresForeignOptions(command.options);
    return;
  }
  const bool creating = command.action == Action::Create;
  const bool dropping = command.action == Action::Drop;
  put(creating ? "CREATE " : dropping ? "DROP " : "ALTER ");
  switch (command.object) {
  case Object::Wrapper: put("FOREIGN DATA WRAPPER "); break;
  case Object::Server: put("SERVER "); break;
  case Object::UserMapping: put("USER MAPPING "); break;
  case Object::Schema: fail("invalid foreign-data command", DiagnosticCode::InvalidQueryShape);
  }
  if (command.guarded) put(creating ? "IF NOT EXISTS " : "IF EXISTS ");
  if (command.object == Object::UserMapping) {
    put("FOR ");
    principal(command.principal);
    put(" SERVER ");
    id(command.server);
  } else {
    id(command.name);
  }
  if (dropping) {
    if (command.dropBehavior == DropBehavior::Cascade) put(" CASCADE");
    else if (command.dropBehavior == DropBehavior::Restrict) put(" RESTRICT");
    return;
  }
  if (command.owner) {
    put(" OWNER TO ");
    principal(command.owner);
    return;
  }
  if (command.rename) {
    put(" RENAME TO ");
    id(command.rename);
    return;
  }
  if (command.serverType) {
    put(" TYPE ");
    literal(*command.serverType);
  }
  if (command.setVersion) {
    put(" VERSION ");
    if (command.serverVersion) literal(*command.serverVersion);
    else put("NULL");
  }
  if (command.wrapper) {
    put(" FOREIGN DATA WRAPPER ");
    id(command.wrapper);
  }
  const auto callback = [&](std::string_view kind, const auto &function) {
    if (!function) return;
    put(function->empty() ? " NO " : " ");
    put(kind);
    if (!function->empty()) {
      put(" ");
      name(*function);
    }
  };
  callback("HANDLER", command.handler);
  callback("VALIDATOR", command.validator);
  callback("CONNECTION", command.connection);
  postgresForeignOptions(command.options);
}

void Printer::postgresRole(const ModelStatement &q) {
  if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) || !q.postgresRole)
    fail("role administration requires PostgreSQL cluster role and authentication semantics");
  using Action = PgRoleAction;
  const auto &role = *q.postgresRole;
  const auto principal = [&](const ModelPgRole::Reference &ref) {
    if (ref.kind == PgRoleReferenceKind::Named && ref.name) identifier(*ref.name);
    else if (const auto spelling = postgresRoleReferenceName(ref.kind); !spelling.empty()) put(spelling);
    else fail("missing PostgreSQL role name", DiagnosticCode::InvalidQueryShape);
  };
  put(role.action == Action::Create ? "CREATE " : role.action == Action::Drop ? "DROP " : "ALTER ");
  switch (role.spelling) {
  case PgRoleSpelling::Role: put("ROLE "); break;
  case PgRoleSpelling::User: put("USER "); break;
  case PgRoleSpelling::Group: put("GROUP "); break;
  }
  if (role.ifExists) put("IF EXISTS ");
  if (role.all) put("ALL");
  else if (!role.targets.empty()) separated(role.targets, principal);
  else fail("missing PostgreSQL role target", DiagnosticCode::InvalidQueryShape);
  switch (role.action) {
  case Action::Drop:
    return;
  case Action::Rename:
    if (!role.newName) fail("missing PostgreSQL role rename destination", DiagnosticCode::InvalidQueryShape);
    put(" RENAME TO ");
    identifier(*role.newName);
    return;
  case Action::AddMembers:
  case Action::DropMembers:
    put(role.action == Action::AddMembers ? " ADD USER " : " DROP USER ");
    separated(role.members, principal);
    return;
  case Action::Configure:
    if (!role.setting) fail("missing PostgreSQL role configuration", DiagnosticCode::InvalidQueryShape);
    if (role.database) {
      put(" IN DATABASE ");
      identifier(*role.database);
    }
    put(" ");
    postgresPersistedSetting(*role.setting);
    return;
  case Action::Create:
  case Action::Alter:
    break;
  }
  for (const auto &[kind, enabled] : role.flags) {
    const auto spelling = std::find_if(postgresRoleFlags.begin(), postgresRoleFlags.end(),
        [&](const auto &flag) { return flag.kind == kind; });
    if (spelling == postgresRoleFlags.end()) fail("invalid PostgreSQL role attribute", DiagnosticCode::InvalidQueryShape);
    put(" ");
    put(enabled ? spelling->enabled : spelling->disabled);
  }
  if (role.connectionLimit) put(" CONNECTION LIMIT " + std::to_string(*role.connectionLimit));
  if (role.password) {
    put(role.password->encrypted ? " ENCRYPTED PASSWORD " : " PASSWORD ");
    if (role.password->value) literal(*role.password->value);
    else put("NULL");
  }
  if (role.validUntil) {
    put(" VALID UNTIL ");
    literal(*role.validUntil);
  }
  if (role.sysid) put(" SYSID " + std::to_string(*role.sysid));
  for (const auto &membership : role.membership) {
    switch (membership.kind) {
    case PgRoleMembership::InRole: put(" IN ROLE "); break;
    case PgRoleMembership::Members: put(" ROLE "); break;
    case PgRoleMembership::Administrators: put(" ADMIN "); break;
    }
    separated(membership.roles, principal);
  }
}

void Printer::postgresPrivilege(const ModelStatement &q) {
  if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) || !q.postgresPrivilege)
    fail("PostgreSQL privileges require native roles, ownership and grant semantics");
  const auto &change = *q.postgresPrivilege;
  const bool revoke = q.kind == StatementKind::Revoke;
  const auto principal = [&](const auto &role) {
    if (role.kind == PgRoleReferenceKind::Named && role.name) identifier(*role.name);
    else if (const auto keyword = postgresRoleReferenceName(role.kind); !keyword.empty()) put(keyword);
    else fail("missing PostgreSQL role name", DiagnosticCode::InvalidQueryShape);
  };
  put(revoke ? "REVOKE " : "GRANT ");
  if (change.revokeOption) {
    if (!revoke) fail("only REVOKE accepts OPTION FOR", DiagnosticCode::InvalidQueryShape);
    put(postgresPrivilegeOptionName(*change.revokeOption));
    put(" OPTION FOR ");
  }
  if (change.objectKind) {
    if (change.privileges.empty() || change.objects.empty()) fail("missing PostgreSQL privilege or target", DiagnosticCode::InvalidQueryShape);
    separated(change.privileges, [&](const auto &privilege) {
      put(postgresPrivilegeName(privilege.kind));
      if (privilege.kind == PgPrivilege::All) put(" PRIVILEGES");
      if (!privilege.columns.empty()) {
        put(" (");
        separated(privilege.columns, [&](const auto &column) { identifier(column); });
        put(")");
      }
    });
    put(change.allInSchema ? " ON ALL " : " ON ");
    const auto targetKind = postgresPrivilegeObjectName(*change.objectKind, change.allInSchema);
    if (targetKind.empty()) fail("invalid PostgreSQL privilege object", DiagnosticCode::InvalidQueryShape);
    put(targetKind);
    put(change.allInSchema ? " IN SCHEMA " : " ");
    separated(change.objects, [&](const auto &target) {
      if (target.oid) put(std::to_string(*target.oid));
      else name(target.name);
      if (target.signature) postgresRoutineIdentity(*target.signature);
    });
  } else {
    if (change.roles.empty()) fail("missing membership role", DiagnosticCode::InvalidQueryShape);
    separated(change.roles, [&](const auto &role) { identifier(role); });
  }
  put(revoke ? " FROM " : " TO ");
  if (change.grantees.empty()) fail("missing PostgreSQL grantee", DiagnosticCode::InvalidQueryShape);
  separated(change.grantees, principal);
  if (!change.options.empty()) {
    put(" WITH ");
    separated(change.options, [&](const auto &option) {
      put(postgresPrivilegeOptionName(option.first));
      put(option.second ? " OPTION" : " FALSE");
    });
  }
  if (change.grantor) {
    put(" GRANTED BY ");
    principal(*change.grantor);
  }
  if (change.behavior == DropBehavior::Cascade) put(" CASCADE");
  else if (change.behavior == DropBehavior::Restrict) put(" RESTRICT");
}
void Printer::postgresPersistedSetting(const PgRoleSetting &setting) {
  if (const auto *parameter = std::get_if<PgRuntimeSetting>(&setting)) postgresParameterSetting(*parameter);
  else if (const auto *path = std::get_if<PgSearchPath>(&setting)) postgresSearchPathSetting(*path);
  else {
    put("SET ");
    name(std::get<PgRoleSettingFromCurrent>(setting).parameter);
    put(" FROM CURRENT");
  }
}

void Printer::postgresNamespace(const ModelStatement &statement, const ModelDdl &ddl) {
  const auto &ns = *ddl.postgresNamespace;
  const bool openGauss = targetExtension == SqlExtension::OpenGauss && ddl.object == ObjectKind::Database;
  const bool core = usesCoreSqlGrammar(program.sourceExtension) && usesCoreSqlGrammar(targetExtension);
  if (!pg() || program.sourceDialect != dialect || (!core && !(openGauss && program.sourceExtension == targetExtension)))
    fail("PostgreSQL database and schema options require their native target");
  const auto object = ddl.object == ObjectKind::Schema ? "SCHEMA" : "DATABASE";
  const auto role = [&](const BasicPgRoleReference<std::string> &owner) {
    if (owner.name) identifier(*owner.name);
    else put(postgresRoleReferenceName(owner.kind));
  };
  const auto emitOptions = [&] {
    for (const auto &option : ns.options) {
      put(" ");
      put(postgresDatabaseOption(option.kind).name);
      put(" ");
      std::visit([&](const auto &value) {
        using Value = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<Value, std::monostate>) put("DEFAULT");
        else if constexpr (std::is_same_v<Value, PgDatabaseNameValue<std::string>>) identifier(value.name);
        else if constexpr (std::is_same_v<Value, std::string>) literal(value);
        else if constexpr (std::is_same_v<Value, bool>) put(value ? "TRUE" : "FALSE");
        else if constexpr (std::is_same_v<Value, OpenGaussMode>) literal(std::string(openGaussModeName(value)));
        else put(std::to_string(value));
      }, option.value);
    }
  };
  if (statement.kind == StatementKind::Create) {
    put("CREATE ");
    put(object);
    if (ddl.ifNotExists) put(" IF NOT EXISTS");
    if (!ns.inferredSchemaName) {
      put(" ");
      name(ddl.name);
    }
    if (ns.owner) {
      put(" AUTHORIZATION ");
      role(*ns.owner);
    }
    emitOptions();
    for (const auto child : ns.elements) {
      put("\n  ");
      this->statement(child);
    }
    return;
  }
  if (statement.kind == StatementKind::Drop) {
    put(ddl.ifExists ? "DROP DATABASE IF EXISTS " : "DROP DATABASE ");
    name(ddl.name);
    put(" WITH (FORCE)");
    return;
  }
  put("ALTER ");
  put(object);
  put(" ");
  name(ddl.name);
  using Action = PgNamespaceAction;
  switch (ns.action) {
  case Action::Options: emitOptions(); break;
  case Action::Rename:
    if (!ns.newName) fail("missing PostgreSQL rename destination", DiagnosticCode::InvalidQueryShape);
    put(" RENAME TO ");
    identifier(*ns.newName);
    break;
  case Action::Owner:
    if (!ns.owner) fail("missing PostgreSQL object owner", DiagnosticCode::InvalidQueryShape);
    put(" OWNER TO ");
    role(*ns.owner);
    break;
  case Action::Tablespace:
    if (!ns.tablespace) fail("missing PostgreSQL tablespace", DiagnosticCode::InvalidQueryShape);
    put(" SET TABLESPACE ");
    identifier(*ns.tablespace);
    break;
  case Action::RefreshCollation: put(" REFRESH COLLATION VERSION"); break;
  case Action::Configure:
    if (!ns.setting) fail("missing PostgreSQL persisted setting", DiagnosticCode::InvalidQueryShape);
    put(" ");
    postgresPersistedSetting(*ns.setting);
    break;
  case Action::Define:
  case Action::ForceDrop:
    fail("invalid PostgreSQL namespace action", DiagnosticCode::InvalidQueryShape);
  }
}

void Printer::oracleMaterializedOptions(const ModelOracleView &view) {
  if (view.tablespace) {
    put(" TABLESPACE ");
    identifier(*view.tablespace);
  }
  if (view.build == OracleMaterializedBuild::Prebuilt) {
    put(" ON PREBUILT TABLE");
    if (view.reducedPrecision) put(*view.reducedPrecision ? " WITH REDUCED PRECISION" : " WITHOUT REDUCED PRECISION");
  } else if (view.build) {
    put(" BUILD ");
    put(oracleMaterializedBuildName(*view.build));
  }
  if (view.usingIndex) put(*view.usingIndex ? " USING INDEX" : " USING NO INDEX");
  if (view.refresh == OracleMaterializedRefresh::Never) {
    put(" NEVER REFRESH");
  } else if (view.refreshClause) {
    put(" REFRESH");
    if (view.refresh) {
      put(" ");
      put(oracleMaterializedRefreshName(*view.refresh));
    }
    if (view.timing) {
      put(" ON ");
      put(oracleRefreshTimingName(*view.timing));
    }
    if (view.refreshIdentity)
      put(*view.refreshIdentity == OracleMaterializedIdentity::RowId ? " WITH ROWID" : " WITH PRIMARY KEY");
  }
  if (view.queryRewrite) put(*view.queryRewrite ? " ENABLE QUERY REWRITE" : " DISABLE QUERY REWRITE");
}

void Printer::oracleIndexOptions(const ModelOracleIndex &index) {
  using Kind = OracleIndexOptionKind;
  for (const auto &option : index.options) {
    poll();
    put(" ");
    switch (option.kind) {
    case Kind::Tablespace:
      put("TABLESPACE ");
      identifier(std::get<std::string>(option.value));
      break;
    case Kind::Reverse: put(std::get<bool>(option.value) ? "REVERSE" : "NOREVERSE"); break;
    case Kind::Sort: put(std::get<bool>(option.value) ? "SORT" : "NOSORT"); break;
    case Kind::Logging: put(std::get<bool>(option.value) ? "LOGGING" : "NOLOGGING"); break;
    case Kind::Visibility: put(std::get<bool>(option.value) ? "VISIBLE" : "INVISIBLE"); break;
    case Kind::FullIndexing: put(std::get<bool>(option.value) ? "INDEXING FULL" : "INDEXING PARTIAL"); break;
    case Kind::Parallel: {
      const auto &parallel = std::get<OracleIndexParallel>(option.value);
      put(parallel.mode == OracleIndexParallelism::Serial ? "NOPARALLEL" : "PARALLEL");
      if (parallel.mode == OracleIndexParallelism::ExplicitDegree) put(" " + std::to_string(parallel.degree));
      break;
    }
    case Kind::Compression: {
      const auto &compression = std::get<OracleIndexCompression>(option.value);
      put(oracleIndexCompressionName(compression.mode));
      if (compression.prefix) put(" " + std::to_string(*compression.prefix));
      break;
    }
    case Kind::PctFree:
    case Kind::IniTrans:
      put(oracleIndexOptionName(option.kind));
      put(" " + std::to_string(std::get<unsigned>(option.value)));
      break;
    default:
      put(oracleIndexOptionName(option.kind));
      break;
    }
  }
}
void Printer::oracleDomainIndex(const ModelStatement &q,
                                const BasicOracleDomainIndex<std::string, std::vector<std::string>> &index) {
  if (!oracle() || program.sourceDialect != Dialect::Oracle || program.sourceExtension != SqlExtension::None)
    fail("Oracle domain index options require native cartridge semantics");
  if (index.type.empty() || index.type.size() > 2 || (!index.local && !index.partitions.empty()))
    fail("invalid Oracle domain index shape", DiagnosticCode::InvalidQueryShape);
  const auto parameters = [&](const std::string &value) {
    put(" PARAMETERS (");
    literal(value);
    put(")");
  };
  put(" INDEXTYPE IS ");
  name(index.type);
  if (index.online) put(" ONLINE");
  if (!index.filterColumns.empty()) {
    put(" FILTER BY ");
    separated(index.filterColumns, [&](auto column) { expr(q, column); });
  }
  if (!index.orderColumns.empty()) {
    put(" ORDER BY ");
    separated(index.orderColumns, [&](const auto &order) {
      expr(q, order.column);
      if (order.descending) put(" DESC");
    });
  }
  if (index.local) {
    put(" LOCAL");
    if (!index.partitions.empty()) {
      put(" (");
      separated(index.partitions, [&](const auto &partition) {
        put("PARTITION ");
        identifier(partition.name);
        if (partition.parameters) parameters(*partition.parameters);
      });
      put(")");
    }
  }
  switch (index.parallelism) {
  case OracleIndexParallelism::Unspecified: break;
  case OracleIndexParallelism::Serial: put(" NOPARALLEL"); break;
  case OracleIndexParallelism::DefaultDegree: put(" PARALLEL"); break;
  case OracleIndexParallelism::ExplicitDegree:
    if (!index.degree) fail("invalid Oracle index parallel degree", DiagnosticCode::InvalidQueryShape);
    put(" PARALLEL " + std::to_string(index.degree));
    break;
  }
  if (index.parameters) parameters(*index.parameters);
  if (index.unusable) put(" UNUSABLE");
}
void Printer::duckDbMacro(const ModelStatement &q, const ModelDdl &d) {
  const auto &macro = *d.duckDbMacro;
  if (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::DuckDbMacros) ||
      program.sourceExtension != targetExtension || d.name.empty())
    fail("DuckDB macro definitions require their native compatibility profile");
  if (q.kind == StatementKind::Drop) {
    put(macro.functionKeyword ? "DROP FUNCTION " : macro.table ? "DROP MACRO TABLE " : "DROP MACRO ");
    if (d.ifExists) put("IF EXISTS ");
    name(d.name);
    if (d.dropBehavior == DropBehavior::Cascade) put(" CASCADE");
    if (d.dropBehavior == DropBehavior::Restrict) put(" RESTRICT");
    return;
  }
  if (q.kind != StatementKind::Create || !q.source)
    fail("invalid DuckDB macro definition", DiagnosticCode::InvalidQueryShape);
  put("CREATE ");
  if (d.orReplace) put("OR REPLACE ");
  if (d.temporary) put("TEMPORARY ");
  put(macro.functionKeyword ? "FUNCTION " : "MACRO ");
  if (d.ifNotExists) put("IF NOT EXISTS ");
  name(d.name);
  put("(");
  separated(macro.parameters, [&](const auto &parameter) {
    identifier(parameter.name);
    if (parameter.type) {
      put(" ");
      type(*parameter.type);
    }
    if (parameter.defaultValue) {
      put(" := ");
      expr(q, parameter.defaultValue);
    }
  });
  put(") AS ");
  duckDbMacroParameterCount = macro.parameters.size();
  if (macro.table) {
    put("TABLE ");
    statement(q.source);
  } else {
    const auto &body = query(q.source);
    if (body.kind != StatementKind::Select || body.projections.size() != 1 || body.from)
      fail("invalid DuckDB scalar macro expression", DiagnosticCode::InvalidQueryShape);
    expr(body, body.projections.front().expression);
  }
  duckDbMacroParameterCount = 0;
}

void Printer::trinoDdl(const ModelStatement &q, const ModelDdl &ddl) {
  if (!trino() || program.sourceDialect != Dialect::Trino)
    fail("connector properties and Trino object options require their native SQL representation");
  const bool materialized = ddl.object == ObjectKind::MaterializedView;
  if (materialized && q.kind == StatementKind::Drop) {
    put(ddl.ifExists ? "DROP MATERIALIZED VIEW IF EXISTS " : "DROP MATERIALIZED VIEW ");
    name(ddl.name);
    return;
  }
  if (materialized && q.kind == StatementKind::Alter && ddl.renames.size() == 1) {
    if (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::TrinoRenameMaterializedView))
      fail("materialized view RENAME requires Trino 364 or newer", DiagnosticCode::UnsupportedVersion);
    put(ddl.ifExists ? "ALTER MATERIALIZED VIEW IF EXISTS " : "ALTER MATERIALIZED VIEW ");
    name(ddl.name);
    put(" RENAME TO ");
    name(ddl.renames.front().second);
    return;
  }
  if (!ddl.trino) fail("Trino object options are missing", DiagnosticCode::InvalidQueryShape);
  const auto &native = *ddl.trino;
  const auto properties = [&](const auto &values) {
    separated(values, [&](const auto &property) {
      identifier(property.name);
      put(" = ");
      if (property.value) expr(q, property.value, ExpressionRoot::Delimited);
      else put("DEFAULT");
    });
  };
  if (q.kind == StatementKind::Alter) {
    const auto feature = materialized ? SqlFeature::TrinoMaterializedViewProperties : SqlFeature::TrinoSetTableProperties;
    if (!hasFeatureGrammar({dialect, targetExtension}, feature))
      fail("ALTER SET PROPERTIES is unavailable in PrestoSQL 350", DiagnosticCode::UnsupportedVersion);
    put(materialized ? "ALTER MATERIALIZED VIEW " : "ALTER TABLE ");
    name(ddl.name);
    put(" SET PROPERTIES ");
    properties(native.properties);
    return;
  }
  if (q.kind != StatementKind::Create ||
      (ddl.object != ObjectKind::Table && ddl.object != ObjectKind::View && ddl.object != ObjectKind::Schema &&
       !materialized))
    fail("invalid native Trino object definition", DiagnosticCode::InvalidQueryShape);
  if (targetExtension == SqlExtension::PrestoSql && ddl.object == ObjectKind::Table && ddl.orReplace)
    fail("CREATE OR REPLACE TABLE is unavailable in PrestoSQL 350", DiagnosticCode::UnsupportedVersion);
  if (targetExtension == SqlExtension::PrestoSql && ddl.object == ObjectKind::View && ddl.ifNotExists)
    fail("CREATE VIEW IF NOT EXISTS is unavailable in PrestoSQL 350", DiagnosticCode::UnsupportedVersion);
  put(ddl.orReplace ? "CREATE OR REPLACE " : "CREATE ");
  put(objectKindName(ddl.object));
  put(ddl.ifNotExists ? " IF NOT EXISTS " : " ");
  name(ddl.name);
  if (ddl.object == ObjectKind::Table && !q.source) {
    put(" (");
    std::size_t likeIndex = 0, columnOptions = 0;
    bool comma = false;
    const auto separate = [&] {
      if (comma) put(", ");
      comma = true;
    };
    for (std::size_t i = 0; i <= ddl.definitions.size(); ++i) {
      while (likeIndex < native.likes.size() && native.likes[likeIndex].beforeColumn == i) {
        const auto &like = native.likes[likeIndex++];
        separate();
        put("LIKE ");
        name(like.table);
        if (like.including) put(*like.including ? " INCLUDING PROPERTIES" : " EXCLUDING PROPERTIES");
      }
      if (i == ddl.definitions.size()) break;
      const auto &column = ddl.definitions[i];
      separate();
      identifier(column.name);
      put(" ");
      type(column.type);
      if (column.defaultValue) {
        if (targetExtension == SqlExtension::PrestoSql)
          fail("column DEFAULT is unavailable in PrestoSQL 350", DiagnosticCode::UnsupportedVersion);
        put(" DEFAULT ");
        expr(q, column.defaultValue, ExpressionRoot::Delimited);
      }
      if (column.nullable && !*column.nullable) put(" NOT NULL");
      if (column.comment) {
        put(" COMMENT ");
        literal(*column.comment);
      }
      if (columnOptions < native.columnProperties.size() && native.columnProperties[columnOptions].first == i) {
        put(" WITH (");
        properties(native.columnProperties[columnOptions++].second);
        put(")");
      }
    }
    if (!comma || likeIndex != native.likes.size() || columnOptions != native.columnProperties.size())
      fail("invalid Trino table definition order", DiagnosticCode::InvalidQueryShape);
    put(")");
  } else if (!ddl.columns.empty()) {
    put(" (");
    separated(ddl.columns, [&](const auto &column) { identifier(column); });
    put(")");
  }
  if (native.gracePeriod) {
    if (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::TrinoMaterializedViewGracePeriod))
      fail("GRACE PERIOD requires Trino 411 or newer", DiagnosticCode::UnsupportedVersion);
    put(" GRACE PERIOD ");
    expr(q, native.gracePeriod);
  }
  if (native.whenStale) {
    if (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::TrinoMaterializedViewStaleness))
      fail("WHEN STALE requires Trino 479 or newer", DiagnosticCode::UnsupportedVersion);
    put(*native.whenStale == TrinoStaleViewAction::Inline ? " WHEN STALE INLINE" : " WHEN STALE FAIL");
  }
  if (ddl.tableComment) {
    put(" COMMENT ");
    literal(*ddl.tableComment);
  }
  if (native.authorization) {
    put(" AUTHORIZATION ");
    if (native.authorization->kind == TrinoPrincipalKind::Role) put("ROLE ");
    if (native.authorization->kind == TrinoPrincipalKind::User) put("USER ");
    identifier(native.authorization->name);
  }
  if (native.viewSecurity)
    put(*native.viewSecurity == TrinoViewSecurity::Invoker ? " SECURITY INVOKER" : " SECURITY DEFINER");
  if (!native.properties.empty()) {
    put(" WITH (");
    properties(native.properties);
    put(")");
  }
  if (q.source) {
    put(" AS ");
    statement(q.source);
    if (native.withData) put(*native.withData ? " WITH DATA" : " WITH NO DATA");
  }
}

void Printer::sqlServerLocalTableDefinition(const ModelStatement &query, const ModelDdl &table) {
  std::vector<const BasicSqlServerLocalIndex<std::string> *> inlineIndexes(table.definitions.size(), nullptr);
  for (const auto &index : table.sqlServerLocalIndexes) {
    if (!index.inlineColumn) continue;
    auto &slot = inlineIndexes.at(*index.inlineColumn);
    if (slot) fail("more than one inline index on a local table column", DiagnosticCode::InvalidQueryShape);
    slot = &index;
  }
  const auto indexDefinition = [&](const auto &index) {
    if (index.keys.empty()) fail("SQL Server inline index has no key columns", DiagnosticCode::InvalidQueryShape);
    put("INDEX ");
    identifier(index.name);
    if (index.unique) put(" UNIQUE");
    if (index.clustering != PrimaryKeyClustering::Unspecified)
      put(index.clustering == PrimaryKeyClustering::Clustered ? " CLUSTERED" : " NONCLUSTERED");
    if (index.hashBuckets) put(" HASH");
    if (index.explicitKeys) {
      put(" (");
      separated(index.keys, [&](const auto &key) {
        identifier(key.name);
        if (key.descending) put(*key.descending ? " DESC" : " ASC");
      });
      put(")");
    }
    if (!index.included.empty()) {
      put(" INCLUDE (");
      separated(index.included, [&](const auto &column) { identifier(column.name); });
      put(")");
    }
    if (index.hashBuckets) put(" WITH (BUCKET_COUNT = " + std::to_string(index.hashBuckets->count) + ")");
  };
  put("(");
  for (std::size_t i = 0; i < table.definitions.size(); ++i) {
    if (i) put(", ");
    column(query, table.definitions[i]);
    if (const auto *index = inlineIndexes[i]) {
      put(" ");
      indexDefinition(*index);
    }
  }
  for (const auto &key : table.constraints) {
    put(", ");
    constraint(query, key);
  }
  for (const auto &index : table.sqlServerLocalIndexes)
    if (!index.inlineColumn) {
      put(", ");
      indexDefinition(index);
    }
  put(")");
  if (table.sqlServerMemoryOptimization)
    put(table.sqlServerMemoryOptimization->enabled ? " WITH (MEMORY_OPTIMIZED = ON)" : " WITH (MEMORY_OPTIMIZED = OFF)");
}

void Printer::ddl(const ModelStatement &q) {
  if (q.ddl && q.ddl->teradataCtas)
    fail("Teradata CTAS requires native table-copy semantics");
  if (q.ddl && (q.ddl->trino ||
      (program.sourceDialect == Dialect::Trino && q.ddl->object == ObjectKind::MaterializedView))) {
    trinoDdl(q, *q.ddl);
    return;
  }
  if (q.ddl && q.ddl->duckDbMacro) {
    duckDbMacro(q, *q.ddl);
    return;
  }
  if (q.oracleRoutineAlter) {
    const auto &alter = *q.oracleRoutineAlter;
    if (!oracle() || program.sourceDialect != Dialect::Oracle || program.sourceExtension != SqlExtension::None)
      fail("Oracle routine compilation requires its native target");
    if (q.kind != StatementKind::Alter || alter.name.empty() || alter.name.size() > 2 ||
        alter.compile == alter.editionable.has_value() ||
        (alter.part != OraclePackageCompilePart::Default && alter.object != OracleRoutineObject::Package) ||
        (!alter.compile && (alter.debug || alter.reuseSettings || !alter.settings.empty())))
      fail("invalid Oracle routine ALTER model", DiagnosticCode::InvalidQueryShape);
    put("ALTER ");
    put(oracleRoutineObjectName(alter.object));
    put(alter.ifExists ? " IF EXISTS " : " ");
    name(alter.name);
    if (alter.editionable) {
      put(*alter.editionable ? " EDITIONABLE" : " NONEDITIONABLE");
      return;
    }
    put(alter.debug ? " COMPILE DEBUG" : " COMPILE");
    if (const auto part = oraclePackageCompilePartName(alter.part); !part.empty()) {
      put(" ");
      put(part);
    }
    std::unordered_set<std::string> seen;
    for (const auto &setting : alter.settings) {
      tick();
      if (const auto error = validateOracleCompilerSetting(setting))
        fail(*error, DiagnosticCode::InvalidQueryShape);
      if (!seen.insert(setting.parameter).second)
        fail("duplicate Oracle PL/SQL compiler setting", DiagnosticCode::InvalidQueryShape);
      put(" ");
      put(setting.parameter);
      put(" = ");
      if (setting.kind == OracleSessionValueKind::String) literal(setting.value);
      else put(setting.value);
    }
    if (alter.reuseSettings) put(" REUSE SETTINGS");
    return;
  }
  if (!q.ddl)
    fail("DDL statement has no typed definition",
         DiagnosticCode::InvalidQueryShape);
  const auto &d = *q.ddl;
  if (d.snowflakeClone) fail("Snowflake CLONE requires the original statement");
  if (d.hsqlDbTemporal) fail("HyperSQL system-versioned DDL requires the original statement");
  if (d.verticaProjection) fail("Vertica projection DDL requires the original statement");
  if (d.db2BusinessPeriod && (!db2() || targetExtension != SqlExtension::None))
    fail("Db2 BUSINESS_TIME period declarations require native application-time semantics");
  if ((!d.sqlServerLocalIndexes.empty() || d.sqlServerMemoryOptimization) && (!mssql() || program.sourceDialect != Dialect::SQLServer))
    fail("inline indexes on table types require native Transact-SQL");
  if (d.postgresNamespace) {
    postgresNamespace(q, d);
    return;
  }
  if (oracle() && (d.ifExists || d.ifNotExists) && !oracleExistenceGuardObject(d.object))
    fail("Oracle has no existence guard for this object");
  if (d.oracleView && (!oracle() || program.sourceDialect != Dialect::Oracle ||
                       program.sourceExtension != SqlExtension::None))
    fail("Oracle view definition or maintenance requires its native target");
  if (d.oracleIndex) {
    if (!oracle() || program.sourceDialect != Dialect::Oracle || program.sourceExtension != SqlExtension::None)
      fail("Oracle physical index clauses require their native target");
    if (q.kind == StatementKind::Alter) {
      const auto &index = *d.oracleIndex;
      put(d.ifExists ? "ALTER INDEX IF EXISTS " : "ALTER INDEX ");
      name(d.name);
      if (index.operation != OracleIndexOperation::Attributes) {
        put(" ");
        put(oracleIndexOperationName(index.operation));
      }
      if (index.partition) {
        put(index.subpartition ? " SUBPARTITION " : " PARTITION ");
        identifier(*index.partition);
      }
      if (index.rename) {
        put(" ");
        identifier(*index.rename);
      }
      oracleIndexOptions(index);
      return;
    }
  }
  if (d.sqlServerAlterIndex) {
    if (!mssql() || program.sourceDialect != Dialect::SQLServer)
      fail("SQL Server index maintenance requires an explicit target deployment policy");
    if (q.kind != StatementKind::Alter || d.object != ObjectKind::Index ||
        d.name.size() > 1 || d.indexedTable.empty() || d.indexedTable.size() > 3)
      fail("invalid SQL Server ALTER INDEX model", DiagnosticCode::InvalidQueryShape);
    const auto &action = *d.sqlServerAlterIndex;
    const auto wait = [&](const SqlServerIndexWait &value) {
      put("WAIT_AT_LOW_PRIORITY (MAX_DURATION = " + std::to_string(value.duration));
      if (value.minutes) put(" MINUTES");
      put(", ABORT_AFTER_WAIT = ");
      put(sqlServerIndexWaitAbortName(value.abort));
      put(")");
    };
    put("ALTER INDEX ");
    if (d.name.empty()) put("ALL");
    else name(d.name);
    put(" ON ");
    name(d.indexedTable, true);
    put(" ");
    put(sqlServerIndexActionName(action.action));
    if (action.allPartitions) put(" PARTITION = ALL");
    else if (action.partition) {
      put(" PARTITION = ");
      expr(q, action.partition);
    }
    if (!action.options.empty()) {
      put(action.action == SqlServerIndexAction::Set ? " (" : " WITH (");
      separated(action.options, [&](const auto &option) {
        poll();
        if (option.kind == SqlServerIndexOptionKind::WaitAtLowPriority) {
          if (!option.wait) fail("missing index wait options", DiagnosticCode::InvalidQueryShape);
          wait(*option.wait);
          return;
        }
        put(sqlServerIndexOptionName(option.kind));
        put(" = ");
        if (const auto *toggle = std::get_if<bool>(&option.value)) put(*toggle ? "ON" : "OFF");
        else if (const auto *number = std::get_if<unsigned>(&option.value)) put(std::to_string(*number));
        else put(sqlServerIndexCompressionName(std::get<SqlServerIndexCompression>(option.value)));
        if (option.minutes) put(" MINUTES");
        if (option.wait) {
          put(" (");
          wait(*option.wait);
          put(")");
        }
        if (!option.partitions.empty()) {
          put(" ON PARTITIONS (");
          separated(option.partitions, [&](const auto &partition) {
            poll();
            put(std::to_string(partition.first));
            if (partition.second) put(" TO " + std::to_string(*partition.second));
          });
          put(")");
        }
      });
      put(")");
    }
    return;
  }
  if (d.olap || d.tabletCount || !d.yugabyteSplitPoints.empty())
    fail("target has no proven mapping for the distributed layout");
  const auto routine = d.object == ObjectKind::Function || d.object == ObjectKind::Procedure ||
                       d.object == ObjectKind::Routine;
  if (routine && (dialect != program.sourceDialect || (q.kind != StatementKind::Drop &&
                  (q.kind != StatementKind::Comment || !pg()))))
    fail("routine DDL requires an explicit target routine identity and dependency policy");
  const auto routineIdentity = [&](std::size_t index) {
    if (!routine) return;
    if (index >= d.routineIdentities.size())
      fail("missing routine target identity", DiagnosticCode::InvalidQueryShape);
    if (const auto &signature = d.routineIdentities[index]) postgresRoutineIdentity(*signature);
  };
  if (mssql() && d.object==ObjectKind::Sequence) {
    if (d.name.size()>2) fail("SQL Server sequence names permit only a schema qualifier");
    for (const auto &target:d.names)
      if (target.size()>2) fail("SQL Server sequence names permit only a schema qualifier");
  }
  if (d.object==ObjectKind::LoadableFunction) {
    if (dialect!=program.sourceDialect || (dialect!=Dialect::MySQL && dialect!=Dialect::MariaDB))
      fail("loadable functions require a target library and deployment mapping");
    if (!d.mysqlLoadableFunction || d.name.size()!=1 || q.kind!=StatementKind::Create ||
        (d.orReplace && (dialect!=Dialect::MariaDB || d.ifNotExists)))
      fail("invalid loadable function DDL",DiagnosticCode::InvalidQueryShape);
    const auto &function=*d.mysqlLoadableFunction;
    const std::string_view result=mysqlLoadableResultName(function.result);
    if (result.empty()) fail("invalid loadable function result",DiagnosticCode::InvalidQueryShape);
    put("CREATE ");
    if (d.orReplace) put("OR REPLACE ");
    if (function.aggregate) put("AGGREGATE ");
    put("FUNCTION ");
    if (d.ifNotExists) put("IF NOT EXISTS ");
    name(d.name);
    put(" RETURNS ");
    put(result);
    put(" SONAME ");
    literal(function.library);
    return;
  }
  if (d.virtualTable) {
    if (!sqlite() || program.sourceDialect != dialect)
      fail("CREATE VIRTUAL TABLE requires the original SQLite dialect");
    const auto &module = *d.virtualTable;
    if (q.kind != StatementKind::Create || d.object != ObjectKind::Table || d.name.empty() ||
        d.name.size() > 2 || module.module.empty() || (!module.argumentList && !module.arguments.empty()) ||
        q.source || !d.definitions.empty() || !d.constraints.empty() || !d.likeTable.empty() || d.orReplace ||
        d.temporary || d.unlogged || d.unique || d.partition)
      fail("invalid SQLite virtual table definition", DiagnosticCode::InvalidQueryShape);
    put("CREATE VIRTUAL TABLE ");
    if (d.ifNotExists) put("IF NOT EXISTS ");
    name(d.name);
    put(" USING ");
    identifier(module.module);
    if (module.argumentList) {
      put("(");
      separated(module.arguments, [&](const auto &argument) {
        poll();
        if (argument.payload.size() > options.maxBytes - sql.size())
          fail("generated SQL byte limit exceeded", DiagnosticCode::ResourceLimit);
        if (const auto error = validateVirtualTableArgument(argument.payload, options.shouldStop))
          fail(error->message, error->code);
        put(argument.payload);
      });
      put(")");
    }
    return;
  }
  auto object = [&] {
    if (d.object == ObjectKind::TableGroup &&
        !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::OceanBaseTableGroup))
      fail("target does not support OceanBase TABLEGROUP");
    if (d.object == ObjectKind::Type &&
        ((!mssql() && !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::PostgresUserTypes)) ||
         program.sourceDialect != dialect || program.sourceExtension != targetExtension))
      fail("user-defined types require a source-compatible target");
    if (d.postgresForeignTable) {
      if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) ||
          d.object != ObjectKind::Table)
        fail("foreign tables require PostgreSQL remote table and constraint semantics");
      put("FOREIGN ");
    }
    put(objectKindName(d.object));
  };
  auto behavior = [&](DropBehavior b) {
    switch (b) {
    case DropBehavior::Default:
      break;
    case DropBehavior::Cascade:
      put(" CASCADE");
      break;
    case DropBehavior::Restrict:
      put(" RESTRICT");
      break;
    case DropBehavior::CascadeConstraints:
      put(" CASCADE CONSTRAINTS");
      break;
    }
  };
  const bool redefiningView = q.kind == StatementKind::Alter && d.object == ObjectKind::View && q.source;
  if (redefiningView || d.sqlServerCreateOrAlter || !d.sqlServerViewAttributes.empty()) {
    if (dialect != program.sourceDialect)
      fail("native view definition requires an explicit target deployment policy");
    if (d.object != ObjectKind::View || !q.source ||
        ((d.sqlServerCreateOrAlter || !d.sqlServerViewAttributes.empty()) && !mssql()) ||
        (d.sqlServerCreateOrAlter && q.kind != StatementKind::Create))
      fail("invalid native view definition", DiagnosticCode::InvalidQueryShape);
  }
  if (q.kind == StatementKind::Create || redefiningView) {
    put(redefiningView ? "ALTER " : d.sqlServerCreateOrAlter ? "CREATE OR ALTER " : "CREATE ");
    if (d.orReplace)
      put("OR REPLACE ");
    if (d.oracleView && d.object == ObjectKind::View) {
      const auto &view = *d.oracleView;
      if (view.force) put(*view.force ? "FORCE " : "NOFORCE ");
      if (view.editionable) put(*view.editionable ? "EDITIONABLE " : "NONEDITIONABLE ");
      if (view.editioning) put("EDITIONING ");
    }
    if (d.mysqlViewOptions) {
      if (d.object != ObjectKind::View || dialect != program.sourceDialect ||
          (dialect != Dialect::MySQL && dialect != Dialect::MariaDB))
        fail("view algorithm, definer and security require an explicit target mapping");
      const auto &header = *d.mysqlViewOptions;
      if (header.algorithm != MySqlViewAlgorithm::Unspecified) {
        put("ALGORITHM = ");
        put(mysqlViewAlgorithmName(header.algorithm));
        put(" ");
      }
      if (header.definer) {
        put("DEFINER = ");
        if (header.definer->currentUser) put("CURRENT_USER");
        else {
          literal(header.definer->user);
          put("@");
          literal(header.definer->host);
        }
        put(" ");
      }
      if (header.security != MySqlViewSecurity::Unspecified) {
        put("SQL SECURITY ");
        put(mysqlViewSecurityName(header.security));
        put(" ");
      }
    }
    if (d.globalTemporary)
      put("GLOBAL TEMPORARY ");
    else if (d.temporary)
      put("TEMPORARY ");
    if (d.unlogged)
      put("UNLOGGED ");
    if (d.unique)
      put("UNIQUE ");
    if (d.oracleIndex && d.oracleIndex->bitmap) put("BITMAP ");
    if (d.mysqlSpecialIndex) mysqlSpecialIndexPrefix(*d.mysqlSpecialIndex);
    object();
    if (d.postgresIndexConcurrently) {
      if (!pg() || program.sourceDialect != Dialect::PostgreSQL || d.object != ObjectKind::Index)
        fail("concurrent index creation requires native PostgreSQL");
      put(" CONCURRENTLY");
    }
    if (d.object==ObjectKind::Index && d.name.empty()) {
      if (!pg() || program.sourceDialect!=Dialect::PostgreSQL || d.ifNotExists)
        fail("server-chosen index names require native PostgreSQL creation");
    } else {
      put(" ");
      if (d.ifNotExists) {
        if (trino() && d.object == ObjectKind::View && targetExtension == SqlExtension::PrestoSql)
          fail("CREATE VIEW IF NOT EXISTS is unavailable in PrestoSQL 350", DiagnosticCode::UnsupportedVersion);
        put("IF NOT EXISTS ");
      }
      name(d.name);
    }
    switch (d.object) {
    case ObjectKind::Table: {
      if (!d.likeTable.empty()) {
        put(" LIKE ");
        name(d.likeTable);
        break;
      }
      const auto link = d.postgresPartitionLink;
      if (link) {
        if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension))
          fail("partition ancestry requires native PostgreSQL semantics");
        if (link->action != PgPartitionLinkAction::CreateChild || !link->bounds)
          fail("invalid PostgreSQL partition child", DiagnosticCode::InvalidQueryShape);
        put(" PARTITION OF ");
        name(link->relation);
      }
      if (pg() && q.source && (!d.definitions.empty() || !d.constraints.empty() || !d.tableIndexes.empty()))
        fail("typed CREATE TABLE AS needs a separate PostgreSQL deployment plan");
      if (!link && d.definitions.empty() && d.constraints.empty() && d.tableIndexes.empty() && !q.source) {
        if (!pg() || program.sourceDialect!=Dialect::PostgreSQL)
          fail("zero-column tables require native PostgreSQL semantics");
        put(" ()");
      }
      if (!d.definitions.empty() || !d.constraints.empty() || !d.tableIndexes.empty()) {
        if (!d.tableIndexes.empty() && (!mysql() || dialect!=program.sourceDialect))
          fail("inline MySQL indexes need an explicit target deployment mapping");
        put(" (");
        bool comma=false;
        const auto separator=[&] {
          if (comma) put(", ");
          comma=true;
        };
        const auto positioned=[](const auto &item) { return item.origin.end>item.origin.begin; };
        const bool sourceOrder=pg() && program.sourceDialect==Dialect::PostgreSQL &&
            !d.constraints.empty() &&
            std::all_of(d.definitions.begin(),d.definitions.end(),positioned) &&
            std::all_of(d.constraints.begin(),d.constraints.end(),positioned);
        if (d.tableIndexes.empty() && !sourceOrder) {
          for (const auto &col:d.definitions) {
            separator();
            column(q,col);
          }
          for (const auto &key:d.constraints) {
            separator();
            constraint(q,key);
          }
        } else {
          // Source order can affect the server's names for unnamed indexes.
          std::size_t col=0,key=0,index=0;
          while (col<d.definitions.size() || key<d.constraints.size() || index<d.tableIndexes.size()) {
            separator();
            const auto columnAt=col<d.definitions.size()?d.definitions[col].origin.begin:std::string::npos;
            const auto constraintAt=key<d.constraints.size()?d.constraints[key].origin.begin:std::string::npos;
            const auto indexAt=index<d.tableIndexes.size()?d.tableIndexes[index].origin.begin:std::string::npos;
            if (columnAt<=constraintAt && columnAt<=indexAt)
              column(q,d.definitions[col++]);
            else if (constraintAt<=indexAt)
              constraint(q,d.constraints[key++]);
            else {
              tableIndex(q, d.tableIndexes[index++]);
            }
          }
        }
        if (d.db2BusinessPeriod) {
          separator();
          put("PERIOD BUSINESS_TIME (");
          identifier(d.db2BusinessPeriod->start);
          put(", ");
          identifier(d.db2BusinessPeriod->end);
          put(")");
        }
        put(")");
      }
      if (link) postgresPartitionBounds(q, *link->bounds);
      if (d.postgresForeignTable) {
        const auto &foreign = *d.postgresForeignTable;
        if (!foreign.server || q.source || d.postgresPartition)
          fail("invalid foreign table model", DiagnosticCode::InvalidQueryShape);
        if (!foreign.parents.empty()) {
          put(" INHERITS (");
          separated(foreign.parents, [&](const auto &parent) { name(parent); });
          put(")");
        }
        put(" SERVER ");
        identifier(*foreign.server);
        postgresForeignOptions(foreign.options);
      }
      if (d.postgresPartition) {
        if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension))
          fail("table partition keys require the native PostgreSQL partitioning strategy");
        const auto &partition = *d.postgresPartition;
        if (partition.keys.empty()) fail("missing PostgreSQL partition keys", DiagnosticCode::InvalidQueryShape);
        put(" PARTITION BY ");
        put(pgPartitionStrategyName(partition.strategy));
        put(" (");
        separated(partition.keys, [&](const auto &key) {
          if (key.column) identifier(*key.column);
          else {
            const auto kind = expression(q, key.expression).kind;
            const bool parenthesized = kind != ExprKind::Call && kind != ExprKind::Extract && kind != ExprKind::Cast;
            if (parenthesized) put("(");
            expr(q, key.expression, ExpressionRoot::Delimited);
            if (parenthesized) put(")");
          }
          if (!key.collation.empty()) {
            put(" COLLATE ");
            name(key.collation);
          }
          if (!key.operatorClass.empty()) {
            put(" ");
            name(key.operatorClass);
          }
        });
        put(")");
      }
      tableOptions(q, d);
      if (q.source) {
        put(" AS ");
        statement(q.source);
        if (d.withNoData)
          put(" WITH NO DATA");
      }
      break;
    }
    case ObjectKind::View:
    case ObjectKind::MaterializedView:
      if (d.timescaleContinuousAggregate)
        fail("TimescaleDB continuous aggregates require native hypertable metadata");
      if (mssql()) {
        if (d.name.empty() || d.name.size()>2 || d.name.back().find('#')==0)
          fail("SQL Server view name requires a non-temporary name with at most a schema qualifier");
        const auto &source=query(q.source);
        if (!source.orderBy.empty() && !source.limit && !source.offset)
          fail("ORDER BY in a SQL Server view requires TOP or OFFSET");
      }
      if (d.object == ObjectKind::MaterializedView && !pg() && !oracle())
        fail("target has no equivalent native materialized view");
      if (!d.columns.empty()) {
        put(" (");
        separated(d.columns, [&](const auto &n) { identifier(n); });
        put(")");
      }
      if (!d.sqlServerViewAttributes.empty()) {
        put(" WITH ");
        separated(d.sqlServerViewAttributes, [&](auto attribute) { put(sqlServerViewAttributeName(attribute)); });
      }
      if (d.oracleView) {
        if (d.object == ObjectKind::MaterializedView) oracleMaterializedOptions(*d.oracleView);
        else if (d.oracleView->bequeathCurrentUser)
          put(*d.oracleView->bequeathCurrentUser ? " BEQUEATH CURRENT_USER" : " BEQUEATH DEFINER");
      }
      put(" AS ");
      statement(q.source);
      if (d.object == ObjectKind::MaterializedView && d.withNoData) {
        if (!pg())
          fail("deferred materialized-view population has different semantics");
        put(" WITH NO DATA");
      }
      if (d.oracleView && d.oracleView->restriction) {
        const auto &view = *d.oracleView;
        put(*view.restriction == OracleViewRestriction::ReadOnly ? " WITH READ ONLY" : " WITH CHECK OPTION");
        if (view.constraint) {
          put(" CONSTRAINT ");
          identifier(*view.constraint);
        }
      } else if (!d.viewCheck.empty()) {
        if (d.viewCheck != "LOCAL" && d.viewCheck != "CASCADED" &&
            d.viewCheck != "DEFAULT")
          fail("invalid view check option");
        put(" WITH ");
        if (d.viewCheck != "DEFAULT") {
          put(d.viewCheck);
          put(" ");
        }
        put("CHECK OPTION");
      }
      break;
    case ObjectKind::Index: {
      if (d.yugabyteIndexNonconcurrently)
        fail("target syntax cannot preserve an explicit YugabyteDB index build mode");
      if (std::any_of(d.keys.begin(), d.keys.end(), [](const auto &key) {
            return key.yugabyteOrder != YugabyteIndexOrder::Implicit;
          }))
        fail("target has no proven mapping for YugabyteDB index key distribution");
      if (pg() && d.name.size()>1)
        fail("PostgreSQL CREATE INDEX names cannot have a schema qualifier");
      if (pg() && d.indexMethod.size()>1)
        fail("PostgreSQL index access methods cannot have a schema qualifier");
      const bool postgresOptions = d.postgresIndexOnly || d.postgresIndexDescendants ||
          d.postgresIndexNullsDistinct || !d.postgresIndexStorage.empty() ||
          std::any_of(d.keys.begin(), d.keys.end(), [](const auto &key) {
            return !key.collation.empty() || !key.operatorClass.empty() || !key.operatorClassOptions.empty();
          });
      if (postgresOptions && (!pg() || program.sourceDialect != Dialect::PostgreSQL))
        fail("index options require preservation of native PostgreSQL behavior");
      if (d.postgresIndexOnly && d.postgresIndexDescendants)
        fail("ONLY and explicit descendants are mutually exclusive", DiagnosticCode::InvalidQueryShape);
      put(d.postgresIndexOnly ? " ON ONLY " : " ON ");
      name(d.indexedTable);
      if (d.postgresIndexDescendants) put("*");
      if (!d.indexMethod.empty()) {
        put(" USING ");
        name(d.indexMethod);
      }
      put(" (");
      if (d.keys.empty())
        fail("index has no keys", DiagnosticCode::InvalidQueryShape);
      separated(d.keys, [&](const auto &key) {
        if (mssql()) {
          const auto &column=expression(q,key.expression);
          if (column.kind!=ExprKind::Name || column.name.size()!=1 || key.prefixLength || !key.nulls.empty())
            fail("SQL Server index keys require unqualified columns");
        }
        const auto &value = expression(q, key.expression);
        const bool postgresExpression=pg() &&
            !(value.kind == ExprKind::Name && value.name.size() == 1);
        indexExpression(q, key, postgresExpression);
        if (key.prefixLength) {
          put("(");
          expr(q, key.prefixLength);
          put(")");
        }
        if (!key.collation.empty()) {
          put(" COLLATE ");
          put(collationName(key.collation));
        }
        if (!key.operatorClass.empty()) {
          if (key.operatorClass.size() > 2)
            fail("invalid PostgreSQL index operator class", DiagnosticCode::InvalidQueryShape);
          put(" ");
          name(key.operatorClass);
          if (!key.operatorClassOptions.empty()) postgresIndexOptions(key.operatorClassOptions, false);
        } else if (!key.operatorClassOptions.empty())
          fail("operator class options require an operator class", DiagnosticCode::InvalidQueryShape);
        if (key.descending)
          put(" DESC");
        if (!key.nulls.empty()) {
          if (key.nulls != "FIRST" && key.nulls != "LAST")
            fail("invalid NULL ordering");
          put(" NULLS ");
          put(key.nulls);
        }
      });
      put(")");
      if (d.oracleDomainIndex) {
        oracleDomainIndex(q, *d.oracleDomainIndex);
        break;
      }
      if (d.oracleIndex) oracleIndexOptions(*d.oracleIndex);
      if (d.mysqlIndexMethod != TableIndexMethod::Default) {
        if (dialect != Dialect::TiDB || program.sourceDialect != Dialect::TiDB)
          fail("TiDB index methods require an explicit target index mapping");
        put(d.mysqlIndexMethod == TableIndexMethod::Btree ? " USING BTREE" : " USING HASH");
      }
      if (d.mysqlIndexComment) tiDbIndexComment(*d.mysqlIndexComment);
      if (d.mysqlSpecialIndex) mysqlIndexParser(*d.mysqlSpecialIndex);
      if (d.indexScope != IndexScope::Unspecified) {
        if (dialect != Dialect::OceanBase) fail("target cannot preserve OceanBase index scope");
        put(d.indexScope == IndexScope::Local ? " LOCAL" : " GLOBAL");
      }
      if (d.mysqlIndexVisibility) mysqlIndexVisibility(*d.mysqlIndexVisibility);
      if (!d.includeColumns.empty()) {
        put(" INCLUDE (");
        separated(d.includeColumns, [&](const auto &n) { identifier(n); });
        put(")");
      }
      if (d.postgresIndexNullsDistinct)
        put(*d.postgresIndexNullsDistinct ? " NULLS DISTINCT" : " NULLS NOT DISTINCT");
      if (!d.postgresIndexStorage.empty()) {
        put(" WITH");
        postgresIndexOptions(d.postgresIndexStorage, true);
      }
      if (!d.tablespace.empty()) {
        if (!pg() || program.sourceDialect != Dialect::PostgreSQL)
          fail("index TABLESPACE requires native PostgreSQL");
        put(" TABLESPACE ");
        identifier(d.tablespace);
      }
      if (d.predicate && (dialect == Dialect::TiDB || program.sourceDialect == Dialect::TiDB)) {
        tiDbIndexPredicate(q, d.predicate);
      } else if (d.predicate) {
        if (mssql() && !validSqlServerIndexFilter(d.predicate,
            [&](ExprId id)->const ModelExpression & {return expression(q,id);}))
          fail("target SQL Server filtered index cannot preserve this predicate");
        put(" WHERE ");
        expr(q, d.predicate);
      }
      break;
    }
    case ObjectKind::Sequence:
      sequence(q, d);
      break;
    case ObjectKind::Type:
      if (mssql()) {
        if (d.definitions.empty())
          fail("Transact-SQL table types require column definitions", DiagnosticCode::InvalidQueryShape);
        put(" AS TABLE ");
        sqlServerLocalTableDefinition(q, d);
        break;
      }
      if (d.postgresEnumLabels) {
        put(" AS ENUM (");
        separated(*d.postgresEnumLabels, [&](const auto &label) { literal(label.value); });
      } else {
        put(" AS (");
        separated(d.definitions, [&](const auto &field) {
          identifier(field.name);
          put(" ");
          type(field.type);
          if (!field.collation.empty()) {
            put(" COLLATE ");
            name(field.collation);
          }
        });
      }
      put(")");
      break;
    case ObjectKind::TableGroup:
    case ObjectKind::Schema:
    case ObjectKind::Database:
      tableOptions(q, d);
      break;
    case ObjectKind::LoadableFunction:
    case ObjectKind::Column:
    case ObjectKind::Function:
    case ObjectKind::Procedure:
    case ObjectKind::Routine:
    case ObjectKind::Macro:
    case ObjectKind::Timeseries:
    case ObjectKind::Projection:
    case ObjectKind::IgniteZone:
      fail("invalid CREATE object dispatch", DiagnosticCode::InvalidQueryShape);
    }
  } else if (q.kind == StatementKind::Alter) {
    const bool maria = dialect == Dialect::MariaDB, tidb = dialect == Dialect::TiDB;
    put("ALTER ");
    object();
    put(" ");
    if (d.ifExists) {
      if (!pg() && !(oracle() && oracleExistenceGuardObject(d.object)) &&
          !(maria && (d.object == ObjectKind::Table || d.object == ObjectKind::Sequence)))
        fail("target cannot preserve ALTER IF EXISTS for this object");
      put("IF EXISTS ");
    }
    if (d.postgresAlterScope != PgAlterTableScope::Implicit &&
        (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension)))
      fail("ALTER TABLE inheritance scope requires native PostgreSQL");
    if (d.postgresAlterScope == PgAlterTableScope::Only) put("ONLY ");
    name(d.name);
    if (d.damengAutoIncrementStart) {
      if (!dameng() || program.sourceExtension != SqlExtension::Dameng)
        fail("the target cannot preserve the Dameng AUTO_INCREMENT boundary");
      put(" AUTO_INCREMENT=" + std::to_string(*d.damengAutoIncrementStart));
      return;
    }
    if (d.postgresTypeAlter) {
      put(" ");
      std::visit([&](const auto &change) {
        using Change = std::decay_t<decltype(change)>;
        if constexpr (std::is_same_v<Change, PgTypeRename<std::string>>) {
          put("RENAME TO ");
          identifier(change.newName);
        } else if constexpr (std::is_same_v<Change, PgTypeSetSchema<std::string>>) {
          put("SET SCHEMA ");
          identifier(change.schema);
        } else if constexpr (std::is_same_v<Change, BasicPgRoleReference<std::string>>) {
          put("OWNER TO ");
          if (change.name) identifier(*change.name);
          else put(postgresRoleReferenceName(change.kind));
        } else if constexpr (std::is_same_v<Change, PgEnumAlter>) {
          if (change.action == PgEnumValueAction::Rename) {
            if (!change.existing) fail("missing original enum label", DiagnosticCode::InvalidQueryShape);
            put("RENAME VALUE ");
            literal(change.existing->value);
            put(" TO ");
            literal(change.label.value);
          } else {
            put(change.ifNotExists ? "ADD VALUE IF NOT EXISTS " : "ADD VALUE ");
            literal(change.label.value);
            if (change.existing) {
              put(change.action == PgEnumValueAction::InsertBefore ? " BEFORE " : " AFTER ");
              literal(change.existing->value);
            }
          }
        } else {
          separated(change, [&](const auto &attribute) {
            using Action = PgTypeAttributeAction;
            switch (attribute.action) {
            case Action::Add: put("ADD ATTRIBUTE "); break;
            case Action::Drop: put(attribute.ifExists ? "DROP ATTRIBUTE IF EXISTS " : "DROP ATTRIBUTE "); break;
            case Action::Rename: put("RENAME ATTRIBUTE "); break;
            case Action::Retype: put("ALTER ATTRIBUTE "); break;
            }
            identifier(attribute.attribute);
            if (attribute.newName) {
              put(" TO ");
              identifier(*attribute.newName);
            }
            if (attribute.type) {
              put(attribute.action == Action::Retype ? " TYPE " : " ");
              type(*attribute.type);
              if (!attribute.collation.empty()) {
                put(" COLLATE ");
                name(attribute.collation);
              }
            }
            behavior(attribute.behavior);
          });
        }
      }, *d.postgresTypeAlter);
      return;
    }
    if (d.oracleView) {
      const auto &view = *d.oracleView;
      if (view.action == OracleViewAction::ModifyMaterialized) oracleMaterializedOptions(view);
      else {
        put(" ");
        put(oracleViewActionName(view.action));
      }
      return;
    }
    if (d.postgresAlterScope == PgAlterTableScope::Descendants) put(" *");
    if (d.oraclePartitionOperation) {
      oraclePartitionOperation(q, *d.oraclePartitionOperation);
      return;
    }
    if (const auto &link = d.postgresPartitionLink) {
      if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension))
        fail("attach and detach require native PostgreSQL partition semantics");
      if (link->action == PgPartitionLinkAction::CreateChild)
        fail("invalid PostgreSQL partition action", DiagnosticCode::InvalidQueryShape);
      put(link->action == PgPartitionLinkAction::Attach ? " ATTACH PARTITION " : " DETACH PARTITION ");
      name(link->relation);
      if (link->bounds) postgresPartitionBounds(q, *link->bounds);
      if (link->polarSkipConstraintValidation) {
        if (link->action != PgPartitionLinkAction::Attach || !link->bounds ||
            !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::PolarDbSkipPartitionConstraintValidation))
          fail("NOCHECK_CONSTRAINT requires PolarDB partition validation semantics");
        put(" NOCHECK_CONSTRAINT");
      }
      if (link->action == PgPartitionLinkAction::DetachConcurrently) put(" CONCURRENTLY");
      else if (link->action == PgPartitionLinkAction::FinalizeDetach) put(" FINALIZE");
      return;
    }
    if (d.object == ObjectKind::Sequence) {
      sequence(q, d);
      return;
    }
    if (d.object == ObjectKind::Table && d.tiDbTtl && d.actions.empty()) {
      tiDbTtlOptions(q, *d.tiDbTtl);
      return;
    }
    if (d.object == ObjectKind::TableGroup && !d.oceanBaseTableGroupMembers.empty()) {
      if (targetExtension != SqlExtension::OceanBaseOracle)
        fail("adding members to a table group requires the OceanBase Oracle target profile");
      put(" ADD TABLE ");
      separated(d.oceanBaseTableGroupMembers, [&](const auto &member) { name(member.table); });
      return;
    }
    if ((d.object == ObjectKind::Table || d.object == ObjectKind::TableGroup) &&
        !d.distribution.empty() && d.actions.empty()) {
      distributionOptions(d, true);
      return;
    }
    if (d.object != ObjectKind::Table ||
        (d.actions.empty() && !d.partition && !d.partitionOperation && d.mysqlAlterDirectives.empty()))
      fail("unsupported ALTER shape");
    if (!d.actions.empty()) put(" ");
    if (oracle() && d.actions.size() > 1 &&
        std::all_of(d.actions.begin(), d.actions.end(), [](const auto &action) {
          return action.kind == AlterKind::ModifyColumn && action.column;
        })) {
      put("MODIFY (");
      separated(d.actions, [&](const auto &action) { column(q, *action.column, true); });
      put(")");
      return;
    }
    separated(d.actions, [&](const auto &a) {
      switch (a.kind) {
      case AlterKind::ValidateConstraint:
      case AlterKind::RenameConstraint:
      case AlterKind::SetConstraintTiming:
      case AlterKind::SetColumnStorage:
        fail("Aurora DSQL ALTER TABLE action is available for local analysis");
      case AlterKind::PostgresForeignOptions:
        if (!d.postgresForeignTable || a.postgresForeignOptions.empty())
          fail("OPTIONS requires a foreign table", DiagnosticCode::InvalidQueryShape);
        if (a.name) {
          put("ALTER COLUMN ");
          identifier(*a.name);
        }
        postgresForeignOptions(a.postgresForeignOptions, a.name.has_value());
        break;
      case AlterKind::PostgresTriggerMode:
      case AlterKind::PostgresRuleMode:
        if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension))
          fail("trigger and rule firing modes require native PostgreSQL");
        switch (a.fireMode) {
        case PgTableFireMode::Origin: put("ENABLE "); break;
        case PgTableFireMode::Disabled: put("DISABLE "); break;
        case PgTableFireMode::Replica: put("ENABLE REPLICA "); break;
        case PgTableFireMode::Always: put("ENABLE ALWAYS "); break;
        }
        put(a.kind == AlterKind::PostgresRuleMode ? "RULE " : "TRIGGER ");
        if (a.triggerSelector == PgTriggerSelector::All) put("ALL");
        else if (a.triggerSelector == PgTriggerSelector::User) put("USER");
        else {
          if (!a.name) fail("missing PostgreSQL trigger or rule name", DiagnosticCode::InvalidQueryShape);
          identifier(*a.name);
        }
        break;
      case AlterKind::PostgresReplicaIdentity:
        if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension))
          fail("replica identity requires the PostgreSQL logical replication protocol");
        put("REPLICA IDENTITY ");
        switch (a.replicaIdentity) {
        case PgReplicaIdentity::Default: put("DEFAULT"); break;
        case PgReplicaIdentity::Full: put("FULL"); break;
        case PgReplicaIdentity::Nothing: put("NOTHING"); break;
        case PgReplicaIdentity::Index:
          if (!a.name) fail("missing replica identity index name", DiagnosticCode::InvalidQueryShape);
          put("USING INDEX ");
          identifier(*a.name);
          break;
        }
        break;
      case AlterKind::EnableRowSecurity:
      case AlterKind::DisableRowSecurity:
      case AlterKind::ForceRowSecurity:
      case AlterKind::NoForceRowSecurity:
        if (!pg() || program.sourceDialect != dialect)
          fail("row-level security settings require PostgreSQL table security semantics");
        put(a.kind == AlterKind::EnableRowSecurity ? "ENABLE " :
            a.kind == AlterKind::DisableRowSecurity ? "DISABLE " :
            a.kind == AlterKind::ForceRowSecurity ? "FORCE " : "NO FORCE ");
        put("ROW LEVEL SECURITY");
        break;
      case AlterKind::AddColumn:
        if (!a.column)
          fail("ADD missing column", DiagnosticCode::InvalidQueryShape);
        if (a.ifNotExists && !pg() && !maria && !tidb)
          fail("target cannot preserve ADD COLUMN IF NOT EXISTS");
        put(a.ifNotExists ? "ADD COLUMN IF NOT EXISTS " : "ADD ");
        column(q, *a.column);
        break;
      case AlterKind::AddIndex:
        if (!a.index)
          fail("ADD INDEX missing its index definition", DiagnosticCode::InvalidQueryShape);
        if (program.sourceDialect != dialect || !hasFeatureGrammar(program.sourceProfile(), SqlFeature::MySqlAlterIndex))
          fail("ADD INDEX requires a native MySQL-family target");
        if (a.ifNotExists && !mysqlAlterIndexGuard(dialect, a.kind, a.index->unique))
          fail("target cannot preserve ADD INDEX IF NOT EXISTS");
        put("ADD ");
        tableIndex(q, *a.index, a.ifNotExists);
        break;
      case AlterKind::DropIndex:
      case AlterKind::RenameIndex:
      case AlterKind::SetIndexVisibility: {
        if (program.sourceDialect != dialect || !hasFeatureGrammar(program.sourceProfile(), SqlFeature::MySqlAlterIndex))
          fail("index maintenance requires a native MySQL-family target");
        const bool rename = a.kind == AlterKind::RenameIndex;
        const bool visibility = a.kind == AlterKind::SetIndexVisibility;
        if (!a.name || (rename && !a.newName))
          fail("index maintenance needs an index name", DiagnosticCode::InvalidQueryShape);
        put(visibility ? "ALTER INDEX " : rename ? "RENAME INDEX " : "DROP INDEX ");
        if (a.ifExists) {
          if (!mysqlAlterIndexGuard(dialect, a.kind)) fail("target cannot preserve index IF EXISTS");
          put("IF EXISTS ");
        }
        identifier(*a.name);
        if (rename) {
          put(" TO ");
          identifier(*a.newName);
        }
        if (visibility) {
          if (!a.indexVisibility) fail("missing index visibility", DiagnosticCode::InvalidQueryShape);
          mysqlIndexVisibility(*a.indexVisibility);
        }
        break;
      }
      case AlterKind::DropColumn:
        if (!a.name)
          fail("DROP missing column");
        put("DROP COLUMN ");
        if (a.ifExists) {
          if (!pg() && !mssql() && !maria && !tidb)
            fail("target cannot preserve DROP COLUMN IF EXISTS");
          put("IF EXISTS ");
        }
        identifier(*a.name);
        break;
      case AlterKind::SetColumnVisibility:
        if (dialect != Dialect::MySQL || program.sourceDialect != dialect ||
            !a.name || !a.columnVisibility)
          fail("column visibility alteration requires native MySQL");
        put("ALTER COLUMN ");
        identifier(*a.name);
        put(a.columnVisibility->visible ? " SET VISIBLE" : " SET INVISIBLE");
        break;
      case AlterKind::RenameColumn:
        if (!a.name || !a.newName)
          fail("RENAME missing name");
        put("RENAME COLUMN ");
        identifier(*a.name);
        put(" TO ");
        identifier(*a.newName);
        break;
      case AlterKind::RenameTable:
        if (!a.newName)
          fail("RENAME missing new name");
        put("RENAME TO ");
        identifier(*a.newName);
        break;
      case AlterKind::AlterType:
        if (!a.name || !a.type)
          fail("ALTER TYPE missing fields");
        put("ALTER COLUMN ");
        identifier(*a.name);
        put(mssql() ? " " : " TYPE ");
        type(*a.type);
        if (a.value) {
          put(" USING ");
          expr(q, a.value);
        }
        if (a.nullable)
          put(*a.nullable ? " NULL" : " NOT NULL");
        break;
      case AlterKind::SetGenerationExpression:
      case AlterKind::DropGenerationExpression:
        if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension))
          fail("ALTER generation expression requires native PostgreSQL semantics");
        if (!a.name) fail("ALTER generation expression is missing its column");
        put("ALTER COLUMN ");
        identifier(*a.name);
        if (a.kind == AlterKind::SetGenerationExpression) {
          put(" SET EXPRESSION AS (");
          expr(q, a.value);
          put(")");
        } else {
          put(" DROP EXPRESSION");
          if (a.ifExists) put(" IF EXISTS");
        }
        break;
      case AlterKind::SetDefault:
      case AlterKind::DropDefault:
      case AlterKind::SetNotNull:
      case AlterKind::DropNotNull:
        if (!a.name)
          fail("ALTER missing column");
        put("ALTER COLUMN ");
        identifier(*a.name);
        switch (a.kind) {
        case AlterKind::SetDefault:
          if (dialect==Dialect::TiDB && !a.defaultParenthesized) {
            const auto &value=expression(q,a.value);
            const bool literal=value.kind==ExprKind::Number || value.kind==ExprKind::String ||
              value.kind==ExprKind::Null || value.kind==ExprKind::Boolean;
            const bool signedNumber=value.kind==ExprKind::Unary && value.operands.size()==1 &&
              (value.value=="+" || value.value=="-") && expression(q,value.operands.front()).kind==ExprKind::Number;
            if (!literal && !signedNumber) fail("TiDB ALTER DEFAULT expressions require parentheses");
          }
          put(" SET DEFAULT ");
          if (a.defaultParenthesized) put("(");
          expr(q, a.value);
          if (a.defaultParenthesized) put(")");
          break;
        case AlterKind::DropDefault:
          put(" DROP DEFAULT");
          break;
        case AlterKind::SetNotNull:
          put(" SET NOT NULL");
          break;
        default:
          put(" DROP NOT NULL");
        }
        break;
      case AlterKind::AddConstraint:
        if (!a.constraint)
          fail("ADD missing constraint");
        put("ADD ");
        constraint(q, *a.constraint);
        break;
      case AlterKind::DropConstraint:
        if (a.constraint && a.constraint->kind == ConstraintKind::PrimaryKey) {
          put("DROP PRIMARY KEY");
        } else {
          if (!a.name)
            fail("DROP missing constraint");
          put("DROP CONSTRAINT ");
          identifier(*a.name);
        }
        break;
      case AlterKind::ModifyColumn:
        if (!a.column)
          fail("MODIFY missing column");
        put("MODIFY ");
        column(q, *a.column, oracle());
        break;
      case AlterKind::ChangeColumn:
        if (!a.column || !a.name)
          fail("CHANGE missing fields");
        put("CHANGE COLUMN ");
        identifier(*a.name);
        put(" ");
        column(q, *a.column);
        break;
      }
      behavior(a.dropBehavior);
    });
    if (!d.mysqlAlterDirectives.empty()) {
      if (program.sourceDialect != dialect || !hasFeatureGrammar(program.sourceProfile(), SqlFeature::MySqlOnlineDdl))
        fail("online ALTER TABLE controls require the native source engine");
      if (const auto error = mysqlAlterDirectiveError(dialect, {}, d.mysqlAlterDirectives))
        fail(error->message, error->code);
      put(d.actions.empty() ? " " : ", ");
      separated(d.mysqlAlterDirectives, [&](const auto &directive) {
        if (const auto *algorithm = std::get_if<MySqlAlterAlgorithm>(&directive.value)) {
          const auto value = mysqlAlterAlgorithmName(*algorithm);
          if (value.empty()) fail("invalid ALTER TABLE ALGORITHM value", DiagnosticCode::InvalidQueryShape);
          put("ALGORITHM = ");
          put(value);
        } else {
          const auto value = mysqlAlterLockName(std::get<MySqlAlterLock>(directive.value));
          if (value.empty()) fail("invalid ALTER TABLE LOCK value", DiagnosticCode::InvalidQueryShape);
          put("LOCK = ");
          put(value);
        }
      });
    }
    if (d.partition) tablePartition(q, *d.partition);
    if (d.partitionOperation) {
      using Kind = PartitionOperationKind;
      const auto &operation = *d.partitionOperation;
      if (dialect != Dialect::MySQL || program.sourceDialect != Dialect::MySQL)
        fail("partition operation requires explicit mapping for this target");
      put(!d.mysqlAlterDirectives.empty() && operation.kind != Kind::Remove ? ", " : " ");
      put(partitionOperationName(operation.kind));
      const auto emitDefinitions = [&] {
        if (!operation.partitionMethod || operation.definitions.empty())
          fail("partition operation requires definitions");
        const auto &first = operation.definitions.front();
        const auto width = first.values.empty() ? 1 : first.values.front().size();
        partitionDefinitions(q, operation.definitions, *operation.partitionMethod, width, true);
      };
      switch (operation.kind) {
      case Kind::Remove:
        break;
      case Kind::Add:
        if (!operation.definitions.empty()) {
          emitDefinitions();
          break;
        }
        put(" PARTITIONS");
        [[fallthrough]];
      case Kind::Coalesce:
        if (!operation.count || !*operation.count || *operation.count > 8192)
          fail("partition operation requires a valid count");
        put(" " + std::to_string(*operation.count));
        break;
      case Kind::Exchange:
        if (operation.targets.size() != 1 || operation.exchangeTable.empty())
          fail("EXCHANGE PARTITION requires a partition and table");
        put(" ");
        identifier(operation.targets.front());
        put(" WITH TABLE ");
        name(operation.exchangeTable);
        if (operation.validation)
          put(*operation.validation ? " WITH VALIDATION" : " WITHOUT VALIDATION");
        break;
      case Kind::Reorganize:
        if (!operation.targets.empty() || !operation.definitions.empty()) {
          if (operation.targets.empty()) fail("REORGANIZE PARTITION requires existing names");
          put(" ");
          separated(operation.targets, [&](const auto &target) { identifier(target); });
          put(" INTO");
          emitDefinitions();
        }
        break;
      default:
        if (operation.all) {
          if (operation.kind == Kind::Drop) fail("DROP PARTITION requires explicit partition names");
          put(" ALL");
        } else {
          if (operation.targets.empty()) fail("partition operation requires partition names");
          put(" ");
          separated(operation.targets, [&](const auto &target) { identifier(target); });
        }
        if (operation.kind == Kind::DiscardTablespace || operation.kind == Kind::ImportTablespace)
          put(" TABLESPACE");
        break;
      }
    }
  } else if (q.kind == StatementKind::Drop) {
    put("DROP ");
    if (d.temporary)
      put("TEMPORARY ");
    object();
    put(" ");
    if (d.ifExists)
      put("IF EXISTS ");
    if (d.names.empty())
      fail("DROP missing targets");
    std::size_t target = 0;
    separated(d.names, [&](const auto &n) {
      name(n);
      routineIdentity(target++);
    });
    if (!d.indexedTable.empty()) {
      put(" ON ");
      name(d.indexedTable);
    }
    behavior(d.dropBehavior);
    if (d.oracleIndex) oracleIndexOptions(*d.oracleIndex);
    if (d.oracleView && d.oracleView->action == OracleViewAction::PreserveTable) put(" PRESERVE TABLE");
    if (d.purge)
      put(" PURGE");
  } else if (q.kind == StatementKind::Truncate) {
    put("TRUNCATE TABLE ");
    if (d.truncateTargets.empty())
      fail("TRUNCATE missing per-target semantics");
    separated(d.truncateTargets, [&](const auto &target) {
      if (target.only)
        put("ONLY ");
      name(target.name);
      if (target.descendants)
        put(" *");
    });
    if (d.restartIdentity)
      put(*d.restartIdentity ? " RESTART IDENTITY" : " CONTINUE IDENTITY");
    behavior(d.dropBehavior);
    if (d.reuseStorage)
      put(*d.reuseStorage ? " REUSE STORAGE" : " DROP STORAGE");
  } else if (q.kind == StatementKind::Rename) {
    put(mysql() ? "RENAME TABLE " : "RENAME ");
    if (d.renames.empty())
      fail("RENAME missing pairs");
    separated(d.renames, [&](const auto &pair) {
      name(pair.first);
      put(" TO ");
      name(pair.second);
    });
  } else if (q.kind == StatementKind::Comment) {
    if (!pg() && !oracle()) fail("COMMENT ON has no equivalent in the target dialect");
    put("COMMENT ON ");
    object();
    put(" ");
    name(d.name);
    if (d.commentColumn) {
      put(".");
      identifier(*d.commentColumn);
    }
    routineIdentity(0);
    put(" IS ");
    expr(q, d.commentValue);
  } else
    fail("unsupported statement kind");
}
} // namespace
GeneratedSql generateSql(const ModelProgram &model, Dialect target,
                         GenerationOptions options) {
  return generateSql(model, DialectProfile{target}, std::move(options));
}
GeneratedSql generateSql(const ModelProgram &model, DialectProfile target,
                         GenerationOptions options) {
  const bool nativeDialect = target == DialectProfile{Dialect::Derby} || target == DialectProfile{Dialect::Exasol} ||
      target == DialectProfile{Dialect::HsqlDb};
  const bool verifiedNative = nativeDialect && model.sourceProfile() == target && !model.roots.empty() &&
      std::all_of(model.roots.begin(), model.roots.end(), [&](QueryId id) {
        if (!id || id > model.queries.size()) return false;
        const auto &root = model.queries[id - 1];
        if (target.dialect == Dialect::Derby) return bool(root.trigger && root.trigger->derby);
        if (target.dialect == Dialect::Exasol) return bool(root.exasolSkyline);
        return root.kind == StatementKind::Select &&
            std::any_of(root.tables.begin(), root.tables.end(), [](const auto &table) { return bool(table.hsqlDbHistory); });
      });
  if (!verifiedNative && (analysisOnlyProfile(model.sourceProfile()) || analysisOnlyProfile(target))) {
    GeneratedSql result;
    result.diagnostics.push_back({DiagnosticCode::UnsupportedSyntax, {},
                                  "this SQL frontend supports syntax and IR analysis"});
    return result;
  }
  const bool openGaussSource = model.sourceExtension == SqlExtension::OpenGauss;
  const bool openGaussTarget = target.extension == SqlExtension::OpenGauss;
  if (openGaussSource != openGaussTarget) {
    GeneratedSql result;
    result.diagnostics.push_back({DiagnosticCode::UnsupportedSyntax, {},
                                  "openGauss SQL emission requires the native database profile"});
    return result;
  }
  return Printer(model, target, std::move(options)).run();
}
GeneratedSql generateExpression(const ModelProgram &model,QueryId query,ExprId expression,Dialect target,
                                GenerationOptions options,ExpressionColumnResolver columns,
                                ExpressionQueryResolver subqueries) {
  return generateExpression(model, query, expression, DialectProfile{target}, std::move(options),
                            std::move(columns), std::move(subqueries));
}
GeneratedSql generateExpression(const ModelProgram &model,QueryId query,ExprId expression,DialectProfile target,
                                GenerationOptions options,ExpressionColumnResolver columns,
                                ExpressionQueryResolver subqueries) {
  return Printer(model,target,std::move(options),std::move(columns),std::move(subqueries))
      .runExpression(query,expression);
}
GeneratedSql
generateTypeSql(const BasicTypeSpec<std::vector<std::string>> &spec,
                Dialect target) {
  ModelProgram p;
  p.sourceDialect = target;
  return Printer(p, target, {}).runType(spec);
}
} // namespace quesail::sql::compiler
