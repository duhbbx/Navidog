#include "navidog/database_sql.hpp"
#include "navidog/query_plan.hpp"
#include "navidog/query_context.hpp"
#include "navidog/document_commands.hpp"
#include "navidog/sql.hpp"
#include <QUuid>
#include <QDateTime>
#include <QElapsedTimer>
#include <array>
namespace navidog {
namespace {
[[noreturn]] void fail(const QString &text) {
  throw std::runtime_error(text.toStdString());
}
QueryResult checked(Database &db, const QString &text, QueryLimits limits,
                    const Cancellation &cancel,PlanRequestTrace *trace,
                    const BoundQueryStatement* binding = nullptr) {
  if(trace){trace->issued=true;trace->commands.append(text);}
  auto result = binding ? db.executeBound(text, binding->values, limits, cancel) : db.execute(text, limits, cancel);
  if (result.cancelled)
    return result;
  if (!result.error.isEmpty())
    fail(result.error);
  return result;
}

// MariaDB can evaluate sequence expressions when EXPLAIN looks up a const
// table. Sequence advancement is outside the isolated session's transaction.
bool advancesMariaDbSequence(std::string_view statement, const sql::LexResult &lexed) {
  enum class Token { Other, Dot, Next, Value, AdvanceFunction };
  std::array<Token, 2> leading{Token::Other, Token::Other};
  const auto scan = [&](const auto &self, std::string_view source, const sql::LexResult &tokens,
                        bool executableComments) -> bool {
    for (const auto &token : tokens.tokens) {
      auto text = source.substr(token.begin, token.end - token.begin);
      if (token.kind == sql::TokenKind::Comment) {
        const auto prefix = text.substr(0, 4) == "/*M!" ? 4u : text.substr(0, 3) == "/*!" ? 3u : 0u;
        if (executableComments && prefix && text.size() >= prefix + 2 && text.substr(text.size() - 2) == "*/") {
          text = text.substr(prefix, text.size() - prefix - 2);
          while (!text.empty() && text.front() >= '0' && text.front() <= '9') text.remove_prefix(1);
          if (self(self, text, sql::lex(text, sql::Dialect::MySQL), false)) return true;
        }
        continue;
      }
      auto next = Token::Other;
      if (token.kind == sql::TokenKind::Word) {
        const auto word = QString::fromLatin1(text.data(), qsizetype(text.size())).toUpper();
        if (word == "FOR" && leading[0] == Token::Next && leading[1] == Token::Value) return true;
        if (word == "NEXT") next = Token::Next;
        else if (word == "VALUE") next = Token::Value;
        else if ((word == "NEXTVAL" || word == "SETVAL") && leading[1] != Token::Dot)
          next = Token::AdvanceFunction;
      } else if (token.kind == sql::TokenKind::Symbol) {
        if (text == "(" && leading[1] == Token::AdvanceFunction) return true;
        if (text == ".") next = Token::Dot;
      }
      leading = {leading[1], next};
    }
    return false;
  };
  return scan(scan, statement, lexed, true);
}
} // namespace
QueryResult readQueryPlan(const ConnectionProfile &profile, const QString &text,
                          QueryLimits limits, const Cancellation &cancel,
                          const std::function<void()> &connected,
                          const QString &schema,PlanRequestTrace *trace,
                          const BoundQueryStatement* binding) {
  QElapsedTimer elapsed;elapsed.start();
  if(trace){*trace={};trace->connectionName=profile.name;trace->database=profile.database;trace->schema=schema;trace->requestedAtUtc=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);}
  struct Finish {PlanRequestTrace *trace;QElapsedTimer &elapsed;~Finish(){if(trace)trace->elapsedMs=elapsed.elapsed();}} finishTrace{trace,elapsed};
  auto document=[&](QueryResult result){if(trace)trace->received=!result.cancelled && result.error.isEmpty() && !result.rows.isEmpty();return result;};
  // Plan documents are commonly larger than the ordinary cell preview cap.
  limits.maxBytes =
      qBound<qint64>(qint64(1024), limits.maxBytes, qint64(4 * 1024 * 1024));
  limits.maxCellBytes = int(qMin<qint64>(limits.maxBytes, 1024 * 1024));
  limits.maxRows = qBound(1, limits.maxRows, 10000);
  const auto k = profile.driver;
  if (k == DatabaseKind::MongoDb) {
    if (text.size() > 1024 * 1024) fail("执行计划输入超过 1 MiB 上限");
    const auto command = parseDocumentCommand(text);
    if (!command.error.isEmpty()) fail(command.error);
    if (!QStringList{"find", "aggregate", "count", "distinct"}.contains(command.name))
      fail("请选择 find、aggregate、count 或 distinct 命令查看执行计划");
    if (cancel->load()) {
      QueryResult result;
      result.cancelled = true;
      return result;
    }
    auto db = connectDatabase(profile);
    if (trace) trace->serverVersion = db->serverVersion().left(256);
    if (connected) connected();
    return document(checked(*db, "{\"explain\":" + text.trimmed() +
        ",\"verbosity\":\"queryPlanner\"}", limits, cancel, trace));
  }
  const auto dialect = connectionScriptDialect(profile);
  auto bytes = text.toUtf8();
  if(bytes.size()>1024*1024)fail("执行计划输入超过 1 MiB 上限");
  auto spans = sql::splitStatements(
      std::string_view(bytes.constData(), bytes.size()), dialect);
  if (spans.size() != 1 || spans.front().compound)
    fail("请选中一条查询 / 数据操作语句，再查看执行计划");
  auto span = spans.front();
  const auto original = sql::statementSource(
      std::string_view(bytes.constData(), bytes.size()), span, dialect);
  auto statement = QString::fromUtf8(original.data(), int(original.size()));
  auto tokens = sql::lex(original, dialect);
  if (k == DatabaseKind::MariaDB && advancesMariaDbSequence(original, tokens))
    fail("MariaDB 即使在估算计划时也可能推进序列，此语句无法安全获取估算计划");
  QString first;
  for (const auto &token : tokens.tokens) {
    const auto word = original.substr(token.begin, token.end - token.begin);
    if (token.kind != sql::TokenKind::Comment && word != "(") {
      first = QString::fromUtf8(word.data(), qsizetype(word.size())).toUpper();
      break;
    }
  }
  const bool valuesOrTable = first == "TABLE" || first == "VALUES";
  const bool extendedStatement = ((k == DatabaseKind::H2 || isTrinoFamily(k)) && valuesOrTable) ||
      (k == DatabaseKind::CockroachDb && (valuesOrTable || first == "UPSERT"));
  if (!extendedStatement && !QStringList{"SELECT", "WITH", "INSERT", "UPDATE", "DELETE", "MERGE", "REPLACE"}.contains(first))
    fail("执行计划仅支持 SELECT / WITH / INSERT / UPDATE / DELETE / MERGE "
         "等数据语句");
  if (binding) {
    if (binding->index != 0 || binding->original != statement || binding->values.isEmpty() || binding->sql.isEmpty())
      fail("SQL 已变化，请重新绑定参数");
    statement = binding->sql;
  }
  if (cancel->load()) {
    QueryResult result;
    result.cancelled = true;
    return result;
  }
  auto db = connectDatabase(profile);
  if(trace)trace->serverVersion=db->serverVersion().left(256);
  if (connected)
    connected();
  applyQuerySchema(*db, profile, schema, cancel);
  // Historical CockroachDB queries require an implicit statement transaction.
  if (k == DatabaseKind::CockroachDb)
    return document(checked(*db, "EXPLAIN (PLAN, VERBOSE) " + statement, limits, cancel, trace, binding));
  if (k == DatabaseKind::Trino)
    return document(checked(*db, "EXPLAIN (TYPE DISTRIBUTED, FORMAT JSON) " + statement,
                            limits, cancel, trace, binding));
  if (k == DatabaseKind::PrestoSql)
    return document(checked(*db, "EXPLAIN (TYPE DISTRIBUTED, FORMAT TEXT) " + statement,
                            limits, cancel, trace, binding));
  if (k == DatabaseKind::Firebird) {
    if (trace) {
      trace->issued = true;
      trace->genericParameters = binding != nullptr;
      trace->commands << statement << "Firebird isc_info_sql_explain_plan";
    }
    return document(db->readPreparedPlan(statement, limits, cancel));
  }
  db->setAutoCommit(false);
  if (k == DatabaseKind::Dameng) {
    // DM JDBC exposes zero bind slots on EXPLAIN. The native text plan can
    // still describe the original question marks without executing the DML.
    if (first == "MERGE" || binding) {
      if (trace) {
        trace->issued = true;
        trace->genericParameters = binding != nullptr;
        trace->commands << "EXPLAIN " + statement;
      }
      return document(db->readPreparedPlan(statement, limits, cancel));
    }
    return document(checked(*db, "EXPLAIN FOR " + statement, limits, cancel, trace, binding));
  }
  if (k == DatabaseKind::Oracle) {
    const auto id =
        "NAVIDOG_" + QUuid::createUuid().toString(QUuid::Id128).left(16);
    auto planned = checked(
        *db, "EXPLAIN PLAN SET STATEMENT_ID = '" + id + "' FOR " + statement,
        limits, cancel,trace,binding);
    if (planned.cancelled)
      return planned;
    auto result =
        checked(*db,
                "SELECT ID, PARENT_ID, OPERATION, OPTIONS, OBJECT_OWNER, "
                "OBJECT_NAME, COST, CARDINALITY, BYTES, ACCESS_PREDICATES, "
                "FILTER_PREDICATES FROM PLAN_TABLE WHERE STATEMENT_ID = '" +
                    id + "' ORDER BY ID",
                limits, cancel,trace);
    // EXPLAIN PLAN writes only this isolated session's temporary plan table.
    // Discard its rows without committing or touching the query tab's
    // transaction.
    db->transaction(TransactionAction::Rollback, cancellation());
    return document(std::move(result));
  }
  if (k == DatabaseKind::SQLServer) {
    auto setup = checked(*db, "SET SHOWPLAN_XML ON", limits, cancel,trace);
    if (setup.cancelled)
      return setup;
    auto result = checked(*db, statement, limits, cancel,trace,binding);
    // The session is discarded on every path, including cancel/error, so that
    // SHOWPLAN can never leak into a subsequent user query.
    return document(std::move(result));
  }
  if (k == DatabaseKind::SQLite)
    return document(checked(*db, "EXPLAIN QUERY PLAN " + statement, limits, cancel,trace,binding));
  if (k == DatabaseKind::H2)
    return document(checked(*db, "EXPLAIN PLAN FOR " + statement, limits, cancel, trace, binding));
  if (k == DatabaseKind::DuckDb)
    return document(checked(*db, "EXPLAIN (FORMAT JSON) " + statement, limits, cancel, trace,binding));
  if (k == DatabaseKind::ClickHouse) {
    if (first != "SELECT" && first != "WITH")
      fail("ClickHouse 的执行计划视图支持查询语句");
    return document(checked(*db, "EXPLAIN PLAN json=1 " + statement, limits, cancel, trace));
  }
  if (isAnalyticalMySql(k))
    return document(checked(*db, "EXPLAIN " + statement, limits, cancel, trace,binding));
  if (usesNativePostgres(k) || k == DatabaseKind::OpenGauss)
    return document(checked(*db,
                   "EXPLAIN (FORMAT JSON, VERBOSE, COSTS, ANALYZE FALSE) " + statement,
                   limits, cancel,trace,binding));
  if (k == DatabaseKind::TiDB)
    return document(checked(*db, "EXPLAIN FORMAT='row' " + statement, limits, cancel, trace,binding));
  if (navidog::isMySqlFamily(k) || k==DatabaseKind::OceanBaseOracle)
    return document(checked(*db, "EXPLAIN FORMAT=JSON " + statement, limits, cancel,trace,binding));
  fail("当前数据库尚不支持执行计划");
}
} // namespace navidog
