#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/compiler/outline.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include <algorithm>
#include <future>
#include <iostream>
#include <stdexcept>
using namespace quesail::sql::compiler;
void require(bool b, const char *msg) {
  if (!b)
    throw std::runtime_error(msg);
}
ConversionResult good(Dialect a, Dialect b, const std::string &s,
                      ConversionOptions o = {}) {
  auto r = convertSql(a, b, s, o);
  if (!r.ok())
    throw std::runtime_error(r.diagnostics.empty()
                                 ? "no conversion"
                                 : r.diagnostics.front().message+" in "+s);
  require(!r.sql.empty(), "empty success");
  return r;
}
void bad(Dialect a, Dialect b, const std::string &s, ConversionOptions o = {}) {
  auto r = convertSql(a, b, s, o);
  if(r.ok() || r.diagnostics.empty() || !r.sql.empty())
    throw std::runtime_error("unsafe conversion was accepted or partially published: "+s);
}
class EmptyDeployedCatalog final : public CatalogSnapshot {
public:
  std::optional<TableDefinition> findTable(const NameResolutionContext &,
      const std::vector<std::string> &) const override { return {}; }
  bool routineLookupComplete(const NameResolutionContext &,
      const std::vector<std::string> &,bool) const override { return true; }
};
void firebirdRoutineEmission() {
  constexpr auto firebird = Dialect::Firebird;
  const std::string input = "SET TERM ^;\n"
      "CREATE OR ALTER FUNCTION compute(total INT DEFAULT 3) RETURNS INT DETERMINISTIC AS\n"
      "DECLARE VARIABLE current_value TYPE OF COLUMN events.amount;\n"
      "BEGIN\n  SELECT e.amount FROM events e WHERE e.id = :total INTO current_value;\n"
      "  IF (current_value < 0) THEN current_value = 0;\n  RETURN current_value;\nEND^\nSET TERM ;^";
  const auto replay = good(firebird, firebird, input);
  require(replay.sql.find("SET TERM ^;") == 0, "Firebird routine script has no client terminator");
  require(replay.sql.find("TYPE OF COLUMN \"EVENTS\".\"AMOUNT\"") != std::string::npos,
          "Firebird anchored column type changed");
  require(replay.sql.find("DEFAULT 3") != std::string::npos &&
          replay.sql.find("= :\"TOTAL\" INTO \"CURRENT_VALUE\"") != std::string::npos,
          "Firebird function defaults or variables changed");
  require(compileRoutine(firebird, replay.sql).ok(), "generated Firebird function did not reparse");
  const auto block = good(firebird, firebird,
      "EXECUTE BLOCK (p INT = ?) RETURNS (n INT, banner VARCHAR(20)) AS BEGIN "
      "n = p; WHILE (n < 3) DO BEGIN n = n + 1; END banner = 'A^B'; SUSPEND; EXIT; END");
  require(block.sql.find("SET TERM ^nvd0^;") == 0 && block.sql.find(" = ?") != std::string::npos,
          "Firebird block changed the quoting or input marker");
  require(compileRoutine(firebird, block.sql).ok(), "generated Firebird anonymous block did not reparse");
  const std::string script = "-- report\nset term ^;\nexecute block (p int = ?) returns (v int) as "
      "declare probe int = 1; begin "
      "for select 5 as x from rdb$database into :v do begin "
      "if (p > 0) then v = v + probe; else v = 0; suspend; end "
      "end^\nset term ;^\nselect q'{set term ^; -- text}' from rdb$database;";
  const auto formatted = formatSql(firebird, script);
  require(formatted.sql != script && formatted.ok() && formatted.syntaxSupported,
          "Firebird formatter did not accept SET TERM and PSQL");
  require(formatted.sql.find("set term ^;") != std::string::npos &&
          formatted.sql.find("q'{set term ^; -- text}'") != std::string::npos &&
          formatted.sql.find(":v") != std::string::npos && formatted.sql.find("-- report") != std::string::npos,
          "Firebird formatter changed a directive, comment, quoted text, or local binding");
  require(checkSqlScript(firebird, formatted.sql).ok() && formatSql(firebird, formatted.sql).sql == formatted.sql,
          "formatted Firebird script is invalid or unstable");
  const std::string handled = "EXECUTE BLOCK RETURNS (msg VARCHAR(1024)) AS BEGIN "
      "EXCEPTION test_problem USING ('a', 2); WHEN EXCEPTION test_problem, SQLCODE -802 DO "
      "BEGIN msg = RDB$ERROR(MESSAGE); SUSPEND; END WHEN ANY DO EXCEPTION; END";
  const auto handledNative = good(firebird, firebird, handled);
  require(handledNative.sql.find("SQLCODE -802 DO") != std::string::npos &&
          handledNative.sql.find("RDB$ERROR(MESSAGE)") != std::string::npos &&
          compileRoutine(firebird, handledNative.sql).ok(),
          "Firebird exception conditions and contextual expressions must round trip");
  const auto handledFormat = formatSql(firebird, handled);
  require(handledFormat.ok() && handledFormat.sql.find("\n  WHEN ANY DO\n") != std::string::npos &&
          checkSqlScript(firebird, handledFormat.sql).ok() &&
          formatSql(firebird, handledFormat.sql).sql == handledFormat.sql,
          "Firebird exception formatting is invalid or unstable");
  const auto autonomous = good(firebird, firebird,
      "EXECUTE BLOCK AS BEGIN pass_by: WHILE (FALSE) DO BEGIN "
      "IN AUTONOMOUS TRANSACTION DO INSERT INTO error_log VALUES (1); LEAVE pass_by; END END");
  require(autonomous.sql.find("IN AUTONOMOUS TRANSACTION DO") != std::string::npos &&
          autonomous.sql.find("LEAVE \"PASS_BY\"") != std::string::npos &&
          checkSqlScript(firebird, autonomous.sql).ok(), "Firebird loop label or autonomous transaction changed");
  const std::string dynamic =
      "EXECUTE BLOCK RETURNS (result_id INTEGER) AS DECLARE input_id INT = 5; BEGIN "
      "FOR EXECUTE STATEMENT ('SELECT CAST(:item_id AS INTEGER) FROM RDB$DATABASE') "
      "(item_id := :input_id, EXCESS optional_id := 9) WITH COMMON TRANSACTION INTO :result_id "
      "DO SUSPEND; END";
  const auto dynamicNative = good(firebird, firebird, dynamic);
  require(dynamicNative.sql.find("FOR EXECUTE STATEMENT (") != std::string::npos &&
          dynamicNative.sql.find("EXCESS OPTIONAL_ID := 9") != std::string::npos &&
          dynamicNative.sql.find("WITH COMMON TRANSACTION") != std::string::npos &&
          compileRoutine(firebird, dynamicNative.sql).ok(), "Firebird dynamic loop must round trip");
  const auto dynamicFormat = formatSql(firebird, dynamic);
  require(dynamicFormat.ok() && dynamicFormat.syntaxSupported &&
          checkSqlScript(firebird, dynamicFormat.sql).ok() &&
          formatSql(firebird, dynamicFormat.sql).sql == dynamicFormat.sql,
          "Firebird dynamic SQL formatting is invalid or unstable");
  bad(firebird, Dialect::PostgreSQL, input);
  bad(firebird, Dialect::PostgreSQL, dynamic);
  const std::string arrayDefinition =
      "CREATE TABLE shipment (id INT, bins INT[-2:0,3:5], amounts DECIMAL(18,3)[4]);";
  const auto generatedArray = good(firebird, firebird, arrayDefinition);
  require(generatedArray.sql.find("[-2:0, 3:5]") != std::string::npos &&
          generatedArray.sql.find("[1:4]") != std::string::npos &&
          checkSqlScript(firebird, generatedArray.sql).ok(),
          "Firebird array declarations must preserve explicit and implicit bounds");
  const std::string arrayElement = "SELECT s.bins[-2,3] FROM shipment s;";
  const auto generatedElement = good(firebird, firebird, arrayElement);
  require(generatedElement.sql.find(", 3]") != std::string::npos &&
          checkSqlScript(firebird, generatedElement.sql).ok(),
          "Firebird multidimensional subscripts must share one bracket pair");
  bad(firebird, Dialect::PostgreSQL, arrayDefinition);
  bad(firebird, Dialect::PostgreSQL, arrayElement);
  bad(Dialect::PostgreSQL, firebird, "SELECT bins[2][3] FROM shipment;");
}

void firebirdSessionEmission() {
  constexpr auto fb = Dialect::Firebird;
  const std::string input = "set decfloat round half_even; set decfloat traps to overflow, division_by_zero, overflow; "
      "set decfloat traps to; alter session reset;";
  const auto converted = good(fb, fb, input);
  require(converted.sql.find("SET DECFLOAT TRAPS TO DIVISION_BY_ZERO, OVERFLOW;") != std::string::npos &&
          converted.sql.find("SET DECFLOAT TRAPS TO;") != std::string::npos &&
          converted.sql.find("ALTER SESSION RESET;") != std::string::npos, "Firebird session SQL changed an effective setting");
  const auto pretty = formatSql(fb, input);
  require(pretty.ok() && pretty.syntaxSupported && pretty.sql.find("ROUND HALF_EVEN") != std::string::npos &&
          checkSqlScript(fb, pretty.sql).ok(), "Firebird session SQL failed formatting or recheck");
  const auto block = good(fb, fb, "EXECUTE BLOCK RETURNS (mode_name VARCHAR(20)) AS BEGIN "
      "SET DECFLOAT ROUND FLOOR; mode_name = RDB$GET_CONTEXT('SYSTEM','DECFLOAT_ROUND'); SUSPEND; END");
  require(block.sql.find("SET DECFLOAT ROUND FLOOR;") != std::string::npos && compileRoutine(fb, block.sql).ok(),
          "Firebird session statement was lost inside a generated anonymous block");
  bad(fb, Dialect::PostgreSQL, input);
  bad(fb, Dialect::PostgreSQL, "SELECT 0xFFFFFFFF FROM RDB$DATABASE;");
  ConversionOptions older;
  older.targetLanguage.emplace().nativeProductVersion = parseEngineVersion("3.0.13");
  bad(fb, fb, input, older);
  ConversionOptions newer;
  newer.language.nativeProductVersion = parseEngineVersion("3.0.13");
  newer.targetLanguage.emplace().nativeProductVersion = parseEngineVersion("5.0.4");
  good(fb, fb, "SELECT CAST(1 AS FLOAT(8)) FROM RDB$DATABASE;", newer);
  bad(fb, fb, "SELECT CAST(1 AS BIGINT) / 2 FROM RDB$DATABASE;", newer);
  bad(fb, fb, "SELECT SUM(CAST(1 AS BIGINT)) FROM RDB$DATABASE;", newer);
}

void polarDbPartitionAttach() {
  constexpr auto pg = Dialect::PostgreSQL;
  const auto polar = parseDialectProfile("polardb-postgres");
  require(polar && polar->dialect == pg && polar->extension == SqlExtension::PolarDbPostgres,
          "PolarDB PostgreSQL did not retain its vendor grammar profile");
  ConversionOptions native;
  native.language.extension = polar->extension;
  native.language.postgresMajor = 17;
  native.targetLanguage = native.language;
  const std::string attach = "alter table ops.events attach partition ops.january "
      "for values from (1) to (2) nocheck_constraint;";
  const auto parsed = compile(pg, attach, native.language);
  require(parsed->ok() && parsed->model.front().ddl->postgresPartitionLink->polarSkipConstraintValidation,
          "PolarDB partition validation option was not represented in the model");
  const auto range = *parsed->model.front().ddl->postgresPartitionLink->polarSkipConstraintValidation;
  require(attach.substr(range.begin, range.end - range.begin) == "nocheck_constraint" &&
          dumpAST(*parsed).find("polarSkipConstraintValidation") != std::string::npos,
          "PolarDB validation option lost its original token and AST range");
  const auto converted = good(pg, pg, attach, native);
  require(converted.sql.find("FOR VALUES FROM (1) TO (2) NOCHECK_CONSTRAINT") != std::string::npos,
          "PolarDB generated SQL changed the partition constraint policy");
  FormatOptions formatting;
  formatting.language = native.language;
  const auto formatted = formatSql(pg, attach, {}, formatting);
  require(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("NOCHECK_CONSTRAINT") != std::string::npos &&
          formatSql(pg, formatted.sql, {}, formatting).sql == formatted.sql,
          "PolarDB partition format was invalid or unstable");
  const auto standard = compile(pg, attach);
  require(!standard->ok() && standard->diagnostics.front().range.begin == range.begin,
          "standard PostgreSQL accepted the vendor option or reported the wrong source location");
  const std::string enable = "SET polar_enable_skip_partition_constraint_check TO on;";
  const auto enabled = good(pg, pg, enable + " " + attach, native);
  require(enabled.sql.find("NOCHECK_CONSTRAINT") != std::string::npos &&
          enabled.sql.find("polar_enable_skip_partition_constraint_check") != std::string::npos,
          "PolarDB conversion lost the session prerequisite of unchecked attachment");
  const std::string disabled = "SET polar_enable_skip_partition_constraint_check TO off; " + attach;
  const auto rejected = convertSql(pg, pg, disabled, native);
  require(!rejected.ok() && rejected.sql.empty() && !rejected.diagnostics.empty() &&
          rejected.diagnostics.front().code == DiagnosticCode::InvalidQueryShape &&
          rejected.diagnostics.front().range.begin == disabled.find("nocheck_constraint"),
          "PolarDB conversion ignored the effective disabled validation switch or lost the source token");
  native.targetLanguage->extension = SqlExtension::None;
  bad(pg, pg, attach, native);
  bad(pg, pg, enable, native);
  good(pg, pg, "ALTER TABLE ops.events ATTACH PARTITION ops.january FOR VALUES FROM (1) TO (2);", native);
  native.targetLanguage->extension = polar->extension;
  native.targetLanguage->postgresMajor = 16;
  bad(pg, pg, attach, native);
  native.targetLanguage->postgresMajor = 17;
  good(pg, pg, "CREATE TABLE events (id int, payload jsonb); "
      "SELECT DISTINCT ON (id) id FROM events WHERE payload ? 'kind' ORDER BY id; "
      "EXPLAIN (FORMAT JSON) SELECT id FROM events;", native);
}

void postgresSystemSettings() {
  constexpr auto pg = Dialect::PostgreSQL;
  ConversionOptions polar;
  polar.language.extension = SqlExtension::PolarDbPostgres;
  polar.language.postgresMajor = 17;
  polar.targetLanguage = polar.language;
  const std::string input = "alter system for cluster reload force set statement_timeout to '2900ms';";
  const auto parsed = compile(pg, input, polar.language);
  require(parsed->ok() && dumpAST(*parsed).find("\"system\"") != std::string::npos &&
          dumpModel(*parsed).find("\"force\"") != std::string::npos,
          "PolarDB ALTER SYSTEM options were not represented in the AST and IR");
  const auto &statement = parsed->model.front();
  const auto &scope = statement.postgresRuntimeSetting->system;
  require(scope && scope->cluster && scope->reload && scope->force &&
          parsed->source.slice(*scope->cluster) == "for cluster" &&
          statement.transactionEffect == TransactionEffect::ForbiddenInTransaction,
          "PolarDB cluster scope lost the source range or transaction policy");
  const auto replay = good(pg, pg, input, polar);
  require(replay.sql.find("ALTER SYSTEM FOR CLUSTER RELOAD FORCE SET") == 0 &&
          compile(pg, replay.sql, polar.language)->ok(), "generated PolarDB settings changed scope");
  FormatOptions formatting;
  formatting.language = polar.language;
  const auto formatted = formatSql(pg, input, {}, formatting);
  require(formatted.ok() && formatted.syntaxSupported &&
          formatted.sql.find("ALTER SYSTEM FOR CLUSTER RELOAD FORCE SET") == 0 &&
          formatSql(pg, formatted.sql, {}, formatting).sql == formatted.sql,
          "PolarDB setting formatting lost an option or changed on reformat");
  const auto outline = outlineSql(pg, input, polar.language);
  require(outline.roots.size() == 1 && outline.roots.front().label == "ALTER SYSTEM SET" &&
          outline.roots.front().children.size() == 4, "ALTER SYSTEM outline lost its option and parameter ranges");
  require(!compile(pg, input)->ok(), "PostgreSQL accepted PolarDB system options");
  polar.targetLanguage->postgresMajor = 15;
  good(pg, pg, input, polar);
  polar.targetLanguage->postgresMajor = 11;
  bad(pg, pg, input, polar);
  polar.targetLanguage->extension = SqlExtension::None;
  polar.targetLanguage->postgresMajor = 17;
  bad(pg, pg, input, polar);
  bad(pg, pg, "ALTER SYSTEM RESET statement_timeout;", polar);
  require(good(pg, pg, "ALTER SYSTEM SET search_path TO public, 'app,west'; ALTER SYSTEM RESET ALL;").sql.find(
              "ALTER SYSTEM RESET ALL") != std::string::npos, "PostgreSQL persistent list or reset did not round trip");
}

void trinoPreparedEmission() {
  constexpr auto trino = Dialect::Trino;
  const auto immediate = good(trino, trino,
      "EXECUTE IMMEDIATE 'SELECT CAST(? AS BIGINT), ''quoted''' USING 42;");
  require(immediate.sql.find("EXECUTE IMMEDIATE '") == 0 &&
          checkSqlScript(trino, immediate.sql).ok(), "Trino dynamic SQL literal must round trip");
  const auto erroneous = checkSqlScript(trino, "EXECUTE IMMEDIATE 'SELECT 1;';");
  require(!erroneous.ok() && !erroneous.diagnostics.empty() &&
          erroneous.diagnostics.front().range.begin == 27,
          "Trino dynamic syntax errors must point inside the literal");
  const std::string session = "PREPARE Report FROM SELECT CAST(? AS BIGINT) AS value; "
      "PREPARE report FROM SELECT 99; DESCRIBE INPUT Report; DESCRIBE OUTPUT Report; "
      "EXECUTE Report USING abs(-17); EXECUTE report; "
      "EXPLAIN (TYPE VALIDATE) EXECUTE Report USING 1; DEALLOCATE PREPARE Report;";
  for (auto extension : {SqlExtension::None, SqlExtension::PrestoSql}) {
    ConversionOptions options;
    options.language.extension = extension;
    options.targetLanguage = options.language;
    const auto converted = convertSql(trino, trino, session, options);
    require(converted.ok() && converted.sql.find("PREPARE \"Report\" FROM SELECT") != std::string::npos &&
            converted.sql.find("DESCRIBE INPUT \"Report\"") != std::string::npos &&
            checkSqlScript(trino, converted.sql, options.language).ok(),
            "Trino-family prepared statements lost their handles or inline statements");
    const auto formatted = formatSql(trino, session, {}, {options.language});
    require(formatted.ok() && formatted.sql.find("FROM\n  SELECT") != std::string::npos &&
            checkSqlScript(trino, formatted.sql, options.language).ok(), "unable to format a Trino-family PREPARE body");
    require(!checkSqlScript(trino,
        "PREPARE report FROM SELECT ?; EXECUTE report;", options.language).ok(), "missed prepared arity error");
    require(!checkSqlScript(trino,
        "PREPARE report FROM SELECT 1; PREPARE report FROM SELECT ?; EXECUTE report;",
        options.language).ok(), "PREPARE did not replace the handle");
    require(!checkSqlScript(trino, "PREPARE report FROM SELECT 1; DEALLOCATE PREPARE report; "
        "DESCRIBE OUTPUT report;", options.language).ok(), "DESCRIBE referenced a deallocated prepared handle");
  }
}
void trinoDdlEmission() {
  constexpr auto trino = Dialect::Trino;
  const std::string source = "CREATE TABLE base (id BIGINT); "
      "CREATE TABLE composed (preface VARCHAR, LIKE base INCLUDING PROPERTIES, tail BOOLEAN COMMENT 'done') "
      "COMMENT 'snapshot' WITH (format = 'ORC'); "
      "CREATE TABLE empty_result (row_key) AS SELECT id FROM composed WITH NO DATA; "
      "CREATE OR REPLACE VIEW report COMMENT 'Summary' SECURITY INVOKER AS SELECT row_key FROM empty_result;";
  for (auto extension : {SqlExtension::None, SqlExtension::PrestoSql}) {
    ConversionOptions options;
    options.language.extension = extension;
    options.targetLanguage = options.language;
    const auto emitted = convertSql(trino, trino, source, options);
    require(emitted.ok(), "native Trino-family DDL did not convert");
    require(emitted.sql.find("LIKE \"base\" INCLUDING PROPERTIES") != std::string::npos &&
            emitted.sql.find("\"row_key\") AS SELECT") != std::string::npos &&
            emitted.sql.find("WITH NO DATA") != std::string::npos &&
            emitted.sql.find("COMMENT 'Summary' SECURITY INVOKER") != std::string::npos &&
            checkSqlScript(trino, emitted.sql, options.language).ok(),
            "Trino-family DDL lost table attributes or inherited columns");
    require(!checkSqlScript(trino, "CREATE TABLE base (id BIGINT); "
            "CREATE TABLE collision (id INT, LIKE base);", options.language).ok(),
            "Trino LIKE failed to validate duplicate copied columns");
  }
  bad(trino, Dialect::PostgreSQL, "CREATE TABLE t (n BIGINT) WITH (format = 'ORC');");
}
void duckDbMacroEmission() {
  constexpr auto pg = Dialect::PostgreSQL;
  LanguageOptions language;
  language.extension = SqlExtension::DuckDb;
  const DialectProfile duck{pg, language.extension};
  const std::string input =
      "CREATE FUNCTION ScAlE(X INT, offset_value := 2) AS X + offset_value;\n"
      "CREATE TEMP MACRO t(x) AS TABLE (SELECT x AS MixedCase);\n"
      "DROP FUNCTION t;";
  require(!compile(pg, input)->ok(), "PostgreSQL accepted DuckDB macro syntax");
  const auto source = compile(pg, input, language);
  require(source->ok() && source->model.roots.size() == 3, "DuckDB macro IR was not built");
  const auto emitted = generateSql(source->model, duck);
  require(emitted.ok() && compile(pg, emitted.sql, language)->ok(),
          "native macro emission did not reparse");
  require(emitted.sql.find("\"ScAlE\"(\"X\" INT") != std::string::npos &&
          emitted.sql.find("AS \"MixedCase\"") != std::string::npos,
          "native macro emission changed identifiers");
  ConversionOptions options;
  options.language = language;
  options.targetLanguage = language;
  good(pg, pg, input, options);
  good(pg, pg, "CREATE MACRO half(x INT) AS x // 2;", options);
  options.language.duckDbIntegerDivision = true;
  options.targetLanguage->duckDbIntegerDivision = false;
  bad(pg, pg, "CREATE MACRO half(x INT) AS x / 2;", options);
  good(pg, pg, "CREATE MACRO half(x INT) AS x // 2;", options);
  options.targetLanguage.reset();
  bad(pg, pg, input, options);
  bad(pg, Dialect::MySQL, input, options);
}
void standardTrimConversion() {
  constexpr auto pg = Dialect::PostgreSQL, my = Dialect::MySQL, ora = Dialect::Oracle;
  const auto trimmed = good(pg, my, "SELECT TRIM(LEADING 'x' FROM 'xxaxy') AS result");
  require(trimmed.sql.find("TRIM(LEADING 'x' FROM 'xxaxy')") != std::string::npos,
          "single-character TRIM conversion lost the trim direction");
  require(std::any_of(trimmed.changes.begin(), trimmed.changes.end(), [](const auto &change) {
    return change.kind == ConversionChangeKind::TrimSyntax;
  }), "TRIM conversion did not report its rewrite");
  good(my, pg, "SELECT TRIM(BOTH 'x' FROM 'xxaxyxx') AS result");
  good(pg, ora, "SELECT TRIM(LEADING 'x' FROM 'xxaxy') AS result");
  bad(pg, ora, "SELECT TRIM(BOTH 'x' FROM 'xxxx') AS result");
  bad(pg, my, "SELECT TRIM(BOTH 'ab' FROM 'baxyaba') AS result");
  bad(pg, my, "SELECT TRIM(LEADING 'x' FROM 'xxaxy')");
}
void nativeNullSafeComparisons() {
  constexpr auto pg = Dialect::PostgreSQL, my = Dialect::MySQL, sql = Dialect::SQLServer, sqlite = Dialect::SQLite;
  const auto distinct = good(pg, my, "SELECT 1 WHERE NOT (NULL IS DISTINCT FROM -7)");
  require(distinct.sql.find("<=>") != std::string::npos && distinct.sql.find("IS DISTINCT") == std::string::npos,
          "MySQL NULL-safe comparison was not emitted");
  require(std::any_of(distinct.changes.begin(), distinct.changes.end(), [](const auto &change) {
    return change.kind == ConversionChangeKind::NullSafeComparison && change.before == "IS DISTINCT FROM";
  }), "NULL-safe comparison must appear in the conversion details");
  const auto opposite = good(my, pg, "SELECT CASE WHEN 5 <=> NULL THEN 1 ELSE 2 END AS result");
  require(opposite.sql.find("IS NOT DISTINCT FROM") != std::string::npos,
          "PostgreSQL NULL-safe equality was not emitted");
  const auto toSqlite = good(pg, sqlite, "SELECT 1 WHERE 7 IS DISTINCT FROM 9");
  require(toSqlite.sql.find(" IS NOT ") != std::string::npos, "SQLite should use its equivalent short operator");
  good(sqlite, my, "SELECT 1 WHERE (-7 IS NOT -9) AND (7 IS 7)");
  good(pg, sql, "SELECT 1 WHERE NULL IS NOT DISTINCT FROM NULL");
  good(sql, my, "SELECT 1 WHERE NULL IS DISTINCT FROM 7");
  for (auto dialect : {Dialect::MariaDB, Dialect::TiDB, Dialect::OceanBase})
    good(pg, dialect, "SELECT 1 WHERE NULL IS DISTINCT FROM -12");

  const auto integer = std::make_shared<const SqlType>(*catalogTypeFromText(pg, "int4"));
  const auto text = std::make_shared<const SqlType>(*catalogTypeFromText(pg, "text"));
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "public", "jobs", {
    {"id", ValueType::Integer, integer}, {"parent", ValueType::Integer, integer}, {"note", ValueType::String, text}
  }});
  ConversionOptions fromPg;
  fromPg.names = {"app", "public", pg};
  fromPg.catalog = &catalog;
  good(pg, my, "SELECT l.id FROM jobs l JOIN jobs r ON l.parent IS NOT DISTINCT FROM r.parent", fromPg);
  good(pg, my, "UPDATE jobs SET id=17 WHERE parent IS DISTINCT FROM 8", fromPg);
  bad(pg, my, "SELECT id FROM jobs WHERE note IS NOT DISTINCT FROM 'abc'", fromPg);
  bad(pg, my, "SELECT id IS DISTINCT FROM parent FROM jobs", fromPg);
  bad(pg, my, "SELECT 1 WHERE untyped_a IS DISTINCT FROM untyped_b");
  bad(pg, my, "SELECT 1 WHERE 1.25 IS DISTINCT FROM 1.5");
  bad(pg, Dialect::Oracle, "SELECT 1 WHERE NULL IS DISTINCT FROM 2");
  ConversionOptions olderTarget;
  olderTarget.targetLanguage.emplace().sqlServerMajor = 15;
  const auto older = good(pg, sql, "SELECT 1 WHERE 2 IS DISTINCT FROM NULL", olderTarget);
  require(older.sql.find("IS NOT NULL") != std::string::npos && older.sql.find("DISTINCT FROM") == std::string::npos,
          "literal NULL comparison should lower to a single test");
  LanguageOptions oldSqlServer;
  oldSqlServer.sqlServerMajor = 15;
  require(compile(sql, older.sql, oldSqlServer)->ok(), "lowered predicate is invalid in SQL Server 2019");
  olderTarget.names = fromPg.names;
  olderTarget.catalog = &catalog;
  const auto known = good(pg, sql, "SELECT id FROM jobs WHERE NOT (parent IS DISTINCT FROM 8)", olderTarget);
  require(known.sql.find("<> 8") != std::string::npos && known.sql.find("IS NULL") != std::string::npos,
          "comparison with one constant should retain two-valued negation");
  const auto pair = good(pg, sql, "SELECT l.id FROM jobs l JOIN jobs r ON l.parent IS NOT DISTINCT FROM r.parent", olderTarget);
  require(pair.sql.find("IS NOT NULL") != std::string::npos && pair.sql.find("IS NULL") != std::string::npos,
          "nullable join equality needs explicit NULL and non-NULL cases");
  good(pg, sql, "SELECT CASE WHEN NOT (id IS DISTINCT FROM parent) THEN 1 ELSE 0 END FROM jobs", olderTarget);
  good(my, sql, "SELECT 1 WHERE NOT (NULL <=> -9223372036854775808)", olderTarget);
  good(sqlite, sql, "SELECT 1 WHERE (-7 IS NOT -9) OR (NULL IS NULL)", olderTarget);
  good(sql, sql, "SELECT 1 WHERE 2 IS NOT DISTINCT FROM 4", olderTarget);
  bad(pg, sql, "SELECT id FROM jobs WHERE note IS DISTINCT FROM 'abc'", olderTarget);
  bad(pg, sql, "SELECT id IS DISTINCT FROM parent FROM jobs", olderTarget);
  bad(pg, sql, "SELECT id FROM jobs WHERE CAST(id + id AS INTEGER) IS DISTINCT FROM parent", olderTarget);
  olderTarget.targetLanguage->limits.nodes = 10;
  const auto bounded = convertSql(pg, sql, "SELECT id FROM jobs WHERE id IS NOT DISTINCT FROM parent", olderTarget);
  require(!bounded.ok(), "legacy comparison lowering must obey the target node budget");
  require(!compile(sql, "SELECT 1 WHERE NULL IS DISTINCT FROM 2", oldSqlServer)->ok(),
          "SQL Server 2019 parser accepted a 2022 comparison");
}
void oraclePostgresWindowTransfers() {
  constexpr auto pg = Dialect::PostgreSQL;
  constexpr auto ora = Dialect::Oracle;
  const auto pgInt = std::make_shared<const SqlType>(*catalogTypeFromText(pg, "integer"));
  const auto oraInt = std::make_shared<const SqlType>(*catalogTypeFromText(ora, "NUMBER(9,0)"));
  const auto text = std::make_shared<const SqlType>(*catalogTypeFromText(pg, "text"));
  MemoryCatalog catalog;
  catalog.tables.push_back({"source_pg", "public", "events", {
      {"id", ValueType::Integer, pgInt}, {"v", ValueType::Integer, pgInt},
      {"group_id", ValueType::Integer, pgInt}, {"text_key", ValueType::String, text}}});
  catalog.tables.push_back({"source_ora", "APP", "events", {
      {"id", ValueType::Decimal, oraInt}, {"v", ValueType::Decimal, oraInt},
      {"group_id", ValueType::Decimal, oraInt}}});
  ConversionOptions fromPg;
  fromPg.catalog = &catalog;
  fromPg.names = {"source_pg", "public", pg};
  fromPg.language.postgresMajor = 19;
  ConversionOptions fromOra;
  fromOra.catalog = &catalog;
  fromOra.names = {"source_ora", "APP", ora};
  fromOra.targetLanguage.emplace().postgresMajor = 19;
  for (const auto *function : {
          "LEAD(\"v\",2,-17) IGNORE NULLS OVER (PARTITION BY \"group_id\" ORDER BY \"id\")",
          "LAG(\"v\",0,NULL) RESPECT NULLS OVER (ORDER BY \"id\")",
          "FIRST_VALUE(\"v\") IGNORE NULLS OVER (ORDER BY \"id\" ROWS BETWEEN 1 PRECEDING AND 2 FOLLOWING)",
          "LAST_VALUE(\"v\") RESPECT NULLS OVER (ORDER BY \"id\" ROWS UNBOUNDED PRECEDING)",
          "NTH_VALUE(\"v\",2) IGNORE NULLS OVER (ORDER BY \"id\" ROWS UNBOUNDED PRECEDING)"}) {
    const auto sql = std::string("SELECT ") + function + " AS picked FROM \"events\"";
    for (const auto source : {pg, ora}) {
      const auto target = source == pg ? ora : pg;
      const auto result = good(source, target, sql, source == pg ? fromPg : fromOra);
      const auto mode = sql.find("IGNORE NULLS") != std::string::npos ? "IGNORE NULLS" : "RESPECT NULLS";
      require(result.sql.find(mode) != std::string::npos, "window null treatment changed during native transfer");
    }
  }
  const auto qualified = good(pg, ora, "SELECT pg_catalog.lead(v) IGNORE NULLS OVER w AS next_v "
      "FROM events WINDOW w AS (ORDER BY id)", fromPg);
  require(qualified.sql.find("pg_catalog") == std::string::npos &&
              std::any_of(qualified.changes.begin(), qualified.changes.end(), [](const auto &change) {
                return change.kind == ConversionChangeKind::Qualifier;
              }), "source routine qualifier remained on the converted builtin");
  const auto direction = good(ora, pg, "SELECT NTH_VALUE(\"v\", 2) FROM FIRST IGNORE NULLS "
      "OVER (ORDER BY \"id\" ROWS UNBOUNDED PRECEDING) FROM \"events\"", fromOra);
  require(direction.sql.find("FROM FIRST") == std::string::npos &&
              std::any_of(direction.changes.begin(), direction.changes.end(), [](const auto &change) {
                return change.kind == ConversionChangeKind::WindowValuePosition;
              }), "implicit NTH_VALUE direction was not recorded");
  for (const auto *function : {
          "LEAD(v,-1) IGNORE NULLS OVER (ORDER BY id)",
          "LEAD(v,0) IGNORE NULLS OVER (ORDER BY id)",
          "LEAD(v,id) IGNORE NULLS OVER (ORDER BY id)",
          "LEAD(v,1,2147483648) IGNORE NULLS OVER (ORDER BY id)",
          "FIRST_VALUE(v) IGNORE NULLS OVER (ORDER BY id)",
          "FIRST_VALUE(v) IGNORE NULLS OVER (ORDER BY text_key ROWS UNBOUNDED PRECEDING)"})
    bad(pg, ora, std::string("SELECT ") + function + " FROM events", fromPg);
  bad(pg, ora, "SELECT LEAD(v) IGNORE NULLS OVER (ORDER BY id) FROM missing", fromPg);
  good(pg, ora, "SELECT LEAD(42) IGNORE NULLS OVER (ORDER BY 1) FROM missing", fromPg);
  fromOra.targetLanguage->postgresMajor = 18;
  const auto tooOld = convertSql(ora, pg, "SELECT LAG(\"v\") IGNORE NULLS OVER (ORDER BY \"id\") FROM \"events\"", fromOra);
  require(!tooOld.ok() && tooOld.sql.empty() && !tooOld.diagnostics.empty() &&
              tooOld.diagnostics.front().code == DiagnosticCode::UnsupportedVersion,
          "PostgreSQL 18 accepted Oracle IGNORE NULLS");
  const auto defaultMode = good(ora, pg, "SELECT LAG(\"v\") RESPECT NULLS OVER (ORDER BY \"id\") FROM \"events\"", fromOra);
  require(defaultMode.sql.find("RESPECT NULLS") == std::string::npos,
          "PostgreSQL 18 received an explicit NULL modifier");
}

void oracleReverseWindowPosition() {
  constexpr auto ora = Dialect::Oracle, pg = Dialect::PostgreSQL;
  const auto numeric = std::make_shared<const SqlType>(*catalogTypeFromText(ora, "NUMBER(9,0)"));
  MemoryCatalog catalog;
  TableDefinition definition;
  definition.database = "source_ora";
  definition.schema = "APP";
  definition.name = "events";
  definition.columns = {{"id", ValueType::Decimal, numeric}, {"v", ValueType::Decimal, numeric},
                        {"group_id", ValueType::Decimal, numeric}};
  definition.primaryKeyKnown = true;
  definition.primaryKey = {"group_id", "id"};
  catalog.tables.push_back(std::move(definition));
  ConversionOptions options;
  options.catalog = &catalog;
  options.names = {"source_ora", "APP", ora};
  options.targetLanguage.emplace().postgresMajor = 19;
  const std::string prefix = "SELECT NTH_VALUE(\"v\",2) FROM LAST IGNORE NULLS "
                             "OVER (PARTITION BY \"group_id\" ORDER BY \"group_id\", \"id\" DESC NULLS LAST ";
  const std::string suffix = ") AS picked FROM \"events\"";
  const auto translated = good(ora, pg, prefix + "ROWS BETWEEN 1 PRECEDING AND 2 FOLLOWING" + suffix, options);
  require(translated.sql.find("FROM LAST") == std::string::npos &&
              std::any_of(translated.changes.begin(), translated.changes.end(), [](const auto &change) {
                return change.kind == ConversionChangeKind::WindowValuePosition &&
                       change.before == "FROM LAST" && change.after.find("ROWS") != std::string::npos;
              }), "reversing the window was absent from the conversion report");
  const auto parsed = compile(pg, translated.sql, *options.targetLanguage);
  require(parsed->ok(), "reversed window failed target parsing");
  const auto &q = parsed->model.front();
  const auto &window = q.expressions.at(q.projections.front().expression);
  require(window.window && window.windowNullTreatment && !window.windowValuePosition &&
          window.windowNullTreatment->mode == WindowNullTreatment::Ignore, "reverse transfer lost NULL policy");
  const auto &spec = *window.window;
  require(spec.ordering.size() == 2 && spec.ordering[0].descending &&
              !spec.ordering[1].descending && spec.ordering[1].nulls == "FIRST" &&
              spec.start == WindowBound::Preceding && spec.end == WindowBound::Following &&
              q.expressions.at(window.operands.at(window.operands.size()-2)).value == "2" &&
              q.expressions.at(window.operands.back()).value == "1",
          "reversed frame bounds, order keys or explicit NULL placement are wrong");
  const auto shortFrame = good(ora, pg, prefix + "ROWS 3 PRECEDING" + suffix, options);
  require(shortFrame.sql.find("ROWS BETWEEN CURRENT ROW AND 3 FOLLOWING") != std::string::npos,
          "implicit frame end was not reflected correctly");
  bad(ora, pg, prefix + "RANGE UNBOUNDED PRECEDING" + suffix, options);
  bad(ora, pg, prefix + "ROWS UNBOUNDED PRECEDING) FROM \"events\" CROSS JOIN \"events\" e", options);
  bad(ora, pg, "SELECT NTH_VALUE(\"v\",2) FROM LAST IGNORE NULLS "
               "OVER (ORDER BY \"id\" ROWS UNBOUNDED PRECEDING) FROM \"events\"", options);
  catalog.tables.front().kind = ObjectKind::View;
  bad(ora, pg, prefix + "ROWS UNBOUNDED PRECEDING" + suffix, options);
  catalog.tables.front().kind = ObjectKind::Table;
  catalog.tables.front().primaryKeyKnown = false;
  bad(ora, pg, prefix + "ROWS UNBOUNDED PRECEDING" + suffix, options);
  catalog.tables.front().primaryKeyKnown = true;
  options.targetLanguage->postgresMajor = 18;
  bad(ora, pg, prefix + "ROWS UNBOUNDED PRECEDING" + suffix, options);
  const auto oldTarget = good(ora, pg,
      "SELECT NTH_VALUE(\"v\",2) FROM LAST RESPECT NULLS OVER "
      "(ORDER BY \"id\", \"group_id\" ROWS UNBOUNDED PRECEDING) FROM \"events\"", options);
  require(oldTarget.sql.find("RESPECT NULLS") == std::string::npos &&
          oldTarget.sql.find("ROWS BETWEEN CURRENT ROW AND UNBOUNDED FOLLOWING") != std::string::npos,
          "PostgreSQL 18 cannot use the exact reflected default window frame");
}

void joinedDeleteConversion() {
  constexpr auto pg = Dialect::PostgreSQL, ora = Dialect::Oracle, my = Dialect::MySQL, ms = Dialect::SQLServer;
  const std::string sql = "DELETE FROM items i USING retirements r WHERE i.id = r.item_id AND i.state > 0;";
  const auto oracle = good(pg, ora, sql);
  require(oracle.sql.find(" FROM \"retirements\"") != std::string::npos, "Oracle DELETE lost its direct join");
  require(std::any_of(oracle.changes.begin(), oracle.changes.end(), [](const auto &entry) {
    return entry.kind == ConversionChangeKind::DeleteTarget;
  }), "joined DELETE conversion did not explain the source clause change");
  require(good(ora, pg, oracle.sql).sql.find(" USING ") != std::string::npos, "PostgreSQL DELETE lost USING");
  const auto mysql = good(pg, my, sql);
  require(mysql.sql.find("DELETE `i` FROM") == 0 && mysql.sql.find("CROSS JOIN") != std::string::npos,
          "MySQL DELETE needs exactly one write target and both read relations");
  const auto server = good(pg, ms, sql);
  require(server.sql.find("DELETE [i] FROM") == 0 && server.sql.find("CROSS JOIN") != std::string::npos,
          "SQL Server DELETE needs to name the target alias");
  good(ora, my, "DELETE FROM ITEMS i FROM RETIREMENTS r WHERE i.ID=r.ITEM_ID;");
  good(pg, my, "DELETE FROM items USING retirements WHERE items.id=retirements.item_id;");
  ConversionOptions old;
  old.targetLanguage.emplace().oracleMajor = 19;
  bad(pg, ora, sql, old);
  bad(pg, my, "DELETE FROM items i USING retirements r WHERE i.id=r.item_id RETURNING i.id;");
  bad(pg, my, "DELETE FROM items i USING retirements r WHERE i.id=r.item_id "
              "AND EXISTS (SELECT 1 FROM items another WHERE another.id=i.id);");
  bad(pg, ora, "DELETE FROM items i USING (SELECT id FROM retirements) r WHERE i.id=r.id;");
  bad(pg, my, "DELETE FROM ONLY items i USING retirements r WHERE i.id=r.item_id;");
  bad(my, pg, "DELETE i,r FROM items i JOIN retirements r ON i.id=r.item_id;");
}
void versionedSetConversion() {
  constexpr auto pg = Dialect::PostgreSQL, ora = Dialect::Oracle, ob = Dialect::OceanBase;
  const auto intersect = good(pg, ora, "SELECT 7 INTERSECT ALL SELECT 7;");
  require(intersect.sql.find("INTERSECT ALL") != std::string::npos, "Oracle conversion lost ALL multiplicity");
  const auto difference = good(ora, pg, "SELECT 9 FROM SYS.DUAL MINUS ALL SELECT 1 FROM SYS.DUAL;");
  require(difference.sql.find("EXCEPT ALL") != std::string::npos, "PostgreSQL conversion changed MINUS ALL semantics");
  bad(ora, pg, "SELECT 'one' FROM SYS.DUAL EXCEPT ALL SELECT 'two' FROM SYS.DUAL;");
  bad(pg, ob, "SELECT 9 EXCEPT ALL SELECT 1;");
  bad(pg, Dialect::TiDB, "SELECT 9 EXCEPT ALL SELECT 1;");
  const auto leftAssociative = good(ob, pg, "SELECT 1 UNION SELECT 2 INTERSECT SELECT 2;");
  require(leftAssociative.sql.find("(") != std::string::npos, "OceanBase left-associative set input lost grouping");
  const auto lowerPrecedence = good(pg, ob, "SELECT 1 UNION SELECT 2 INTERSECT SELECT 2;");
  require(lowerPrecedence.sql.find("(") != std::string::npos, "OceanBase target lost PostgreSQL INTERSECT precedence");
  ConversionOptions version;
  version.language.oracleMajor = 23;
  version.targetLanguage.emplace().oracleMajor = 19;
  const auto downgraded = good(ora, ora, "SELECT 9 FROM SYS.DUAL EXCEPT DISTINCT SELECT 1 FROM SYS.DUAL;", version);
  require(downgraded.sql.find(" MINUS ") != std::string::npos && downgraded.sql.find("DISTINCT") == std::string::npos,
          "Oracle 19c needs the MINUS synonym for an ordinary difference");
  bad(ora, ora, "SELECT 9 FROM SYS.DUAL EXCEPT ALL SELECT 1 FROM SYS.DUAL;", version);
  version.targetLanguage->mySqlVersion = parseMySqlVersion("8.0.30");
  bad(pg, Dialect::MySQL, "SELECT 9 INTERSECT SELECT 1;", version);
}
void portableSequences() {
  constexpr auto pg = Dialect::PostgreSQL, ora = Dialect::Oracle, ms = Dialect::SQLServer;
  const std::string declaration =
      "CREATE SEQUENCE seq MINVALUE -120 MAXVALUE 500 START WITH 5 INCREMENT BY 3 ";
  ConversionOptions options;
  options.allowDdlTransactionChange = true;
  const auto oracle = good(pg, ora, declaration + "CYCLE CACHE 1;", options);
  require(oracle.sql.find("CYCLE") != std::string::npos && oracle.sql.find("NOCACHE") != std::string::npos &&
          oracle.sql.find("MINVALUE -120") != std::string::npos,
          "Oracle sequence lost cycle, cache or bounds");
  require(std::any_of(oracle.changes.begin(), oracle.changes.end(), [](const auto &entry) {
    return entry.kind == ConversionChangeKind::SequenceCache && entry.before == "CACHE 1" && entry.after == "NOCACHE";
  }), "sequence conversion did not explain the allocation policy change");
  const auto roundTrip = good(ora, pg, oracle.sql, options);
  require(roundTrip.sql.find("CACHE 1") != std::string::npos && roundTrip.sql.find("START WITH 5") != std::string::npos,
          "Oracle NOCACHE must become PostgreSQL CACHE 1");
  const auto sqlServer = good(pg, ms, declaration + "NO CYCLE;");
  require(sqlServer.sql.find("NO CYCLE") != std::string::npos && sqlServer.sql.find("NO CACHE") != std::string::npos,
          "SQL Server conversion must materialize PostgreSQL's default single allocation");
  good(ms, pg, sqlServer.sql);
  good(ora, ms, declaration + "NOCYCLE NOCACHE;", options);
  good(ms, ora, declaration + "NO CYCLE NO CACHE;", options);
  good(pg, ora, "CREATE SEQUENCE quoted_seq START WITH -2 INCREMENT BY -3 "
                "MINVALUE -20 MAXVALUE -1 NO CYCLE CACHE 1;", options);
  good(pg, ora, "CREATE SEQUENCE long_seq START WITH -1 INCREMENT BY -5 "
                "MINVALUE -9223372036854775808 MAXVALUE 9223372036854775807 CACHE 1;", options);
  bad(pg, ora, declaration + "CACHE 1;"); // Implicit commit needs explicit consent.
  bad(pg, Dialect::MySQL, declaration + "CACHE 1;", options);
  bad(pg, ora, declaration + "CACHE 2;", options);
  bad(ora, pg, declaration + "NOCYCLE;", options);
  bad(ms, pg, declaration + "CACHE;");
  bad(pg, ms, "CREATE SEQUENCE s START WITH 4 INCREMENT BY 1;");
  bad(pg, ora, "CREATE SEQUENCE s START WITH 4 INCREMENT BY 1 NO MINVALUE MAXVALUE 100;", options);
  bad(ora, pg, "CREATE SEQUENCE s START WITH 4 INCREMENT BY 1 MINVALUE 1 MAXVALUE 10000000000000000000 NOCACHE;", options);
  bad(pg, ora, "CREATE SEQUENCE s START WITH 4 INCREMENT BY 0 MINVALUE 1 MAXVALUE 100;", options);
  bad(pg, ora, "CREATE SEQUENCE s START WITH 4 INCREMENT BY 100 MINVALUE 1 MAXVALUE 100;", options);
  bad(pg, ora, "ALTER SEQUENCE s CACHE 1;", options);
  auto legacy = options;
  legacy.targetLanguage.emplace().sqlServerMajor = 10;
  const auto oldServer = convertSql(pg, ms, declaration + ";", legacy);
  require(!oldServer.ok() && !oldServer.diagnostics.empty() &&
          oldServer.diagnostics.front().code == DiagnosticCode::UnsupportedVersion,
          "SQL Server 2008 accepted CREATE SEQUENCE conversion");
  legacy.targetLanguage->sqlServerMajor = 11;
  good(pg, ms, declaration + ";", legacy);
  const auto formatted = formatSql(ora, "create sequence seq minvalue 1 maxvalue 100 nocache nocycle;");
  require(formatted.syntaxSupported && formatted.sql.find("MINVALUE") != std::string::npos &&
          formatted.sql.find("NOCACHE") != std::string::npos, "Oracle sequence formatting lost contextual keywords");
}

void postgresRoutineCompilationDirectives() {
  constexpr auto pg = Dialect::PostgreSQL;
  MemoryCatalog catalog;
  catalog.tables.push_back({"audit", "public", "stock", {{"amount", ValueType::Integer}}, true, true});
  ConversionOptions options;
  options.catalog = &catalog;
  options.names = {"audit", "public", pg};
  const std::string prefix = "CREATE FUNCTION pick_amount(amount integer) RETURNS integer LANGUAGE plpgsql "
      "AS $body$\n#variable_conflict error #print_strict_params off ";
  const auto compileAndGetBinding = [&](const std::string &sql) {
    const auto routine = compileRoutine(pg, sql, {}, &catalog, options.names);
    require(routine.ok(), "PL/pgSQL compilation directives failed to compile");
    for (const auto &node : routine.model.nodes)
      for (const auto &query : node.code.queries)
        if (!query.tables.empty() && !query.projections.empty())
          return query.expressions.at(query.projections.front().expression).localSymbol != 0;
    throw std::runtime_error("PL/pgSQL SELECT INTO lost its bound projection");
  };
  for (const auto preferLocals : {true, false}) {
    const auto policy = preferLocals ? "use_variable" : "use_column";
    const auto directive = std::string("#variable_conflict ") + policy;
    const auto sql = prefix + directive + " DECLARE picked integer; BEGIN "
        "SELECT amount INTO picked FROM stock; RETURN picked; END; $body$;";
    require(compileAndGetBinding(sql) == preferLocals, "the final PL/pgSQL name policy was ignored");
    const auto conversion = good(pg, pg, sql, options);
    require(conversion.sql.find(directive) != std::string::npos &&
            conversion.sql.find("#print_strict_params off") != std::string::npos &&
            conversion.modelJson.find("\"postgresDirectives\"") != std::string::npos,
            "PL/pgSQL compilation options were dropped from the model or emitted SQL");
    require(compileAndGetBinding(conversion.sql) == preferLocals, "the emitted SQL changed name resolution");
    const auto formatted = formatSql(pg, sql);
    require(formatted.ok() &&
            formatted.sql.find("\n" + directive + "\n") != std::string::npos &&
            compileAndGetBinding(formatted.sql) == preferLocals, "formatting changed PL/pgSQL scope");
    const auto second = formatSql(pg, formatted.sql);
    require(second.ok() && second.sql == formatted.sql, "formatting a directive prefix was not stable");
    const auto outline = outlineSql(pg, sql);
    require(!outline.roots.empty() && std::any_of(outline.roots.front().children.begin(),
        outline.roots.front().children.end(), [&](const auto &node) {
          return node.label == directive && sql.substr(node.range.begin, node.range.end - node.range.begin) == directive;
        }), "PL/pgSQL outline has no directive source range");
    bad(pg, Dialect::MySQL, sql, options);
  }
  const auto anonymousBlock = formatSql(pg, "DO $$ #variable_conflict use_column begin null; end $$;");
  require(anonymousBlock.ok() && anonymousBlock.sql.find("\n#variable_conflict use_column\nBEGIN") != std::string::npos &&
          compileRoutine(pg, anonymousBlock.sql).ok(), "anonymous PL/pgSQL block directive did not format");
  const auto sessionPolicy = good(pg, pg,
      "CREATE TABLE stock (amount integer); SET LOCAL plpgsql.variable_conflict TO error; "
      "SET plpgsql.variable_conflict TO use_column; "
      "CREATE FUNCTION pick_amount(amount integer) RETURNS integer LANGUAGE plpgsql AS $$ "
      "DECLARE picked integer; BEGIN SELECT amount INTO picked FROM stock; RETURN picked; END $$;");
  require(checkSqlScript(pg, sessionPolicy.sql).ok(), "regeneration lost the current PL/pgSQL session policy");
}

void mysqlDoEmission() {
  constexpr auto mysql = Dialect::MySQL;
  const auto standalone = good(mysql, mysql, "do ABS(-1) as absolute, (select 2), count(*);");
  require(standalone.sql.find("DO ABS(") == 0 && standalone.sql.find(" AS `absolute`") != std::string::npos,
          "DO emission lost MySQL's expression list or alias");
  const auto parsed = compile(mysql, standalone.sql);
  require(parsed->ok() && parsed->model.front().kind == StatementKind::MySqlDo &&
          parsed->model.front().projections.size() == 3, "DO was modeled as a returned result set");
  const auto procedure = good(mysql, mysql,
      "CREATE FUNCTION measure(seed_value INT) RETURNS INT DETERMINISTIC "
      "BEGIN DO ABS(seed_value), (SELECT 2); RETURN seed_value + 1; END;");
  require(procedure.sql.find("DO ABS(") != std::string::npos && compileRoutine(mysql, procedure.sql).ok(),
          "stored DO expression lost routine scope during regeneration");
  const auto format = formatSql(mysql, "do abs(-1) as absolute,(select 2);");
  require(format.ok() && format.syntaxSupported && format.sql.find("DO ") == 0 && compile(mysql, format.sql)->ok(),
          "DO expression list did not format and reparse");
  bad(mysql, Dialect::PostgreSQL, "DO ABS(-1);");
  bad(mysql, Dialect::PostgreSQL,
      "CREATE FUNCTION measure(seed_value INT) RETURNS INT DETERMINISTIC "
      "BEGIN DO ABS(seed_value); RETURN seed_value + 1; END;");
}

void sqlServerExecuteResultDefinitions() {
  constexpr auto ms = Dialect::SQLServer;
  const std::string sql = "EXEC dbo.report @year = 2026 WITH RESULT SETS "
      "(([code name] NVARCHAR(24) COLLATE Latin1_General_CI_AS NOT NULL, qty INT NULL), "
      "AS OBJECT audit..logs, AS TYPE dbo.ledger, AS FOR XML);";
  const auto parsed = compile(ms, sql);
  require(parsed->ok() && parsed->model.front().sqlServerExecute &&
          parsed->model.front().sqlServerExecute->resultDefinitions, "EXECUTE result schema is absent");
  const auto &sets = *parsed->model.front().sqlServerExecute->resultDefinitions;
  require(sets.size() == 4, "EXECUTE result sets lost their declared order");
  const auto &columns = std::get<std::vector<SqlServerResultColumn>>(sets[0].shape);
  require(columns.size() == 2 && columns[0].name == "code name" &&
          columns[0].collation == "Latin1_General_CI_AS" && columns[0].nullable == false &&
          columns[1].nullable == true && columns[0].type.arguments.size() == 1,
          "EXECUTE result columns lost type, collation or nullability");
  require(std::get<SqlServerResultReference>(sets[1].shape).name == std::vector<std::string>{"audit", "", "logs"} &&
          std::get<SqlServerResultReference>(sets[2].shape).kind == SqlServerResultReference::Kind::TableType &&
          std::holds_alternative<SqlServerResultXml>(sets[3].shape),
          "EXECUTE result references lost their kind or qualification");
  auto conversion = good(ms, ms, sql);
  require(conversion.modelJson.find("\"resultDefinitions\"") != std::string::npos &&
          conversion.sql.find("[audit]..[logs]") != std::string::npos && compile(ms, conversion.sql)->ok(),
          "EXECUTE result schema did not round-trip through IR");
  ConversionOptions mapped;
  mapped.qualifiers = {{{"audit"}, {"reports"}}, {{"dbo"}, {"capture"}}};
  auto replaced = good(ms, ms, sql, mapped);
  require(replaced.sql.find("[reports]..[logs]") != std::string::npos &&
          replaced.sql.find("[capture].[ledger]") != std::string::npos,
          "qualifier mapping skipped an EXECUTE result contract reference");
  const auto formatted = formatSql(ms, "exec dbo.report with result sets ((a nvarchar(\n24\n) not null));");
  require(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("RESULT SETS") != std::string::npos &&
          formatted.sql.find("nvarchar(24)") != std::string::npos && compile(ms, formatted.sql)->ok(),
          "formatting split or changed the EXECUTE result type");
  bad(ms, Dialect::PostgreSQL, sql);
  ConversionOptions legacy;
  legacy.targetLanguage.emplace().sqlServerMajor = 10;
  const auto denied = convertSql(ms, ms, sql, legacy);
  require(!denied.ok() && denied.diagnostics.front().code == DiagnosticCode::UnsupportedVersion,
          "SQL Server 2008 accepted the result-set contract");
}

void trinoScalarArrayUnnestConversion() {
  constexpr auto trino = Dialect::Trino;
  constexpr auto pg = Dialect::PostgreSQL;
  const auto zipped = good(trino, pg,
      "SELECT u.n, u.flag, u.pos FROM UNNEST(ARRAY[2,NULL,5], ARRAY[TRUE,FALSE,TRUE,FALSE]) "
      "WITH ORDINALITY AS u(n,flag,pos) ORDER BY u.pos;");
  require(zipped.sql.find("ROWS FROM (pg_catalog.unnest(CAST(ARRAY[") != std::string::npos &&
          zipped.sql.find("INTEGER[]") != std::string::npos && zipped.sql.find("BOOLEAN[]") != std::string::npos &&
          zipped.sql.find("WITH ORDINALITY") != std::string::npos,
          "Trino array zip lost padding, native type or ordinality");
  require(std::count_if(zipped.changes.begin(), zipped.changes.end(), [](const auto &change) {
    return change.kind == ConversionChangeKind::ArrayUnnest;
  }) == 1, "UNNEST conversion did not explain the row-source rewrite");
  const auto empty = good(trino, pg,
      "SELECT u.n, u.m FROM UNNEST(CAST(NULL AS ARRAY(SMALLINT)), CAST(ARRAY[] AS ARRAY(BIGINT))) AS u(n,m);");
  require(empty.sql.find("SMALLINT[]") != std::string::npos && empty.sql.find("BIGINT[]") != std::string::npos,
          "typed empty and null arrays lost their element types");
  const auto correlated = good(trino, pg, "SELECT v.k, u.n, u.pos FROM (SELECT 1 AS k UNION ALL SELECT 2 AS k) AS v "
      "LEFT JOIN UNNEST(ARRAY[v.k,NULL]) WITH ORDINALITY AS u(n,pos) ON TRUE ORDER BY v.k,u.pos;");
  require(correlated.sql.find("LEFT JOIN LATERAL pg_catalog.unnest") != std::string::npos &&
          correlated.sql.find(" ON TRUE") != std::string::npos, "array rewrite changed outer-join scope");
  ConversionOptions presto;
  presto.language.extension = SqlExtension::PrestoSql;
  presto.language.nativeProductVersion = parseEngineVersion("350");
  require(good(trino, pg, "SELECT u.n FROM UNNEST(ARRAY[17,21]) AS u(n);", presto).sql.find("pg_catalog.unnest") !=
          std::string::npos, "PrestoSQL array semantics did not reuse the safe lowering");
  const auto binary = good(trino, pg,
      "SELECT u.a, u.b, u.pos FROM UNNEST(ARRAY[X'00 FF',NULL,X''], "
      "CAST(ARRAY[X'AABB',X'80',X'12',X'34'] AS ARRAY(VARBINARY))) "
      "WITH ORDINALITY AS u(a,b,pos) ORDER BY u.pos;");
  require(binary.sql.find("decode") != std::string::npos && binary.sql.find("'00FF'") != std::string::npos &&
          binary.sql.find("bytea") != std::string::npos && binary.sql.find("WITH ORDINALITY") != std::string::npos &&
          std::any_of(binary.changes.begin(), binary.changes.end(), [](const auto &change) {
            return change.kind == ConversionChangeKind::Type && change.before == "Trino VARBINARY literal";
          }), "Trino binary array conversion changed byte values, row positions or its explanation");
  require(good(trino, pg, "SELECT u.b, u.n FROM UNNEST(CAST(NULL AS ARRAY(VARBINARY)), "
                          "CAST(ARRAY[] AS ARRAY(VARBINARY))) AS u(b,n);", presto).sql.find("bytea") != std::string::npos,
          "PrestoSQL empty and NULL VARBINARY arrays lost their element type");
  require(good(trino, pg,
      "SELECT u.b FROM (SELECT 1 AS k UNION ALL SELECT 2 AS k) AS v "
      "LEFT JOIN UNNEST(ARRAY[X'80',NULL]) AS u(b) ON TRUE ORDER BY v.k;").sql.find("LEFT JOIN LATERAL") !=
          std::string::npos, "Trino VARBINARY array conversion lost the outer join");
  require(good(trino, pg, "SELECT u.flag FROM UNNEST(ARRAY[TRUE,NULL]) AS u(flag);").sql.find("BOOLEAN[]") !=
          std::string::npos, "Trino single Boolean array could not use the native PostgreSQL row function");
  const auto rows = good(trino, pg,
      "SELECT u.a,u.b,u.n,u.pos FROM UNNEST(ARRAY[ROW(X'00FF',TRUE),NULL,ROW(X'',FALSE)], ARRAY[7,8,9,10]) "
      "WITH ORDINALITY AS u(a,b,n,pos) ORDER BY u.pos;");
  require(rows.sql.find("ROWS FROM") != std::string::npos && rows.sql.find("pg_catalog.decode") != std::string::npos &&
          rows.sql.find("BOOLEAN[]") != std::string::npos && rows.sql.find("INTEGER[]") != std::string::npos &&
          std::any_of(rows.changes.begin(), rows.changes.end(), [](const auto &change) {
            return change.kind == ConversionChangeKind::ArrayUnnest && change.after.find("per ROW field") != std::string::npos;
          }), "Trino ROW array conversion lost a field, an array type or ordinality");
  require(good(trino, pg, "SELECT u.a FROM UNNEST(ARRAY[ROW(1),NULL,ROW(2)]) AS u(a);", presto).sql.find("unnest") !=
          std::string::npos, "PrestoSQL single-field ROW array could not use native unnest");
  bad(trino, pg, "SELECT * FROM UNNEST(ARRAY[ROW(1,'text')]) AS u(a,b);");
  bad(trino, pg, "SELECT * FROM UNNEST(ARRAY[ROW(1,ROW(2,3))]) AS u(a,b);");
  bad(trino, pg, "SELECT u.a FROM (SELECT 1 AS k) v CROSS JOIN UNNEST(ARRAY[ROW(v.k)]) AS u(a);");
  bad(trino, pg, "SELECT * FROM UNNEST(ARRAY[ARRAY[1]]) AS u(a);");
  bad(trino, pg, "SELECT * FROM UNNEST(MAP(ARRAY[1],ARRAY[2])) AS u(k,v);");
  bad(trino, pg, "SELECT * FROM UNNEST(ARRAY['a','b']) AS u(label);");
  bad(trino, pg, "SELECT X'00';");
  bad(trino, pg, "SELECT u.b FROM (VALUES X'00') AS v(b) CROSS JOIN UNNEST(ARRAY[v.b]) AS u(b);");
  bad(trino, pg, "SELECT * FROM UNNEST(ARRAY[1,2]);");
  bad(trino, pg, "SELECT u.n FROM (VALUES ARRAY[1,2]) AS v(a) CROSS JOIN UNNEST(v.a) AS u(n);");
  ConversionOptions legacy;
  legacy.targetLanguage.emplace().postgresMajor = 9;
  const auto rejected = convertSql(trino, pg, "SELECT u.n FROM UNNEST(ARRAY[1]) AS u(n);", legacy);
  require(!rejected.ok() && rejected.diagnostics.front().code == DiagnosticCode::UnsupportedVersion,
          "UNNEST conversion ignored the target major version guard");
}

void db2MergeEmission() {
  constexpr auto db2 = Dialect::Db2;
  const std::string input = "merge into sales.stock t using (values (1, 9, 'new')) s(k,qty,label) on t.id=s.k "
      "when matched and s.qty < 0 then signal sqlstate value '23I01' set message_text = s.label concat ' is invalid' "
      "when matched then update set (amount, label) = (s.qty, null) "
      "when not matched then insert (id, amount, label) values (s.k, default, s.label) else ignore with rs;";
  const auto original = compile(db2, input);
  require(original->ok() && dumpAST(*original).find("\"db2ElseIgnore\"") != std::string::npos &&
          dumpModel(*original).find("\"sqlState\":\"23I01\"") != std::string::npos,
          "Db2 MERGE lost native action metadata in the AST or IR");
  const auto &statement = original->model.at(original->model.roots.front() - 1);
  require(statement.mergeClauses.size() == 3 && statement.mergeClauses.front().db2Signal &&
          statement.mergeClauses.front().db2Signal->message && statement.db2WriteIsolation,
          "Db2 MERGE lost action order, SIGNAL expression or isolation");
  const auto replay = good(db2, db2, input);
  require(replay.sql.find("SIGNAL SQLSTATE '23I01' SET MESSAGE_TEXT") != std::string::npos &&
          replay.sql.find("ELSE IGNORE WITH RS") != std::string::npos && compile(db2, replay.sql)->ok(),
          "Db2 MERGE IR generation did not preserve SIGNAL, isolation or the ELSE branch");
  const auto formatted = formatSql(db2, input);
  require(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("\nELSE IGNORE") != std::string::npos &&
          formatted.sql.find("\nWITH RS") != std::string::npos && checkSqlScript(db2, formatted.sql).ok() &&
          formatSql(db2, formatted.sql).sql == formatted.sql, "Db2 MERGE formatter changed semantics or lost clause layout");
  bad(db2, Dialect::PostgreSQL, input);
  bad(Dialect::PostgreSQL, db2,
      "MERGE INTO stock t USING staged s ON t.id=s.id WHEN MATCHED THEN DELETE;");
}

int main() {
  try {
    firebirdRoutineEmission();
    firebirdSessionEmission();
    polarDbPartitionAttach();
    postgresRoutineCompilationDirectives();
    mysqlDoEmission();
    {
      constexpr auto mysql = Dialect::MySQL;
      const std::string sql = "SELECT id FROM jobs UNION ALL "
          "(SELECT c.id FROM claims AS c JOIN audit AS a ON c.id = a.id FOR UPDATE OF c) "
          "ORDER BY id DESC LIMIT 1 INTO @chosen FOR SHARE OF a NOWAIT;";
      const auto replay = good(mysql, mysql, sql);
      require(replay.sql.find("FOR UPDATE OF `c`) ORDER BY") != std::string::npos &&
                  replay.sql.find("LIMIT 1 INTO @chosen FOR SHARE OF `a` NOWAIT") != std::string::npos,
              "MySQL compound generation moved a lock across an order, limit or destination");
      const auto parsed = compile(mysql, replay.sql);
      require(parsed->ok() && parsed->model.front().setOperation &&
                  parsed->model.front().setOperation->mySqlTrailingRowLocks == 1,
              "compound lock attachment did not survive generation");
      const auto &right = parsed->model.at(parsed->model.front().setOperation->right - 1);
      require(right.rowLocks.size() == 2 && right.rowLocks[0].targets.front().front() == "c" &&
                  right.rowLocks[1].targets.front().front() == "a",
              "both locks must bind to the final operand in source order");
      bad(mysql, Dialect::PostgreSQL, sql);
      const auto afterValues = good(mysql, mysql,
          "SELECT id FROM jobs UNION ALL VALUES ROW(3) LIMIT 1 INTO @chosen LOCK IN SHARE MODE;");
      require(afterValues.sql.find("VALUES ROW(3) LIMIT 1 INTO @chosen LOCK IN SHARE MODE") != std::string::npos,
              "compound locking with a VALUES operand lost the limit or target");
      const auto file = good(mysql, mysql,
          "SELECT id FROM jobs UNION ALL SELECT id FROM claims LIMIT 1 "
          "INTO DUMPFILE '/var/lib/mysql-files/claims.txt' FOR SHARE OF claims;");
      require(file.sql.find("LIMIT 1 INTO DUMPFILE '/var/lib/mysql-files/claims.txt' FOR SHARE") != std::string::npos,
              "compound file destination moved after the lock");
    }
    {
      constexpr auto mysql = Dialect::MySQL;
      const std::string sql = "(SELECT id AS item_id FROM inventory ORDER BY id LIMIT 5 OFFSET 1) "
          "ORDER BY item_id DESC LIMIT 2 OFFSET 1;";
      const auto replay = good(mysql, mysql, sql);
      const auto reparsed = compile(mysql, replay.sql);
      require(reparsed->ok() && reparsed->model.front().mySqlQueryGroup &&
                  reparsed->model.front().tables.size() == 1 && reparsed->model.front().offset,
              "MySQL layered query generation dropped the independent outer tail");
      const auto &input = reparsed->model.at(reparsed->model.front().tables.front().query - 1);
      require(input.orderBy.size() == 1 && input.limit && input.offset,
              "MySQL layered query generation dropped the independent inner tail");
      ConversionOptions older;
      older.targetLanguage.emplace().mySqlVersion = MySqlVersion{8, 0, 30};
      const auto rejected = convertSql(mysql, mysql, sql, older);
      require(!rejected.ok() && !rejected.diagnostics.empty() &&
                  rejected.diagnostics.front().code == DiagnosticCode::UnsupportedVersion,
              "conversion emitted nested offset semantics for an older MySQL target");
      bad(mysql, Dialect::PostgreSQL, sql);
    }
    {
      constexpr auto mysql = Dialect::MySQL;
      const std::string sql = "WITH scope_rows (old_id) AS (SELECT 1) "
          "SELECT old_id FROM scope_rows UNION ALL "
          "(WITH scope_rows (new_id) AS (SELECT 2) SELECT new_id FROM scope_rows) "
          "UNION ALL SELECT new_id FROM scope_rows;";
      const auto native = good(mysql, mysql, sql);
      const auto reparsed = compile(mysql, native.sql);
      require(reparsed->ok() && reparsed->model.front().setOperation &&
                  reparsed->model.front().setOperation->mySqlSharedCtes,
              "the IR lost WITH replacement across successive MySQL operands");
      const auto &right = reparsed->model.at(reparsed->model.front().setOperation->right - 1);
      const auto &left = reparsed->model.at(reparsed->model.front().setOperation->left - 1);
      const auto &middle = reparsed->model.at(left.setOperation->right - 1);
      require(right.tables.front().query == middle.ctes.front().query &&
                  right.tables.front().definition->columns.front().name == "new_id",
              "the final operand rebound to the earlier CTE after generation");
      bad(mysql, Dialect::PostgreSQL, sql);
      const std::string wrapped = "WITH scope_rows AS (SELECT 1 AS hidden) "
          "(WITH scope_rows AS (SELECT 2 AS visible) SELECT visible FROM scope_rows) ORDER BY visible;";
      const auto result = good(mysql, mysql, wrapped);
      const auto parsed = compile(mysql, result.sql);
      require(parsed->ok() && parsed->model.front().mySqlQueryGroup &&
                  !parsed->model.front().mySqlQueryGroup->layeredTail &&
                  parsed->model.front().tables.front().definition->columns.front().name == "visible" &&
                  parsed->model.at(parsed->model.front().tables.front().query - 1).ctes.size() == 1,
              "the nested WITH scope or its output disappeared during generation");
      ConversionOptions old;
      old.targetLanguage.emplace().mySqlVersion = MySqlVersion{8, 0, 21};
      require(!convertSql(mysql, mysql, wrapped, old).ok(), "nested WITH was emitted for a legacy MySQL target");
      bad(mysql, Dialect::PostgreSQL, wrapped);
    }
    {
      constexpr auto mysql = Dialect::MySQL;
      const std::string sql = "(SELECT i.id, w.qty FROM inventory i JOIN warehouse w ON i.id=w.id "
          "ORDER BY i.id LIMIT 3 FOR UPDATE OF i) ORDER BY qty LIMIT 1 INTO @chosen, @quantity FOR SHARE OF w NOWAIT;";
      const auto replay = good(mysql, mysql, sql);
      require(replay.sql.find("FOR UPDATE OF `i`)") != std::string::npos &&
                  replay.sql.find("LIMIT 1 INTO @chosen, @quantity FOR SHARE OF `w` NOWAIT") != std::string::npos,
              "MySQL layered generation moved a lock across its query tail or destination");
      const auto parsed = compile(mysql, replay.sql);
      require(parsed->ok() && parsed->model.front().mySqlQueryGroup &&
                  parsed->model.front().mySqlQueryGroup->trailingRowLocks == 1,
              "the grouped lock was not associated with the correct query tail");
      const auto &query = parsed->model.at(parsed->model.front().tables.front().query - 1);
      require(query.rowLocks.size() == 2, "both locks must bind to the original tables");
      const auto outline = outlineSql(mysql, sql);
      require(outline.roots.size() == 1 && !outline.partial, "the layered lock lost its outline");
      const auto &nodes = outline.roots.front().children;
      const auto group = std::find_if(nodes.begin(), nodes.end(), [](const auto &n) {
        return n.label == "Parenthesized query";
      });
      require(group != nodes.end() && std::any_of(group->children.begin(), group->children.end(), [](const auto &n) {
                return n.label == "FOR UPDATE";
              }) && std::any_of(nodes.begin(), nodes.end(), [](const auto &n) {
                return n.label == "FOR SHARE";
              }), "the inner and outer locks were listed at the same outline level");
    }
    {
      constexpr auto mysql = Dialect::MySQL;
      const std::string trigger =
          "CREATE DEFINER = CURRENT_USER TRIGGER IF NOT EXISTS clamp "
          "BEFORE UPDATE ON inventory FOR EACH ROW FOLLOWS validate_quantity "
          "BEGIN DECLARE lower_bound INT DEFAULT 0; "
          "IF NEW.quantity < lower_bound THEN SET NEW.quantity = OLD.quantity; END IF; END;";
      const auto native = good(mysql, mysql, trigger);
      auto parsed = compileRoutine(mysql, native.sql);
      require(parsed.ok() && parsed.ast.mySqlTrigger && parsed.ast.mySqlTrigger->oldRow &&
                  parsed.ast.mySqlTrigger->newRow &&
                  parsed.ast.mySqlTrigger->header.target == std::vector<std::string>{"inventory"},
              "MySQL compound trigger or row bindings were lost during replay");
      require(native.sql.find("FOR EACH ROW FOLLOWS `validate_quantity`") != std::string::npos,
              "MySQL trigger ordering was lost during replay");
      bad(mysql, Dialect::PostgreSQL, trigger);
      ConversionOptions legacy;
      legacy.targetLanguage.emplace().mySqlVersion = MySqlVersion{8, 0, 28};
      const auto unavailable = convertSql(mysql, mysql, trigger, legacy);
      require(!unavailable.ok() && unavailable.sql.empty() && !unavailable.diagnostics.empty() &&
                  unavailable.diagnostics.front().code == DiagnosticCode::UnsupportedVersion,
              "a target before MySQL 8.0.29 accepted trigger IF NOT EXISTS");
    }
    sqlServerExecuteResultDefinitions();
    {
      constexpr auto engine = Dialect::SQLServer;
      const std::string source = "EXEC sys.sp_executesql @statement = N'SET @out = @in; SELECT @out', "
          "@definitions = N'@in int = -9, @out int=0 OUTPUT', @out = @value OUTPUT, @in = DEFAULT;";
      const auto replay = good(engine, engine, source);
      const auto parsed = compile(engine, replay.sql);
      require(parsed->ok() && parsed->model.front().sqlServerExecute &&
                  parsed->model.front().sqlServerExecute->spExecuteSql,
              "sp_executesql lost its signature during generation");
      const auto &system = *parsed->model.front().sqlServerExecute->spExecuteSql;
      require(system.parametersKnown && system.parameters.size() == 2 && system.parameters.front().hasDefault &&
                  system.bindings.size() == 2 && system.bindings[0].parameter == 1 &&
                  system.bindings[0].output && system.bindings[1].parameter == 0,
              "sp_executesql did not preserve named binding order, defaults and outputs");
      const auto reference = parsed->source.slice(system.parameters.front().origin);
      require(reference == "@in", "decoded formal name did not map to its original source range");
      const auto missing = compile(engine, "EXEC sys.sp_executesql N'SELECT @amount', N'@amount int';");
      require(!missing->ok() && missing->diagnostics.front().code == DiagnosticCode::RoutineArgumentCount &&
                  missing->source.slice(missing->diagnostics.front().range) == "@amount",
              "missing sp_executesql argument did not point to its declaration");
    }
    {
      constexpr auto engine = Dialect::SQLServer;
      LanguageOptions language;
      language.sqlServerResultAnalysis = SqlServerResultAnalysis::EmbeddedBatches;
      const auto described = compile(engine,
          "EXEC sys.sp_executesql N'SET NOCOUNT ON; DECLARE @local smallint = 4; "
          "SELECT @local AS local_value, @input AS supplied, N''🐶'' AS icon, NULL AS empty_value; "
          "SELECT 5 AS next_value', "
          "N'@input decimal(10,2)', @input=7;", language);
      require(described->ok(), "the valid dynamic batch did not compile");
      const auto &batch = described->model.front().sqlServerExecute->embeddedBatch;
      require(batch && batch->advisories.empty() && batch->resultCountKnown && batch->resultSets.size() == 2,
              "the dynamic SQL description lost known result sets");
      const auto &first = batch->resultSets[0]->columns;
      require(first.size() == 4 && first[0].name == "local_value" && first[0].sqlType &&
                  first[0].sqlType->family == TypeFamily::Integer && first[0].sqlType->bits == 16 &&
                  first[0].sqlType->nullability == Nullability::Nullable,
              "the dynamic batch did not resolve the inner scalar's type");
      require(first[1].name == "supplied" && first[1].sqlType &&
                  first[1].sqlType->family == TypeFamily::Decimal && first[1].sqlType->scale == 2 &&
                  first[1].sqlType->precision == 10 && first[1].sqlType->nullability == Nullability::Nullable,
              "the dynamic batch did not inherit the formal parameter's declared type");
      require(first[2].sqlType && first[2].sqlType->length == 2 &&
                  first[2].sqlType->lengthUnit == LengthUnit::Utf16CodeUnits &&
                  first[2].sqlType->nationalCharacter == true &&
                  first[3].sqlType && first[3].sqlType->bits == 32,
              "the dynamic result changed Unicode literal length or the bare NULL result type");
      require(batch->resultSets[1]->columns.front().name == "next_value" &&
                  dumpModel(*described).find("\"embeddedBatch\"") != std::string::npos,
              "the model did not publish dynamic result metadata");
      const auto uncertain = compile(engine,
          "EXEC (N'SELECT 1 AS known; EXEC dbo.runtime_command; SELECT 2 AS not_proven');", language);
      require(uncertain->ok() && uncertain->model.front().sqlServerExecute->embeddedBatch &&
                  !uncertain->model.front().sqlServerExecute->embeddedBatch->resultCountKnown &&
                  uncertain->model.front().sqlServerExecute->embeddedBatch->resultSets.size() == 1,
              "the model asserted later result sets across a runtime call");
    }
    {
      constexpr auto engine = Dialect::SQLServer;
      LanguageOptions language;
      language.sqlServerResultAnalysis = SqlServerResultAnalysis::EmbeddedBatches;
      const std::string indexed = "CREATE TYPE dbo.Indexed AS TABLE (id int INDEX ix_id, "
          "seq int, label nvarchar(30), INDEX ix_cover UNIQUE NONCLUSTERED (seq DESC, id ASC) INCLUDE (label));";
      const auto generatedIndex = good(engine, engine, indexed);
      const auto compiledIndex = compile(engine, generatedIndex.sql);
      require(compiledIndex->ok() && compiledIndex->model.front().ddl.has_value(),
              "SQL Server could not parse the re-emitted indexed table type");
      const auto &indexes = compiledIndex->model.front().ddl->sqlServerLocalIndexes;
      require(indexes.size() == 2 && indexes[0].inlineColumn == 0 &&
                  indexes[1].unique && indexes[1].keys.at(0).descending == true &&
                  indexes[1].keys.at(1).descending == false && indexes[1].included.at(0).name == "label",
              "SQL Server inline index re-emission changed key order, uniqueness or INCLUDE");
      const auto hash = good(engine, engine, "CREATE TYPE dbo.FastRows AS TABLE (id int NOT NULL, seq int, "
          "PRIMARY KEY NONCLUSTERED HASH (id) WITH (BUCKET_COUNT = 48), "
          "INDEX ix HASH (seq) WITH (BUCKET_COUNT = 100)) WITH (MEMORY_OPTIMIZED = ON);");
      const auto reloadedHash = compile(engine, hash.sql);
      require(reloadedHash->ok() && reloadedHash->model.front().ddl.has_value(), "memory-optimized table type did not round-trip");
      const auto &hashType = *reloadedHash->model.front().ddl;
      require(hashType.sqlServerMemoryOptimization && hashType.sqlServerMemoryOptimization->enabled &&
                  hashType.constraints.front().sqlServerHashBuckets && hashType.constraints.front().sqlServerHashBuckets->count == 48 &&
                  hashType.sqlServerLocalIndexes.front().hashBuckets && hashType.sqlServerLocalIndexes.front().hashBuckets->count == 100,
              "re-emission changed MEMORY_OPTIMIZED or the original BUCKET_COUNT values");
      const std::string table = "CREATE TYPE dbo.LineList AS TABLE (id int NOT NULL, "
          "quantity decimal(12, 3), PRIMARY KEY NONCLUSTERED (id DESC)); ";
      const std::string source = table + "DECLARE @lines dbo.LineList; "
          "EXEC sys.sp_executesql N'SELECT * FROM @input;', N'@input dbo.LineList READONLY', @lines; ";
      const auto replay = good(engine, engine, source);
      const auto described = compile(engine, replay.sql, language);
      require(described->ok() && described->model.roots.size() == 3 &&
                  replay.sql.find("PRIMARY KEY NONCLUSTERED ([id] DESC)") != std::string::npos,
              "SQL Server table type lost its ordered key during re-emission");
      const auto &batch = described->model.queries.back().sqlServerExecute->embeddedBatch;
      require(batch && batch->advisories.empty() && batch->resultSets.size() == 1 &&
                  batch->resultSets.front()->arityKnown,
              "dynamic SQL did not obtain the table parameter's columns");
      const auto &columns = batch->resultSets.front()->columns;
      require(columns.size() == 2 && columns[0].name == "id" && columns[0].sqlType &&
                  columns[0].sqlType->bits == 32 && columns[0].sqlType->nullability == Nullability::NotNull &&
                  columns[1].name == "quantity" && columns[1].sqlType &&
                  columns[1].sqlType->precision == 12 && columns[1].sqlType->scale == 3,
              "a table-valued parameter lost its column types or nullability");

      const auto advisory = [&](std::string sql, std::string_view span, std::string_view message) {
        const auto checked = compile(engine, table + sql, language);
        require(checked->ok() && checked->model.queries.back().sqlServerExecute->embeddedBatch,
                "a dynamic SQL advisory must leave outer EXEC compilable");
        const auto &issues = checked->model.queries.back().sqlServerExecute->embeddedBatch->advisories;
        require(issues.size() == 1 && issues.front().message.find(message) != std::string::npos &&
                    checked->source.slice(issues.front().range) == span,
                "dynamic SQL table-type advisory did not map to the failing source range");
      };
      advisory("EXEC sys.sp_executesql N'SELECT r.unknown_col FROM @input r;', "
               "N'@input dbo.LineList READONLY';", "r.unknown_col", "column");
      advisory("EXEC sys.sp_executesql N'DELETE FROM @input;', N'@input dbo.LineList READONLY';",
               "@input", "READONLY");
      advisory("EXEC(N'SELECT 1') WITH RESULT SETS (AS TYPE dbo.LineList);",
               "AS TYPE dbo.LineList", "column count");
      const auto dropped = compile(engine, table + "DROP TYPE dbo.LineList; "
          "EXEC sys.sp_executesql N'SELECT * FROM @input;', N'@input dbo.LineList READONLY';", language);
      require(dropped->ok() && dropped->model.queries.back().sqlServerExecute->embeddedBatch &&
                  !dropped->model.queries.back().sqlServerExecute->embeddedBatch->resultSets.front()->arityKnown,
              "DROP TYPE did not clear the prior row definition");
    }
    {
      constexpr auto ms = Dialect::SQLServer;
      const std::string source = "CREATE TYPE dbo.LineList AS TABLE (id int, amount decimal(12,3));\nGO\n"
          "CREATE PROCEDURE dbo.list_lines @input dbo.LineList READONLY AS BEGIN "
          "DECLARE @rows AS dbo.LineList; INSERT INTO @rows (id, amount) SELECT id, amount FROM @input; "
          "SELECT * FROM @rows; END;\nGO\n"
          "EXEC dbo.list_lines;\n";
      const auto replay = good(ms, ms, source);
      require(replay.sql.find("@input [dbo].[LineList] READONLY") != std::string::npos &&
                  replay.sql.find("DECLARE @rows [dbo].[LineList]") != std::string::npos,
              "native procedure replay lost table parameter or local variable type");
      bad(ms, Dialect::PostgreSQL, source);
    }
    {
      LanguageOptions language;
      language.sqlServerResultAnalysis = SqlServerResultAnalysis::EmbeddedBatches;
      const auto describe = [&](std::string_view batch, std::string suffix = ";") {
        std::string quoted;
        for (const auto ch : batch) {
          if (ch == '\'') quoted += ch;
          quoted += ch;
        }
        const auto parsed = compile(Dialect::SQLServer,
            "EXEC sys.sp_executesql N'" + quoted + "', N'@flag int', @flag=1" + suffix, language);
        require(parsed->ok() && parsed->model.front().sqlServerExecute &&
                    parsed->model.front().sqlServerExecute->embeddedBatch,
                "SQL Server control batch was not described");
        return parsed->model.front().sqlServerExecute->embeddedBatch;
      };
      const auto aliases = describe("IF @flag=1 SELECT 1 AS first_name ELSE SELECT 2 AS second_name;");
      require(aliases->resultCountKnown && aliases->advisories.empty() && aliases->resultSets.size() == 1 &&
                  aliases->resultSets[0]->columns.size() == 1 && aliases->resultSets[0]->columns[0].name.empty(),
              "alternating result aliases did not merge to an anonymous column");
      const auto size = describe("SET NOCOUNT ON; IF @flag=1 SELECT CAST(N'a' AS nvarchar(7)) AS label "
                                 "ELSE SELECT CAST(NULL AS nvarchar(45)) AS label;");
      require(size->resultCountKnown && size->advisories.empty() && size->resultSets.size() == 1,
              "known result count lost through a branch or NOCOUNT");
      const auto &wide = size->resultSets[0]->columns[0].sqlType;
      require(wide && wide->length == 45 && wide->lengthUnit == LengthUnit::Utf16CodeUnits &&
                  wide->nullability == Nullability::Nullable,
              "varying width or nullability did not merge across branches");

      const auto conflict = [&](std::string_view batch, std::string_view explanation) {
        const auto described = describe(batch);
        require(!described->resultCountKnown && described->resultSets.empty() &&
                    described->advisories.size() == 1 &&
                    described->advisories[0].message.find(explanation) != std::string::npos,
                "incompatible branch descriptors were treated as one result set");
      };
      conflict("IF @flag=1 SELECT 1 AS id ELSE SELECT 2 AS id, 3 AS extra;", "column counts");
      conflict("IF 1=1 SELECT 1 AS id ELSE SELECT CAST(2 AS bigint) AS id;", "incompatible types");
      conflict("IF @flag=1 SELECT CAST(1 AS decimal(9,2)) AS id "
               "ELSE SELECT CAST(1 AS decimal(9,3)) AS id;", "incompatible types");
      conflict("IF @flag=1 SELECT CAST(N'a' AS nchar(7)) AS name "
               "ELSE SELECT CAST(N'b' AS nchar(45)) AS name;", "incompatible types");
      const auto binary = describe("IF @flag=1 SELECT CAST(0x42 AS varbinary(7)) AS b "
                                   "ELSE SELECT CAST(0x43 AS varbinary(max)) AS b;");
      require(binary->resultCountKnown && binary->advisories.empty() &&
                  binary->resultSets[0]->columns[0].sqlType &&
                  binary->resultSets[0]->columns[0].sqlType->flavor == "max",
              "VARBINARY(max) fell out of branch result metadata");
      const auto early = describe("IF @flag=1 RETURN; SELECT 2 AS remaining;");
      require(!early->resultCountKnown && early->advisories.empty() && early->resultSets.size() == 1 &&
                  early->resultSets[0]->columns[0].name == "remaining",
              "early return discarded a possible first result or asserted a fixed result count");
      const auto fallthrough = describe("IF @flag=1 SELECT 1 AS first_alias; SELECT 2 AS second_alias;");
      require(!fallthrough->resultCountKnown && fallthrough->advisories.empty() &&
                  !fallthrough->resultSets.empty() && fallthrough->resultSets[0]->columns[0].name.empty(),
              "a missing ELSE did not consider the subsequent SELECT for the first result");
      const auto local = describe("DECLARE @rows TABLE(id int); INSERT INTO @rows VALUES (1); "
                                  "IF @flag=1 SELECT id FROM @rows ELSE SELECT 0 AS id;");
      require(local->resultCountKnown && local->advisories.empty() && local->resultSets.size() == 1,
              "local table DML hid the following branch results");
      const auto several = describe("IF @flag=1 BEGIN SELECT 1 AS id; SELECT 3 AS next_id; END "
                                    "ELSE BEGIN SELECT 2 AS id; SELECT 4 AS next_id; END; "
                                    "SELECT 5 AS tail;");
      require(several->resultCountKnown && several->advisories.empty() && several->resultSets.size() == 3 &&
                  several->resultSets.back()->columns[0].name == "tail",
              "branch result positions were not preserved across a sequence");
      std::string many;
      for (std::size_t i = 0; i < 24; ++i) many += "IF @flag=1 SELECT 1 AS id; ";
      many += "SELECT 2 AS id;";
      const auto bounded = describe(many);
      require(!bounded->resultCountKnown && bounded->advisories.empty() && !bounded->resultSets.empty(),
              "bounded branch merging dropped every result from many independent IF statements");
      const auto loop = describe("WHILE @flag=1 BEGIN SELECT 1 AS id; BREAK; END;");
      require(!loop->resultCountKnown && loop->advisories.empty() &&
                  loop->resultSets.size() == 1 && loop->resultSets[0]->columns[0].name == "id",
              "zero iterations and an output followed by BREAK have different result counts");
      conflict("WHILE @flag=1 BEGIN SELECT 1 AS id; BREAK; END; SELECT 2 AS id, 3 AS extra;",
               "column counts");
      conflict("WHILE 1=0 SELECT 1 AS id; SELECT CAST(2 AS bigint) AS id;", "incompatible types");
      for (const std::string jump : {"BREAK", "CONTINUE"}) {
        const auto unreachable = describe("WHILE @flag=1 BEGIN " + jump +
            "; SELECT 1 AS unreachable; END; SELECT 2 AS id, 3 AS extra;");
        require(unreachable->resultCountKnown && unreachable->advisories.empty() &&
                    unreachable->resultSets.size() == 1 && unreachable->resultSets[0]->columns.size() == 2,
                "a loop jump left following statements reachable inside the iteration");
      }
      const auto nested = describe("WHILE @flag=1 BEGIN WHILE @flag=2 BREAK; "
                                   "SELECT 1 AS id; BREAK; END; SELECT 2 AS id;");
      require(!nested->resultCountKnown && nested->advisories.empty() && nested->resultSets.size() == 2,
              "an inner BREAK exited the outer WHILE");
      const auto repeating = describe("WHILE @flag=1 BEGIN SELECT 1 AS id; CONTINUE; END; SELECT 2 AS id;");
      require(!repeating->resultCountKnown && repeating->advisories.empty() &&
                  repeating->resultSets.size() == 1 && repeating->resultSets[0]->columns[0].name == "id",
              "a potentially repeating result must retain only its known prefix");
      const std::string loopProcedure = "CREATE PROCEDURE dbo.loop_control @n int AS BEGIN "
          "WHILE @n > 0 BEGIN SET @n -= 1; IF @n = 1 CONTINUE; BREAK; END; SELECT @n AS remainder; END;";
      const auto replay = good(Dialect::SQLServer, Dialect::SQLServer, loopProcedure);
      require(replay.sql.find("CONTINUE;") != std::string::npos &&
                  replay.sql.find("BREAK;") != std::string::npos &&
                  checkSqlScript(Dialect::SQLServer, replay.sql).ok(),
              "T-SQL loop controls were lost in native generation");
      conflict("BEGIN TRY SELECT 1 AS id; END TRY "
               "BEGIN CATCH SELECT 2 AS id, 3 AS extra; END CATCH;", "column counts");
      conflict("BEGIN TRY SELECT 1 AS id; THROW 50001, N'x', 1; END TRY "
               "BEGIN CATCH SELECT CAST(2 AS bigint) AS id; END CATCH;", "incompatible types");
      const auto caught = describe("BEGIN TRY THROW 50001, N'x', 1; SELECT 1 AS unreachable, 2 AS extra; "
          "END TRY BEGIN CATCH SELECT ERROR_NUMBER() AS error_no, ERROR_MESSAGE() AS message, "
          "ERROR_PROCEDURE() AS module; END CATCH;");
      require(caught->resultCountKnown && caught->advisories.empty() && caught->resultSets.size() == 1 &&
                  caught->resultSets.front()->columns.size() == 3,
              "CATCH did not replace statements after THROW on the exceptional path");
      const auto &errorNo = caught->resultSets.front()->columns[0].sqlType;
      const auto &message = caught->resultSets.front()->columns[1].sqlType;
      const auto &module = caught->resultSets.front()->columns[2].sqlType;
      require(errorNo && errorNo->family == TypeFamily::Integer && errorNo->bits == 32 &&
                  errorNo->nullability == Nullability::Nullable &&
                  message && message->nationalCharacter == true && message->length == 4000 &&
                  message->lengthUnit == LengthUnit::Utf16CodeUnits &&
                  message->nullability == Nullability::Nullable &&
                  module && module->nationalCharacter == true && module->length == 128,
              "T-SQL exception information lost its native result types");
      const auto rethrown = describe("BEGIN TRY BEGIN TRY THROW 50001, N'x', 1; END TRY "
          "BEGIN CATCH THROW; END CATCH; SELECT 1 AS unreachable, 1 AS extra; END TRY "
          "BEGIN CATCH SELECT 2 AS id; END CATCH;");
      require(rethrown->resultCountKnown && rethrown->advisories.empty() &&
                  rethrown->resultSets.size() == 1 && rethrown->resultSets[0]->columns[0].name == "id",
              "an inner CATCH rethrow did not reach the enclosing CATCH");
      const auto stopped = describe("BEGIN TRY THROW 50001, N'x', 1; END TRY "
                                    "BEGIN CATCH RETURN; END CATCH; SELECT 1 AS unreachable;");
      require(stopped->resultCountKnown && stopped->advisories.empty() && stopped->resultSets.empty(),
              "RETURN from CATCH left following SQL reachable");
      const auto partial = describe("BEGIN TRY SELECT 1 AS id; END TRY BEGIN CATCH SELECT 2 AS id; END CATCH;");
      require(!partial->resultCountKnown && partial->advisories.empty() && !partial->resultSets.empty() &&
                  partial->resultSets[0]->columns[0].name == "id",
              "a possibly interrupted result was counted as unconditional");
      const auto preserved = describe("SELECT 1 AS first_result; BEGIN TRY SELECT 2 AS id; END TRY "
                                      "BEGIN CATCH SELECT 3 AS id, 4 AS extra; END CATCH;");
      require(!preserved->resultCountKnown && preserved->advisories.size() == 1 &&
                  preserved->resultSets.size() == 1 &&
                  preserved->resultSets[0]->columns[0].name == "first_result",
              "a later TRY/CATCH conflict erased an already emitted result descriptor");
      const auto formatted = formatSql(Dialect::SQLServer,
          "CREATE PROCEDURE dbo.catch_info AS BEGIN TRY THROW 50001, N'bad value', 1; "
          "END TRY BEGIN CATCH SELECT ERROR_MESSAGE() AS message, ERROR_STATE() AS state; END CATCH;");
      require(formatted.ok() && formatted.syntaxSupported &&
                  formatted.sql.find("AS message") != std::string::npos &&
                  formatted.sql.find("AS state") != std::string::npos,
              "formatting a T-SQL handler recased or split its result aliases");
      const std::string standalone = "DECLARE @flag int = 2 "
          "WHILE @flag>0 BEGIN SET @flag-=1; IF @flag=1 CONTINUE; BREAK; END; "
          "SELECT @flag AS completed;\nGO\n"
          "BEGIN TRY THROW 50001, N'x', 1; END TRY "
          "BEGIN CATCH SELECT ERROR_MESSAGE() AS message; END CATCH;";
      const auto check = checkSqlScript(Dialect::SQLServer, standalone);
      require(check.ok() && check.sqlServerControlBatches == 2 && check.routines == 0,
              "standalone T-SQL control batches did not bind in the script checker");
      const auto formattedBatch = formatSql(Dialect::SQLServer, standalone);
      require(formattedBatch.ok() && formattedBatch.syntaxSupported &&
                  formattedBatch.sql.find("AS message") != std::string::npos,
              "the formatter did not recognize or preserve a standalone batch");
      const auto nativeBatch = good(Dialect::SQLServer, Dialect::SQLServer, standalone);
      require(nativeBatch.sql.find("CONTINUE;") != std::string::npos &&
                  nativeBatch.sql.find("\nGO\n") != std::string::npos &&
                  nativeBatch.modelJson.find("\"kind\":\"anonymousBlock\"") != std::string::npos &&
                  checkSqlScript(Dialect::SQLServer, nativeBatch.sql).ok(),
              "standalone T-SQL did not retain its model, jump and client batch boundary");
      const auto navigation = outlineSql(Dialect::SQLServer, standalone);
      require(navigation.roots.size() == 2 && !navigation.partial &&
                  navigation.roots[0].label == "T-SQL batch" && navigation.roots[1].label == "T-SQL batch",
              "query navigation did not retain standalone T-SQL control structures as separate batches");
      bad(Dialect::SQLServer, Dialect::PostgreSQL, standalone);
      std::string nestedBatch;
      for (int i = 0; i < 72; ++i) nestedBatch += "IF 1=1 ";
      const auto nestedSql = good(Dialect::SQLServer, Dialect::SQLServer, nestedBatch + "SELECT 1;");
      require(checkSqlScript(Dialect::SQLServer, nestedSql.sql).ok(),
              "IR emission exceeded the nesting limit by adding gratuitous blocks");
      for (int i = 0; i < 256; ++i) nestedBatch += "IF 1=1 ";
      const auto limited = checkSqlScript(Dialect::SQLServer, nestedBatch + "SELECT 1;");
      require(!limited.ok() && limited.diagnostics.front().code == DiagnosticCode::ResourceLimit,
              "deep standalone control flow did not return the configured nesting diagnostic");
    }
    trinoScalarArrayUnnestConversion();
    db2MergeEmission();
    {
      constexpr auto fb = Dialect::Firebird;
      constexpr auto pg = Dialect::PostgreSQL;
      const auto window = good(fb, pg, "SELECT id FROM ledger ORDER BY id NULLS FIRST ROWS 2 TO 4");
      require(window.sql.find("LIMIT 3 OFFSET 1") != std::string::npos,
              "inclusive Firebird ROWS translated to incorrect PostgreSQL bounds");
      const auto first = good(fb, pg, "SELECT id FROM ledger ORDER BY id ROWS 1 TO 1");
      require(first.sql.find("LIMIT 1 OFFSET 0") != std::string::npos,
              "a one-row Firebird range was translated incorrectly");
      require(std::count_if(window.changes.begin(), window.changes.end(), [](const auto &change) {
                return change.kind == ConversionChangeKind::Pagination;
              }) == 1, "the conversion report must record the inclusive bounds transformation once");
      bad(fb, pg, "SELECT id FROM ledger ORDER BY id ROWS ? TO 4");
      bad(fb, pg, "SELECT id FROM ledger ROWS 2 TO 4");
      bad(fb, pg, "DELETE FROM ledger ORDER BY id ROWS 2 TO 4");
    }
    trinoPreparedEmission();
    postgresSystemSettings();
    trinoDdlEmission();
    duckDbMacroEmission();
    standardTrimConversion();
    nativeNullSafeComparisons();
    portableSequences();
    versionedSetConversion();
    joinedDeleteConversion();
    {
      constexpr auto oracle = Dialect::Oracle;
      const std::string sql = "DECLARE TYPE nums IS TABLE OF NUMBER INDEX BY PLS_INTEGER; "
          "ids nums; returned_ids nums; BEGIN ids(2) := 7; "
          "FORALL i IN INDICES OF ids DELETE FROM stock WHERE id=ids(i) "
          "RETURNING id BULK COLLECT INTO returned_ids; "
          "UPDATE stock SET qty=qty+1 WHERE id=9 RETURNING qty INTO returned_ids(3); END;\n/";
      const auto source = compileRoutine(oracle, sql);
      require(source.ok() && dumpRoutineModel(source).find("\"oracleBulkReturning\":true") != std::string::npos,
              "Oracle FORALL static results did not produce a structured bulk return");
      const auto replay = good(oracle, oracle, sql);
      require(replay.sql.find("RETURNING") != std::string::npos &&
                  replay.sql.find("BULK COLLECT INTO") != std::string::npos,
              "Oracle generation removed a static output binding");
      const auto rebound = compileRoutine(oracle, replay.sql);
      require(rebound.ok(), "generated Oracle bulk output did not rebind");
      const auto pretty = formatSql(oracle, sql);
      require(pretty.ok() && compileRoutine(oracle, pretty.sql).ok(),
              "Oracle formatting removed or moved the bulk destination");
      bad(oracle, Dialect::PostgreSQL, sql);
    }
    {
      constexpr auto oracle = Dialect::Oracle;
      const std::string sql =
          "DECLARE TYPE values_t IS TABLE OF NUMBER INDEX BY PLS_INTEGER; "
          "TYPE item_t IS RECORD (id NUMBER, label VARCHAR2(30), counts values_t); "
          "TYPE items_t IS TABLE OF item_t INDEX BY PLS_INTEGER; "
          "stock items_t; BEGIN stock(1).id := 7; "
          "stock(1).counts(2) := stock(1).id; "
          "DBMS_OUTPUT.PUT_LINE(stock(1).label || stock(1).counts(2)); "
          "FORALL i IN 1..1 EXECUTE IMMEDIATE 'DELETE FROM orders WHERE id = :1' USING stock(i).id; END;\n/";
      const auto compiled = compileRoutine(oracle, sql);
      require(compiled.ok(), "Oracle nested collection assignment did not compile");
      const auto model = dumpRoutineModel(compiled);
      require(model.find("oracleAssignmentTarget") != std::string::npos &&
                  model.find("oracleRecordField") != std::string::npos &&
                  model.find("oracleNestedCollectionElement") != std::string::npos &&
                  model.find("\"bulkIndex\":") != std::string::npos,
              "Oracle collection paths lost typed access or dynamic input binding in IR");
      const auto roundTrip = good(oracle, oracle, sql);
      require(compileRoutine(oracle, roundTrip.sql).ok(), "Oracle collection path generation did not rebind");
      const auto formatted = formatSql(oracle, sql);
      require(formatted.ok() && compileRoutine(oracle, formatted.sql).ok(),
              "formatting invalidated Oracle collection paths");
      bad(oracle, Dialect::PostgreSQL, sql);
    }
    {
      constexpr auto oracle = Dialect::Oracle;
      const std::string sql =
          "DECLARE TYPE ids_t IS TABLE OF NUMBER; TYPE batch_t IS RECORD (ids ids_t); "
          "TYPE batches_t IS TABLE OF batch_t INDEX BY PLS_INTEGER; "
          "batches batches_t; CURSOR items IS SELECT id FROM inventory; "
          "BEGIN OPEN items; FETCH items bulk collect into batches(1).ids LIMIT 1.6; CLOSE items; END;\n/";
      const auto compiled = compileRoutine(oracle, sql);
      require(compiled.ok() && dumpRoutineModel(compiled).find("bulkCollect") != std::string::npos,
              "Oracle FETCH lost the structured bulk targets and limit");
      const auto rendered = good(oracle, oracle, sql);
      require(rendered.sql.find("BULK COLLECT INTO") != std::string::npos &&
                  rendered.sql.find("LIMIT 1.6") != std::string::npos &&
                  compileRoutine(oracle, rendered.sql).ok(),
              "Oracle routine generation did not preserve FETCH BULK COLLECT");
      const auto formatted = formatSql(oracle, sql);
      require(formatted.ok() && formatted.sql.find("BULK COLLECT INTO") != std::string::npos,
              "Oracle routine formatting lost contextual bulk FETCH keywords");
      bad(oracle, Dialect::PostgreSQL, sql);
    }
    oraclePostgresWindowTransfers();
    {
      constexpr auto oracle = Dialect::Oracle;
      const std::string sql = "DECLARE TYPE quantities_t IS TABLE OF NUMBER; chosen quantities_t; BEGIN "
          "SELECT qty bulk collect into chosen FROM items WHERE qty>10 "
          "UNION ALL SELECT qty FROM delayed_items ORDER BY qty; END;\n/";
      const auto compiled = compileRoutine(oracle, sql);
      require(compiled.ok() && dumpRoutineModel(compiled).find("oracleBulkSelectInto") != std::string::npos,
              "Oracle SELECT BULK COLLECT did not retain typed destinations");
      const auto rendered = good(oracle, oracle, sql);
      require(rendered.sql.find("BULK COLLECT INTO") != std::string::npos &&
                  compileRoutine(oracle, rendered.sql).ok(),
              "Oracle generation lost the bulk destination of a set query");
      const auto formatted = formatSql(oracle, sql);
      require(formatted.ok() && formatted.sql.find("BULK COLLECT INTO") != std::string::npos,
              "Oracle formatting did not identify contextual BULK COLLECT keywords");
      bad(oracle, Dialect::PostgreSQL, sql);
    }
    {
      constexpr auto oracle = Dialect::Oracle;
      LanguageOptions language;
      language.oracleMajor = 23;
      MemoryCatalog catalog;
      const auto quantity = std::make_shared<SqlType>(catalogTypeFromText(oracle, "NUMBER(9)").value());
      catalog.tables.push_back({"", "", "ITEMS", {{"QTY", ValueType::Integer, quantity, true}}});
      const auto insert = compile(oracle, "INSERT INTO items VALUES (7) RETURNING old qty,new qty INTO :o,:n;",
                                  language, &catalog);
      require(insert->ok() && insert->model.front().returning.size() == 2,
              "Oracle row versions did not compile against native column metadata");
      const auto &query = insert->model.front();
      const auto &before = query.expressions.at(query.returning.front().expression);
      const auto &after = query.expressions.at(query.returning.back().expression);
      require(before.kind == ExprKind::OracleReturningColumn && before.value == "OLD" &&
                  insert->source.slice(before.origin) == "old qty" &&
                  insert->model.types.get(before.sqlType).nullability == Nullability::Nullable &&
                  insert->model.types.get(after.sqlType).family == quantity->family,
              "Oracle inserted OLD values lost their source range, type or nullability");
      const std::string sql =
          "MERGE INTO items t USING staging s ON (t.id=s.id) WHEN MATCHED THEN UPDATE SET t.qty=s.qty "
          "RETURNING old t.qty,new t.qty INTO :old_value,:new_value;";
      auto rendered = good(oracle, oracle, sql);
      require(rendered.sql.find("OLD ") != std::string::npos && rendered.sql.find("NEW ") != std::string::npos,
              "Oracle MERGE generation discarded explicit row versions");
      bad(oracle, Dialect::PostgreSQL, sql);
      ConversionOptions versions;
      versions.language = language;
      versions.targetLanguage = language;
      versions.targetLanguage->oracleMajor = 21;
      bad(oracle, oracle, sql, versions);
      const auto formatted = formatSql(oracle, "DECLARE n NUMBER; BEGIN "
          "UPDATE items SET qty=qty+1 RETURNING old qty INTO n; END;\n/");
      require(formatted.ok() && formatted.sql.find("OLD qty") != std::string::npos,
              "Oracle formatter did not identify the contextual OLD modifier in a routine");
    }
    oracleReverseWindowPosition();
    {
      constexpr auto oracle = Dialect::Oracle;
      const auto mismatch = compileRoutine(oracle, "BEGIN FOR n NUMBER IN "
          "(EXECUTE IMMEDIATE 'SELECT :x, :x FROM DUAL' USING 1) LOOP NULL; END LOOP; END;");
      require(mismatch.ok() && mismatch.runtimeDiagnostics.size() == 2 &&
                  mismatch.runtimeDiagnostics[0].code == DiagnosticCode::RoutineArgumentCount &&
                  mismatch.runtimeDiagnostics[1].code == DiagnosticCode::InvalidQueryShape,
              "Oracle dynamic iterator did not distinguish positional bind and output width risks from compile errors");
      const std::string sql = "DECLARE opened SYS_REFCURSOR; BEGIN "
          "OPEN opened FOR SELECT 3 FROM DUAL; FOR n NUMBER IN VALUES OF (opened), "
          "(EXECUTE IMMEDIATE 'SELECT :x FROM DUAL' USING 8) WHEN n>1 LOOP NULL; END LOOP; CLOSE opened; END;";
      const auto result = good(oracle, oracle, sql);
      require(result.sql.find("VALUES OF (") != std::string::npos &&
                  result.sql.find("EXECUTE IMMEDIATE 'SELECT :x FROM DUAL' USING 8") != std::string::npos,
              "Oracle runtime cursor iteration did not preserve its source and input bind");
      require(compileRoutine(oracle, result.sql).ok(), "emitted Oracle cursor controls did not round-trip");
    }
    {
      constexpr auto oracle = Dialect::Oracle;
      const std::string sql = "<<named_block>> DECLARE CURSOR choose_id(value NUMBER) IS SELECT value AS id FROM DUAL; "
          "BEGIN FOR item IN named_block.choose_id(3) WHEN item.id > 1, "
          "(SELECT item.id + 1 AS id FROM DUAL) WHILE item.id < 5 LOOP "
          "DBMS_OUTPUT.PUT_LINE(item.id); END LOOP; END;";
      const auto result = good(oracle, oracle, sql);
      require(result.sql.find(".\"CHOOSE_ID\"(3) WHEN") != std::string::npos &&
                  result.sql.find(" WHILE ") != std::string::npos,
              "Oracle cursor control lost its block qualifier or predicate on generation");
      const auto compiled = compileRoutine(oracle, result.sql);
      require(compiled.ok() && compiled.queryLoopRecords.size() == 1,
              "cursor controls lost their shared implicit result record during round-trip");
      ConversionOptions older;
      older.targetLanguage.emplace().oracleMajor = 19;
      bad(oracle, oracle, sql, older);
    }
    {
      constexpr auto maria = Dialect::MariaDB;
      const std::string sql = "CREATE OR REPLACE DEFINER=CURRENT_ROLE TRIGGER normalize_stock "
          "BEFORE UPDATE ON stock FOR EACH ROW FOLLOWS annotate_source "
          "BEGIN DECLARE increment_by INT DEFAULT 2; "
          "IF OLD.quantity < 0 THEN SET NEW.quantity=0; "
          "ELSE SET NEW.quantity=NEW.quantity+increment_by; END IF; END;";
      LanguageOptions language;
      language.mariaDbVersion = std::pair{11, 4};
      const auto compiled = compileRoutine(maria, sql, language);
      require(compiled.ok() && compiled.ast.mySqlTrigger && compiled.ast.mySqlTrigger->currentRole &&
                  compiled.ast.mySqlTrigger->oldRow && compiled.ast.mySqlTrigger->newRow,
              "MariaDB did not bind the trigger's deployment and transition row context");
      const auto result = good(maria, maria, sql);
      require(result.sql.find("CREATE OR REPLACE DEFINER = CURRENT_ROLE TRIGGER") != std::string::npos &&
                  result.sql.find("FOLLOWS") != std::string::npos,
              "MariaDB trigger generation removed replacement, role or order semantics");
      bad(maria, Dialect::MySQL, sql);
    }
    {
      constexpr auto maria = Dialect::MariaDB;
      ConversionOptions options;
      options.language.mariaDbVersion = std::pair{12, 0};
      const std::string definition = "CREATE TRIGGER observe_stock BEFORE INSERT OR UPDATE OR DELETE OF quantity "
          "ON stock FOR EACH ROW BEGIN IF INSERTING THEN SET @original = OLD.quantity; "
          "ELSEIF DELETING THEN SET @changed = NEW.quantity; END IF; END;";
      const auto compiled = compileRoutine(maria, definition, options.language);
      require(compiled.ok() && compiled.ast.mySqlTrigger && compiled.ast.mySqlTrigger->oldRow &&
                  compiled.ast.mySqlTrigger->newRow &&
                  compiled.ast.mySqlTrigger->header.additionalEvents ==
                      std::vector<TriggerEvent>{TriggerEvent::Update, TriggerEvent::Delete},
              "MariaDB did not retain the additional event arms and transition rows");
      bool predicate = false, nullableOld = false, nullableNew = false;
      for (const auto &step : compiled.model.nodes)
        for (const auto &query : step.code.queries)
          for (std::size_t id = 1; id < query.expressions.size(); ++id) {
            const auto &value = query.expressions.at(id);
            const auto type = step.code.types.get(value.sqlType);
            predicate |= value.kind == ExprKind::MariaDbTriggerPredicate && value.value == "INSERTING" &&
                type.family == TypeFamily::Boolean && type.nullability == Nullability::NotNull;
            nullableOld |= value.localSymbol == compiled.ast.mySqlTrigger->oldRow &&
                value.localRecordMember && type.nullability == Nullability::Nullable;
            nullableNew |= value.localSymbol == compiled.ast.mySqlTrigger->newRow &&
                value.localRecordMember && type.nullability == Nullability::Nullable;
          }
      require(predicate && nullableOld && nullableNew,
              "MariaDB trigger event predicates and absent row versions lost their model types");
      const auto result = good(maria, maria, definition, options);
      require(result.sql.find("INSERT OR UPDATE OR DELETE OF") != std::string::npos &&
                  result.sql.find("IF INSERTING THEN") != std::string::npos,
              "MariaDB generation changed the event order, column filter or condition");
      options.targetLanguage.emplace().mariaDbVersion = std::pair{11, 8};
      bad(maria, maria, definition, options);
      bad(maria, maria, "CREATE TRIGGER tr BEFORE INSERT ON stock FOR EACH ROW SET @x = INSERTING;", options);
      good(maria, maria, "CREATE TRIGGER tr BEFORE UPDATE OF quantity ON stock FOR EACH ROW DO OLD.quantity;", options);
      options.targetLanguage->mariaDbVersion = std::pair{11, 4};
      bad(maria, maria, "CREATE TRIGGER tr BEFORE UPDATE OF quantity ON stock FOR EACH ROW DO OLD.quantity;", options);
    }
    {
      constexpr auto server = Dialect::SQLServer;
      const std::string constructors = "SELECT 1; SELECT JSON_ARRAY(42 NULL ON NULL RETURNING JSON);";
      ConversionOptions versions;
      versions.language.sqlServerMajor = 17;
      versions.targetLanguage.emplace().sqlServerMajor = 16;
      const auto rejected = convertSql(server, server, constructors, versions);
      require(!rejected.ok() && rejected.sql.empty() && !rejected.diagnostics.empty() &&
                  rejected.diagnostics.front().code == DiagnosticCode::UnsupportedVersion,
              "target SQL Server 2022 accepted SQL Server 2025 RETURNING JSON");
      versions.targetLanguage->sqlServerMajor = 17;
      good(server, server, constructors, versions);
      versions.language.sqlServerMajor = 16;
      bad(server, server, constructors, versions);
      versions.targetLanguage->extension = SqlExtension::DuckDb;
      bad(Dialect::PostgreSQL, Dialect::PostgreSQL, "SELECT 1", versions);
    }
    {
      constexpr auto my = Dialect::MySQL;
      ConversionOptions modes;
      modes.language.mysqlNoBackslashEscapes = true;
      modes.targetLanguage.emplace();
      const auto converted = good(my, my, R"(SELECT 'a\b';)", modes);
      const auto validated = compile(my, converted.sql, *modes.targetLanguage);
      require(validated->ok(), "target string failed to parse");
      const auto &query = validated->model.front();
      require(query.expressions.at(query.projections.front().expression).value == R"(a\b)",
              "target string escaping changed the value");
    }

    {
      const std::string source="CREATE PROCEDURE audit_string_loop() BEGIN DECLARE i INT DEFAULT 1; DECLARE s2_len INT DEFAULT 10; DECLARE cv1 VARBINARY(255) DEFAULT ''; WHILE i <= s2_len DO SET cv1 = INSERT(cv1, i + 1, 1, CHAR(i)); SET i = i + 1; END WHILE; END;";
      const auto routine=compileRoutine(Dialect::MySQL,source);
      require(routine.ok(),routine.diagnostics.empty()?"missing routine body":routine.diagnostics.front().message.c_str());
      const auto script=checkSqlScript(Dialect::MySQL,source);
      require(script.ok(),script.diagnostics.empty()?"incomplete script":script.diagnostics.front().message.c_str());
      good(Dialect::MySQL,Dialect::MySQL,source);
    }

    {
      constexpr auto my = Dialect::MySQL;
      const std::string lock = "LOCK TABLE inventory AS sample LOW_PRIORITY WRITE;";
      require(!compile(my, lock)->ok(), "removed LOW_PRIORITY WRITE accepted in default MySQL grammar");
      LanguageOptions old;
      old.mysqlLegacyLockPriority = true;
      const auto accepted = compile(my, lock + " UNLOCK TABLES;", old);
      require(accepted->ok() && accepted->model.at(0).transactionEffect == TransactionEffect::ImplicitCommit &&
                  accepted->model.at(1).transactionEffect == TransactionEffect::Dynamic,
              "session lock transaction effects or MySQL 8.0 grammar were lost");
      const auto generated = generateSql(accepted->model, my);
      require(generated.ok() && generated.sql.find("LOW_PRIORITY WRITE") != std::string::npos,
              "MySQL 8.0 lock mode was dropped during generation");
      bad(my, Dialect::PostgreSQL, "LOCK TABLE inventory WRITE;");
      bad(my, Dialect::MariaDB, "UNLOCK TABLES;");
    }

    {
      const std::string sql = "SELECT string_agg(n, ',' ORDER BY a ASC NULLS FIRST, n DESC) FROM names;";
      const auto same = good(Dialect::PostgreSQL, Dialect::PostgreSQL, sql);
      require(same.sql.find("ORDER BY \"a\" ASC NULLS FIRST, \"n\" DESC") != std::string::npos,
              "aggregate argument ordering was not preserved");
      bad(Dialect::PostgreSQL, Dialect::MySQL, sql);
    }

    {
      constexpr auto pg = Dialect::PostgreSQL;
      const std::string roles = "CREATE ROLE base_reader NOLOGIN; "
          "CREATE USER \"App Worker\" ENCRYPTED PASSWORD 'fixture-pass' VALID UNTIL 'infinity' "
          "CONNECTION LIMIT 8 IN ROLE base_reader; "
          "ALTER ROLE \"App Worker\" IN DATABASE app SET search_path = public, \"$user\"; "
          "ALTER ROLE ALL SET statement_timeout FROM CURRENT; "
          "ALTER USER \"App Worker\" PASSWORD NULL; ALTER ROLE \"App Worker\" RESET ALL; "
          "ALTER USER \"App Worker\" RENAME TO app_worker; DROP ROLE IF EXISTS app_worker, base_reader;";
      const auto roundtrip = good(pg, pg, roles);
      require(roundtrip.sql.find("CREATE USER \"App Worker\" ") != std::string::npos &&
                  roundtrip.sql.find("SET \"statement_timeout\" FROM CURRENT") != std::string::npos &&
                  roundtrip.sql.find("ENCRYPTED PASSWORD 'fixture-pass'") != std::string::npos,
              "PostgreSQL role aliases, password or role defaults were lost");
      const auto ast = compile(pg, roles);
      require(ast->ok() && dumpModel(*ast).find("fixture-pass") == std::string::npos,
              "the IR inspection output exposed a role password");
      const auto formatted = formatSql(pg, "create role r nologin connection limit 12 in role \"Case Role\";");
      require(formatted.ok() && formatted.sql.find("NOLOGIN") != std::string::npos &&
                  formatted.sql.find("\"Case Role\"") != std::string::npos && checkSqlScript(pg, formatted.sql).ok(),
              "role formatter changed quoted names or left role attributes unformatted");
      bad(pg, Dialect::MySQL, "CREATE USER app_user;");
      for (const auto *invalid : {"CREATE ROLE pg_reserved;", "CREATE ROLE r LOGIN NOLOGIN;",
                                  "CREATE ROLE r ENCRYPTED PASSWORD NULL;", "CREATE ROLE r IN ROLE r;",
                                  "CREATE ROLE r VALID UNTIL now();", "ALTER ROLE r CONNECTION LIMIT -2;",
                                  "ALTER ROLE r SET LOCAL search_path TO public;", "DROP ROLE r CASCADE;",
                                  "CREATE ROLE r; DROP ROLE r; ALTER ROLE r LOGIN;"})
        require(!checkSqlScript(pg, invalid).ok(), "invalid PostgreSQL role command passed checking");
      require(checkSqlScript(pg, "BEGIN; CREATE ROLE r; ROLLBACK; CREATE ROLE r; "
                                 "BEGIN; SAVEPOINT before_rename; ALTER ROLE r RENAME TO renamed; "
                                 "ROLLBACK TO SAVEPOINT before_rename; ALTER ROLE r NOLOGIN; COMMIT;").ok(),
              "role declarations did not follow transaction and savepoint rollback");
      const auto scope = "CREATE ROLE r; ALTER ROLE r IN DATABASE production SET search_path TO hidden; "
                         "CREATE ROLE member IN ROLE r;";
      require(checkSqlScript(pg, scope).ok(), "role configuration changed the current compilation namespace");
    }

    {
      constexpr auto pg = Dialect::PostgreSQL;
      const std::string parent = "CREATE TABLE valid_prices (id INT, during daterange, note TEXT, "
          "PRIMARY KEY (id, during WITHOUT OVERLAPS) INCLUDE (note)); ";
      const std::string child = "CREATE TABLE valid_orders (price_id INT, during daterange, "
          "FOREIGN KEY (price_id, PERIOD during) REFERENCES valid_prices (id, PERIOD during) "
          "MATCH FULL ON DELETE NO ACTION);";
      const auto generated = good(pg, pg, parent + child);
      require(generated.sql.find("\"during\" WITHOUT OVERLAPS) INCLUDE (\"note\")") != std::string::npos &&
                  generated.sql.find("(\"price_id\", PERIOD \"during\")") != std::string::npos &&
                  generated.sql.find("MATCH FULL ON DELETE NO ACTION") != std::string::npos &&
                  checkSqlScript(pg, generated.sql).ok(), "temporal constraints lost their key or coverage semantics");
      ConversionOptions older;
      older.targetLanguage.emplace().postgresMajor = 17;
      const auto downgrade = convertSql(pg, pg, parent, older);
      require(!downgrade.ok() && downgrade.diagnostics.front().code == DiagnosticCode::UnsupportedVersion,
              "PG17 conversion accepted a PG18 temporal constraint");
      bad(pg, Dialect::MySQL, parent);
      for (const auto *invalid : {"CREATE TABLE bad_key (during daterange, UNIQUE (during WITHOUT OVERLAPS));",
                                  "CREATE TABLE bad_key (id INT, n INT, PRIMARY KEY (id, n WITHOUT OVERLAPS));",
                                  "CREATE TABLE bad_fk (id INT, during daterange, FOREIGN KEY (id, PERIOD during) "
                                                    "REFERENCES valid_prices (id, during));",
                                  "CREATE TABLE bad_fk (id INT, during int4range, FOREIGN KEY (id, PERIOD during) "
                                                    "REFERENCES valid_prices);",
                                  "CREATE TABLE bad_fk (id INT, during daterange, FOREIGN KEY (id, PERIOD during) "
                                                    "REFERENCES valid_prices ON UPDATE CASCADE);",
                                  "CREATE TABLE bad_fk (id INT, during daterange, FOREIGN KEY (id, during) "
                                                    "REFERENCES valid_prices);"})
        require(!checkSqlScript(pg, parent + invalid).ok(), "invalid PostgreSQL temporal constraint passed");
      const auto alter = "CREATE TABLE valid_prices (id INT, during daterange); "
                         "ALTER TABLE valid_prices ADD PRIMARY KEY (id, during WITHOUT OVERLAPS); ";
      require(checkSqlScript(pg, alter + child).ok(), "an ALTER temporal key was invisible to a later foreign key");
      const auto ordinary = "CREATE TABLE valid_prices (id INT, during daterange, PRIMARY KEY (id, during)); ";
      require(!checkSqlScript(pg, ordinary + child).ok(), "an ordinary primary key satisfied PERIOD coverage");
      for (const auto *dml : {"UPDATE t FOR PORTION OF during FROM 1 TO 5 SET id=11;",
                              "DELETE FROM t FOR PORTION OF during FROM 1 TO 5;"})
        require(!checkSqlScript(pg, dml).ok(), "unreleased PostgreSQL FOR PORTION syntax was accepted");
    }

    {
      constexpr auto pg = Dialect::PostgreSQL;
      ConversionOptions options;
      options.language.postgresMajor = 19;
      const std::string routine = "CREATE FUNCTION audit_ddl() RETURNS event_trigger AS $$ "
          "BEGIN IF tg_event = 'ddl_command_end' AND tg_tag = 'CREATE TABLE' THEN RETURN; END IF; END; "
          "$$ LANGUAGE plpgsql; ";
      const std::string trigger = "CREATE EVENT TRIGGER audit_ddl_trigger ON ddl_command_end "
          "WHEN TAG IN ('create table') EXECUTE FUNCTION audit_ddl();";
      const auto body = compileRoutine(pg, routine, options.language);
      require(body.ok() && body.ast.postgresEventTrigger && routineSignature(body.ast).kind == RoutineKind::EventTriggerFunction,
              "PL/pgSQL did not bind its event trigger callback context");
      const auto native = good(pg, pg, routine + trigger, options);
      require(native.sql.find("WHEN TAG IN ('CREATE TABLE')") != std::string::npos &&
                  checkSqlScript(pg, native.sql, options.language).ok(),
              "event trigger filter or callback was not preserved");
      bad(pg, Dialect::MySQL, trigger, options);
      options.targetLanguage.emplace().postgresMajor = 10;
      const auto old = good(pg, pg, trigger, options);
      require(old.sql.find("EXECUTE PROCEDURE") != std::string::npos && old.changes.size() == 1 &&
                  old.changes.front().kind == ConversionChangeKind::TriggerCallbackSyntax,
              "older PostgreSQL callback syntax was not recorded");
      options.targetLanguage->postgresMajor = 16;
      const auto login = convertSql(pg, pg, "CREATE EVENT TRIGGER login_notice ON login EXECUTE FUNCTION callback();", options);
      require(!login.ok() && login.diagnostics.front().code == DiagnosticCode::UnsupportedVersion,
              "a PostgreSQL 16 target accepted a LOGIN event trigger");
      const auto badSignature = checkSqlScript(pg,
          "CREATE FUNCTION audit_ddl() RETURNS integer LANGUAGE SQL AS $$ SELECT 1 $$; " + trigger, options.language);
      require(!badSignature.ok() && badSignature.diagnostics.front().code == DiagnosticCode::InvalidQueryShape,
              "an ordinary function was accepted as an event trigger callback");
    }

    {
      constexpr auto pg = Dialect::PostgreSQL;
      ConversionOptions options;
      options.language.postgresMajor = 19;
      const std::string script = "CREATE FOREIGN DATA WRAPPER adapter NO HANDLER NO CONNECTION; "
          "CREATE SERVER reports FOREIGN DATA WRAPPER adapter OPTIONS (host 'FixtureHost'); "
          "CREATE USER MAPPING FOR CURRENT_USER SERVER reports OPTIONS (password 'FixturePassword'); "
          "CREATE FOREIGN TABLE remote_orders (id int OPTIONS (column_name 'FixtureColumn')) "
          "SERVER reports OPTIONS (table_name 'FixtureName'); "
          "ALTER FOREIGN TABLE remote_orders OPTIONS (SET table_name 'FixtureRenamed'); "
          "SELECT id FROM remote_orders;";
      const auto parsed = compile(pg, script, options.language);
      require(parsed->ok(), "foreign-data script failed to compile");
      const auto &table = parsed->model.queries.back().tables.front();
      require(table.definition && table.definition->postgresForeignServer == "reports",
              "foreign table lost its server identity during local name resolution");
      for (const auto &dump : {dumpAST(*parsed), dumpModel(*parsed)}) {
        require(dump.find("postgresForeignData") != std::string::npos &&
                    dump.find("postgresForeignTable") != std::string::npos &&
                    dump.find("FixtureHost") == std::string::npos && dump.find("FixturePassword") == std::string::npos &&
                    dump.find("FixtureColumn") == std::string::npos && dump.find("FixtureName") == std::string::npos &&
                    dump.find("FixtureRenamed") == std::string::npos,
                "foreign-data AST or model dump exposed private option values");
      }
      const auto generated = good(pg, pg, script, options);
      require(generated.sql.find("ALTER FOREIGN TABLE \"remote_orders\" OPTIONS (SET") != std::string::npos &&
                  generated.sql.find("FixturePassword") != std::string::npos &&
                  checkSqlScript(pg, generated.sql, options.language).ok(),
              "foreign-data SQL generation changed its table options or deployment");
      bad(pg, Dialect::MySQL, script, options);
      MemoryCatalog catalog;
      TableDefinition remote{"app", "public", "remote_orders", {{"id", ValueType::Integer}}};
      remote.postgresForeignServer = "reports";
      catalog.tables.push_back(std::move(remote));
      options.catalog = &catalog;
      options.names = {"app", "public", pg};
      bad(pg, Dialect::MySQL, "SELECT id FROM remote_orders;", options);
      const auto malformed = outlineSql(pg, "CREATE USER MAPPING FOR CURRENT_USER SERVER reports OPTIONS (password 'secret',);");
      require(malformed.roots.size() == 1 && malformed.roots.front().label.find("secret") == std::string::npos,
              "outline of an invalid foreign-data command exposed credentials");
      options.targetLanguage.emplace().postgresMajor = 18;
      const auto older = convertSql(pg, pg, "CREATE FOREIGN DATA WRAPPER adapter NO CONNECTION;", options);
      require(!older.ok() && older.diagnostics.front().code == DiagnosticCode::UnsupportedVersion,
              "CONNECTION callback was emitted for an older PostgreSQL server");
    }

    {
      constexpr auto oracle = Dialect::Oracle;
      ConversionOptions options;
      options.language.oracleMajor = 23;
      options.language.oracleReleaseUpdate = 26;
      const std::string script = "CREATE OR REPLACE NONEDITIONABLE SYNONYM app.writer FOR core.orders@remote.example; "
          "CREATE PUBLIC SYNONYM IF NOT EXISTS reports FOR missing_relation; "
          "CREATE SYNONYM local_config SHARING = NONE FOR core.settings; "
          "ALTER PUBLIC SYNONYM IF EXISTS reports COMPILE; "
          "ALTER SYNONYM app.writer EDITIONABLE; DROP PUBLIC SYNONYM IF EXISTS reports FORCE;";
      const auto generated = good(oracle, oracle, script, options);
      require(generated.sql.find("CREATE OR REPLACE NONEDITIONABLE SYNONYM \"APP\".\"WRITER\"") != std::string::npos &&
                  generated.sql.find("@\"REMOTE\".\"EXAMPLE\"") != std::string::npos &&
                  generated.sql.find("DROP PUBLIC SYNONYM IF EXISTS \"REPORTS\" FORCE") != std::string::npos &&
                  checkSqlScript(oracle, generated.sql, options.language).ok(),
              "Oracle synonym qualification, database link or deployment options were lost");
      require(checkSqlScript(oracle, "CREATE SYNONYM future_report FOR reporting.orders;").ok(),
              "a valid Oracle synonym was rejected because its target might be absent");
      for (const auto *invalid : {"CREATE PUBLIC SYNONYM app.a FOR t;", "CREATE SYNONYM a FOR a;",
                                  "ALTER PUBLIC SYNONYM a EDITIONABLE;", "ALTER SYNONYM a COMPILE NONEDITIONABLE;",
                                  "CREATE OR REPLACE SYNONYM IF NOT EXISTS a FOR t;", "CREATE SYNONYM a FOR x.y.z;"})
        require(!checkSqlScript(oracle, invalid, options.language).ok(), "invalid Oracle synonym command passed");
      options.targetLanguage.emplace().oracleMajor = 19;
      options.targetLanguage->oracleReleaseUpdate = 27;
      const auto older = convertSql(oracle, oracle, "DROP SYNONYM IF EXISTS missing_report;", options);
      require(!older.ok() && older.diagnostics.front().code == DiagnosticCode::UnsupportedVersion,
              "guarded synonym DDL accepted an Oracle version without the guard");
      bad(oracle, Dialect::PostgreSQL, "CREATE SYNONYM reporting FOR app.report;");
    }

    {
      constexpr auto oracle = Dialect::Oracle;
      const std::string header = "create function score_twice(p number) return varchar2 ";
      const std::string scalar = header + "sql_macro(type => scalar) as begin return 'score_twice.p * 2'; end;\n/\n";
      const std::string table = "create function region_ids return varchar2 sql_macro "
          "as begin return 'SELECT 1 AS id FROM dual'; end;\n/\n";
      const auto script = scalar + "SELECT score_twice(7) AS score FROM dual;";
      const auto generated = good(oracle, oracle, script);
      require(generated.sql.find("SQL_MACRO(SCALAR)") != std::string::npos &&
                  generated.sql.find("AUTHID") == std::string::npos &&
                  generated.modelJson.find("\"oracleSqlMacro\":{\"kind\":\"scalar\"") != std::string::npos &&
                  checkSqlScript(oracle, generated.sql).ok(),
              "Oracle SQL macro generation lost the attribute or its native invocation semantics");
      const auto formatted = formatSql(oracle, script);
      require(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("SQL_MACRO") != std::string::npos &&
                  formatted.sql.find("'score_twice.p * 2'") != std::string::npos &&
                  formatSql(oracle, formatted.sql).sql == formatted.sql,
              "Oracle SQL macro formatting changed returned SQL or failed to reach a stable format");
      require(!checkSqlScript(oracle, scalar + "SELECT score_twice() FROM dual;").ok(),
              "Oracle SQL macro parameters were not retained by script binding");
      require(!checkSqlScript(oracle, table + "SELECT region_ids() FROM dual;").ok() &&
                  checkSqlScript(oracle, table + "BEGIN DBMS_OUTPUT.PUT_LINE(region_ids()); END;\n/").ok(),
              "Oracle SQL and PL/SQL disagree on whether a table macro returns its definition text");
      const auto rows = table + "SELECT r.id FROM TABLE(region_ids()) r;";
      const auto emittedRows = good(oracle, oracle, rows);
      require(emittedRows.sql.find("TABLE(") != std::string::npos &&
                  emittedRows.modelJson.find("\"oracleMacroExpansion\":\"table\"") != std::string::npos &&
                  emittedRows.modelJson.find("\"oracleRowSource\":{\"form\":\"collection\"") != std::string::npos &&
                  checkSqlScript(oracle, emittedRows.sql).ok(),
              "Oracle table macro wrapper or macro binding was lost during generation");
      require(!checkSqlScript(oracle, scalar + "SELECT * FROM score_twice(7);").ok(),
              "a known Oracle scalar macro was accepted as a row source");
      const auto collections = "SELECT n.column_value FROM (SELECT SYS.ODCINUMBERLIST(1,2) AS nums FROM dual) d, "
          "TABLE(d.nums) n; SELECT n.column_value FROM TABLE(SELECT SYS.ODCINUMBERLIST(1,2) FROM dual) n;";
      require(checkSqlScript(oracle, good(oracle, oracle, collections).sql).ok(),
              "Oracle collection row sources lost their subquery or left scope");
      bad(oracle, Dialect::PostgreSQL, "SELECT * FROM TABLE(SYS.ODCINUMBERLIST(1,2));");
      bad(oracle, Dialect::PostgreSQL, scalar);
      const auto definitions = scalar + table + "CREATE TABLE measurements(n NUMBER, id NUMBER);";
      require(checkSqlScript(oracle, definitions +
                  "CREATE VIEW v AS SELECT score_twice(n) AS score FROM measurements;").ok(),
              "a supported Oracle view rejected a SQL macro");
      for (const auto *invalid : {
          "CREATE INDEX ix ON measurements(score_twice(n) + 2);",
          "ALTER TABLE measurements ADD (v NUMBER GENERATED ALWAYS AS (score_twice(n)));",
          "CREATE MATERIALIZED VIEW mv AS SELECT score_twice(n) AS score FROM measurements;",
          "CREATE MATERIALIZED VIEW mv AS SELECT id FROM (SELECT id FROM region_ids()) r;"}) {
        const auto checked = checkSqlScript(oracle, definitions + invalid);
        require(!checked.ok() &&
                    std::any_of(checked.diagnostics.begin(), checked.diagnostics.end(), [](const auto &diagnostic) {
                      return diagnostic.message.find("Oracle SQL macros are not allowed") != std::string::npos;
                    }),
                "an unsupported Oracle macro use was not attributed to the macro call");
      }
      ConversionOptions downgrade;
      downgrade.targetLanguage.emplace().oracleMajor = 19;
      downgrade.targetLanguage->oracleReleaseUpdate = 28;
      const auto older = convertSql(oracle, oracle, scalar, downgrade);
      require(!older.ok() && older.diagnostics.front().code == DiagnosticCode::UnsupportedVersion &&
                  good(oracle, oracle, table, downgrade).sql.find("SQL_MACRO\n") != std::string::npos,
              "Oracle 19c target accepted a scalar macro or lost its implicit table macro syntax");
      downgrade.targetLanguage->extension = SqlExtension::OceanBaseOracle;
      bad(oracle, oracle, table, downgrade);
    }

    {
      constexpr auto oracle = Dialect::Oracle;
      ConversionOptions options;
      options.language.oracleMajor = 23;
      options.language.oracleReleaseUpdate = 26;
      const std::string script = "create shared database link sales.example@branch connect to reader identified by "
          "SampleReaderPwd authenticated by proxy identified by \"sample ProxyPwd\" using 'HiddenTestDescriptor'; "
          "alter shared database link if exists sales.example@branch authenticated by proxy identified by OtherSamplePwd;";
      const auto parsed = compile(oracle, script, options.language);
      require(parsed->ok() && parsed->model.roots.size() == 2, "Oracle database link DDL failed");
      for (const auto &dump : {dumpAST(*parsed), dumpModel(*parsed)}) {
        require(dump.find("oracleDatabaseLink") != std::string::npos &&
                    dump.find("SALES.EXAMPLE@BRANCH") != std::string::npos &&
                    dump.find("SampleReaderPwd") == std::string::npos && dump.find("sample ProxyPwd") == std::string::npos &&
                    dump.find("HiddenTestDescriptor") == std::string::npos &&
                    dump.find("OtherSamplePwd") == std::string::npos,
                "Oracle database link dump dropped its identity or exposed credentials");
      }
      const auto invalidOutline = outlineSql(oracle,
          "CREATE DATABASE LINK reporting CONNECT TO reader IDENTIFIED BY 'SampleReaderPwd';");
      require(invalidOutline.roots.size() == 1 &&
                  invalidOutline.roots.front().label == "CREATE DATABASE LINK",
              "Oracle database link outline exposed malformed credential text");
      const auto native = good(oracle, oracle, script, options);
      require(native.sql.find("SALES.EXAMPLE@BRANCH") != std::string::npos &&
                  native.sql.find(" IDENTIFIED BY SampleReaderPwd") != std::string::npos &&
                  native.sql.find(" IDENTIFIED BY \"sample ProxyPwd\"") != std::string::npos &&
                  checkSqlScript(oracle, native.sql, options.language).ok(),
              "Oracle database link regeneration changed its credentials or syntax");
      FormatOptions styling;
      styling.language = options.language;
      const auto formatted = formatSql(oracle, script, {}, styling);
      require(formatted.ok() && formatted.sql.find("SampleReaderPwd") != std::string::npos &&
                  checkSqlScript(oracle, formatted.sql, options.language).ok(),
              "Oracle database link formatting changed password spelling or syntax");
      bad(oracle, Dialect::PostgreSQL, script, options);
      options.targetLanguage.emplace().oracleMajor = 19;
      options.targetLanguage->oracleReleaseUpdate = 27;
      const auto downgrade = convertSql(oracle, oracle, "DROP DATABASE LINK IF EXISTS sales.example;", options);
      require(!downgrade.ok() && downgrade.diagnostics.front().code == DiagnosticCode::UnsupportedVersion,
              "guarded database link DDL accepted an Oracle version without the guard");
      options.targetLanguage.reset();
      MemoryCatalog catalog;
      catalog.tables.push_back({"test", "APP", "SALES", {{"LOCAL_CODE", ValueType::Integer}}});
      options.catalog = &catalog;
      options.names = {"test", "APP", oracle};
      for (const auto *query : {"SELECT r.only_remote FROM sales@slow.example r;",
                                "INSERT INTO sales@slow.example (only_remote) VALUES (1);",
                                "UPDATE sales@slow.example r SET r.only_remote = 2 WHERE r.only_remote = 1;",
                                "DELETE FROM sales@slow.example WHERE only_remote = 2;"}) {
        const auto reemitted = good(oracle, oracle, query, options);
        require(reemitted.sql.find("@\"SLOW.EXAMPLE\"") != std::string::npos &&
                    checkSqlScript(oracle, reemitted.sql, options.language, &catalog, options.names).ok(),
                "Oracle remote relation round trip lost its link or bound to a local object");
        bad(oracle, Dialect::PostgreSQL, query, options);
      }
    }

    {
      constexpr auto oracle = Dialect::Oracle;
      using Status = OracleSynonymResolution;
      const NameResolutionContext names{"test", "APP", oracle};
      const auto bind = [&](std::string sql, const CatalogSnapshot *catalog = nullptr) {
        return compile(oracle, std::move(sql), {}, catalog, names);
      };
      const std::string setup = "CREATE TABLE core.orders (id INT, amount INT); "
                                "CREATE SYNONYM direct_orders FOR core.orders; "
                                "CREATE SYNONYM orders_alias FOR direct_orders; ";
      const auto goodChain = bind(setup + "SELECT o.amount FROM orders_alias o;");
      require(goodChain->ok() && goodChain->model.queries.back().tables.front().oracleSynonym == Status::Resolved &&
                  goodChain->model.queries.back().tables.front().definition->schema == "CORE",
              "Oracle synonym chain did not bind to the target's columns");
      const auto hasDiagnostic = [](const auto &result, DiagnosticCode code, std::string_view message) {
        return std::any_of(result->diagnostics.begin(), result->diagnostics.end(), [&](const auto &diagnostic) {
          return diagnostic.code == code && diagnostic.message.find(message) != std::string::npos;
        });
      };
      require(hasDiagnostic(bind(setup + "SELECT o.missing FROM orders_alias o;"), DiagnosticCode::UnknownColumn, "column"),
              "known Oracle synonym accepted an invalid column");
      require(hasDiagnostic(bind(setup + "DROP TABLE core.orders; SELECT * FROM orders_alias;"),
                            DiagnosticCode::UnknownTable, "synonym target"), "dropped Oracle target remained resolvable");
      require(hasDiagnostic(bind("CREATE SYNONYM a FOR b; CREATE SYNONYM b FOR a; SELECT * FROM a;"),
                            DiagnosticCode::InvalidQueryShape, "circular Oracle synonym"), "synonym cycle was not diagnosed");
      const auto remote = bind(setup + "CREATE SYNONYM remote_orders FOR core.orders@remote; SELECT x.col FROM remote_orders x;");
      require(remote->ok() && remote->model.queries.back().tables.front().oracleSynonym == Status::Remote &&
                  !remote->model.queries.back().tables.front().definition, "remote Oracle alias bound to a local table");
      const std::string publicSetup = "CREATE TABLE core.orders (id INT); CREATE PUBLIC SYNONYM orders_alias FOR core.orders; ";
      const auto provisional = bind(publicSetup + "SELECT o.unknown_column FROM orders_alias o;");
      require(provisional->ok() && provisional->model.queries.back().tables.front().oracleSynonym == Status::Provisional,
              "open schema produced a definitive error from a public synonym's provisional target");
      MemoryCatalog completeSchema;
      const auto wrongScope = bind(publicSetup + "SELECT * FROM app.orders_alias;", &completeSchema);
      require(hasDiagnostic(wrongScope, DiagnosticCode::UnknownTable, "snapshot"),
              "explicit outer schema incorrectly fell back to a public synonym");
      const auto qualifiedTarget = bind(publicSetup + "CREATE SYNONYM report FOR core.orders_alias; SELECT id FROM report;",
                                       &completeSchema);
      require(qualifiedTarget->ok() && qualifiedTarget->model.queries.back().tables.front().oracleSynonym == Status::Resolved,
              "a qualified synonym target did not try a public alias within the chain");
      const auto shadow = bind(publicSetup + "CREATE TABLE app.orders_alias (local_code INT); "
                                           "SELECT local_code FROM orders_alias;");
      require(shadow->ok() && shadow->model.queries.back().tables.front().oracleSynonym == Status::None,
              "a public synonym shadowed the local relation");

      ScriptContext context(oracle, nullptr, names);
      const auto script = bind(setup);
      require(script->ok(), "Oracle synonym deployment invalid");
      for (const auto root : script->model.roots)
        require(!context.observe(script->model, root), "could not retain Oracle synonym deployment");
      ConversionOptions options;
      options.names = names;
      options.catalog = &context;
      const auto translated = convertSql(oracle, Dialect::PostgreSQL, "SELECT amount FROM orders_alias;", options);
      require(!translated.ok() && translated.sql.empty() && translated.diagnostics.front().message.find("synonym") != std::string::npos,
              "Oracle synonym reference crossed engines without a target mapping");
      const auto regenerated = good(oracle, oracle, "SELECT amount FROM orders_alias;", options);
      require(regenerated.sql.find("\"ORDERS_ALIAS\"") != std::string::npos, "native regeneration replaced the synonym spelling");
    }

    {
      constexpr auto mysql = Dialect::MySQL;
      ConversionOptions options;
      options.language.mySqlVersion = MySqlVersion{8, 4, 11};
      std::string boundary;
      for (int i = 0; i < 255; ++i) boundary += u8"\U0001f642";
      const auto declaration = [](const std::string &type, const std::string &member) {
        return "CREATE TABLE test_choices (choice " + type + "('" + member + "')) CHARACTER SET utf8mb4;";
      };
      for (const std::string type : {"ENUM", "SET"}) {
        const auto source = declaration(type, boundary + "  ");
        require(compile(mysql, source, options.language)->ok(), "a 255-character multibyte MySQL member failed");
        const auto generated = good(mysql, mysql, source, options);
        require(generated.sql.find(boundary) != std::string::npos, "MySQL regeneration corrupted a multibyte member");
        const auto malformed = compile(mysql, declaration(type, boundary + "X"), options.language);
        require(!malformed->ok() && malformed->diagnostics.front().code == DiagnosticCode::InvalidQueryShape,
                "an oversized MySQL enumeration member was accepted");
      }
      require(compile(mysql, declaration("ENUM", "a,b"), options.language)->ok() &&
                  !compile(mysql, declaration("SET", "a,b"), options.language)->ok(),
              "MySQL ENUM and SET have different comma rules");
      for (const auto *invalid : {"CREATE TABLE enum_values (choice ENUM);",
                                  "CREATE TABLE enum_values (choice ENUM(1));",
                                  "CREATE TABLE set_values (choice SET('a') UNSIGNED);"})
        require(!compile(mysql, invalid, options.language)->ok(), "invalid MySQL ENUM or SET syntax was accepted");
      options.language.mySqlVersion = MySqlVersion{5, 7, 44};
      require(compile(mysql, declaration("ENUM", std::string(256, 'x')), options.language)->ok(),
              "modern MySQL ENUM member limits were imposed on 5.7");
    }

    {
      constexpr auto mysql = Dialect::MySQL;
      const std::string source = "insert delayed into jobs(id) values (1);";
      ConversionOptions options;
      options.language.mySqlVersion = MySqlVersion{8, 4, 11};
      const auto formatted = formatSql(mysql, source);
      require(formatted.ok() && formatted.sql.find("INSERT DELAYED") != std::string::npos,
              "MySQL formatting failed to retain the legacy DELAYED modifier");
      const auto native = good(mysql, mysql, source, options);
      require(native.sql.find("INSERT DELAYED") != std::string::npos,
              "native MySQL generation dropped the DELAYED compatibility warning");
      const auto postgres = good(mysql, Dialect::PostgreSQL, source, options);
      require(postgres.sql.find("DELAYED") == std::string::npos &&
                  postgres.changes.size() == 1 && postgres.changes.front().kind == ConversionChangeKind::LegacyInsertDelayed,
              "MySQL conversion failed to explain removing the ignored keyword");
      bad(mysql, Dialect::PostgreSQL, "REPLACE DELAYED INTO jobs (id) VALUES (1);", options);
      options.targetLanguage.emplace().mySqlVersion = MySqlVersion{5, 6, 0};
      bad(mysql, mysql, source, options);
      options.language.mySqlVersion = MySqlVersion{5, 6, 0};
      bad(mysql, Dialect::PostgreSQL, source, options);
      bad(mysql, Dialect::PostgreSQL, source);
    }

    {
      constexpr auto mysql = Dialect::MySQL;
      const std::string source = "CREATE ROLE IF NOT EXISTS 'reader'@'%'; "
          "create user if not exists 'writer'@'localhost' identified with caching_sha2_password by 'sample_one', "
          "'reviewer'@'localhost' identified by 'sample_two' DEFAULT ROLE 'reader'@'%' "
          "REQUIRE ISSUER '/CN=Issuer' SUBJECT '/CN=Subject' WITH MAX_USER_CONNECTIONS 3 MAX_USER_CONNECTIONS 4 "
          "PASSWORD EXPIRE INTERVAL 90 DAY PASSWORD HISTORY 5 PASSWORD HISTORY 6 PASSWORD REQUIRE CURRENT OPTIONAL "
          "FAILED_LOGIN_ATTEMPTS 2 PASSWORD_LOCK_TIME UNBOUNDED ACCOUNT LOCK ATTRIBUTE '{\"team\":\"sql\"}'; "
          "ALTER USER 'writer'@'localhost' IDENTIFIED BY 'sample_new' REPLACE 'sample_previous' RETAIN CURRENT PASSWORD; "
          "ALTER USER 'writer'@'localhost' DISCARD OLD PASSWORD; "
          "ALTER USER 'reviewer'@'localhost' DEFAULT ROLE NONE; "
          "RENAME USER 'writer'@'localhost' TO 'writer_new'@'localhost'; "
          "DROP USER IF EXISTS 'writer_new'@'localhost','reviewer'@'localhost'; DROP ROLE IF EXISTS reader;";
      const auto typed = compile(mysql, source);
      require(typed->ok() && typed->model.queries.at(1).mySqlAccount &&
                  typed->model.queries.at(1).transactionEffect == TransactionEffect::ImplicitCommit,
              "MySQL accounts were not represented as typed administrative DDL");
      for (const auto &dump : {dumpAST(*typed), dumpModel(*typed)})
        require(dump.find("mySqlAccount") != std::string::npos && dump.find("[redacted]") != std::string::npos &&
                    dump.find("sample_") == std::string::npos, "account SQL dump exposed an authentication secret");
      const auto rebuilt = good(mysql, mysql, source);
      require(rebuilt.sql.find("'writer'@'localhost'") != std::string::npos &&
                  rebuilt.sql.find("REQUIRE ISSUER '/CN=Issuer' AND SUBJECT '/CN=Subject'") != std::string::npos &&
                  rebuilt.sql.find("MAX_USER_CONNECTIONS 3 MAX_USER_CONNECTIONS 4") != std::string::npos &&
                  rebuilt.sql.find("PASSWORD HISTORY 5 PASSWORD HISTORY 6") != std::string::npos &&
                  rebuilt.sql.find("REPLACE 'sample_previous' RETAIN CURRENT PASSWORD") != std::string::npos &&
                  rebuilt.modelJson.find("sample_") == std::string::npos && checkSqlScript(mysql, rebuilt.sql).ok(),
              "native account regeneration changed ordering, escaping or authentication semantics");
      const auto formatted = formatSql(mysql, source);
      require(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("'writer'@'localhost'") != std::string::npos &&
                  checkSqlScript(mysql, formatted.sql).ok(), "formatter changed the MySQL account token boundaries");
      bad(mysql, Dialect::PostgreSQL, "CREATE USER writer IDENTIFIED BY 'sample_one';");
      bad(mysql, Dialect::MariaDB, "ALTER USER writer PASSWORD REQUIRE CURRENT;");
      require(checkSqlScript(mysql, "CREATE USER u IDENTIFIED WITH custom_plugin AS X'4142'; "
                                    "ALTER USER USER() IDENTIFIED BY RANDOM PASSWORD; "
                                    "CREATE USER IF NOT EXISTS CURRENT_USER();").ok(), "native authentication variant was rejected");
      const auto factors = good(mysql, mysql, "CREATE USER u IDENTIFIED BY 'sample_1' AND IDENTIFIED WITH second_plugin "
                                             "AS X'4142' AND IDENTIFIED BY RANDOM PASSWORD;");
      require(factors.sql.find("AND IDENTIFIED WITH 'second_plugin' AS X'4142'") != std::string::npos &&
                  factors.modelJson.find("4142") == std::string::npos, "multifactor plugin credential did not round-trip privately");
      for (const auto *invalid : {"CREATE USER u REQUIRE SSL AND X509;", "CREATE USER u ATTRIBUTE '[1]';",
                                  "CREATE USER u PASSWORD EXPIRE INTERVAL 0 DAY;", "CREATE USER u FAILED_LOGIN_ATTEMPTS 32768;",
                                  "CREATE USER u PASSWORD_LOCK_TIME 32768;", "DROP ROLE CURRENT_USER;",
                                  "ALTER USER a,b DEFAULT ROLE NONE;", "CREATE ROLE a IDENTIFIED BY 'sample_one';"})
        require(!checkSqlScript(mysql, invalid).ok(), "malformed account statement passed");
      LanguageOptions v57;
      v57.mySqlVersion = MySqlVersion{5, 7, 44};
      require(checkSqlScript(mysql, "CREATE USER u IDENTIFIED BY PASSWORD '*LEGACY';", v57).ok() &&
                  !checkSqlScript(mysql, "CREATE ROLE reader;", v57).ok(), "MySQL 5.7 account grammar was misclassified");
      ConversionOptions version;
      version.targetLanguage.emplace().mySqlVersion = MySqlVersion{8, 0, 17};
      require(!convertSql(mysql, mysql, "CREATE USER u IDENTIFIED BY RANDOM PASSWORD;", version).ok(),
              "the target version guard accepted random password generation on MySQL 8.0.17");
      version.targetLanguage->mySqlVersion = MySqlVersion{9, 0, 0};
      require(!convertSql(mysql, mysql, "CREATE USER u IDENTIFIED WITH mysql_native_password BY 'sample_one';", version).ok(),
              "a removed authentication plugin was emitted to MySQL 9.0");

      const auto password = good(mysql, mysql, "SET PASSWORD FOR writer@localhost = 'fixture_password' "
          "REPLACE 'fixture_prior' RETAIN CURRENT PASSWORD; SET PASSWORD TO RANDOM;");
      require(password.sql.find("SET PASSWORD FOR 'writer'@'localhost' = 'fixture_password'") != std::string::npos &&
                  password.sql.find("SET PASSWORD TO RANDOM") != std::string::npos &&
                  password.modelJson.find("fixture_") == std::string::npos,
              "typed password change lost its recipient, operation or redaction");
      require(checkSqlScript(mysql, "SET PASSWORD = PASSWORD('fixture_legacy');", v57).ok() &&
                  !checkSqlScript(mysql, "SET PASSWORD = PASSWORD('fixture_legacy');").ok(),
              "legacy password hashing was not version-scoped");
      const auto factorChange = good(mysql, mysql,
          "ALTER USER writer ADD 2 FACTOR IDENTIFIED WITH plugin_a ADD 3 FACTOR IDENTIFIED WITH plugin_b; "
          "ALTER USER writer MODIFY 2 FACTOR IDENTIFIED BY RANDOM PASSWORD ACCOUNT LOCK; "
          "ALTER USER writer DROP 2 FACTOR DROP 3 FACTOR; ALTER USER writer 2 FACTOR INITIATE REGISTRATION; "
          "ALTER USER USER() 3 FACTOR FINISH REGISTRATION SET CHALLENGE_RESPONSE AS X'4243'; "
          "ALTER USER writer 2 FACTOR UNREGISTER;");
      require(factorChange.sql.find("DROP 2 FACTOR DROP 3 FACTOR") != std::string::npos &&
                  factorChange.sql.find("USER() 3 FACTOR FINISH REGISTRATION SET CHALLENGE_RESPONSE AS X'4243'") != std::string::npos &&
                  factorChange.modelJson.find("4243") == std::string::npos,
              "multiple authentication factors changed operation or emitted a secret in IR");
      require(!checkSqlScript(mysql, "ALTER USER writer ADD 1 FACTOR IDENTIFIED BY 'fixture';").ok() &&
                  !checkSqlScript(mysql, "ALTER USER writer DROP 2 FACTOR 3 FACTOR;").ok() &&
                  !checkSqlScript(mysql, "ALTER USER writer DROP 2 FACTOR ADD 3 FACTOR IDENTIFIED BY 'fixture';").ok(),
              "invalid factor operation syntax passed");

      const std::string names = "CREATE USER writer@LocalHost, Writer@localhost; ";
      require(checkSqlScript(mysql, names + "RENAME USER writer@localhost TO editor@localhost, "
                            "editor@localhost TO publisher@localhost; ALTER USER publisher@localhost ACCOUNT LOCK;").ok(),
              "MySQL account renames were not applied sequentially");
      require(!checkSqlScript(mysql, names + "CREATE USER writer@LOCALHOST;").ok(),
              "a case-insensitive host duplicate escaped the account ledger");
      require(checkSqlScript(mysql, names + "CREATE USER IF NOT EXISTS writer@LOCALHOST;").ok(),
              "a guarded duplicate account was rejected");
      require(!checkSqlScript(mysql, names + "DROP USER writer@localhost; ROLLBACK; "
                            "SET PASSWORD FOR writer@localhost = 'fixture_changed';").ok(),
              "rollback restored a removed account despite an implicit commit");
      require(checkSqlScript(mysql, "ALTER USER deployment_account ACCOUNT LOCK;").ok(),
              "an account outside the script was required to be present in a local catalog");
      require(!checkSqlScript(mysql, "CREATE ROLE role_a; DROP ROLE role_a; CREATE USER writer DEFAULT ROLE role_a;").ok(),
              "a locally dropped role was accepted as a default role");
    }

    {
      constexpr auto mysql = Dialect::MySQL;
      ConversionOptions options;
      options.language.mySqlVersion = MySqlVersion{8, 0, 36};
      options.targetLanguage.emplace().mySqlVersion = MySqlVersion{8, 4, 11};
      const std::string source = "RESET MASTER TO 7; PURGE MASTER LOGS TO 'fixture.000008'; "
          "CHANGE MASTER TO MASTER_HOST='localhost',MASTER_PASSWORD='fixture_secret',MASTER_PORT=65536, "
          "MASTER_SSL=2,MASTER_TLS_CIPHERSUITES=NULL,MASTER_HEARTBEAT_PERIOD=.5, "
          "PRIVILEGE_CHECKS_USER='reader'@'localhost',REQUIRE_ROW_FORMAT=1,IGNORE_SERVER_IDS=() FOR CHANNEL 'archive'; "
          "START SLAVE IO_THREAD,SQL_THREAD UNTIL MASTER_LOG_POS=4,MASTER_LOG_FILE='fixture.000008' FOR CHANNEL 'archive'; "
          "STOP SLAVE IO_THREAD FOR CHANNEL 'archive'; RESET SLAVE ALL FOR CHANNEL 'archive'; FLUSH LOCAL PRIVILEGES;";
      const auto rebuilt = good(mysql, mysql, source, options);
      require(rebuilt.sql.find("RESET BINARY LOGS AND GTIDS TO 7") != std::string::npos &&
                  rebuilt.sql.find("PURGE BINARY LOGS TO 'fixture.000008'") != std::string::npos &&
                  rebuilt.sql.find("CHANGE REPLICATION SOURCE TO SOURCE_HOST = 'localhost', SOURCE_PASSWORD = 'fixture_secret'") != std::string::npos &&
                  rebuilt.sql.find("SOURCE_PORT = 65536, SOURCE_SSL = 2, SOURCE_TLS_CIPHERSUITES = NULL") != std::string::npos &&
                  rebuilt.sql.find("START REPLICA IO_THREAD, SQL_THREAD UNTIL SOURCE_LOG_POS = 4, SOURCE_LOG_FILE") != std::string::npos &&
                  rebuilt.sql.find("RESET REPLICA ALL FOR CHANNEL 'archive'") != std::string::npos &&
                  rebuilt.modelJson.find("fixture_secret") == std::string::npos,
              "MySQL replication conversion changed coordinates, option values or IR secret handling");
      require(std::count_if(rebuilt.changes.begin(), rebuilt.changes.end(), [](const auto &entry) {
        return entry.kind == ConversionChangeKind::ReplicationTerminology;
      }) > 8, "MySQL replication terminology changes were not reported");
      const auto structured = compile(mysql, source, options.language);
      require(structured->ok() && dumpAST(*structured).find("fixture_secret") == std::string::npos &&
                  structured->model.queries.front().transactionEffect == TransactionEffect::ImplicitCommit &&
                  structured->model.queries.at(1).transactionEffect == TransactionEffect::PreservesTransaction,
              "replication transaction classification or credential redaction changed");
      require(checkSqlScript(mysql, rebuilt.sql, *options.targetLanguage).ok(), "modern MySQL replication SQL failed revalidation");
      std::swap(options.language, *options.targetLanguage);
      const auto downgraded = good(mysql, mysql, "RESET BINARY LOGS AND GTIDS TO 5; "
          "CHANGE REPLICATION SOURCE TO SOURCE_LOG_POS=4 FOR CHANNEL 'archive';", options);
      require(downgraded.sql.find("RESET MASTER TO 5") != std::string::npos &&
                  downgraded.sql.find("SOURCE_LOG_POS = 4") != std::string::npos,
              "MySQL 8.0 downgrade lost binary-log or source coordinates");
      options.targetLanguage->mySqlVersion = MySqlVersion{8, 0, 21};
      const auto oldThread = good(mysql, mysql, "START REPLICA UNTIL SOURCE_LOG_FILE='fixture.000008',SOURCE_LOG_POS=4;", options);
      require(oldThread.sql.find("START SLAVE UNTIL MASTER_LOG_FILE") != std::string::npos,
              "replica generation ignored the pre-8.0.22 spelling");
      const auto purge = good(mysql, mysql, "PURGE BINARY LOGS BEFORE DATE_SUB(NOW(), INTERVAL 1 DAY);");
      require(purge.sql.find("BEFORE DATE_SUB(NOW(), INTERVAL 1 DAY)") != std::string::npos,
              "native purge lost its date expression");
      bad(mysql, Dialect::PostgreSQL, "RESET BINARY LOGS AND GTIDS;");
      for (const auto *invalid : {"RESET BINARY LOGS AND GTIDS TO 0;", "RESET BINARY LOGS AND GTIDS TO 2000000001;",
                                  "START REPLICA UNTIL SOURCE_LOG_FILE='f';", "START REPLICA SQL_THREAD USER='fixture';",
                                  "START REPLICA UNTIL SOURCE_LOG_POS=4,RELAY_LOG_FILE='f';", "RESET MASTER;",
                                  "CHANGE REPLICATION SOURCE TO SOURCE_AUTO_POSITION=1,RELAY_LOG_POS=4;",
                                  "CHANGE REPLICATION SOURCE TO REQUIRE_ROW_FORMAT=2;"})
        require(!checkSqlScript(mysql, invalid, options.language).ok(), "invalid MySQL replication command passed");
    }

    {
      constexpr auto oracle = Dialect::Oracle;
      ConversionOptions options;
      options.language.oracleMajor = 23;
      const std::string storage =
          "CREATE SMALLFILE TABLESPACE app_data DATAFILE SIZE 8M AUTOEXTEND ON NEXT 1M MAXSIZE 20M "
          "EXTENT MANAGEMENT LOCAL UNIFORM SIZE 1M SEGMENT SPACE MANAGEMENT AUTO; "
          "ALTER TABLESPACE app_data ADD DATAFILE SIZE 8 M AUTOEXTEND OFF; "
          "ALTER TABLESPACE app_data RENAME TO app_files; "
          "ALTER TABLESPACE app_files READ ONLY; ALTER TABLESPACE app_files READ WRITE; "
          "CREATE BIGFILE TEMPORARY TABLESPACE temp_data TEMPFILE SIZE 10M AUTOEXTEND ON MAXSIZE UNLIMITED "
          "TABLESPACE GROUP local_temp EXTENT MANAGEMENT LOCAL UNIFORM SIZE 1M; "
          "ALTER TABLESPACE temp_data SHRINK SPACE KEEP 6M; "
          "ALTER DATABASE DATAFILE 4 RESIZE 20M; ALTER DATABASE TEMPFILE '/fixture/temp.dbf' AUTOEXTEND OFF; "
          "ALTER DATABASE DEFAULT TEMPORARY TABLESPACE temp_data; "
          "DROP TABLESPACE IF EXISTS app_files INCLUDING CONTENTS AND DATAFILES CASCADE CONSTRAINTS;";
      const auto converted = convertSql(oracle, oracle, storage, options);
      require(converted.ok() && converted.sql.find("DROP TABLESPACE IF EXISTS \"APP_FILES\"") != std::string::npos &&
                  converted.sql.find("DATAFILE 4 RESIZE 20M") != std::string::npos &&
                  converted.modelJson.find("\"bytes\":8388608") != std::string::npos &&
                  checkSqlScript(oracle, converted.sql, options.language).ok(), "Oracle storage definition lost units or file operations");
      FormatOptions formatting;
      formatting.language = options.language;
      const auto formatted = formatSql(oracle, storage, {}, formatting);
      require(formatted.ok() && checkSqlScript(oracle, formatted.sql, options.language).ok(),
              "Oracle formatter changed storage syntax or size units");
      require(checkSqlScript(oracle, "SELECT 1M, 2E, 1E-3, 1E+3 FROM dual;").ok(),
              "Oracle size alias tokenization changed exponent expressions");
      for (const auto *invalid : {"CREATE BIGFILE TABLESPACE t DATAFILE 'a' SIZE 8M,'b' SIZE 8M;",
                                 "CREATE TEMPORARY TABLESPACE t TEMPFILE SIZE 8M EXTENT MANAGEMENT LOCAL AUTOALLOCATE;",
                                 "CREATE TABLESPACE t DATAFILE SIZE 8M BLOCKSIZE 8;",
                                 "CREATE TABLESPACE t DATAFILE SIZE 20E;",
                                 "CREATE TABLESPACE t DATAFILE SIZE 8M MINIMUM EXTENT 1M MINIMUM EXTENT 2M;",
                                 "CREATE TABLESPACE t DATAFILE SIZE 8M AUTOEXTEND OFF NEXT 1M;",
                                 "CREATE BIGFILE TABLESPACE t DATAFILE SIZE 8M; ALTER TABLESPACE t ADD DATAFILE SIZE 8M;",
                                 "CREATE SMALLFILE TABLESPACE t DATAFILE SIZE 8M; ALTER TABLESPACE t RENAME TO u; ALTER TABLESPACE u RESIZE 9M;",
                                 "CREATE TEMPORARY TABLESPACE t TEMPFILE SIZE 8M; ALTER TABLESPACE t ADD DATAFILE SIZE 8M;",
                                 "DROP TABLESPACE t; ALTER TABLESPACE t ONLINE;"})
        require(!checkSqlScript(oracle, invalid, options.language).ok(), "invalid Oracle storage statement passed");
      require(checkSqlScript(oracle, "CREATE BIGFILE TABLESPACE IF NOT EXISTS t DATAFILE SIZE 8M; "
                                    "ALTER TABLESPACE t ADD DATAFILE SIZE 8M;", options.language).ok(),
              "an existing external tablespace must retain its unknown layout");
      require(checkSqlScript(oracle, "ALTER TABLESPACE external_ts ADD DATAFILE SIZE 8M;").ok(),
              "storage command incorrectly required a deployed tablespace");
      LanguageOptions before;
      before.oracleMajor = 19;
      before.oracleReleaseUpdate = 27;
      require(!checkSqlScript(oracle, "CREATE TABLESPACE IF NOT EXISTS t DATAFILE SIZE 8M;", before).ok(),
              "Oracle 19.27 accepted guarded tablespace DDL");
      bad(oracle, Dialect::PostgreSQL, "CREATE TABLESPACE app_data DATAFILE SIZE 8M;");
    }

    {
      constexpr auto oracle = Dialect::Oracle;
      ConversionOptions options;
      options.language.oracleMajor = 23;
      options.language.oracleReleaseUpdate = 26;
      const std::string indexes =
          "CREATE BITMAP INDEX app.category_idx ON app.events(category) LOCAL NOLOGGING; "
          "CREATE INDEX app.event_idx ON app.events(id, category) COMPRESS 1 PARALLEL 4 INVISIBLE; "
          "ALTER INDEX app.event_idx REBUILD COMPRESS ADVANCED LOW TABLESPACE users; "
          "ALTER INDEX app.event_idx RENAME TO renamed; DROP INDEX IF EXISTS app.renamed ONLINE;";
      const auto converted = convertSql(oracle, oracle, indexes, options);
      require(converted.ok() && converted.sql.find("CREATE BITMAP INDEX") != std::string::npos &&
                  converted.sql.find("REBUILD COMPRESS ADVANCED LOW") != std::string::npos &&
                  converted.sql.find("RENAME TO \"RENAMED\"") != std::string::npos &&
                  checkSqlScript(oracle, converted.sql, options.language).ok(),
              "Oracle index conversion lost its physical or maintenance options");
      const auto formatted = formatSql(oracle, indexes, {});
      require(formatted.ok() && checkSqlScript(oracle, formatted.sql, options.language).ok(),
              "formatted Oracle index DDL could not be reparsed");
      for (const auto *invalid : {"ALTER INDEX IF EXISTS app.event_idx REBUILD;",
                                 "ALTER INDEX event_idx REBUILD PARTITION p1 REVERSE;",
                                 "CREATE INDEX event_idx ON events(id) PARALLEL 0;",
                                 "DROP INDEX event_idx FORCE ONLINE;"})
        require(!checkSqlScript(oracle, invalid, options.language).ok(), "invalid Oracle index command passed");
      bad(oracle, Dialect::PostgreSQL, "CREATE BITMAP INDEX category_idx ON events(category);");
      bad(oracle, Dialect::PostgreSQL, "ALTER INDEX event_idx REBUILD;");
      options.allowDdlTransactionChange = true;
      require(convertSql(oracle, Dialect::PostgreSQL, "CREATE INDEX event_idx ON events(id);", options).ok(),
              "ordinary Oracle index conversion was blocked");
      require(!checkSqlScript(oracle, "CREATE TABLE documents (body CLOB); "
                                      "CREATE INDEX body_idx ON documents (body);").ok(),
              "bound Oracle LOB key was accepted as a B-tree key");
    }

    {
      constexpr auto oracle = Dialect::Oracle;
      ConversionOptions options;
      options.language.oracleMajor = 23;
      options.language.oracleReleaseUpdate = 26;
      const std::string views =
          "CREATE OR REPLACE FORCE EDITIONABLE EDITIONING VIEW app.e AS SELECT id FROM app.events WITH READ ONLY; "
          "ALTER VIEW app.e READ WRITE; "
          "CREATE VIEW app.c BEQUEATH CURRENT_USER AS SELECT id FROM app.events WITH CHECK OPTION CONSTRAINT c_rule; "
          "CREATE MATERIALIZED VIEW app.r BUILD DEFERRED REFRESH COMPLETE ON DEMAND "
          "DISABLE QUERY REWRITE AS SELECT id FROM app.events; "
          "ALTER MATERIALIZED VIEW app.r REFRESH COMPLETE ON COMMIT ENABLE QUERY REWRITE; "
          "DROP MATERIALIZED VIEW IF EXISTS app.r PRESERVE TABLE;";
      const auto converted = convertSql(oracle, oracle, views, options);
      require(converted.ok() && converted.sql.find("FORCE EDITIONABLE EDITIONING VIEW") != std::string::npos &&
                  converted.sql.find("WITH CHECK OPTION CONSTRAINT \"C_RULE\"") != std::string::npos &&
                  converted.sql.find("BUILD DEFERRED REFRESH COMPLETE ON DEMAND") != std::string::npos &&
                  converted.sql.find("PRESERVE TABLE") != std::string::npos &&
                  checkSqlScript(oracle, converted.sql, options.language).ok(),
              "Oracle view clauses were lost during regeneration");
      const auto formatted = formatSql(oracle, views, {});
      require(formatted.ok() && checkSqlScript(oracle, formatted.sql, options.language).ok(),
              "Oracle view formatting produced invalid SQL");
      const auto forced = compile(oracle, "CREATE TABLE event_source (id NUMBER); "
                                          "CREATE FORCE VIEW events AS SELECT other_id FROM event_source;");
      require(forced->ok() && forced->model.queries.at(forced->model.roots.back() - 1).ddl->oracleView &&
                  dumpModel(*forced).find("deferredDiagnostics") != std::string::npos,
              "Oracle FORCE should retain unresolved bindings as deferred diagnostics");
      const std::string lifecycle = "CREATE TABLE event_source (id NUMBER); "
                                    "CREATE EDITIONING VIEW events AS SELECT id FROM event_source; ";
      require(!checkSqlScript(oracle, lifecycle + "CREATE OR REPLACE VIEW events AS SELECT id FROM event_source;").ok(),
              "conventional view incorrectly replaced an editioning view");
      require(!checkSqlScript(oracle, lifecycle + "ALTER VIEW events READ ONLY; UPDATE events SET id = 7;").ok(),
              "script accepted a write against a read-only editioning view");
      require(checkSqlScript(oracle, lifecycle + "ALTER VIEW events READ ONLY; "
                                                 "ALTER VIEW events READ WRITE; UPDATE events SET id = 7;").ok(),
              "script did not restore write access after ALTER VIEW READ WRITE");
      require(!checkSqlScript(oracle, "ALTER MATERIALIZED VIEW IF EXISTS app.events COMPILE;", options.language).ok(),
              "Oracle 23.26 accepted a guarded ALTER MATERIALIZED VIEW");
      bad(oracle, Dialect::PostgreSQL, "CREATE VIEW events AS SELECT id FROM event_source WITH READ ONLY;");
      bad(oracle, Dialect::PostgreSQL, "CREATE MATERIALIZED VIEW events BUILD DEFERRED AS SELECT id FROM event_source;");
    }

    {
      constexpr auto pg = Dialect::PostgreSQL;
      ConversionOptions options;
      options.language.postgresMajor = 19;
      const std::string deployment =
          "CREATE DATABASE reports TEMPLATE template0 OWNER reports_user ENCODING 'UTF8' "
          "LOCALE_PROVIDER builtin BUILTIN_LOCALE 'C' STRATEGY WAL_LOG CONNECTION LIMIT 7; "
          "ALTER DATABASE reports SET search_path = reporting, public; "
          "ALTER DATABASE reports SET work_mem FROM CURRENT; "
          "ALTER DATABASE reports RENAME TO \"Case Reports\"; "
          "ALTER DATABASE \"Case Reports\" OWNER TO CURRENT_USER; "
          "DROP DATABASE IF EXISTS \"Case Reports\" (FORCE);";
      const auto converted = convertSql(pg, pg, deployment, options);
      require(converted.ok() && converted.sql.find("BUILTIN_LOCALE 'C'") != std::string::npos &&
                  converted.sql.find("FROM CURRENT") != std::string::npos &&
                  converted.sql.find("WITH (FORCE)") != std::string::npos &&
                  converted.modelJson.find("postgresNamespace") != std::string::npos,
              "PostgreSQL namespace conversion lost deployment details");
      require(checkSqlScript(pg, converted.sql, options.language).ok(),
              "PostgreSQL configuration regeneration did not reparse");
      LanguageOptions old;
      old.postgresMajor = 12;
      options.targetLanguage = old;
      require(!convertSql(pg, pg, deployment, options).ok(), "PG12 accepted future database options");
      bad(pg, Dialect::MySQL, "CREATE DATABASE reports TEMPLATE template0;");
      require(checkSqlScript(pg, "BEGIN; ALTER DATABASE test OWNER TO CURRENT_USER; "
                                "ALTER DATABASE test SET search_path TO public; ROLLBACK;").ok(),
              "transactional ALTER DATABASE actions were incorrectly blocked inside a transaction");
      require(!checkSqlScript(pg, "BEGIN; ALTER DATABASE test SET TABLESPACE pg_default; ROLLBACK;").ok(),
              "physical database tablespace move is forbidden inside a transaction");
      require(!checkSqlScript(pg, "BEGIN; DROP DATABASE IF EXISTS test WITH (FORCE); ROLLBACK;").ok(),
              "DROP DATABASE FORCE was accepted inside a transaction");
      require(!checkSqlScript(pg, "DROP DATABASE app;", {}, nullptr, {"app", "public", pg}).ok(),
              "a PostgreSQL script accepted deleting its connected database");

      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "reporting", "orders", {{"total", ValueType::Integer}}});
      catalog.routines.push_back({"app", "reporting", "total_count", 0, 0, false, false, ValueType::Integer});
      catalog.objects.push_back({CatalogObjectKind::Schema, "app", {}, "reporting", {}, {}});
      const NameResolutionContext names{"app", "public", pg};
      const auto moved = compile(pg, "BEGIN; SAVEPOINT preserve_scope; ALTER SCHEMA reporting RENAME TO archive; "
                                    "SELECT total, archive.total_count() FROM archive.orders; "
                                    "ROLLBACK TO preserve_scope; SELECT total, reporting.total_count() FROM reporting.orders; COMMIT;",
                                 {}, &catalog, names);
      require(moved->ok(), "schema rename did not resolve the cached table and routine before rollback");
      for (const auto &entry : moved->model.queries) {
        if (entry.kind != StatementKind::Select) continue;
        require(entry.tables.size() == 1 && entry.tables.front().definition && entry.projections.size() == 2 &&
                    entry.expressions.at(entry.projections[1].expression).routineResolved,
                "schema rename lost a cached relation or routine binding");
      }
      require(!compile(pg, "ALTER SCHEMA reporting RENAME TO archive; SELECT total FROM reporting.orders;",
                       {}, &catalog, names)->ok(), "the old schema still resolved a moved cached table");
      require(compile(pg, "CREATE SCHEMA temp_reports; CREATE TABLE temp_reports.actual (id INTEGER); "
                         "BEGIN; ALTER SCHEMA temp_reports RENAME TO archive; "
                         "SELECT id FROM archive.actual; ROLLBACK; SELECT id FROM temp_reports.actual;",
                      {}, &catalog, names)->ok(), "local table declarations did not follow and roll back a schema rename");
      const std::string compound = "CREATE SCHEMA app_report GRANT SELECT ON v TO PUBLIC "
                                   "CREATE VIEW v AS SELECT id FROM t "
                                   "CREATE TABLE t(id INTEGER); SELECT id FROM app_report.v;";
      const auto bundle = convertSql(pg, pg, compound);
      const auto tableAt = bundle.sql.find("CREATE TABLE");
      const auto viewAt = bundle.sql.find("CREATE VIEW");
      const auto grantAt = bundle.sql.find("GRANT SELECT");
      require(bundle.ok() && tableAt != std::string::npos && tableAt < viewAt && viewAt < grantAt &&
                  checkSqlScript(pg, bundle.sql).ok(),
              "compound PostgreSQL schema generation lost its dependency ordering");
    }

    {
      constexpr auto pg = Dialect::PostgreSQL;
      MemoryCatalog catalog;
      const auto integer = std::make_shared<const SqlType>(*catalogTypeFromText(pg, "integer"));
      TableDefinition input{"app", "public", "pick_rows", {{"id", ValueType::Integer, integer},
          {"category", ValueType::Integer, integer}, {"score", ValueType::Integer, integer}}};
      input.primaryKeyKnown = input.noDescendantsKnown = input.rowSecurityDisabledKnown = true;
      input.primaryKey = {"id"};
      catalog.tables.push_back(input);
      ConversionOptions options;
      options.catalog = &catalog;
      options.names = {"app", "public", pg};
      const std::string source = "SELECT DISTINCT ON (p.category) p.category AS group_id, p.id AS chosen_id "
                                 "FROM public.pick_rows p WHERE p.score >= 0 OR p.score IS NULL "
                                 "ORDER BY group_id NULLS FIRST, p.score DESC NULLS LAST, chosen_id LIMIT 3 OFFSET 1;";
      for (auto dialect : {Dialect::Oracle, Dialect::SQLServer, Dialect::MySQL}) {
        const auto ranked = convertSql(pg, dialect, source, options);
        require(ranked.ok() && ranked.sql.find("ROW_NUMBER() OVER (PARTITION BY") != std::string::npos &&
                    ranked.sql.find("DISTINCT ON") == std::string::npos &&
                    ranked.sql.find("chosen_id") != std::string::npos &&
                    checkSqlScript(dialect, ranked.sql).ok(),
                ranked.diagnostics.empty() ? "DISTINCT ON ranking lost output or order" : ranked.diagnostics.front().message.c_str());
        require(std::any_of(ranked.changes.begin(), ranked.changes.end(), [](const auto &change) {
                  return change.kind == ConversionChangeKind::DistinctSelection;
                }), "DISTINCT ON rewrite was not listed in conversion changes");
        if (dialect == Dialect::SQLServer || dialect == Dialect::MySQL)
          require(ranked.sql.find("CASE WHEN") != std::string::npos && ranked.sql.find("NULLS LAST") == std::string::npos,
                  "NULL ranking was not converted to target syntax");
        require(convertSql(pg, dialect, "SELECT DISTINCT ON (category) category, score FROM pick_rows "
                                      "ORDER BY 1, score DESC;", options).ok(),
                "DISTINCT ON with ordinal keys and identical outputs on ties failed");
        require(!convertSql(pg, dialect, "SELECT DISTINCT ON (category) category, id FROM pick_rows "
                                       "ORDER BY category, score DESC;", options).ok(),
                "DISTINCT ON conversion silently chose an arbitrary tied row");
      }
      auto preWindow = options;
      preWindow.targetLanguage = LanguageOptions{};
      preWindow.targetLanguage->mySqlVersion = MySqlVersion{5, 7};
      require(!convertSql(pg, Dialect::MySQL, source, preWindow).ok(),
              "DISTINCT ON converted to a MySQL version without ranking");
      catalog.tables.front().noDescendantsKnown = false;
      require(!convertSql(pg, Dialect::Oracle, source, options).ok(),
              "DISTINCT ON conversion treated an inherited table key as globally unique");
    }

    {
      constexpr auto mssql = Dialect::SQLServer;
      const std::string declaration = "DECLARE @start INT = 2, @amount DECIMAL(8,2), @word NVARCHAR(20) = N'起点'; ";
      const auto script = declaration + "DECLARE @next AS INT = @start + 1; "
          "SET @next += 7; SET @next ^= 3; SET @word += N'结束'; SELECT @next, @amount, @word;";
      const auto generated = good(mssql, mssql, script);
      require(generated.sql.find("@next += 7") != std::string::npos &&
                  generated.sql.find("@next ^= 3") != std::string::npos &&
                  generated.sql.find("@amount DECIMAL(8, 2)") != std::string::npos &&
                  checkSqlScript(mssql, generated.sql).ok(), "typed scalar statements did not round-trip");
      bad(mssql, Dialect::PostgreSQL, script);
      bad(mssql, Dialect::PostgreSQL, "SELECT @@ROWCOUNT;");
      bad(mssql, Dialect::PostgreSQL, "SELECT @external_value;");
      const auto spelling = good(mssql, mssql,
          "DECLARE @ INT = 1, @a#x INT = 2, @b@x INT = 3, @@custom INT = 4; "
          "SELECT @, @a#x, @b@x, @@custom, @@ROWCOUNT;");
      require(spelling.sql.find("SELECT @, @a#x, @b@x, @@custom, @@ROWCOUNT") != std::string::npos,
              "SQL Server local identifiers and system registers were not preserved");
      require(!compile(mssql, "DECLARE @@ROWCOUNT INT = 1;")->ok(),
              "a reserved system register was accepted as a local declaration");
      for (const auto &invalid : std::vector<std::string>{"DECLARE @v INT = @v;",
                                 "DECLARE @a INT = 3, @b INT = (SELECT @a);", "DECLARE @v NTEXT;",
                                 declaration + "DECLARE @start TABLE (id INT);",
                                 declaration + "DECLARE @start INT;",
                                 declaration + "\nGO\nSET @start = 6;",
                                 declaration + "\nGO\nSELECT @start;"})
        require(!checkSqlScript(mssql, invalid).ok(), "invalid batch scalar passed semantic checking");
      const auto bound = compile(mssql, declaration + "SELECT @amount;");
      const auto &q = bound->model.at(bound->model.roots.back() - 1);
      const auto &reference = q.expressions.at(q.projections.front().expression);
      const auto &type = bound->model.types.get(reference.sqlType);
      require(bound->ok() && reference.sqlServerScalar && type.precision == 8 && type.scale == 2,
              "batch scalar reference lost its declared type");
      NameResolutionContext names;
      names.sqlServerScalarsComplete = true;
      auto lookup = "DECLARE @CaseProbe INT = 3; SELECT @caseprobe;";
      names.sqlServerScalarCaseSensitive = false;
      LanguageOptions syntax;
      syntax.sqlServerCaseSensitiveIdentifiers = true;
      require(compile(mssql, lookup, syntax, nullptr, names)->ok(),
              "database identifier rules overrode the instance's scalar variable collation");
      names.sqlServerScalarCaseSensitive = true;
      require(!compile(mssql, lookup, {}, nullptr, names)->ok(),
              "case-sensitive variable scope falsely accepted a differently spelled variable");
    }

    {
      constexpr auto mssql = Dialect::SQLServer;
      const std::string batch = "DECLARE @amount INT = 4 SET @amount += 5 "
                                "SELECT @amount AS amount SELECT @amount + 2 AS adjusted";
      const auto unit = compile(mssql, batch);
      require(unit->ok() && unit->model.roots.size() == 4 &&
                  unit->model.at(unit->model.roots.back() - 1).projections.size() == 1,
              "SQL Server implicit statement boundaries lost a scalar or SELECT");
      const auto checked = checkSqlScript(mssql, batch);
      require(checked.ok() && checked.statements == 4, "SQL Server script check counted batches instead of roots");
      const auto generated = good(mssql, mssql, batch + "\nGO\nSELECT 23");
      const auto reparsed = checkSqlScript(mssql, generated.sql);
      require(reparsed.ok() && reparsed.statements == 5 && generated.sql.find("\nGO\n") != std::string::npos,
              "SQL Server implicit statements changed across conversion");
      const auto paginated = good(mssql, Dialect::PostgreSQL, "SELECT TOP (2) 1 SELECT TOP (3) 2");
      require(paginated.changes.size() == 2 && paginated.changes[0].statement == 1 &&
                  paginated.changes[1].statement == 2,
              "conversion change report lost the owning implicit statement number");
      require(!checkSqlScript(mssql, batch + "\nGO\nSELECT @amount").ok(), "GO retained a local scalar");
      const std::string quotedModes = "SET QUOTED_IDENTIFIER OFF SELECT \"a\" AS v SELECT \"b\" AS v "
                                      "SET ANSI_NULLS, QUOTED_IDENTIFIER ON SELECT \"v\" FROM (SELECT 7 AS v) t";
      const auto quotes = good(mssql, mssql, quotedModes);
      require(quotes.sql.find("SELECT 'a'") != std::string::npos && quotes.sql.find("SELECT 'b'") != std::string::npos &&
                  quotes.sql.find("SELECT [v]") != std::string::npos && checkSqlScript(mssql, quotes.sql).ok(),
              "an implicit SQL Server boundary changed double-quoted token types");
      const std::string cte = "WITH c AS (SELECT 2 AS x) SELECT x FROM c";
      require(checkSqlScript(mssql, "SELECT 1; " + cte).ok() && checkSqlScript(mssql, "SELECT 1\nGO\n" + cte).ok() &&
                  !checkSqlScript(mssql, "SELECT 1 " + cte).ok(), "SQL Server CTE separator rules changed");
      const std::string merge = "MERGE INTO t USING s ON t.id = s.id WHEN MATCHED THEN UPDATE SET n = s.n";
      require(!checkSqlScript(mssql, merge + "\nGO\nSELECT 1").ok() &&
                  checkSqlScript(mssql, merge + ";\nGO\nSELECT 1").ok(), "GO satisfied the mandatory MERGE semicolon");
      bad(mssql, mssql, merge + "\nGO\nSELECT 1");
      LanguageOptions bounded;
      bounded.limits.statements = 4;
      require(checkSqlScript(mssql, batch, bounded).ok() &&
                  !checkSqlScript(mssql, "SELECT 0; " + batch, bounded).ok(), "implicit statements bypassed the script limit");
    }

    {
      constexpr auto mssql = Dialect::SQLServer;
      const std::string declarations = "DECLARE @x INT = 3, @y INT = 2; ";
      const auto converted = good(mssql, mssql, declarations +
          "SELECT @x = MAX(i), @y += MIN(i) FROM (VALUES (5), (4)) AS v(i); SELECT @x, @y;");
      require(converted.sql.find("SELECT @x = MAX(") != std::string::npos &&
                  converted.sql.find("@y += MIN(") != std::string::npos,
              "SELECT assignments lost the targets or compound operators");
      const auto routine = "CREATE FUNCTION dbo.typed(@p INT) RETURNS INT AS BEGIN "
                           "DECLARE @value INT; SELECT @value = @p; RETURN @value; END;";
      require(compileRoutine(mssql, routine).ok(), "SELECT assignment lost the routine's source scope");
      const auto generatedRoutine = good(mssql, mssql, routine);
      require(generatedRoutine.sql.find("SELECT @") != std::string::npos &&
                  compileRoutine(mssql, generatedRoutine.sql.substr(0, generatedRoutine.sql.rfind("\nGO"))).ok(),
              "SELECT assignment lost the routine's generated symbol binding");
      const auto nested = compileRoutine(mssql, "CREATE PROCEDURE p AS BEGIN SELECT @missing = 4; END;");
      require(!nested.ok() && nested.diagnostics.front().message.find("@missing") != std::string::npos,
              "routine SELECT assignment did not validate the target variable");
      for (const auto *invalid : {"SELECT @x = 7, 8;", "SELECT @x = 4 AS a;", "SELECT @x = 4, @x = 5;",
                                  "SELECT @x = 1 UNION ALL SELECT 2;", "SELECT @x = 3 INTO #target;",
                                  "SELECT * FROM (SELECT @x = 8) t;", "SELECT @x = 3 FOR JSON PATH;"})
        require(!checkSqlScript(mssql, declarations + invalid).ok(), "invalid SELECT assignment passed");
      bad(mssql, Dialect::PostgreSQL, "SELECT @x = 7;");
      LanguageOptions shape;
      shape.describeSelectArity = shape.describeQueryOutput = true;
      const auto checked = compile(mssql, "SELECT @x = 7 WHERE 1 = 0;", shape);
      require(checked->ok() && checked->model.front().sqlServerAssignsFromSelect() &&
                  !checked->selectArity && !checked->queryOutput,
              "SELECT assignment was presented as returning rows");
    }

    {
      constexpr auto mssql = Dialect::SQLServer;
      const std::string source = "CREATE FUNCTION dbo.adjust(@seed INT) RETURNS INT AS BEGIN "
                                 "DECLARE @n INT = @seed SET @n += 3 SET @n *= 2 "
                                 "SET @n ^= CASE WHEN @seed > 0 THEN 4 ELSE 0 END RETURN @n END;";
      const auto output = good(mssql, mssql, source);
      require(output.sql.find(" += 3;") != std::string::npos &&
                  output.sql.find(" *= 2;") != std::string::npos &&
                  output.sql.find(" ^= CASE") != std::string::npos &&
                  output.modelJson.find("\"sqlServerOperation\":\"^=\"") != std::string::npos &&
                  checkSqlScript(mssql, output.sql).ok(), "procedural assignments lost scope, boundaries or operator semantics");
      require(checkSqlScript(mssql, formatSql(mssql, source).sql).ok(), "formatting changed compound procedure syntax");
      for (const auto *invalid : {"SET @missing += 3;", "@seed = 4;", "SET seed += 3;", "SET @seed := 2;",
                                 "DECLARE value INT;", "SET @seed += 1 THROW 50000, 'bad', 1;"}) {
        const auto routine = std::string("CREATE PROCEDURE dbo.adjust @seed INT AS BEGIN ") + invalid + " END;";
        require(!compileRoutine(mssql, routine).ok(), "invalid Transact-SQL procedural assignment passed checking");
      }
      bad(mssql, Dialect::PostgreSQL, source);
    }

    {
      constexpr auto mssql = Dialect::SQLServer;
      const std::string declarations = "DECLARE @x INT = -1; CREATE TABLE #assignment (id INT, amount INT, phrase NVARCHAR(30)); ";
      const auto source = declarations +
          "UPDATE #assignment SET @x = amount += 4, phrase += N'!' WHERE id=1; "
          "UPDATE t SET @x += t.amount, t.amount ^= 2 FROM #assignment AS t WHERE t.id=1; "
          "MERGE #assignment AS t USING (SELECT 1 AS id) AS s ON t.id=s.id "
          "WHEN MATCHED THEN UPDATE SET t.amount += 2, @x = t.amount; SELECT @x;";
      const auto generated = good(mssql, mssql, source);
      require(generated.sql.find("@x = [amount] += 4") != std::string::npos &&
                  generated.sql.find("@x += [t].[amount]") != std::string::npos &&
                  generated.sql.find("[t].[amount] ^= 2") != std::string::npos &&
                  generated.modelJson.find("\"sqlServerOperation\":\"+=\"") != std::string::npos &&
                  checkSqlScript(mssql, generated.sql).ok(), "DML assignment lost a column, operator or variable result");
      require(checkSqlScript(mssql, formatSql(mssql, source).sql).ok(), "formatting changed compound SQL Server assignments");
      for (const auto *invalid : {"UPDATE #assignment SET @missing = amount;", "UPDATE #assignment SET amount += DEFAULT;",
                                 "UPDATE #assignment SET @x += amount = 7;", "UPDATE #assignment SET amount += 1, amount *= 2;",
                                 "MERGE #assignment AS t USING (SELECT 1 AS id) s ON t.id=s.id "
                                 "WHEN MATCHED THEN UPDATE SET @x = t.amount = 3;"})
        require(!checkSqlScript(mssql, declarations + invalid).ok(), "invalid SQL Server SET clause passed checking");
      bad(mssql, Dialect::PostgreSQL, "UPDATE items SET amount += 4;");
      require(!compile(Dialect::PostgreSQL, "UPDATE items SET amount += 4;")->ok(), "compound UPDATE leaked into PostgreSQL");
      const auto routine = "CREATE PROCEDURE dbo.change_amount @x INT OUTPUT AS BEGIN "
                           "UPDATE dbo.items SET @x = amount += 1 WHERE id = 1; END;";
      const auto procedure = good(mssql, mssql, routine);
      require(procedure.sql.find("@x = [amount] += 1") != std::string::npos &&
                  checkSqlScript(mssql, procedure.sql).ok(), "a captured UPDATE value lost the procedure parameter");
    }

    {
      constexpr auto mssql = Dialect::SQLServer;
      const std::string declaration =
          "DECLARE @input TABLE (id int PRIMARY KEY, amount decimal(10,2)); ";
      const auto script = declaration + "INSERT @input (id, amount) VALUES (1, 10.2); "
          "UPDATE @input SET amount=amount+1 WHERE id=1; "
          "SELECT i.amount FROM @input i; DELETE FROM @input WHERE id=1;";
      require(checkSqlScript(mssql, script).ok(), "table variables bind in a batch");
      const auto generated = good(mssql, mssql, script);
      require(generated.sql.find("DECLARE @input TABLE") != std::string::npos &&
              generated.sql.find("FROM @input") != std::string::npos &&
              checkSqlScript(mssql, generated.sql).ok(),
              "same-dialect generation must preserve local table syntax and type");
      bad(mssql, Dialect::PostgreSQL, script);
      const auto repeat = good(mssql, mssql, declaration + "\nGO\n" + declaration);
      require(repeat.sql.find("\nGO\n") != std::string::npos &&
              checkSqlScript(mssql, repeat.sql).ok(), "table variables must remain in separate batches");
      const auto after = checkSqlScript(mssql, declaration + "\nGO\nSELECT id FROM @input;");
      require(!after.ok() && after.diagnostics.front().code == DiagnosticCode::UnknownTable,
              "GO must end the local table namespace");
      const auto missing = checkSqlScript(mssql, declaration + "SELECT x.missing FROM @input x;");
      require(!missing.ok() && missing.diagnostics.front().code == DiagnosticCode::UnknownColumn,
              "table variable output columns must be checked against their definition");
      const auto repeated = checkSqlScript(mssql, declaration + declaration);
      require(!repeated.ok() && repeated.diagnostics.front().code == DiagnosticCode::DuplicateAlias,
              "one batch must not declare a table variable twice");
      const auto isolated = checkSqlScript(mssql, declaration + "CREATE PROCEDURE p AS "
          "BEGIN SELECT * FROM @input; END;");
      require(!isolated.ok() && isolated.diagnostics.front().code == DiagnosticCode::UnknownTable,
              "a stored procedure cannot read a table variable from its defining batch");
    }

    {
      constexpr auto oracle = Dialect::Oracle;
      const std::string source = "DECLARE rows_cursor SYS_REFCURSOR; value NUMBER; "
          "BEGIN OPEN rows_cursor FOR SELECT 1 FROM SYS.DUAL; FETCH rows_cursor INTO value; "
          "IF rows_cursor%ISOPEN AND rows_cursor%FOUND AND rows_cursor%ROWCOUNT = 1 "
          "THEN CLOSE rows_cursor; END IF; END;";
      const auto result = good(oracle, oracle, source);
      require(result.sql.find("%ISOPEN") != std::string::npos &&
              result.sql.find("%FOUND") != std::string::npos &&
              result.sql.find("%ROWCOUNT") != std::string::npos &&
              result.sql.find("ROWS_CURSOR") == std::string::npos,
              "cursor attributes must survive alpha-renaming");
      bad(oracle, Dialect::PostgreSQL, source);
      const std::string strong = "DECLARE CURSOR base_cursor IS SELECT 1 AS item_id FROM SYS.DUAL;"
          " TYPE rows_type IS REF CURSOR RETURN base_cursor%ROWTYPE;"
          " rows_cursor rows_type; row_value rows_cursor%ROWTYPE;"
          " BEGIN OPEN rows_cursor FOR SELECT 1 FROM SYS.DUAL; FETCH rows_cursor INTO row_value;"
          " IF rows_cursor%FOUND THEN CLOSE rows_cursor; END IF; END;";
      const auto compiled = compileRoutine(oracle, strong);
      require(compiled.ok() && compiled.ast.oracleRefCursorTypes.size() == 2 &&
              compiled.ast.oracleRefCursorTypes[1].resultCursor != 0 &&
              compiled.ast.symbols[1].oracleRefCursorType == 1 &&
              compiled.ast.symbols[2].oracleCursorRowType == 1 &&
              compiled.records.at(2)->columns.front().name == "ITEM_ID",
              "strong cursor and dependent record need a typed row in the procedural model");
      const auto emitted = good(oracle, oracle, strong);
      require(emitted.sql.find("IS REF CURSOR RETURN") != std::string::npos &&
              compileRoutine(oracle, emitted.sql).ok(), "strong cursor must round-trip");
      bad(oracle, Dialect::PostgreSQL, strong);
      const std::string qualified = "<<outer_scope>> DECLARE "
          "CURSOR source_cursor IS SELECT CAST(1 AS NUMBER(4)) AS item_id FROM SYS.DUAL; BEGIN "
          "DECLARE CURSOR source_cursor IS SELECT 'shadow' AS shadow_id FROM SYS.DUAL; "
          "r outer_scope.source_cursor%ROWTYPE; amount r.item_id%TYPE := 2; copied amount%TYPE; "
          "BEGIN copied := amount; r.item_id := copied; END; END;";
      const auto anchored = compileRoutine(oracle, qualified);
      require(anchored.ok() && anchored.ast.symbols[1].typeCursor == 1 &&
                  anchored.records.at(1)->columns.front().name == "ITEM_ID" &&
                  anchored.ast.symbols[2].typeSource == 1 && anchored.ast.symbols[3].typeSource == 2,
              "qualified cursor row or chained field anchor did not bind to the outer cursor");
      const auto chained = std::any_of(anchored.model.nodes.begin(), anchored.model.nodes.end(), [&](const auto &node) {
        if (node.syntax.kind != ProceduralKind::Assign || node.syntax.target != 1 || node.code.empty()) return false;
        const auto &q = node.code.front();
        const auto &expr = q.expressions.at(q.projections.front().expression);
        return expr.localSymbol == 3 && node.code.types.get(expr.sqlType).precision == 4;
      });
      require(chained, "cursor field anchors did not carry the described precision into the routine body");
      const auto anchorReplay = good(oracle, oracle, qualified);
      const auto rebound = compileRoutine(oracle, anchorReplay.sql);
      require(rebound.ok() && rebound.ast.symbols[1].typeCursor == 1 &&
                  rebound.records.at(1)->columns.front().name == "ITEM_ID",
              "the alpha-renamed anchor did not round-trip to the same cursor");
      const std::string cursorCollection = "<<scope_rows>> DECLARE "
          "CURSOR input_rows IS SELECT CAST(1 AS NUMBER(4)) AS item_id FROM SYS.DUAL; BEGIN DECLARE "
          "TYPE snapshot_row IS RECORD (payload scope_rows.input_rows%ROWTYPE); snapshot snapshot_row; "
          "TYPE item_list IS TABLE OF scope_rows.input_rows%ROWTYPE INDEX BY PLS_INTEGER; items item_list; "
          "copied snapshot.payload.item_id%TYPE := 4; BEGIN snapshot.payload.item_id := copied; "
          "items(1).item_id := snapshot.payload.item_id; END; END;";
      const auto collection = compileRoutine(oracle, cursorCollection);
      require(collection.ok() && collection.ast.oracleCollectionTypes[1].elementCursor == 1 &&
                  collection.records.at(1)->nestedRecords->at("PAYLOAD")->columns.front().name == "ITEM_ID",
              "the declared cursor did not bind both its nested and collection row descriptors");
      const auto collectionSql = good(oracle, oracle, cursorCollection);
      const auto collectionAgain = compileRoutine(oracle, collectionSql.sql);
      require(collectionAgain.ok() && collectionAgain.ast.oracleCollectionTypes[1].elementCursor == 1,
              "round-trip lost the cursor identity for a collection element");
      const std::string nonNull = "DECLARE qty NUMBER NOT NULL DEFAULT 8; copied qty%TYPE := 7; "
          "BEGIN copied := qty; END;";
      const auto nonNullParsed = compileRoutine(oracle, nonNull);
      require(nonNullParsed.ok() && nonNullParsed.ast.symbols[1].oracleNotNull &&
                  !nonNullParsed.ast.symbols[2].oracleNotNull &&
                  nonNullParsed.ast.symbols[2].typeSource == 1,
              "explicit and inherited Oracle variable constraints were merged in the syntax model");
      const auto nonNullSql = good(oracle, oracle, nonNull);
      require(nonNullSql.sql.find("NUMBER NOT NULL :=") != std::string::npos &&
                  compileRoutine(oracle, nonNullSql.sql).ok(),
              "native output dropped the variable constraint or its initializer");
      bad(oracle, Dialect::PostgreSQL, nonNull);
      const std::string record = "DECLARE TYPE entry_data IS RECORD (quantity NUMBER NOT NULL := 4,"
          " item_id NUMBER); row_value entry_data; saved row_value.quantity%TYPE := 9; "
          "BEGIN row_value.quantity := saved + row_value.quantity; END;";
      const auto typed = compileRoutine(oracle, record);
      require(typed.ok() && typed.ast.oracleRecordTypes.size() == 2 &&
              typed.ast.oracleRecordTypes[1].fields.front().notNull &&
              typed.ast.oracleRecordTypes[1].fields.front().initializer &&
              typed.ast.symbols[2].typeSourceFields == std::vector<std::string>{"QUANTITY"} &&
              typed.records.at(1)->columns.front().nonNullKnown,
              "local record defaults and anchored fields must be modeled");
      const auto recordSql = good(oracle, oracle, record);
      require(recordSql.sql.find("IS RECORD") != std::string::npos &&
              recordSql.sql.find("NOT NULL := 4") != std::string::npos &&
              compileRoutine(oracle, recordSql.sql).ok(), "Oracle record types must round-trip");
      bad(oracle, Dialect::PostgreSQL, record);
      const std::string nested = "DECLARE TYPE stock_row IS RECORD (quantity NUMBER);"
          " TYPE box_row IS RECORD (stock stock_row); packet box_row; saved packet.stock.quantity%TYPE;"
          " BEGIN SELECT 4 INTO packet.stock.quantity FROM SYS.DUAL;"
          " saved := packet.stock.quantity; packet.stock.quantity := saved + 1; END;";
      const auto structured = compileRoutine(oracle, nested);
      require(structured.ok() && structured.ast.symbols[2].typeSourceFields ==
              std::vector<std::string>{"STOCK", "QUANTITY"} &&
              std::any_of(structured.model.nodes.begin(), structured.model.nodes.end(), [](const auto &node) {
                return node.syntax.selectInto && node.syntax.selectInto->fields.size() == 1 &&
                       node.syntax.selectInto->fields.front().path.size() == 2;
              }), "nested field paths must bind in anchored types, reads and SELECT INTO");
      const auto nestedSql = good(oracle, oracle, nested);
      require(nestedSql.sql.find("\"STOCK\".\"QUANTITY\"") != std::string::npos &&
              compileRoutine(oracle, nestedSql.sql).ok(), "nested record SQL must preserve the full field path");
      const std::string local = "<<warehouse>> DECLARE qty NUMBER := 3;"
          " FUNCTION get_stock(wanted NUMBER DEFAULT qty) RETURN NUMBER IS"
          " BEGIN RETURN wanted * 2; END get_stock;"
          " PROCEDURE save_stock(p IN OUT NOCOPY NUMBER) IS"
          " BEGIN p := p + warehouse.get_stock(); END save_stock;"
          " BEGIN save_stock(qty); END;";
      const auto localRoutine = compileRoutine(oracle, local);
      require(localRoutine.ok() && localRoutine.ast.oracleSubprograms.size() == 3 &&
              localRoutine.ast.oracleSubprograms[1].defaults.front() != 0,
              "local routine declarations and default expressions need independent scopes");
      const auto localSql = good(oracle, oracle, local);
      require(localSql.sql.find("NOCOPY") != std::string::npos &&
              localSql.sql.find("WAREHOUSE") != std::string::npos &&
              compileRoutine(oracle, localSql.sql).ok(),
              "local subprogram declarations and qualified references must round-trip");
      bad(oracle, Dialect::PostgreSQL, local);
    }

    for (const auto dialect : {Dialect::MySQL, Dialect::MariaDB}) {
      constexpr auto update = "CREATE EVENT app.compact_inventory ON SCHEDULE "
          "EVERY '1:30' HOUR_MINUTE STARTS '2035-01-01' ON COMPLETION NOT PRESERVE DISABLE "
          "DO UPDATE inventory SET quantity = quantity + 1";
      const auto compiled = compileRoutine(dialect, update);
      require(compiled.ok() && compiled.ast.mysqlEvent && compiled.ast.mysqlEvent->schedule &&
              compiled.ast.mysqlEvent->schedule->unit == IntervalUnit::HourMinute &&
              compiled.ast.mysqlEvent->preserve == false &&
              compiled.ast.mysqlEvent->status == MySqlEventStatus::Disabled,
              "scheduled events need typed intervals and an executable definition");
      const auto script = checkSqlScript(dialect, std::string(update) + "; SELECT 1;");
      require(script.ok() && script.statements == 2, "events must not absorb the following statement");
      const auto altered = good(dialect, dialect, "ALTER EVENT app.compact_inventory DISABLE;");
      require(altered.sql.find("DO") == std::string::npos &&
              altered.sql.find("RENAME") == std::string::npos,
              "ALTER EVENT must preserve omitted attributes");
      const auto oneRow = good(dialect, dialect, "CREATE EVENT e ON SCHEDULE "
          "AT (SELECT '2035-01-01' FROM DUAL) DO TRUNCATE TABLE audit_log;");
      require(oneRow.sql.find("FROM DUAL") != std::string::npos,
              "the virtual DUAL source must retain keyword spelling");
      bad(dialect, Dialect::PostgreSQL, update);
      require(!compileRoutine(dialect, "CREATE EVENT e ON SCHEDULE "
          "AT (SELECT '2035-01-01' FROM app.inventory) DO SELECT 1;").ok(),
          "event schedules cannot reference user tables");
      auto catalog = MemoryCatalog{};
      catalog.routines.push_back({"app", "", "schedule_time", 0, 0, false, false});
      const auto knownFunction = compileRoutine(dialect, "CREATE EVENT app.e ON SCHEDULE "
          "AT schedule_time() DO SELECT 1;", {}, &catalog, {"app", "", dialect});
      require(!knownFunction.ok(), "known stored routines are unavailable in schedules");
    }

    {
      constexpr auto ora = Dialect::Oracle;
      const std::string sql = "INSERT FIRST WHEN quantity >= 10 THEN INTO shipping (id, qty) "
          "VALUES (order_key, quantity) ELSE INTO deferred (id, qty) "
          "SELECT order_id AS order_key, qty AS quantity FROM incoming;";
      const auto parsed = compile(ora, sql);
      require(parsed->ok(), parsed->diagnostics.empty() ? "Oracle multi-table INSERT must parse"
                                                        : parsed->diagnostics.front().message.c_str());
      const auto &root = parsed->model.at(parsed->model.roots.front() - 1);
      require(root.oracleMultiInsert && root.oracleMultiInsert->first &&
              root.oracleMultiInsert->branches.size() == 2 &&
              root.oracleMultiInsert->branches[1].fallback && root.source,
              "conditional INSERT lowering must retain branches and source");
      const auto &target = root.oracleMultiInsert->branches.front().targets.front();
      const auto &value = root.expressions.at(target.values.front());
      require(value.binding && value.name.front() == "ORDER_KEY", "VALUES must bind to the source projection");
      const auto generated = convertSql(ora, ora, sql);
      require(generated.ok() && compile(ora, generated.sql)->ok(), "Oracle multi-table INSERT round trip");
      require(!convertSql(ora, Dialect::PostgreSQL, sql).ok(), "conditional row routing needs equivalent target semantics");
    }
    {
      const auto pg = Dialect::PostgreSQL;
      const std::string code = "DO $$ DECLARE work_cursor refcursor := 'held_rows'; "
          "BEGIN UPDATE orders SET amount = amount + 1 WHERE CURRENT OF work_cursor; END; $$;";
      const auto parsed = compileRoutine(pg, code);
      require(parsed.ok() && std::any_of(parsed.model.nodes.begin(), parsed.model.nodes.end(),
          [](const auto &node) {
            return !node.code.empty() && node.code.front().currentOf && node.code.front().currentOf->localSymbol;
          }), "PL/pgSQL positioned cursor must bind to its refcursor variable");
      const auto generated = convertSql(pg, pg, code);
      require(generated.ok() && generated.sql.find("work_cursor") == std::string::npos &&
              compileRoutine(pg, generated.sql).ok(), "generation must rename the refcursor variable consistently");
    }
    {
      const std::string source = "DELETE FROM dbo.inventory OUTPUT deleted.id WHERE CURRENT OF @cursor_handle;";
      const auto ms = Dialect::SQLServer;
      const auto parsed = compile(ms, source);
      require(parsed->ok(), parsed->diagnostics.empty() ? "missing positioned write" :
                                                         parsed->diagnostics.front().message.c_str());
      const auto &write = parsed->model.at(parsed->model.roots.front()-1);
      require(write.currentOf && write.currentOf->kind == CursorReferenceKind::Variable &&
              write.currentOf->name == "@cursor_handle" && !write.where,
              "CURRENT OF needs its own model representation");
      const auto generated = convertSql(ms, ms, source);
      require(generated.ok() && compile(ms, generated.sql)->ok(), "SQL Server cursor variable must round trip");
      require(!convertSql(ms, Dialect::PostgreSQL, source).ok(), "positioned writes need source cursor semantics");
    }
    {
      const auto pg = Dialect::PostgreSQL;
      const std::string sql = "BEGIN; DECLARE slices SCROLL CURSOR WITH HOLD FOR VALUES (1),(2),(3); "
          "COMMIT; FETCH RELATIVE -2 FROM slices; MOVE FORWARD ALL FROM slices; CLOSE ALL;";
      const auto compiled = compile(pg, sql);
      require(compiled->ok(), "SQL-level PostgreSQL cursor script must compile");
      const auto &declare = compiled->model.at(compiled->model.roots[1] - 1);
      const auto &fetch = compiled->model.at(compiled->model.roots[3] - 1);
      require(declare.postgresCursor && declare.postgresCursor->hold == true && declare.source &&
              fetch.postgresCursor && fetch.postgresCursor->direction == PgCursorDirection::Relative &&
              fetch.postgresCursor->count == -2,
              "PostgreSQL cursor model must retain holdability, query and signed count");
      const auto generated = convertSql(pg, pg, sql);
      require(generated.ok() && compile(pg, generated.sql)->ok(), "SQL cursor model must reparse");
      require(!convertSql(pg, Dialect::Oracle, sql).ok(), "SQL cursor lifetime semantics are source-specific");
    }
    {
      const auto pg = Dialect::PostgreSQL;
      const std::string script =
          "PREPARE cached_amount(numeric(3,1), text) AS SELECT $1 AS amount, $2 AS title; "
          "EXPLAIN (FORMAT JSON) EXECUTE cached_amount(42.725, 'Rust'); "
          "EXECUTE cached_amount(42.725, 'Rust'); DEALLOCATE ALL;";
      const auto parsed = compile(pg, script);
      require(parsed->ok(), parsed->diagnostics.empty() ? "expected PostgreSQL PREPARE"
                                                        : parsed->diagnostics.front().message.c_str());
      const auto &prepare = parsed->model.at(parsed->model.roots[0] - 1);
      require(prepare.prepared && prepare.prepared->parameterCount == 2 &&
              prepare.prepared->parameterTypes.size() == 2 && prepare.source,
              "typed PostgreSQL PREPARE must own a parameter list and query");
      const auto &query = parsed->model.at(prepare.source - 1);
      const auto &amount = query.expressions.at(query.projections.at(0).expression);
      const auto &amountType = parsed->model.types.get(amount.sqlType);
      require(amount.kind == ExprKind::Parameter && amountType.family == TypeFamily::Decimal &&
              !amountType.precision && !amountType.scale,
              "PREPARE derives the underlying parameter type without typmods");
      const auto generated = convertSql(pg, pg, script);
      require(generated.ok() && compile(pg, generated.sql)->ok(),
              generated.diagnostics.empty() ? "prepared commands did not round trip" :
                                             generated.diagnostics.front().message.c_str());
    }
    {
      constexpr auto mysql = Dialect::MySQL;
      const std::string variableSource =
          "SET @@LOCAL.sql_mode = DEFAULT, @ref.id := (SELECT 7), @'dash-key' = 2; "
          "SELECT @ref.id, @\"dash-key\", @`back``tick`;";
      const auto variables = convertSql(mysql, mysql, variableSource);
      require(variables.ok() && variables.sql.find("@@SESSION.sql_mode = DEFAULT") != std::string::npos &&
                  variables.sql.find("@`dash-key`") != std::string::npos && compile(mysql, variables.sql)->ok(),
              "MySQL SET and quoted user variables must round trip without changing names or scopes");
      require(!convertSql(mysql, Dialect::PostgreSQL, variableSource).ok(),
              "a MySQL SET batch must preserve runtime session variable semantics");
      const auto automaticCommit = compile(mysql, "SET @@SESSION.autocommit = 1");
      require(automaticCommit->ok() && automaticCommit->model.front().transactionEffect == TransactionEffect::Dynamic,
              "switching MySQL autocommit can commit an active transaction");
      for (const auto *script : {
            R"(SET sql_mode = 'ANSI_QUOTES'; SELECT "id" FROM jobs;)",
            R"(SET @@LOCAL.sql_mode = 'PIPES_AS_CONCAT'; SELECT 'a' || 'b';)",
            R"(SET SESSION sql_mode = 'NO_BACKSLASH_ESCAPES'; SELECT 'a\b';)",
            R"(SET sql_mode = @@GLOBAL.sql_mode; SELECT "id" FROM jobs;)"}) {
        const auto guarded = convertSql(mysql, mysql, script);
        require(!guarded.ok() && guarded.sql.empty() && !guarded.diagnostics.empty() &&
                    guarded.diagnostics.front().message.find("SQL_MODE") != std::string::npos &&
                    guarded.diagnostics.front().range.begin > std::string_view(script).find(';'),
                "MySQL conversion interpreted a token under a stale session mode");
      }
      const auto unchanged = convertSql(mysql, mysql,
          R"(SET GLOBAL sql_mode = 'ANSI_QUOTES'; SET @flag = 'PIPES_AS_CONCAT'; SELECT "abc", 'a' || 'b';)");
      require(unchanged.ok(), "global settings and user variables must not affect session SQL modes");
      const std::string explain =
          "EXPLAIN INSERT INTO jobs (id, status) VALUES (1, 'pending'); "
          "EXPLAIN ANALYZE FORMAT=TREE SELECT id FROM jobs; "
          "EXPLAIN ANALYZE INSERT INTO jobs (id) VALUES (2); "
          "EXPLAIN FORMAT=JSON FOR CONNECTION 42; "
          "EXPLAIN FORMAT=JSON INTO @plan FOR DATABASE archive SELECT id FROM jobs;";
      const auto converted = convertSql(mysql, mysql, explain);
      require(converted.ok() && converted.sql.find("EXPLAIN INSERT") != std::string::npos &&
                  converted.sql.find("EXPLAIN ANALYZE FORMAT = TREE") != std::string::npos &&
                  converted.sql.find("FOR CONNECTION 42") != std::string::npos &&
                  converted.sql.find("INTO @plan FOR SCHEMA `archive`") != std::string::npos &&
                  compile(mysql, converted.sql)->ok(),
              "MySQL EXPLAIN must round trip its pending statement and output options");
      require(!convertSql(mysql, Dialect::PostgreSQL, explain).ok(),
              "MySQL EXPLAIN must preserve native optimizer semantics");
      LanguageOptions mysql57;
      mysql57.mySqlVersion = MySqlVersion{5, 7, {}};
      const auto older = compile(mysql, "EXPLAIN ANALYZE SELECT 1", mysql57);
      require(!older->ok() && older->diagnostics.front().code == DiagnosticCode::UnsupportedVersion,
              "MySQL 5.7 must reject EXPLAIN ANALYZE as a version mismatch");
      LanguageOptions mysql80;
      mysql80.mySqlVersion = MySqlVersion{8, 0, 36};
      LanguageOptions mysql84;
      mysql84.mySqlVersion = MySqlVersion{8, 4, 0};
      ConversionOptions binlogUpgrade;
      binlogUpgrade.language = mysql80;
      binlogUpgrade.targetLanguage = mysql84;
      const auto newerLogs = convertSql(mysql, mysql, "SHOW MASTER STATUS; SHOW MASTER LOGS;", binlogUpgrade);
      require(newerLogs.ok() && newerLogs.sql.find("SHOW BINARY LOG STATUS") != std::string::npos &&
                  newerLogs.sql.find("SHOW BINARY LOGS") != std::string::npos && newerLogs.changes.size() == 2 &&
                  newerLogs.changes.front().kind == ConversionChangeKind::InspectionSyntax,
              "MySQL 8.4 did not replace removed binlog inspection aliases");
      require(!convertSql(mysql, mysql, "SHOW SLAVE STATUS;", binlogUpgrade).ok(),
              "replica-status conversion guessed incompatible result names across versions");
      ConversionOptions binlogDowngrade;
      binlogDowngrade.language = mysql84;
      binlogDowngrade.targetLanguage = mysql80;
      const auto olderStatus = convertSql(mysql, mysql, "SHOW BINARY LOG STATUS;", binlogDowngrade);
      require(olderStatus.ok() && olderStatus.sql.find("SHOW MASTER STATUS") != std::string::npos,
              "MySQL 8.0 conversion did not retain binary log status semantics");
      const auto channel = convertSql(mysql, mysql, "SHOW REPLICA STATUS FOR CHANNEL 'archive';");
      require(channel.ok() && channel.sql.find("FOR CHANNEL 'archive'") != std::string::npos,
              "same-version replica status lost its replication channel");
      for (const auto *sql : {"EXPLAIN FOR SCHEMA archive SELECT 1",
                              "EXPLAIN FORMAT=JSON INTO @plan SELECT 1"}) {
        const auto result = compile(mysql, sql, mysql80);
        require(!result->ok() && result->diagnostics.front().code == DiagnosticCode::UnsupportedVersion,
                "MySQL 8.0 must reject the newer EXPLAIN controls");
      }
    }
    {
      constexpr auto mysql = Dialect::MySQL;
      const std::string grants =
          "GRANT SELECT (id), UPDATE (note) ON app.tasks TO 'read''er'@'localhost' WITH GRANT OPTION; "
          "GRANT 'report_role' TO 'read''er'@'localhost' WITH ADMIN OPTION; "
          "GRANT SELECT ON *.* TO 'report_role' AS CURRENT_USER() WITH ROLE NONE; "
          "REVOKE IF EXISTS UPDATE (note) ON app.tasks FROM 'read''er'@'localhost' IGNORE UNKNOWN USER;";
      const auto regenerated = convertSql(mysql, mysql, grants);
      require(regenerated.ok() && compile(mysql, regenerated.sql)->ok() &&
                  regenerated.sql.find("ON `app`.`tasks` TO 'read''er'@'localhost'") != std::string::npos &&
                  regenerated.sql.find("WITH ADMIN OPTION") != std::string::npos &&
                  regenerated.sql.find("AS CURRENT_USER WITH ROLE NONE") != std::string::npos &&
                  regenerated.sql.find("IGNORE UNKNOWN USER") != std::string::npos,
              "MySQL privilege regeneration lost account names, scope or authorization options");
      require(!convertSql(mysql, Dialect::PostgreSQL, grants).ok(),
              "conversion guessed authorization semantics for MySQL privileges");
      ConversionOptions older;
      older.targetLanguage = LanguageOptions{};
      older.targetLanguage->mySqlVersion = MySqlVersion{8, 0, 29};
      require(!convertSql(mysql, mysql, grants, older).ok(), "REVOKE IF EXISTS must be rejected on MySQL 8.0.29");
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      ConversionOptions options;
      options.language.postgresMajor = 19;
      const std::string source =
          "REPACK (ANALYZE, VERBOSE OFF) public.tasks (id) USING INDEX task_pk; "
          "WAIT FOR LSN 'a/00000001' WITH (MODE primary_flush, TIMEOUT '.1s', NO_THROW false); "
          "WAIT FOR LSN '0/0' WITH (TIMEOUT 010);";
      const auto converted = convertSql(pg, pg, source, options);
      require(converted.ok() && converted.sql.find("REPACK (VERBOSE OFF, ANALYZE)") != std::string::npos &&
                  converted.sql.find("WAIT FOR LSN 'A/1'") != std::string::npos &&
                  converted.sql.find("TIMEOUT '100', NO_THROW OFF") != std::string::npos &&
                  converted.sql.find("TIMEOUT '10'") != std::string::npos,
              "PostgreSQL maintenance emission lost a scope, numeric unit or status option");
      require(!convertSql(pg, Dialect::Oracle, source, options).ok(),
              "conversion guessed Oracle storage or WAL behavior");
      options.targetLanguage = options.language;
      options.targetLanguage->postgresMajor = 18;
      require(!convertSql(pg, pg, source, options).ok(),
              "conversion emitted PostgreSQL 19 maintenance syntax for version 18");
      auto postgres19 = options.language;
      postgres19.describeQueryOutput = true;
      const auto wait = compile(pg, "WAIT FOR LSN '0/0' WITH (NO_THROW);", postgres19);
      require(wait->ok() && wait->queryOutput && wait->queryOutput->columns.size() == 1 &&
                  wait->queryOutput->columns[0].name == "status" &&
                  wait->queryOutput->columns[0].type == ValueType::String,
              "WAIT FOR LSN did not describe its result row");
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      ConversionOptions options;
      options.language.postgresMajor = 19;
      const std::string source =
          "REINDEX (TABLESPACE 'With Space', VERBOSE true, VERBOSE false, CONCURRENTLY off) "
          "INDEX CONCURRENTLY public.orders_by_date; REINDEX DATABASE;";
      const auto parsed = compile(pg, source, options.language);
      require(parsed->ok() && parsed->model.roots.size() == 2, "PostgreSQL REINDEX did not parse into separate roots");
      const auto &index = *parsed->model.at(parsed->model.roots.front() - 1).postgresReindex;
      require(index.target == PgReindexTarget::Index && index.usesConcurrentRebuild() &&
                  index.verbose == false && index.concurrently == false && index.tablespace == "With Space" &&
                  index.name == std::vector<std::string>{"public", "orders_by_date"},
              "REINDEX lost PostgreSQL option precedence or object identity");
      const auto converted = good(pg, pg, source, options);
      require(converted.sql.find("REINDEX (VERBOSE OFF, CONCURRENTLY OFF, TABLESPACE \"With Space\")") != std::string::npos &&
                  converted.sql.find("INDEX CONCURRENTLY \"public\".\"orders_by_date\"") != std::string::npos,
              "REINDEX regeneration lost the outer CONCURRENTLY or a quoted tablespace");
      bad(pg, Dialect::SQLite, source, options);
      options.targetLanguage = options.language;
      options.targetLanguage->postgresMajor = 15;
      bad(pg, pg, source, options);
      options.language.postgresMajor = 11;
      require(compile(pg, "REINDEX (VERBOSE) TABLE orders;", options.language)->ok() &&
                  !compile(pg, "REINDEX TABLE CONCURRENTLY orders;", options.language)->ok(),
              "PostgreSQL 11 REINDEX option or concurrency compatibility diverged");
      options.language.postgresMajor = 13;
      require(!compile(pg, "REINDEX (TABLESPACE app_space) TABLE orders;", options.language)->ok(),
              "PostgreSQL 13 accepted the later REINDEX tablespace option");
      options.language.postgresMajor = 19;
      NameResolutionContext names;
      names.database = "app";
      require(!compile(pg, "REINDEX DATABASE unrelated;", options.language, nullptr, names)->ok() &&
                  !compile(pg, "REINDEX INDEX unrelated.public.idx;", options.language, nullptr, names)->ok(),
              "REINDEX accepted a different explicit database despite a known connection context");
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      ConversionOptions options;
      options.language.postgresMajor = 19;
      const std::string source =
          "CREATE PUBLICATION changes FOR TABLE ONLY public.orders (id) WHERE (id > 0), "
          "public.accounts WHERE (account_key > 2) "
          "WITH (publish = 'insert, update', publish_generated_columns = stored); "
          "CREATE PUBLICATION global_changes FOR ALL TABLES EXCEPT (TABLE public.orders), ALL SEQUENCES; "
          "ALTER PUBLICATION changes RENAME TO recent_changes; ALTER PUBLICATION recent_changes OWNER TO CURRENT_USER;";
      const auto converted = good(pg, pg, source, options);
      require(converted.sql.find("FOR TABLE ONLY \"public\".\"orders\" (\"id\") WHERE") != std::string::npos &&
                  converted.sql.find("ALL TABLES EXCEPT (TABLE \"public\".\"orders\"), ALL SEQUENCES") != std::string::npos &&
                  converted.sql.find("OWNER TO CURRENT_USER") != std::string::npos,
              "logical replication SQL regeneration lost qualifiers, scopes or ownership");
      const auto parsed = compile(pg, converted.sql, options.language);
      require(parsed->ok() && parsed->model.roots.size() == 4, "regenerated publication SQL failed to compile");
      const auto &first = *parsed->model.at(parsed->model.roots.front() - 1).postgresPublication;
      require(first.members.size() == 2 && first.members[0].filter && first.members[1].filter &&
                  first.members[0].filter->scope != first.members[1].filter->scope,
              "publication row filters share one model scope");
      const auto &firstScope = parsed->model.at(first.members[0].filter->scope - 1);
      const auto &secondScope = parsed->model.at(first.members[1].filter->scope - 1);
      require(firstScope.tables.size() == 1 && firstScope.tables.front().name.back() == "orders" &&
                  secondScope.tables.size() == 1 && secondScope.tables.front().name.back() == "accounts",
              "publication row filters were bound against the wrong relations");
      bad(pg, Dialect::MySQL, source, options);
      options.targetLanguage = options.language;
      options.targetLanguage->postgresMajor = 18;
      bad(pg, pg, source, options);
      auto old = options.language;
      old.postgresMajor = 14;
      require(compile(pg, "CREATE PUBLICATION changes FOR TABLE orders;", old)->ok() &&
                  !compile(pg, "CREATE PUBLICATION changes FOR TABLE orders WHERE (id = 1);", old)->ok(),
              "PostgreSQL publication row filters were accepted before version 15");
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      ConversionOptions options;
      options.language.postgresMajor = 19;
      const std::string source =
          "CREATE SUBSCRIPTION changes CONNECTION 'host=localhost password=fixture-sql-secret' PUBLICATION remote_orders "
          "WITH (connect=false, slot_name=NONE, streaming=parallel, origin=ANY, wal_receiver_timeout='1.5 s'); "
          "ALTER SUBSCRIPTION changes SKIP (lsn='a/0000001f'); ALTER SUBSCRIPTION changes SKIP (lsn=NONE);";
      const auto parsed = compile(pg, source, options.language);
      require(parsed->ok() && parsed->model.roots.size() == 3,
              "PostgreSQL subscription did not produce typed statement roots");
      for (const auto &dump : {dumpAST(*parsed), dumpModel(*parsed)})
        require(dump.find("[redacted]") != std::string::npos && dump.find("fixture-sql-secret") == std::string::npos,
                "SQL compiler dump exposed a subscription connection string");
      const auto converted = good(pg, pg, source, options);
      require(converted.sql.find("password=fixture-sql-secret") != std::string::npos &&
                  converted.sql.find("wal_receiver_timeout = '1.5 s'") != std::string::npos &&
                  dumpModel(*parsed).find("\"milliseconds\":1500") != std::string::npos &&
                  converted.sql.find("SKIP (lsn = 'A/1F')") != std::string::npos,
              "regeneration changed the connection string, WAL position or timeout");
      bad(pg, Dialect::Oracle, source, options);
      options.targetLanguage = options.language;
      options.targetLanguage->postgresMajor = 18;
      bad(pg, pg, source, options);
      auto old = options.language;
      old.postgresMajor = 15;
      require(!compile(pg, "ALTER SUBSCRIPTION changes SET (streaming=parallel);", old)->ok() &&
                  compile(pg, "ALTER SUBSCRIPTION changes SET (streaming=TRUE);", old)->ok(),
              "PARALLEL streaming was not version-gated separately from streaming");
      old.postgresMajor = 13;
      require(!compile(pg, "ALTER SUBSCRIPTION changes ADD PUBLICATION remote_orders;", old)->ok() &&
                  compile(pg, "ALTER SUBSCRIPTION changes SET PUBLICATION remote_orders;", old)->ok(),
              "ADD PUBLICATION was exposed before PostgreSQL 14");
    }
    {
      constexpr auto tsql = Dialect::SQLServer;
      ConversionOptions options;
      options.language.sqlServerMajor = 16;
      const std::string source =
          "GRANT SELECT (doc_id), UPDATE (remarks) ON OBJECT::ledger.documents TO [report reader] "
          "WITH GRANT OPTION AS dbo; "
          "DENY UPDATE ON OBJECT::ledger.documents (remarks) TO PUBLIC CASCADE; "
          "REVOKE GRANT OPTION FOR SELECT ON SCHEMA::ledger TO [report reader] CASCADE AS dbo; "
          "GRANT UNMASK ON ledger.documents (remarks) TO report_reader;";
      const auto converted = convertSql(tsql, tsql, source, options);
      require(converted.ok() && compile(tsql, converted.sql, options.language)->ok() &&
                  converted.sql.find("ON OBJECT::[ledger].[documents]") != std::string::npos &&
                  converted.sql.find("TO PUBLIC CASCADE") != std::string::npos &&
                  converted.sql.find("REVOKE GRANT OPTION FOR SELECT ON SCHEMA::[ledger] TO") != std::string::npos &&
                  converted.sql.find("WITH GRANT OPTION AS [dbo]") != std::string::npos,
              "SQL Server authorization regeneration changed a class, principal or delegation option");
      require(!convertSql(tsql, Dialect::PostgreSQL, source, options).ok(),
              "conversion guessed SQL Server authorization semantics for another engine");
      options.targetLanguage = options.language;
      options.targetLanguage->sqlServerMajor = 15;
      require(!convertSql(tsql, tsql, source, options).ok(),
              "conversion emitted granular UNMASK for SQL Server 2019");
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      const std::string source =
          "ALTER TABLE ONLY (public.docs) ENABLE REPLICA TRIGGER task_trigger; "
          "ALTER TABLE public.docs * DISABLE TRIGGER USER, ENABLE ALWAYS RULE update_rule; "
          "ALTER TABLE public.docs REPLICA IDENTITY USING INDEX doc_pk;";
      const auto converted = convertSql(pg, pg, source);
      require(converted.ok() && compile(pg, converted.sql)->ok() &&
                  converted.sql.find("ONLY \"public\".\"docs\" ENABLE REPLICA TRIGGER") != std::string::npos &&
                  converted.sql.find(" * DISABLE TRIGGER USER, ENABLE ALWAYS RULE") != std::string::npos &&
                  converted.sql.find("REPLICA IDENTITY USING INDEX \"doc_pk\"") != std::string::npos,
              "PostgreSQL ALTER TABLE controls lost inheritance scope, firing modes or replication identity");
      require(!convertSql(pg, Dialect::SQLServer, source).ok(),
              "conversion guessed firing mode or logical replication semantics in SQL Server");
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      const auto partitioned = convertSql(pg, pg,
          "CREATE TABLE ledger (city text COLLATE \"C\" PRIMARY KEY) PARTITION BY LIST (city COLLATE \"C\" pg_catalog.text_ops); "
          "CREATE TABLE fragment (id integer, d date) PARTITION BY RANGE (EXTRACT(YEAR FROM d), (id % 8));");
      require(partitioned.ok() && compile(pg, partitioned.sql)->ok() &&
                  partitioned.sql.find("PARTITION BY LIST") != std::string::npos &&
                  partitioned.sql.find("COLLATE \"C\" \"pg_catalog\".\"text_ops\"") != std::string::npos &&
                  partitioned.sql.find("EXTRACT(YEAR FROM") != std::string::npos,
              "PostgreSQL partition conversion lost a strategy, collation, operator class or expression");
      require(!convertSql(pg, Dialect::MySQL, "CREATE TABLE t (id integer) PARTITION BY HASH (id);").ok(),
              "PostgreSQL hash partitioning was treated as equivalent to MySQL");
      ConversionOptions oldest;
      oldest.language.postgresMajor = 19;
      oldest.targetLanguage = oldest.language;
      oldest.targetLanguage->postgresMajor = 10;
      require(!convertSql(pg, pg, "CREATE TABLE t (id integer) PARTITION BY HASH (id);", oldest).ok(),
              "conversion emitted PostgreSQL hash partitioning for version 10");
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      ConversionOptions options;
      options.language.postgresMajor = 19;
      const std::string partitions =
          "CREATE TABLE readings (site integer, id integer) PARTITION BY RANGE (id); "
          "CREATE TABLE readings_recent PARTITION OF readings FOR VALUES FROM (10) TO (MAXVALUE) PARTITION BY HASH (site); "
          "CREATE TABLE readings_0 PARTITION OF readings_recent FOR VALUES WITH (REMAINDER 0, MODULUS 2); "
          "ALTER TABLE readings DETACH PARTITION readings_recent CONCURRENTLY;";
      const auto regenerated = convertSql(pg, pg, partitions, options);
      require(regenerated.ok() && compile(pg, regenerated.sql, options.language)->ok() &&
                  regenerated.sql.find("PARTITION OF \"readings\" FOR VALUES FROM (10) TO (MAXVALUE)") != std::string::npos &&
                  regenerated.sql.find("MODULUS 2, REMAINDER 0") != std::string::npos &&
                  regenerated.sql.find("DETACH PARTITION \"readings_recent\" CONCURRENTLY") != std::string::npos,
              "PostgreSQL partition DDL regeneration lost a parent, endpoint or detach mode");
      require(!convertSql(pg, Dialect::Oracle, partitions, options).ok(),
              "conversion discarded PostgreSQL's native partition attachment semantics");
      options.targetLanguage = options.language;
      options.targetLanguage->postgresMajor = 13;
      require(!convertSql(pg, pg, partitions, options).ok(),
              "conversion emitted concurrent partition detach for PostgreSQL 13");
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      const std::string source = "SELECT 'dog' ~* ANY (ARRAY['cat', 'DOG']), "
          "('Nav' || 'idog') ~ '^Navi', 'a_b' NOT SIMILAR TO 'a!_b' ESCAPE '!';";
      const auto formatted = convertSql(pg, pg, source);
      require(formatted.ok() && compile(pg, formatted.sql)->ok() &&
                  formatted.sql.find("~* ANY") != std::string::npos &&
                  formatted.sql.find("NOT SIMILAR TO") != std::string::npos,
              "PostgreSQL pattern operators must keep their distinct grammar on regeneration");
      require(!convertSql(pg, Dialect::MySQL, source).ok(),
              "PostgreSQL patterns require an explicit target regex mapping");
    }
    {
      constexpr auto ora = Dialect::Oracle;
      const std::string source = "SELECT app.entry_seq.nextval, app.entry_seq.currval@remote_link.example FROM dual;";
      const auto parsed = compile(ora, source);
      require(parsed->ok() && dumpModel(*parsed).find("oracleSequenceValue") != std::string::npos,
              "Oracle sequence references must preserve their typed meaning in the model");
      const auto generated = convertSql(ora, ora, source);
      require(generated.ok() && generated.sql.find(".NEXTVAL") != std::string::npos &&
                  generated.sql.find(".CURRVAL@\"REMOTE_LINK\".\"EXAMPLE\"") != std::string::npos && compile(ora, generated.sql)->ok(),
              "Oracle sequence references did not round trip");
      require(!convertSql(ora, Dialect::PostgreSQL, source).ok(),
              "Oracle sequence values must not silently become PostgreSQL columns");
      const std::string partitions = "CREATE TABLE events (bucket NUMBER, category VARCHAR2(20)) "
          "PARTITION BY RANGE (bucket) INTERVAL (5) STORE IN (users) "
          "SUBPARTITION BY LIST (category) SUBPARTITION TEMPLATE "
          "(SUBPARTITION subtype VALUES ('A'), SUBPARTITION fallback VALUES (DEFAULT)) "
          "(PARTITION initial VALUES LESS THAN (10)) ENABLE ROW MOVEMENT;";
      const auto originalPartitions = compile(ora, partitions);
      require(originalPartitions->ok() && dumpAST(*originalPartitions).find("oraclePartition") != std::string::npos &&
                  dumpModel(*originalPartitions).find("subpartitionTemplate") != std::string::npos,
              "Oracle partition information did not reach the AST and model");
      const auto nativePartitions = convertSql(ora, ora, partitions);
      require(nativePartitions.ok() && nativePartitions.sql.find("SUBPARTITION TEMPLATE") != std::string::npos &&
                  nativePartitions.sql.find("VALUES (DEFAULT)") != std::string::npos &&
                  nativePartitions.sql.find("ENABLE ROW MOVEMENT") != std::string::npos && compile(ora, nativePartitions.sql)->ok(),
              "Oracle partition conversion lost routing, storage or row movement options");
      require(!convertSql(ora, Dialect::PostgreSQL, partitions).ok(),
              "Oracle partition conversion dropped a native routing or storage policy");
      const std::string partitionMaintenance =
          "ALTER TABLE activity EXCHANGE PARTITION FOR (DATE '2025-05-01') WITH TABLE staging "
          "INCLUDING INDEXES WITHOUT VALIDATION UPDATE GLOBAL INDEXES; "
          "ALTER TABLE activity TRUNCATE PARTITIONS p_first, p_second DROP ALL STORAGE UPDATE INDEXES CASCADE;";
      const auto nativeMaintenance = convertSql(ora, ora, partitionMaintenance);
      require(nativeMaintenance.ok() &&
                  nativeMaintenance.sql.find("PARTITION FOR (DATE '2025-05-01')") != std::string::npos &&
                  nativeMaintenance.sql.find("INCLUDING INDEXES WITHOUT VALIDATION UPDATE GLOBAL INDEXES") != std::string::npos &&
                  nativeMaintenance.sql.find("DROP ALL STORAGE UPDATE INDEXES CASCADE") != std::string::npos &&
                  compile(ora, nativeMaintenance.sql)->ok(),
              "Oracle maintenance regeneration lost its selectors, data validation or index options");
      const auto originalMaintenance = compile(ora, partitionMaintenance);
      require(originalMaintenance->ok() && dumpAST(*originalMaintenance).find("oraclePartitionOperation") != std::string::npos &&
                  dumpModel(*originalMaintenance).find("oraclePartitionOperation") != std::string::npos,
              "Oracle partition maintenance was not lowered to typed model nodes");
      require(!convertSql(ora, Dialect::PostgreSQL, partitionMaintenance).ok(),
              "Oracle partition maintenance emitted without target routing and index guarantees");

      const std::string automaticList = "CREATE TABLE events (bucket NUMBER) "
          "PARTITION BY LIST (bucket) AUTOMATIC (PARTITION initial VALUES (10));";
      ConversionOptions oracle12;
      oracle12.targetLanguage = LanguageOptions{};
      oracle12.targetLanguage->oracleMajor = 12;
      oracle12.targetLanguage->oracleReleaseUpdate = 1;
      require(!convertSql(ora, ora, automaticList, oracle12).ok(),
              "Oracle 12.1 accepted a generated automatic list partition");
      oracle12.targetLanguage->oracleReleaseUpdate = 2;
      require(convertSql(ora, ora, automaticList, oracle12).ok(),
              "Oracle 12.2 rejected a generated automatic list partition");
      const std::string index = "CREATE INDEX idx_text ON documents (content) INDEXTYPE IS CTXSYS.CONTEXT "
          "FILTER BY category ORDER BY created_at DESC LOCAL (PARTITION p1 PARAMETERS ('SYNC (MANUAL)')) "
          "PARALLEL 4 PARAMETERS ('SYNC (EVERY ''SYSDATE+1'')');";
      const auto domain = compile(ora, index);
      require(domain->ok() && dumpModel(*domain).find("oracleDomainIndex") != std::string::npos,
              "Oracle domain index clauses did not reach the model");
      const auto domainSql = convertSql(ora, ora, index);
      require(domainSql.ok() && domainSql.sql.find("INDEXTYPE IS \"CTXSYS\".\"CONTEXT\"") != std::string::npos &&
                  domainSql.sql.find("SYNC (EVERY ''SYSDATE+1'')") != std::string::npos && compile(ora, domainSql.sql)->ok(),
              "Oracle domain index failed to preserve its type and cartridge parameters");
      require(!convertSql(ora, Dialect::PostgreSQL, index).ok(),
              "a domain index cannot be translated as an ordinary PostgreSQL index");
      const std::string grants = "GRANT CREATE SESSION, app_reader TO \"App Worker\" WITH ADMIN OPTION; "
          "GRANT UPDATE (description), REFERENCES (item_id) ON app.items TO \"App Worker\" WITH GRANT OPTION; "
          "GRANT READ, WRITE ON DIRECTORY import_area TO PUBLIC CONTAINER = CURRENT; "
          "REVOKE REFERENCES ON app.items FROM \"App Worker\" CASCADE CONSTRAINTS;";
      const auto nativeGrants = convertSql(ora, ora, grants);
      require(nativeGrants.ok() && nativeGrants.sql.find("ON DIRECTORY \"IMPORT_AREA\" TO PUBLIC CONTAINER = CURRENT") != std::string::npos &&
                  nativeGrants.sql.find("CASCADE CONSTRAINTS") != std::string::npos && compile(ora, nativeGrants.sql)->ok(),
              "Oracle privilege conversion lost names, scope or revoke dependencies");
      require(!convertSql(ora, Dialect::PostgreSQL, grants).ok(), "Oracle privileges need explicit target authorization semantics");
      ConversionOptions oracle19;
      oracle19.targetLanguage = LanguageOptions{};
      oracle19.targetLanguage->oracleMajor = 19;
      require(!convertSql(ora, ora, "GRANT SELECT ANY TABLE ON SCHEMA app TO viewer;", oracle19).ok(),
              "Oracle 19c accepted a schema privilege from a newer version");
    }
    {
      constexpr auto mysql = Dialect::MySQL;
      const std::string warnings = "SET @detail = 'problem'; SIGNAL SQLSTATE VALUE '01000' "
          "SET MESSAGE_TEXT = @detail, MYSQL_ERRNO = 1234, CLASS_ORIGIN = _utf8mb4'custom';";
      const auto original = compile(mysql, warnings);
      require(original->ok() && dumpAST(*original).find("mysqlSignal") != std::string::npos &&
                  dumpModel(*original).find("MESSAGE_TEXT") != std::string::npos,
              "MySQL SIGNAL did not preserve diagnostic fields in the AST and IR");
      const auto emitted = convertSql(mysql, mysql, warnings);
      require(emitted.ok() && emitted.sql.find("SIGNAL SQLSTATE '01000'") != std::string::npos &&
                  emitted.sql.find("MYSQL_ERRNO = 1234") != std::string::npos && compile(mysql, emitted.sql)->ok(),
              "MySQL SIGNAL failed to round trip its state code or assignments");
      require(!convertSql(mysql, Dialect::PostgreSQL, warnings).ok(),
              "MySQL SIGNAL did not preserve diagnostic severity and session semantics");
      const std::string inspection = "SHOW WARNINGS LIMIT 2 OFFSET 1; SHOW COUNT(*) ERRORS;";
      const auto diagnostics = compile(mysql, inspection);
      require(diagnostics->ok() && diagnostics->model[0].tables.front().definition->columns.at(1).name == "Code" &&
                  diagnostics->model[1].tables.front().definition->columns.front().name == "@@session.error_count",
              "MySQL diagnostics inspection did not expose native output column names");
      const auto nativeInspection = convertSql(mysql, mysql, inspection);
      require(nativeInspection.ok() && nativeInspection.sql.find("SHOW WARNINGS LIMIT 1, 2") != std::string::npos &&
                  nativeInspection.sql.find("SHOW COUNT(*) ERRORS") != std::string::npos && compile(mysql, nativeInspection.sql)->ok(),
              "MySQL diagnostics inspection lost its pagination or count mode");
      require(!convertSql(mysql, Dialect::PostgreSQL, inspection).ok(),
              "diagnostic inspection was emitted without equivalent target session semantics");
      const std::string load = "LOAD DATA LOCAL INFILE '/tmp/jobs.csv' IGNORE INTO TABLE jobs "
          "CHARACTER SET 'utf8mb4' COLUMNS ESCAPED BY '' TERMINATED BY '\\t' TERMINATED BY ',' "
          "OPTIONALLY ENCLOSED BY '\"' LINES TERMINATED BY '\\n' IGNORE 1 LINES "
          "(job_id, @label, job_id) SET label = UPPER(@label), status = DEFAULT;";
      const auto file = compile(mysql, load);
      require(file->ok() && file->model.front().mysqlLoadData &&
                  file->model.front().mysqlLoadData->inputFields->size() == 3 &&
                  dumpAST(*file).find("inputFields") != std::string::npos &&
                  dumpModel(*file).find("OPTIONALLY ENCLOSED BY") != std::string::npos,
              "MySQL input path, duplicate fields or ordered delimiters were lost from AST or IR");
      const auto nativeLoad = convertSql(mysql, mysql, load);
      require(nativeLoad.ok() && nativeLoad.sql.find("IGNORE 1 ROWS") != std::string::npos &&
                  nativeLoad.sql.find("(`job_id`, @label, `job_id`)") != std::string::npos &&
                  compile(mysql, nativeLoad.sql)->ok(),
              "MySQL LOAD DATA did not round trip its row and file policies");
      require(compile(mysql, "LOAD DATA INFILE 'f' INTO TABLE jobs ();")->ok() &&
                  !compile(mysql, "LOAD DATA INFILE 'f' INTO TABLE jobs FIELDS ENCLOSED BY '中';")->ok() &&
                  !compile(mysql, "LOAD DATA INFILE 'f' INTO TABLE jobs IGNORE -1 ROWS;")->ok() &&
                  !convertSql(mysql, Dialect::PostgreSQL, load).ok(),
              "MySQL LOAD DATA accepted an invalid delimiter, row count or target dialect");
      MemoryCatalog importCatalog;
      importCatalog.tables.push_back({"fixture", "", "jobs", {{"job_id", ValueType::Integer}}});
      const auto missing = compile(mysql, "LOAD DATA INFILE 'f' INTO TABLE jobs (missing);",
                                   {}, &importCatalog, {"fixture", "", mysql});
      require(!missing->ok() && missing->diagnostics.front().code == DiagnosticCode::UnknownColumn,
              "LOAD DATA did not validate input fields against catalog columns");
      const std::string exports =
          "SELECT id INTO OUTFILE 'before.csv' FIELDS TERMINATED BY ',' FROM jobs; "
          "SELECT id FROM jobs INTO OUTFILE 'lock-before.csv' FOR UPDATE; "
          "SELECT id FROM jobs FOR UPDATE INTO OUTFILE 'lock-after.csv'; "
          "SELECT id FROM jobs LIMIT 1 INTO DUMPFILE 'row.bin'; "
          "SELECT 1 UNION ALL SELECT id INTO OUTFILE 'union.csv' FROM jobs; "
          "TABLE jobs ORDER BY id INTO OUTFILE 'table.csv';";
      const auto output = compile(mysql, exports);
      require(output->ok() && dumpAST(*output).find("mysqlFileOutput") != std::string::npos &&
                  dumpModel(*output).find(R"("kind":"DUMPFILE")") != std::string::npos,
              "MySQL SELECT INTO files were not retained in the AST and IR");
      const auto nativeExport = convertSql(mysql, mysql, exports);
      require(nativeExport.ok() && nativeExport.sql.find("INTO OUTFILE 'lock-before.csv' FOR UPDATE") != std::string::npos &&
                  nativeExport.sql.find("FOR UPDATE INTO OUTFILE 'lock-after.csv'") != std::string::npos &&
                  compile(mysql, nativeExport.sql)->ok(),
              "MySQL file conversion changed output clause placement");
      for (const auto *invalid : {"SELECT * FROM (SELECT 1 INTO OUTFILE 'sub.csv') s;",
                                  "SELECT 1 INTO OUTFILE 'first.csv' UNION ALL SELECT 2;",
                                  "SELECT 1 UNION SELECT 2 INTO OUTFILE 'second.csv' UNION SELECT 3;",
                                  "SELECT 1 INTO DUMPFILE 'raw.bin' FIELDS TERMINATED BY ',';",
                                  "SELECT id INTO OUTFILE 'one.csv' FROM jobs INTO OUTFILE 'two.csv';"})
        require(!compile(mysql, invalid)->ok(), "MySQL file output accepted an invalid placement or format");
      LanguageOptions precedingVersion;
      precedingVersion.mySqlVersion = MySqlVersion{8, 0, 19};
      require(!compile(mysql, "SELECT id FROM jobs FOR UPDATE INTO OUTFILE 'new.csv';", precedingVersion)->ok() &&
                  !convertSql(mysql, Dialect::PostgreSQL, "SELECT 1 INTO OUTFILE 'one.csv';").ok(),
              "file output used unavailable target MySQL syntax or crossed an engine boundary");
      const auto routineExport = convertSql(mysql, mysql,
          "CREATE FUNCTION write_sample() RETURNS INT DETERMINISTIC "
          "BEGIN SELECT 1 INTO DUMPFILE 'one.bin'; RETURN 1; END;");
      require(routineExport.ok() && routineExport.sql.find("INTO DUMPFILE 'one.bin'") != std::string::npos,
              "MySQL routine file output was confused with a local variable destination");

      const auto assignments = "SELECT 1, 'note' INTO @test, @'quoted.destination'; "
          "SELECT 1 UNION ALL SELECT 2 INTO @test LIMIT 1; "
          "VALUES ROW(3, 4) INTO @test, @second;";
      const auto assigned = compile(mysql, assignments);
      require(assigned->ok() && assigned->model.front().mysqlSelectInto &&
                  assigned->model.front().mysqlSelectInto->targets.at(1).name == "@`quoted.destination`" &&
                  dumpAST(*assigned).find("mysqlSelectInto") != std::string::npos &&
                  dumpModel(*assigned).find("userVariable") != std::string::npos,
              "MySQL result variable destinations were lost in the AST or IR");
      const auto assignmentNative = convertSql(mysql, mysql, assignments);
      require(assignmentNative.ok() && assignmentNative.sql.find("LIMIT 1 INTO @test") != std::string::npos &&
                  compile(mysql, assignmentNative.sql)->ok(),
              "MySQL final operand assignment did not become an outer result destination");
      LanguageOptions describeInto;
      describeInto.describeQueryOutput = true;
      const auto assignedOutput = compile(mysql, "SELECT 1 INTO @test;", describeInto);
      require(assignedOutput->ok() && !assignedOutput->queryOutput,
              "MySQL SELECT INTO incorrectly exposed result columns to clients");
      const auto crossSession = convertSql(mysql, Dialect::PostgreSQL, "SELECT 1 INTO @test;");
      require(!crossSession.ok() && !crossSession.diagnostics.empty() && crossSession.diagnostics.front().range.begin == 9,
              "cross-dialect conversion must not erase MySQL variable writes");

      const std::string mix =
          "CREATE FUNCTION sample() RETURNS INT DETERMINISTIC "
          "BEGIN DECLARE local_value INT; SELECT 1, 'note' INTO local_value, @seen; RETURN local_value; END;";
      const auto mixed = compileRoutine(mysql, mix);
      const auto assignmentNode = std::find_if(mixed.model.nodes.begin(), mixed.model.nodes.end(), [](const auto &node) {
        return !node.code.empty() && bool(node.code.front().mysqlSelectInto);
      });
      require(mixed.ok() && assignmentNode != mixed.model.nodes.end() &&
                  assignmentNode->code.front().mysqlSelectInto->targets.at(0).localSymbol == 1 &&
                  assignmentNode->code.front().mysqlSelectInto->targets.at(1).userVariable,
              "MySQL mixed INTO did not bind its local destination");
      const auto mixedNative = convertSql(mysql, mysql, mix);
      require(mixedNative.ok() && mixedNative.sql.find(", @seen") != std::string::npos &&
                  compileRoutine(mysql, mixedNative.sql).ok() &&
                  !convertSql(mysql, Dialect::PostgreSQL, mix).ok(),
              "mixed local/session assignment changed meaning during conversion");

      const std::string expressionWrites =
          "SELECT 5 = @written := 2 OR 1; SELECT (SELECT @outer := @inner := 8);";
      const auto writes = compile(mysql, expressionWrites);
      require(writes->ok() && writes->model.front().mysqlExpressionWrites &&
                  writes->model.front().mysqlExpressionWrites->front().userVariable == "@written" &&
                  writes->model.at(writes->model.roots.at(1) - 1).mysqlExpressionWrites->size() == 2 &&
                  dumpAST(*writes).find("mysqlUserVariableAssignment") != std::string::npos,
              "MySQL expression writes were lost across nested query or precedence boundaries");
      const auto writtenNative = convertSql(mysql, mysql, expressionWrites);
      require(writtenNative.ok() && writtenNative.targetValidated &&
                  compile(mysql, writtenNative.sql)->ok() &&
                  !convertSql(mysql, Dialect::PostgreSQL, expressionWrites).ok(),
              "native SQL must preserve MySQL variable writes and cross-dialect conversion must diagnose them");
    }
    {
      constexpr auto tsql = Dialect::SQLServer;
      const std::string script =
          R"(SET NOCOUNT, QUOTED_IDENTIFIER OFF; SELECT "a; b" AS [label], "", "C:\data", "cit""y"; )"
          R"(SET STATISTICS IO, TIME ON; SET ANSI_DEFAULTS ON; SELECT "n" FROM (SELECT 1 AS [n]) AS [d];)";
      const auto parsed = compile(tsql, script);
      require(parsed->ok() && parsed->model.roots.size() == 5, "SQL Server SET and quoted identifier mode did not parse");
      require(checkSqlScript(tsql, script).diagnostics.empty(),
              "SQL Server script diagnostics ignored a previous QUOTED_IDENTIFIER option");
      const auto &strings = parsed->model.at(parsed->model.roots.at(1) - 1);
      const auto &quotedColumn = parsed->model.at(parsed->model.roots.at(4) - 1);
      require(strings.expressions.at(strings.projections.at(0).expression).kind == ExprKind::String &&
                  strings.expressions.at(strings.projections.at(1).expression).value.empty() &&
                  strings.expressions.at(strings.projections.at(2).expression).value == R"(C:\data)" &&
                  strings.expressions.at(strings.projections.at(3).expression).value == "cit\"y" &&
                  quotedColumn.expressions.at(quotedColumn.projections.at(0).expression).kind == ExprKind::Name,
              "SQL Server double quotes did not follow their statement's session mode");
      require(dumpAST(*parsed).find("QUOTED_IDENTIFIER") != std::string::npos &&
                  dumpModel(*parsed).find("STATISTICS TIME") != std::string::npos,
              "SQL Server SET options were lost from the AST or IR");
      const auto native = convertSql(tsql, tsql, script);
      require(native.ok() && native.sql.find("SET NOCOUNT, QUOTED_IDENTIFIER OFF") != std::string::npos &&
                  native.sql.find("'a; b'") != std::string::npos &&
                  native.sql.find("SET STATISTICS IO, TIME ON") != std::string::npos &&
                  compile(tsql, native.sql)->ok(),
              "SQL Server SET and double-quoted strings did not round trip");
      const auto batches = convertSql(tsql, tsql,
          "SET QUOTED_IDENTIFIER OFF;\nGO\nSELECT \"abc\";\nGO\n"
          "SET QUOTED_IDENTIFIER ON;\nGO\nSELECT \"abc\" FROM (SELECT 1 AS [abc]) AS [d];");
      require(batches.ok() && batches.sql.find("'abc'") != std::string::npos &&
                  batches.sql.find("[abc]") != std::string::npos,
              "SQL Server mode did not reach a subsequent GO batch");
      require(!compile(tsql, R"(SELECT "";)")->ok() && !compile(tsql, "SET NOCOUNT, TIME ON;")->ok() &&
                  !compile(tsql, "SET STATISTICS IO GOOD;")->ok(),
              "SQL Server SET accepted an invalid setting or empty identifier");
      require(!convertSql(tsql, Dialect::PostgreSQL, "SET NOCOUNT ON;").ok(),
              "SQL Server SET was emitted without matching target session semantics");
      ConversionOptions initialOff;
      initialOff.language.sqlServerQuotedIdentifier = false;
      require(convertSql(tsql, tsql,
                         R"(SELECT "first"; SET QUOTED_IDENTIFIER ON; SELECT "second" FROM (SELECT 2 AS [second]) AS [d];)",
                         initialOff).ok(), "SQL Server conversion ignored its initial quote mode");
      constexpr auto pg = Dialect::PostgreSQL;
      const auto nullEquality = "SELECT 1 WHERE NULL = NULL;";
      require(!convertSql(tsql, pg, nullEquality).ok() && !convertSql(pg, tsql, nullEquality).ok() &&
                  convertSql(tsql, pg, "SELECT 1 WHERE NULL IS NULL;").ok(),
              "cross-dialect conversion assumed a SQL Server NULL equality mode");
      ConversionOptions standard;
      standard.language.sqlServerAnsiNulls = true;
      standard.targetLanguage = standard.language;
      require(convertSql(tsql, pg, nullEquality, standard).ok() &&
                  convertSql(pg, tsql, nullEquality, standard).ok(),
              "an explicit SQL Server ANSI_NULLS ON session did not permit conversion");
      LanguageOptions server2022;
      server2022.sqlServerMajor = 16;
      const auto ansiState = compile(tsql,
          "SET ANSI_NULLS OFF; SELECT 1 WHERE NULL = NULL; SET ANSI_NULLS ON; SELECT 2 WHERE NULL = NULL;", server2022);
      require(ansiState->ok() && ansiState->model.at(1).context.sqlServerAnsiNulls == false &&
                  ansiState->model.at(3).context.sqlServerAnsiNulls == true,
              "SQL Server IR lost a session setting between statements");
      ConversionOptions legacy;
      legacy.language.sqlServerAnsiNulls = false;
      const auto legacyNulls = convertSql(tsql, pg, "SELECT 1 WHERE NULL = NULL AND 1 <> NULL;", legacy);
      require(legacyNulls.ok() && legacyNulls.changes.size() == 2 &&
                  legacyNulls.sql.find("NULL IS NULL") != std::string::npos &&
                  legacyNulls.sql.find("1 IS NOT NULL") != std::string::npos,
              "verified SQL Server ANSI_NULLS OFF did not preserve literal NULL equality");
      for (const auto *sensitive : {"SELECT 1 WHERE 1 NOT IN (SELECT CAST(NULL AS INT));",
                                    "SELECT CASE NULL WHEN CAST(NULL AS INT) THEN 1 ELSE 0 END;"}) {
        const auto blocked = convertSql(tsql, pg, sensitive, legacy);
        require(!blocked.ok() && blocked.diagnostics.front().message.find("ANSI_NULLS") != std::string::npos,
                "SQL Server NULL-sensitive membership or CASE converted without equivalent semantics");
      }
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      const std::string notification =
          R"(LISTEN Notice_Channel; BEGIN; NOTIFY Notice_Channel, E'one\\two'; )"
          R"(NOTIFY "Mixed Channel", $$中文's$$; COMMIT; UNLISTEN "Mixed Channel"; UNLISTEN *;)";
      const auto notifications = compile(pg, notification);
      require(notifications->ok() &&
                  dumpAST(*notifications).find("postgresNotification") != std::string::npos &&
                  dumpModel(*notifications).find(R"("channel":"notice_channel")") != std::string::npos,
              "PostgreSQL notification channels and payloads were lost from the AST or IR");
      const auto nativeNotification = convertSql(pg, pg, notification);
      require(nativeNotification.ok() &&
                  nativeNotification.sql.find(R"(NOTIFY "notice_channel", E'one\\two')") != std::string::npos &&
                  nativeNotification.sql.find("UNLISTEN *") != std::string::npos &&
                  compile(pg, nativeNotification.sql)->ok(),
              "PostgreSQL transport changed channel or payload bytes in a native round trip");
      require(!compile(pg, "NOTIFY samples, repeat('x', 8001);")->ok() &&
                  !compile(pg, "LISTEN app.samples;")->ok() &&
                  !convertSql(pg, Dialect::SQLServer, notification).ok(),
              "PostgreSQL notification accepted an expression, qualified channel or incompatible target");
      const auto notifyProcedure = convertSql(pg, pg,
          "CREATE PROCEDURE announce() LANGUAGE plpgsql AS $$ BEGIN NOTIFY announce, 'done'; END; $$;");
      require(notifyProcedure.ok() && notifyProcedure.sql.find(R"(NOTIFY "announce", 'done')") != std::string::npos,
              "PostgreSQL notification inside a routine did not survive conversion");
      const auto continuedNotification = convertSql(pg, pg, "NOTIFY announce, E'\\u4E2D'\n '\\x41';");
      require(continuedNotification.ok() && continuedNotification.sql.find("'中A'") != std::string::npos,
              "PostgreSQL notification lost escape decoding across a continued string");
      const std::string extension = "CREATE EXTENSION IF NOT EXISTS hstore WITH SCHEMA archive VERSION '1.8'; "
          "ALTER EXTENSION hstore SET SCHEMA public; "
          "ALTER EXTENSION hstore ADD FUNCTION public.echo_id(IN value integer); "
          "ALTER EXTENSION hstore DROP FUNCTION public.echo_id(integer); "
          "DROP EXTENSION hstore RESTRICT;";
      const auto extensionModel = compile(pg, extension);
      require(extensionModel->ok() && dumpAST(*extensionModel).find("postgresExtension") != std::string::npos &&
                  dumpModel(*extensionModel).find(R"("signature":[)") != std::string::npos,
              "PostgreSQL extension edits did not preserve their membership and signatures");
      const auto nativeExtension = convertSql(pg, pg, extension);
      require(nativeExtension.ok() && nativeExtension.sql.find("VERSION '1.8'") != std::string::npos &&
                  nativeExtension.sql.find("DROP EXTENSION \"hstore\" RESTRICT") != std::string::npos &&
                  compile(pg, nativeExtension.sql)->ok(),
              "PostgreSQL extension deployment failed round-trip without metadata");
      require(!convertSql(pg, Dialect::Oracle, extension).ok(),
              "PostgreSQL extension install was emitted for an incompatible engine");
      const std::string refresh = "REFRESH MATERIALIZED VIEW CONCURRENTLY public.activity WITH DATA; "
          "REFRESH MATERIALIZED VIEW public.activity WITH NO DATA;";
      const auto refreshModel = compile(pg, refresh);
      require(refreshModel->ok() && dumpAST(*refreshModel).find("postgresRefresh") != std::string::npos &&
                  dumpModel(*refreshModel).find(R"("withData":false)") != std::string::npos,
              "PostgreSQL materialized refresh did not preserve concurrency and population in the model");
      const auto nativeRefresh = convertSql(pg, pg, refresh);
      require(nativeRefresh.ok() &&
                  nativeRefresh.sql.find("CONCURRENTLY \"public\".\"activity\" WITH DATA") != std::string::npos &&
                  compile(pg, nativeRefresh.sql)->ok(),
              "PostgreSQL materialized refresh did not regenerate without object lookup");
      require(!convertSql(pg, Dialect::Oracle, refresh).ok(),
              "materialized view refresh requires equivalent target concurrency and population semantics");
      const std::string ioSource = "EXPLAIN (ANALYZE, IO, FORMAT JSON) SELECT 1;";
      const auto explained = compile(pg, ioSource);
      require(explained->ok() && dumpModel(*explained).find(R"("name":"IO","value":true)") != std::string::npos,
              "PostgreSQL EXPLAIN IO must preserve its option in the model");
      const std::string pathSource = "SET LOCAL search_path TO 'a, b', pg_temp, 123; SHOW search_path; RESET search_path;";
      const auto path = convertSql(pg, pg, pathSource);
      require(path.ok() && path.sql.find("'a, b', 'pg_temp', 123") != std::string::npos &&
                  compile(pg, path.sql)->ok(), "PostgreSQL search_path must preserve numeric and literal list entries");
      require(!convertSql(pg, Dialect::MySQL, pathSource).ok(), "a PostgreSQL search path cannot become MySQL USE");
      const std::string settings =
          "BEGIN; SET LOCAL statement_timeout = '5s'; SET datestyle TO ISO, DMY; "
          "SET app.flag TO -1.25; SET TIME ZONE INTERVAL '-08:00' HOUR TO MINUTE; "
          "SET TIME ZONE -7; SHOW TIME ZONE; SET NAMES 'UTF8'; RESET app.flag; "
          "SHOW ALL; RESET ALL; SET SESSION AUTHORIZATION DEFAULT; SET ROLE NONE; COMMIT;";
      const auto settingsSql = convertSql(pg, pg, settings);
      require(settingsSql.ok() && settingsSql.sql.find("SET LOCAL \"statement_timeout\" TO '5s'") != std::string::npos &&
                  settingsSql.sql.find("\"app\".\"flag\" TO -1.25") != std::string::npos &&
                  settingsSql.sql.find("INTERVAL '-08:00' HOUR TO MINUTE") != std::string::npos &&
                  compile(pg, settingsSql.sql)->ok(), "PostgreSQL session settings lost their native forms");
      require(!convertSql(pg, Dialect::MySQL, settings).ok(), "PostgreSQL configuration leaked into another dialect");
      const auto affectedLiteral = convertSql(pg, pg,
          R"(SET standard_conforming_strings = off; SELECT 'a\b';)");
      require(!affectedLiteral.ok() && affectedLiteral.sql.empty() && !affectedLiteral.diagnostics.empty() &&
                  affectedLiteral.diagnostics.front().message.find("reads this string literal") != std::string::npos,
              "PostgreSQL conversion interpreted a regular string under a stale escape mode");
      const auto explicitLiteral = convertSql(pg, pg,
          R"(SET standard_conforming_strings = off; SELECT E'a\\b', $$a\b$$;)");
      require(explicitLiteral.ok() && explicitLiteral.sql.find(R"(E'a\\b')") != std::string::npos,
              "PostgreSQL conversion failed to preserve unambiguous backslashes");
      ConversionOptions newer;
      newer.targetLanguage = LanguageOptions{};
      newer.targetLanguage->postgresMajor = 19;
      const auto unsupportedOff = convertSql(pg, pg, "SET standard_conforming_strings TO false;", newer);
      require(!unsupportedOff.ok() && !unsupportedOff.diagnostics.empty() &&
                  unsupportedOff.diagnostics.front().code == DiagnosticCode::UnsupportedVersion,
              "PostgreSQL 19 conversion accepted a removed legacy string mode");
      newer.language.postgresMajor = 19;
      require(convertSql(pg, pg, R"(RESET ALL; SELECT 'a\b';)", newer).ok(),
              "known PostgreSQL 19 mode rejected a standard string after RESET ALL");
      const std::string grants =
          "GRANT SELECT (id), UPDATE (note) ON TABLE public.tasks TO \"ReadTeam\" WITH GRANT OPTION; "
          "GRANT activity TO analyst WITH INHERIT FALSE, SET TRUE GRANTED BY CURRENT_USER; "
          "GRANT EXECUTE ON FUNCTION public.lookup_task(arg integer) TO analyst; "
          "REVOKE GRANT OPTION FOR SELECT (id) ON public.tasks FROM \"ReadTeam\" CASCADE; "
          "REVOKE SET OPTION FOR activity FROM analyst RESTRICT;";
      const auto nativeGrants = convertSql(pg, pg, grants);
      require(nativeGrants.ok() && nativeGrants.sql.find("INHERIT FALSE") != std::string::npos &&
                  nativeGrants.sql.find("GRANTED BY CURRENT_USER") != std::string::npos &&
                  nativeGrants.sql.find("\"ReadTeam\"") != std::string::npos && compile(pg, nativeGrants.sql)->ok(),
              "PostgreSQL privileges lost an authorization scope or delegation option");
      require(!convertSql(pg, Dialect::Oracle, grants).ok(), "cross-dialect conversion guessed privilege mappings");
      ConversionOptions pg15;
      pg15.targetLanguage = LanguageOptions{};
      pg15.targetLanguage->postgresMajor = 15;
      require(!convertSql(pg, pg, grants, pg15).ok(), "PostgreSQL 15 accepted version 16 role options");
      const auto commaLateral = convertSql(pg, pg,
          "SELECT x.next_id FROM (SELECT 4 AS id) AS items, LATERAL (SELECT items.id + 1 AS next_id) AS x;");
      require(commaLateral.ok() && commaLateral.sql.find(", LATERAL (") != std::string::npos &&
                  compile(pg, commaLateral.sql)->ok(),
              "PostgreSQL comma LATERAL must keep the correlation and source keyword");
      const auto zippedUnnest = convertSql(pg, pg,
          "SELECT u.i, u.code, u.n FROM UNNEST(ARRAY[1, 2], ARRAY['x']) WITH ORDINALITY AS u(i, code, n);");
      require(zippedUnnest.ok() && zippedUnnest.sql.find("UNNEST(ARRAY") != std::string::npos &&
                  compile(pg, zippedUnnest.sql)->ok(), "zip expansion must retain native NULL padding and ordinality syntax");
      const auto keywordSubstring = convertSql(pg, pg,
          "SELECT SUBSTRING('hello' FOR 2 FROM 2), SUBSTRING('hello' SIMILAR '%#\"ell#\"%' ESCAPE '#');");
      require(keywordSubstring.ok() && keywordSubstring.sql.find("FROM 2 FOR 2") != std::string::npos &&
                  keywordSubstring.sql.find(" ESCAPE ") != std::string::npos && compile(pg, keywordSubstring.sql)->ok(),
              "PostgreSQL keyword substring must round trip both positional and SQL pattern forms");
      const std::string boundedRandom = "SELECT pg_catalog.random(min => 1, max => 2::bigint);";
      const auto random = convertSql(pg, pg, boundedRandom);
      require(random.ok() && compile(pg, random.sql)->ok() && !convertSql(pg, Dialect::SQLite, boundedRandom).ok(),
              "bounded RANDOM must preserve PostgreSQL semantics during conversion");
      const std::string overlap = "SELECT (ARRAY[1,2] && ARRAY[2]) AND TRUE, "
          "'[1,4)'::int4range -|- '[4,6)'::int4range, 'cat'::tsquery && 'dog'::tsquery;";
      const auto nativeOverlap = convertSql(pg, pg, overlap);
      require(nativeOverlap.ok() && nativeOverlap.sql.find(" && ") != std::string::npos &&
                  nativeOverlap.sql.find(" -|- ") != std::string::npos && compile(pg, nativeOverlap.sql)->ok(),
              "PostgreSQL overlap and range operators must round trip with native precedence");
      require(!convertSql(pg, Dialect::MySQL, overlap).ok(),
              "PostgreSQL collection overlap is not MySQL boolean AND");
      const auto ioRoundTrip = convertSql(pg, pg, ioSource);
      require(ioRoundTrip.ok() && ioRoundTrip.sql.find("IO ON") != std::string::npos &&
                  compile(pg, ioRoundTrip.sql)->ok(),
              "PostgreSQL EXPLAIN IO must round trip");
      LanguageOptions postgres18;
      postgres18.postgresMajor = 18;
      const auto older = compile(pg, ioSource, postgres18);
      require(!older->ok() && older->diagnostics.front().code == DiagnosticCode::UnsupportedVersion,
              "PostgreSQL 18 must reject the EXPLAIN IO option as a version mismatch");
      const std::string source = "EXPLAIN (FORMAT JSON, ANALYZE true, ANALYZE false) "
          "UPDATE items SET price = price + 1 WHERE id = 10 RETURNING id;";
      LanguageOptions options;
      options.describeQueryOutput = true;
      const auto parsed = compile(pg, source, options);
      require(parsed->ok(), "EXPLAIN must compile an enclosed UPDATE");
      const auto &root = parsed->model.at(parsed->model.roots.front() - 1);
      require(root.kind == StatementKind::Explain && root.postgresExplain && !root.postgresExplain->analyze() &&
              parsed->model.at(root.source - 1).kind == StatementKind::Update,
              "EXPLAIN and its planned statement need distinct model nodes");
      require(parsed->queryOutput && parsed->queryOutput->columns.size() == 1 &&
              parsed->queryOutput->columns.front().name == "QUERY PLAN",
              "EXPLAIN must expose the plan, not the UPDATE RETURNING columns");
      const auto generated = convertSql(pg, pg, source);
      require(generated.ok() && compile(pg, generated.sql)->ok(), "EXPLAIN PostgreSQL round trip");
      require(!convertSql(pg, Dialect::MySQL, source).ok(),
              "EXPLAIN must preserve PostgreSQL and its execution options");
      options.postgresMajor = 16;
      const auto old = compile(pg, "EXPLAIN (MEMORY) SELECT 42;", options);
      require(!old->ok() && old->diagnostics.front().code == DiagnosticCode::UnsupportedVersion,
              "MEMORY needs PostgreSQL 17 or newer");
      options.postgresMajor = 12;
      const auto noAnalyze = compile(pg, "EXPLAIN (BUFFERS TRUE) SELECT 42;", options);
      require(!noAnalyze->ok() && noAnalyze->diagnostics.front().code == DiagnosticCode::InvalidQueryShape,
              "BUFFERS without ANALYZE needs PostgreSQL 13 or newer");
      options.postgresMajor = 13;
      require(compile(pg, "EXPLAIN (BUFFERS TRUE) SELECT 42;", options)->ok(), "EXPLAIN BUFFERS on 13");

      FormatOptions ybFormat;
      ybFormat.language.extension = SqlExtension::YugabyteDb;
      const auto formattedYb = formatSql(pg, "explain (analyze, dist, debug, format json) select debug from items;",
                                         {}, ybFormat);
      require(formattedYb.ok() && formattedYb.syntaxSupported, "format distributed EXPLAIN");
      require(formattedYb.sql.find("EXPLAIN (ANALYZE, DIST, DEBUG, FORMAT JSON)") != std::string::npos,
              "format YugabyteDB option keywords");
      require(formattedYb.sql.find("debug") != std::string::npos,
              "keep an identifier even if its spelling matches a plan option");
    }
    {
      const auto ora = Dialect::Oracle;
      const std::string source = R"SQL(
DECLARE
  CURSOR order_lines IS SELECT 1 AS line_qty FROM SYS.DUAL;
  line order_lines%ROWTYPE;
  count_value NUMBER;
BEGIN
  OPEN order_lines;
  FETCH order_lines INTO line;
  IF order_lines%ISOPEN THEN
    count_value := line.line_qty + order_lines%ROWCOUNT;
    CLOSE order_lines;
  END IF;
END;
)SQL";
      const auto compiled = compileRoutine(ora, source);
      require(compiled.ok(), compiled.diagnostics.empty() ? "missing Oracle explicit cursor IR"
                                                          : compiled.diagnostics.front().message.c_str());
      require(compiled.ast.symbols[1].typeCursor == 1 &&
              compiled.records.at(1)->columns.front().name == "LINE_QTY",
              "the cursor record must bind to the output of the named query");
      require(dumpRoutineModel(compiled).find("oracleCursorAttribute") != std::string::npos,
              "cursor attributes must retain a typed expression in the model");
      const auto generated = convertSql(ora, ora, source);
      require(generated.ok() && compileRoutine(ora, generated.sql).ok(),
              generated.diagnostics.empty() ? "regenerated explicit cursor did not reparse"
                                            : generated.diagnostics.front().message.c_str());
    }
    {
      constexpr auto ora = Dialect::Oracle;
      const std::string source = R"SQL(
DECLARE
  cutoff NUMBER := 1;
  total NUMBER := 0;
  CURSOR selected_rows(p_min NUMBER, p_max NUMBER DEFAULT cutoff + 10) IS
    SELECT id AS row_id FROM items WHERE id BETWEEN p_min AND p_max;
BEGIN
  FOR item IN selected_rows(p_min => cutoff) LOOP
    total := total + item.row_id;
  END LOOP;
END;
)SQL";
      const auto compiled = compileRoutine(ora, source);
      require(compiled.ok(), compiled.diagnostics.empty() ? "missing Oracle cursor IR"
                                                           : compiled.diagnostics.front().message.c_str());
      require(compiled.ast.cursors.size() == 2 && compiled.ast.cursors[1].parameters.size() == 2 &&
              compiled.ast.cursors[1].parameters[1].initializer != 0 &&
              compiled.queryLoopRecords.size() == 1 &&
              compiled.queryLoopRecords.begin()->second.second->columns.front().name == "ROW_ID",
              "cursor parameter and loop record are represented in the model");
      const auto generated = convertSql(ora, ora, source);
      require(generated.ok() && compileRoutine(ora, generated.sql).ok(),
              generated.diagnostics.empty() ? "regenerated named cursor did not reparse"
                                            : generated.diagnostics.front().message.c_str());
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      constexpr auto mysql = Dialect::MySQL;
      const std::string source = "CREATE FUNCTION scalar_query() RETURNS integer LANGUAGE plpgsql "
          "AS $$ DECLARE qty integer DEFAULT amount FROM inventory WHERE id = 1; BEGIN "
          "IF amount > 0 FROM inventory WHERE id = 1 THEN "
          "qty := amount FROM inventory ORDER BY id LIMIT 1 FOR SHARE; END IF;"
          "RETURN DISTINCT qty AS total WHERE true ORDER BY total LIMIT 1; END; $$;";
      const auto routine = compileRoutine(pg, source);
      require(routine.ok() && std::count_if(routine.model.nodes.begin(), routine.model.nodes.end(),
              [](const auto &node) { return node.postgresScalarQuery; }) == 4,
              "PL/pgSQL expressions must retain their SELECT tails in IR");
      const auto sql = good(pg, pg, source);
      require(sql.sql.find("FROM") != std::string::npos && sql.sql.find("FOR SHARE") != std::string::npos &&
              sql.sql.find("DISTINCT") != std::string::npos && sql.sql.find("ORDER BY") != std::string::npos &&
              compileRoutine(pg, sql.sql).ok(), "generated scalar queries must keep their whole query");
      bad(pg, mysql, source);
    }
    {
      LanguageOptions options;
      options.checkEmbeddedSql = true;
      const std::vector<std::pair<Dialect, std::string>> dynamic = {
        {Dialect::MySQL, "PREPARE q FROM 'SELECT ''前😀缀'', FROM orders';"},
        {Dialect::MariaDB, "CREATE PROCEDURE p() BEGIN PREPARE q FROM 'SELECT ''前'', FROM orders'; END;"},
        {Dialect::PostgreSQL, "DO $$ BEGIN EXECUTE $cmd$SELECT '前', FROM orders$cmd$; END $$;"},
        {Dialect::Oracle, "DECLARE v NUMBER; BEGIN EXECUTE IMMEDIATE q'[SELECT '前', FROM dual]' INTO v; END;"},
        {Dialect::SQLServer, "EXEC (N'SELECT N''前😀缀'', FROM [dbo].orders');"},
        {Dialect::SQLServer, "EXEC sys.sp_executesql @stmt=N'SELECT N''前'', FROM dbo.orders';"},
      };
      for (const auto &[dialect, source] : dynamic) {
        const auto checked = checkSqlScript(dialect, source, options);
        require(checked.ok() && checked.runtimeDiagnostics.size() == 1,
                "a known dynamic SQL syntax error was not surfaced as an advisory");
        const auto &warning = checked.runtimeDiagnostics.front();
        require(warning.code == DiagnosticCode::DynamicSqlRuntime &&
                warning.range.begin == source.rfind("FROM ") &&
                source.substr(warning.range.begin, warning.range.end - warning.range.begin) == "FROM",
                "embedded SQL diagnostic lost its original byte coordinates");
        require(checkSqlScript(dialect, source).runtimeDiagnostics.empty(),
                "ordinary check changed when embedded SQL diagnostics were not requested");
      }
      constexpr auto engine = Dialect::SQLServer;
      const std::string noLeak = "DECLARE @outer_only int = 7; "
          "EXEC sys.sp_executesql N'SELECT N''前😀'', @outer_only';";
      const auto scoped = checkSqlScript(engine, noLeak, options);
      require(scoped.ok() && scoped.runtimeDiagnostics.size() == 1 &&
                  scoped.runtimeDiagnostics.front().range.begin == noLeak.rfind("@outer_only"),
              "dynamic SQL saw a caller variable or lost the payload's source map");
      const auto width = checkSqlScript(engine,
          "EXEC (N'SELECT 1 AS id, 2 AS count') WITH RESULT SETS ((id int));", options);
      require(width.ok() && width.runtimeDiagnostics.size() == 1 &&
                  width.runtimeDiagnostics.front().message.find("column count") != std::string::npos,
              "a proven result column count mismatch did not receive an advisory");
      const auto count = checkSqlScript(engine,
          "EXEC (N'SELECT 1 AS id; SELECT 2 AS id') WITH RESULT SETS ((id int));", options);
      require(count.ok() && count.runtimeDiagnostics.size() == 1 &&
                  count.runtimeDiagnostics.front().message.find("result set count") != std::string::npos,
              "a proven result set count mismatch did not receive an advisory");
      const auto noResult = checkSqlScript(engine,
          "EXEC (N'DECLARE @local int; SET @local=1; SELECT @local=2') WITH RESULT SETS NONE;", options);
      require(noResult.ok() && noResult.runtimeDiagnostics.empty(),
              "local assignment was incorrectly described as a result set");
      const auto unsupplied = checkSqlScript(engine,
          "EXEC (N'SELECT 1 AS id') WITH RESULT SETS NONE;", options);
      require(unsupplied.ok() && unsupplied.runtimeDiagnostics.size() == 1,
              "WITH RESULT SETS NONE rejected a row-producing batch without an advisory");
      const auto conditional = checkSqlScript(engine,
          "EXEC (N'IF 1=1 SELECT 2') WITH RESULT SETS NONE;", options);
      require(conditional.ok() && conditional.runtimeDiagnostics.size() == 1 &&
                  conditional.runtimeDiagnostics.front().message.find("may return") != std::string::npos,
              "conditional result did not produce a nonblocking possible-result advisory");
      const auto repeated = checkSqlScript(engine,
          "EXEC (N'WHILE 1=1 SELECT 2') WITH RESULT SETS NONE;", options);
      require(repeated.ok() && repeated.runtimeDiagnostics.size() == 1 &&
                  repeated.runtimeDiagnostics.front().message.find("may return") != std::string::npos,
              "a repeating result did not receive a possible-result advisory");
      const auto multiple = checkSqlScript(Dialect::MySQL, "PREPARE q FROM 'SELECT 1; SELECT 2';", options);
      require(multiple.ok() && multiple.runtimeDiagnostics.size() == 1 &&
              multiple.runtimeDiagnostics.front().message.find("one SQL statement") != std::string::npos,
              "PREPARE with a batch did not receive a runtime advisory");
      const auto bound = checkSqlScript(Dialect::SQLServer,
          "EXEC (N'SELECT 1, FROM a') AT [linked source]; SELECT N'SELECT 1, FROM b';",
          options);
      require(bound.ok() && bound.runtimeDiagnostics.empty(),
              "ordinary text or remote SQL was inspected as local SQL");
      const auto expression = checkSqlScript(Dialect::PostgreSQL,
          "DO $$ BEGIN EXECUTE format('SELECT 1, FROM %I', 'orders'); END $$;", options);
      require(expression.ok() && expression.runtimeDiagnostics.empty(),
              "computed SQL was analyzed as a complete static command");
    }
    {
      const auto pg = Dialect::PostgreSQL;
      const std::string source =
          "DO LANGUAGE plpgsql $outer$ DECLARE v int := 1; BEGIN PERFORM v; END $outer$;";
      const auto block = compileRoutine(pg, source);
      require(block.ok() && block.ast.anonymousBlock && block.ast.name.empty(),
              "PostgreSQL DO did not preserve the anonymous procedural model");
      const auto native = good(pg, pg, source + " SELECT 42;");
      require(native.sql.find("DO $") != std::string::npos &&
              native.sql.find("CREATE ") == std::string::npos &&
              checkSqlScript(pg, native.sql).statements == 2, "DO output changed the script roots");
      const auto beforeFailure = checkSqlScript(pg,
          "DO $$ BEGIN missing := 1; END $$; SELECT 1 + ;");
      require(beforeFailure.statements == 2 && beforeFailure.diagnostics.size() == 2,
              "an invalid anonymous block stopped checking independently delimited SQL");
      bad(pg, Dialect::Oracle, source);
    }
    auto my = Dialect::MySQL, pg = Dialect::PostgreSQL, ora = Dialect::Oracle,
         ms = Dialect::SQLServer, sq = Dialect::SQLite;
    {
      const std::string sql =
          "create or alter view dbo.active_items (item_id) with schemabinding, view_metadata as "
          "select item_id from dbo.items where item_id > 1 with check option;";
      const auto parsed = compile(ms, sql);
      require(parsed->ok() && parsed->model.front().ddl->sqlServerCreateOrAlter &&
              parsed->model.front().ddl->sqlServerViewAttributes.size() == 2 &&
              dumpModel(*parsed).find("SCHEMABINDING") != std::string::npos,
              "CREATE OR ALTER VIEW lost its dependencies and attributes in IR");
      const auto generated = good(ms, ms, sql);
      require(generated.sql.find("CREATE OR ALTER VIEW") != std::string::npos &&
              generated.sql.find("WITH SCHEMABINDING, VIEW_METADATA") != std::string::npos &&
              generated.sql.find("WITH CHECK OPTION") != std::string::npos &&
              compile(ms, generated.sql)->ok(), "SQL Server view attributes were lost after generation");
      const auto formatted = formatSql(ms, sql);
      require(formatted.ok() && formatted.syntaxSupported &&
              formatted.sql.find("WITH SCHEMABINDING") != std::string::npos, "view attributes were not formatted");
      bad(ms, pg, sql);
      const std::string myView = "ALTER DEFINER=root@localhost SQL SECURITY INVOKER VIEW active_items "
          "AS SELECT id FROM items WHERE id > 2 WITH CASCADED CHECK OPTION;";
      const auto sameDialect = good(my, my, myView);
      require(sameDialect.sql.find("ALTER DEFINER = 'root'@'localhost' SQL SECURITY INVOKER VIEW") != std::string::npos &&
              compile(my, sameDialect.sql)->ok(), "ALTER VIEW lost the definer or changed the operation");
      bad(my, pg, myView);
    }
    {
      const std::string source =
          "alter index [idx_Items] on app..inventory rebuild partition = abs(2) with "
          "(online = on (wait_at_low_priority (max_duration = 5 minutes, abort_after_wait = self)), "
          "resumable = on, max_duration = 10 minutes);";
      const auto compilation = compile(ms, source);
      require(compilation->ok(), "SQL Server ALTER INDEX model failed to compile");
      const auto &action = *compilation->model.front().ddl->sqlServerAlterIndex;
      require(action.action == SqlServerIndexAction::Rebuild && action.partition &&
              action.options.size() == 3 && action.options.front().wait->duration == 5 &&
              compilation->model.front().transactionEffect == TransactionEffect::ForbiddenInTransaction &&
              dumpModel(*compilation).find("sqlServerAlterIndex") != std::string::npos,
              "ALTER INDEX lost its partition, wait options or transaction effect");
      const auto generated = good(ms, ms, source);
      require(generated.sql.find("[app]..[inventory]") != std::string::npos &&
              compile(ms, generated.sql)->ok(), "ALTER INDEX lost its implicit schema or options");
      const auto formatted = formatSql(ms, source);
      require(formatted.ok() && formatted.syntaxSupported &&
              formatted.sql.find("REBUILD") != std::string::npos &&
              formatted.sql.find("WAIT_AT_LOW_PRIORITY") != std::string::npos &&
              compile(ms, formatted.sql)->ok(), "ALTER INDEX format must preserve its grammar");
      bad(ms, pg, source);
    }
    {
      const std::string source = "vacuum main into (select 'backup-' || :snapshot || '.sqlite');";
      const auto fmt = formatSql(sq, source);
      require(fmt.ok() && fmt.syntaxSupported && fmt.sql.find("VACUUM main INTO") != std::string::npos,
              "SQLite VACUUM formatting lost its destination");
      const auto generated = good(sq, sq, source);
      require(generated.sql.find("VACUUM \"main\" INTO") != std::string::npos && compile(sq, generated.sql)->ok(),
              "SQLite VACUUM generation lost the schema or filename expression");
      const auto parsed = compile(sq, "VACUUM INTO :file;");
      require(parsed->ok() && parsed->model.front().transactionEffect == TransactionEffect::ForbiddenInTransaction &&
              parsed->model.types.get(parsed->model.front().expressions.at(parsed->model.front().sqliteMaintenance->filename).sqlType).family == TypeFamily::String,
              "SQLite VACUUM lost its transaction or text parameter semantics");
      const auto targeted = good(sq, sq, "ANALYZE main.ix; REINDEX NOCASE;");
      require(targeted.sql.find("ANALYZE \"main\".\"ix\"") != std::string::npos &&
              targeted.sql.find("REINDEX \"NOCASE\"") != std::string::npos,
              "SQLite maintenance target was lost in generation");
      bad(sq, pg, source);
    }
    {
      constexpr auto ms = Dialect::SQLServer;
      const std::string source = "exec @rc = app..refresh_list @qty = -2.5, @mask = 0x00F, "
                                 "@result = @v out with result sets none, recompile;";
      const auto parsed = compile(ms, source);
      require(parsed->ok() && parsed->model.front().transactionEffect == TransactionEffect::Dynamic &&
              parsed->model.front().sqlServerExecute->returnStatus &&
              dumpModel(*parsed).find("outputArgument") != std::string::npos,
              "EXEC result, named argument or output variable was erased");
      const auto rebuilt = good(ms, ms, source);
      require(rebuilt.sql.find("[app]..[refresh_list]") != std::string::npos &&
              rebuilt.sql.find("@qty = -2.5") != std::string::npos &&
              rebuilt.sql.find("@mask = 0x00F") != std::string::npos &&
              rebuilt.sql.find("@result = @v OUTPUT") != std::string::npos &&
              rebuilt.sql.find("WITH RECOMPILE, RESULT SETS NONE") != std::string::npos &&
              compile(ms, rebuilt.sql)->ok(), "EXEC did not preserve native argument and option semantics");
      const auto formatted = formatSql(ms, source);
      require(formatted.ok() && formatted.syntaxSupported && compile(ms, formatted.sql)->ok(),
              "formatter changed an EXEC or binary literal into invalid tokens");
      bad(ms, pg, source);
      bad(ms, my, "SELECT @@SPID;");
    }
    {
      const std::string named = "select app.format_value(\"Input Value\"=>1, uppercase:=true);";
      const auto formatted = formatSql(pg, named);
      require(formatted.ok() && formatted.syntaxSupported && compile(pg, formatted.sql)->ok(),
              "named associations became invalid after formatting");
      const auto original = compile(pg, named);
      require(original->ok() && dumpModel(*original).find("namedArgument") != std::string::npos,
              "named association was erased from the unified model");
      const auto emitted = good(pg, pg, named);
      require(emitted.sql.find("\"Input Value\" => 1") != std::string::npos &&
              emitted.sql.find("\"uppercase\" := TRUE") != std::string::npos,
              "PostgreSQL named argument order or token spelling was lost");
      bad(pg, my, named);
      good(ora, ora, "CALL order_task(SECOND_ARG => 2, FIRST_ARG => 1);");
    }
    {
      const std::string sql = "select group_concat(distinct label order by id desc separator 0b1111100) from items";
      const auto formatted = formatSql(my, sql);
      require(formatted.ok() && formatted.syntaxSupported &&
              formatted.sql.find("ORDER BY id DESC SEPARATOR 0b1111100") != std::string::npos &&
              compile(my, formatted.sql)->ok(), "formatting split a binary separator or changed aggregate order");
      const auto native = good(my, my, sql);
      require(native.sql.find("ORDER BY `id` DESC SEPARATOR X'7C'") != std::string::npos &&
              compile(my, native.sql)->ok(), "GROUP_CONCAT ordering or binary separator was lost");
      bad(my, pg, sql);
      const auto ma = Dialect::MariaDB;
      const auto offsets = good(ma, ma, "SELECT GROUP_CONCAT(label ORDER BY id LIMIT ?, ?) FROM items");
      require(offsets.sql.find("LIMIT ?, ?") != std::string::npos, "MariaDB GROUP_CONCAT changed positional bind order");
      const auto ti = Dialect::TiDB;
      const auto grouping = good(ti, ti, "SELECT GROUP_CONCAT(label ORDER BY (2)) FROM items");
      require(grouping.sql.find("ORDER BY (2)") != std::string::npos && compile(ti, grouping.sql)->ok(),
              "TiDB GROUP_CONCAT turned a constant ORDER BY into an ordinal");
    }
    {
      const std::string source = "select listagg(distinct 'x', ';' on overflow truncate lower('XX') without count) "
          "within group(order by 1 asc nulls first, 2 desc) over(partition by 1) from dual;";
      const auto formatted = formatSql(ora, source);
      require(formatted.ok() && formatted.syntaxSupported &&
              formatted.sql.find("ON OVERFLOW TRUNCATE") != std::string::npos &&
              formatted.sql.find("WITHOUT COUNT") != std::string::npos,
              "Oracle LISTAGG overflow formatting lost contextual keywords");
      const auto generated = good(ora, ora, source);
      require(generated.sql.find("ON OVERFLOW TRUNCATE LOWER('XX') WITHOUT COUNT") != std::string::npos &&
              generated.sql.find("WITHIN GROUP (ORDER BY 1 ASC NULLS FIRST, 2 DESC)") != std::string::npos &&
              compile(ora, generated.sql)->ok(), "Oracle LISTAGG clauses were lost in regeneration");
      bad(ora, pg, source);
    }
    {
      const std::string hints = "select r.id from reports as r use key for order by(ix_date) "
                                "ignore index for join(primary) where id=4;";
      const auto formatted = formatSql(my, hints);
      require(formatted.ok() && formatted.syntaxSupported &&
              formatted.sql.find("USE KEY FOR ORDER BY (ix_date)") != std::string::npos &&
              formatted.sql.find("IGNORE INDEX FOR JOIN (PRIMARY)") != std::string::npos,
              "scoped index hints did not format inline");
      const auto native = good(my, my, hints);
      require(native.sql.find("USE INDEX FOR ORDER BY (`ix_date`)") != std::string::npos &&
              compile(my, native.sql)->syntaxValid, "MySQL hint was lost in the round trip");
      bad(my, pg, hints);
      const std::string update = "UPDATE events AS e INDEXED BY ix_parent SET parent=1 WHERE e.id=2;";
      const auto nativeUpdate = good(sq, sq, update);
      require(nativeUpdate.sql.find("AS \"e\" INDEXED BY \"ix_parent\"") != std::string::npos &&
              compile(sq, nativeUpdate.sql)->syntaxValid, "SQLite UPDATE hint was lost in the round trip");
      const auto nativeDelete = good(sq, sq, "DELETE FROM events AS e NOT INDEXED WHERE e.id=2;");
      require(nativeDelete.sql.find("AS \"e\" NOT INDEXED") != std::string::npos,
              "SQLite DELETE hint was lost in the round trip");
      const auto partitionInsert = good(my, my, "INSERT INTO events PARTITION (p0) (id) VALUES (1);");
      require(partitionInsert.sql.find("PARTITION (`p0`)") != std::string::npos,
              "DML target partition was lost in the round trip");
      bad(sq, pg, update);
      const auto nativeOcean = good(Dialect::OceanBase, Dialect::OceanBase,
                                    "DELETE FROM events USE INDEX (ix_parent) WHERE id=2;");
      require(nativeOcean.sql.find("USE INDEX (`ix_parent`)") != std::string::npos,
              "OceanBase DELETE hint was lost in the round trip");
      const std::string sqlServerSource = "select r.id from dbo.reports r with(updlock, index(ix_regular, 1)) where r.id=3;";
      const auto formattedSqlServer = formatSql(ms, sqlServerSource);
      require(formattedSqlServer.ok() && formattedSqlServer.syntaxSupported &&
              formattedSqlServer.sql.find("WITH (UPDLOCK, INDEX(") != std::string::npos,
              "SQL Server table hints formatted as other SQL clauses");
      const auto mssql = good(ms, ms, sqlServerSource);
      require(mssql.sql.find("AS [r] WITH (UPDLOCK, INDEX ([ix_regular], 1))") != std::string::npos &&
              compile(ms, mssql.sql)->ok(), "SQL Server index names and IDs were lost");
      bad(ms, pg, sqlServerSource);
      const std::string merge = "MERGE dbo.reports WITH (HOLDLOCK) AS r USING dbo.incoming i "
                                "ON r.id=i.id WHEN MATCHED THEN UPDATE SET r.id=i.id;";
      const auto mssqlMerge = good(ms, ms, merge);
      require(mssqlMerge.sql.find("WITH (HOLDLOCK) AS [r] USING") != std::string::npos &&
              compile(ms, mssqlMerge.sql)->ok(), "MERGE hint moved behind its target alias");
      const auto seek = good(ms, ms, "SELECT * FROM reports WITH (FORCESEEK (2 (id, region))); ");
      require(seek.sql.find("FORCESEEK (2 ([id], [region]))") != std::string::npos,
              "FORCESEEK ordered seek-column list was lost");
      MemoryCatalog sqlServerCatalog;
      sqlServerCatalog.tables.push_back({"app", "dbo", "reports", {{"id", ValueType::Integer},
          {"region", ValueType::Integer}, {"month", ValueType::Integer}, {"payload", ValueType::String}}});
      sqlServerCatalog.objects.push_back({CatalogObjectKind::Index,"app","dbo","ix_report","reports",{},
          {"region", "month", "id"}});
      const NameResolutionContext sqlServerScope{"app", "dbo", ms};
      const auto correct = compile(ms, "SELECT * FROM reports r WITH (FORCESEEK (ix_report (region, month)));",
                                   {}, &sqlServerCatalog, sqlServerScope);
      require(correct->ok(), "a leading prefix of the SQL Server index was rejected");
      const std::string wrong = "SELECT * FROM reports r WITH (FORCESEEK (ix_report (region, id)));";
      const auto skipped = compile(ms, wrong, {}, &sqlServerCatalog, sqlServerScope);
      require(!skipped->ok() && skipped->diagnostics.front().range.begin == wrong.find("id)"),
              "SQL Server skipped key was not diagnosed at the supplied column");
      const auto unknownIndex = compile(ms, "SELECT * FROM reports WITH (FORCESEEK (another_ix (id)));",
                                       {}, &sqlServerCatalog, sqlServerScope);
      require(unknownIndex->ok(), "missing positive index metadata became an existence error");
      const std::string recursive = "with recursive walk(id) as (select 1 union all select id+1 from walk where id<4) "
          "search breadth first by id set visit_order cycle id set repeated to 'yes' default 'no' using trail "
          "select visit_order, repeated, trail from walk order by visit_order;";
      const auto formattedCte = formatSql(pg, recursive);
      require(formattedCte.ok() && formattedCte.syntaxSupported && formattedCte.sql.find("SEARCH BREADTH FIRST BY") != std::string::npos &&
              formattedCte.sql.find("CYCLE id SET repeated TO 'yes' DEFAULT 'no' USING trail") != std::string::npos,
              "recursive traversal clauses did not format in their grammatical context");
      const auto nativeCte = good(pg, pg, recursive);
      const auto reparsedCte = compile(pg, nativeCte.sql);
      require(reparsedCte->ok(), "native SEARCH/CYCLE regeneration did not reparse");
      const auto &cte = reparsedCte->model.at(reparsedCte->model.roots.front()-1).ctes.front();
      require(cte.search && cte.cycle && cte.definition->columns.size() == 4 &&
              cte.definition->columns[1].sqlType->opaqueName == std::vector<std::string>{"pg_catalog","record"} &&
              cte.definition->columns[1].sqlType->arrayDimensions == 0 &&
              cte.definition->columns[2].sqlType->family == TypeFamily::VarCharacter &&
              cte.definition->columns[3].sqlType->arrayDimensions == 1,
              "recursive traversal lost its generated output types or field order");
      bad(pg, my, recursive);
      LanguageOptions pg13;
      pg13.postgresMajor = 13;
      const auto old = compile(pg, recursive, pg13);
      require(!old->ok() && old->diagnostics.front().code == DiagnosticCode::UnsupportedVersion,
              "PostgreSQL 13 accepted SEARCH/CYCLE locally");
    }
    {
      bad(my,pg,"SELECT 'item' LIKE 'i%' ESCAPE NULL;");
      bad(my,Dialect::MariaDB,"SELECT 'item' LIKE 'i%' ESCAPE NULL;");
      bad(pg,sq,"SELECT 'item' LIKE 'i%' ESCAPE '!';");
      bad(my,Dialect::MariaDB,"SELECT 'item' REGEXP '^ITEM';");
      bad(Dialect::MariaDB,my,"SELECT 'item' NOT REGEXP '^ITEM';");
      bad(Dialect::MariaDB,my,"SELECT JSON_ARRAYAGG(DISTINCT 17);");
      bad(Dialect::TiDB,my,"SELECT STD(DISTINCT 17);");
      bad(Dialect::MariaDB,my,"SELECT NTILE(1+1) OVER(ORDER BY ABS(17));");
      bad(Dialect::TiDB,my,"SELECT NTILE((1+1)) OVER(ORDER BY ABS(17));");
      bad(my,Dialect::MariaDB,"SELECT LAG(17,1,0) OVER(ORDER BY ABS(17));");
      for (const auto source:{my,Dialect::TiDB,Dialect::OceanBase})
        bad(source,Dialect::MariaDB,"DELETE FROM audit_items AS item WHERE item.item_id=17;");
      for (const auto source:{my,Dialect::MariaDB})
        for (const auto target:{my,Dialect::MariaDB,Dialect::TiDB,Dialect::OceanBase}) {
          const auto flags=good(source,target,"DELETE IGNORE QUICK LOW_PRIORITY QUICK FROM audit_items WHERE item_id=17;");
          require(compile(target,flags.sql)->ok(),"converted DELETE modifiers violate the target grammar");
          require(flags.sql.find(target==Dialect::OceanBase?"DELETE IGNORE LOW_PRIORITY QUICK ":"DELETE LOW_PRIORITY QUICK IGNORE ")==0,
                  "DELETE modifiers were not emitted in target order");
        }
      bad(sq,my,"SELECT NULL NOT IN ();");
      bad(sq,my,"SELECT 'item_17' GLOB 'item_*';");
      bad(sq,pg,"SELECT 'item_17' NOT GLOB 'item_*';");
      bad(ms,my,"SELECT JSON_OBJECT('item':17 ABSENT ON NULL);");
      bad(ms,pg,"SELECT JSON_ARRAY(17,NULL NULL ON NULL);");
      bad(ms,pg,"SELECT CONVERT(INT,17);");
      const auto definitionBatch=good(pg,ms,"CREATE VIEW audit_v AS SELECT 17 AS item_id;SELECT item_id FROM audit_v;");
      require(definitionBatch.sql.find("\nGO\n")!=std::string::npos,"SQL Server definition was emitted with a following query in the same batch");
      const auto precedingBatch=good(pg,ms,"SELECT 17;CREATE VIEW audit_v AS SELECT 23 AS item_id;");
      require(precedingBatch.sql.find("\nGO\n")!=std::string::npos,"SQL Server definition did not begin a fresh batch");
      bad(ms,pg,"SELECT TOP(1+1) 17;");
      bad(ms,my,"SELECT 17 ORDER BY 1 OFFSET @skip+1 ROWS FETCH NEXT @take+1 ROWS ONLY;");
      const auto assignedLabel=good(ms,pg,"SELECT field_label=17;");
      require(compile(pg,assignedLabel.sql)->ok(),"T-SQL assignment alias did not convert to a scalar projection label");
      bad(ms,my,"SELECT TRY_CAST('17' AS INT);");
      bad(ms,sq,"SELECT TRY_CONVERT(DATETIME,'2026-11-27',23);");
      bad(pg,my,"SELECT 17 LIMIT NULL;");
      bad(ora,pg,"SELECT 17 FROM dual FETCH FIRST NULL ROWS ONLY;");
      bad(ora,my,"SELECT 17 FROM dual OFFSET -1 ROWS;");
      bad(ora,pg,"SELECT 17 FROM dual FETCH NEXT 1.5 ROWS ONLY;");
      bad(ora,ms,"SELECT 17 FROM dual FETCH NEXT 1+1 ROWS ONLY;");
      bad(pg,ms,"SELECT 17 LIMIT 1+1;");
      bad(pg,ora,"SELECT 17 OFFSET NULL;");
      bad(sq,pg,"SELECT 17 LIMIT -1;");
      bad(sq,my,"SELECT 17 LIMIT 1+1;");
      require(compile(pg,good(pg,pg,"SELECT 17 LIMIT 1+1 OFFSET NULL;").sql)->ok(),
              "same-dialect pagination expressions did not reparse");
      require(compile(ms,good(ms,ms,"SELECT CONVERT(DECIMAL(12,3),17.25),TRY_CAST('17' AS INT);").sql)->ok(),
              "same-dialect SQL Server conversion lost its type/value order");
      const auto sameJson=good(ms,ms,"SELECT JSON_OBJECT('item':17 NULL ON NULL);");
      require(compile(ms,sameJson.sql)->ok(),"same-dialect JSON constructor lost its key/value syntax");
      bad(pg,sq,"SELECT;");
      bad(ora,my,"SELECT id FROM (SELECT 17 AS id FROM dual);");
      const auto inlineView=good(sq,ora,"SELECT id FROM (SELECT 17 AS id);");
      require(compile(ora,inlineView.sql)->ok(),"converted Oracle inline view did not reparse");
      const auto anonymousPg=good(sq,pg,"SELECT id FROM (SELECT 17 AS id);");
      require(compile(pg,anonymousPg.sql)->ok(),"converted PostgreSQL inline view required an unnecessary alias");
      bad(pg,my,"SELECT id FROM (SELECT 17 AS id);");
      bad(pg,ms,"SELECT id FROM (SELECT 17 AS id);");
      const auto escaped=compile(my,"SELECT 'item' LIKE 'i%' ESCAPE NULL;");
      require(escaped->ok(),"source escape query failed");
      const auto &query=escaped->model.front();
      const auto expression=generateExpression(escaped->model,query.id,query.projections.front().expression,pg);
      require(!expression.ok() && expression.sql.empty(),"expression emission bypassed the target escape policy");
    }
    {
      MemoryCatalog catalog;
      catalog.tables={
        {"app","dbo","items",{{"id",ValueType::Integer},{"title",ValueType::String}},true,true},
        {"app","dbo","audit_log",{{"item_id",ValueType::Integer},{"old_title",ValueType::String}},true,true}};
      auto notTable=catalog.tables.back();
      notTable.name="audit_view";
      notTable.kind=ObjectKind::View;
      catalog.tables.push_back(notTable);
      const NameResolutionContext context{"app","dbo",ms};
      const std::string both="UPDATE dbo.items SET title='again' "
                             "OUTPUT deleted.id,deleted.title INTO dbo.audit_log(item_id,old_title) "
                             "OUTPUT inserted.id AS changed;";
      const auto parsed=compile(ms,both,{},&catalog,context);
      require(parsed->ok(),"OUTPUT INTO with a separate result projection was rejected");
      const auto &q=parsed->model.front();
      require(q.outputInto && q.outputInto->table==std::vector<std::string>{"dbo","audit_log"} &&
              q.outputInto->columns==std::vector<std::string>{"item_id","old_title"} &&
              q.outputInto->projections.size()==2 && q.returning.size()==1 && q.returning.front().alias=="changed",
              "stored and returned OUTPUT projections were conflated");
      require(q.expressions.at(q.outputInto->projections.front().expression).binding.has_value() &&
              q.expressions.at(q.returning.front().expression).binding.has_value(),
              "OUTPUT pseudo-row references were lost in one of the lists");
      require(good(ms,ms,both).sql.find("INTO [dbo].[audit_log]")!=std::string::npos &&
              formatSql(ms,both).ok(),"stored OUTPUT did not survive generation and formatting");
      bad(ms,pg,both);
      require(good(ms,ms,"DELETE FROM dbo.items OUTPUT deleted.id INTO @audit (item_id);")
                  .sql.find("INTO @audit")!=std::string::npos,"OUTPUT table variable lost its spelling");
      require(good(ms,ms,"INSERT INTO dbo.items OUTPUT inserted.id INTO #audit (item_id) VALUES (1,'a');")
                  .sql.find("INTO [#audit]")!=std::string::npos,"OUTPUT temporary table lost its name");
      require(compile(ms,"DELETE FROM dbo.items OUTPUT deleted.* INTO dbo.audit_log(item_id,old_title)",{},&catalog,context)->ok(),
              "wildcard OUTPUT list could not be compiled");
      for (const auto *sql:{
              "UPDATE dbo.items SET title='x' OUTPUT inserted.id INTO dbo.audit_log(item_id,old_title)",
              "UPDATE dbo.items SET title='x' OUTPUT inserted.id INTO dbo.audit_log(missing_field)",
              "UPDATE dbo.items SET title='x' OUTPUT inserted.id,inserted.id INTO dbo.audit_log(item_id,item_id)",
              "UPDATE dbo.items SET title='x' OUTPUT inserted.id INTO dbo.missing_log(item_id)",
              "UPDATE dbo.items SET title='x' OUTPUT inserted.id INTO dbo.audit_view(item_id)",
              "UPDATE dbo.items SET title='x' OUTPUT (SELECT 1) INTO dbo.audit_log(item_id)"}) {
        const auto rejected=compile(ms,sql,{},&catalog,context);
        require(rejected->syntaxValid && !rejected->ok(),"invalid OUTPUT INTO target or projection was accepted");
      }
      auto stage=catalog.tables.front();
      stage.name="imported";
      stage.columns[1].nonNullKnown=true;
      catalog.tables.front().columns[0].nonNullKnown=true;
      catalog.tables.push_back(stage);
      const std::string merge="MERGE INTO dbo.items AS t USING dbo.imported AS s ON t.id=s.id "
                              "WHEN MATCHED THEN UPDATE SET t.title=s.title "
                              "WHEN NOT MATCHED THEN INSERT (id,title) VALUES (s.id,s.title) "
                              "WHEN NOT MATCHED BY SOURCE THEN DELETE ";
      const std::string actions=merge+"OUTPUT $ACTION AS operation,inserted.id AS updated_id,"
                                      "deleted.id AS previous_id,s.title AS source_title;";
      const auto merged=compile(ms,actions,{},&catalog,context);
      require(merged->ok(),"MERGE OUTPUT did not compile");
      const auto &shape=merged->model.front();
      const auto &action=shape.expressions.at(shape.returning.front().expression);
      const auto &type=merged->model.types.get(action.sqlType);
      require(action.kind==ExprKind::MergeAction && type.family==TypeFamily::VarCharacter &&
              type.length==10 && type.nationalCharacter==true && type.nullability==Nullability::NotNull,
              "SQL Server $action did not have the documented result type");
      for (std::size_t i=1;i<shape.returning.size();++i) {
        const auto &column=shape.expressions.at(shape.returning[i].expression);
        require(column.binding.has_value() && merged->model.types.get(column.sqlType).nullability==Nullability::Nullable,
                "MERGE OUTPUT row lost its binding or NULL extension");
      }
      require(good(ms,ms,actions).sql.find("OUTPUT $action AS [operation]")!=std::string::npos &&
              formatSql(ms,actions).ok(),"MERGE $action did not survive SQL generation");
      const auto storing=good(ms,ms,merge+"OUTPUT $action,deleted.id INTO @changes(action_name,item_id) "
                                          "OUTPUT inserted.id;");
      require(storing.sql.find("INTO @changes")!=std::string::npos,"MERGE sink did not survive SQL generation");
      bad(ms,pg,actions);
      require(!compile(ms,"SELECT $action")->ok(),"MERGE pseudo-column escaped into SELECT");
      require(!compile(ms,"UPDATE dbo.items SET title='x' OUTPUT $action;")->ok(),
              "MERGE pseudo-column was accepted in UPDATE");
      require(!compile(ms,merge+"OUTPUT $action")->syntaxValid,"MERGE lost its terminating semicolon requirement");
    }
    {
      const std::string mode="SELECT pg_catalog.mode(*) WITHIN GROUP (ORDER BY v DESC NULLS FIRST) "
                             "FILTER (WHERE v > 0) FROM (VALUES (1::smallint),(2::smallint)) s(v);";
      const auto compiled=compile(pg,mode);
      require(compiled->ok(),"typed PostgreSQL MODE query did not compile");
      const auto &query=compiled->model.front();
      const auto &filter=query.expressions.at(query.projections.front().expression);
      const auto &call=query.expressions.at(filter.operands.front());
      const auto &type=compiled->model.types.get(call.sqlType);
      require(call.withinGroup && call.withinGroup->descending && call.withinGroup->nulls=="FIRST" &&
              call.operands.size()==1 && type.family==TypeFamily::Integer && type.bits==16 &&
              type.nullability==Nullability::Nullable,"ordered aggregate lost direction or its input type");
      const auto normalized=good(pg,pg,mode);
      require(normalized.sql.find("mode() WITHIN GROUP")!=std::string::npos &&
              normalized.sql.find("DESC NULLS FIRST")!=std::string::npos,
              "normalized MODE did not preserve ordered aggregation");
      require(formatSql(pg,mode).ok(),"ordered aggregate formatting failed");
      bad(pg,my,mode);
      for (const auto *sql:{"SELECT mode(1)",
                            "SELECT mode() WITHIN GROUP (ORDER BY NULL)",
                            "SELECT mode() WITHIN GROUP (ORDER BY 'a')",
                            "SELECT mode() WITHIN GROUP (ORDER BY 1) OVER ()",
                            "SELECT mode(1) WITHIN GROUP (ORDER BY 2)",
                            "SELECT mode() WITHIN GROUP (ORDER BY 1,2)",
                            "SELECT 1 WHERE mode() WITHIN GROUP (ORDER BY 1)=1",
                            "SELECT DISTINCT mode() WITHIN GROUP (ORDER BY 1 ASC) "
                            "ORDER BY mode() WITHIN GROUP (ORDER BY 1 DESC)"})
        require(!compile(pg,sql)->ok(),"invalid PostgreSQL ordered aggregate accepted");
      require(compile(pg,"SELECT mode() WITHIN GROUP (ORDER BY NULL::integer)")->ok(),
              "typed NULL in an ordered aggregate was rejected");
    }
    {
      const std::string sql="SELECT percentile_disc(0.5) WITHIN GROUP (ORDER BY v DESC), "
                            "percentile_disc(ARRAY[0,1,NULL]) WITHIN GROUP (ORDER BY v), "
                            "percentile_cont($1) WITHIN GROUP (ORDER BY v), "
                            "percentile_cont(0.5) WITHIN GROUP (ORDER BY INTERVAL '1 day') "
                            "FROM (VALUES (1::smallint),(7::smallint)) s(v)";
      auto parsed=compile(pg,sql);
      require(parsed->ok(),"typed percentile query did not compile");
      const auto &query=parsed->model.front();
      const auto typeAt=[&](std::size_t n) {
        return parsed->model.types.get(query.expressions.at(query.projections[n].expression).sqlType);
      };
      require(typeAt(0).family==TypeFamily::Integer && typeAt(0).bits==16 && !typeAt(0).arrayDimensions &&
              typeAt(1).family==TypeFamily::Integer && typeAt(1).bits==16 && typeAt(1).arrayDimensions==1 &&
              typeAt(2).family==TypeFamily::Floating && typeAt(2).bits==64 &&
              typeAt(3).family==TypeFamily::Interval,"percentile overloads did not retain result types");
      const auto &continuous=query.expressions.at(query.projections[2].expression);
      const auto &fraction=parsed->model.types.get(query.expressions.at(continuous.operands.front()).sqlType);
      require(fraction.family==TypeFamily::Floating && fraction.bits==64,"percentile bind parameter did not infer double precision");
      require(good(pg,pg,sql).sql.find("percentile_disc(0.5) WITHIN GROUP")!=std::string::npos,
              "percentile regeneration lost its direct argument");
      require(formatSql(pg,sql).ok(),"percentile query did not format");
      bad(pg,my,sql);
      for (const auto *invalid:{
              "SELECT percentile_disc(0.5)",
              "SELECT percentile_disc() WITHIN GROUP (ORDER BY 1)",
              "SELECT percentile_disc(0.5::text) WITHIN GROUP (ORDER BY 1)",
              "SELECT percentile_disc(ARRAY[1]) WITHIN GROUP (ORDER BY ARRAY[4])",
              "SELECT percentile_cont(0.5) WITHIN GROUP (ORDER BY TRUE)",
              "SELECT percentile_disc(v) WITHIN GROUP (ORDER BY v) FROM (VALUES (1),(2)) d(v)",
              "SELECT percentile_disc(v) WITHIN GROUP (ORDER BY v) FILTER(WHERE TRUE) FROM (VALUES (1),(2)) d(v)"})
        require(!compile(pg,invalid)->ok(),"invalid percentile query was accepted");
      require(compile(pg,"SELECT percentile_disc(g) WITHIN GROUP (ORDER BY v) "
                         "FROM (VALUES (0.5,1),(0.5,2)) s(g,v) GROUP BY g")->ok(),
              "grouped PostgreSQL percentile fraction was rejected");
    }
    {
      const auto maria=Dialect::MariaDB, tidb=Dialect::TiDB;
      const std::string guarded="ALTER TABLE owned_alter ADD COLUMN IF NOT EXISTS note INTEGER, "
                                "DROP COLUMN IF EXISTS absent;";
      for (auto dialect:{pg,maria,tidb}) {
        const auto parsed=compile(dialect,guarded);
        require(parsed->ok(),"guarded ALTER table did not compile");
        const auto &actions=parsed->model.front().ddl->actions;
        require(actions.size()==2 && actions[0].ifNotExists && actions[1].ifExists,
                "ALTER column guards did not reach the SQL model");
        const auto normalized=good(dialect,dialect,guarded);
        require(normalized.sql.find("ADD COLUMN IF NOT EXISTS")!=std::string::npos &&
                normalized.sql.find("DROP COLUMN IF EXISTS")!=std::string::npos,
                "ALTER column guards were removed during generation");
        require(formatSql(dialect,guarded).ok(),"formatting failed on ALTER column guards");
        bad(dialect,my,guarded);
      }
      require(!compile(my,guarded)->syntaxValid,"MySQL claimed MariaDB's ALTER guard");
      require(!compile(pg,"ALTER TABLE t ADD IF NOT EXISTS CONSTRAINT c CHECK (1=1)")->syntaxValid,
              "column guard was accepted on a constraint");
      require(good(pg,pg,"ALTER TABLE t RENAME previous_name TO next_name").sql.find("RENAME COLUMN")!=std::string::npos,
              "optional PostgreSQL COLUMN did not resolve to a column rename");
      require(good(pg,pg,"ALTER TABLE t ALTER previous_name SET DATA TYPE BIGINT USING previous_name::BIGINT")
                  .sql.find("TYPE BIGINT USING")!=std::string::npos,
              "PostgreSQL SET DATA TYPE did not preserve its USING expression");
      const MemoryCatalog empty;
      const NameResolutionContext context{"app","public",pg};
      require(compile(pg,"ALTER TABLE IF EXISTS missing ADD id INTEGER",{},&empty,context)->ok(),
              "known missing ALTER target should honor IF EXISTS");
      require(!compile(pg,"ALTER TABLE missing ADD id INTEGER",{},&empty,context)->ok(),
              "unknown unguarded ALTER target was accepted");
      require(good(maria,maria,"ALTER TABLE IF EXISTS missing ADD COLUMN id INTEGER")
                  .sql.find("ALTER TABLE IF EXISTS")!=std::string::npos,
              "MariaDB table guard was lost");
    }
    {
      const auto source="select array[1, null, 2147483648] as nums, array[]::integer[] as no_values, "
                        "array[1,true]::text[] as converted, array[null] as untyped";
      const auto compiled=compile(pg,source);
      require(compiled->ok(),"PostgreSQL array constructors failed to bind");
      const auto &query=compiled->model.front();
      const auto typeOf=[&](std::size_t projection) {
        return compiled->model.types.get(query.expressions.at(query.projections.at(projection).expression).sqlType);
      };
      require(typeOf(0).family==TypeFamily::Integer && typeOf(0).arrayDimensions==1 && typeOf(0).bits==64,
              "PostgreSQL common array element type was lost");
      require(typeOf(1).arrayDimensions==1 && typeOf(1).bits==32 &&
              typeOf(2).arrayDimensions==1 && typeOf(2).family==TypeFamily::VarCharacter && typeOf(2).flavor=="TEXT",
              "explicit PostgreSQL array cast did not determine element type");
      require(typeOf(3).arrayDimensions==1 && typeOf(3).family==TypeFamily::VarCharacter && typeOf(3).flavor=="TEXT",
              "all-NULL PostgreSQL array did not default to text");
      require(good(pg,pg,source).sql.find("ARRAY[1, NULL, 2147483648]")!=std::string::npos,
              "array SQL generation lost a typed constructor");
      require(formatSql(pg,source).ok(),"array formatting failed");
      require(!compile(pg,"SELECT ARRAY[]")->ok(),"untyped empty array was accepted");
      require(!compile(pg,"SELECT ARRAY[1,TRUE]")->ok(),"incompatible array elements were accepted");
      bad(pg,my,source);
      const std::string matrix="SELECT ARRAY[[1,2],[3,4]] AS grid, "
                               "ARRAY[[],[]]::integer[] AS empty_grid, "
                               "ARRAY[[1,TRUE],['a','b']]::text[] AS converted_grid";
      const auto normalized=good(pg,pg,matrix);
      require(normalized.sql.find("ARRAY[[1, 2], [3, 4]]")!=std::string::npos,
              "nested bracket array spelling lost its element structure");
      require(formatSql(pg,normalized.sql).ok(),"nested array formatting failed");
      const auto dimensions=compile(pg,"SELECT ARRAY[[1,2],[3,4]] AS grid, ARRAY[5,6] AS row_values");
      require(dimensions->ok(),"typed rectangular arrays did not parse");
      const auto &fields=dimensions->model.front();
      require(fields.expressions.at(fields.projections[0].expression).sqlType==
              fields.expressions.at(fields.projections[1].expression).sqlType,
              "PostgreSQL value dimensions were encoded as distinct array SQL types");
      require(!compile(pg,"SELECT ARRAY[[1],[2,3]] AS ragged")->ok(),"ragged bracket array was accepted");
      require(!compile(pg,"SELECT ARRAY[ARRAY[1],NULL::integer[]]")->ok(),"nonempty array and NULL array were treated as rectangular");
      require(!compile(pg,"SELECT ARRAY[ARRAY[1],2]::integer[]")->ok(),"mixed nested and scalar elements were accepted");
      require(!compile(pg,"SELECT ARRAY[[[[[[[1]]]]]]]")->ok(),"an oversized PostgreSQL array rank was accepted");
      const auto fromQuery="SELECT ARRAY(SELECT n FROM (VALUES (1),(2)) AS v(n) ORDER BY n DESC), "
                           "ARRAY(VALUES (1),(2)) AS by_values";
      const auto collected=compile(pg,fromQuery);
      require(collected->ok(),"ARRAY query syntax or type inference failed");
      const auto &result=collected->model.front();
      for (const auto &projection:result.projections) {
        const auto &expression=result.expressions.at(projection.expression);
        const auto &type=collected->model.types.get(expression.sqlType);
        require(expression.query && type.family==TypeFamily::Integer && type.bits==32 && type.arrayDimensions==1,
                "ARRAY query did not retain its typed input query");
      }
      require(good(pg,pg,fromQuery).sql.find("ARRAY(SELECT")!=std::string::npos,"ARRAY query SQL was lost");
      require(compile(pg,"SELECT q.\"array\" FROM (SELECT ARRAY(SELECT 1)) q")->ok(),"ARRAY query output name was lost");
      const auto multiple=compile(pg,"SELECT ARRAY(SELECT 1,2)");
      require(multiple->syntaxValid && !multiple->ok(),"ARRAY query accepted multiple columns");
      require(!compile(pg,"SELECT ARRAY(1)")->ok(),"ARRAY query accepted a scalar expression");
      const auto access="SELECT (ARRAY[[1,2],[3,4]])[2][1] AS cell, "
                        "(ARRAY[[1,2],[3,4]])[ : 2 ][1:] AS slice, "
                        "('{\"a\": [4,5]}'::jsonb)['a'][-1] AS item";
      const auto indexed=compile(pg,access);
      require(indexed->ok(),"PostgreSQL array or JSONB subscript was rejected");
      const auto &indexedQuery=indexed->model.front();
      const auto indexedType=[&](std::size_t n) {
        return indexed->model.types.get(indexedQuery.expressions.at(indexedQuery.projections[n].expression).sqlType);
      };
      require(indexedType(0).family==TypeFamily::Integer && !indexedType(0).arrayDimensions &&
              indexedType(0).nullability==Nullability::Nullable && indexedType(1).arrayDimensions==1 &&
              indexedType(2).opaqueName==std::vector<std::string>{"jsonb"},"subscript result type was not preserved");
      require(good(pg,pg,access).sql.find("[:2][1:]")!=std::string::npos,"array slice bounds were changed in normalized SQL");
      const auto formatted=formatSql(pg,access);
      require(formatted.ok() && formatted.sql.find("[:2][1:]")!=std::string::npos,"array slice formatting lost bound spacing");
      require(compile(pg,"SELECT s.a FROM (SELECT a[1] FROM (VALUES (ARRAY[1])) v(a)) s")->ok(),
              "subscript on a column changed the derived output name");
      const auto wronglyTyped=compile(pg,"SELECT (ARRAY[1,2])[TRUE]");
      require(wronglyTyped->syntaxValid && !wronglyTyped->ok(),"boolean subscript was accepted");
      require(!compile(pg,"SELECT (ARRAY[1,2])[]")->ok(),"empty subscript was accepted");
      require(!compile(pg,"SELECT ARRAY[1,2][1]")->ok(),"unparenthesized array literal subscript was accepted");
      require(!compile(pg,"SELECT ('{}'::jsonb)[:1]")->ok(),"JSONB slice was accepted");
      require(!compile(pg,"SELECT ('{}'::jsonb)[1::bigint]")->ok(),"JSONB bigint subscript was accepted");
      bad(pg,my,access);
      const auto comparisons="SELECT 2 = ANY(ARRAY[1,2,NULL]) AS any_hit, "
                             "5 >= ALL(ARRAY[1,2]) AS all_hit, "
                             "2 < SOME(ARRAY(SELECT x FROM (VALUES (1),(3)) s(x))) AS from_query, "
                             "2 = ANY(SELECT x FROM (VALUES (1),(2)) s(x)) AS query_any";
      const auto compared=compile(pg,comparisons);
      require(compared->ok(),"PostgreSQL array comparisons failed to parse or bind");
      const auto &quantified=compared->model.front();
      const auto &array=quantified.expressions.at(quantified.projections.front().expression);
      const auto &subquery=quantified.expressions.at(quantified.projections.back().expression);
      require(!array.query && array.operands.size()==2 && subquery.query && subquery.operands.size()==1,
              "array and subquery comparisons lost their distinct shapes");
      require(good(pg,pg,comparisons).sql.find("ANY (ARRAY[1, 2, NULL])")!=std::string::npos,
              "same-dialect generation lost array comparison");
      require(formatSql(pg,comparisons).ok(),"array comparison formatting failed");
      require(!compile(pg,"SELECT 2 = ANY(1)")->ok(),"ordinary scalar right operand accepted");
      require(!compile(pg,"SELECT 2 = ANY(ARRAY['x'])")->ok(),"incompatible array operand accepted");
      bad(pg,my,comparisons);
    }
    {
      const auto partial="UPDATE source SET values_array[1] = values_array[2], "
                         "values_array[2:3] = ARRAY[7,8], payload['name'] = '3' WHERE id=1";
      const auto compiled=compile(pg,partial);
      require(compiled->ok(),"partial PostgreSQL subscript assignment did not parse");
      const auto &query=compiled->model.front();
      for (const auto &assignment:query.assignments)
        require(query.expressions.at(assignment.targets.front()).kind==ExprKind::Subscript,
                "partial UPDATE lost its full destination path");
      const auto emitted=good(pg,pg,partial);
      require(emitted.sql.find("[2:3]")!=std::string::npos &&
              emitted.sql.find("['name']")!=std::string::npos,"partial SET SQL lost paths or slice boundaries");
      require(formatSql(pg,partial).ok(),"partial SET formatting failed");
      require(!compile(pg,"UPDATE source SET values_array[1]=DEFAULT")->ok(),"partial assignment accepted DEFAULT");
      require(!compile(pg,"UPDATE source SET values_array[1]::int[]=ARRAY[1]")->ok(),"partial target accepted a cast");
      require(!compile(pg,"UPDATE source SET values_array=ARRAY[1],values_array[1]=3")->ok(),
              "whole and partial writes to the same column were accepted");
      require(compile(pg,"UPDATE source SET values_array[1]=3,values_array[1]=4")->ok(),
              "valid repeated partial writes were rejected");
      bad(pg,my,partial);
    }
    {
      const auto series="SELECT g.v,g.n FROM generate_series(1,3,1::bigint) WITH ORDINALITY AS g(v,n)";
      const auto compiled=compile(pg,series);
      require(compiled->ok(),"PostgreSQL series source failed to bind");
      const auto &query=compiled->model.front();
      require(query.tables.front().postgresFunction==PostgresRowFunction::GenerateSeries &&
              query.tables.front().ordinalityColumn=="n","PostgreSQL series source lost its row shape");
      for (const auto &field:query.projections)
        require(compiled->model.types.get(query.expressions.at(field.expression).sqlType).bits==64,
                "PostgreSQL series did not bind bigint values and ordinality");
      require(good(pg,pg,series).sql.find("WITH ORDINALITY")!=std::string::npos,"series SQL lost WITH ORDINALITY");
      require(formatSql(pg,series).ok(),"series formatting failed");
      require(compile(pg,"SELECT n FROM generate_series(1.1,4,1.3) s(n)")->ok(),"decimal server series was rejected");
      require(compile(pg,"SELECT n FROM generate_series(TIMESTAMP '2020-01-01',TIMESTAMP '2020-01-03',"
                         "INTERVAL '1 day') s(n)")->ok(),"timestamp server series was rejected");
      require(!compile(pg,"SELECT n FROM generate_series(1) s(n)")->ok(),"series accepted one argument");
      bad(pg,my,series);
    }
    {
      constexpr auto mssql = Dialect::SQLServer;
      const auto output = [&](const std::string &source) {
        const auto compilation = compile(mssql, source);
        require(compilation->ok(), ("valid SQL Server series failed: " + source).c_str());
        const auto &query = compilation->model.at(compilation->model.roots.back() - 1);
        return *query.tables.front().definition->columns.front().sqlType;
      };
      require(output("SELECT value FROM GENERATE_SERIES(-2147483648,-2147483647,1);").bits == 32 &&
                  output("SELECT value FROM GENERATE_SERIES(NULL,CAST(3 AS BIGINT),NULL);").bits == 64 &&
                  output("DECLARE @first BIGINT = 1; SELECT value FROM GENERATE_SERIES(@first,CAST(3 AS BIGINT));").bits == 64,
              "SQL Server series lost the integer argument type or batch variable type");
      const auto decimal = output("SELECT value FROM GENERATE_SERIES(CAST(1.1 AS DECIMAL(4,1)),"
                                  "CAST(1.3 AS DECIMAL(4,2)),CAST(0.1 AS DECIMAL(4,1)));");
      require(decimal.precision == 5 && decimal.scale == 2, "SQL Server series lost its combined decimal precision");
      for (const auto *arguments : {"CAST(1 AS BIGINT),2", "1,2,CAST(1 AS SMALLINT)", "1e0,3e0,1e0",
                                    "CAST(1 AS BIT),CAST(1 AS BIT)", "'1','3'", "1,3,0",
                                    "1.1,3.0,CAST(0.1 AS DECIMAL(2,1))",
                                    "CAST(1 AS DECIMAL(38,20)),CAST(3 AS DECIMAL(38,2))"})
        require(!compile(mssql, std::string("SELECT * FROM GENERATE_SERIES(") + arguments + ");")->ok(),
                (std::string("invalid SQL Server series argument was accepted: ") + arguments).c_str());
      LanguageOptions older;
      older.sqlServerMajor = 15;
      const std::string series = "SELECT value FROM GENERATE_SERIES(1,3);";
      require(!compile(mssql, series, older)->ok(), "SQL Server 2019 accepted GENERATE_SERIES");
      older.sqlServerMajor = 16;
      older.sqlServerCompatibilityLevel = 150;
      require(!compile(mssql, series, older)->ok(), "compatibility level 150 accepted GENERATE_SERIES");
      ConversionOptions conversion;
      conversion.targetLanguage = older;
      const auto converted = convertSql(mssql, mssql, series, conversion);
      require(!converted.ok(), "SQL Server target accepted a series unavailable in its compatibility level");
      older.sqlServerCompatibilityLevel = 160;
      require(compile(mssql, series, older)->ok(), "SQL Server 2022 failed to bind GENERATE_SERIES");
    }
    {
      constexpr auto mssql = Dialect::SQLServer;
      const auto ascending = good(pg, mssql,
          "SELECT g.v FROM pg_catalog.generate_series(1,5,2) AS g(v) ORDER BY g.v NULLS LAST;");
      require(ascending.sql.find("[value] AS [v]") != std::string::npos &&
                  ascending.sql.find("CAST(2 AS INT)") != std::string::npos &&
                  ascending.sql.find("NULLS LAST") == std::string::npos,
              "PostgreSQL series lost its projected field or integer step in SQL Server");
      const auto empty = good(pg, mssql, "SELECT * FROM generate_series(5,1) ORDER BY 1;");
      require(empty.sql.find("CAST(1 AS INT))") != std::string::npos &&
                  empty.sql.find("[value] AS [generate_series]") != std::string::npos,
              "PostgreSQL default step or implicit series field changed");
      const auto descending = good(mssql, pg, "SELECT g.value FROM GENERATE_SERIES(4,1) AS g ORDER BY g.value;");
      require(descending.sql.find("CAST(-1 AS INT)") != std::string::npos &&
                  descending.sql.find("AS \"g\"(\"value\")") != std::string::npos &&
                  std::any_of(descending.changes.begin(), descending.changes.end(), [](const auto &change) {
                    return change.kind == ConversionChangeKind::IntegerSeries;
                  }),
              "SQL Server descending default step or column binding changed");
      const auto big = good(pg, mssql, "SELECT v FROM generate_series(NULL::bigint,9223372036854775807::bigint,2) AS g(v);");
      require(big.sql.find("CAST(NULL AS BIGINT)") != std::string::npos &&
                  big.sql.find("CAST(2 AS BIGINT)") != std::string::npos, "bigint series lost typed NULL or widened step");
      for (const auto *source : {"SELECT * FROM generate_series(1,3) WITH ORDINALITY;",
                                 "SELECT g FROM generate_series(1,3) AS g(v);",
                                 "SELECT * FROM generate_series(1.1,3.0,0.5);",
                                 "SELECT * FROM generate_series(1,3,0);",
                                 "SELECT * FROM generate_series(1,$1::integer);"})
        bad(pg, mssql, source);
      bad(mssql, pg, "SELECT value FROM GENERATE_SERIES(CAST(1 AS SMALLINT),CAST(3 AS SMALLINT));");
      ConversionOptions older;
      older.targetLanguage.emplace().sqlServerCompatibilityLevel = 150;
      const auto incompatible = convertSql(pg, mssql, "SELECT * FROM generate_series(1,3);", older);
      require(!incompatible.ok() && incompatible.diagnostics.front().code == DiagnosticCode::UnsupportedVersion,
              "cross-dialect series accepted a legacy SQL Server target");
    }
    for (const auto dialect : {my,Dialect::MariaDB}) {
      const std::string definition="create aggregate function if not exists `sum_udf` returns int soname 'demo''lib.so';";
      const auto parsed=compile(dialect,definition);
      require(parsed->ok() && parsed->model.front().ddl && parsed->model.front().ddl->mysqlLoadableFunction,
              "loadable function was not lowered to DDL");
      const auto &function=*parsed->model.front().ddl->mysqlLoadableFunction;
      require(function.result==MySqlLoadableResult::Integer && function.aggregate && function.library=="demo'lib.so",
              "loadable function metadata did not preserve its SQL values");
      const auto canonical=good(dialect,dialect,definition+" SELECT 1;");
      require(canonical.sql.find("CREATE AGGREGATE FUNCTION IF NOT EXISTS")!=std::string::npos &&
              canonical.sql.find("RETURNS INTEGER SONAME 'demo''lib.so'")!=std::string::npos,
              "same-dialect UDF SQL lost its attributes");
      const auto checked=checkSqlScript(dialect,definition+" SELECT 1;");
      require(checked.ok() && checked.statements==2 && checked.routines==0,
              "loadable function consumed a routine body or following statement");
      const auto formatted=formatSql(dialect,definition);
      require(formatted.ok() && compile(dialect,formatted.sql)->ok(),"loadable function formatting broke syntax");
      bad(dialect,pg,definition);
      require(!compile(dialect,"CREATE FUNCTION f RETURNS BIGINT SONAME 'example.so';")->ok(),"wrong UDF result was accepted");
      require(!compile(dialect,"CREATE FUNCTION f RETURNS INTEGER SONAME example;")->ok(),"SONAME accepted an identifier");
    }
    good(Dialect::MariaDB,Dialect::MariaDB,"CREATE OR REPLACE FUNCTION native_f RETURNS REAL SONAME 'example.so';");
    bad(my,my,"CREATE OR REPLACE FUNCTION native_f RETURNS REAL SONAME 'example.so';");
    {
      const std::string definition = "CREATE OR REPLACE ALGORITHM=MERGE DEFINER='reader'@'localhost' "
          "SQL SECURITY INVOKER VIEW v (k) AS SELECT id FROM source_table WITH LOCAL CHECK OPTION;";
      for (const auto dialect : {my,Dialect::MariaDB}) {
        auto parsed = compile(dialect,definition);
        require(parsed->ok(), "CREATE VIEW options did not parse");
        const auto &header = *parsed->model.front().ddl->mysqlViewOptions;
        require(header.algorithm == MySqlViewAlgorithm::Merge && header.security == MySqlViewSecurity::Invoker &&
                header.definer && header.definer->user == "reader" && header.definer->host == "localhost",
                "VIEW options were lost while lowering to SQL IR");
        const auto generated = good(dialect,dialect,definition);
        require(generated.sql.find("ALGORITHM = MERGE") != std::string::npos &&
                generated.sql.find("DEFINER = 'reader'@'localhost'") != std::string::npos &&
                generated.sql.find("SQL SECURITY INVOKER") != std::string::npos,
                "same-dialect generation dropped a view property");
        bad(dialect,pg,definition);
      }
      require(good(my,my,"CREATE DEFINER=CURRENT_USER() VIEW v AS SELECT 1 AS n;").sql.find("CURRENT_USER")
                != std::string::npos, "CURRENT_USER definer not preserved");
      bad(my,my,"CREATE ALGORITHM=MERGE TABLE v(id INT);");
      bad(my,my,"CREATE ALGORITHM=MERGE ALGORITHM=TEMPTABLE VIEW v AS SELECT 1 AS n;");
      bad(my,my,"CREATE SQL SECURITY PUBLIC VIEW v AS SELECT 1 AS n;");
    }
    {
      const std::string withComment=R"(CREATE PROCEDURE p() LANGUAGE SQL COMMENT 'it''s \\ a comment' SELECT 1;)";
      for (auto dialect:{my,Dialect::MariaDB}) {
        const auto output=good(dialect,dialect,withComment);
        require(output.sql.find("LANGUAGE SQL")!=std::string::npos &&
                output.sql.find(R"(COMMENT 'it''s \\ a comment')")!=std::string::npos,
                "routine generation lost a characteristic");
        const auto roundtrip=compileRoutine(dialect,output.sql);
        require(roundtrip.ok() && roundtrip.ast.explicitLanguageSql &&
                roundtrip.ast.comment==R"(it's \ a comment)",
                "routine comment was not preserved");
        bad(dialect,pg,withComment);
      }
      const std::string guarded="CREATE PROCEDURE IF NOT EXISTS p(a INT) SELECT 1;";
      for (auto dialect:{my,Dialect::MariaDB}) {
        const auto result=good(dialect,dialect,guarded);
        require(result.sql.find("IF NOT EXISTS")!=std::string::npos,"routine guard was lost");
        require(compileRoutine(dialect,result.sql).ast.ifNotExists,"routine guard was not preserved in the model");
        bad(dialect,pg,guarded);
      }
      bad(my,my,"CREATE OR REPLACE PROCEDURE IF NOT EXISTS p() SELECT 1;");
      const auto protectedSignature=checkSqlScript(my,
          "CREATE PROCEDURE p(a INT) SELECT 1; "
          "CREATE PROCEDURE IF NOT EXISTS p() SELECT 2; CALL p(1);");
      require(protectedSignature.diagnostics.empty(),"IF NOT EXISTS replaced a known routine signature");
      bad(my,my,"CREATE PROCEDURE p() COMMENT nil SELECT 1;");
      bad(my,my,"CREATE PROCEDURE p() LANGUAGE C SELECT 1;");
    }
    {
      ConversionOptions dm;
      dm.language.extension = SqlExtension::Dameng;
      dm.language.nativeProductVersion = parseEngineVersion("8.1.3.162");
      dm.targetLanguage = dm.language;
      const std::string ddl = "CREATE OR REPLACE FUNCTION IF NOT EXISTS stock_balance WITH ENCRYPTION "
          "(p IN INT) RETURN INT AS DECLARE delta INT := 3; "
          "BEGIN p := p + delta; RETURN p; END;";
      const auto local = compileRoutine(Dialect::Oracle, ddl, dm.language);
      require(local.ok() && local.ast.damengEncryption && local.model.syntax.damengEncryption &&
                  local.ast.ifNotExists, "Dameng declaration attributes did not survive lowering");
      const auto converted = convertSql(Dialect::Oracle, Dialect::Oracle, ddl, dm);
      require(converted.ok() && converted.targetValidated && converted.sql.find(" WITH ENCRYPTION ") != std::string::npos,
              "Dameng native routine emission lost WITH ENCRYPTION");
      const auto formatted = formatSql(Dialect::Oracle, ddl, {}, {dm.language});
      require(formatted.ok() && formatted.syntaxSupported &&
                  compileRoutine(Dialect::Oracle, formatted.sql, dm.language).ok(),
              "Dameng routine formatting changed the declaration");
      const std::string calculate = "CREATE FUNCTION stock_calc FOR CALCULATE (p INT) RETURN INT "
                                    "AS BEGIN RETURN ABS(p) + 2; END;";
      const auto calculation = convertSql(Dialect::Oracle, Dialect::Oracle, calculate, dm);
      require(calculation.ok() && calculation.targetValidated && calculation.sql.find(" FOR CALCULATE ") != std::string::npos,
              "Dameng calculation function metadata was not preserved by native generation");
      const auto ordinaryCall = checkSqlScript(Dialect::Oracle,
          "CREATE FUNCTION stock_normal(p INT) RETURN INT AS BEGIN RETURN p; END;\n/\n"
          "CREATE FUNCTION stock_calc FOR CALCULATE RETURN INT AS "
          "BEGIN RETURN stock_normal(1); END;\n/\n", dm.language);
      require(!ordinaryCall.ok() && std::any_of(ordinaryCall.diagnostics.begin(), ordinaryCall.diagnostics.end(),
              [](const auto &diagnostic) { return diagnostic.message.find("system or calculation functions") != std::string::npos; }),
              "Dameng calculation accepted a known ordinary DMSQL function");
      const auto outputRows = convertSql(Dialect::Oracle, Dialect::Oracle,
          "CREATE PROCEDURE stock_list(p INT) AS BEGIN SELECT p FROM DUAL; END;", dm);
      require(outputRows.ok() && outputRows.targetValidated && outputRows.sql.find("SELECT") != std::string::npos,
              "Dameng procedure lost its result-producing SELECT");
      const std::string trigger = "CREATE OR REPLACE TRIGGER stock_guard WITH ENCRYPTION "
          "BEFORE UPDATE OF amount ON stock "
          "REFERENCING OLD AS previous_row NEW AS proposed FOR EACH ROW WHEN (:proposed.amount < 0) "
          "DECLARE delta INT := 1; BEGIN :proposed.amount := :previous_row.amount + delta; END;";
      const auto compiledTrigger = compileRoutine(Dialect::Oracle, trigger, dm.language);
      require(compiledTrigger.ok() && compiledTrigger.ast.damengTrigger &&
                  compiledTrigger.model.syntax.damengTrigger->condition &&
                  compiledTrigger.ast.symbols.at(compiledTrigger.ast.damengTrigger->oldRow).constant &&
                  !compiledTrigger.ast.symbols.at(compiledTrigger.ast.damengTrigger->newRow).constant,
              "Dameng trigger did not lower its WHEN or row bindings");
      const auto emittedTrigger = convertSql(Dialect::Oracle, Dialect::Oracle, trigger, dm);
      require(emittedTrigger.ok() && emittedTrigger.targetValidated &&
                  emittedTrigger.sql.find(":PROPOSED.\"AMOUNT\"") != std::string::npos &&
                  emittedTrigger.sql.find(":PREVIOUS_ROW.\"AMOUNT\"") != std::string::npos &&
                  emittedTrigger.modelJson.find("\"kind\":\"trigger\"") != std::string::npos,
              "Dameng trigger lost its row references during native SQL emission");
      const auto formattedTrigger = formatSql(Dialect::Oracle, trigger, {}, {dm.language});
      require(formattedTrigger.ok() && formattedTrigger.syntaxSupported &&
                  compileRoutine(Dialect::Oracle, formattedTrigger.sql, dm.language).ok(),
              "Dameng trigger formatting changed its syntax");
      dm.targetLanguage = LanguageOptions{};
      require(!convertSql(Dialect::Oracle, Dialect::Oracle, ddl, dm).ok(),
              "Dameng routine encryption escaped to a target without the feature");
      require(!convertSql(Dialect::Oracle, Dialect::Oracle, trigger, dm).ok(),
              "Dameng trigger escaped to a target with different row semantics");
    }
    {
      const auto tidb = Dialect::TiDB, ob = Dialect::OceanBase;
      LanguageOptions oracleMode;
      oracleMode.extension = SqlExtension::OceanBaseOracle;
      oracleMode.oceanBaseVersion = parseEngineVersion("4.3.5.5");
      ConversionOptions oracleGroup;
      oracleGroup.language = oracleMode;
      oracleGroup.targetLanguage = oracleMode;
      const std::string groupSql = "CREATE TABLEGROUP test_group SHARDING = 'NONE'; "
                                   "ALTER TABLEGROUP test_group SHARDING = 'ADAPTIVE'; "
                                   "DROP TABLEGROUP test_group;";
      const auto roundTrip = convertSql(Dialect::Oracle, Dialect::Oracle, groupSql, oracleGroup);
      require(roundTrip.ok() && roundTrip.targetValidated &&
                roundTrip.sql.find("ALTER TABLEGROUP") != std::string::npos,
              "Oracle-mode tablegroup failed to round-trip through the target profile");
      const std::string membership = "ALTER TABLEGROUP test_group ADD sales.orders, sales.items; "
                                     "ALTER TABLE sales.orders SET TABLEGROUP '';";
      const auto members = convertSql(Dialect::Oracle, Dialect::Oracle, membership, oracleGroup);
      require(members.ok() && members.targetValidated && members.sql.find(" ADD TABLE ") != std::string::npos &&
                  members.sql.find("SET TABLEGROUP = ''") != std::string::npos,
              "OceanBase Oracle table-group membership failed to round-trip");
      const auto membersFormat = formatSql(Dialect::Oracle, members.sql, {}, {oracleMode});
      require(membersFormat.ok() && membersFormat.syntaxSupported &&
                  checkSqlScript(Dialect::Oracle, membersFormat.sql, oracleMode).ok(),
              "formatting changed OceanBase Oracle table-group syntax");
      const auto columns = convertSql(Dialect::Oracle, Dialect::Oracle,
          "ALTER TABLE sales.orders DROP COLUMN (tax, note);", oracleGroup);
      require(columns.ok() && columns.targetValidated && columns.sql.find("DROP COLUMN \"TAX\"") != std::string::npos &&
                  columns.sql.find("DROP COLUMN \"NOTE\"") != std::string::npos,
              "OceanBase Oracle grouped drop lost a column during generation");
      const std::string sequence = "CREATE SEQUENCE invoice_seq START WITH 1 CACHE 2 ORDER; "
                                   "ALTER SEQUENCE invoice_seq START WITH 9 RESTART NOORDER;";
      const auto sequenceRoundTrip = convertSql(Dialect::Oracle, Dialect::Oracle, sequence, oracleGroup);
      require(sequenceRoundTrip.ok() && sequenceRoundTrip.targetValidated &&
                  sequenceRoundTrip.sql.find("START WITH 9 RESTART NOORDER") != std::string::npos,
              "OceanBase Oracle sequence restart and ordering were lost during conversion");
      oracleGroup.targetLanguage->extension = SqlExtension::None;
      const auto nativeOracle = convertSql(Dialect::Oracle, Dialect::Oracle, groupSql, oracleGroup);
      require(!nativeOracle.ok() && nativeOracle.sql.empty(),
              "native Oracle accepted an OceanBase-specific definition");
      require(!convertSql(Dialect::Oracle, Dialect::Oracle, sequence, oracleGroup).ok(),
              "sequence conversion emitted an unverified Oracle allocation policy");
      oracleGroup.targetLanguage = oracleMode;
      oracleGroup.targetLanguage->oceanBaseVersion = parseEngineVersion("4.1.0");
      const auto downlevelGroup = convertSql(Dialect::Oracle, Dialect::Oracle, groupSql, oracleGroup);
      require(!downlevelGroup.ok() && downlevelGroup.sql.empty() &&
                  downlevelGroup.diagnostics.front().code == DiagnosticCode::UnsupportedVersion,
              "target version did not reject SHARDING before OceanBase 4.2");
      ConversionOptions rowLockVersion;
      rowLockVersion.language.mySqlVersion = parseMySqlVersion("8.0.1");
      rowLockVersion.targetLanguage.emplace().mySqlVersion = parseMySqlVersion("5.7.44");
      const auto oldLock = convertSql(Dialect::MySQL, Dialect::MySQL,
          "SELECT id FROM jobs FOR UPDATE NOWAIT;", rowLockVersion);
      require(!oldLock.ok() && oldLock.sql.empty() &&
                  oldLock.diagnostics.front().code == DiagnosticCode::UnsupportedVersion,
              "target MySQL version changed locking behavior");
      const auto legacyLock = convertSql(Dialect::MySQL, Dialect::MySQL,
          "SELECT id FROM jobs LOCK IN SHARE MODE;", rowLockVersion);
      require(legacyLock.ok(), "legacy MySQL locking clause should survive downlevel conversion");
      const std::string random = "CREATE TABLE t(id BIGINT PRIMARY KEY CLUSTERED AUTO_RANDOM);";
      require(good(tidb,tidb,random).sql.find("AUTO_RANDOM") != std::string::npos,
              "TiDB ID allocation was discarded");
      bad(tidb,my,random);
      bad(ob,tidb,"CREATE INDEX ix ON t(id) LOCAL;");
      bad(my,tidb,"CREATE PROCEDURE p() SELECT 1;");
      bad(tidb,pg,"SELECT TIDB_CURRENT_TSO();");
      bad(ob,tidb,"SELECT OB_VERSION();");
      good(my,tidb,"SELECT id FROM t WHERE id > 1;");
      good(tidb,ob,"SELECT id FROM t WHERE id > 1;");
    }
    const std::string packageSource=
        "CREATE PACKAGE owned_fixture AUTHID CURRENT_USER AS "
        "seed CONSTANT PLS_INTEGER := 7; state NUMBER := seed+1; "
        "FUNCTION f(p NUMBER DEFAULT seed) RETURN NUMBER; END owned_fixture;\n"
        "/\nDROP PACKAGE owned_fixture;\nSELECT 1 FROM DUAL;";
    const auto packed=good(ora,ora,packageSource);
    const auto checkedPackage=checkSqlScript(ora,packed.sql);
    require(checkedPackage.ok() && checkedPackage.statements==3 &&
              packed.sql.find("AUTHID CURRENT_USER")!=std::string::npos &&
              packed.sql.find("DEFAULT \"SEED\"")!=std::string::npos &&
              packed.sql.find("\n/")!=std::string::npos,
            "package state, implicit commit DDL or Oracle client boundary was lost");
    bad(ora,pg,packageSource);
    for (const auto *pragma : {"PRAGMA encoding;", "PRAGMA main.user_version = -23;",
             "PRAGMA temp.cache_size(+32);", "PRAGMA main.table_info('name.with.dot');",
             "PRAGMA journal_mode(DELETE);"}) {
      const auto canonical = good(sq,sq,pragma);
      const auto native = compile(sq,canonical.sql);
      require(native->ok() && native->model.front().kind==StatementKind::Pragma && native->model.front().pragma,
              "SQLite PRAGMA canonical round trip failed");
      require(dumpModel(*native).find("\"pragma\":{")!=std::string::npos,"PRAGMA absent from unified IR");
      bad(sq,pg,pragma);
    }
    require(good(sq,sq,"PRAGMA temp.cache_size = -23;").sql.find(" = -23")!=std::string::npos,
            "signed PRAGMA emitted a general unary expression");
    for (const auto *invalid : {"PRAGMA a();", "PRAGMA a(1,2);", "PRAGMA a.b.c;", "PRAGMA a=1+2;",
                                 "PRAGMA a(SELECT);", "PRAGMA a(?)", "PRAGMA WHERE;"})
      require(!compile(sq,invalid)->ok(),"invalid SQLite PRAGMA accepted");
    const std::string handlerHeader="CREATE PROCEDURE handle_owned() BEGIN ";
    const auto handlerSql=handlerHeader+"DECLARE n INT DEFAULT 0; DECLARE duplicate_value CONDITION FOR 1062; "
        "DECLARE CONTINUE HANDLER FOR duplicate_value, SQLWARNING BEGIN SET n=n+1; SET @counted=n; END; "
        "BEGIN DECLARE duplicate_value CONDITION FOR SQLSTATE VALUE '22012'; "
        "DECLARE EXIT HANDLER FOR duplicate_value, NOT FOUND SET n=42; SELECT n; END; SELECT n; END;";
    const auto handler=compileRoutine(my,handlerSql);
    require(handler.ok(),"MySQL condition / handler declarations did not compile");
    bool scopedHandlerBody=false;
    for (const auto &n : handler.model.nodes) {
      if (n.syntax.kind!=ProceduralKind::MySqlSessionAssignment) continue;
      for (const auto &q : n.code.queries) for (const auto &e : q.expressions)
        scopedHandlerBody |= e.localSymbol!=0;
    }
    require(scopedHandlerBody,"handler's compound statement lost outer local binding");
    const auto handlerCanonical=good(my,my,handlerSql);
    require(handlerCanonical.sql.find("DECLARE CONTINUE HANDLER FOR")!=std::string::npos &&
            handlerCanonical.sql.find("DECLARE EXIT HANDLER FOR")!=std::string::npos,
            "canonical MySQL dropped handler continuation modes");
    bad(my,pg,handlerSql);
    for (const auto *body : {
          "DECLARE CONTINUE HANDLER FOR SQLSTATE '00000' SET @x=1; SELECT 1; END;",
          "DECLARE CONTINUE HANDLER FOR 0 SET @x=1; SELECT 1; END;",
          "DECLARE CONTINUE HANDLER FOR 123.5 SET @x=1; SELECT 1; END;",
          "DECLARE CONTINUE HANDLER FOR undeclared SET @x=1; SELECT 1; END;",
          "DECLARE e CONDITION FOR 1062; DECLARE CONTINUE HANDLER FOR e SET @x=1; "
          "DECLARE EXIT HANDLER FOR 1062 SET @x=2; SELECT 1; END;",
          "DECLARE CONTINUE HANDLER FOR SQLEXCEPTION SET @x=1; DECLARE v INT; SELECT 1; END;",
          "outside: LOOP BEGIN DECLARE CONTINUE HANDLER FOR SQLEXCEPTION LEAVE outside; SELECT 1; END; "
          "LEAVE outside; END LOOP; END;"})
      require(!compileRoutine(my,handlerHeader+body).ok(), "invalid MySQL handler declaration accepted");
    {
      const std::string sql="SELECT p.account, p.[2024], p.[2025] FROM "
          "(VALUES (CAST(101 AS INT),CAST(3 AS INT),2024),(CAST(102 AS INT),CAST(NULL AS INT),2025)) "
          "AS src(account,amount,sales_year) "
          "PIVOT (SUM(amount) FOR sales_year IN ([2024],[2025])) AS p ORDER BY p.account;";
      const auto source=compile(ms,sql);
      require(source->ok() && source->model.front().tables.front().pivot,"SQL Server PIVOT did not lower");
      const auto &root=source->model.front();
      const auto &table=root.tables.front();
      require(table.definition->complete && table.definition->columns.size()==3 &&
              table.definition->columns[0].name=="account" && table.definition->columns[1].name=="2024" &&
              table.pivot->inputAlias=="src" && table.alias=="p","SQL Server PIVOT output scope and grouping columns are incorrect");
      for (const auto &projection : root.projections) {
        const auto &type=source->model.types.get(root.expressions.at(projection.expression).sqlType);
        require(type.family==TypeFamily::Integer && type.bits==32,"PIVOT output did not preserve integer type");
      }
      const auto canonical=good(ms,ms,sql);
      const auto repeated=compile(ms,canonical.sql);
      require(repeated->ok() && repeated->model.front().tables.front().definition->complete &&
              dumpModel(*repeated).find("\"pivot\":{")!=std::string::npos,"SQL Server canonical PIVOT lost its IR");
      for (const auto *invalid : {
          "SELECT * FROM (VALUES (1,2)) s(a,b) PIVOT(SUM(unknown_col) FOR a IN ([1])) p;",
          "SELECT * FROM (VALUES (1,2)) s(a,b) PIVOT(SUM(b) FOR missing IN ([1])) p;",
          "SELECT * FROM (VALUES (1,2)) s(a,b) PIVOT(SUM(b) FOR a IN ([1],[1])) p;",
          "SELECT s.a FROM (VALUES (1,2)) s(a,b) PIVOT(SUM(b) FOR a IN ([1])) p;",
          "SELECT * FROM (VALUES (1,2)) s(a,b) PIVOT(SUM(b) FOR a IN ([1]));",
          "SELECT * FROM t PIVOT(COUNT(*) FOR a IN ([1])) p;"})
        require(!compile(ms,invalid)->ok(),"invalid SQL Server PIVOT accepted");
      bad(ms,pg,sql);
    }
    {
      const std::string oraclePivot="SELECT p.grp,p.a_total,p.b_total FROM (SELECT 1 grp, 2 amount, 'A' state FROM SYS.DUAL) "
          "PIVOT (SUM(amount) AS total FOR state IN ('A' AS a, 'B' AS b)) p;";
      const auto generated=good(ora,ora,oraclePivot);
      const auto roundTrip=compile(ora,generated.sql);
      require(roundTrip->ok(),"Oracle static PIVOT did not round trip");
      const auto &columns=roundTrip->model.front().tables.front().definition->columns;
      require(columns.size()==3 && columns[0].name=="GRP" && columns[1].name=="A_TOTAL" &&
              columns[2].name=="B_TOTAL","Oracle PIVOT alias suffix or implicit groups changed");
      good(ora,ora,"SELECT * FROM t PIVOT(COUNT(*) FOR state IN (-1 AS missing, 2 AS present));");
      bad(ora,pg,oraclePivot);
      require(!compile(ora,"SELECT * FROM t PIVOT XML(SUM(n) FOR status IN (ANY));")->ok(),
              "PIVOT XML incorrectly accepted as static pivot");
      require(!compile(ora,"SELECT * FROM t PIVOT(SUM(n) FOR t.status IN ('active' AS active));")->syntaxValid,
              "Oracle PIVOT axis accepted a qualified input name");
    }
    {
      const std::string oracle="SELECT u.ID,u.QUARTER,u.TOTAL FROM (SELECT 1 id, 2 q1, "
          "CAST(NULL AS NUMBER) q2 FROM SYS.DUAL) UNPIVOT INCLUDE NULLS "
          "(total FOR quarter IN (q1 AS 'first',q2 AS 'second')) u;";
      const std::string sqlServer="SELECT u.id,u.quarter,u.total FROM (VALUES (1,2,CAST(NULL AS INT))) "
          "AS s(id,q1,q2) UNPIVOT (total FOR quarter IN (q1,q2)) AS u;";
      for (const auto &entry:{std::make_pair(ora,oracle),std::make_pair(ms,sqlServer)}) {
        const bool isOracle=entry.first==ora;
        const auto generated=good(entry.first,entry.first,entry.second);
        for (const auto &sql:{entry.second,generated.sql}) {
          const auto compiled=compile(entry.first,sql);
          require(compiled->ok() && formatSql(entry.first,sql).ok(),"UNPIVOT parse/format round trip failed");
          const auto &root=compiled->model.front();
          const auto &table=root.tables.front();
          require(table.unpivot && table.definition && table.definition->complete &&
                  table.unpivotInput && table.unpivotInput->columns.size()==3 &&
                  table.definition->columns.size()==3 &&
                  table.unpivot->retainedOrdinals==std::vector<std::size_t>{0} &&
                  table.unpivot->inputOrdinals==std::vector<std::vector<std::size_t>>{{1},{2}},
                  "UNPIVOT input ordinals or output shape were lost");
          const auto &descriptor=compiled->model.types.get(root.expressions.at(root.projections.at(1).expression).sqlType);
          const auto &measure=compiled->model.types.get(root.expressions.at(root.projections.at(2).expression).sqlType);
          require(descriptor.family==TypeFamily::VarCharacter && descriptor.nullability==Nullability::NotNull &&
                  measure.nullability==(isOracle?Nullability::Nullable:Nullability::NotNull),
                  "UNPIVOT descriptor or measure type has incorrect nullability");
          if (isOracle) {
            require(root.expressions.at(table.unpivot->inputs.at(0).labels.at(0)).value=="first" &&
                    table.unpivot->includeNulls==true,
                    "Oracle UNPIVOT lost labels or INCLUDE NULLS");
          } else {
            require(measure.family==TypeFamily::Integer && measure.bits==32 && descriptor.length==128 &&
                    table.unpivot->inputAlias=="s" && table.unpivot->relationAlias=="u",
                    "SQL Server UNPIVOT lost types or aliases");
          }
          require(dumpModel(*compiled).find("\"unpivot\":{")!=std::string::npos,"UNPIVOT missing in IR dump");
        }
        bad(entry.first,pg,entry.second);
      }
      for (const auto *sql:{
          "SELECT u.q1 FROM (VALUES (1,2)) s(id,q1) UNPIVOT(total FOR q IN (q1)) u;",
          "SELECT * FROM (VALUES (1,2)) s(id,q1) UNPIVOT(total FOR q IN (missing)) u;",
          "SELECT * FROM (VALUES (1,2)) s(id,q1) UNPIVOT(id FOR q IN (q1)) u;",
          "SELECT * FROM (SELECT CAST(1 AS SMALLINT) q1, CAST(2 AS INT) q2) s UNPIVOT(total FOR q IN (q1,q2)) u;",
          "SELECT * FROM (VALUES (1,2)) s(id,q1) UNPIVOT(total FOR q IN (q1));",
          "SELECT * FROM (VALUES (1,2)) s(id,q1) UNPIVOT INCLUDE NULLS (total FOR q IN (q1)) u;"})
        require(!compile(ms,sql)->ok(),"invalid SQL Server UNPIVOT was accepted");

      const auto twoMeasures=std::string("SELECT u.quarter,u.year_no,u.total,u.category FROM (SELECT 1 id,2 q1, ")+
          "3.5 q2,CAST(NULL AS CHAR(3)) label1,CAST('second' AS VARCHAR2(6)) label2 FROM SYS.DUAL) "
          "UNPIVOT EXCLUDE NULLS ((total,category) FOR (quarter,year_no) "
          "IN ((q1,label1) AS (DATE '2026-01-01',-2026),(q2,label2) AS (NULL,2027))) u";
      const auto generated=good(ora,ora,twoMeasures);
      const auto repeated=compile(ora,generated.sql);
      require(repeated->ok() && formatSql(ora,twoMeasures).ok(),"Oracle multi-column UNPIVOT did not round trip");
      const auto &query=repeated->model.front();
      const auto &shape=*query.tables.front().unpivot;
      require(shape.measures==std::vector<std::string>{"TOTAL","CATEGORY"} &&
              shape.descriptors==std::vector<std::string>{"QUARTER","YEAR_NO"} &&
              shape.inputOrdinals==std::vector<std::vector<std::size_t>>{{1,3},{2,4}},
              "Oracle multi-column UNPIVOT crossed descriptor or measure positions");
      const auto dataType=[&](std::size_t slot) {
        return repeated->model.types.get(query.expressions.at(query.projections.at(slot).expression).sqlType);
      };
      require((dataType(0).family==TypeFamily::Date || dataType(0).flavor=="oracle-date") &&
              dataType(0).nullability==Nullability::Nullable && dataType(1).family==TypeFamily::Decimal &&
              dataType(1).nullability==Nullability::NotNull && dataType(2).family==TypeFamily::Decimal &&
              dataType(3).family==TypeFamily::VarCharacter && dataType(3).nullability==Nullability::Nullable,
              "Oracle UNPIVOT did not keep the independent label and measure types or per-field NULL semantics");
      bad(ora,pg,twoMeasures);
      for (const auto *sql:{
          "SELECT * FROM t UNPIVOT ((total,units) FOR quarter IN (q1 AS 'first'));",
          "SELECT * FROM t UNPIVOT ((total,units) FOR (quarter,yr) IN ((q1,v1) AS 'first'));",
          "SELECT * FROM t UNPIVOT (total FOR quarter IN (q1 AS 1,q2));",
          "SELECT * FROM t UNPIVOT (total FOR quarter IN (q1 AS 1,q2 AS 'second'));",
          "SELECT * FROM t UNPIVOT (total FOR quarter IN (q1 AS 1+2));"})
        require(!compile(ora,sql)->ok(),"invalid Oracle UNPIVOT tuple or label accepted");
      good(ora,ora,"SELECT * FROM t UNPIVOT ((total,units) FOR (quarter,yr) IN ((q1,v1),(q1,v2))); ");
    }
    {
      ConversionOptions calcite;
      calcite.language.calciteExtensions=true;
      const std::string sql="WITH src(id,q1,q2) AS (VALUES (1,2,NULL::bigint),(2,NULL,3::bigint)) "
                            "SELECT u.* FROM src UNPIVOT (total FOR label IN (q1 AS 'same',q2 AS 'same')) AS u";
      const auto converted=good(pg,pg,sql,calcite);
      require(converted.sql.find("CROSS JOIN LATERAL (VALUES")!=std::string::npos &&
              converted.sql.find(" IS NOT NULL")!=std::string::npos && compile(pg,converted.sql)->ok(),
              "Calcite UNPIVOT generation did not produce native PostgreSQL SQL");
      require(formatSql(pg,sql,{},FormatOptions{calcite.language}).syntaxSupported,"Calcite UNPIVOT did not format in the enabled mode");
      bad(pg,my,sql,calcite);
      bad(pg,pg,"SELECT * FROM unbound_table UNPIVOT(total FOR label IN(q1,q2)) u",calcite);
    }
    for (const auto *sql : {
          "CREATE TABLE hash_owned(id INT PRIMARY KEY,v VARCHAR(20)) ENGINE=InnoDB PARTITION BY HASH(id) PARTITIONS 4;",
          "CREATE TABLE key_owned(id INT,code VARCHAR(20),PRIMARY KEY(id,code)) "
          "PARTITION BY LINEAR KEY ALGORITHM=2 (id,code) PARTITIONS 3;",
          "CREATE TABLE key_default_owned(id INT PRIMARY KEY) PARTITION BY KEY() PARTITIONS 2;"}) {
      const auto local=compile(my,sql);
      require(local->ok() && local->model.front().ddl->partition,"MySQL CREATE TABLE lost its partition spec");
      const auto canonical=good(my,my,sql);
      const auto roundTrip=compile(my,canonical.sql);
      require(roundTrip->ok() && roundTrip->model.front().ddl->partition->count==local->model.front().ddl->partition->count,
              "MySQL partition count changed during generation");
      require(dumpModel(*roundTrip).find("\"partition\":{")!=std::string::npos,"partition is missing from unified IR");
      bad(my,pg,sql);
    }
    for (const auto *sql : {
          "CREATE TABLE t(id INT) PARTITION BY HASH(absent);",
          "CREATE TABLE t(id VARCHAR(12)) PARTITION BY HASH(id);",
          "CREATE TABLE t(id INT,u INT UNIQUE) PARTITION BY HASH(id);",
          "CREATE TABLE t(id INT,p INT,PRIMARY KEY(p)) PARTITION BY KEY(id,p);",
          "CREATE TABLE t(id INT) PARTITION BY KEY(id,id);",
          "CREATE TABLE t(id INT) PARTITION BY HASH(id) PARTITIONS 0;",
          "CREATE TABLE t(id INT) PARTITION BY KEY ALGORITHM=3 (id);",
          "CREATE TEMPORARY TABLE t(id INT) PARTITION BY HASH(id);"})
      require(!compile(my,sql)->ok(),"invalid MySQL partition specification accepted");
    const auto recursive = "WITH RECURSIVE seq(n) AS (SELECT 1 UNION ALL "
                           "SELECT n+1 FROM seq WHERE n<4) SELECT n FROM seq;";
    require(good(pg, pg, recursive).sql.find("WITH RECURSIVE") != std::string::npos,
            "same-dialect generation lost recursive scope");
    bad(pg, my, recursive);
    for (const auto dialect : {pg, sq}) {
      for (const auto *hint : {"MATERIALIZED","NOT MATERIALIZED"}) {
        const auto withHint=std::string("WITH x(k) AS ")+hint+" (SELECT 1) SELECT k FROM x;";
        const auto canonical=good(dialect,dialect,withHint);
        require(canonical.sql.find(std::string(" AS ")+hint+" (")!=std::string::npos,
                "native CTE materialization directive was lost");
        const auto parsed=compile(dialect,canonical.sql);
        const auto materialization=std::string(hint)=="MATERIALIZED" ? CteMaterialization::Materialized :
            CteMaterialization::NotMaterialized;
        require(parsed->ok() && parsed->model.front().ctes.at(0).materialization==materialization &&
                parsed->model.front().tables.at(0).cteMaterialization==materialization &&
                dumpAST(*parsed).find("\"materialization\"")!=std::string::npos &&
                dumpModel(*parsed).find("\"materialization\"")!=std::string::npos,
                "CTE materialization directive was lost while binding output scope");
        require(!generateSql(parsed->model,dialect==pg?sq:pg).ok(), "generation changed CTE evaluation contract");
        bad(dialect,my,withHint);
        bad(dialect,dialect==pg?sq:pg,withHint);
      }
    }
    const auto forwardCteSql="WITH RECURSIVE a AS (SELECT n FROM b), b AS (SELECT 7 AS n) SELECT n FROM a;";
    const auto forwardConversion=good(pg,my,forwardCteSql);
    const auto forwardTarget=compile(my,forwardConversion.sql);
    require(forwardTarget->ok() && !forwardTarget->model.front().recursiveWith &&
            forwardTarget->model.front().ctes.front().name=="b",
            "forward CTE became a base-table reference in a sequential WITH target");
    const auto partialCte = "WITH q(a) AS (SELECT 1 AS previous, 2 AS retained) SELECT a,retained FROM q;";
    const auto expandedCte = good(pg, my, partialCte);
    const auto checkedCte = compile(my, expandedCte.sql);
    require(checkedCte->ok() && checkedCte->model.front().ctes.front().columns ==
            std::vector<std::string>{"a", "retained"}, "target did not get the complete CTE column list");
    require(good(pg, pg, partialCte).sql.find("retained") != std::string::npos,
            "same-dialect CTE generation lost a trailing source column");
    bad(pg, my, "WITH q(a) AS (SELECT * FROM unresolved_table) SELECT a FROM q;");
    const auto paged = "SELECT 1 AS n ORDER BY n NULLS FIRST FETCH FIRST 2 ROWS WITH TIES;";
    require(good(pg, ms, paged).sql.find("TOP (2) WITH TIES") != std::string::npos,
            "SQL Server generation lost tied rows");
    require(good(ms, pg, "SELECT TOP (2) WITH TIES 1 AS n ORDER BY n;").sql.find("ROWS WITH TIES") != std::string::npos,
            "PostgreSQL generation lost tied rows");
    bad(pg, my, paged);
    bad(pg, ms, "SELECT 1 AS n ORDER BY n NULLS FIRST OFFSET 1 ROW FETCH FIRST ROW WITH TIES;");
    bad(pg, ms, "SELECT 'name' AS n ORDER BY n NULLS FIRST FETCH FIRST ROW WITH TIES;");
    good(pg, my, "SELECT (1=1) IS NOT FALSE, NULL IS UNKNOWN;");
    good(my, pg, "SELECT (1=1) IS NOT FALSE, NULL IS UNKNOWN;");
    bad(my, pg, "SELECT 2 IS TRUE;");
    bad(pg, my, "SELECT 'true' IS TRUE;");
    const auto symmetric=good(pg,my,"SELECT 2 BETWEEN SYMMETRIC 3 AND 1;");
    require(symmetric.sql.find("BETWEEN 1 AND 3")!=std::string::npos,
            "symmetric bound normalization changed comparison");
    require(symmetric.changes.size()==1 &&
              symmetric.changes.front().kind==ConversionChangeKind::SymmetricBounds &&
              symmetric.changes.front().before=="BETWEEN SYMMETRIC 3 AND 1" &&
              symmetric.changes.front().after=="BETWEEN 1 AND 3",
            "conversion omitted the reason and ordered bounds");
    ConversionOptions shadowedBounds;
    shadowedBounds.names.postgresSearchPath = std::make_shared<const std::vector<PgSearchPathEntry>>(
        std::vector<PgSearchPathEntry>{{"custom_operators"}, {"pg_catalog"}});
    for (const auto *sql : {"SELECT 5 BETWEEN SYMMETRIC 5 AND 1;", "SELECT 5 = 1;",
                            "SELECT 5 IN (1, 2);", "SELECT 5 IS DISTINCT FROM 1;"}) {
      const auto refusal = convertSql(pg, my, sql, shadowedBounds);
      require(!refusal.ok() && refusal.sql.empty() &&
                  refusal.diagnostics.front().message.find("custom operators") != std::string::npos,
              "conversion assumed built-in comparison semantics on a shadowed search path");
      require(convertSql(pg, pg, sql, shadowedBounds).ok(),
              "same-dialect regeneration lost a comparison with a custom search path");
    }
    shadowedBounds.names.postgresSearchPath = std::make_shared<const std::vector<PgSearchPathEntry>>(
        std::vector<PgSearchPathEntry>{{"custom_operators"}});
    require(convertSql(pg, my, "SELECT 5 BETWEEN SYMMETRIC 5 AND 1;", shadowedBounds).ok(),
            "conversion overlooked the implicitly first pg_catalog search path");
    ConversionOptions compact;
    compact.generation.compactExpressions=true;
    const auto readable=good(my,pg,
        "SELECT 1 + 2 * 3 AS a, (1 + 2) * 3 AS b, 9 - (3 - 1) AS c "
        "WHERE 1 = 1 OR (2 = 3 AND 3 = 4);",compact);
    require(readable.sql.find("1 + 2 * 3 AS")!=std::string::npos &&
              readable.sql.find("(1 + 2) * 3 AS")!=std::string::npos &&
              readable.sql.find("9 - (3 - 1) AS")!=std::string::npos &&
              readable.sql.find("WHERE 1 = 1 OR 2 = 3 AND 3 = 4")!=std::string::npos,
            "compact generation lost operator precedence or kept unnecessary parentheses");
    const auto paginationReport=good(pg,sq,"SELECT 1;\nSELECT 2 FETCH FIRST ROW ONLY;");
    require(paginationReport.changes.size()==1 &&
              paginationReport.changes.front().kind==ConversionChangeKind::Pagination &&
              paginationReport.changes.front().statement==2 &&
              paginationReport.changes.front().origin.begin==10 &&
              paginationReport.changes.front().after=="LIMIT",
            "pagination report did not map to the originating statement");
    bad(pg,my,"SELECT x BETWEEN SYMMETRIC a AND b FROM t;");
    const auto intoPg="CREATE FUNCTION assign_owned(p INTEGER) RETURNS INTEGER LANGUAGE plpgsql "
        "AS $$ DECLARE v INTEGER; BEGIN SELECT p INTO STRICT v; RETURN v; END; $$;";
    const auto intoMy="CREATE FUNCTION assign_owned(p INT) RETURNS INT DETERMINISTIC "
        "BEGIN DECLARE v INT; SELECT p INTO v; RETURN v; END;";
    require(good(pg,pg,intoPg).sql.find("INTO STRICT")!=std::string::npos,
            "PL/pgSQL SELECT INTO lost STRICT");
    require(good(pg,my,intoPg).sql.find("INTO ")!=std::string::npos,
            "PL/pgSQL SELECT INTO lost its assignment in MySQL");
    require(good(my,pg,intoMy).sql.find("INTO STRICT")!=std::string::npos,
            "exact one-row MySQL SELECT INTO did not emit a PL/pgSQL assignment");
    good(ora,ora,"CREATE FUNCTION get_owned RETURN NUMBER AS v NUMBER; BEGIN "
                 "SELECT 1 INTO v FROM SYS.DUAL; RETURN v; END;");
    const auto boundInto=compileRoutine(pg,
        "CREATE FUNCTION scoped() RETURNS INTEGER LANGUAGE plpgsql AS $$ "
        "<<outer_block>> DECLARE v INTEGER; BEGIN DECLARE v INTEGER; BEGIN "
        "SELECT INTO outer_block.v 4; END; RETURN v; END outer_block; $$;");
    require(boundInto.ok(),boundInto.diagnostics.empty()?"SELECT INTO did not parse":boundInto.diagnostics.front().message.c_str());
    const auto assigned=std::find_if(boundInto.ast.nodes.begin(),boundInto.ast.nodes.end(),
        [](const auto &node){return node.selectInto.has_value();});
    require(assigned!=boundInto.ast.nodes.end() && assigned->selectInto->targets.size()==1 &&
            boundInto.ast.symbols.at(assigned->selectInto->targets.front()).scope!=assigned->scope,
            "SELECT INTO did not bind the explicitly qualified outer variable");
    require(dumpRoutineModel(boundInto).find("\"selectInto\"")!=std::string::npos,"SELECT INTO absent from owning IR");
    for(const auto sql:{
          "CREATE FUNCTION f() RETURNS INTEGER LANGUAGE plpgsql AS $$ BEGIN SELECT 1 INTO missing; RETURN 1; END; $$;",
          "CREATE FUNCTION f() RETURNS INTEGER LANGUAGE plpgsql AS $$ DECLARE v INTEGER; BEGIN SELECT 1,2 INTO v; RETURN v; END; $$;"})
      require(!compileRoutine(pg,sql).ok(),"unbound or mismatched SELECT INTO targets passed diagnostics");
    bad(pg,my,"CREATE FUNCTION f() RETURNS INTEGER LANGUAGE plpgsql AS $$ DECLARE v INTEGER; "
              "BEGIN SELECT n INTO v FROM t; RETURN v; END; $$;");
    bad(pg,my,"CREATE FUNCTION f() RETURNS INTEGER LANGUAGE plpgsql AS $$ DECLARE v INTEGER; "
              "BEGIN SELECT 1 INTO v WHERE FALSE; RETURN v; END; $$;");
    const auto foundSql="CREATE FUNCTION found_owned() RETURNS BOOLEAN LANGUAGE plpgsql AS $$ DECLARE v INTEGER; "
        "BEGIN SELECT 1 INTO v; RETURN found_owned.FOUND; END; $$;";
    const auto foundRoutine=compileRoutine(pg,foundSql);
    require(foundRoutine.ok() && std::any_of(foundRoutine.ast.symbols.begin(),foundRoutine.ast.symbols.end(),
            [](const auto &s){return s.kind==SymbolKind::Implicit && s.name=="found";}),
            "PL/pgSQL implicit FOUND did not enter the binding scope");
    good(pg,pg,foundSql);
    bad(pg,my,foundSql);
    const auto pgException="CREATE FUNCTION exception_owned(p INTEGER) RETURNS TEXT LANGUAGE plpgsql AS $$ "
        "BEGIN RETURN (10/p)::text; EXCEPTION WHEN SQLSTATE '22012' OR numeric_value_out_of_range "
        "THEN RETURN SQLSTATE; WHEN OTHERS THEN RAISE; END; $$;";
    require(good(pg,pg,pgException).sql.find("SQLSTATE '22012'")!=std::string::npos,
            "exception condition lost its SQLSTATE");
    bad(pg,my,pgException);
    good(ora,ora,"CREATE PROCEDURE p AS BEGIN NULL; EXCEPTION WHEN zero_divide THEN NULL; "
                 "WHEN OTHERS THEN RAISE; END;");
    for (const auto sql : {
        "BEGIN RAISE; END;",
        "BEGIN NULL; EXCEPTION WHEN SQLSTATE 'wrong' THEN NULL; END;",
        "BEGIN NULL; EXCEPTION WHEN OTHERS THEN SQLSTATE:='00000'; END;",
        "BEGIN NULL; EXCEPTION WHEN OTHERS THEN SELECT 'x' INTO SQLERRM; END;",
        "BEGIN BEGIN NULL; EXCEPTION WHEN OTHERS THEN NULL; END; RETURN SQLERRM; END;"})
      require(!compileRoutine(pg, "CREATE FUNCTION f() RETURNS TEXT LANGUAGE plpgsql AS $$ " +
                                  std::string(sql) + " $$;").ok(), "invalid exception routine accepted");
    require(!compileRoutine(ora,"CREATE PROCEDURE p AS BEGIN NULL; EXCEPTION WHEN OTHERS THEN NULL; "
                                "WHEN zero_divide THEN NULL; END;").ok(), "Oracle OTHERS must be last");
    const std::string pgDiagnosticHeader="CREATE FUNCTION f() RETURNS BIGINT LANGUAGE plpgsql AS $$ "
        "<<outer_scope>> DECLARE rows_seen BIGINT; msg TEXT; ";
    const auto pgStatus=pgDiagnosticHeader+"BEGIN GET CURRENT DIAGNOSTICS outer_scope.rows_seen := ROW_COUNT, "
        "msg = PG_CONTEXT; RETURN rows_seen; END outer_scope; $$;";
    const auto diagnosticsRoutine=compileRoutine(pg,pgStatus);
    require(diagnosticsRoutine.ok() && dumpRoutineModel(diagnosticsRoutine).find("\"pgDiagnostics\"")!=std::string::npos,
            "GET DIAGNOSTICS assignments missing from owning routine model");
    good(pg,pg,pgStatus);
    bad(pg,my,pgStatus);
    const auto statusFormat=formatSql(pg,pgDiagnosticHeader+
        "BEGIN get /* status */ current diagnostics rows_seen := row_count, msg = pg_context; "
        "RETURN rows_seen; END outer_scope; $$;");
    require(statusFormat.ok() && statusFormat.sql.find("GET /* status */ CURRENT DIAGNOSTICS rows_seen := ROW_COUNT")!=std::string::npos &&
            statusFormat.sql.find("msg = PG_CONTEXT")!=std::string::npos && compileRoutine(pg,statusFormat.sql).ok(),
            "diagnostics keywords were not formatted with their target names and comments preserved");
    for (const auto sql : {
        "BEGIN GET STACKED DIAGNOSTICS msg = MESSAGE_TEXT; RETURN 0; END;",
        "BEGIN GET DIAGNOSTICS msg = MESSAGE_TEXT; RETURN 0; END;",
        "BEGIN GET DIAGNOSTICS missing = ROW_COUNT; RETURN 0; END;",
        "BEGIN NULL; EXCEPTION WHEN OTHERS THEN GET STACKED DIAGNOSTICS rows_seen = ROW_COUNT; RETURN 0; END;",
        "BEGIN NULL; EXCEPTION WHEN OTHERS THEN GET STACKED DIAGNOSTICS sqlerrm = MESSAGE_TEXT; RETURN 0; END;"})
      require(!compileRoutine(pg,pgDiagnosticHeader+sql+" $$;").ok(),
              "invalid diagnostics area, field or target was accepted");
    good(pg,pg,pgDiagnosticHeader+"BEGIN RETURN 1; EXCEPTION WHEN OTHERS THEN "
               "GET STACKED DIAGNOSTICS msg = MESSAGE_TEXT, msg = PG_CONTEXT; RETURN 0; END; $$;");
    const auto pgFor="CREATE FUNCTION sum_index_owned() RETURNS INTEGER LANGUAGE plpgsql AS $$ "
        "DECLARE i INTEGER:=9; v INTEGER:=0; BEGIN <<outer_loop>> "
        "FOR i IN REVERSE i..1 BY 2 LOOP CONTINUE outer_loop WHEN i=5; "
        "v:=v*10+outer_loop.i; END LOOP outer_loop; RETURN v*10+i; END; $$;";
    const auto forRoutine=compileRoutine(pg,pgFor);
    require(forRoutine.ok(),forRoutine.diagnostics.empty()?"numeric FOR did not parse":forRoutine.diagnostics.front().message.c_str());
    const auto loop=std::find_if(forRoutine.ast.nodes.begin(),forRoutine.ast.nodes.end(),
        [](const auto &node){return node.kind==ProceduralKind::NumericFor;});
    require(loop!=forRoutine.ast.nodes.end() && loop->iterationControls.size()==1 &&
            loop->iterationControls.front().step && loop->iterationControls.front().reverse &&
            forRoutine.ast.symbols.at(loop->target).kind==SymbolKind::LoopIndex &&
            forRoutine.ast.nodes.at(loop->iterationControls.front().first).scope!=loop->scope,
            "loop body and range share the wrong binding scope");
    require(good(pg,pg,pgFor).sql.find(" BY 2 LOOP")!=std::string::npos,"numeric FOR lost step");
    bad(pg,my,pgFor);
    good(ora,ora,"CREATE PROCEDURE p AS BEGIN FOR i IN REVERSE 1..3 LOOP NULL; END LOOP; END;");
    require(!compileRoutine(ora,"CREATE PROCEDURE p AS BEGIN FOR i IN 1..3 LOOP i:=2; END LOOP; END;").ok(),
            "Oracle FOR index accepted assignment");
    {
      ConversionOptions modern;
      modern.language.oracleMajor = 23;
      modern.targetLanguage = modern.language;
      const std::string input = "CREATE FUNCTION sum_ranges RETURN NUMBER AS "
          "total NUMBER := 0; BEGIN FOR i MUTABLE NUMBER(8, 2) IN 1..3 BY 1 "
          "WHILE i < 4 WHEN MOD(i, 2) = 1, REVERSE i+5..i+6 BY 1 LOOP "
          "total := total * 10 + i; IF i < 0 THEN i := i+1; END IF; END LOOP; RETURN total; END;";
      const auto routine = compileRoutine(ora, input, modern.language);
      require(routine.ok(), routine.diagnostics.empty() ? "Oracle extended iterators did not parse"
                                                        : routine.diagnostics.front().message.c_str());
      const auto rangeLoop = std::find_if(routine.ast.nodes.begin(), routine.ast.nodes.end(),
          [](const auto &node) { return node.kind == ProceduralKind::NumericFor; });
      require(rangeLoop != routine.ast.nodes.end() && rangeLoop->iterationControls.size() == 2 &&
                  rangeLoop->iterationControls.front().stoppingPredicate &&
                  rangeLoop->iterationControls.front().skippingPredicate &&
                  routine.ast.symbols.at(rangeLoop->target).oracleIterandMutable == true,
              "Oracle iterator lost its mutability, controls, or predicates");
      const auto &range = rangeLoop->iterationControls.back();
      const auto &bound = routine.model.nodes.at(range.first).code.front();
      require(std::any_of(bound.expressions.begin(), bound.expressions.end(),
                 [&](const auto &expression) { return expression.localSymbol == rangeLoop->target; }),
              "Oracle chained bounds did not bind the current iterand");
      require(dumpRoutineModel(routine).find("\"numericRanges\":[") != std::string::npos,
              "Oracle extended ranges are missing from the IR inspection");
      const auto generated = convertSql(ora, ora, input, modern);
      require(generated.ok() && generated.targetValidated && generated.sql.find(" MUTABLE NUMBER(8, 2)") != std::string::npos,
              "Oracle target generation lost typed iterand syntax");
      const auto formatted = formatSql(ora, input, {}, {modern.language});
      require(formatted.ok() && formatted.syntaxSupported && compileRoutine(ora, formatted.sql, modern.language).ok(),
              "Oracle extended iterators changed meaning after formatting");
      modern.targetLanguage->oracleMajor = 19;
      const auto legacy = convertSql(ora, ora, input, modern);
      require(!legacy.ok(), "Oracle 19c accepted 21c iterator syntax through conversion");

      const std::string scalarIterator = "CREATE FUNCTION repeat_owned RETURN NUMBER AS "
          "total NUMBER := 0; BEGIN FOR i MUTABLE IN 1, REPEAT i + 1 WHILE i < 8 "
          "LOOP total := total * 10 + i; i := i + 2; END LOOP; RETURN total; END;";
      const auto scalarRoutine = compileRoutine(ora, scalarIterator, modern.language);
      const auto scalarLoop = std::find_if(scalarRoutine.ast.nodes.begin(), scalarRoutine.ast.nodes.end(),
          [](const auto &node) { return node.kind == ProceduralKind::NumericFor; });
      require(scalarRoutine.ok() && scalarLoop != scalarRoutine.ast.nodes.end() &&
                  scalarLoop->iterationControls.size() == 2 &&
                  scalarLoop->iterationControls.at(0).kind == ForIterationKind::Expression &&
                  scalarLoop->iterationControls.at(1).kind == ForIterationKind::RepeatExpression,
              "Oracle single and repeat expressions did not preserve their sequence");
      const auto &repeatQuery = scalarRoutine.model.nodes.at(scalarLoop->iterationControls.at(1).first).code.front();
      require(std::any_of(repeatQuery.expressions.begin(), repeatQuery.expressions.end(),
                  [&](const auto &value) { return value.localSymbol == scalarLoop->target; }),
              "Oracle repeat iteration did not bind the current mutable iterand");
      require(dumpRoutineModel(scalarRoutine).find(R"("repeat":true)") != std::string::npos &&
                  !convertSql(ora, ora, scalarIterator, modern).ok(),
              "Oracle repeat iteration lost its typed IR or compatibility boundary");
      modern.targetLanguage = modern.language;
      const auto scalarGenerated = convertSql(ora, ora, scalarIterator, modern);
      require(scalarGenerated.ok() && scalarGenerated.targetValidated &&
                  scalarGenerated.sql.find("REPEAT") != std::string::npos,
              "Oracle scalar iteration did not round-trip through SQL generation");

      const std::string pairIterator = "CREATE FUNCTION pair_owned RETURN VARCHAR2 AS "
          "joined_value VARCHAR2(100); BEGIN FOR position, item MUTABLE IN REVERSE PAIRS OF "
          "SYS.ODCIVARCHAR2LIST('red','blue') WHEN position > 0 LOOP "
          "item := item || '!'; joined_value := joined_value || position || item; "
          "END LOOP; RETURN joined_value; END;";
      const auto paired = compileRoutine(ora, pairIterator, modern.language);
      const auto pairLoop = std::find_if(paired.ast.nodes.begin(), paired.ast.nodes.end(),
          [](const auto &node) { return node.kind == ProceduralKind::NumericFor; });
      require(paired.ok() && pairLoop != paired.ast.nodes.end() && pairLoop->secondaryIterand &&
                  pairLoop->iterationControls.size() == 1 &&
                  pairLoop->iterationControls.front().kind == ForIterationKind::Pairs,
              "Oracle PAIRS OF lost its ordered control or second iterand");
      const auto &predicate = paired.model.nodes.at(pairLoop->iterationControls.front().skippingPredicate).code;
      require(std::any_of(predicate.front().expressions.begin(), predicate.front().expressions.end(),
                  [&](const auto &value) { return value.localSymbol == pairLoop->target &&
                      predicate.types.get(value.sqlType).family == TypeFamily::Integer; }),
              "Oracle collection index was not typed in its predicate scope");
      require(dumpRoutineModel(paired).find(R"("secondaryIterand":)") != std::string::npos,
              "Oracle collection pair bindings were absent from the IR");
      const auto pairNative = convertSql(ora, ora, pairIterator, modern);
      require(pairNative.ok() && pairNative.targetValidated &&
                  pairNative.sql.find("REVERSE PAIRS OF") != std::string::npos,
              "Oracle collection iteration did not round-trip through SQL generation");

      const std::string localCollection = "CREATE FUNCTION local_counts RETURN NUMBER AS "
          "TYPE counts_type IS VARRAY(5) OF NUMBER(8,2) NOT NULL; "
          "values_to_add counts_type := counts_type(10, 20); total NUMBER := 0; "
          "BEGIN FOR k, v IN PAIRS OF values_to_add LOOP total := total + k*v; END LOOP; "
          "RETURN total; END;";
      const auto local = compileRoutine(ora, localCollection, modern.language);
      require(local.ok() && local.ast.oracleCollectionTypes.size() == 2 &&
                  local.ast.oracleCollectionTypes.at(1).varrayLimit == 5 &&
                  local.ast.oracleCollectionTypes.at(1).elementNotNull &&
                  dumpRoutineModel(local).find(R"("oracleCollectionTypes":)") != std::string::npos,
              "Oracle local VARRAY declaration was lost from the model");
      const auto localNative = convertSql(ora, ora, localCollection, modern);
      require(localNative.ok() && localNative.targetValidated &&
                  localNative.sql.find("VARRAY(5) OF NUMBER(8, 2) NOT NULL") != std::string::npos &&
                  !convertSql(ora, pg, localCollection, modern).ok(),
              "Oracle local collection constraints changed during generation");

      const std::string indexed = "CREATE FUNCTION indexed_owned RETURN NUMBER AS "
          "TYPE counts_type IS TABLE OF NUMBER INDEX BY VARCHAR2(15); counts counts_type; "
          "BEGIN counts('dog') := 5; counts('fox') := counts('dog') + 4; RETURN counts('fox'); END;";
      const auto indexedRoutine = compileRoutine(ora, indexed, modern.language);
      const auto indexAssignment = std::find_if(indexedRoutine.model.nodes.begin(), indexedRoutine.model.nodes.end(),
          [](const auto &node) { return node.syntax.oracleCollectionIndex && !node.code.empty(); });
      require(indexedRoutine.ok() && indexAssignment != indexedRoutine.model.nodes.end() &&
                  dumpRoutineModel(indexedRoutine).find(R"("oracleCollectionSubscript":true)") != std::string::npos,
              "Oracle collection element assignment or bound read was lost");
      const auto indexedNative = convertSql(ora, ora, indexed, modern);
      require(indexedNative.ok() && indexedNative.targetValidated &&
                  indexedNative.sql.find("('dog') := 5") != std::string::npos &&
                  indexedNative.sql.find("('dog') + 4") != std::string::npos,
              "Oracle native lowering lost a collection index or its assignment order");

      const std::string methods = "CREATE FUNCTION methods_owned RETURN VARCHAR2 AS "
          "TYPE counts_type IS TABLE OF NUMBER INDEX BY VARCHAR2(15); counts counts_type; first_key VARCHAR2(15); "
          "BEGIN counts('dog') := 5; counts('fox') := 6; counts.DELETE('dog'); "
          "IF counts.EXISTS('fox') THEN first_key := counts.FIRST; END IF; "
          "RETURN first_key || ':' || counts.COUNT(); END;";
      const auto collectionMethods = compileRoutine(ora, methods, modern.language);
      require(collectionMethods.ok() &&
              dumpRoutineModel(collectionMethods).find(R"("oracleCollectionProcedure":{"method":"DELETE")") != std::string::npos &&
              dumpRoutineModel(collectionMethods).find(R"("oracleCollectionMethod":"FIRST")") != std::string::npos,
              "Oracle collection scalar and mutating methods were lost in the IR");
      bool textIndex = false, integerCount = false;
      for (const auto &node : collectionMethods.model.nodes)
        for (const auto &query : node.code.queries)
          for (const auto &expression : query.expressions) {
            if (expression.oracleCollectionMethod == OracleCollectionMethod::First)
              textIndex = node.code.types.get(expression.sqlType).family == TypeFamily::VarCharacter;
            if (expression.oracleCollectionMethod == OracleCollectionMethod::Count) {
              const auto &type = node.code.types.get(expression.sqlType);
              integerCount = type.family == TypeFamily::Integer && type.bits == 32;
            }
          }
      require(textIndex && integerCount, "Oracle collection method result has the wrong native type");
      const auto methodReplay = convertSql(ora, ora, methods, modern);
      require(methodReplay.ok() && methodReplay.targetValidated &&
              methodReplay.sql.find(".DELETE('dog')") != std::string::npos &&
              methodReplay.sql.find(".FIRST") != std::string::npos &&
              methodReplay.sql.find(".COUNT()") != std::string::npos,
              "Oracle collection method SQL did not round-trip");
      const std::string anonymousMethods = "<<test_block>> DECLARE nums SYS.ODCINUMBERLIST := SYS.ODCINUMBERLIST(1); "
          "BEGIN IF nums.EXISTS (1) THEN nums.DELETE; END IF; END test_block;";
      FormatOptions collectionFormat;
      collectionFormat.language = modern.language;
      const auto formattedMethods = formatSql(ora, anonymousMethods, {}, collectionFormat);
      require(formattedMethods.ok() && formattedMethods.syntaxSupported &&
              formattedMethods.sql.find(".EXISTS(") != std::string::npos &&
              checkSqlScript(ora, formattedMethods.sql, modern.language).ok(),
              "Oracle anonymous collection block formatting lost slice recognition or method syntax");
      const std::string choices = "<<root_scope>> DECLARE TYPE marks_type IS TABLE OF NUMBER INDEX BY VARCHAR2(10); "
          "written_key VARCHAR2(10) := 'alpha'; marks marks_type; "
          "BEGIN marks := root_scope.marks_type(written_key => 3, 'b' || 'eta' => 7, written_key => 5); "
          "dbms_output.put_line(marks('alpha') || ':' || marks('beta')); END root_scope;";
      ConversionOptions indexedOracle;
      indexedOracle.language.oracleMajor = 23;
      indexedOracle.targetLanguage = indexedOracle.language;
      const auto indexedChoices = compileRoutine(ora, choices, indexedOracle.language);
      const auto indexedIr = dumpRoutineModel(indexedChoices);
      require(indexedChoices.ok() && indexedIr.find("\"oracleAssociativeConstructor\"") != std::string::npos &&
              indexedIr.find("\"kind\":\"oracleAssociativeChoice\"") != std::string::npos &&
              indexedIr.find("\"localSymbol\"") != std::string::npos,
              "Oracle collection choice lost its lexical binding or typed operands");
      const auto replayChoices = convertSql(ora, ora, choices, indexedOracle);
      require(replayChoices.ok() && replayChoices.targetValidated &&
              replayChoices.sql.find("=> 3") < replayChoices.sql.find("=> 5"),
              "Oracle duplicate index assignment order changed during generation");
      indexedOracle.targetLanguage->oracleMajor = 12;
      require(!convertSql(ora, ora, choices, indexedOracle).ok(),
              "Oracle conversion accepted associative qualified expressions on a pre-18 target");
      const std::string bulk = "DECLARE ids SYS.ODCINUMBERLIST; BEGIN "
          "FORALL i IN INDICES OF ids BETWEEN 1 AND 2 SAVE EXCEPTIONS "
          "MERGE INTO dest d USING (SELECT ids(i) AS k FROM DUAL) s ON (d.k = s.k) "
          "WHEN MATCHED THEN UPDATE SET d.n = s.k WHEN NOT MATCHED THEN INSERT (k, n) VALUES(s.k, s.k); "
          "NULL; END;";
      const auto bulkIr = compileRoutine(ora, bulk, modern.language);
      require(bulkIr.ok() && dumpRoutineModel(bulkIr).find("\"iteration\":\"INDICES OF\"") != std::string::npos &&
              dumpRoutineModel(bulkIr).find("\"saveExceptions\":true") != std::string::npos,
              "FORALL model lost its bounds or batch exception handling");
      const auto bulkReplay = convertSql(ora, ora, bulk, modern);
      require(bulkReplay.ok() && bulkReplay.targetValidated &&
              bulkReplay.sql.find("SAVE EXCEPTIONS\n    MERGE") != std::string::npos,
              "Oracle FORALL SQL did not round-trip");
      require(!convertSql(ora, pg, bulk, modern).ok(), "Oracle FORALL silently changed its binding semantics");
      const auto formattedBulk = formatSql(ora, bulk, {}, collectionFormat);
      require(formattedBulk.ok() && formattedBulk.syntaxSupported &&
              formattedBulk.sql.find("SAVE EXCEPTIONS\n    MERGE") != std::string::npos &&
              formattedBulk.sql.find("\n  NULL;\nEND;") != std::string::npos,
              "FORALL formatting lost its embedded DML boundary or block indentation");
      const std::string bulkStatus = "DECLARE n NUMBER; message VARCHAR2(200); BEGIN "
          "n := SQL%BULK_ROWCOUNT(1) + SQL%BULK_EXCEPTIONS(2).ERROR_INDEX; "
          "message := STANDARD.SQLERRM(-SQL%BULK_EXCEPTIONS(2).ERROR_CODE); "
          "DBMS_OUTPUT.PUT_LINE(SQLCODE || message); END;";
      const auto status = compileRoutine(ora, bulkStatus, modern.language);
      require(status.ok(), "Oracle bulk diagnostics did not compile");
      bool integerStatus = false, messageStatus = false;
      for (const auto &node : status.model.nodes)
        for (const auto &query : node.code.queries)
          for (const auto &expression : query.expressions) {
            if (expression.kind == ExprKind::OracleCursorAttribute &&
                expression.value == "BULK_ROWCOUNT" && expression.operands.size() == 1)
              integerStatus = node.code.types.get(expression.sqlType).family == TypeFamily::Integer;
            if (expression.kind == ExprKind::OracleExceptionStatus && expression.value == "SQLERRM")
              messageStatus = valueCategory(node.code.types.get(expression.sqlType)) == ValueType::String;
          }
      require(integerStatus && messageStatus, "Oracle bulk diagnostics lost typed results");
      const auto statusReplay = convertSql(ora, ora, bulkStatus, modern);
      require(statusReplay.ok() && statusReplay.targetValidated &&
              statusReplay.sql.find("SQL%BULK_EXCEPTIONS(2).ERROR_CODE") != std::string::npos &&
              statusReplay.sql.find("STANDARD.SQLERRM(") != std::string::npos,
              "Oracle error status was changed during native SQL generation");
      require(!convertSql(ora, pg, bulkStatus, modern).ok(),
              "Oracle error status was emitted against a different cursor model");
      const std::string dynamicBulk = "DECLARE ids SYS.ODCINUMBERLIST; returned SYS.ODCINUMBERLIST; BEGIN "
          "FORALL i IN 1..3 EXECUTE IMMEDIATE 'insert into dest values (:id, :value)' USING ids(i), ids(1)+7; "
          "FORALL i IN 1..3 EXECUTE IMMEDIATE 'delete from dest where id=:id returning k into :k' "
          "USING ids(i) RETURNING BULK COLLECT INTO returned; END;";
      const auto dynamicModel = compileRoutine(ora, dynamicBulk, modern.language);
      require(dynamicModel.ok(), "dynamic Oracle FORALL did not compile");
      std::size_t bulkBinds = 0, scalarBinds = 0;
      for (const auto &node : dynamicModel.model.nodes)
        if (const auto &command = node.syntax.oracleDynamicSql)
          for (const auto &binding : command->binds)
            binding.bulkIndex ? ++bulkBinds : ++scalarBinds;
      require(bulkBinds == 2 && scalarBinds == 1 &&
              dumpRoutineModel(dynamicModel).find("\"bulkIndex\":") != std::string::npos,
              "dynamic FORALL lost the distinction between array and scalar binds");
      const auto dynamicReplay = convertSql(ora, ora, dynamicBulk, modern);
      require(dynamicReplay.ok() && dynamicReplay.targetValidated &&
              dynamicReplay.sql.find("RETURNING BULK COLLECT INTO") != std::string::npos &&
              dynamicReplay.sql.find("EXECUTE IMMEDIATE 'insert into dest values (:id, :value)'") != std::string::npos,
              "dynamic FORALL changed its SQL payload or return mode");
    }
    require(!compileRoutine(pg,"CREATE FUNCTION f() RETURNS INTEGER LANGUAGE plpgsql AS $$ "
                               "BEGIN FOR i IN 1..3 LOOP NULL; END LOOP; RETURN i; END; $$;").ok(),
            "FOR index escaped its loop scope");
    require(good(my, pg, "TABLE items ORDER BY id LIMIT 3;").sql.find("SELECT * FROM") != std::string::npos,
            "plain TABLE shorthand did not lower to portable SELECT");
    bad(pg, my, "TABLE ONLY public.items;");
    good(pg, pg, "SELECT t.id FROM ONLY (public.items) AS t;");
    good(pg, pg, "UPDATE ONLY public.items AS t SET id=3 WHERE t.id=2;");
    good(pg, pg, "DELETE FROM public.items * AS t WHERE t.id=2;");
    bad(pg, my, "SELECT t.id FROM ONLY public.items t;");
    bad(pg, ms, "UPDATE ONLY public.items SET id=3;");
    good(my, my, "VALUES ROW(1,'a'), ROW(2,'b');");
    bad(pg, my, "VALUES (1,'a'), (2,'b');");
    const auto lateral = "SELECT r.n FROM users u OUTER APPLY (SELECT u.id AS n WHERE u.id>1) r;";
    const auto toPg = good(ms, pg, lateral);
    require(toPg.sql.find("LEFT JOIN LATERAL") != std::string::npos &&
            toPg.sql.find("ON TRUE") != std::string::npos, "OUTER APPLY lost empty-right behavior");
    require(good(pg, ms, toPg.sql).sql.find("OUTER APPLY") != std::string::npos,
            "LEFT JOIN LATERAL did not round-trip to APPLY");
    require(good(ms, ora, lateral).sql.find("OUTER APPLY") != std::string::npos,
            "Oracle target lost OUTER APPLY");
    bad(ms, sq, lateral);
    {
      const auto repeat = "CREATE FUNCTION f_repeat(p INT) RETURNS INT DETERMINISTIC BEGIN "
          "DECLARE v INT DEFAULT 0; REPEAT SET v=v+1; -- after the body\n"
          "UNTIL v=3 OR v>=p END REPEAT; RETURN v; END;";
      const auto native = compileRoutine(my, repeat);
      require(native.ok(), "MySQL REPEAT failed to compile");
      const auto loop = std::find_if(native.model.nodes.begin(), native.model.nodes.end(),
          [](const auto &node) { return node.syntax.kind == ProceduralKind::Repeat; });
      require(loop != native.model.nodes.end() && loop->syntax.loop && loop->syntax.children.size() == 1 &&
              std::any_of(loop->code.front().expressions.begin(), loop->code.front().expressions.end(),
                          [](const auto &e) { return e.localSymbol != 0; }),
              "REPEAT condition lost its loop or routine variable binding");
      good(my, my, repeat);
      const auto pgLoop = good(my, pg, repeat);
      require(pgLoop.sql.find("EXIT WHEN") != std::string::npos, "post-test was rewritten as a pre-test");
      require(good(pg, my, pgLoop.sql).sql.find("END REPEAT;") != std::string::npos,
              "terminal EXIT WHEN did not round-trip to REPEAT");
      bad(my, ms, repeat);
      const auto nested = compileRoutine(pg,
          "CREATE FUNCTION f(p INT) RETURNS INT LANGUAGE plpgsql AS $$ BEGIN "
          "LOOP WHILE p>1 LOOP EXIT WHEN p>2; END LOOP; EXIT WHEN p>3; END LOOP; RETURN p; END; $$;");
      require(nested.ok(), "unlabeled nested EXIT targets did not compile");
      std::vector<std::uint32_t> targets;
      for (const auto &node : nested.ast.nodes)
        if (node.kind == ProceduralKind::Exit) targets.push_back(node.loop);
      require(targets.size() == 2 && targets[0] != targets[1], "EXIT missed the nearest enclosing loop");
      const auto early = "CREATE FUNCTION f(p INT) RETURNS INT LANGUAGE plpgsql AS $$ BEGIN "
          "LOOP IF p>1 THEN EXIT; END IF; p:=p+1; EXIT WHEN p>3; END LOOP; RETURN p; END; $$;";
      good(pg, pg, early);
      require(good(pg, my, early).sql.find("LEAVE") != std::string::npos,
              "early EXIT missed the generated MySQL loop label");
      const auto labeled = "CREATE FUNCTION f(p INT) RETURNS INT LANGUAGE plpgsql AS $$ BEGIN "
          "<<outer_label>> LOOP p:=p+1; <<inner_label>> LOOP EXIT outer_label WHEN p>=4; "
          "CONTINUE outer_label WHEN p<2; EXIT inner_label; END LOOP inner_label; "
          "EXIT WHEN p>=3; END LOOP outer_label; RETURN p; END; $$;";
      const auto mysqlJumps = good(pg, my, labeled);
      require(mysqlJumps.sql.find("ITERATE") != std::string::npos, "outer CONTINUE did not generate ITERATE");
      good(my, pg, mysqlJumps.sql);
      const auto iterateRepeat = "CREATE FUNCTION f() RETURNS INT DETERMINISTIC BEGIN "
          "DECLARE n INT DEFAULT 0; again: REPEAT SET n=n+1; IF n=1 THEN ITERATE again; END IF; "
          "UNTIL n>=1 END REPEAT again; RETURN n; END;";
      require(good(my, pg, iterateRepeat).sql.find("CONTINUE") != std::string::npos,
              "REPEAT ITERATE lost control transfer before the tail test");
      good(my, my, iterateRepeat);
      auto rejects = [&](Dialect dialect, const char *definition, DiagnosticCode code) {
        const auto invalid = compileRoutine(dialect, definition);
        require(!invalid.ok() && !invalid.diagnostics.empty() && invalid.diagnostics.front().code == code,
                "invalid loop label produced the wrong diagnostic");
      };
      rejects(my, "CREATE FUNCTION f() RETURNS INT BEGIN a: LOOP LEAVE a; END LOOP b; RETURN 1; END;",
              DiagnosticCode::InvalidQueryShape);
      rejects(my, "CREATE FUNCTION f() RETURNS INT BEGIN a: LOOP a: LOOP LEAVE a; END LOOP; END LOOP; RETURN 1; END;",
              DiagnosticCode::DuplicateAlias);
      rejects(my, "CREATE FUNCTION f() RETURNS INT BEGIN a: LOOP LEAVE a; END LOOP; ITERATE a; RETURN 1; END;",
              DiagnosticCode::InvalidQueryShape);
      rejects(pg, "CREATE FUNCTION f() RETURNS INT LANGUAGE plpgsql AS $$ BEGIN <<a>> LOOP "
                  "<<a>> BEGIN EXIT a; END; EXIT; END LOOP; RETURN 1; END; $$;",
              DiagnosticCode::UnsupportedSyntax);
      require(!compileRoutine(pg, "CREATE FUNCTION f() RETURNS INT LANGUAGE plpgsql AS $$ BEGIN "
                                  "EXIT WHEN TRUE; RETURN 1; END; $$;").ok(),
              "EXIT outside a loop compiled");
      require(!compileRoutine(my, "CREATE FUNCTION f() RETURNS INT BEGIN DECLARE v INT DEFAULT 0; "
                                  "REPEAT SET v=v+1; UNTIL missing>0 END REPEAT; RETURN v; END;").ok(),
              "undeclared UNTIL variable compiled");
    }
    const auto derived = "SELECT d.x,d.y FROM (SELECT 1 AS a,2 AS b) AS d(x,y);";
    good(pg, ms, derived);
    good(my, pg, derived);
    bad(pg, my, "SELECT d.x FROM (SELECT 1 AS a,2 AS b) AS d(x);");
    bad(pg, sq, derived);
    const auto literalRows = "SELECT d.id,d.n FROM (VALUES (1,NULL),(2,-3)) AS d(id,n);";
    good(ms, ms, literalRows);
    good(ms, pg, literalRows);
    good(pg, ms, literalRows);
    bad(ms, pg, "SELECT d.id FROM (VALUES (NULL)) AS d(id);");
    bad(ms, pg, "SELECT d.id FROM (VALUES (1),('2')) AS d(id);");
    bad(pg, ms, "VALUES (1),(2);");
    bad(pg, ms, "SELECT d.column1 FROM (VALUES (1)) AS d;");
    good(pg,my,"SELECT CAST(42 AS pg_catalog.int8);");
    good(pg,ms,"SELECT CAST(42 AS pg_catalog.int4);");
    bad(pg,ms,"SELECT CAST(42 AS app.int4);");
    bad(pg,ms,"SELECT CAST(42 AS pg_catalog.\"INT4\");");
    for(auto mode:{"NO OTHERS","CURRENT ROW","GROUP","TIES"}) {
      const auto sql=std::string("SELECT COUNT(*) OVER(ORDER BY x ROWS BETWEEN UNBOUNDED PRECEDING AND UNBOUNDED FOLLOWING EXCLUDE ")+mode+") FROM t;";
      auto r=good(pg,sq,sql);require(r.sql.find(std::string("EXCLUDE ")+mode)!=std::string::npos,"conversion lost exclusion semantics");
      good(sq,pg,r.sql);
      if(std::string(mode)=="NO OTHERS") {auto target=good(pg,my,"SELECT COUNT(*) OVER(ROWS UNBOUNDED PRECEDING EXCLUDE NO OTHERS) FROM t;");require(target.sql.find("EXCLUDE")==std::string::npos,"default exclusion was not normalized for target");}
      else bad(pg,my,sql);
    }
    bad(pg,my,"SELECT SUM(CAST(1 AS INTEGER));");
    bad(pg,ms,"SELECT SUM(CAST(1 AS INTEGER));");
    bad(pg,ms,"SELECT AVG(CAST(1 AS INTEGER));");
    bad(ms,pg,"SELECT SUM(CAST(1 AS INTEGER));");
    bad(my,pg,"SELECT SUM(CAST(1 AS SIGNED));");
    bad(pg,ms,"SELECT SUM(CAST(1 AS BIGINT));");
    good(pg,pg,"SELECT SUM(CAST(1 AS INTEGER));");
    {
      MemoryCatalog typed;TableDefinition table;table.name="future_values";
      SqlType type;type.family=TypeFamily::Floating;type.bits=64;
      table.columns={{"n",ValueType::Decimal,std::make_shared<const SqlType>(type)}};typed.tables.push_back(table);
      ConversionOptions options;options.catalog=&typed;
      good(pg,ms,"SELECT SUM(n) FROM future_values;",options);
    }
    good(Dialect::SQLite,Dialect::SQLite,"SELECT TOTAL(NULL);");
    bad(Dialect::SQLite,pg,"SELECT TOTAL(NULL);");
    for(const auto &sql:{"SELECT CAST(42 AS BIGINT);","SELECT CAST(-9223372036854775808 AS INT8);","SELECT CAST('9223372036854775807' AS BIGINT);","SELECT CAST(NULL AS BIGINT);"}) {
      auto r=good(pg,my,sql);require(r.sql.find("SIGNED")!=std::string::npos,"64-bit PG CAST did not use the native MySQL target");
    }
    for(const auto &sql:{"SELECT CAST(42 AS SIGNED);","SELECT CAST(-9223372036854775808 AS SIGNED);","SELECT CAST(NULL AS SIGNED INTEGER);"}) {
      auto r=good(my,pg,sql);require(r.sql.find("BIGINT")!=std::string::npos,"MySQL SIGNED result narrowed to PostgreSQL INTEGER");
    }
    good(pg,ms,"SELECT CAST(-2147483648 AS INT4),CAST('2147483647' AS INTEGER);");
    good(ms,pg,"SELECT CAST(42 AS INTEGER);");
    for(const auto &sql:{"SELECT CAST(1.5 AS INTEGER);","SELECT CAST('1.5' AS INTEGER);","SELECT CAST(2147483648 AS INTEGER);","SELECT CAST(-2147483649 AS INTEGER);","SELECT CAST(unknown_value AS INTEGER) FROM future_table;"})bad(pg,ms,sql);
    bad(pg,my,"SELECT CAST(42 AS INTEGER);");
    bad(pg,my,"SELECT CAST(9223372036854775808 AS BIGINT);");
    bad(my,pg,"SELECT CAST(-1 AS UNSIGNED);");
    bad(sq,pg,"SELECT CAST('2024-01-01' AS DATE);");
    bad(pg,sq,"SELECT CAST('2024-01-01' AS DATE);");
    bad(ora,pg,"CREATE TABLE future_table(id INTEGER);");
    bad(ora,pg,"SELECT CAST(42 AS INTEGER) FROM SYS.DUAL;");
    {
      MemoryCatalog typed;TableDefinition table;table.name="future_table";
      SqlType type;type.family=TypeFamily::Integer;type.bits=32;type.unsignedInteger=false;
      table.columns={{"id",ValueType::Integer,std::make_shared<const SqlType>(type)}};typed.tables.push_back(table);
      ConversionOptions options;options.catalog=&typed;
      good(pg,ms,"SELECT CAST(id AS INTEGER) FROM future_table;",options);
    }
    for(auto source:{my,pg,ora})for(auto target:{my,pg,ora,ms}) {
      auto sql=std::string("SELECT DATE '2024-02-29', DATE '2000-01-01'")+(source==ora?" FROM SYS.DUAL;":";");
      auto converted=good(source,target,sql);
      require(compile(target,converted.sql)->ok(),"converted date literal does not parse in target");
      if(target==ms)require(converted.sql.find("20240229")!=std::string::npos && converted.sql.find("CAST")!=std::string::npos,"SQL Server date mapping is locale dependent");
    }
    bad(pg,my,"SELECT DATE '2024-01-01'+1;");
    bad(pg,my,"SELECT DATE '2024-01-01'-DATE '2023-01-01';");
    bad(pg,my,"SELECT COALESCE(DATE '2024-01-01','2023-01-01');");
    bad(pg,my,"SELECT TIMESTAMP WITH TIME ZONE '2024-01-01 12:00:00+08';");
    bad(pg,my,"SELECT NUMERIC(5,2) '1.23';");
    bad(pg,my,"SELECT DATE 'infinity';");
    bad(pg,my,"SELECT DATE '0999-01-01';");
    bad(pg,my,"SELECT DATE '2023-02-29';");
    bad(pg,sq,"SELECT DATE '2024-01-01';");
    {
      bool observed=false;
      for(std::size_t limit=2;limit<24;++limit) {
        ConversionOptions bounded;bounded.language.limits.nodes=limit;
        auto r=convertSql(pg,ms,"SELECT DATE '2024-01-01',DATE '2024-01-02',DATE '2024-01-03';",bounded);
        if(!r.ok())for(const auto &d:r.diagnostics)if(d.message.find("target expression node limit")!=std::string::npos) {require(r.sql.empty(),"budget failure published partial SQL");observed=true;}
      }
      require(observed,"target expression growth limit was not exercised");
    }
    good(my,my,"SHOW FULL TABLES FROM future_db WHERE table_type='VIEW';");
    good(my,my,"SHOW CREATE TABLE future_db.future_table;");
    bad(my,pg,"SHOW TABLES;");
    bad(my,Dialect::MariaDB,"SHOW TABLES;");
    good(my,my,"REPLACE INTO future_table(id) VALUES(3);");
    bad(my,pg,"REPLACE INTO future_table(id) VALUES(3);");
    {
      const auto defaults=good(my,my,"CREATE TABLE owned_defaults(b BLOB DEFAULT ('x'), "
                                     "d DATE DEFAULT (CURRENT_DATE), n JSON DEFAULT NULL);");
      require(defaults.sql.find("DEFAULT ('x')")!=std::string::npos,
              "MySQL blob default lost required parentheses");
      for (auto statement : {"CREATE TABLE bad_default(b BLOB DEFAULT 'x');",
                             "CREATE TABLE bad_default(b JSON DEFAULT '{}');",
                             "CREATE TABLE bad_default(b POINT DEFAULT 1);",
                             "CREATE TABLE bad_default(b BLOB NOT NULL DEFAULT NULL);"}) {
        require(!compile(my,statement)->syntaxValid,"invalid MySQL DDL default reached the model");
      }
      good(my,my,"ALTER TABLE owned_defaults ALTER COLUMN d SET DEFAULT (CURRENT_DATE);");
    }
    good(my,my,"SELECT a.id FROM a STRAIGHT_JOIN b ON b.id=a.id;");
    good(my,my,"SELECT DISTINCT STRAIGHT_JOIN a.id FROM a JOIN b ON b.id=a.id;");
    good(my,my,"SELECT a.id FROM a STRAIGHT_JOIN b;");
    good(my,my,R"(SELECT j.x FROM (SELECT '[]' AS doc) d,
       JSON_TABLE(d.doc,'$[*]' COLUMNS(x INT PATH '$' NULL ON ERROR)) j;)");
    bad(my,pg,R"(SELECT j.x FROM JSON_TABLE('[1]','$[*]' COLUMNS(x INT PATH '$')) j;)");
    {
      const auto roles = compile(my, "SET /* mode */ ROLE ALL EXCEPT `Reader`@localhost, 'Audit'; "
                                     "SET DEFAULT ROLE 'Reader'@'localhost' TO 'user1'@'localhost', user2; "
                                     "SET ROLE NONE; SET ROLE DEFAULT;");
      require(roles->ok(), "MySQL role controls did not compile");
      const auto &active = *roles->model[0].role;
      const auto &defaults = *roles->model[1].role;
      require(active.mode == RoleMode::AllExcept && active.roles[0].name == "Reader" &&
              active.roles[0].host == "localhost" && !active.roles[1].host,
              "role accounts lost the separate user and host parts");
      require(defaults.scope == RoleScope::AccountDefault && defaults.recipients.size() == 2 &&
              roles->model[1].transactionEffect == TransactionEffect::ImplicitCommit,
              "account default role scope or effects were lost");
      const auto generated = generateSql(roles->model, my);
      require(generated.ok() && compile(my, generated.sql)->ok(), "canonical role controls did not reparse");
      for (const auto *invalid : {"SET ROLE ALL EXCEPT;", "SET ROLE r@;", "SET DEFAULT ROLE ALL;",
                                  "SET DEFAULT ROLE DEFAULT TO user1;", "SET DEFAULT ROLE ALL TO CURRENT_USER;",
                                  "SET DEFAULT ROLE ALL EXCEPT r TO user1;"})
        require(!compile(my, invalid)->ok(), "invalid role control compiled");
      bad(my, pg, "SET ROLE NONE;");
      good(my, my, "set default role all to 'user1'@'localhost';");
    }
    bad(my,pg,"SELECT a.id FROM a STRAIGHT_JOIN b ON b.id=a.id;");
    bad(my,pg,"SELECT STRAIGHT_JOIN a.id FROM a JOIN b ON b.id=a.id;");
    for (const auto dialect : {my, Dialect::MariaDB, Dialect::TiDB, Dialect::OceanBase}) {
      good(dialect,dialect,"SELECT a.id FROM a STRAIGHT_JOIN b USING(id);");
      good(dialect,dialect,"SELECT a.id FROM a CROSS JOIN b USING(id);");
    }
    bad(my,pg,"SELECT a.id FROM a STRAIGHT_JOIN b USING(id);");
    good(my,pg,"SELECT a.id FROM a CROSS JOIN b ON a.id = b.id;");
    good(my,my,"START TRANSACTION WITH CONSISTENT SNAPSHOT, READ ONLY; SAVEPOINT sp; "
               "ROLLBACK TO sp; RELEASE SAVEPOINT sp; COMMIT AND NO CHAIN NO RELEASE;");
    good(pg,pg,"START TRANSACTION ISOLATION LEVEL SERIALIZABLE READ ONLY DEFERRABLE; "
               "SAVEPOINT s; ROLLBACK WORK TO s; RELEASE s; END AND CHAIN; ABORT;");
    good(sq,sq,"BEGIN IMMEDIATE TRANSACTION; SAVEPOINT s; ROLLBACK TRANSACTION TO s; "
               "RELEASE s; END TRANSACTION;");
    good(ora,ora,"SAVEPOINT s; ROLLBACK WORK TO s; COMMIT WORK;");
    good(ms,ms,"BEGIN TRAN t; SAVE TRAN s; ROLLBACK TRAN s; COMMIT TRAN t;");
    bad(my,pg,"START TRANSACTION; COMMIT;");
    bad(pg,ora,"SAVEPOINT s;");
    {
      const auto sql="PREPARE find_item FROM 'SELECT ''?'' AS literal_q, ? AS n /* ? */;'; "
                     "EXECUTE find_item USING @value; DROP PREPARE find_item;";
      auto converted=good(my,my,sql);
      require(converted.sql.find("DEALLOCATE PREPARE")!=std::string::npos,
              "prepared command canonicalization lost deallocation");
      const auto prepared=compile(my,"PREPARE find_item FROM 'SELECT ''?'', ? /* ? */';");
      require(prepared->ok() && prepared->model.front().prepared->parameterCount==1,
              "parameter count included string or comment markers");
      require(!checkSqlScript(my,"PREPARE p FROM 'SELECT ?'; EXECUTE p;").ok(),
              "known prepared arity mismatch was accepted");
      require(!checkSqlScript(my,"PREPARE p FROM 'SELECT ?'; EXECUTE p USING @a; "
                                 "ROLLBACK; EXECUTE P USING @a,@b;").ok(),
              "rollback or execution erased a known session handle signature");
      require(!checkSqlScript(my,"PREPARE p FROM 'SELECT 1'; DEALLOCATE PREPARE p; EXECUTE P;").ok(),
              "deallocated statement handle was still considered present");
      require(checkSqlScript(my,"PREPARE p FROM @sql_text; EXECUTE p USING @a,@b; DEALLOCATE PREPARE p;").ok(),
              "dynamic statement was assigned an invented parameter count");
      require(checkSqlScript(my,"EXECUTE existing_connection_handle USING @a;").ok(),
              "execution assumed a session could contain only local handles");
      require(!compile(my,"EXECUTE p USING @@max_prepared_stmt_count;")->ok(),
              "system variable was accepted in EXECUTE USING");
      bad(my,pg,sql);
    }
    for (const auto dialect : {pg, sq}) {
      ScriptContext context(dialect, nullptr);
      auto observe = [&](const char *sql) {
        const auto compiled=compile(dialect,sql,{},&context);
        if (!compiled->ok()) throw std::runtime_error(compiled->diagnostics.front().message+" in "+sql);
        for (auto root : compiled->model.roots)
          require(!context.observe(compiled->model,root),"transaction declaration failed");
      };
      observe("CREATE TABLE old_decl(id INTEGER);");
      observe("BEGIN;");
      observe("DROP TABLE old_decl;");
      observe("CREATE TABLE kept_decl(id INTEGER);");
      observe("SAVEPOINT step;");
      observe("CREATE TABLE undone_decl(id INTEGER);");
      observe("CREATE INDEX discarded_ix ON undone_decl(id);");
      observe("SAVEPOINT extra;");
      observe("DROP TABLE kept_decl;");
      RoutineDefinition routine;
      routine.name="discarded_function";
      require(!context.declareRoutine({"discarded_function"},routine),"routine declaration failed");
      observe("ROLLBACK TO step;");
      require(!context.findTable({},{"undone_decl"}) && context.findTable({},{"kept_decl"}) &&
              !context.findTable({},{"old_decl"}) &&
              context.listObjects({},CatalogObjectKind::Index,10).empty() &&
              context.findRoutines({},{"discarded_function"},false).empty(),
              "savepoint did not restore table, index, and routine declarations");
      observe("CREATE TABLE later_decl(id INTEGER);");
      observe("ROLLBACK TO step;");
      require(!context.findTable({},{"later_decl"}),"rollback removed its own savepoint");
      observe("RELEASE SAVEPOINT step;");
      observe("ROLLBACK;");
      require(context.findTable({},{"old_decl"}) && !context.findTable({},{"kept_decl"}),
              "transaction rollback did not restore the state before BEGIN");
    }
    {
      ScriptContext context(sq,nullptr);
      const auto compiled=compile(sq,"SAVEPOINT p; CREATE TABLE committed(id INT); "
                                     "SAVEPOINT q; CREATE TABLE included(id INT); RELEASE p; "
                                     "BEGIN; DROP TABLE committed; ROLLBACK;");
      require(compiled->ok(),"SQLite outer savepoint setup did not parse");
      for (auto root : compiled->model.roots)
        require(!context.observe(compiled->model,root),"SQLite outer savepoint transition failed");
      require(context.findTable({},{"committed"}) && context.findTable({},{"included"}),
              "SQLite outermost RELEASE failed to preserve committed declarations");
    }
    good(my,pg,"SELECT a,b,COUNT(*) FROM t GROUP BY a,b WITH ROLLUP;");
    good(pg,ms,"SELECT a,b,COUNT(*) FROM t GROUP BY CUBE(a,b);");
    good(pg,ora,"SELECT a,COUNT(*) FROM t GROUP BY GROUPING SETS((a),());");
    bad(pg,my,"SELECT a,b,COUNT(*) FROM t GROUP BY CUBE(a,b);");
    bad(pg,sq,"SELECT a,COUNT(*) FROM t GROUP BY ROLLUP(a);");
    for (const auto &prefix : {"CREATE PROCEDURE", "CREATE OR ALTER PROC", "ALTER PROCEDURE"}) {
      const std::string routine = std::string(prefix) + " dbo.p AS BEGIN "
          "SET NOCOUNT ON; DECLARE @v INT = 1; SELECT @v; SET NOCOUNT OFF; END;";
      auto compiled = compileRoutine(ms, routine);
      require(compiled.ok(), "T-SQL no-argument procedure / NOCOUNT did not bind");
      require(std::any_of(compiled.ast.nodes.begin(), compiled.ast.nodes.end(),
                          [](const auto &node) { return node.kind == ProceduralKind::SetNoCountOn; }),
              "T-SQL NOCOUNT disappeared from the procedural AST");
      auto canonical = good(ms, ms, routine);
      require(canonical.sql.find("SET NOCOUNT ON;") != std::string::npos &&
              canonical.sql.find("SET NOCOUNT OFF;") != std::string::npos,
              "native generation changed procedure settings");
      if (std::string(prefix) == "CREATE OR ALTER PROC")
        require(canonical.sql.find("CREATE OR ALTER PROCEDURE") == 0, "replacement action lost");
      if (std::string(prefix) == "ALTER PROCEDURE")
        require(canonical.sql.find("ALTER PROCEDURE") == 0, "ALTER became CREATE");
      bad(ms, pg, routine);
    }
    require(!compileRoutine(ms, "CREATE PROCEDURE dbo.p AS BEGIN SET NOCOUNT 'ON'; END;").ok(),
            "invalid quoted SET option accepted");
    require(!compileRoutine(ms, "CREATE FUNCTION dbo.f() RETURNS INT AS BEGIN SET NOCOUNT ON; RETURN 1; END;").ok(),
            "session-setting statement accepted in a T-SQL function");
    const std::string tryCatchSql="CREATE PROC dbo.p AS BEGIN TRY DECLARE @prior INT = 7; "
        "SELECT @prior END TRY BEGIN CATCH BEGIN TRY SELECT ERROR_NUMBER(), @prior; "
        "END TRY BEGIN CATCH SELECT ERROR_MESSAGE() END CATCH; THROW END CATCH;";
    const auto tried=compileRoutine(ms,tryCatchSql);
    require(tried.ok() && std::count_if(tried.ast.nodes.begin(),tried.ast.nodes.end(),
            [](const auto &node){return node.kind==ProceduralKind::TsqlTryCatch;})==2,
            "nested TRY/CATCH or procedure-scoped binding lost");
    const auto nativeTry=good(ms,ms,tryCatchSql);
    require(nativeTry.sql.find("END TRY")!=std::string::npos &&
            nativeTry.sql.find("BEGIN CATCH")!=std::string::npos &&
            nativeTry.sql.find("THROW;")!=std::string::npos && checkSqlScript(ms,nativeTry.sql).ok(),
            "TRY/CATCH or rethrow missing in native generation");
    const auto tryFormat=formatSql(ms,tryCatchSql);
    require(tryFormat.ok() && compileRoutine(ms,tryFormat.sql).ok() &&
            formatSql(ms,tryFormat.sql).sql==tryFormat.sql,
            "T-SQL TRY/CATCH formatting failed to preserve the procedure body");
    good(ms,ms,"CREATE PROCEDURE p AS BEGIN TRY SELECT 1 END TRY BEGIN CATCH END CATCH;");
    const auto raised=good(ms,ms,"CREATE PROC p AS BEGIN TRY DECLARE @state TINYINT=2; "
        "THROW 50000, N'错误: ''值'' 20%%', @state; END TRY BEGIN CATCH SELECT ERROR_STATE(); END CATCH;");
    require(raised.sql.find("THROW 50000, N'错误: ''值'' 20%%', @")!=std::string::npos &&
            raised.modelJson.find("\"throwArguments\"")!=std::string::npos && checkSqlScript(ms,raised.sql).ok(),
            "T-SQL THROW lost a bound parameter or native Unicode message");
    bad(ms,pg,"CREATE PROCEDURE p AS BEGIN THROW 50000, N'failed', 1; END;");
    bad(ms,pg,tryCatchSql);
    for (const auto sql : {
        "CREATE PROCEDURE p AS BEGIN THROW; END;",
        "CREATE PROCEDURE p AS BEGIN THROW 49999, N'low', 0; END;",
        "CREATE PROCEDURE p AS BEGIN THROW 50000, N'bad state', 256; END;",
        "CREATE PROCEDURE p AS BEGIN THROW 50000, @undeclared, 1; END;",
        "CREATE PROCEDURE p AS BEGIN TRY END TRY BEGIN CATCH END CATCH;",
        "CREATE PROCEDURE p AS BEGIN TRY SELECT 1; END TRY SELECT 2; BEGIN CATCH END CATCH;",
        "CREATE PROCEDURE p AS BEGIN TRY SELECT 1; END TRY BEGIN CATCH RAISE; END CATCH;",
        "CREATE PROCEDURE p AS BEGIN TRY SELECT 1; END TRY BEGIN CATCH SELECT @future; END CATCH;",
        "CREATE FUNCTION f() RETURNS INT AS BEGIN BEGIN TRY RETURN 1; END TRY BEGIN CATCH RETURN 0; END CATCH; END;"})
      require(!compileRoutine(ms,sql).ok(),"invalid T-SQL exception control flow accepted");
    {
      const std::string simple = "CREATE FUNCTION p_case(p INT) RETURNS INT DETERMINISTIC "
          "SQL SECURITY INVOKER BEGIN DECLARE v INT DEFAULT p; "
          "CASE v WHEN 1 THEN SET v=8; WHEN NULL THEN SET v=9; ELSE SET v=0; END CASE; RETURN v; END;";
      auto bound = compileRoutine(my, simple);
      require(bound.ok(), "simple procedural CASE did not bind");
      const auto tail = std::find_if(bound.model.nodes.begin(), bound.model.nodes.end(),
          [](const auto &entry) { return entry.syntax.kind == ProceduralKind::Case; });
      require(tail != bound.model.nodes.end() && tail->syntax.hasElse &&
              tail->syntax.children.size() == 2 &&
              std::any_of(tail->code.front().expressions.begin(), tail->code.front().expressions.end(),
                          [](const auto &e) { return e.localSymbol != 0; }),
              "simple CASE lost its selector binding or branch structure");
      const auto convertedCase = good(my, pg, simple);
      require(convertedCase.sql.find("END CASE;") != std::string::npos, "selector was expanded to repeated conditions");
      good(pg, my, convertedCase.sql);
      good(my, ora, "CREATE PROCEDURE p_case() SQL SECURITY INVOKER BEGIN "
                    "CASE 1 WHEN 1 THEN DO 0; ELSE DO 0; END CASE; END;");
      good(ora, ora, "CREATE PROCEDURE p_case AS n NUMBER; BEGIN "
                     "CASE n WHEN 1 THEN NULL; ELSE NULL; END CASE; END;");
      bad(my, ms, simple);
      const auto searched = "CREATE FUNCTION p_case(p INT) RETURNS INT LANGUAGE plpgsql IMMUTABLE "
          "AS $$ BEGIN CASE WHEN p IS NULL THEN RETURN 0; -- preserve comment\n ELSE RETURN p; END CASE; END; $$;";
      good(pg, my, searched);
      const auto values = "CREATE FUNCTION p_case(p INT) RETURNS INT LANGUAGE plpgsql IMMUTABLE "
          "AS $$ BEGIN CASE p WHEN 1,-2 THEN RETURN 7; ELSE RETURN 0; END CASE; END; $$;";
      good(pg, pg, values);
      bad(pg, my, values);
      const auto absentElse = "CREATE FUNCTION p_case(p INT) RETURNS INT LANGUAGE plpgsql IMMUTABLE "
          "AS $$ BEGIN CASE p WHEN 1 THEN RETURN 1; END CASE; END; $$;";
      good(pg, pg, absentElse);
      bad(pg, my, absentElse);
      const auto invalid = compileRoutine(pg, "CREATE FUNCTION p_case(p INT) RETURNS INT LANGUAGE plpgsql "
          "AS $$ BEGIN CASE WHEN p THEN RETURN 1; ELSE RETURN 0; END CASE; END; $$;");
      require(!invalid.ok() && !invalid.diagnostics.empty() &&
              invalid.diagnostics.front().message.find("condition requires a boolean") != std::string::npos,
              "searched WHEN did not use procedural condition validation");
      const std::string unknown = "CREATE PROCEDURE p_case() BEGIN CASE 2 WHEN typo THEN SELECT 1; END CASE; END;";
      const auto diagnostic = compileRoutine(my, unknown);
      require(!diagnostic.ok() && diagnostic.diagnostics.front().code == DiagnosticCode::UnknownColumn &&
              diagnostic.diagnostics.front().range.begin == unknown.find("typo"),
              "CASE operand diagnostic did not point at the unknown symbol");
      require(compileRoutine(my, "CREATE PROCEDURE p_case() BEGIN CASE 'WHEN' WHEN 'THEN' THEN "
                                 "SELECT 'END', 'CASE', ';'; END CASE; END;").ok(),
              "quoted CASE markers were mistaken for control tokens");
      require(!compileRoutine(my, "CREATE PROCEDURE p_case() BEGIN CASE 1 WHEN 1 THEN "
                                  "SELECT 1; END; END;").ok(), "CASE accepted a missing END CASE");
    }
    EmptyDeployedCatalog deployed;
    ConversionOptions hypothetical;hypothetical.catalog=&deployed;
    require(!compile(pg,"SELECT id FROM future_orders;",{},&deployed)->ok(),
            "ordinary diagnostics lost strict missing-object checks");
    for(auto text:{"SELECT o.id FROM future_orders o JOIN future_customers c ON c.id=o.customer_id;",
                   "INSERT INTO future_orders(id) SELECT id FROM future_source;",
                   "UPDATE future_orders SET n=1 WHERE id=2;",
                   "DELETE FROM future_orders WHERE id=2;"})
      good(my,pg,text,hypothetical);
    good(pg,pg,"SELECT future_schema.future_function(id) FROM future_orders;",hypothetical);
    good(pg,pg,"CREATE VIEW future_view AS SELECT id FROM future_orders;",hypothetical);
    bad(pg,pg,"CREATE TABLE owned_shape(id INTEGER);SELECT missing FROM owned_shape;",hypothetical);
    auto unmapped=convertSql(pg,my,"SELECT future_schema.future_function(id) FROM future_orders;",hypothetical);
    require(!unmapped.ok() && !unmapped.diagnostics.empty(),"unmapped routine lost capability check");
    for(const auto& d:unmapped.diagnostics)
      require(d.code!=DiagnosticCode::UnknownTable && d.code!=DiagnosticCode::UnknownRoutine,
              "conversion still requires deployed objects");
    {
      MemoryCatalog routines;
      RoutineDefinition own;own.schema="app";own.name="abs";own.minArguments=own.maxArguments=1;
      own.kind=RoutineKind::Scalar;own.volatility=FunctionVolatility::Immutable;own.resultType=ValueType::Integer;
      routines.routines.push_back(own);
      ConversionOptions context;context.catalog=&routines;context.names.schema="app";
      // A same-spelled deployed UDF is not the portable builtin. Preserve it
      // for the same dialect, require an explicit mapping across dialects.
      good(pg,pg,"SELECT app.abs(1);",context);
      bad(pg,my,"SELECT app.abs(1);",context);
      bad(pg,my,"SELECT abs(1);",context);
    }
    for (auto sql :
         {"SELECT t.id FROM t LEFT JOIN u ON t.id=u.id WHERE t.id IN(SELECT id "
          "FROM z) LIMIT 2;",
          "INSERT INTO t(id,n) VALUES(1,2),(2,NULL);",
          "INSERT INTO t(id) SELECT id FROM u;",
          "UPDATE t SET n=n+1 WHERE id=1;", "DELETE FROM t WHERE id=2;",
          "WITH x AS(SELECT id FROM t) SELECT id,ROW_NUMBER() OVER(ORDER BY "
          "id) rn FROM x;"})
      good(my, pg, sql);
    good(pg, my, "UPDATE t SET n=n+1 WHERE id=1;");
    for(auto source:{my,pg}) {
      auto target=source==my?pg:my;
      bad(source,target,"UPDATE t SET a=a+1,b=a;");
      bad(source,target,"UPDATE t SET a=a+1,b=COALESCE(a,0);");
      bad(source,target,"UPDATE t SET a=a+1,b=(SELECT a);");
      good(source,target,"UPDATE t SET a=1,b=2;");
    }
    good(my,my,"UPDATE t SET a=a+1,b=a;");
    bad(my,pg,"SELECT 1 FROM t HAVING 1=1;");
    bad(pg,my,"SELECT 1 FROM t HAVING 1=1;");
    good(my,pg,"SELECT COUNT(*) FROM t HAVING COUNT(*)>0;");
    bad(my,pg,"UPDATE t SET a=1,a=2;");
    good(pg,pg,"SELECT x IS DISTINCT FROM NULL,x NOT ILIKE 'abc' FROM t;");
    bad(pg,my,"SELECT x IS DISTINCT FROM NULL FROM t;");
    good(sq, sq, "SELECT 2 IS TRUE, 2==1, NULL IS DISTINCT FROM 1;");
    bad(sq, pg, "SELECT 2 IS TRUE;");
    bad(sq, pg, "SELECT FALSE FROM unknown_table;");
    bad(pg,my,"SELECT x NOT ILIKE 'abc' FROM t;");
    auto ordered = good(my, pg, "SELECT id FROM t ORDER BY id DESC LIMIT 2;");
    require(ordered.sql.find("NULLS LAST") != std::string::npos,
            "NULL order lost");
    auto top = good(my, ms, "SELECT id FROM t LIMIT 2;");
    require(top.sql.find("TOP") != std::string::npos, "TOP not lowered");
    auto windowNulls=good(my,pg,"SELECT ROW_NUMBER() OVER w FROM t WINDOW w AS(ORDER BY id);");
    require(windowNulls.sql.find("NULLS FIRST")!=std::string::npos,"window NULL ordering was lost");
    bad(pg,my,"SELECT ROW_NUMBER() OVER(ORDER BY id) FROM t;");
    good(pg,my,"SELECT ROW_NUMBER() OVER(ORDER BY id NULLS FIRST) FROM t;");
    auto batches=checkSqlScript(ms,"SELECT 1\nGO\nSELECT 2\nGO\n");require(batches.ok()&&batches.statements==2,"GO batch boundaries were discarded");
    auto mixed=checkSqlScript(my,"DELIMITER $$\nCREATE FUNCTION f(p INTEGER) RETURNS INTEGER DETERMINISTIC RETURN p+1;$$\nDELIMITER ;\nSELECT 1;");require(mixed.ok()&&mixed.routines==1&&mixed.statements==2,"mixed routine/script check failed");
    {
      const std::string source =
          "DELIMITER //\nCREATE PROCEDURE cursor_owned(IN p_limit INT, OUT total INT) "
          "READS SQL DATA BEGIN "
          "DECLARE v_id, v_amount INT; DECLARE done INT DEFAULT 0; "
          "DECLARE rows_found CURSOR FOR WITH matches AS "
          "(SELECT 1 AS id, 2 AS amount) SELECT id, amount FROM matches WHERE id <= p_limit; "
          "DECLARE CONTINUE HANDLER FOR NOT FOUND SET done=1; "
          "OPEN ROWS_FOUND; read_rows: LOOP FETCH NEXT FROM rows_found INTO v_id, v_amount; "
          "IF done THEN LEAVE read_rows; END IF; SET total=v_amount; END LOOP; "
          "CLOSE rows_found; END//\nDELIMITER ;";
      const auto routine = compileRoutine(my, source);
      require(routine.ok() && routine.runtimeDiagnostics.empty() && routine.ast.cursors.size() == 2,
              routine.diagnostics.empty() ? "valid cursor failed checking" : routine.diagnostics.front().message.c_str());
      bool declaration = false, fetch = false, local = false;
      for (const auto &node : routine.model.nodes) {
        if (node.syntax.kind == ProceduralKind::CursorFetch) {
          fetch = node.syntax.cursor->cursor == 1 && node.syntax.cursor->targets.size() == 2 &&
                  routine.ast.symbols.at(node.syntax.cursor->targets[0]).name == "v_id" &&
                  routine.ast.symbols.at(node.syntax.cursor->targets[1]).name == "v_amount";
        }
        if (node.syntax.kind == ProceduralKind::CursorDeclare) {
          declaration = node.cursorArity == 2 && !node.code.empty();
          for (const auto &query : node.code.queries)
            for (const auto &expr : query.expressions)
              local |= expr.localSymbol == routine.ast.parameters[0];
        }
      }
      require(declaration && fetch && local, "cursor query or FETCH symbol binding lost in the IR");
      const auto rendered = good(my, my, source);
      require(rendered.modelJson.find("\"operation\":\"fetch\"") != std::string::npos &&
              rendered.modelJson.find("\"columnCount\":2") != std::string::npos &&
              rendered.sql.find("READS SQL DATA") != std::string::npos &&
              checkSqlScript(my, rendered.sql).ok(), "cursor round trip lost typed shape or SQL data access");
      bad(my, pg, source);

      const auto scoped = compileRoutine(my, "CREATE PROCEDURE p() BEGIN DECLARE v INT; "
          "DECLARE row_cursor CURSOR FOR SELECT 1; OPEN row_cursor; "
          "BEGIN DECLARE ROW_CURSOR CURSOR FOR SELECT 2; OPEN row_cursor; "
          "FETCH FROM row_cursor INTO v; CLOSE row_cursor; END; "
          "FETCH row_cursor INTO v; CLOSE row_cursor; END;");
      std::vector<ProceduralCursorId> bound;
      for (const auto &node : scoped.model.nodes)
        if (node.syntax.kind == ProceduralKind::CursorFetch) bound.push_back(node.syntax.cursor->cursor);
      require(scoped.ok() && scoped.runtimeDiagnostics.empty() &&
              bound == std::vector<ProceduralCursorId>{2, 1}, "nested cursor scope or cursor name folding failed");

      const auto broken = compileRoutine(my, "CREATE PROCEDURE p() BEGIN DECLARE v INT; "
          "DECLARE row_cursor CURSOR FOR SELECT 1; OPEN missing; FETCH row_cursor INTO missing_var; END;");
      require(!broken.ok() && broken.diagnostics.size() == 2 &&
              broken.diagnostics[0].message.find("undeclared MySQL cursor") != std::string::npos &&
              broken.diagnostics[1].message.find("undeclared procedural variable") != std::string::npos,
              "cursor references and FETCH target bindings did not report independently");
      const auto wrongOrder = compileRoutine(my, "CREATE PROCEDURE p() BEGIN "
          "DECLARE row_cursor CURSOR FOR SELECT 1; DECLARE v INT; END;");
      require(!wrongOrder.ok() && wrongOrder.diagnostics.front().code == DiagnosticCode::InvalidQueryShape,
              "variables declared after a cursor were accepted");
      const auto noVisibleCursor = compileRoutine(my, "CREATE PROCEDURE p() BEGIN "
          "BEGIN DECLARE row_cursor CURSOR FOR SELECT 1; END; OPEN row_cursor; END;");
      require(!noVisibleCursor.ok() &&
              noVisibleCursor.diagnostics.front().message.find("undeclared MySQL cursor") != std::string::npos,
              "cursor escaped its declaration block");

      const std::string wildcard = "CREATE PROCEDURE p() BEGIN DECLARE v INT; "
          "DECLARE c CURSOR FOR SELECT * FROM t; OPEN c; FETCH c INTO v; CLOSE c; END;";
      MemoryCatalog catalog;
      catalog.tables.push_back({"", "", "t", {{"a", ValueType::Integer}, {"b", ValueType::Integer}}});
      auto offline = compileRoutine(my, wildcard);
      auto online = compileRoutine(my, wildcard, {}, &catalog);
      require(offline.ok() && offline.runtimeDiagnostics.empty() && online.ok() &&
              online.runtimeDiagnostics.size() == 1 &&
              online.runtimeDiagnostics[0].message.find("expects 2 target") != std::string::npos,
              "cursor wildcard row width requires reliable catalog information");
      const auto unknownSet = compileRoutine(my, "CREATE PROCEDURE p() BEGIN DECLARE v INT; "
          "DECLARE c CURSOR FOR SELECT * FROM t UNION ALL SELECT 1; OPEN c; FETCH c INTO v; END;");
      require(unknownSet.ok() && unknownSet.runtimeDiagnostics.empty(),
              "an unresolved set operand must leave cursor row width unknown");
      const auto badRuntime = checkSqlScript(my, "SELECT 1;\nDELIMITER //\nCREATE PROCEDURE p() BEGIN "
          "DECLARE v INT; DECLARE c CURSOR FOR SELECT 1; FETCH c INTO v; "
          "OPEN c; OPEN c; CLOSE c; CLOSE c; END//\nDELIMITER ;");
      require(badRuntime.ok() && badRuntime.runtimeDiagnostics.size() == 3 &&
              badRuntime.runtimeDiagnostics.front().range.begin > std::string("SELECT 1;").size(),
              "definite cursor runtime failures became definition errors or lost source offsets");
      const auto conditional = compileRoutine(my, "CREATE PROCEDURE p(IN x INT) BEGIN DECLARE v INT; "
          "DECLARE c CURSOR FOR SELECT 1; IF x=1 THEN OPEN c; END IF; FETCH c INTO v; END;");
      require(conditional.ok() && conditional.runtimeDiagnostics.empty(),
              "uncertain cursor state after IF was treated as definite");
      const auto preparedArity=compileRoutine(my,"CREATE PROCEDURE p() BEGIN "
          "PREPARE known_handle FROM 'SELECT ?,?'; EXECUTE known_handle USING @first; END;");
      require(preparedArity.ok() && preparedArity.runtimeDiagnostics.size()==1 &&
              preparedArity.runtimeDiagnostics.front().code==DiagnosticCode::PreparedRuntime &&
              preparedArity.runtimeDiagnostics.front().message.find("argument count")!=std::string::npos,
              "stored procedure did not check a definitely known PREPARE parameter count");
      const auto releasedHandle=compileRoutine(my,"CREATE PROCEDURE p() BEGIN PREPARE h FROM 'SELECT 1'; "
          "DEALLOCATE PREPARE h; EXECUTE h; END;");
      require(releasedHandle.ok() && releasedHandle.runtimeDiagnostics.size()==1 &&
              releasedHandle.runtimeDiagnostics.front().message.find("deallocated")!=std::string::npos,
              "definitely deallocated handle was not diagnosed");
      const auto uncertainHandle=compileRoutine(my,"CREATE PROCEDURE p(IN choose INT) BEGIN "
          "IF choose=1 THEN PREPARE h FROM 'SELECT ?'; ELSE PREPARE h FROM 'SELECT 2'; END IF; EXECUTE h; END;");
      require(uncertainHandle.ok() && uncertainHandle.runtimeDiagnostics.empty(),
              "one conditional PREPARE definition was treated as definite");
      const auto optionalBlockExit = compileRoutine(my,
          "CREATE PROCEDURE p(IN x INT) BEGIN DECLARE v INT; DECLARE c CURSOR FOR SELECT 1; "
          "scope_block: BEGIN IF x=1 THEN LEAVE scope_block; END IF; OPEN c; END scope_block; "
          "FETCH c INTO v; END;");
      require(optionalBlockExit.ok() && optionalBlockExit.runtimeDiagnostics.empty(),
              "uncertain cursor state after LEAVE became a definite diagnostic");
      const auto forcedBlockExit = compileRoutine(my,
          "CREATE PROCEDURE p() BEGIN DECLARE v INT; DECLARE c CURSOR FOR SELECT 1; OPEN c; "
          "scope_block: BEGIN CLOSE c; LEAVE scope_block; OPEN c; END scope_block; "
          "FETCH c INTO v; END;");
      require(forcedBlockExit.ok() && forcedBlockExit.runtimeDiagnostics.size()==1 &&
              forcedBlockExit.runtimeDiagnostics[0].message.find("not open")!=std::string::npos,
              "block exit did not reach the following cursor read with the closed state");
      const auto continued = compileRoutine(my, "CREATE PROCEDURE p() BEGIN DECLARE v INT; "
          "DECLARE c CURSOR FOR SELECT 1; DECLARE CONTINUE HANDLER FOR SQLEXCEPTION SET v=0; "
          "BEGIN OPEN c; END; OPEN c; END;");
      require(continued.ok() && continued.runtimeDiagnostics.empty(),
              "a continue handler may resume after a failed OPEN");
      const auto exited = compileRoutine(my, "CREATE PROCEDURE p() BEGIN DECLARE v INT; "
          "DECLARE c CURSOR FOR SELECT 1; OPEN c; "
          "BEGIN DECLARE EXIT HANDLER FOR SQLEXCEPTION SET v=0; SET v=1; CLOSE c; END; "
          "FETCH c INTO v; END;");
      require(exited.ok() && exited.runtimeDiagnostics.empty(),
              "an exit handler may skip a cursor operation in its block");
      for (const auto *query : {"TABLE t", "VALUES ROW(1,2)", "(SELECT 1,2)"}) {
        const auto shorthand = compileRoutine(my, std::string("CREATE PROCEDURE p() BEGIN "
            "DECLARE v,w INT; DECLARE c CURSOR FOR ") + query +
            "; OPEN c; FETCH c INTO v,w; END;", {}, &catalog);
        require(shorthand.ok() && shorthand.runtimeDiagnostics.empty(),
                "MySQL cursor rejected a valid query expression");
      }
      const auto badDirection = compileRoutine(my, "CREATE PROCEDURE p() BEGIN DECLARE v INT; "
          "DECLARE next CURSOR FOR SELECT 1; OPEN next; FETCH NEXT INTO v; END;");
      require(!badDirection.ok() && badDirection.diagnostics.front().code == DiagnosticCode::ExpectedToken,
              "FETCH NEXT must be followed by FROM");
      const auto quoted = compileRoutine(my, "CREATE PROCEDURE p() BEGIN DECLARE v INT; "
          "DECLARE `next` CURSOR FOR SELECT 1; OPEN `next`; FETCH `next` INTO v; END;");
      require(quoted.ok() && quoted.runtimeDiagnostics.empty(), "quoted NEXT cursor was parsed as a direction");
    }
    const std::string delimitedFunction =
        "DELIMITER $$\nCREATE FUNCTION f_get_quantity(_id INT) RETURNS INT READS SQL DATA "
        "BEGIN IF _id > 0 THEN\n  _id\n  RETURN (SELECT SUM(id) FROM t_activity WHERE id = _id); "
        "ELSE RETURN (SELECT SUM(id) FROM t_activity); END IF; END$$";
    const auto badStatement = checkSqlScript(my, delimitedFunction);
    require(!badStatement.ok() && !badStatement.diagnostics.empty(),
            "a bare MySQL variable was accepted as a statement");
    const auto bare = badStatement.diagnostics.front().range;
    require(bare.begin == delimitedFunction.find("\n  _id") + 3 &&
            delimitedFunction.substr(bare.begin, bare.end - bare.begin) == "_id",
            "delimiter-wrapped routine syntax error was not located on the stray variable");
    const std::string returnsSubquery =
        "DELIMITER $$\nCREATE FUNCTION f_get_quantity(_id INT) RETURNS INT READS SQL DATA "
        "BEGIN IF _id > 0 THEN RETURN (SELECT SUM(id) FROM t_activity WHERE id = _id); "
        "ELSE RETURN (SELECT SUM(id) FROM t_activity); END IF; "
        "IF _id = 0 THEN RETURN 1; END IF; END$$";
    for (auto dialect : {my, Dialect::MariaDB, Dialect::OceanBase}) {
      require(checkSqlScript(dialect, returnsSubquery).ok(),
              "offline subquery columns were treated as undeclared procedural variables");
      MemoryCatalog catalog;
      TableDefinition table;
      table.name = "t_activity";
      table.columns = {{"id", ValueType::Integer}};
      catalog.tables.push_back(table);
      require(checkSqlScript(dialect, returnsSubquery, {}, &catalog).ok(),
              "catalog-backed RETURN subquery failed to bind its column and parameter");
      catalog.tables.front().columns = {{"other_column", ValueType::Integer}};
      const auto missingColumn = checkSqlScript(dialect, returnsSubquery, {}, &catalog);
      require(!missingColumn.ok() && !missingColumn.diagnostics.empty(),
              "a missing catalog-backed subquery column was accepted");
      for (const auto &error : missingColumn.diagnostics) {
        require(error.code == DiagnosticCode::UnknownColumn &&
                    error.message.find("column not found") != std::string::npos &&
                    returnsSubquery.substr(error.range.begin, error.range.end - error.range.begin) == "id",
                "subquery column error was reported as a procedural variable");
      }
    }
    auto invalidScope=checkSqlScript(my,"CREATE FUNCTION f(p INTEGER) RETURNS INTEGER DETERMINISTIC RETURN not_declared;");require(!invalidScope.ok(),"undeclared variable not diagnosed by script checker");
    for (auto dialect : {my, pg, ora, ms}) {
      const std::string body = dialect == my
          ? "CREATE PROCEDURE p() BEGIN SET missing_one=missing_rhs; SET missing_two=2; END;"
          : dialect == pg
              ? "CREATE PROCEDURE p() LANGUAGE plpgsql AS $$ BEGIN missing_one:=missing_rhs; missing_two:=2; END; $$;"
              : dialect == ora
                  ? "CREATE PROCEDURE p AS BEGIN missing_one:=missing_rhs; missing_two:=2; END;"
                  : "CREATE PROCEDURE p AS BEGIN SET @missing_one=@missing_rhs; SET @missing_two=2; END;";
      const auto verify = [&](const auto &diagnostics, const auto &sql, std::size_t count) {
        require(diagnostics.size() == count, "routine semantic diagnostics were lost or duplicated");
        const std::vector<std::string> expected{"missing_one", "missing_rhs", "missing_two"};
        for (std::size_t i = 0; i < std::min(count, expected.size()); ++i) {
          const auto &error = diagnostics[i];
          const auto span = sql.substr(error.range.begin, error.range.end - error.range.begin);
          require(error.code == DiagnosticCode::UnknownColumn &&
                  span == (dialect == ms ? "@" + expected[i] : expected[i]),
                  "routine diagnostic range or source order is wrong");
        }
      };
      const auto routine = compileRoutine(dialect, body);
      require(!routine.ok() && routine.ast.origin.end == body.size(),
              "semantic errors discarded the routine's structural boundary");
      verify(routine.diagnostics, body, 3);
      LanguageOptions limited;
      limited.limits.diagnostics = 2;
      verify(compileRoutine(dialect, body, limited).diagnostics, body, 2);
      const std::string script = body +
          (dialect == ora ? "\n/\nSELECT 1 + FROM dual;" : "\nSELECT 1 + FROM t;");
      const auto checked = checkSqlScript(dialect, script);
      require(checked.complete && checked.routines == 1 && checked.statements == 2,
              "invalid routine prevented checking the following statement");
      verify(checked.diagnostics, script, 4);
      require(checked.diagnostics.back().range.begin >= body.size(),
              "following statement diagnostic did not map to its source location");
    }
    for(auto dialect:{my,pg,ora,ms}) {
      MemoryCatalog catalog;TableDefinition table;table.database="owned";table.schema=dialect==ora?"OWNED":dialect==my?"owned":"public";table.name=dialect==ora?"T":"t";table.columns={{dialect==ora?"V":"v",ValueType::Integer},{dialect==ora?"ID":"id",ValueType::Integer}};catalog.tables.push_back(table);
      NameResolutionContext names;names.database="owned";names.schema=table.schema;names.dialect=dialect;
      const std::string sql=dialect==my?"CREATE PROCEDURE p(IN v INTEGER) SQL SECURITY INVOKER BEGIN UPDATE t SET v=v+1 WHERE id=1; END;":
          dialect==pg?"CREATE PROCEDURE p(v INTEGER) LANGUAGE plpgsql AS $$ BEGIN UPDATE t SET v=v+1 WHERE id=1; END; $$;":
          dialect==ora?"CREATE PROCEDURE p(v NUMBER) AS BEGIN UPDATE t SET v=v+1 WHERE id=1; END;":
          "CREATE PROCEDURE p @v INTEGER AS BEGIN UPDATE t SET v=@v+1 WHERE id=1; END;";
      auto routine=compileRoutine(dialect,sql,{},&catalog,names);
      if(dialect==pg)require(!routine.ok() && std::any_of(routine.diagnostics.begin(),routine.diagnostics.end(),[](const auto &d){return d.code==DiagnosticCode::AmbiguousColumn;}),"PL/pgSQL local/column conflict not diagnosed");
      else {
        require(routine.ok(),routine.diagnostics.empty()?"no routine":routine.diagnostics.front().message.c_str());bool inspected=false;
        for(const auto &node:routine.model.nodes)for(const auto &q:node.code.queries)if(q.kind==StatementKind::Update){inspected=true;const auto &assignment=q.assignments.at(0);const auto &lhs=q.expressions.at(assignment.targets.at(0));require(lhs.binding.has_value()&&!lhs.localSymbol,"assignment target bound to a local variable");bool local=false;for(const auto &e:q.expressions)local|=e.localSymbol!=0;require(local==(dialect!=ora),"dialect-specific column/local precedence ignored");}
        require(inspected,"routine SQL not inspected");
      }
    }
    good(pg,sq,"SELECT COUNT(*) FILTER(WHERE id>0) FROM t;");
    auto ordinalGrouping=good(pg,ora,"SELECT id,SUM(n) FROM t GROUP BY 1;");
    require(ordinalGrouping.sql.find("GROUP BY \"id\"")!=std::string::npos,"GROUP BY position was not expanded for Oracle");
    bad(pg,ora,"SELECT * FROM t GROUP BY 1;");
    bad(pg,my,"SELECT COUNT(*) FILTER(WHERE id>0) FROM t;");
    for(const auto target:{my,ms}) {
      const auto count=good(pg,target,
          "SELECT COUNT(*) FILTER (WHERE id IS NOT NULL), COUNT(x) FILTER (WHERE id IS NULL) FROM t;");
      const auto function=target==ms?"COUNT_BIG(CASE WHEN":"COUNT(CASE WHEN";
      require(count.sql.find(function)!=std::string::npos &&
              count.sql.find("ELSE NULL END")!=std::string::npos &&
              count.changes.size()==2 &&
              count.changes.front().kind==ConversionChangeKind::AggregateFilter,
              "portable COUNT FILTER must retain NULL behavior and report the target aggregate");
      bad(pg,target,"SELECT COUNT(DISTINCT x) FILTER(WHERE id IS NULL) FROM t;");
      bad(pg,target,"SELECT COUNT(*) FILTER (WHERE id IS NULL) OVER () FROM t;");
      bad(pg,target,"SELECT COUNT(*) FILTER (WHERE t IS NULL) FROM t;");
      bad(pg,target,"SELECT MIN(x) FILTER (WHERE id IS NULL) FROM t;");
    }
    good(pg,ora,"SELECT 1 AS n UNION ALL SELECT 2;");
    good(ora,pg,"SELECT 1 AS n FROM SYS.DUAL UNION SELECT 2 FROM SYS.DUAL INTERSECT SELECT 2 FROM SYS.DUAL;");
    good(my,pg,"WITH q AS(SELECT 1 AS id) SELECT id FROM q UNION ALL SELECT id+1 FROM q;");
    bad(pg,ms,"SELECT 1 INTERSECT ALL SELECT 1;");
    {
      MemoryCatalog catalog; TableDefinition table; table.name="t";
      table.columns={{"x",ValueType::Integer}}; catalog.tables.push_back(table);
      ConversionOptions context; context.catalog=&catalog;
      auto grouping=good(my,ora,"SELECT x+1 AS g FROM t GROUP BY g;",context);
      auto groupedModel=compile(ora,grouping.sql); require(groupedModel->ok() && groupedModel->model[0].expressions.at(groupedModel->model[0].groupBy[0]).kind==ExprKind::Binary,"GROUP alias not expanded for Oracle");
      auto having=good(my,pg,"SELECT SUM(x) AS total FROM t HAVING total>1;",context);
      auto havingModel=compile(pg,having.sql); require(havingModel->ok(),"expanded HAVING target invalid"); const auto &hq=havingModel->model[0]; require(hq.expressions.at(hq.expressions.at(hq.having).operands[0]).kind==ExprKind::Call,"HAVING alias not expanded for PostgreSQL");
      bad(my,ora,"SELECT x+1 AS g FROM t GROUP BY g;");
    }
    ConversionOptions ddl;
    ddl.allowDdlTransactionChange = true;
    {
      MemoryCatalog catalog;ConversionOptions context=ddl;context.catalog=&catalog;
      good(my,pg,"CREATE TABLE script_owned(id INTEGER);INSERT INTO script_owned(id) VALUES(1);SELECT id FROM script_owned;",context);
      bad(my,pg,"CREATE TABLE script_owned(id INTEGER);SELECT missing FROM script_owned;",context);
      auto script=checkSqlScript(my,"CREATE TABLE script_owned(id INTEGER);SELECT missing FROM script_owned;",{},&catalog);require(!script.ok(),"script declaration did not bind the following SELECT");
      script=checkSqlScript(my,"CREATE FUNCTION script_f(p INTEGER) RETURNS INTEGER DETERMINISTIC RETURN p+1;SELECT script_f();",{},&catalog);require(!script.ok(),"new routine signature was not checked in the next statement");
      script=checkSqlScript(my,"CREATE FUNCTION Script_F(p INTEGER) RETURNS INTEGER DETERMINISTIC RETURN p+1;SELECT script_f();",{},&catalog);require(!script.ok(),"MySQL routine names were incorrectly case-sensitive");
    }
    for (auto sql :
         {"CREATE TABLE t(id INTEGER PRIMARY KEY,n DECIMAL(10,2) DEFAULT 0);",
          "ALTER TABLE t ADD n INTEGER;", "CREATE INDEX ix ON t(id);",
          "CREATE VIEW v AS SELECT id FROM t;", "DROP VIEW v;",
          "DROP TABLE t;"})
      good(my, pg, sql, ddl);
    bad(my, pg, "CREATE TABLE t(id INTEGER);");
    good(pg, ora, "CREATE MATERIALIZED VIEW mv AS SELECT id FROM t;", ddl);
    good(ora, pg, "CREATE MATERIALIZED VIEW mv AS SELECT id FROM t;", ddl);
    bad(pg, my, "CREATE MATERIALIZED VIEW mv AS SELECT id FROM t;", ddl);
    bad(pg, ora,
        "CREATE MATERIALIZED VIEW mv AS SELECT id FROM t WITH NO DATA;", ddl);
    bad(my, pg, "SELECT 1; SELECT NOW();");
    bad(my, pg, "SELECT 4/2;");
    good(pg,pg,"MERGE INTO t USING s ON t.id=s.id WHEN MATCHED THEN UPDATE SET n=s.n WHEN NOT MATCHED THEN INSERT(id,n) VALUES(s.id,s.n);");
    bad(pg,ms,"MERGE INTO t USING s ON t.id=s.id WHEN MATCHED THEN UPDATE SET n=s.n;");
    bad(ms,pg,"SELECT 'a'+'b';");
    bad(my,pg,"SELECT '2'+1;");
    bad(my,pg,"SELECT 1='1';");
    bad(my,pg,"SELECT COALESCE(1,'a');");
    bad(my,pg,"CREATE FUNCTION f() RETURNS INTEGER DETERMINISTIC SQL SECURITY INVOKER BEGIN IF 1 THEN RETURN 1; END IF; RETURN 0; END;");
    bad(my,pg,"CREATE FUNCTION f() RETURNS INTEGER DETERMINISTIC SQL SECURITY INVOKER RETURN 'a';");
    good(my,pg,"CREATE FUNCTION choose_value(p INTEGER) RETURNS INTEGER DETERMINISTIC SQL SECURITY INVOKER BEGIN IF p>1 THEN RETURN 2; ELSEIF p=1 THEN RETURN 1; ELSE RETURN 0; END IF; END;");
    good(pg,my,"CREATE FUNCTION choose_value(p INTEGER) RETURNS INTEGER LANGUAGE plpgsql IMMUTABLE AS $$ BEGIN IF p>1 THEN RETURN 2; ELSIF p=1 THEN RETURN 1; ELSE RETURN 0; END IF; END; $$;");
    good(ora,ora,"CREATE FUNCTION choose_value(p INTEGER) RETURN INTEGER AS BEGIN IF p>1 THEN RETURN 2; ELSIF p=1 THEN RETURN 1; ELSE RETURN 0; END IF; END;");
    ConversionOptions shallow;shallow.generation.maxNesting=1;bad(my,pg,"CREATE FUNCTION f(p INTEGER) RETURNS INTEGER DETERMINISTIC BEGIN IF p>1 THEN RETURN 2; END IF; RETURN 0; END;",shallow);
    good(ms,ms,"CREATE FUNCTION f(@p INTEGER) RETURNS INTEGER AS BEGIN IF @p>0 BEGIN RETURN 1; END; RETURN 0; END;");
    bad(ms,ms,"CREATE FUNCTION f(@p BIT) RETURNS INTEGER AS BEGIN IF @p BEGIN RETURN 1; END; RETURN 0; END;");
    good(ora,ora,"CREATE FUNCTION f(p BOOLEAN) RETURN BOOLEAN AS v BOOLEAN:=p; BEGIN IF v THEN RETURN TRUE; ELSE RETURN FALSE; END IF; END;");
    bad(pg,ms,"SELECT 1=1;");
    std::string expanded="CREATE FUNCTION budget_owned(p INTEGER) RETURNS INTEGER DETERMINISTIC BEGIN ";
    for(int i=0;i<500;++i)expanded+="DECLARE v"+std::to_string(i)+" INTEGER DEFAULT p;";
    for(int i=0;i<500;++i)expanded+="SET v0=v0+1;";
    expanded+="RETURN v0;END;";
    auto tinyReport=compileRoutine(my,"CREATE FUNCTION owned_report(p INTEGER) RETURNS INTEGER DETERMINISTIC RETURN p+1;");
    require(tinyReport.ok(),"report fixture did not compile");bool reportBounded=false;
    try{dumpRoutineModel(tinyReport,32);}catch(const std::length_error &){reportBounded=true;}
    require(reportBounded,"routine report ignored its byte budget");
    auto boundedRoutine=compileRoutine(my,expanded);
    require(!boundedRoutine.ok() && std::any_of(boundedRoutine.diagnostics.begin(),boundedRoutine.diagnostics.end(),[](const auto &d){return d.code==DiagnosticCode::ResourceLimit;}),"cumulative routine context expansion was not bounded");
    auto pgCondition=compileRoutine(pg,"CREATE FUNCTION f() RETURNS INTEGER LANGUAGE plpgsql AS $$ BEGIN IF 1 THEN RETURN 1; END IF; RETURN 0; END; $$;");require(!pgCondition.ok(),"numeric PL/pgSQL IF condition accepted");
    bad(my,pg,"SELECT CASE WHEN 1=1 THEN 1 ELSE 'a' END;");
    bad(my,pg,"SELECT 1 WHERE 'yes';");
    bad(sq,pg,"SELECT 1 WHERE 'true';");
    good(my,pg,"SELECT COALESCE('a','b');");
    bad(pg, my, "INSERT INTO t VALUES(1) ON CONFLICT DO NOTHING;");
    bad(my, pg, "UPDATE t SET n=1 LIMIT 1;");
    bad(my, pg, "CREATE TABLE t(id INTEGER AUTO_INCREMENT PRIMARY KEY);", ddl);
    ConversionOptions mapping;
    mapping.qualifiers.push_back({{"old_db"}, {"new_schema"}});
    auto mapped = good(my, pg, "SELECT t.id FROM old_db.t t;", mapping);
    require(mapped.sql.find("new_schema") != std::string::npos,
            "namespace mapping lost");
    auto same = good(my, my, "SELECT id FROM old_db.t;", mapping);
    require(same.sql.find("new_schema") != std::string::npos,
            "same dialect mapping lost");
    std::string fn =
        "CREATE FUNCTION add_one(p INTEGER) RETURNS INTEGER DETERMINISTIC SQL "
        "SECURITY INVOKER BEGIN DECLARE v INTEGER DEFAULT p+1; RETURN v; END;";
    auto converted = good(my, pg, fn);
    require(converted.modelJson.find("boundSymbols") != std::string::npos,
            "routine context absent");
    require(converted.sql.find("\"p\"") != std::string::npos,
            "parameter name changed");
    good(my, pg,
         "CREATE FUNCTION simple_f(p INTEGER) RETURNS INTEGER SQL SECURITY "
         "INVOKER RETURN p+1;");
    auto oracleScope =
        compileRoutine(ora, "CREATE FUNCTION f(p NUMBER) RETURN NUMBER AS v "
                            "NUMBER:=p; BEGIN RETURN v+1; END;");
    require(oracleScope.ok(), "Oracle routine scope not parsed");
    bad(my, ora, "SELECT '' FROM dual;");
    bad(pg, ms, "SELECT CHAR_LENGTH('a');");
    bad(my,pg,"CREATE PROCEDURE p() SQL SECURITY INVOKER SELECT 1;");
    auto returnTrip = good(pg, my, converted.sql);
    require(returnTrip.sql.find("DELIMITER") != std::string::npos,
            "client delimiter absent");
    good(my, pg, returnTrip.sql);
    good(my, pg,
         "CREATE PROCEDURE proc(IN p INTEGER) SQL SECURITY INVOKER BEGIN "
         "DECLARE v INTEGER DEFAULT p; IF v>1 THEN SET v=v+1; ELSE SET v=0; "
         "END IF; WHILE v<5 DO SET v=v+1; END WHILE; INSERT INTO audit_log(n) "
         "VALUES(v); END;");
    good(ms, pg,
         "CREATE FUNCTION f(@p INTEGER) RETURNS INTEGER AS BEGIN DECLARE @v "
         "INTEGER=@p+1; RETURN @v; END;\nGO\n");
    auto nested = compileRoutine(
        pg, "CREATE FUNCTION f(p INTEGER) RETURNS INTEGER LANGUAGE plpgsql AS "
            "$$ DECLARE v INTEGER:=p; BEGIN DECLARE v INTEGER:=2; BEGIN "
            "v:=v+1; END; RETURN v; END; $$;");
    require(nested.ok(), nested.diagnostics.empty()
                             ? "no nested context"
                             : nested.diagnostics.front().message.c_str());
    std::vector<ProceduralScopeId> scopes;
    for (const auto &symbol : nested.ast.symbols)
      if (symbol.kind == SymbolKind::Variable && symbol.name == "v" && symbol.id) scopes.push_back(symbol.scope);
    require(scopes.size() == 2 && scopes[0] != scopes[1], "shadowed variables not distinct");
    {
      const std::string source = "CREATE FUNCTION f(p BIGINT) RETURNS BIGINT LANGUAGE plpgsql AS $$ "
          "<<root_block>> DECLARE v BIGINT := 1; BEGIN DECLARE v INTEGER := root_block.v; "
          "BEGIN root_block.v := $1; END; PERFORM root_block.v; RETURN $1; END root_block; $$;";
      const auto routine = compileRoutine(pg,source);
      require(routine.ok(),routine.diagnostics.empty()?"routine scope regression":routine.diagnostics.front().message.c_str());
      const auto parameter=routine.ast.parameters.front();
      bool found=false, foreignAssignment=false;
      for (const auto &node:routine.model.nodes) {
        if (node.syntax.kind==ProceduralKind::Assign)
          foreignAssignment=routine.ast.symbols.at(node.syntax.target).scope!=node.syntax.scope;
        for (const auto &query:node.code.queries)
          for (const auto &value:query.expressions)
            if (value.kind==ExprKind::Parameter && value.value=="$1") {
              found=true;
              require(value.localSymbol==parameter && node.code.types.get(value.sqlType).bits==64,
                      "PL/pgSQL positional parameter did not preserve its declared type");
            }
      }
      require(found && foreignAssignment,"nested qualified assignment or positional references were lost");
      const auto native=good(pg,pg,source);
      require(native.sql.find("PERFORM ")!=std::string::npos && compileRoutine(pg,native.sql).ok(),
              "PERFORM lost native round-trip semantics");
      const std::string missing = "CREATE PROCEDURE p(f INT) LANGUAGE plpgsql AS $$ BEGIN f := $2; END; $$;";
      const auto missingParam=compileRoutine(pg,missing);
      require(!missingParam.ok() && missingParam.diagnostics.front().range.begin==missing.find("$2") &&
              missingParam.diagnostics.front().range.end==missing.find("$2")+2,
              "out-of-scope positional reference did not point at the parameter");
      const std::string unknownTarget="CREATE PROCEDURE p AS BEGIN missing := 1; END;";
      const std::string invoked =
          "CREATE PROCEDURE relay(counter IN OUT NUMBER) AS BEGIN "
          "notify_owner; notify_owner(); reporting.refresh_api.apply_delta("
          "delta => 2, total => counter); END;";
      const auto calls = compileRoutine(ora, invoked);
      require(calls.ok(), "direct PL/SQL procedure calls failed to compile");
      const auto printed = convertSql(ora, ora, invoked);
      require(printed.ok() && printed.sql.find("\"NOTIFY_OWNER\";") != std::string::npos &&
              printed.sql.find("\"NOTIFY_OWNER\"();") != std::string::npos &&
              printed.sql.find("\"DELTA\" => 2, \"TOTAL\" => \"RELAY\".\"COUNTER\"") != std::string::npos &&
              printed.sql.find("CALL ") == std::string::npos && convertSql(ora, ora, printed.sql).ok(),
              "direct PL/SQL procedure calls did not preserve syntax and scope");
      require(!convertSql(ora, pg, invoked).ok(),
              "direct PL/SQL procedure calls were silently moved to another dialect");
      const std::string block =
          "-- retain source offsets\n<<outer_block>>\nDECLARE v NUMBER := 2;\nBEGIN "
          "BEGIN outer_block.v := outer_block.v + 3; END; notify_owner(v); END outer_block;\n/\n";
      const auto compiledBlock = compileRoutine(ora, block);
      require(compiledBlock.ok() && compiledBlock.ast.anonymousBlock && compiledBlock.ast.name.empty() &&
              compiledBlock.ast.origin.begin == block.find("<<"),
              "anonymous Oracle block did not preserve origin and inner scopes");
      const auto blockScript = checkSqlScript(ora, block + "SELECT 17 FROM DUAL;");
      require(blockScript.ok() && blockScript.statements == 2 && blockScript.routines == 1,
              "anonymous Oracle block did not keep its statement boundary");
      const auto outputBlock = convertSql(ora, ora, block);
      require(outputBlock.ok() && outputBlock.sql.find("CREATE ") == std::string::npos &&
              outputBlock.sql.find("\n/") != std::string::npos && compileRoutine(ora, outputBlock.sql).ok(),
              "anonymous block acquired a stored declaration while emitting");
      require(!convertSql(ora, pg, block).ok(), "an anonymous Oracle block crossed dialects");
      const NameResolutionContext dynamicNames{"app", "PUBLIC", ora};
      MemoryCatalog database;
      database.tables.push_back({"app", "PUBLIC", "REPORT_INPUT", {}, true, true});
      ScriptContext dynamicContext(ora, &database, dynamicNames);
      require(dynamicContext.current(), "initial dynamic SQL fixture catalog is unavailable");
      const auto dynamicBlock = compileRoutine(ora,
          "BEGIN EXECUTE IMMEDIATE 'DROP TABLE report_input'; END;");
      require(dynamicBlock.ok() && !dynamicContext.observe(dynamicBlock) && !dynamicContext.current(),
              "an executing anonymous SQL block left outdated schema metadata in scope");

      {
        const NameResolutionContext names{"app", "PUBLIC", ora};
        const std::string package =
            "CREATE PACKAGE public.orders_api AS "
            "PROCEDURE send_notice(amount NUMBER, flag NUMBER DEFAULT 0); "
            "PROCEDURE send_notice(message VARCHAR2); "
            "FUNCTION calc_number(input_value NUMBER) RETURN NUMBER; END orders_api;\n/\n";
        const auto valid = checkSqlScript(ora, package +
            "BEGIN orders_api.send_notice(amount => public.orders_api.calc_number(input_value => 42)); END;",
            {}, nullptr, names);
        require(valid.ok() && valid.statements == 2, "packaged routine signatures did not bind after CREATE PACKAGE");
        const auto invalid = checkSqlScript(ora, package +
            "SELECT public.orders_api.calc_number(wrong_parameter => 42) FROM DUAL;",
            {}, nullptr, names);
        require(!invalid.ok() && std::any_of(invalid.diagnostics.begin(), invalid.diagnostics.end(),
            [](const auto &diag) { return diag.code == DiagnosticCode::RoutineArgumentName; }),
            "unknown named argument of script-declared package member went unnoticed");
        const auto dropped = checkSqlScript(ora, package +
            "DROP PACKAGE public.orders_api; SELECT public.orders_api.calc_number(42) FROM DUAL;",
            {}, nullptr, names);
        require(!dropped.ok() && std::any_of(dropped.diagnostics.begin(), dropped.diagnostics.end(),
            [](const auto &diag) { return diag.code == DiagnosticCode::UnknownRoutine; }),
            "a dropped fully qualified package function stayed visible");
      }
      const auto undeclared=compileRoutine(ora,unknownTarget);
      require(!undeclared.ok() && undeclared.diagnostics.front().range.begin==unknownTarget.find("missing"),
              "assignment error underlined the assignment operator instead of the target");
      require(!compileRoutine(ora,"CREATE PROCEDURE p(input_value IN NUMBER) AS BEGIN input_value := 1; END;").ok(),
              "read-only Oracle IN parameter accepted as an assignment target");
      require(compileRoutine(ora,"CREATE PROCEDURE p(input_value IN OUT NUMBER) AS BEGIN input_value := 1; END;").ok(),
              "Oracle IN OUT parameter refused as an assignment target");
      require(!compileRoutine(pg,"CREATE PROCEDURE p() LANGUAGE plpgsql AS $$ BEGIN SELECT 1; END; $$;").ok(),
              "bare row-producing SELECT accepted as a PL/pgSQL statement");
    }
    bad(my, pg,
        "CREATE FUNCTION f(p INTEGER) RETURNS INTEGER BEGIN RETURN missing+1; "
        "END;");
    bad(my, pg,
        "CREATE FUNCTION f() RETURNS INTEGER BEGIN DECLARE v INTEGER; DECLARE "
        "v INTEGER; RETURN 0; END;");
    bad(my, pg,
        "CREATE PROCEDURE p() BEGIN DECLARE CONTINUE HANDLER FOR SQLEXCEPTION "
        "SET x=1; END;");
    ConversionOptions cancelled;
    cancelled.language.shouldStop = [] { return true; };
    bad(my, pg, fn, cancelled);
    ConversionOptions limited;
    limited.generation.maxBytes = 19;
    bad(my, pg, "SELECT 1; SELECT 2;", limited);
    ConversionOptions smallReport;
    smallReport.maxModelBytes = 128;
    const auto withoutReport = good(my, pg, "SELECT 1; SELECT 2;", smallReport);
    require(withoutReport.modelReportTruncated && withoutReport.modelJson.empty() &&
            checkSqlScript(pg, withoutReport.sql).ok(),
            "a model byte limit must not discard validated SQL");
    const auto routineWithoutReport = good(my, pg, fn, smallReport);
    require(routineWithoutReport.modelReportTruncated && !routineWithoutReport.sql.empty(),
            "a routine model byte limit must not discard validated SQL");
    smallReport.maxModelBytes = 0;
    const auto skipReport = good(my, pg, "SELECT 1;", smallReport);
    require(!skipReport.modelReportTruncated && skipReport.modelJson.empty(),
            "conversion without a model must skip serialization");
    auto async =
        std::async(std::launch::async, [&] { return good(my, pg, fn).sql; });
    require(async.get() == converted.sql,
            "non-deterministic/thread-unsafe conversion");
    std::cout << "PASS conversion: DML, DDL, views, materialized views, "
                 "routine scopes, atomicity, resource limits\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "FAIL conversion: " << e.what() << '\n';
    return 1;
  }
}
