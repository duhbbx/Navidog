#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"

#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/compiler/outline.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include <algorithm>
#include <functional>
#include <future>
#include <iostream>
#include <random>
#include <stdexcept>

using namespace quesail::sql::compiler;
namespace {
void check(bool value, const char *expression, int line) {
  if (!value)
    throw std::runtime_error(std::string("line ") + std::to_string(line) +
                             ": " + expression);
}
#define CHECK(expression) check(bool(expression), #expression, __LINE__)
void success(const Compilation &c) {
  if (!c.ok())
    throw std::runtime_error(
        c.diagnostics.empty() ? "not valid" : c.diagnostics.front().message);
}
bool has(const Compilation &c, DiagnosticCode code) {
  for (const auto &d : c.diagnostics)
    if (d.code == code)
      return true;
  return false;
}
const ModelExpression &projection(const Compilation &c, std::size_t index = 0) {
  return c.model.at(0).expressions.at(
      c.model.at(0).projections.at(index).expression);
}
void redshiftSuperSessionSettings() {
  constexpr auto dialect = Dialect::PostgreSQL;
  LanguageOptions options;
  options.extension = SqlExtension::Redshift;
  const std::string sql = "CREATE TABLE events (payload SUPER); "
      "SELECT payload.Attributes.Items[0].EventType FROM events; "
      "SET enable_case_sensitive_super_attribute TO ON; "
      "SELECT payload.Attributes.Items[0].EventType FROM events; "
      "BEGIN; SET LOCAL enable_case_sensitive_super_attribute = OFF; "
      "SELECT payload.Attributes.Items[0].EventType FROM events; "
      "ROLLBACK; SELECT payload.Attributes.Items[0].EventType FROM events; "
      "SET enable_case_sensitive_identifier = true; "
      "SELECT payload.\"Mixed\" AS \"Result\" FROM events; "
      "SET navigate_super_null_on_error = OFF; SELECT payload.Attributes FROM events; "
      "RESET ALL; SELECT payload.Attributes FROM events;";
  const auto compiled = compile(dialect, sql, options);
  success(*compiled);
  const auto checkPath = [&](std::size_t index, const char *attribute, const char *key) {
    const auto &query = compiled->model.at(index);
    const auto &projection = query.expressions.at(query.projections.front().expression);
    CHECK(projection.kind == ExprKind::Subscript && projection.value == ".");
    const auto &brackets = query.expressions.at(projection.operands.front());
    const auto &prefix = query.expressions.at(brackets.operands.front());
    CHECK(prefix.redshiftSuperColumnParts == 1 && prefix.name[1] == attribute);
    CHECK(query.expressions.at(projection.operands.back()).value == key);
    CHECK(query.projections.front().alias == "eventtype");
  };
  checkPath(1, "attributes", "eventtype");
  checkPath(3, "Attributes", "EventType");
  checkPath(6, "attributes", "eventtype");
  checkPath(8, "Attributes", "EventType");
  const auto &quoted = compiled->model.at(10);
  CHECK(quoted.expressions.at(quoted.projections.front().expression).name.back() == "Mixed");
  CHECK(quoted.projections.front().alias == "Result");
  CHECK(!compiled->model.at(12).context.redshiftSuperSettings->nullOnNavigationError);
  CHECK(compiled->model.at(14).context.redshiftSuperSettings->nullOnNavigationError);
  CHECK(!compiled->model.at(14).context.redshiftSuperSettings->caseSensitiveAttributes);
  const auto model = dumpModel(*compiled);
  CHECK(model.find("\"redshiftSuperOption\"") != std::string::npos);
  CHECK(model.find("\"redshiftSuperSettings\"") != std::string::npos);
  NameResolutionContext names;
  names.redshiftSuperSettings.emplace();
  names.redshiftSuperSettings->caseSensitiveAttributes = true;
  const auto reset = compile(dialect, "SET enable_case_sensitive_super_attribute TO OFF; "
      "RESET enable_case_sensitive_super_attribute; SELECT JSON_PARSE('{}').Mixed;", options, nullptr, names);
  success(*reset);
  CHECK(reset->model.at(2).context.redshiftSuperSettings->caseSensitiveAttributes);
  CHECK(reset->model.at(2).projections.front().alias == "mixed");
}

void spannerChangeReadModel() {
  using Slot = SpannerReadArgument;
  LanguageOptions language;
  language.extension = SqlExtension::SpannerPostgres;
  const std::string source = "CREATE CHANGE STREAM \"Clicks\" FOR ALL; "
      "SELECT * FROM spanner.\"read_json_Clicks\"(heartbeat_milliseconds => $2, start_timestamp => $1);";
  const auto compiled = compile(Dialect::PostgreSQL, source, language);
  success(*compiled);
  const auto &query = compiled->model.at(compiled->model.roots.back() - 1);
  const auto &table = query.tables.front();
  const auto &read = *table.spannerChangeRead;
  CHECK(read.stream == "Clicks" && read.streamKnown && read.arguments.size() == 2);
  CHECK(read.arguments.front().slot == Slot::HeartbeatMilliseconds && read.arguments.front().association == "=>");
  CHECK(compiled->source.slice(read.arguments.front().origin) == "heartbeat_milliseconds => $2");
  CHECK(compiled->model.types.get(query.expressions.at(read.arguments.front().expression).sqlType).bits == 64);
  const auto &timestamp = compiled->model.types.get(query.expressions.at(read.arguments.back().expression).sqlType);
  CHECK(timestamp.family == TypeFamily::Timestamp && timestamp.timeZone == TimeZoneKind::With);
  CHECK(table.definition->columns.front().name == "read_json_Clicks");
  CHECK(table.definition->columns.front().sqlType->opaqueName == std::vector<std::string>{"jsonb"});
  CHECK(dumpAST(*compiled).find("\"spannerChangeRead\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"streamKnown\":true") != std::string::npos);
  CHECK(!generateSql(compiled->model, Dialect::PostgreSQL).ok());

  language.extension = SqlExtension::Spanner;
  const std::string google = "SELECT ChangeRecord FROM READ_tracking(@start, NULL, NULL, @interval);";
  const auto googleModel = compile(Dialect::GoogleSql, google, language);
  success(*googleModel);
  const auto &googleTable = googleModel->model.at(0).tables.front();
  const auto &type = *googleTable.definition->columns.front().sqlType;
  CHECK(type.arrayDimensions == 1 && type.structured && type.structured->names.size() == 3);
  CHECK(type.structured->fields[0].structured->names.front() == "commit_timestamp");
  CHECK(type.structured->fields[0].structured->fields[5].structured->names.back() == "ordinal_position");
  CHECK(type.structured->fields[2].arrayDimensions == 1);
}
void spannerChangeStreamModel() {
  LanguageOptions language;
  language.extension = SqlExtension::SpannerPostgres;
  const std::string source = "CREATE CHANGE STREAM reporting FOR events(), other_events "
      "WITH (retention_period = '36h', value_capture_type = 'NEW_VALUES', exclude_insert = true);";
  const auto compiled = compile(Dialect::PostgreSQL, source, language);
  success(*compiled);
  const auto &syntax = *compiled->statements.front().spannerChangeStream;
  const auto &model = *compiled->model.at(0).spannerChangeStream;
  CHECK(syntax.name.size() == 1 && model.name.size() == 2 && model.name[0] == "public");
  CHECK(model.action == SpannerStreamAction::Create && model.tracking == SpannerStreamTracking::Tables);
  CHECK(model.targets.size() == 2 && model.targets[0].columns && model.targets[0].columns->empty());
  CHECK(!model.targets[1].columns);
  CHECK(compiled->source.slice(model.targets[0].origin) == "events()");
  CHECK(model.options.size() == 3);
  CHECK(std::get<SpannerStreamDuration>(model.options[0].value).seconds == 129600);
  CHECK(std::get<SpannerStreamCapture>(model.options[1].value) == SpannerStreamCapture::NewValues);
  CHECK(std::get<bool>(model.options[2].value));
  CHECK(dumpAST(*compiled).find("\"spannerChangeStream\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"seconds\":129600") != std::string::npos);
  const auto outline = outlineSql(Dialect::PostgreSQL, source, language);
  CHECK(outline.roots.size() == 1 && outline.roots[0].label == "CREATE CHANGE STREAM reporting");

  MemoryCatalog catalog;
  TableDefinition view;
  view.schema = "public";
  view.name = "event_view";
  view.kindKnown = true;
  view.kind = ObjectKind::View;
  catalog.tables.push_back(std::move(view));
  const auto invalid = compile(Dialect::PostgreSQL, "CREATE CHANGE STREAM reporting FOR event_view;", language, &catalog);
  CHECK(has(*invalid, DiagnosticCode::UnknownTable));

  language.extension = SqlExtension::Spanner;
  TableDefinition backing;
  backing.database = "fixture";
  backing.schema = "analytics";
  backing.name = "demand";
  backing.columns = {{"id", ValueType::Integer}, {"units", ValueType::Integer}};
  backing.primaryKey = {"id"};
  backing.primaryKeyKnown = true;
  catalog.tables.push_back(std::move(backing));
  const std::string google = "CREATE CHANGE STREAM reporting FOR ANALYTICS.DEMAND(Units) "
      "OPTIONS (retention_period = '36h', exclude_update = NULL, value_capture_type = 'OLD_AND_NEW_VALUES');";
  const auto stream = compile(Dialect::GoogleSql, google, language, &catalog,
                              {"fixture", "", Dialect::GoogleSql});
  success(*stream);
  const auto &typed = *stream->model.at(0).spannerChangeStream;
  CHECK(typed.name == std::vector<std::string>{"reporting"});
  CHECK(typed.targets[0].table == (std::vector<std::string>{"analytics", "demand"}));
  CHECK(typed.targets[0].columns == std::vector<std::string>{"units"});
  CHECK(std::get<SpannerStreamDuration>(typed.options[0].value).seconds == 129600);
  CHECK(std::holds_alternative<std::monostate>(typed.options[1].value));
  CHECK(stream->source.slice(typed.targets[0].origin) == "ANALYTICS.DEMAND(Units)");
}

void spannerViewSecurityModel() {
  LanguageOptions options;
  options.extension = SqlExtension::SpannerPostgres;
  const auto pg = compile(Dialect::PostgreSQL, "CREATE VIEW report WITH (security_invoker = false) "
      "SQL SECURITY DEFINER AS SELECT 1 AS id;", options);
  success(*pg);
  const auto &syntax = *pg->statements.front().ddl->spannerViewSecurity;
  const auto &model = *pg->model.at(0).ddl->spannerViewSecurity;
  CHECK(syntax.explicitClause && syntax.postgresInvokerOption == false);
  CHECK(model.mode == SpannerViewSecurityMode::Definer);
  CHECK(pg->source.slice(syntax.origin) == "WITH (security_invoker = false) SQL SECURITY DEFINER");
  CHECK(dumpAST(*pg).find("\"spannerViewSecurity\"") != std::string::npos);
  CHECK(dumpModel(*pg).find("\"postgresInvokerOption\":false") != std::string::npos);

  options.extension = SqlExtension::Spanner;
  const std::string source = "CREATE OR REPLACE VIEW report SQL SECURITY INVOKER AS SELECT 1 AS id;";
  const auto google = compile(Dialect::GoogleSql, source, options);
  success(*google);
  CHECK(google->model.at(0).ddl->spannerViewSecurity->mode == SpannerViewSecurityMode::Invoker);
  FormatOptions formatOptions;
  formatOptions.language = options;
  const auto formatted = formatSql(Dialect::GoogleSql, source, {}, formatOptions);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compile(Dialect::GoogleSql, formatted.sql, options));
}

void spannerViewDependencyModel() {
  constexpr auto dialect = Dialect::GoogleSql;
  LanguageOptions options;
  options.extension = SqlExtension::Spanner;
  const NameResolutionContext names{"fixture", "", dialect};
  const auto compiled = compile(dialect, "CREATE TABLE events (id INT64 NOT NULL, kind STRING(MAX), extra STRING(MAX)) "
      "PRIMARY KEY (id); CREATE VIEW report SQL SECURITY INVOKER AS "
      "SELECT e.id FROM events e WHERE e.kind IS NOT NULL;", options, nullptr, names);
  success(*compiled);
  const auto &report = compiled->model.at(1);
  CHECK(report.spannerViewReferences && report.spannerViewReferences->size() == 1);
  const auto &reference = report.spannerViewReferences->front();
  CHECK(reference.relation == "events");
  CHECK(reference.columns == (std::vector<std::string>{"id", "kind"}));
  CHECK(reference.projectedColumns == std::vector<std::string>{"id"});
  CHECK(compiled->source.slice(reference.origin) == "events");
  CHECK(dumpModel(*compiled).find("\"spannerViewReferences\"") != std::string::npos);
  ScriptContext outer(dialect, nullptr, names);
  for (const auto root : compiled->model.roots) CHECK(!outer.observe(compiled->model, root));
  const auto blocked = compile(dialect, "ALTER TABLE events DROP COLUMN kind;", options, &outer, names);
  CHECK(has(*blocked, DiagnosticCode::InvalidQueryShape));
  const auto released = compile(dialect, "DROP VIEW report; ALTER TABLE events DROP COLUMN kind;", options, &outer, names);
  success(*released);
}

void redshiftSuperRowSourceModel() {
  constexpr auto dialect = Dialect::PostgreSQL;
  LanguageOptions options;
  options.extension = SqlExtension::Redshift;
  MemoryCatalog catalog;
  const auto superType = catalogTypeFromText({dialect, options.extension}, "SUPER");
  CHECK(superType && superType->flavor == "redshift-super");
  catalog.tables.push_back({{}, {}, "events", {{"payload", valueCategory(*superType),
      std::make_shared<const SqlType>(*superType)}}, true, true});
  const std::string sql = "SELECT u.item.kind, u.offset_col, attr FROM events e, "
      "UNNEST(e.payload) WITH OFFSET AS u(item), UNPIVOT u.item AS entry AT attr;";
  const auto compiled = compile(dialect, sql, options, &catalog);
  success(*compiled);
  const auto &query = compiled->model.at(0);
  CHECK(query.tables.size() == 3);
  const auto &unnest = *query.tables[1].redshiftSuperSource;
  const auto &unpivot = *query.tables[2].redshiftSuperSource;
  CHECK(unnest.syntax.kind == RedshiftSuperSourceKind::Unnest && unnest.syntax.withOffset);
  CHECK(unnest.syntax.valueName == "item" && unnest.syntax.keyName == "offset_col");
  CHECK(unpivot.syntax.kind == RedshiftSuperSourceKind::ObjectUnpivot && unpivot.syntax.keyName == "attr");
  CHECK(unnest.argumentTables.size() == 1 && unnest.argumentTables[0] == 0);
  const auto &arrayBinding = query.expressions.at(unnest.syntax.input).binding;
  const auto &objectBinding = query.expressions.at(unpivot.syntax.input).binding;
  CHECK(arrayBinding && arrayBinding->table == 0);
  CHECK(objectBinding && objectBinding->table == 1);
  CHECK(query.tables[1].definition->columns[0].sqlType->flavor == "redshift-super");
  CHECK(query.tables[1].definition->columns[1].type == ValueType::Integer);
  CHECK(query.tables[2].definition->columns[1].type == ValueType::String);
  CHECK(compiled->source.slice(unnest.syntax.origin) == "UNNEST(e.payload) WITH OFFSET AS u(item)");
  CHECK(dumpAST(*compiled).find("\"redshiftSuperSource\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"kind\":\"object-unpivot\"") != std::string::npos);
}

void edbPublicPackageTypeBindings() {
  constexpr auto dialect = Dialect::PostgreSQL;
  LanguageOptions options;
  options.extension = SqlExtension::EdbAdvancedServer;
  const NameResolutionContext names{"app", "public", dialect};
  const auto specification = compile(dialect, "CREATE PACKAGE public.inventory AS "
      "TYPE stock_row IS RECORD (quantity integer NOT NULL DEFAULT 2); "
      "TYPE stock_cursor IS REF CURSOR RETURN stock_row; END;", options, nullptr, names);
  success(*specification);
  const auto &type = specification->model.at(0).package->declarations.front();
  CHECK(type.kind == PackageDeclarationKind::RecordType && type.recordFields.size() == 1);
  CHECK(type.recordFields.front().notNull && type.recordFields.front().initializer != 0);
  CHECK(dumpModel(*specification).find("\"kind\":\"ref-cursor-type\"") != std::string::npos);
  CHECK(dumpAST(*specification).find("\"kind\":\"record-type\"") != std::string::npos);

  ScriptContext catalog(dialect, nullptr, names);
  CHECK(!catalog.observe(specification->model, specification->model.roots.front()));
  const auto types = catalog.findEdbPackageTypes(names, {"public", "inventory"});
  CHECK(types.size() == 2 && types.front().recordFields.front().initializer == 0 &&
        types.front().recordFields.front().catalogDefault);
  const auto block = compileRoutine(dialect, "DECLARE row_value public.inventory.stock_row; "
      "handle public.inventory.stock_cursor; BEGIN row_value.quantity := 4; END;", options, &catalog, names);
  if (!block.ok()) throw std::runtime_error(block.diagnostics.empty() ? "EDB block incomplete" : block.diagnostics.front().message);
  const auto row = std::find_if(block.ast.symbols.begin(), block.ast.symbols.end(),
                                [](const auto &symbol) { return symbol.name == "row_value"; });
  const auto handle = std::find_if(block.ast.symbols.begin(), block.ast.symbols.end(),
                                   [](const auto &symbol) { return symbol.name == "handle"; });
  CHECK(row != block.ast.symbols.end() && row->oracleRecordType != 0);
  CHECK(handle != block.ast.symbols.end() && handle->oracleRefCursorType != 0);
  CHECK(block.records.at(row->id)->columns.front().name == "quantity");
  CHECK(block.ast.oracleRefCursorTypes.at(handle->oracleRefCursorType).resultRecord == row->oracleRecordType);
}
void compatibleProductFrontends() {
  for (const auto *product : {"dolt", "greatsql", "polardb-mysql", "selectdb",
                              "timescaledb", "turso", "cloudflare-d1", "rqlite"}) {
    const auto profile = parseDialectProfile(product);
    CHECK(profile && profile->extension != SqlExtension::None);
    CHECK(dialectProfileName(*profile) == product);
  }
  LanguageOptions language;
  language.extension = SqlExtension::Dolt;
  const std::string source = "SELECT a.id FROM orders AS OF 'release' AS a "
      "JOIN orders AS OF 'main' AS b ON a.id = b.id;";
  const auto snapshot = compile(Dialect::MySQL, source, language);
  success(*snapshot);
  const auto &query = snapshot->model.at(snapshot->model.roots.front() - 1);
  CHECK(query.tables.size() == 2);
  CHECK(query.tables[0].doltRevision && query.tables[1].doltRevision);
  const auto &left = *query.tables[0].doltRevision;
  const auto &right = *query.tables[1].doltRevision;
  CHECK(query.expressions.at(left.expression).value == "release" && !left.ignoredOnCte);
  CHECK(query.expressions.at(right.expression).value == "main" && !right.ignoredOnCte);
  CHECK(snapshot->source.slice(left.origin) == "AS OF 'release'");
  CHECK(!query.catalogChecked);
  CHECK(dumpModel(*snapshot).find("\"doltRevision\"") != std::string::npos);
  CHECK(!compile(Dialect::MySQL, source)->ok());

  const auto cte = compile(Dialect::MySQL,
      "WITH v AS (SELECT 1 AS id) SELECT id FROM v AS OF 'absent';", language);
  success(*cte);
  const auto &read = cte->model.at(cte->model.roots.front() - 1).tables.front();
  CHECK(read.query && read.doltRevision && read.doltRevision->ignoredOnCte);
  CHECK(read.definition && read.definition->columns.front().name == "id");

  language.extension = SqlExtension::TimescaleDb;
  const auto aggregate = compile(Dialect::PostgreSQL,
      "CREATE MATERIALIZED VIEW totals WITH (timescaledb.continuous, timescaledb.materialized_only = false) "
      "AS SELECT time_bucket(INTERVAL '1 hour', ts) AS bucket, SUM(value) FROM readings "
      "GROUP BY bucket WITH NO DATA;", language);
  success(*aggregate);
  const auto &root = aggregate->model.at(aggregate->model.roots.front() - 1);
  CHECK(root.ddl);
  const auto &view = *root.ddl;
  CHECK(view.withNoData && view.timescaleContinuousAggregate &&
        view.timescaleContinuousAggregate->materializedOnly == false);
  CHECK(dumpModel(*aggregate).find("\"timescaleContinuousAggregate\"") != std::string::npos);
  const auto bucket = compile(Dialect::PostgreSQL,
      "SELECT time_bucket(INTERVAL '1 hour', TIMESTAMPTZ '2026-01-01 01:30:00+00'), "
      "time_bucket(10::bigint, 27::integer);", language);
  success(*bucket);
  const auto bucketTime = bucket->model.types.get(projection(*bucket).sqlType);
  const auto bucketIndex = bucket->model.types.get(projection(*bucket, 1).sqlType);
  CHECK(bucketTime.family == TypeFamily::Timestamp && bucketTime.timeZone == TimeZoneKind::With);
  CHECK(bucketIndex.family == TypeFamily::Integer && bucketIndex.bits == 64);

  language.extension = SqlExtension::Turso;
  const auto vector = compile(Dialect::SQLite,
      "SELECT vector32('[1,0,0]'), vector_distance_cos(vector('[1,0,0]'), vector('[1,0,0]'));", language);
  success(*vector);
  CHECK(vector->model.types.get(projection(*vector).sqlType).family == TypeFamily::Binary);
  CHECK(vector->model.types.get(projection(*vector, 1).sqlType).family == TypeFamily::Floating);

  language.extension = SqlExtension::CloudflareD1;
  const auto d1 = compile(Dialect::SQLite, "SELECT ?2, '?3';", language);
  success(*d1);
  CHECK(d1->tokens.at(1).kind == TokenKind::Parameter && d1->tokens.at(1).value == "?2");
  CHECK(d1->tokens.at(3).kind == TokenKind::String);
  const auto named = compile(Dialect::SQLite, "SELECT :named;", language);
  CHECK(has(*named, DiagnosticCode::UnsupportedSyntax));
  CHECK(named->source.slice(named->diagnostics.front().range) == ":named");
}
void warehouseSqlFrontends() {
  const auto spark = compile(Dialect::SparkSql,
      "SELECT t.id FROM (SELECT 3 AS id) t DISTRIBUTE BY t.id SORT BY t.id DESC NULLS LAST;");
  success(*spark);
  const auto &query = spark->model.at(spark->model.roots.front() - 1);
  CHECK(query.sparkPartitioning && query.orderBy.empty());
  const auto &partitioning = *query.sparkPartitioning;
  CHECK(!partitioning.cluster && partitioning.keys.size() == 1 && partitioning.localOrder.size() == 1);
  CHECK(query.expressions.at(partitioning.keys.front()).binding);
  CHECK(partitioning.localOrder.front().descending && partitioning.localOrder.front().nulls == "LAST");
  CHECK(spark->source.slice(partitioning.origin) == "DISTRIBUTE BY t.id SORT BY t.id DESC NULLS LAST");
  CHECK(dumpModel(*spark).find("\"sparkPartitioning\"") != std::string::npos);
  const auto formatted = formatSql(Dialect::SparkSql, "select :threshold as minimum, :group as category;");
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find(":threshold") != std::string::npos);
  CHECK(formatted.sql.find(":group") != std::string::npos);
  const auto rebound = compile(Dialect::SparkSql, formatted.sql);
  success(*rebound);
  CHECK(projection(*rebound, 1).value == ":group");

  LanguageOptions options;
  options.extension = SqlExtension::BigQuery;
  const auto google = compile(Dialect::GoogleSql,
      "SELECT ['a', r'\\d+'], CAST(42 AS INT64), @minimum, [1,2.5] FROM `demo.analytics.events`;", options);
  success(*google);
  const auto &read = google->model.at(google->model.roots.front() - 1);
  CHECK((read.tables.front().name == std::vector<std::string>{"demo", "analytics", "events"}));
  const auto &array = projection(*google);
  CHECK(array.kind == ExprKind::ArrayConstructor && array.operands.size() == 2);
  CHECK(read.expressions.at(array.operands.back()).value == "\\d+");
  const auto &integer = google->model.types.get(projection(*google, 1).sqlType);
  CHECK(integer.family == TypeFamily::Integer && integer.bits == 64);
  CHECK(projection(*google, 2).kind == ExprKind::Parameter && projection(*google, 2).value == "@minimum");
  const auto &widened = google->model.types.get(projection(*google, 3).sqlType);
  CHECK(widened.family == TypeFamily::Floating && widened.bits == 64 && widened.arrayDimensions == 1);
  CHECK(google->source.slice(read.expressions.at(array.operands.back()).origin) == "r'\\d+'");

  const auto literals = compile(Dialect::GoogleSql,
      R"sql(SELECT '\xE9\U0001F600', b'\000' /* joined */ B'\377', r'\u00E9',
                   DATE '20\x32\x36' '-12-05', '\u0000';)sql", options);
  success(*literals);
  CHECK(projection(*literals, 0).value == "é😀");
  const auto &bytes = projection(*literals, 1);
  CHECK(bytes.kind == ExprKind::BinaryLiteral && bytes.value == "00FF");
  CHECK(literals->source.slice(bytes.origin) == R"sql(b'\000' /* joined */ B'\377')sql");
  const auto &bytesType = literals->model.types.get(bytes.sqlType);
  CHECK(bytesType.family == TypeFamily::Bytes && bytesType.length == 2 && bytesType.lengthUnit == LengthUnit::Bytes);
  CHECK(projection(*literals, 2).value == R"(\u00E9)");
  CHECK(projection(*literals, 3).value == "2026-12-05");
  CHECK(projection(*literals, 4).value == std::string(1, '\0'));

  const auto arrayConstructors = compile(Dialect::GoogleSql,
      "SELECT ARRAY<INT64>[], ARRAY<STRUCT<id INT64, label STRING>>[(1,'x')], "
      "STRUCT(1 AS id, 'x'), ARRAY(SELECT STRUCT(2 AS id));", options);
  success(*arrayConstructors);
  const auto &empty = arrayConstructors->model.types.get(projection(*arrayConstructors, 0).sqlType);
  CHECK(empty.family == TypeFamily::Integer && empty.bits == 64 && empty.arrayDimensions == 1);
  const auto &declared = projection(*arrayConstructors, 1);
  CHECK(declared.kind == ExprKind::ArrayConstructor && declared.castType);
  CHECK(arrayConstructors->source.slice(declared.origin) == "ARRAY<STRUCT<id INT64, label STRING>>[(1,'x')]");
  const auto &records = arrayConstructors->model.types.get(declared.sqlType);
  CHECK(records.arrayDimensions == 1 && records.structured);
  CHECK((records.structured->names == std::vector<std::string>{"id", "label"}));
  CHECK(records.structured->fields.at(0).family == TypeFamily::Integer);
  CHECK(records.structured->fields.at(1).family == TypeFamily::String);
  const auto &row = arrayConstructors->model.types.get(projection(*arrayConstructors, 2).sqlType);
  CHECK(row.structured && (row.structured->names == std::vector<std::string>{"id", ""}));
  const auto &subquery = arrayConstructors->model.types.get(projection(*arrayConstructors, 3).sqlType);
  CHECK(subquery.arrayDimensions == 1 && subquery.structured && subquery.structured->names.front() == "id");
  CHECK(dumpAST(*arrayConstructors).find("\"arrayType\":") != std::string::npos);
  CHECK(dumpModel(*arrayConstructors).find("\"arrayType\":") != std::string::npos);

  const auto integerLiterals = compile(Dialect::GoogleSql,
      "SELECT 0x5e2, - /* minimum */ 0x8000000000000000, 5e2;", options);
  success(*integerLiterals);
  const auto &hex = projection(*integerLiterals, 0);
  const auto &minimum = projection(*integerLiterals, 1);
  CHECK(hex.kind == ExprKind::Number && hex.value == "0x5e2");
  CHECK(minimum.kind == ExprKind::Number && minimum.value == "-0x8000000000000000");
  CHECK(integerLiterals->source.slice(minimum.origin) == "- /* minimum */ 0x8000000000000000");
  CHECK(integerLiterals->model.types.get(hex.sqlType).family == TypeFamily::Integer);
  CHECK(integerLiterals->model.types.get(minimum.sqlType).bits == 64);
  CHECK(integerLiterals->model.types.get(projection(*integerLiterals, 2).sqlType).family == TypeFamily::Floating);

  options.extension = SqlExtension::Spanner;
  const auto spanner = compile(Dialect::GoogleSql,
      "CREATE TABLE Accounts (id INT64, region STRING(12) NOT NULL) PRIMARY KEY (id DESC, region ASC); "
      "SELECT id, region FROM Accounts;", options);
  success(*spanner);
  const auto &ddl = *spanner->model.at(spanner->model.roots.at(0) - 1).ddl;
  CHECK(ddl.constraints.size() == 1);
  const auto &key = ddl.constraints.front();
  CHECK(key.kind == ConstraintKind::PrimaryKey && (key.columns == std::vector<std::string>{"id", "region"}));
  CHECK((key.spannerKeyDescending == std::vector<std::optional<bool>>{true, false}));
  CHECK(spanner->source.slice(key.origin) == "PRIMARY KEY (id DESC, region ASC)");
  CHECK(dumpAST(*spanner).find("\"spannerKeyDescending\":[true,false]") != std::string::npos);
  CHECK(dumpModel(*spanner).find("\"spannerKeyDescending\":[true,false]") != std::string::npos);
  const auto &readSpanner = spanner->model.at(spanner->model.roots.at(1) - 1);
  CHECK(readSpanner.tables.front().definition && readSpanner.projections.size() == 2);
  const auto &types = spanner->model.types;
  CHECK(types.get(readSpanner.expressions.at(readSpanner.projections[0].expression).sqlType).nullability == Nullability::Nullable);
  CHECK(types.get(readSpanner.expressions.at(readSpanner.projections[1].expression).sqlType).nullability == Nullability::NotNull);
}
void athenaExternalTables() {
  LanguageOptions options;
  options.extension = SqlExtension::Athena;
  const auto compiled = compile(Dialect::Trino, R"sql(
    CREATE EXTERNAL TABLE `_source` (
      amount FLOAT, payload BINARY, items MAP<STRING,ARRAY<STRUCT<label:STRING,quantity:INT>>>
    )
    PARTITIONED BY (region STRING)
    ROW FORMAT DELIMITED FIELDS TERMINATED BY '\001' ESCAPED BY '\\'
    STORED AS TEXTFILE LOCATION 's3://example/data/'
    TBLPROPERTIES ('classification'='tsv');
    SELECT amount, payload, items, region, 'b\t' AS pattern FROM "_source";
  )sql", options);
  success(*compiled);
  const auto &ddl = *compiled->model.at(compiled->model.roots.front() - 1).ddl;
  CHECK(ddl.athenaTable && ddl.definitions.size() == 4);
  const auto &table = *ddl.athenaTable;
  CHECK(table.external && table.dataColumns == 3 && table.partitions.size() == 1);
  CHECK(table.partitions.front().column == "region");
  CHECK(table.delimiters.size() == 2 && table.delimiters.front().value == std::string(1, '\1'));
  CHECK(table.delimiters.at(1).value == "\\");
  CHECK(table.storageFormat == "TEXTFILE" && table.tableProperties.at(0).key == "classification");
  CHECK(compiled->source.slice(table.locationOrigin) == "'s3://example/data/'");
  const auto &read = compiled->model.at(compiled->model.roots.at(1) - 1);
  const auto &columns = read.tables.at(0).definition->columns;
  CHECK(columns.size() == 4 && columns.at(3).name == "region");
  CHECK(columns.at(0).sqlType->family == TypeFamily::Floating && columns.at(0).sqlType->bits == 32);
  CHECK(valueCategory(*columns.at(1).sqlType) == ValueType::Binary);
  const auto &map = *columns.at(2).sqlType->structured;
  CHECK(map.kind == StructuredTypeKind::Map && map.fields.at(1).arrayDimensions == 1);
  CHECK((map.fields.at(1).structured->names == std::vector<std::string>{"label", "quantity"}));
  CHECK(read.expressions.at(read.projections.back().expression).value == "b\\t");
  CHECK(dumpAST(*compiled).find("\"athenaTable\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"athenaTable\":") != std::string::npos);
}
void auroraDsqlIndexesAndReads() {
  const auto profile = parseDialectProfile("aurora-dsql");
  CHECK(profile && profile->dialect == Dialect::PostgreSQL && profile->extension == SqlExtension::AuroraDsql);
  CHECK(analysisOnlyProfile(*profile));
  LanguageOptions options;
  options.extension = profile->extension;
  options.describeQueryOutput = true;
  const auto index = compile(profile->dialect,
      "CREATE UNIQUE INDEX ASYNC IF NOT EXISTS by_key ON app.jobs ((lower(label)) NULLS FIRST) "
      "INCLUDE (category) NULLS NOT DISTINCT WHERE enabled;", options);
  success(*index);
  const auto &ddl = index->model.at(index->model.roots.front() - 1).ddl;
  CHECK(ddl && ddl->auroraDsqlAsync && ddl->unique && ddl->ifNotExists);
  CHECK(index->source.slice(*ddl->auroraDsqlAsync) == "ASYNC");
  CHECK(ddl->keys.at(0).nulls == "FIRST" && ddl->postgresIndexNullsDistinct == false);
  CHECK(ddl->includeColumns == std::vector<std::string>{"category"});
  CHECK(index->queryOutput && index->queryOutput->columns.size() == 1);
  CHECK(index->queryOutput->columns.front().name == "job_id");
  CHECK(index->queryOutput->columns.front().type == ValueType::String);
  CHECK(dumpAST(*index).find("\"auroraDsqlAsync\":") != std::string::npos);
  CHECK(dumpModel(*index).find("\"auroraDsqlAsync\":") != std::string::npos);
  const auto read = compile(profile->dialect,
      "CREATE TABLE app.jobs (id INT PRIMARY KEY, state TEXT); "
      "SELECT j.id FROM app.jobs AS j FOR KEY SHARE OF j;", options);
  success(*read);
  const auto &query = read->model.at(read->model.roots.back() - 1);
  CHECK(query.rowLocks.size() == 1 && query.rowLocks.front().strength == RowLockStrength::KeyShare);
  CHECK(query.rowLocks.front().checkAtCommit);
  CHECK(query.rowLocks.front().targets == std::vector<std::vector<std::string>>{{"j"}});
  CHECK(dumpAST(*read).find("\"checkAtCommit\":true") != std::string::npos);
  CHECK(dumpModel(*read).find("\"checkAtCommit\":true") != std::string::npos);
}
void auroraDsqlColumnStorageAndFacets() {
  LanguageOptions options;
  options.extension = SqlExtension::AuroraDsql;
  const auto compiled = compile(Dialect::PostgreSQL, R"sql(
    CREATE TABLE app.jobs (id UUID STORAGE PLAIN, label TEXT STORAGE EXTERNAL, price NUMERIC);
    ALTER TABLE app.jobs ADD COLUMN discount DECIMAL;
    SELECT price, discount, CAST(9.5 AS NUMERIC) FROM app.jobs;
  )sql", options);
  success(*compiled);
  const auto &roots = compiled->model.roots;
  const auto &table = *compiled->model.at(roots.front() - 1).ddl;
  const auto &storage = table.definitions.at(1).auroraDsqlStorage;
  CHECK(storage && storage->mode == AuroraDsqlStorageMode::External);
  CHECK(compiled->source.slice(storage->origin) == "STORAGE EXTERNAL");
  const auto &read = compiled->model.at(roots.back() - 1);
  const auto columnType = [&](std::size_t i) -> const SqlType & {
    return compiled->model.types.get(read.expressions.at(read.projections.at(i).expression).sqlType);
  };
  CHECK(columnType(0).precision == 18 && columnType(0).scale == 6);
  CHECK(columnType(1).precision == 18 && columnType(1).scale == 6);
  CHECK(!columnType(2).precision && !columnType(2).scale);
  CHECK(dumpAST(*compiled).find("\"auroraDsqlStorage\":{\"mode\":\"EXTERNAL\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"auroraDsqlStorage\":{\"mode\":\"EXTERNAL\"") != std::string::npos);
}
void auroraDsqlSequenceOptionsAndIdentity() {
  LanguageOptions options;
  options.extension = SqlExtension::AuroraDsql;
  const auto compiled = compile(Dialect::PostgreSQL, R"sql(
    CREATE TABLE app.jobs (
      id BIGINT GENERATED BY DEFAULT AS IDENTITY
        (SEQUENCE NAME app.job_ids CACHE 65536 START WITH 99 INCREMENT 2 NO CYCLE)
    );
    CREATE SEQUENCE app.batch_ids CACHE 1 AS BIGINT OWNED BY app.jobs.id;
    ALTER SEQUENCE app.batch_ids RESTART;
    SELECT id FROM app.jobs;
  )sql", options);
  success(*compiled);
  const auto &roots = compiled->model.roots;
  const auto &ddl = *compiled->model.at(roots.front() - 1).ddl;
  const auto &column = ddl.definitions.front();
  CHECK(column.identity == IdentityKind::GeneratedByDefault);
  const auto &identity = column.auroraDsqlIdentity;
  CHECK(identity && (identity->identitySequenceName == std::vector<std::string>{"app", "job_ids"}));
  CHECK(identity->identityOptions.size() == 4 && column.identityStart && column.identityIncrement);
  const auto &table = compiled->model.at(roots.back() - 1).tables.front().definition;
  CHECK(table && table->columns.front().sqlType->nullability == Nullability::NotNull);
  const auto &sequence = *compiled->model.at(roots.at(1) - 1).ddl;
  CHECK(sequence.auroraDsqlSequence && sequence.auroraDsqlSequence->explicitBigint);
  CHECK((sequence.auroraDsqlSequence->ownedBy == std::vector<std::string>{"app", "jobs", "id"}));
  const auto &alter = *compiled->model.at(roots.at(2) - 1).ddl;
  CHECK((alter.sequenceOptions == SequenceOptions{{SequenceOptionKind::Restart, 0}}));
  CHECK(dumpAST(*compiled).find("\"auroraDsqlIdentity\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"auroraDsqlSequence\":") != std::string::npos);
}
void auroraDsqlConstraintValidationJobs() {
  LanguageOptions options;
  options.extension = SqlExtension::AuroraDsql;
  options.describeQueryOutput = true;
  ScriptContext session(Dialect::PostgreSQL, nullptr, {});
  const auto apply = [&](std::string sql) {
    auto changed = compile(Dialect::PostgreSQL, std::move(sql), options, &session);
    success(*changed);
    for (const auto root : changed->model.roots) CHECK(!session.observe(changed->model, root));
    return changed;
  };
  apply("CREATE TABLE app.jobs (id BIGINT, label TEXT);");
  const auto pending = apply("ALTER TABLE app.jobs ADD CONSTRAINT positive CHECK(id>0) NOT VALID;");
  const auto &created = pending->model.at(pending->model.roots.front() - 1).ddl->actions.front();
  CHECK(created.kind == AlterKind::AddConstraint && created.constraint && created.constraint->auroraDsql);
  CHECK(pending->source.slice(*created.constraint->auroraDsql->notValid) == "NOT VALID");
  const auto known = session.findTable({}, {"app", "jobs"});
  CHECK(known && known->auroraDsqlConstraintsComplete);
  CHECK(known->auroraDsqlConstraints && known->auroraDsqlConstraints->size() == 1);
  CHECK(known->auroraDsqlConstraints->front().validated == false);
  const auto async = apply("ALTER TABLE ASYNC ONLY app.jobs VALIDATE CONSTRAINT positive;");
  const auto &request = *async->model.at(async->model.roots.front() - 1).ddl;
  CHECK(request.auroraDsqlAsync && request.postgresAlterScope == PgAlterTableScope::Only);
  CHECK(request.actions.front().kind == AlterKind::ValidateConstraint);
  CHECK(request.actions.front().name == "positive");
  CHECK(async->queryOutput && async->queryOutput->columns.front().name == "job_id");
  const auto submitted = session.findTable({}, {"app", "jobs"});
  CHECK(submitted && !submitted->auroraDsqlConstraints->front().validated);
  CHECK(dumpAST(*pending).find("\"notValid\":") != std::string::npos);
  CHECK(dumpModel(*async).find("\"auroraDsqlAsync\":") != std::string::npos);
}
void auroraDsqlTransactionState() {
  LanguageOptions options;
  options.extension = SqlExtension::AuroraDsql;
  const auto read = compile(Dialect::PostgreSQL,
      "BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY; SET CONSTRAINTS app.known, other_key IMMEDIATE; COMMIT;",
      options);
  success(*read);
  const auto &roots = read->model.roots;
  const auto &begin = *read->model.at(roots.front() - 1).transaction;
  CHECK(begin.snapshotAtBegin && begin.isolation == TransactionIsolation::RepeatableRead);
  const auto &setting = *read->model.at(roots.at(1) - 1).transaction;
  CHECK(setting.action == TransactionAction::SetConstraintTiming && setting.constraintsDeferred == false);
  CHECK((setting.constraintNames == std::vector<std::vector<std::string>>{{"app", "known"}, {"other_key"}}));
  CHECK(dumpAST(*read).find("\"snapshotAtBegin\":true") != std::string::npos);
  CHECK(dumpModel(*read).find("\"constraintMode\":\"immediate\"") != std::string::npos);

  ScriptContext session(Dialect::PostgreSQL, nullptr, {});
  const auto submit = [&](std::string sql) {
    const auto parsed = compile(Dialect::PostgreSQL, std::move(sql), options);
    success(*parsed);
    return session.observe(parsed->model, parsed->model.roots.front());
  };
  CHECK(!submit("BEGIN;"));
  CHECK(!submit("CREATE TABLE app.rollback_test(id INT);"));
  const auto rejected = submit("INSERT INTO app.rollback_test VALUES (1);");
  CHECK(rejected && rejected->code == DiagnosticCode::InvalidQueryShape);
  CHECK(!submit("COMMIT;"));
  CHECK(!session.findTable({}, {"app", "rollback_test"}));
  CHECK(!submit("BEGIN;"));
  CHECK(!submit("CREATE TABLE app.committed(id INT);"));
  CHECK(!submit("COMMIT;"));
  CHECK(session.findTable({}, {"app", "committed"}));
}
void couchbaseSqlJsonAndProjection() {
  const auto profile = parseDialectProfile("couchbase");
  CHECK(profile && profile->dialect == Dialect::CouchbaseSql && analysisOnlyProfile(*profile));
  CHECK(parseDialectProfile("n1ql") == profile && parseDialectProfile("couchbase-sql++") == profile);
  const auto result = compile(profile->dialect, R"sql(
    SELECT DISTINCT VALUE {
      "item": [{"field": 1}, MISSING][0].field,
      "absent": MISSING IS NOT NULL,
      "head": [1,2,3][:2],
      "label": '\u4e2d\uD83D\uDE80'
    } OFFSET 0 LIMIT 4;
  )sql");
  success(*result);
  const auto &query = result->model.at(result->model.roots.front() - 1);
  CHECK(query.couchbaseProjection == CouchbaseProjectionMode::Value && query.distinct);
  CHECK(query.limit && query.offset);
  const auto &object = query.expressions.at(query.projections.front().expression);
  CHECK(object.kind == ExprKind::CouchbaseObject && object.operands.size() == 8);
  const auto &field = query.expressions.at(object.operands.at(1));
  CHECK(field.kind == ExprKind::CouchbaseField && field.name == std::vector<std::string>{"field"});
  const auto &missingTest = query.expressions.at(object.operands.at(3));
  CHECK(missingTest.kind == ExprKind::CouchbasePresenceTest && missingTest.value == "IS NOT NULL");
  const auto &missing = query.expressions.at(missingTest.operands.front());
  CHECK(missing.kind == ExprKind::CouchbaseMissing && result->model.types.get(missing.sqlType).flavor == "missing");
  const auto &slice = query.expressions.at(object.operands.at(5));
  CHECK(slice.kind == ExprKind::CouchbaseSlice && slice.value == "[:end]" && slice.operands.size() == 2);
  const auto &literal = query.expressions.at(object.operands.at(7));
  CHECK(literal.value == "中🚀");
  CHECK(dumpAST(*result).find("\"couchbaseProjection\":\"value\"") != std::string::npos);
  CHECK(dumpModel(*result).find("\"couchbaseProjection\":\"value\"") != std::string::npos);
}
void couchbaseSqlDocumentScope() {
  MemoryCatalog catalog;
  catalog.tables.push_back({"probe", "catalog", "products", {{"Name", ValueType::String}}});
  const auto compiled = compile(Dialect::CouchbaseSql, R"sql(
    SELECT p.Name, p.absent, part.sku
    FROM default:`probe`.`catalog`.products p USE KEYS ["p1"]
    LEFT OUTER FLATTEN p.parts AS part;
  )sql", {}, &catalog);
  success(*compiled);
  const auto &query = compiled->model.at(compiled->model.roots.front() - 1);
  CHECK(query.tables.size() == 2);
  const auto &keyspace = query.tables.front();
  CHECK(keyspace.couchbaseSource && keyspace.couchbaseSource->keys && keyspace.couchbaseSource->nameSpace == "default");
  CHECK(keyspace.definition && !keyspace.definition->complete);
  const auto &unnest = *query.tables.back().couchbaseSource;
  CHECK(unnest.kind == CouchbaseSourceKind::Unnest && unnest.flatten && unnest.expression);
  CHECK(query.relations.back().join == JoinKind::Left && query.relations.back().implicitLateral);
  const auto expression = [&](std::size_t index) -> const ModelExpression & {
    return query.expressions.at(query.projections.at(index).expression);
  };
  CHECK(expression(0).binding && expression(0).binding->table == 0 && expression(0).type == ValueType::String);
  CHECK(!expression(1).binding && expression(1).couchbaseName && expression(1).couchbaseName->firstField == 1);
  CHECK(expression(2).couchbaseName && expression(2).couchbaseName->firstField == 1 &&
        expression(2).couchbaseName->index == 1);
  const auto relative = compile(Dialect::CouchbaseSql,
      "SELECT RAW P.Name FROM `probe`.`catalog`.products p;", {}, &catalog);
  success(*relative);
  const auto &single = relative->model.at(relative->model.roots.front() - 1);
  const auto &field = single.expressions.at(single.projections.front().expression);
  CHECK(field.couchbaseName && field.couchbaseName->firstField == 0 && !field.binding);
  CHECK(dumpAST(*compiled).find("\"couchbaseSource\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"couchbaseFieldBinding\":") != std::string::npos);
}
void couchbaseSqlGroupingScope() {
  const auto lexical = compile(Dialect::CouchbaseSql, R"sql(
    SELECT RAW (SELECT base AS b, tax AS t)
    LET base=1, tax=base+2;
  )sql");
  success(*lexical);
  const auto &root = lexical->model.at(lexical->model.roots.front() - 1);
  CHECK(root.couchbaseBindings.size() == 2);
  CHECK(root.couchbaseBindings[0].kind == CouchbaseBindingKind::Let);
  CHECK(lexical->source.slice(root.couchbaseBindings[0].origin) == "base=1");
  const auto &projection = root.expressions.at(root.projections.front().expression);
  CHECK(projection.query);
  CHECK(lexical->model.types.get(projection.sqlType).flavor == "json-array");
  const auto &nested = lexical->model.at(projection.query - 1);
  const auto &base = nested.expressions.at(nested.projections.front().expression);
  CHECK(base.couchbaseName && base.couchbaseName->kind == CouchbaseNameBinding::Kind::Variable);
  CHECK(base.couchbaseName->scope == root.id && base.couchbaseName->index == 0);
  CHECK(lexical->model.types.get(base.sqlType).family == TypeFamily::Integer);
  CHECK(dumpAST(*lexical).find("\"couchbaseBindings\":") != std::string::npos);
  CHECK(dumpModel(*lexical).find("\"couchbaseVariableBinding\":") != std::string::npos);

  const auto grouped = compile(Dialect::CouchbaseSql, R"sql(
    SELECT key_number, row_group, count_rows FROM [1,2] AS n
    WHERE count_rows IS MISSING
    GROUP BY n AS key_number GROUP AS row_group
    LETTING count_rows=COUNT(*) HAVING count_rows>0 ORDER BY 99;
  )sql");
  success(*grouped);
  const auto &query = grouped->model.at(grouped->model.roots.front() - 1);
  CHECK(query.couchbaseBindings.size() == 3);
  CHECK(query.couchbaseBindings[0].kind == CouchbaseBindingKind::GroupKey);
  CHECK(query.couchbaseBindings[0].value == query.groupBy.at(0));
  CHECK(query.couchbaseBindings[1].kind == CouchbaseBindingKind::GroupRows);
  CHECK(query.couchbaseBindings[2].kind == CouchbaseBindingKind::Letting);
  const auto &where = query.expressions.at(query.expressions.at(query.where).operands.front());
  CHECK(where.couchbaseName && where.couchbaseName->kind == CouchbaseNameBinding::Kind::Document);
  CHECK(where.couchbaseName->firstField == 0);
  const auto &rows = query.expressions.at(query.projections.at(1).expression);
  CHECK(grouped->model.types.get(rows.sqlType).arrayDimensions == 1);
  CHECK(!query.expressions.at(query.orderBy.front().expression).outputColumn);
}
void couchbaseDocumentInserts() {
  const auto compiled = compile(Dialect::CouchbaseSql, R"sql(
    UPSERT INTO default:`bucket`.`scope`.documents d (PRIMARY KEY docid, VALUE payload, OPTIONS opt)
    SELECT "s-1" AS docid, {"n":1} AS payload, {"expiration":0} AS opt
    RETURNING RAW d.n;
  )sql");
  success(*compiled);
  const auto &query = compiled->model.at(compiled->model.roots.front() - 1);
  CHECK(query.kind == StatementKind::Insert && query.insertSource == InsertSource::Query);
  CHECK(query.couchbaseInsert && query.couchbaseInsert->upsert && query.couchbaseInsert->primaryKeyword);
  CHECK(query.target && query.target->couchbaseSource &&
        query.target->couchbaseSource->nameSpace == "default");
  CHECK(query.returning.size() == 1 && query.couchbaseReturning == CouchbaseProjectionMode::Raw);
  const auto &command = *query.couchbaseInsert;
  CHECK(command.key && command.value && command.options);
  const auto &key = query.expressions.at(command.key);
  CHECK(key.binding && key.binding->scope == query.id);
  CHECK(query.tables.at(key.binding->table).query == query.source);
  CHECK(compiled->model.types.get(key.sqlType).family == TypeFamily::String);
  const auto &readBack = query.expressions.at(query.returning.front().expression);
  CHECK(readBack.couchbaseName && readBack.couchbaseName->index == query.targetTable);
  CHECK(dumpAST(*compiled).find("\"couchbaseInsert\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"couchbaseReturning\":\"raw\"") != std::string::npos);
}
void couchbaseDocumentUpdates() {
  const auto compiled = compile(Dialect::CouchbaseSql, R"sql(
    UPDATE default:`bucket`.`scope`.documents d USE PRIMARY KEYS ["d-1"]
    SET part.note=position FOR position:item IN d.items FOR part WITHIN item.children WHEN part.valid END
    UNSET d.old_field
    WHERE part IS MISSING RETURNING RAW part;
  )sql");
  success(*compiled);
  const auto &query = compiled->model.at(compiled->model.roots.front() - 1);
  CHECK(query.kind == StatementKind::Update && query.target && query.target->couchbaseSource);
  CHECK(query.target->couchbaseSource->keys && query.target->couchbaseSource->primaryKeysKeyword);
  CHECK(query.couchbaseUpdates.size() == 2);
  const auto &set = query.couchbaseUpdates.front();
  CHECK(set.kind == CouchbaseUpdateKind::Set && set.iterators.size() == 2 && set.when);
  CHECK(set.iterators[0].position && set.iterators[1].within && set.iterators[1].startsGroup);
  const auto &secondInput = query.expressions.at(set.iterators[1].input);
  CHECK(secondInput.couchbaseName && secondInput.couchbaseName->index == set.iterators[0].item);
  const auto &position = query.expressions.at(set.value);
  CHECK(position.couchbaseName && position.couchbaseName->kind == CouchbaseNameBinding::Kind::Variable &&
        position.couchbaseName->index == *set.iterators[0].position);
  CHECK(query.couchbaseUpdates.back().kind == CouchbaseUpdateKind::Unset);
  const auto &returned = query.expressions.at(query.returning.front().expression);
  CHECK(returned.couchbaseName && returned.couchbaseName->kind == CouchbaseNameBinding::Kind::Document);
  CHECK(dumpAST(*compiled).find("\"iterationPosition\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"iterators\":[") != std::string::npos);
}
void couchbaseCollectionCatalog() {
  const auto dialect = Dialect::CouchbaseSql;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "testing", "old_doc", {{"sku", ValueType::Integer}}});
  catalog.tables.push_back({"other_app", "testing", "old_doc", {{"sku", ValueType::Integer}}});
  const NameResolutionContext context{"app", "testing", dialect};
  const auto compiled = compile(dialect, R"sql(
    DROP SCOPE app.testing IF EXISTS;
    CREATE SCOPE IF NOT EXISTS app.testing;
    CREATE COLLECTION new_docs WITH {"maxTTL":0};
    SELECT RAW d.new_field FROM app.testing.new_docs AS d;
    SELECT RAW d.sku FROM other_app.testing.old_doc AS d;
  )sql", {}, &catalog, context);
  success(*compiled);
  const auto &scope = *compiled->model.at(compiled->model.roots.at(1) - 1).ddl;
  CHECK(scope.couchbaseNamespace->object == CouchbaseNamespaceObject::Scope);
  CHECK(scope.couchbaseNamespace->guard == CouchbaseExistencePlacement::Prefix);
  CHECK(compiled->source.slice(scope.couchbaseNamespace->nameOrigin) == "app.testing");
  const auto &collection = *compiled->model.at(compiled->model.roots.at(2) - 1).ddl;
  CHECK(collection.couchbaseNamespace->options);
  CHECK(compiled->model.at(compiled->model.roots.at(2) - 1).transactionEffect == TransactionEffect::ForbiddenInTransaction);
  const auto &read = compiled->model.at(compiled->model.roots.at(3) - 1);
  CHECK(read.tables.at(0).definition && !read.tables.at(0).definition->arityKnown);
  CHECK(dumpAST(*compiled).find("\"couchbaseNamespace\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"existenceGuard\":\"prefix\"") != std::string::npos);

  const auto stale = compile(dialect, R"sql(
    DROP SCOPE app.testing IF EXISTS;
    CREATE SCOPE app.testing;
    SELECT RAW sku FROM app.testing.old_doc;
  )sql", {}, &catalog, context);
  CHECK(has(*stale, DiagnosticCode::UnknownTable));
  const auto duplicate = compile(dialect,
      "CREATE COLLECTION app.testing.new_docs; CREATE COLLECTION app.testing.new_docs;");
  CHECK(has(*duplicate, DiagnosticCode::InvalidQueryShape));
  const auto dropped = compile(dialect,
      "DROP COLLECTION app.testing.old_doc IF EXISTS; SELECT RAW d.sku FROM app.testing.old_doc d;");
  CHECK(has(*dropped, DiagnosticCode::UnknownTable));
  LanguageOptions older;
  older.nativeProductVersion = parseEngineVersion("7.2");
  CHECK(has(*compile(dialect,
      "CREATE COLLECTION app.testing.new_docs WITH {\"maxTTL\":0};", older), DiagnosticCode::UnsupportedVersion));
}
void couchbaseIndexCatalog() {
  const auto dialect = Dialect::CouchbaseSql;
  const auto compiled = compile(dialect, R"sql(
    CREATE SCOPE app.test_space;
    CREATE COLLECTION app.test_space.items;
    CREATE COLLECTION app.test_space.other_items;
    CREATE INDEX shared_idx IF NOT EXISTS ON default:app.test_space.items
      (items.price DESC INCLUDE MISSING) PARTITION BY HASH(META().id)
      WHERE price>0 USING GSI WITH {"defer_build":true};
    CREATE INDEX shared_idx ON app.test_space.other_items (price);
    BUILD INDEX ON app.test_space.items (["shared_idx"], shared_idx) USING GSI;
    DROP INDEX shared_idx ON app.test_space.items;
    DROP COLLECTION app.test_space.items;
    CREATE COLLECTION app.test_space.items;
    CREATE INDEX shared_idx ON app.test_space.items (price);
    SELECT RAW p.price FROM app.test_space.items p USE INDEX (shared_idx, USING FTS) WHERE p.price>1;
  )sql");
  success(*compiled);
  const auto &create = compiled->model.at(compiled->model.roots.at(3) - 1);
  CHECK(create.ddl && create.ddl->couchbaseIndex);
  const auto &index = *create.ddl->couchbaseIndex;
  CHECK(index.action == CouchbaseIndexAction::Create && index.nameSpace == "default");
  CHECK(index.includeMissing.size() == 1 && index.includeMissing.front().first == 0 && index.options);
  CHECK(index.hashPartitionKeys.size() == 1 && create.ddl->predicate);
  CHECK(create.ddl->keys.front().descending);
  const auto &key = create.expressions.at(create.ddl->keys.front().expression);
  CHECK(key.couchbaseName && key.couchbaseName->kind == CouchbaseNameBinding::Kind::Document);
  const auto &build = compiled->model.at(compiled->model.roots.at(5) - 1).ddl->couchbaseIndex;
  CHECK(build->build.size() == 2 && std::holds_alternative<ExprId>(build->build.front().value));
  const auto &query = compiled->model.at(compiled->model.roots.back() - 1);
  const auto &hints = *query.tables.at(0).couchbaseSource->indexes;
  CHECK(hints[0].name == "shared_idx" && !hints[1].name && hints[1].engine == CouchbaseIndexEngine::Fts);
  CHECK(dumpAST(*compiled).find("\"hashPartitionKeys\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"useIndexes\":") != std::string::npos);
  const auto stale = compile(dialect,
      "DROP INDEX old_idx IF EXISTS ON app.test_space.items; "
      "BUILD INDEX ON app.test_space.items (old_idx);");
  CHECK(has(*stale, DiagnosticCode::InvalidQueryShape));
}
void vitessRoutingAndBindParameters() {
  const auto profile = parseDialectProfile("vitess");
  CHECK(profile && profile->dialect == Dialect::MySQL && profile->extension == SqlExtension::Vitess);
  CHECK(parseDialectProfile("vtgate") == profile && analysisOnlyProfile(*profile));
  LanguageOptions options;
  options.extension = profile->extension;
  MemoryCatalog catalog;
  catalog.tables.push_back({"commerce", "commerce", "records",
                            {{"record_id", ValueType::Integer}, {"label", ValueType::String}}});
  const auto source = R"sql(
    USE `commerce:80-@replica|west-az.1-42`;
    SELECT record_id, :label.value, :1 FROM records WHERE record_id IN ::ids;
    USE `commerce[AB-cd]@primary`;
    INSERT INTO records(record_id,label) VALUES ::rows;
  )sql";
  const auto compiled = compile(profile->dialect, source, options, &catalog);
  success(*compiled);
  const auto &route = compiled->model.at(compiled->model.roots.at(0) - 1);
  CHECK(route.vitessTarget && route.vitessTarget->destination == VitessDestination::Shard);
  CHECK(route.vitessTarget->shard == "80-" && route.vitessTarget->tablet == VitessTablet::Replica);
  CHECK(route.vitessTarget->tabletCell == "west-az.1" && route.vitessTarget->tabletUid == 42);
  const auto &select = compiled->model.at(compiled->model.roots.at(1) - 1);
  CHECK(select.context.vitessTarget == route.vitessTarget && select.context.database == "commerce");
  const auto &column = select.expressions.at(select.projections.at(0).expression);
  const auto &parameter = select.expressions.at(select.projections.at(1).expression);
  const auto &offset = select.expressions.at(select.projections.at(2).expression);
  CHECK(column.binding && parameter.kind == ExprKind::Parameter && parameter.value == ":label.value");
  CHECK(offset.kind == ExprKind::VitessOffset && offset.value == "1");
  const auto &predicate = select.expressions.at(select.where);
  CHECK(predicate.kind == ExprKind::In && select.expressions.at(predicate.operands.back()).value == "::ids");
  const auto &insert = compiled->model.at(compiled->model.roots.at(3) - 1);
  CHECK(insert.vitessRows && insert.rows.empty() && insert.insertSource == InsertSource::Values);
  CHECK(insert.expressions.at(insert.vitessRows).value == "::rows");
  CHECK(insert.context.vitessTarget->destination == VitessDestination::KeyRange);
  CHECK(insert.context.vitessTarget->low == "ab" && insert.context.vitessTarget->high == "cd");
  CHECK(dumpAST(*compiled).find("\"vitessRows\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"vitessSessionTarget\":") != std::string::npos);

  const auto transaction = compile(profile->dialect,
      "USE commerce; BEGIN; USE `commerce:0@replica|zone1-100`; ROLLBACK; SELECT 1;", options);
  CHECK(transaction->syntaxValid && has(*transaction, DiagnosticCode::InvalidQueryShape));
  CHECK(transaction->model.at(transaction->model.roots.back() - 1).context.vitessTarget->written == "commerce");
  const auto wrongRoute = compile(profile->dialect,
      "USE `commerce@rdonly`; DELETE FROM records WHERE record_id=1;", options);
  CHECK(wrongRoute->syntaxValid && has(*wrongRoute, DiagnosticCode::InvalidQueryShape));
  const auto conflictingBind = compile(profile->dialect,
      "SELECT :id, (SELECT 1 WHERE 1 IN ::id);", options);
  CHECK(conflictingBind->syntaxValid && has(*conflictingBind, DiagnosticCode::InvalidQueryShape));
  success(*compile(profile->dialect, "SELECT :id; SELECT 1 WHERE 1 IN ::id;", options));
  CHECK(!compile(Dialect::MySQL, "SELECT 1 WHERE 1 IN ::ids;")->ok());
}
void vitessVSchemaLifecycle() {
  const auto profile = *parseDialectProfile("vitess");
  LanguageOptions options;
  options.extension = profile.extension;
  MemoryCatalog catalog;
  catalog.tables.push_back({"commerce", "commerce", "records",
                            {{"tenant_id", ValueType::Integer}, {"name", ValueType::String}}});
  const auto source = R"sql(
    USE commerce;
    ALTER VSCHEMA CREATE VINDEX search_by_tenant USING xxhash WITH threshold=2, source=product.keys;
    ALTER VSCHEMA ON records ADD VINDEX search_by_tenant (TENANT_ID);
    ALTER VSCHEMA ADD SEQUENCE product.id_seq;
    ALTER VSCHEMA ON records ADD AUTO_INCREMENT tenant_id USING product.id_seq;
  )sql";
  const auto compiled = compile(profile.dialect, source, options, &catalog);
  success(*compiled);
  const auto &index = compiled->model.at(compiled->model.roots.at(1) - 1);
  CHECK(index.vitessVSchema && index.vitessVSchema->action == VitessVSchemaAction::CreateVindex);
  CHECK(index.transactionEffect == TransactionEffect::NonTransactionalWithoutCommit);
  CHECK(index.context.database == "commerce" && index.vitessVSchema->indexType == "xxhash");
  CHECK(index.vitessVSchema->parameters.size() == 2);
  CHECK(index.vitessVSchema->parameters.at(0).kind == VitessVindexValueKind::Integer);
  const auto &identifier = index.vitessVSchema->parameters.at(1);
  CHECK(identifier.kind == VitessVindexValueKind::Identifier);
  CHECK(identifier.identifier == (std::vector<std::string>{"product", "keys"}));
  CHECK(compiled->source.slice(identifier.origin) == "source=product.keys");
  const auto &mapping = compiled->model.at(compiled->model.roots.at(4) - 1);
  CHECK(mapping.vitessVSchema->sequence == (std::vector<std::string>{"product", "id_seq"}));
  CHECK(dumpAST(*compiled).find("\"vitessVSchema\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"action\":\"add-auto-increment\"") != std::string::npos);

  const auto missingColumn = compile(profile.dialect,
      "USE commerce; ALTER VSCHEMA ON records ADD VINDEX old_index (typo);", options, &catalog);
  CHECK(missingColumn->syntaxValid && has(*missingColumn, DiagnosticCode::UnknownColumn));
  CHECK(missingColumn->source.slice(missingColumn->diagnostics.front().range) == "typo");
  success(*compile(profile.dialect,
      "USE commerce; ALTER VSCHEMA ON future_table ADD VINDEX provisioned_index (tenant_id);", options, &catalog));
  const auto mismatch = compile(profile.dialect, R"sql(
    USE commerce;
    ALTER VSCHEMA CREATE VINDEX route_key USING xxhash;
    USE product;
    ALTER VSCHEMA CREATE VINDEX route_key USING numeric;
    USE commerce;
    ALTER VSCHEMA ON records ADD VINDEX route_key (tenant_id) USING numeric;
    ALTER VSCHEMA ON records ADD VINDEX route_key (tenant_id) USING xxhash;
  )sql", options, &catalog);
  CHECK(mismatch->syntaxValid && mismatch->diagnostics.size() == 1);
  CHECK(has(*mismatch, DiagnosticCode::InvalidQueryShape));
  CHECK(!compile(Dialect::MySQL, "ALTER VSCHEMA ADD TABLE commerce.records;")->ok());
}
void vitessInspectionAndExplain() {
  const auto profile = *parseDialectProfile("vitess");
  LanguageOptions options;
  options.extension = profile.extension;
  const auto source = R"sql(
    USE commerce;
    SHOW VSCHEMA VINDEXES ON commerce.orders;
    SHOW VITESS_TABLETS WHERE intentionally_unresolved='PRIMARY';
    SHOW VITESS_MIGRATIONS FROM commerce WHERE MIGRATION_STATUS='ready' AND rows_copied>10;
    VEXPLAIN KEYS DELETE FROM orders WHERE id=1;
    VEXPLAIN /*vt+ EXECUTE_DML_QUERIES */ QUERIES DELETE FROM orders WHERE id=1;
    VEXPLAIN TRACE DELETE FROM orders WHERE id=1;
  )sql";
  const auto compiled = compile(profile.dialect, source, options);
  success(*compiled);
  const auto query = [&](std::size_t root) -> const ModelStatement & {
    return compiled->model.at(compiled->model.roots.at(root) - 1);
  };
  const auto &vindexes = query(1);
  CHECK(vindexes.vitessShow && vindexes.vitessShow->kind == VitessShowKind::VSchemaVindexes);
  CHECK(vindexes.vitessShow->table == (std::vector<std::string>{"commerce", "orders"}));
  CHECK(vindexes.tables.front().definition->columns.front().name == "Columns");
  const auto &tablets = query(2);
  CHECK(tablets.vitessShow->filterIgnored && tablets.vitessShow->filter && !tablets.where);
  const auto &migration = query(3);
  CHECK(migration.vitessShow->route->keyspace == "commerce");
  CHECK(migration.where && migration.vitessShow->filter == migration.where);
  CHECK(std::count_if(migration.expressions.begin(), migration.expressions.end(),
      [](const auto &expression) { return expression.kind == ExprKind::Name && expression.binding; }) == 2);
  const auto &keys = query(4);
  CHECK(keys.vitessExplain && keys.vitessExplain->mode == VitessExplainMode::Keys && !keys.vitessExplain->executes());
  CHECK(keys.tables.front().definition->columns.front().name == "ColumnUsage");
  CHECK(compiled->model.at(keys.source - 1).kind == StatementKind::Delete);
  const auto &queries = query(5);
  CHECK(queries.vitessExplain->allowDml && queries.vitessExplain->executes());
  CHECK(queries.transactionEffect == TransactionEffect::Dynamic);
  CHECK(queries.tables.front().definition->columns.size() == 4);
  CHECK(compiled->source.slice(*queries.vitessExplain->executeDmlDirective) == "/*vt+ EXECUTE_DML_QUERIES */");
  CHECK(query(6).vitessExplain->executes() && !query(6).vitessExplain->allowDml);
  CHECK(dumpModel(*compiled).find("\"filterIgnored\":true") != std::string::npos);
  CHECK(dumpAST(*compiled).find("\"mode\":\"QUERIES\"") != std::string::npos);
  CHECK(!compile(Dialect::MySQL, "VEXPLAIN PLAN SELECT 1;")->ok());
}
void vitessSequenceAllocation() {
  const auto profile = *parseDialectProfile("vitess");
  LanguageOptions options;
  options.extension = profile.extension;
  const auto sql = R"sql(
    ALTER VSCHEMA ADD SEQUENCE product.orders_seq;
    SELECT SQL_NO_CACHE NEXT :batch.count VALUES FOR product.orders_seq;
    VEXPLAIN PLAN SELECT NEXT VALUE FROM product.orders_seq;
    VEXPLAIN QUERIES SELECT NEXT 2 VALUES FROM product.orders_seq;
  )sql";
  const auto compiled = compile(profile.dialect, sql, options);
  success(*compiled);
  const auto &read = compiled->model.at(compiled->model.roots.at(1) - 1);
  CHECK(read.vitessSequence && read.vitessSequence->cache == VitessSequenceCache::NoCache);
  CHECK(read.vitessSequence->forSpelling && !read.vitessSequence->implicitCount);
  CHECK(read.transactionEffect == TransactionEffect::NonTransactionalWithoutCommit);
  const auto &count = read.expressions.at(read.vitessSequence->count);
  CHECK(count.kind == ExprKind::Parameter && count.value == ":batch.count");
  const auto &countType = compiled->model.types.get(count.sqlType);
  CHECK(countType.family == TypeFamily::Integer && countType.bits == 64 && countType.unsignedInteger == false);
  const auto &nextval = read.expressions.at(read.projections.front().expression);
  CHECK(nextval.kind == ExprKind::VitessSequenceValue && nextval.operands.front() == read.vitessSequence->count);
  CHECK(compiled->source.slice(nextval.origin) == "NEXT :batch.count VALUES");
  const auto &plan = compiled->model.at(compiled->model.roots.at(2) - 1);
  CHECK(!plan.vitessExplain->executes() && plan.transactionEffect == TransactionEffect::PreservesTransaction);
  CHECK(compiled->model.at(plan.source - 1).vitessSequence->implicitCount);
  const auto &observed = compiled->model.at(compiled->model.roots.back() - 1);
  CHECK(observed.vitessExplain->executes() && observed.transactionEffect == TransactionEffect::NonTransactionalWithoutCommit);
  CHECK(dumpModel(*compiled).find("\"kind\":\"vitessSequenceValue\"") != std::string::npos);
  const auto wrongTable = compile(profile.dialect,
      "ALTER VSCHEMA ADD TABLE product.items; VEXPLAIN PLAN SELECT NEXT VALUE FROM product.items;", options);
  CHECK(wrongTable->syntaxValid && has(*wrongTable, DiagnosticCode::InvalidQueryShape));
  CHECK(!compile(Dialect::MySQL, "SELECT NEXT VALUE FROM product.orders_seq;")->ok());
}
void db2iSystemAndSqlNames() {
  const auto profile = *parseDialectProfile("db2i");
  const auto system = *parseDialectProfile("db2i-system");
  CHECK(profile.dialect == Dialect::Db2 && profile.extension == SqlExtension::Db2ForI);
  CHECK(system.dialect == Dialect::Db2 && system.extension == SqlExtension::Db2ForISystem);
  CHECK(parseDialectProfile("ibmi") == profile && analysisOnlyProfile(system));
  LanguageOptions options;
  options.extension = system.extension;
  const auto sql = R"sql(
    CREATE TABLE APP/ORDER_ACTIVITY_HISTORY FOR SYSTEM NAME @ORDHIST (
      CUSTOMER_IDENTIFIER FOR COLUMN CUST_ID BIGINT NOT NULL,
      ORDER_TOTAL FOR COLUMN TOTAL DECIMAL(12, 2)
    ) RCDFMT "ORDERFMT" NOT VOLATILE;
    SELECT x.CUSTOMER_IDENTIFIER, x.CUST_ID, TOTAL / 2 FROM APP/@ORDHIST AS x;
    SELECT ORDER_TOTAL FROM APP/ORDER_ACTIVITY_HISTORY;
  )sql";
  const auto compiled = compile(system.dialect, sql, options);
  success(*compiled);
  const auto &ddl = *compiled->model.at(compiled->model.roots.front() - 1).ddl;
  CHECK(ddl.db2iObject && ddl.db2iObject->systemName->name == "@ORDHIST");
  CHECK(ddl.db2iObject->recordFormat->name == "ORDERFMT");
  CHECK(ddl.db2iObject->recordFormat->delimited && ddl.db2iObject->volatileTable == false);
  CHECK(compiled->source.slice(ddl.db2iObject->recordFormat->origin) == "\"ORDERFMT\"");
  CHECK(ddl.definitions.front().db2iSystemColumn->name == "CUST_ID");
  const auto &query = compiled->model.at(compiled->model.roots.at(1) - 1);
  CHECK(query.tables.front().name == (std::vector<std::string>{"APP", "@ORDHIST"}));
  CHECK(query.tables.front().definition->name == "ORDER_ACTIVITY_HISTORY");
  const auto &longName = query.expressions.at(query.projections.at(0).expression);
  const auto &physicalName = query.expressions.at(query.projections.at(1).expression);
  CHECK(longName.binding && physicalName.binding && longName.binding->column == physicalName.binding->column);
  CHECK(query.expressions.at(query.projections.at(2).expression).value == "/");
  CHECK(dumpAST(*compiled).find("\"db2iSystemColumn\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"recordFormat\":") != std::string::npos);
  options.extension = profile.extension;
  CHECK(!compile(profile.dialect, "SELECT ID FROM APP/ORDERS;", options)->ok());
  CHECK(!compile(Dialect::Db2,
      "CREATE TABLE APP.ORDER_ACTIVITY_HISTORY FOR SYSTEM NAME ORDHIST (ID INT);")->ok());
}
void db2iRecordNumbersAndLibraryList() {
  const auto profile = *parseDialectProfile("db2i-system");
  LanguageOptions options;
  options.extension = profile.extension;
  NameResolutionContext context;
  context.database = "IBMIRDB";
  context.db2iLibraryList = std::make_shared<const std::vector<std::string>>(
      std::vector<std::string>{"WEST", "EAST"});
  context.db2iCurrentLibrary = "EAST";
  MemoryCatalog catalog;
  catalog.tables.push_back({"IBMIRDB", "WEST", "ORDERS", {{"WEST_CODE", ValueType::Integer}}});
  catalog.tables.push_back({"IBMIRDB", "EAST", "ORDERS", {{"EAST_CODE", ValueType::Integer}}});
  const auto sql = R"sql(
    SELECT RRN(o), WEST_CODE FROM ORDERS o;
    SET CURRENT SCHEMA EAST;
    SELECT EAST_CODE FROM ORDERS;
    SET CURRENT SCHEMA DEFAULT;
    SELECT WEST_CODE FROM ORDERS;
    CREATE TABLE ORDER_LINE_HISTORY FOR SYSTEM NAME HIST (ROW_ID INT);
    SELECT RRN(HIST), ROW_ID FROM HIST;
  )sql";
  const auto compiled = compile(profile.dialect, sql, options, &catalog, context);
  success(*compiled);
  const auto query = [&](std::size_t index) -> const ModelStatement & {
    return compiled->model.at(compiled->model.roots.at(index) - 1);
  };
  CHECK(query(0).context.db2iLibraryLookup && query(0).tables.front().definition->schema == "WEST");
  const auto &record = query(0).expressions.at(query(0).projections.front().expression);
  CHECK(record.kind == ExprKind::Db2iRelativeRecordNumber && record.rowBinding);
  CHECK(record.rowBinding->scope == query(0).id && record.rowBinding->table == 0);
  const auto &recordType = compiled->model.types.get(record.sqlType);
  CHECK(recordType.family == TypeFamily::Decimal && recordType.precision == 15 && recordType.scale == 0);
  CHECK(recordType.nullability == Nullability::Nullable);
  CHECK(!query(2).context.db2iLibraryLookup && query(2).tables.front().definition->schema == "EAST");
  CHECK(query(3).db2Schema->kind == Db2SchemaValueKind::Default && query(3).db2Schema->value == "*LIBL");
  CHECK(query(4).context.db2iLibraryLookup && query(4).tables.front().definition->schema == "WEST");
  CHECK(query(6).tables.front().definition->name == "ORDER_LINE_HISTORY");
  CHECK(query(6).tables.front().definition->schema == "EAST");
  CHECK(dumpModel(*compiled).find("\"db2iLibraryLookup\":true") != std::string::npos);
  CHECK(dumpAST(*compiled).find("\"kind\":\"db2iRelativeRecordNumber\"") != std::string::npos);

  const auto stale = compile(profile.dialect, R"sql(
    CREATE TABLE ORDER_LINE_HISTORY FOR SYSTEM NAME HIST (ROW_ID INT);
    DROP TABLE HIST;
    SELECT ROW_ID FROM EAST/HIST;
  )sql", options, &catalog, context);
  CHECK(stale->syntaxValid && has(*stale, DiagnosticCode::UnknownTable));
  const auto unknown = compile(profile.dialect, "SELECT WEST_CODE FROM ORDERS;", options, &catalog);
  success(*unknown);
  CHECK(!unknown->model.at(unknown->model.roots.front() - 1).tables.front().definition);

  options.extension = SqlExtension::Db2ForI;
  context.db2iDefaultSchema = "WEST";
  const auto defaultSql = compile(profile.dialect, "SET SCHEMA EAST; SET SCHEMA DEFAULT; SELECT WEST_CODE FROM ORDERS;",
                                  options, &catalog, context);
  success(*defaultSql);
  CHECK(defaultSql->model.at(defaultSql->model.roots.back() - 1).context.schema == "WEST");
}
void db2iLabelMetadata() {
  const auto profile = *parseDialectProfile("db2-for-i-system");
  LanguageOptions options;
  options.extension = profile.extension;
  const auto sql = R"sql(
    CREATE TABLE APP/ORDER_ACTIVITY_HISTORY FOR SYSTEM NAME ORDHIST (
      CUSTOMER_IDENTIFIER FOR COLUMN CUST_ID BIGINT,
      ORDER_AMOUNT FOR COLUMN ORDAMT DECIMAL(12, 2)
    );
    LABEL ON TABLE APP/ORDHIST IS 'Orders';
    LABEL ON APP/ORDHIST (CUST_ID IS 'Customer', ORDAMT TEXT IS 'Order total');
  )sql";
  const auto compiled = compile(profile.dialect, sql, options);
  success(*compiled);
  const auto &object = compiled->model.at(compiled->model.roots.at(1) - 1);
  CHECK(object.db2iLabel && object.db2iLabel->entries.front().style == Db2iLabelStyle::ObjectText);
  const auto &label = *compiled->model.at(compiled->model.roots.at(2) - 1).db2iLabel;
  CHECK(label.table == (std::vector<std::string>{"APP", "ORDHIST"}));
  CHECK(label.entries.size() == 2);
  const auto &first = label.entries.front();
  CHECK(first.style == Db2iLabelStyle::ColumnHeading && first.column == "CUST_ID");
  CHECK(first.resolvedColumn == "CUSTOMER_IDENTIFIER");
  CHECK(compiled->source.slice(first.columnOrigin) == "CUST_ID");
  CHECK(compiled->source.slice(first.textOrigin) == "'Customer'");
  CHECK(label.entries.back().style == Db2iLabelStyle::ColumnText);
  CHECK(label.entries.back().resolvedColumn == "ORDER_AMOUNT");
  CHECK(dumpAST(*compiled).find("\"db2iLabel\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"resolvedColumn\":\"ORDER_AMOUNT\"") != std::string::npos);

  MemoryCatalog catalog;
  catalog.tables.push_back({{}, "SESSION", "TEMP_ORDERS", {{"ID", ValueType::Integer}}});
  catalog.tables.back().sessionTemporary = true;
  const auto rejected = compile(profile.dialect, "LABEL ON TABLE SESSION/TEMP_ORDERS IS 'Temporary';", options, &catalog);
  CHECK(rejected->syntaxValid && has(*rejected, DiagnosticCode::InvalidQueryShape));
  CHECK(!compile(Dialect::Db2, "LABEL ON TABLE APP.ORDERS IS 'Orders';")->ok());
}
void db2zStorageProfile() {
  const auto profile = parseDialectProfile("db2-for-zos");
  CHECK(profile && profile->dialect == Dialect::Db2 && profile->extension == SqlExtension::Db2ForZos);
  CHECK(parseDialectProfile("db2zos") == profile);
  CHECK(analysisOnlyProfile(*profile));
  LanguageOptions options;
  options.extension = profile->extension;
  const auto sql = R"sql(
    CREATE STOGROUP storage_group VOLUMES ('ABC001') VCAT CAT;
    CREATE DATABASE #WRK AS WORKFILE FOR DB2A BUFFERPOOL BP32K STOGROUP storage_group;
    ALTER DATABASE APPS CCSID 1140;
  )sql";
  const auto compiled = compile(profile->dialect, sql, options);
  success(*compiled);
  const auto &source = *compiled->statements.at(1).db2zStorage;
  const auto &model = *compiled->model.at(compiled->model.roots.at(1) - 1).db2zStorage;
  CHECK(model.name.name == "#WRK");
  CHECK(source.origin.begin == model.origin.begin && source.origin.end == model.origin.end);
  const auto &workFile = std::get<Db2zDatabaseOptions>(model.options);
  CHECK(workFile.workFile && workFile.storageGroup->name == "STORAGE_GROUP");
  CHECK(compiled->source.slice(workFile.member->origin) == "DB2A");
  CHECK(workFile.bufferPool->name == "BP32K");
  CHECK(std::get<Db2zDatabaseOptions>(compiled->model.at(2).db2zStorage->options).ccsid->number == 1140);
  CHECK(dumpAST(*compiled).find("\"object\":\"stogroup\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"ccsid\":{\"number\":1140") != std::string::npos);
  CHECK(!compile(Dialect::Db2, "CREATE DATABASE WRK AS WORKFILE FOR DB2A;")->ok());
  CHECK(!compile(profile->dialect, "CREATE STOGROUP SG ON '/var/app';", options)->ok());
}
void db2zTableSpaceProfile() {
  LanguageOptions options;
  options.extension = SqlExtension::Db2ForZos;
  const auto sql = R"sql(
    CREATE TABLESPACE ORDERS IN COMMERCE USING STOGROUP HISTSTORE PRIQTY 8000 NUMPARTS 2
        (PARTITION 2 DSSIZE 6G TRACKMOD NO COMPRESS YES HUFFMAN)
        SEGSIZE 8 PAGENUM RELATIVE LOCKMAX SYSTEM;
    ALTER TABLESPACE COMMERCE.ORDERS ALTER PARTITION 2 DSSIZE 12 G;
  )sql";
  const auto compiled = compile(Dialect::Db2, sql, options);
  success(*compiled);
  const auto &first = *compiled->model.at(compiled->model.roots.at(0) - 1).db2zStorage;
  const auto &space = std::get<Db2zTableSpaceOptions>(first.options);
  CHECK(first.name.name == "ORDERS" && space.database->name == "COMMERCE");
  CHECK(space.layout == Db2zSpaceLayout::Range && space.pageNumbering->value == Db2zPageNumbering::Relative);
  CHECK(space.lockMax && !space.lockMax->value);
  CHECK(space.tuning.allocation->target.name == "HISTSTORE");
  CHECK(space.tuning.primaryKilobytes->value == 8000);
  CHECK(space.partitions.size() == 1 && space.partitions.front().number.value == 2);
  const auto &tuning = space.partitions.front().tuning;
  CHECK(compiled->source.slice(tuning.dataSetGigabytes->origin) == "6G");
  CHECK(tuning.compression->value == Db2zCompression::Huffman && !tuning.trackMod->value);
  const auto &second = *compiled->model.at(compiled->model.roots.at(1) - 1).db2zStorage;
  const auto &altered = std::get<Db2zTableSpaceOptions>(second.options).partitions.front().tuning;
  CHECK(compiled->source.slice(altered.dataSetGigabytes->origin) == "12 G");
  CHECK(dumpModel(*compiled).find("\"layout\":\"range\"") != std::string::npos);
  CHECK(dumpAST(*compiled).find("\"dataSetGigabytes\":{\"value\":6") != std::string::npos);

  options.nativeProductVersion = EngineVersion{12};
  const auto unsupported = compile(Dialect::Db2, "CREATE TABLESPACE TMP IN DSNDB07 FOR DGTT;", options);
  CHECK(has(*unsupported, DiagnosticCode::UnsupportedVersion));
  CHECK(!compile(Dialect::Db2, "CREATE TABLESPACE TMP IN DSNDB07 FOR DGTT;")->ok());
}
void db2zTablePlacement() {
  LanguageOptions options;
  options.extension = SqlExtension::Db2ForZos;
  const auto compiled = compile(Dialect::Db2, R"sql(
    CREATE DATABASE SALESD;
    CREATE TABLESPACE SALESTS IN SALESD CCSID UNICODE;
    CREATE TABLE APP.ORDERS (ID INT) IN SALESD.SALESTS CCSID UNICODE
        DATA CAPTURE CHANGES WITH RESTRICT ON DROP;
    ALTER TABLE APP.ORDERS DROP RESTRICT ON DROP;
    SELECT ID FROM APP.ORDERS;
    DROP TABLESPACE SALESD.SALESTS;
  )sql", options);
  success(*compiled);
  const auto &created = *compiled->model.at(compiled->model.roots.at(2) - 1).ddl->db2zTable;
  CHECK(created.location->kind == Db2zTableLocation::Kind::TableSpace);
  CHECK(created.location->database->name == "SALESD" && created.location->target->name == "SALESTS");
  CHECK(compiled->source.slice(created.location->origin) == "IN SALESD.SALESTS");
  CHECK(created.dataCapture->value && created.restrictOnDrop->value);
  const auto &select = compiled->model.at(compiled->model.roots.at(4) - 1);
  const auto &bound = *select.tables.front().definition;
  CHECK(bound.schema == "APP" && bound.name == "ORDERS");
  CHECK(bound.db2zTable && !bound.db2zTable->restrictOnDrop->value);
  CHECK(dumpAST(*compiled).find("\"db2zTable\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"restrictOnDrop\":{\"value\":false") != std::string::npos);
}
void mariaDbOracleQueryProfile() {
  const auto profile = parseDialectProfile("mariadb-oracle");
  CHECK(profile && profile->dialect == Dialect::MariaDB && profile->extension == SqlExtension::MariaDbOracle);
  CHECK(parseDialectProfile("mariadb-oracle-mode") == profile);
  CHECK(analysisOnlyProfile(*profile));
  LanguageOptions options;
  options.extension = profile->extension;
  auto compiled = compile(profile->dialect,
      R"sql(SELECT 1||2-3 AS "answer", 'x'||NULL, NULL||NULL, '' IS NULL FROM DUAL;)sql", options);
  success(*compiled);
  const auto &query = compiled->model.at(compiled->model.roots.front() - 1);
  CHECK(query.tables.empty() && query.mariaDbDual && compiled->source.slice(*query.mariaDbDual) == "DUAL");
  CHECK(query.projections.front().alias == "answer");
  const auto &difference = projection(*compiled);
  CHECK(difference.kind == ExprKind::Binary && difference.value == "-");
  CHECK(query.expressions.at(difference.operands.front()).value == "CONCAT");
  const auto &concatText = compiled->model.types.get(projection(*compiled, 1).sqlType);
  CHECK(concatText.family == TypeFamily::VarCharacter && concatText.nullability == Nullability::NotNull);
  CHECK(compiled->model.types.get(projection(*compiled, 2).sqlType).nullability == Nullability::Nullable);

  compiled = compile(profile->dialect, "SELECT 1 UNION SELECT 2 INTERSECT SELECT 2;", options);
  success(*compiled);
  const auto &set = *compiled->model.at(compiled->model.roots.front() - 1).setOperation;
  CHECK(set.kind == SetKind::Intersect);
  CHECK(compiled->model.at(set.left - 1).setOperation->kind == SetKind::Union);
  compiled = compile(profile->dialect, "SELECT 1 MINUS ALL SELECT 2;", options);
  success(*compiled);
  const auto &minus = *compiled->model.at(compiled->model.roots.front() - 1).setOperation;
  CHECK(minus.kind == SetKind::Except && minus.all);

  auto base = compile(Dialect::MariaDB, R"sql(SELECT "answer", 1||2;)sql");
  success(*base);
  CHECK(projection(*base).kind == ExprKind::String);
  CHECK(projection(*base, 1).value == "OR");
  options.nativeProductVersion = EngineVersion{10, 5};
  CHECK(has(*compile(profile->dialect, "SELECT 1 MINUS SELECT 2;", options), DiagnosticCode::UnsupportedVersion));
}

void mariaDbOracleDeclaredTypes() {
  const auto profile = *parseDialectProfile("mariadb-oracle");
  LanguageOptions options;
  options.extension = profile.extension;
  const auto compiled = compile(profile.dialect, R"sql(
    CREATE TABLE tt (n NUMBER, n2 NUMBER(65,38), ts DATE, v VARCHAR2(16),
                     bin RAW(4), big_text CLOB, big_blob BLOB, tiny BLOB(100),
                     wide RAW(65536), empty_width NUMBER(0,0));
    ALTER TABLE tt ADD COLUMN modified_at DATE;
    SELECT n, n2, ts, v, bin, big_text, big_blob, tiny, wide, empty_width, CAST(ts AS DATE), modified_at FROM tt;
  )sql", options);
  success(*compiled);
  const auto &query = compiled->model.at(compiled->model.roots.back() - 1);
  const auto type = [&](std::size_t i) -> const SqlType & {
    return compiled->model.types.get(query.expressions.at(query.projections.at(i).expression).sqlType);
  };
  CHECK(type(0).family == TypeFamily::Floating && type(0).bits == 64);
  CHECK(type(1).family == TypeFamily::Decimal && type(1).precision == 65 && type(1).scale == 38);
  CHECK(type(2).family == TypeFamily::Timestamp && type(2).flavor == "datetime");
  CHECK(type(3).family == TypeFamily::VarCharacter && type(3).length == 16);
  CHECK(type(4).family == TypeFamily::VarBinary && type(4).length == 4);
  CHECK(type(5).flavor == "LONGTEXT" && type(6).flavor == "LONGBLOB");
  CHECK(type(7).flavor == "TINYBLOB" && type(8).flavor == "MEDIUMBLOB");
  CHECK(type(9).precision == 10 && type(9).scale == 0);
  CHECK(type(10).family == TypeFamily::Date);
  CHECK(type(11).family == TypeFamily::Timestamp && type(11).flavor == "datetime");
}
void babelfishQueryProfile() {
  const auto profile = parseDialectProfile("babelfish");
  CHECK(profile && profile->dialect == Dialect::SQLServer && profile->extension == SqlExtension::Babelfish);
  CHECK(parseDialectProfile("babelfish-tsql") == profile);
  CHECK(analysisOnlyProfile(*profile));
  LanguageOptions options;
  options.extension = profile->extension;
  options.nativeProductVersion = parseEngineVersion("5.4.0");
  const auto compiled = compile(profile->dialect, R"sql(
    CREATE TABLE dbo.accounts ([primary id] INT NOT NULL, balance DECIMAL(12,2));
    SET BABELFISH_SHOWPLAN_ALL ON;
    SELECT TOP (CAST(12.5 AS DECIMAL(4,1))) PERCENT "primary id" FROM dbo.accounts;
    SET BABELFISH_SHOWPLAN_ALL OFF;
    SET BABELFISH_STATISTICS PROFILE ON;
  )sql", options);
  success(*compiled);
  const auto &roots = compiled->model.roots;
  CHECK(roots.size() == 5);
  const auto &estimated = *compiled->model.at(roots.at(1) - 1).sqlServerSet;
  CHECK(estimated.enabled && estimated.options == std::vector{SqlServerSetOption::BabelfishShowplanAll});
  const auto &top = compiled->model.at(roots.at(2) - 1);
  CHECK(top.limitSyntax == LimitSyntax::Top && top.limitUnit == RowLimitUnit::Percent);
  const auto &bound = top.expressions.at(top.limit);
  CHECK(bound.kind == ExprKind::Cast && compiled->model.types.get(bound.sqlType).precision == 4);
  CHECK(compiled->source.slice(bound.origin) == "CAST(12.5 AS DECIMAL(4,1))");
  CHECK(top.tables.front().definition && top.tables.front().definition->columns.size() == 2);
  const auto &actual = *compiled->model.at(roots.back() - 1).sqlServerSet;
  CHECK(actual.enabled && actual.options == std::vector{SqlServerSetOption::BabelfishStatisticsProfile});
  CHECK(dumpAST(*compiled).find("\"unit\":\"percent\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"limitUnit\":\"percent\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("BABELFISH_STATISTICS PROFILE") != std::string::npos);
}
void babelfishBatchContext() {
  const DialectProfile profile{Dialect::SQLServer, SqlExtension::Babelfish};
  LanguageOptions options;
  options.extension = profile.extension;
  ScriptContext session(profile.dialect, nullptr, {});
  const auto configure = compile(profile.dialect,
      "EXEC sys.sp_babelfish_configure @option_value='IGNORE', @option_name='escape_hatch_rowversion';",
      options, &session);
  success(*configure);
  const auto root = configure->model.roots.front();
  const auto &execution = configure->model.at(root - 1).sqlServerExecute;
  CHECK(execution && execution->babelfishRowversion);
  const auto &setting = *execution->babelfishRowversion;
  CHECK(setting.mode == BabelfishRowversionMode::Ignore && !setting.serverScope);
  CHECK(configure->source.slice(setting.origin) == "'IGNORE'");
  CHECK(dumpAST(*configure).find("\"babelfishRowversion\":{\"mode\":\"ignore\"") != std::string::npos);
  CHECK(dumpModel(*configure).find("\"babelfishRowversion\":{\"mode\":\"ignore\"") != std::string::npos);
  CHECK(!session.observe(configure->model, root));
  const auto early = compile(profile.dialect, "SELECT CAST(1 AS TIMESTAMP);", options, &session);
  CHECK(early->syntaxValid && !early->ok());
  session.sqlServerBatchBoundary();
  const auto typed = compile(profile.dialect, R"sql(
    CREATE TABLE dbo.events (id INT, revision SYS.ROWVERSION);
    DECLARE @revision [ROWVERSION];
    SELECT r.revision, CAST(1 AS TIMESTAMP), @revision FROM dbo.events AS r;
  )sql", options, &session);
  success(*typed);
  const auto &query = typed->model.at(typed->model.roots.back() - 1);
  CHECK(query.tables.front().definition && query.tables.front().definition->columns.size() == 2);
  CHECK(!query.tables.front().definition->columns.back().writable);
  for (const auto &projection : query.projections) {
    const auto &type = typed->model.types.get(query.expressions.at(projection.expression).sqlType);
    CHECK(type.family == TypeFamily::Binary && type.length == 8 && type.lengthUnit == LengthUnit::Bytes);
    CHECK(type.flavor == "rowversion");
  }
}
void sapIqTypesAndStorage() {
  const auto profile = parseDialectProfile("sap-iq");
  CHECK(profile && profile->dialect == Dialect::SqlAnywhere && profile->extension == SqlExtension::SapIq);
  CHECK(parseDialectProfile("sybase-iq") == profile);
  LanguageOptions options;
  options.extension = profile->extension;
  const auto compiled = compile(profile->dialect, R"sql(
    CREATE TABLE owner.products (
      [order id] UNSIGNED BIGINT NOT NULL,
      category VARCHAR(30) IQ UNIQUE (40000000),
      estimate DECIMAL, amount NUMERIC(110,49),
      source_value LONG BINARY, created_at SMALLDATETIME
    ) DISABLE RLV STORE IN [analytic store];
    SELECT TOP 5 START AT 2 [order id], category, estimate, amount, source_value, created_at
    FROM owner.products ORDER BY [order id];
  )sql", options);
  success(*compiled);
  CHECK(compiled->model.roots.size() == 2);
  const auto &table = *compiled->model.at(compiled->model.roots.front() - 1).ddl;
  CHECK(table.sapIqRlvStore == false && table.tablespace == "analytic store");
  CHECK(table.definitions.at(1).sapIqCardinality && table.definitions.at(1).constraints.empty());
  CHECK(table.definitions.at(1).sapIqCardinality->distinctValues == 40000000);
  CHECK(compiled->source.slice(table.definitions.at(1).sapIqCardinality->origin) == "IQ UNIQUE (40000000)");
  const auto &query = compiled->model.at(compiled->model.roots.back() - 1);
  CHECK(query.limitSyntax == LimitSyntax::SqlAnywhereTop && query.sqlAnywhereStartAt);
  const auto columnType = [&](std::size_t i) -> const SqlType & {
    return compiled->model.types.get(query.expressions.at(query.projections.at(i).expression).sqlType);
  };
  CHECK(columnType(0).bits == 64 && columnType(0).unsignedInteger == true);
  CHECK(columnType(1).length == 30 && columnType(1).lengthUnit == LengthUnit::Bytes);
  CHECK(columnType(2).precision == 126 && columnType(2).scale == 38);
  CHECK(columnType(3).precision == 110 && columnType(3).scale == 49);
  CHECK(columnType(4).family == TypeFamily::Bytes && columnType(4).flavor == "LONG BINARY");
  CHECK(columnType(5).family == TypeFamily::Timestamp && columnType(5).precision == 6);
  CHECK(dumpAST(*compiled).find("\"sapIqCardinality\":{\"distinctValues\":40000000") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"sapIqRlvStore\":false") != std::string::npos);
}
void sapIqIndexDescriptor() {
  LanguageOptions options;
  options.extension = SqlExtension::SapIq;
  const auto compiled = compile(Dialect::SqlAnywhere, R"sql(
    CREATE TABLE owner.products (sku INTEGER, label VARCHAR(128));
    CREATE WD INDEX words ON owner.products (label) IN [keyword store]
      NOTIFY 0 DELIMITED BY ' .' LIMIT 80 DELIMITED BY ', ' LIMIT 20;
    CREATE UNIQUE INDEX product_sku ON owner.products (sku);
  )sql", options);
  success(*compiled);
  const auto &word = compiled->model.at(compiled->model.roots.at(1) - 1);
  CHECK(word.ddl && word.ddl->sapIqIndex);
  const auto &index = *word.ddl->sapIqIndex;
  CHECK(index.kind == SapIqIndexKind::Word && index.explicitKind);
  CHECK(index.notifyRows == 0 && index.wordLimit == 20 && index.delimiters == ", ");
  CHECK(word.ddl->tablespace == "keyword store");
  CHECK(compiled->source.slice(index.origin).find("WD INDEX words") == 0);
  const auto &column = word.expressions.at(word.ddl->keys.front().expression);
  CHECK(column.binding && column.binding->column == 1);
  const auto &implicit = *compiled->model.at(compiled->model.roots.back() - 1).ddl;
  CHECK(implicit.unique && implicit.sapIqIndex && implicit.sapIqIndex->kind == SapIqIndexKind::HighGroup);
  CHECK(!implicit.sapIqIndex->explicitKind);
  CHECK(dumpAST(*compiled).find("\"sapIqIndex\":{\"kind\":\"WD\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"wordLimit\":20") != std::string::npos);
}
void yellowbrickPartitionLayout() {
  LanguageOptions options;
  options.extension = SqlExtension::Yellowbrick;
  const auto compiled = compile(Dialect::PostgreSQL, R"sql(
    CREATE TABLE events (
      sale_id BIGINT NOT NULL, event_date DATE NOT NULL, customer_id INT, sales_region VARCHAR(8)
    ) DISTRIBUTE ON (sale_id) CLUSTER ON (event_date)
    PARTITION BY (RANGE (event_date BETWEEN DATE '2020-01-01' AND DATE '2020-12-31' EACH INTERVAL '1 day'),
                  HASH (customer_id WITH 120 PARTITIONS, IS NULL));
    CREATE TABLE summarized (buyer, region) AS SELECT customer_id, sales_region FROM events WITH NO DATA
      PARTITION BY (HASH (buyer WITH 100 PARTITIONS, IS NULL));
    SELECT buyer, region FROM summarized;
  )sql", options);
  success(*compiled);
  const auto &roots = compiled->model.roots;
  CHECK(roots.size() == 3);
  const auto &create = compiled->model.at(roots.front() - 1);
  const auto &layout = *create.ddl->yellowbrickLayout;
  CHECK(layout.partitions.size() == 2);
  const auto &range = layout.partitions.at(0);
  CHECK(range.column == "event_date" && !range.buckets && !range.nulls && !range.outside);
  CHECK(create.expressions.at(range.start).kind == ExprKind::TypedLiteral);
  CHECK(create.expressions.at(range.start).value == "2020-01-01");
  CHECK(create.expressions.at(range.step).kind == ExprKind::Interval);
  CHECK(compiled->source.slice(create.expressions.at(range.step).origin) == "INTERVAL '1 day'");
  const auto &hash = layout.partitions.at(1);
  CHECK(hash.column == "customer_id" && hash.buckets == 120 && hash.nulls);
  CHECK(compiled->source.slice(hash.origin) == "HASH (customer_id WITH 120 PARTITIONS, IS NULL)");
  const auto &ctas = compiled->model.at(roots.at(1) - 1);
  CHECK(ctas.ddl->yellowbrickLayout->partitions.front().column == "buyer");
  const auto &read = compiled->model.at(roots.back() - 1);
  CHECK(read.tables.at(0).definition->columns.at(0).sqlType->bits == 32);
  CHECK(dumpAST(*compiled).find("\"partitions\":[{") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"partitions\":[{") != std::string::npos);
}
void yellowbrickTableLayout() {
  const auto profile = parseDialectProfile("yellowbrick");
  CHECK(profile && profile->dialect == Dialect::PostgreSQL && profile->extension == SqlExtension::Yellowbrick);
  LanguageOptions options;
  options.extension = profile->extension;
  const auto compiled = compile(profile->dialect, R"sql(
    CREATE TABLE sales (
      id BIGINT PRIMARY KEY, account VARCHAR(ANY) UNIQUE, shipped DATE, amount DECIMAL
    ) DISTRIBUTE ON (id) CLUSTER ON (account, shipped);
    CREATE TEMP TABLE recent_sales (sales_id, buyer, recent_amount) ON COMMIT DELETE ROWS AS
      SELECT id, account, amount FROM sales WITH NO DATA DISTRIBUTE ON (sales_id) SORT ON (buyer);
    SELECT sales_id, buyer, recent_amount FROM recent_sales;
  )sql", options);
  success(*compiled);
  const auto &roots = compiled->model.roots;
  CHECK(roots.size() == 3);
  const auto &ddl = *compiled->model.at(roots.front() - 1).ddl;
  CHECK(ddl.yellowbrickLayout && ddl.yellowbrickLayout->placement == MppPlacement::Hash);
  CHECK(ddl.yellowbrickLayout->distributionColumn == "id" && ddl.yellowbrickLayout->clustered);
  CHECK((ddl.yellowbrickLayout->orderColumns == std::vector<std::string>{"account", "shipped"}));
  CHECK(ddl.definitions.at(0).constraints.front().notEnforced);
  CHECK(ddl.definitions.at(1).constraints.front().notEnforced);
  CHECK(compiled->source.slice(ddl.yellowbrickLayout->distributionOrigin) == "DISTRIBUTE ON (id)");

  const auto &ctas = compiled->model.at(roots.at(1) - 1);
  CHECK(ctas.source && ctas.ddl->temporary && ctas.ddl->onCommit == "DELETE ROWS");
  CHECK(ctas.ddl->withNoData && ctas.ddl->yellowbrickLayout->withData == false);
  CHECK(ctas.ddl->yellowbrickLayout->distributionColumn == "sales_id");
  const auto &read = compiled->model.at(roots.back() - 1);
  const auto &table = *read.tables.front().definition;
  CHECK(table.columns.size() == 3 && table.columns.at(1).name == "buyer");
  CHECK(table.columns.at(1).sqlType->length == 64'000);
  CHECK(table.columns.at(1).sqlType->lengthUnit == LengthUnit::Bytes);
  CHECK(table.columns.at(2).sqlType->precision == 18 && table.columns.at(2).sqlType->scale == 0);
  CHECK(dumpAST(*compiled).find("\"yellowbrickLayout\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"yellowbrickLayout\":") != std::string::npos);
}
void sapAseSelectIntoAndTypes() {
  LanguageOptions options;
  options.extension = SqlExtension::SapAse;
  const auto compiled = compile(Dialect::SQLServer, R"sql(
    CREATE TABLE dbo.invoice (id UNSIGNED BIGINT PRIMARY KEY, posted BIGDATETIME, code UNIVARCHAR(24))
      LOCK DATAROWS;
    SELECT TOP 3 id, posted, code, CAST('03:15:33.812345' AS BIGTIME) AS latest
      INTO dbo.invoice_copy ON audit_segment LOCK DATAPAGES WITH DML_LOGGING=MINIMAL
      FROM dbo.invoice ORDER BY id;
    ALTER TABLE dbo.invoice_copy ADD created_at BIGDATETIME;
    ALTER TABLE dbo.invoice LOCK ALLPAGES;
    SELECT copy.id, copy.posted, copy.code, copy.latest, copy.created_at
      FROM dbo.invoice_copy copy JOIN dbo.invoice origin ON copy.id=origin.id;
  )sql", options);
  success(*compiled);
  const auto &roots = compiled->model.roots;
  CHECK(roots.size() == 5);
  const auto &into = compiled->model.at(roots.at(1) - 1);
  CHECK(into.kind == StatementKind::Create && into.ddl && into.ddl->sapAseSelectInto && into.source);
  CHECK(into.ddl->sapAseSelectInto->segment == "audit_segment");
  CHECK(into.ddl->sapAseSelectInto->logging == SapAseDmlLogging::Minimal);
  CHECK(compiled->source.slice(into.ddl->sapAseSelectInto->origin).find("INTO dbo.invoice_copy") == 0);
  const auto &query = compiled->model.at(into.source - 1);
  CHECK(query.limitSyntax == LimitSyntax::Top && query.orderBy.size() == 1);
  CHECK(into.derivedTableDefinition && into.derivedTableDefinition->columns.size() == 4);

  const auto &select = compiled->model.at(roots.back() - 1);
  const auto &copy = *select.tables.at(0).definition;
  CHECK(copy.sapAseLockScheme == SapAseLockScheme::DataPages && copy.columns.size() == 5);
  const auto &id = *copy.columns.at(0).sqlType;
  CHECK(id.family == TypeFamily::Integer && id.bits == 64 && id.unsignedInteger == true);
  const auto &posted = *copy.columns.at(1).sqlType;
  CHECK(posted.family == TypeFamily::Timestamp && posted.precision == 6);
  const auto &code = *copy.columns.at(2).sqlType;
  CHECK(code.family == TypeFamily::VarCharacter && code.length == 24 && code.lengthUnit == LengthUnit::Utf16CodeUnits);
  const auto &latest = *copy.columns.at(3).sqlType;
  CHECK(latest.family == TypeFamily::Time && latest.precision == 6);
  CHECK(copy.columns.at(4).sqlType->family == TypeFamily::Timestamp);
  const auto &source = *select.tables.at(1).definition;
  CHECK(source.sapAseLockScheme == SapAseLockScheme::AllPages && source.primaryKeyKnown);
  CHECK(source.primaryKey.size() == 1 && source.primaryKey.front() == "id");
  CHECK(dumpAST(*compiled).find("\"sapAseSelectInto\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"sapAseSelectInto\":") != std::string::npos);
}
void sapAseProfile() {
  const auto profile = parseDialectProfile("sap-ase");
  CHECK(profile && profile->dialect == Dialect::SQLServer && profile->extension == SqlExtension::SapAse);
  CHECK(parseDialectProfile("sybase-ase") == profile);
  LanguageOptions options;
  options.extension = profile->extension;
  const auto compiled = compile(profile->dialect, R"sql(
    SELECT "a ""quoted"" string" AS message;
    SET QUOTED_IDENTIFIER ON;
    CREATE TABLE "order report" ("order number" INT) LOCK DATAROWS;
    SELECT TOP 4294967295 "order number" FROM "order report" AT ISOLATION REPEATABLE READ;
    SELECT "order number" FROM "order report" ORDER BY "order number" ROWS OFFSET 2 LIMIT 5;
    ALTER TABLE "order report" LOCK DATAPAGES;
  )sql", options);
  success(*compiled);
  const auto &roots = compiled->model.roots;
  CHECK(roots.size() == 6);
  const auto &literal = compiled->model.at(roots.front() - 1);
  CHECK(literal.expressions.at(literal.projections.front().expression).value == "a \"quoted\" string");
  CHECK(!literal.context.sqlServerQuotedIdentifier.value_or(true));
  const auto &table = *compiled->model.at(roots.at(2) - 1).ddl;
  CHECK(table.sapAseTableLock && table.sapAseTableLock->scheme == SapAseLockScheme::DataRows);
  const auto &top = compiled->model.at(roots.at(3) - 1);
  CHECK(top.context.sqlServerQuotedIdentifier.value_or(false));
  CHECK(top.limitSyntax == LimitSyntax::Top && top.expressions.at(top.limit).value == "4294967295");
  CHECK(top.sapAseIsolation && top.sapAseIsolation->level == 2 && !top.sapAseIsolation->numeric);
  CHECK(compiled->source.slice(top.sapAseIsolation->origin) == "AT ISOLATION REPEATABLE READ");
  const auto &paged = compiled->model.at(roots.at(4) - 1);
  CHECK(paged.limitSyntax == LimitSyntax::SapAseRows);
  CHECK(paged.expressions.at(paged.limit).value == "5" && paged.expressions.at(paged.offset).value == "2");
  const auto &alter = *compiled->model.at(roots.at(5) - 1).ddl;
  CHECK(alter.sapAseTableLock && alter.sapAseTableLock->scheme == SapAseLockScheme::DataPages);
  CHECK(dumpAST(*compiled).find("\"sapAseIsolation\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"sapAseTableLock\":") != std::string::npos);

  LanguageOptions quoted = options;
  quoted.sapAseQuotedIdentifier = true;
  success(*compile(profile->dialect, "CREATE TABLE \"order report\" (id INT);", quoted));
}
void athenaPartitionMaintenance() {
  LanguageOptions options;
  options.extension = SqlExtension::Athena;
  const auto compiled = compile(Dialect::Trino, R"sql(
    CREATE EXTERNAL TABLE source_events (id BIGINT)
    PARTITIONED BY (region STRING, day_id INT) LOCATION 's3://example/events/';
    ALTER TABLE source_events ADD IF NOT EXISTS PARTITION (region="eu", day_id=-5)
    LOCATION 's3://example/events/region=eu/day_id=-5/' PARTITION (region='us', day_id=7);
    ALTER TABLE source_events DROP IF EXISTS PARTITION (region='eu');
    MSCK REPAIR TABLE source_events;
    SELECT region, day_id FROM source_events;
  )sql", options);
  success(*compiled);
  const auto &roots = compiled->model.roots;
  CHECK(roots.size() == 5);
  const auto &add = compiled->model.at(roots.at(1) - 1);
  const auto &partitions = *add.ddl->athenaPartitionChange;
  CHECK(partitions.action == AthenaPartitionAction::Add && partitions.guarded);
  CHECK(partitions.partitions.size() == 2);
  const auto &first = partitions.partitions.front();
  CHECK(first.keys.size() == 2 && first.keys.at(1).column == "day_id");
  CHECK(first.location == "s3://example/events/region=eu/day_id=-5/");
  CHECK(compiled->source.slice(first.keys.at(1).origin) == "day_id=-5");
  CHECK(add.expressions.at(first.keys.at(0).value).value == "eu");
  CHECK(add.expressions.at(first.keys.at(1).value).kind == ExprKind::Unary);
  const auto &drop = *compiled->model.at(roots.at(2) - 1).ddl->athenaPartitionChange;
  CHECK(drop.action == AthenaPartitionAction::Drop && drop.guarded);
  const auto &repair = compiled->model.at(roots.at(3) - 1);
  CHECK(repair.kind == StatementKind::AthenaRepairTable);
  CHECK(repair.ddl->athenaPartitionChange->action == AthenaPartitionAction::Repair);
  const auto &read = compiled->model.at(roots.back() - 1);
  const auto &table = *read.tables.at(0).definition;
  CHECK(table.columns.size() == 3 && table.athenaLayout);
  CHECK((table.athenaLayout->partitionColumns == std::vector<std::string>{"region", "day_id"}));
  CHECK(dumpAST(*compiled).find("\"athenaPartitionChange\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"athenaPartitionChange\":") != std::string::npos);
}
void athenaUnload() {
  LanguageOptions options;
  options.extension = SqlExtension::Athena;
  const auto compiled = compile(Dialect::Trino,
      "CREATE TABLE source_events AS SELECT 1 AS id, 'ea' AS region WITH NO DATA; "
      "UNLOAD (SELECT id, region FROM source_events WHERE id > 0) TO 's3://example-export/events/' "
      "WITH (format='PARQUET', partitioned_by=ARRAY['region']);", options);
  success(*compiled);
  const auto &command = compiled->model.at(compiled->model.roots.at(1) - 1);
  CHECK(command.kind == StatementKind::AthenaUnload && command.athenaUnload && command.source);
  const auto &unload = *command.athenaUnload;
  CHECK(unload.destination == "s3://example-export/events/");
  CHECK(compiled->source.slice(unload.destinationOrigin) == "'s3://example-export/events/'");
  CHECK(unload.properties.size() == 2 && unload.properties.at(1).name == "partitioned_by");
  const auto &partitioned = command.expressions.at(unload.properties.at(1).value);
  CHECK(partitioned.kind == ExprKind::ArrayConstructor && partitioned.operands.size() == 1);
  const auto &source = compiled->model.at(command.source - 1);
  CHECK(source.where && source.expressions.at(source.projections.at(1).expression).binding);
  CHECK(dumpAST(*compiled).find("\"athenaUnload\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"athenaUnload\":") != std::string::npos);
}
void athenaCtas() {
  const auto profile = parseDialectProfile("athena");
  CHECK(profile && profile->dialect == Dialect::Trino && profile->extension == SqlExtension::Athena);
  LanguageOptions options;
  options.extension = profile->extension;
  options.nativeProductVersion = parseEngineVersion("3");
  const auto compiled = compile(profile->dialect,
      "CREATE TABLE analytics.metrics WITH (table_type='ICEBERG', is_external=false, "
      "location='s3://example/metrics/', partitioning=ARRAY['day(day_value)','bucket(id, 16)']) "
      "AS SELECT DATE '2026-01-02' AS day_value, 39 AS id WITH NO DATA; "
      "SELECT id, day_value FROM analytics.metrics;", options);
  success(*compiled);
  const auto &definition = compiled->model.at(compiled->model.roots.front() - 1);
  CHECK(definition.ddl && definition.ddl->trino && definition.ddl->withNoData);
  CHECK(definition.ddl->trino->withData == false);
  CHECK(definition.ddl->trino->properties.size() == 4);
  const auto &layout = definition.ddl->trino->properties.at(3);
  CHECK(layout.name == "partitioning");
  CHECK(compiled->source.slice(layout.origin) == "partitioning=ARRAY['day(day_value)','bucket(id, 16)']");
  const auto &transforms = definition.expressions.at(layout.value);
  CHECK(transforms.kind == ExprKind::ArrayConstructor && transforms.operands.size() == 2);
  const auto &read = compiled->model.at(compiled->model.roots.at(1) - 1);
  CHECK(read.tables.front().definition && read.tables.front().definition->columns.size() == 2);
  CHECK(read.expressions.at(read.projections.front().expression).binding);
  CHECK(dumpModel(*compiled).find("\"dialectProfile\":\"athena\"") != std::string::npos);
}
void sparkTypedLiterals() {
  const auto compiled = compile(Dialect::SparkSql,
      "SELECT - /* tiny */ 128y, -32768S, -2147483648, -9223372036854775808L, "
      "9223372036854775808, 0123.4500BD, 1e-3BD, 1e3BD, 2.0F, 2e0, X 'abc';");
  success(*compiled);
  const auto type = [&](std::size_t column) -> const SqlType & {
    return compiled->model.types.get(projection(*compiled, column).sqlType);
  };
  CHECK(type(0).bits == 8 && type(1).bits == 16 && type(2).bits == 32 && type(3).bits == 64);
  CHECK(compiled->source.slice(projection(*compiled, 0).origin) == "- /* tiny */ 128y");
  CHECK(type(4).family == TypeFamily::Decimal && type(4).precision == 19 && type(4).scale == 0);
  CHECK(type(5).family == TypeFamily::Decimal && type(5).precision == 7 && type(5).scale == 4);
  CHECK(type(6).precision == 3 && type(6).scale == 3 && type(7).precision == 4 && type(7).scale == 0);
  CHECK(type(8).family == TypeFamily::Floating && type(8).bits == 32);
  CHECK(type(9).family == TypeFamily::Floating && type(9).bits == 64);
  const auto &hex = projection(*compiled, 10);
  CHECK(hex.kind == ExprKind::BinaryLiteral && hex.value == "0ABC" && type(10).length == 2);
  CHECK(compiled->source.slice(hex.origin) == "X 'abc'");

  LanguageOptions hive;
  hive.extension = SqlExtension::Hive;
  const auto dialect = compile(Dialect::SparkSql, "SELECT 123.4500BD, 1.25F, 9D, -128Y;", hive);
  CHECK(has(*dialect, DiagnosticCode::InvalidQueryShape));
  const auto &types = dialect->model.types;
  const auto &decimal = types.get(projection(*dialect, 0).sqlType);
  CHECK(decimal.precision == 5 && decimal.scale == 2);
  const auto &number = types.get(projection(*dialect, 1).sqlType);
  CHECK(number.family == TypeFamily::Decimal);
  CHECK(types.get(projection(*dialect, 2).sqlType).bits == 64);
}
void sparkTableFunctions() {
  const auto compiled = compile(Dialect::SparkSql,
      "SELECT t.id, e.pos, e.col FROM range(2) t "
      "LEFT JOIN LATERAL posexplode(array(t.id,5L)) e ON e.pos > 0;");
  success(*compiled);
  const auto &query = compiled->model.at(compiled->model.roots.front() - 1);
  const auto &range = *query.tables.at(0).sparkGenerator;
  CHECK(range.syntax.kind == SparkGeneratorKind::Range);
  CHECK(range.syntax.site == SparkGeneratorSite::TableReference);
  const auto &explode = *query.tables.at(1).sparkGenerator;
  CHECK((explode.argumentTables == std::vector<std::size_t>{0}));
  CHECK(explode.syntax.site == SparkGeneratorSite::TableReference && explode.syntax.kind == SparkGeneratorKind::PosExplode);
  CHECK(query.tables.at(1).sourceLateralKeyword);
  const auto &join = query.relations.back();
  CHECK(join.join == JoinKind::Left && join.lateral && join.sourceLateralKeyword && join.condition);
  CHECK(compiled->source.slice(query.expressions.at(join.condition).origin) == "e.pos > 0");
  CHECK(compiled->source.slice(explode.syntax.origin) == "LATERAL posexplode(array(t.id,5L))");
  const auto &types = compiled->model.types;
  const auto &id = types.get(projection(*compiled, 0).sqlType);
  CHECK(id.family == TypeFamily::Integer && id.bits == 64 && id.nullability == Nullability::NotNull);
  const auto &position = types.get(projection(*compiled, 1).sqlType);
  CHECK(position.family == TypeFamily::Integer && position.bits == 32 && position.nullability == Nullability::Nullable);
  CHECK(dumpModel(*compiled).find("\"site\":\"table-reference\"") != std::string::npos);

  const auto named = compile(Dialect::SparkSql, "SELECT col FROM explode(collection => array(1));");
  success(*named);
  const auto &root = named->model.at(named->model.roots.front() - 1);
  const auto &arg = root.expressions.at(root.tables.front().sparkGenerator->syntax.arguments.front());
  CHECK(arg.kind == ExprKind::NamedArgument && (arg.name == std::vector<std::string>{"collection"}));
  CHECK(named->model.types.get(projection(*named).sqlType).family == TypeFamily::Integer);
}
void sparkTupleGenerators() {
  const auto compiled = compile(Dialect::SparkSql,
      "SELECT st.col0, st.col1, j.c0, j.c1 FROM (SELECT '{\"a\":1}' AS doc, 'a' AS k) t "
      "LATERAL VIEW stack(1+1, 'title', 2L, NULL, 4L) st "
      "LATERAL VIEW json_tuple(t.doc, t.k, 'missing') j;");
  success(*compiled);
  const auto &query = compiled->model.at(compiled->model.roots.front() - 1);
  const auto &stack = *query.tables.at(1).sparkGenerator;
  CHECK(stack.syntax.kind == SparkGeneratorKind::Stack && stack.syntax.arguments.size() == 5);
  CHECK(query.tables.at(2).sparkGenerator->syntax.kind == SparkGeneratorKind::JsonTuple);
  const auto &types = compiled->model.types;
  CHECK(types.get(projection(*compiled, 0).sqlType).family == TypeFamily::String);
  const auto &number = types.get(projection(*compiled, 1).sqlType);
  CHECK(number.family == TypeFamily::Integer && number.bits == 64 && number.nullability == Nullability::Nullable);
  for (const auto index : {2u, 3u}) {
    const auto &property = types.get(projection(*compiled, index).sqlType);
    CHECK(property.family == TypeFamily::String && property.nullability == Nullability::Nullable);
  }
  const auto &input = *query.tables.at(2).definition;
  CHECK(input.complete && input.arityKnown && input.columns.size() == 2);
  CHECK(input.columns.at(0).name == "c0" && input.columns.at(1).name == "c1");
}
void sparkGenerators() {
  const auto compiled = compile(Dialect::SparkSql,
      "SELECT p.pos, p.key, p.value, q.pos FROM (SELECT map('a',1) AS entries) t "
      "LATERAL VIEW posexplode(t.entries) p "
      "LATERAL VIEW OUTER posexplode(array(p.value)) q;");
  success(*compiled);
  const auto &query = compiled->model.at(compiled->model.roots.front() - 1);
  CHECK(query.tables.size() == 3 && query.relations.size() == 5);
  CHECK(query.relations.back().implicitLateral && query.relations.back().join == JoinKind::Left);
  const auto &source = *query.tables.at(2).sparkGenerator;
  CHECK(source.syntax.kind == SparkGeneratorKind::PosExplode && source.syntax.outer);
  CHECK((source.argumentTables == std::vector<std::size_t>{0, 1}));
  CHECK(compiled->source.slice(source.syntax.origin) == "LATERAL VIEW OUTER posexplode(array(p.value)) q");
  const auto &argument = query.expressions.at(source.syntax.arguments.front());
  const auto &boundValue = query.expressions.at(argument.operands.front());
  CHECK(boundValue.binding && boundValue.binding->table == 1 && boundValue.binding->column == 2);
  const auto &types = compiled->model.types;
  const auto &position = types.get(projection(*compiled, 0).sqlType);
  CHECK(position.family == TypeFamily::Integer && position.bits == 32 && position.nullability == Nullability::NotNull);
  CHECK(types.get(projection(*compiled, 1).sqlType).family == TypeFamily::String);
  CHECK(types.get(projection(*compiled, 2).sqlType).family == TypeFamily::Integer);
  CHECK(types.get(projection(*compiled, 3).sqlType).nullability == Nullability::Nullable);
  CHECK(dumpAST(*compiled).find("\"sparkGenerator\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"sparkGenerator\":") != std::string::npos);

  const auto records = compile(Dialect::SparkSql,
      "SELECT item.code, item.label FROM (SELECT 1 AS id) t "
      "LATERAL VIEW inline(array(struct(t.id AS code, 'x' AS label))) item;");
  success(*records);
  CHECK(records->model.types.get(projection(*records).sqlType).family == TypeFamily::Integer);
  CHECK(records->model.types.get(projection(*records, 1).sqlType).family == TypeFamily::String);
}
void googleSqlValueSources() {
  LanguageOptions options;
  options.extension = SqlExtension::BigQuery;
  const auto sql = "SELECT elem, elem.a, idx FROM (SELECT 1 AS id) src "
                   "LEFT JOIN UNNEST([STRUCT(2 AS a, 'x' AS b)]) elem WITH OFFSET AS idx ON src.id < 0;";
  const auto parsed = compile(Dialect::GoogleSql, sql, options);
  success(*parsed);
  const auto &query = parsed->model.at(parsed->model.roots.front() - 1);
  const auto &join = query.relations.back();
  CHECK(join.join == JoinKind::Left && join.lateral && join.condition);
  CHECK(parsed->source.slice(query.expressions.at(join.condition).origin) == "src.id < 0");
  const auto &table = query.tables.back();
  CHECK(table.googleSqlUnnest && table.definition);
  const auto &unnest = *table.googleSqlUnnest;
  CHECK(!unnest.syntax.implicit && unnest.syntax.withOffset && unnest.syntax.offsetAlias == "idx");
  CHECK(unnest.argumentTables == std::vector<std::size_t>{0} && unnest.offsetColumn == 2);
  CHECK(table.definition->columns.size() == 3 && table.definition->columns[1].name == "b");
  CHECK(parsed->source.slice(unnest.syntax.origin) == "UNNEST([STRUCT(2 AS a, 'x' AS b)]) elem WITH OFFSET AS idx");
  const auto &record = projection(*parsed);
  CHECK(record.rowBinding && record.rowBinding->table == 1);
  const auto &types = parsed->model.types;
  const auto &row = types.get(record.sqlType);
  CHECK(row.structured && (row.structured->names == std::vector<std::string>{"a", "b"}));
  CHECK(row.nullability == Nullability::Nullable);
  const auto &field = projection(*parsed, 1);
  CHECK(field.binding && field.binding->column == 0 && types.get(field.sqlType).bits == 64);
  const auto &offset = projection(*parsed, 2);
  CHECK(offset.binding && offset.binding->column == 2);
  CHECK(types.get(offset.sqlType).family == TypeFamily::Integer && types.get(offset.sqlType).bits == 64);
  CHECK(types.get(offset.sqlType).nullability == Nullability::Nullable);
  CHECK(dumpAST(*parsed).find("\"googleSqlUnnest\":") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"offsetAlias\":\"idx\"") != std::string::npos);

  const auto indexed = compile(Dialect::GoogleSql, "SELECT offset FROM UNNEST([0xA,0xE]) e WITH OFFSET;", options);
  success(*indexed);
  CHECK(indexed->model.types.get(projection(*indexed).sqlType).nullability == Nullability::NotNull);

  const auto implicit = compile(Dialect::GoogleSql,
      "SELECT n, i, 'abc' NOT IN UNNEST([]) "
      "FROM (SELECT [1,2] AS nums) src, src.nums n WITH OFFSET i;", options);
  success(*implicit);
  const auto &implicitQuery = implicit->model.at(implicit->model.roots.front() - 1);
  const auto &native = *implicitQuery.tables.back().googleSqlUnnest;
  CHECK(native.syntax.implicit && native.syntax.offsetAlias == "i");
  const auto &path = implicitQuery.expressions.at(native.syntax.expression);
  CHECK(path.binding && path.binding->table == 0);
  CHECK(implicit->source.slice(path.origin) == "src.nums");
  CHECK(implicit->model.types.get(projection(*implicit).sqlType).family == TypeFamily::Integer);
  const auto &membership = projection(*implicit, 2);
  CHECK(membership.kind == ExprKind::In && membership.value == "NOT IN UNNEST");
  const auto &boolean = implicit->model.types.get(membership.sqlType);
  CHECK(boolean.family == TypeFamily::Boolean && boolean.nullability == Nullability::NotNull);

  const auto values = compile(Dialect::GoogleSql,
      "SELECT ARRAY(SELECT AS STRUCT r.*, i FROM UNNEST([STRUCT(2 AS a, 'x' AS b)]) r WITH OFFSET i), "
      "(SELECT AS STRUCT 1 AS id, [2,3] AS nums), "
      "ARRAY(SELECT AS STRUCT 1 AS id UNION ALL SELECT AS STRUCT 2.5 AS renamed);", options);
  success(*values);
  const auto &array = projection(*values, 0);
  const auto &schema = *values->model.at(array.query - 1).googleSqlValueTable;
  CHECK(schema.syntax.mode == GoogleSqlSelectAs::Struct && schema.fields.size() == 3);
  CHECK(schema.fields[0].bindings.size() == 1 && schema.fields[2].expression);
  CHECK(values->source.slice(schema.syntax.origin) == "AS STRUCT");
  const auto &typesValue = values->model.types;
  const auto &arrayValue = typesValue.get(array.sqlType);
  CHECK(arrayValue.arrayDimensions == 1 && arrayValue.structured);
  CHECK((arrayValue.structured->names == std::vector<std::string>{"a", "b", "i"}));
  CHECK(arrayValue.structured->fields[0].family == TypeFamily::Integer);
  CHECK(arrayValue.structured->fields[1].family == TypeFamily::String);
  CHECK(arrayValue.structured->fields[2].family == TypeFamily::Integer);
  CHECK(typesValue.get(schema.rowType).arrayDimensions == 0);
  CHECK(typesValue.get(schema.rowType).nullability == Nullability::NotNull);

  const auto &scalar = typesValue.get(projection(*values, 1).sqlType);
  CHECK(scalar.structured && scalar.structured->fields[1].arrayDimensions == 1);
  CHECK(scalar.nullability == Nullability::Nullable);
  const auto &merged = typesValue.get(projection(*values, 2).sqlType);
  CHECK(merged.arrayDimensions == 1 && merged.structured && merged.structured->names.front() == "id");
  CHECK(merged.structured->fields.front().family == TypeFamily::Floating);
  CHECK(dumpAST(*values).find("\"googleSqlValueTable\":{\"mode\":\"struct\"") != std::string::npos);
  CHECK(dumpModel(*values).find("\"rowType\":") != std::string::npos);
}
void cloudSqlFrontends() {
  const auto redshift = parseDialectProfile("redshift");
  const auto spanner = parseDialectProfile("spanner-postgresql");
  const auto snowflake = parseDialectProfile("snowflake");
  CHECK(redshift && redshift->dialect == Dialect::PostgreSQL && redshift->extension == SqlExtension::Redshift);
  CHECK(spanner && spanner->dialect == Dialect::PostgreSQL && spanner->extension == SqlExtension::SpannerPostgres);
  CHECK(snowflake && snowflake->dialect == Dialect::Snowflake);

  LanguageOptions options;
  options.extension = redshift->extension;
  const auto layout = compile(redshift->dialect,
      "CREATE TABLE orders (Order_Id BIGINT, \"Account\" BIGINT) BACKUP NO "
      "DISTSTYLE KEY DISTKEY (\"Account\") INTERLEAVED SORTKEY (Order_Id) ENCODE AUTO;", options);
  success(*layout);
  const auto &redshiftDdl = layout->model.at(0).ddl;
  CHECK(redshiftDdl && redshiftDdl->redshiftLayout);
  const auto &keys = *redshiftDdl->redshiftLayout;
  CHECK(keys.distribution == RedshiftDistribution::Key && keys.distributionKey == "account");
  CHECK(keys.sortStyle == RedshiftSortStyle::Interleaved && keys.sortKeys == std::vector<std::string>{"order_id"});
  CHECK(keys.backup == false && keys.automaticEncoding);
  CHECK(layout->source.slice(keys.origin) == "BACKUP NO DISTSTYLE KEY DISTKEY (\"Account\") INTERLEAVED SORTKEY (Order_Id) ENCODE AUTO");
  CHECK(dumpAST(*layout).find("\"sortStyle\":\"INTERLEAVED\"") != std::string::npos);
  CHECK(dumpModel(*layout).find("\"sortStyle\":\"INTERLEAVED\"") != std::string::npos);

  options.extension = spanner->extension;
  const auto interleaved = compile(spanner->dialect,
      "CREATE TABLE child (id BIGINT PRIMARY KEY) INTERLEAVE IN PARENT public.parent ON DELETE CASCADE;", options);
  success(*interleaved);
  const auto &parent = interleaved->model.at(0).ddl->spannerInterleave;
  CHECK(parent && parent->enforceParent && parent->onDelete == ReferenceAction::Cascade);
  CHECK((parent->parent == std::vector<std::string>{"public", "parent"}));
  CHECK(dumpModel(*interleaved).find("\"spannerInterleave\"") != std::string::npos);

  const auto retention = compile(spanner->dialect,
      "CREATE TABLE messages (id BIGINT PRIMARY KEY, expires TIMESTAMPTZ) "
      "TTL INTERVAL '0.049 year 24:00:00' ON expires; "
      "ALTER TABLE messages ALTER TTL INTERVAL 'P2D' ON expires; "
      "DROP TABLE messages;", options);
  success(*retention);
  const auto &policy = *retention->model.front().ddl->spannerTtl;
  CHECK(policy.action == SpannerTtlAction::Create && policy.column == "expires");
  CHECK(policy.days == 31);
  CHECK(retention->source.slice(policy.intervalOrigin) == "'0.049 year 24:00:00'");
  CHECK(retention->model.at(1).ddl->spannerTtl->action == SpannerTtlAction::Alter);
  CHECK(retention->model.at(1).ddl->spannerTtl->days == 2);
  const auto indexOnChild = compile(spanner->dialect,
      "CREATE INDEX indexed ON app.child(id) INTERLEAVE IN app.parent WHERE id IS NOT NULL;", options);
  success(*indexOnChild);
  const auto &indexPlacement = *indexOnChild->model.front().ddl->spannerIndexInterleave;
  CHECK(indexPlacement.parent == (std::vector<std::string>{"app", "parent"}));
  CHECK(dumpModel(*indexOnChild).find("\"spannerIndexInterleave\":") != std::string::npos);

  options.extension = SqlExtension::Redshift;
  const auto document = compile(Dialect::PostgreSQL,
      "WITH documents AS (SELECT JSON_PARSE('{\"items\":[]}') AS payload) "
      "SELECT d.payload.items, d.payload.items[0].name, JSON_SERIALIZE(d.payload) FROM documents d;", options);
  success(*document);
  const auto &field = projection(*document);
  CHECK(field.binding && field.redshiftSuperColumnParts == 2);
  CHECK(field.name == (std::vector<std::string>{"d", "payload", "items"}));
  CHECK(document->model.types.get(field.sqlType).flavor == "redshift-super");
  CHECK(document->model.types.get(field.sqlType).nullability == Nullability::Nullable);
  CHECK(document->model.types.get(projection(*document, 1).sqlType).flavor == "redshift-super");
  CHECK(document->model.types.get(projection(*document, 2).sqlType).nullability == Nullability::NotNull);
  CHECK(dumpModel(*document).find("\"redshiftSuperColumnParts\":2") != std::string::npos);

  const auto path = compile(snowflake->dialect,
      "SELECT e.payload:Metrics.\"daily total\"[0] AS Amount, $$a;\\d+$$ AS message, "
      "CAST(1 AS NUMBER(18,2)) AS n FROM events AS e;");
  success(*path);
  const auto &query = path->model.at(0);
  const auto &index = projection(*path);
  CHECK(index.kind == ExprKind::Subscript && index.value == "[]");
  const auto &secondKey = query.expressions.at(index.operands.front());
  const auto &firstKey = query.expressions.at(secondKey.operands.front());
  CHECK(secondKey.value == "." && query.expressions.at(secondKey.operands.back()).value == "daily total");
  CHECK(firstKey.value == ":" && query.expressions.at(firstKey.operands.back()).value == "Metrics");
  CHECK((query.expressions.at(firstKey.operands.front()).name == std::vector<std::string>{"E", "PAYLOAD"}));
  CHECK(path->model.types.get(index.sqlType).opaqueName == std::vector<std::string>{"VARIANT"});
  CHECK(projection(*path, 1).value == "a;\\d+");
  const auto &number = path->model.types.get(projection(*path, 2).sqlType);
  CHECK(number.family == TypeFamily::Decimal && number.precision == 18 && number.scale == 2);

  const auto semiStructured = compile(snowflake->dialect,
      "SELECT TRY_PARSE_JSON('{}'), ARRAY_CONSTRUCT(1, NULL), OBJECT_CONSTRUCT('a', 1), "
      "GET_PATH(OBJECT_CONSTRUCT('a', 1), 'a'), TO_JSON(TO_VARIANT(1)), IS_OBJECT(PARSE_JSON('{}'));");
  success(*semiStructured);
  const std::vector<std::string> containers{"VARIANT", "ARRAY", "OBJECT", "VARIANT"};
  for (std::size_t i = 0; i < containers.size(); ++i) {
    const auto &type = semiStructured->model.types.get(projection(*semiStructured, i).sqlType);
    CHECK(type.flavor == "snowflake-semi-structured");
    CHECK(type.opaqueName == std::vector<std::string>{containers[i]});
  }
  CHECK(semiStructured->model.types.get(projection(*semiStructured, 4).sqlType).family == TypeFamily::VarCharacter);
  CHECK(semiStructured->model.types.get(projection(*semiStructured, 5).sqlType).family == TypeFamily::Boolean);
}
void snowflakeTimeTravelModel() {
  constexpr auto dialect = Dialect::Snowflake;
  const std::string sql = "CREATE TABLE events (id INT, cost NUMBER(10,2)); "
      "CREATE TABLE report CLONE events COPY GRANTS; "
      "SELECT r.cost FROM report BEFORE(OFFSET => -120) AS r;";
  const auto compiled = compile(dialect, sql);
  success(*compiled);
  const auto &clone = *compiled->model.at(1).ddl->snowflakeClone;
  CHECK(clone.source == std::vector<std::string>{"EVENTS"} && clone.copyGrants);
  CHECK(compiled->source.slice(clone.origin) == "CLONE events COPY GRANTS");
  const auto &query = compiled->model.at(2);
  const auto &point = *query.tables.front().snowflakeTimeTravel;
  CHECK(point.kind == SnowflakeSnapshotKind::Offset && point.before);
  CHECK(query.expressions.at(point.value).kind == ExprKind::Unary);
  CHECK(compiled->source.slice(point.origin) == "BEFORE(OFFSET => -120)");
  CHECK(query.expressions.at(query.projections.front().expression).binding.has_value());
  CHECK(dumpAST(*compiled).find("\"snowflakeClone\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"snowflakeTimeTravel\":{\"kind\":\"offset\"") != std::string::npos);
  CHECK(!generateSql(compiled->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compile(dialect, formatted.sql));
  const auto outline = outlineSql(dialect, sql);
  CHECK(outline.roots.size() == 3);
}

void lakehouseSqlFrontends() {
  const auto impala = compile(Dialect::Impala,
      "CREATE TABLE events (id BIGINT) PARTITIONED BY (`Year_Id` SMALLINT) "
      "SORT BY (id) STORED AS PARQUET LOCATION 'file:///warehouse/events';");
  success(*impala);
  const auto &impalaDdl = impala->model.at(0).ddl;
  CHECK(impalaDdl && impalaDdl->lakehouseLayout);
  const auto &files = *impalaDdl->lakehouseLayout;
  CHECK(files.fileFormat == "PARQUET" && files.location == "file:///warehouse/events");
  CHECK(impalaDdl->definitions.size() == 2 && impalaDdl->definitions.back().name == "year_id");
  CHECK(files.partitions.front().column == "year_id" && files.localSort == std::vector<std::string>{"id"});

  const auto dremio = compile(Dialect::Dremio,
      "CREATE TABLE trips (id BIGINT, started TIMESTAMP) PARTITION BY (DAY(started), BUCKET(16,id)) LOCALSORT BY (id);");
  success(*dremio);
  const auto &iceberg = *dremio->model.at(0).ddl->lakehouseLayout;
  CHECK(iceberg.partitions.size() == 2);
  CHECK(iceberg.partitions[0].transform == LakehouseTransform::Day);
  CHECK(iceberg.partitions[1].transform == LakehouseTransform::Bucket && iceberg.partitions[1].size == 16);
  CHECK(dremio->source.slice(iceberg.partitions[1].origin) == "BUCKET(16,id)");
  CHECK(dumpAST(*dremio).find("\"transform\":\"BUCKET\"") != std::string::npos);
  CHECK(dumpModel(*dremio).find("\"transform\":\"BUCKET\"") != std::string::npos);

  const auto databend = compile(Dialect::Databend,
      "CREATE TABLE events (id UINT64, ts TIMESTAMP) ENGINE = FUSE CLUSTER BY (to_date(ts),id);");
  success(*databend);
  const auto &table = databend->model.at(0);
  CHECK(table.ddl && table.ddl->lakehouseLayout && table.ddl->engine == "FUSE");
  CHECK(table.ddl->lakehouseLayout->clusteringMethod == LakehouseClustering::Linear);
  const auto &cluster = table.ddl->lakehouseLayout->clustering;
  CHECK(cluster.size() == 2 && table.expressions.at(cluster.back()).binding);
  CHECK(table.expressions.at(cluster.front()).kind == ExprKind::Call);

  const auto literal = compile(Dialect::Databend, "SELECT 3::UINT64, $$a;b$$, 'a\\qb', 'a\\tb';");
  success(*literal);
  const auto &unsignedNumber = literal->model.types.get(projection(*literal).sqlType);
  CHECK(unsignedNumber.family == TypeFamily::Integer && unsignedNumber.bits == 64 && unsignedNumber.unsignedInteger == true);
  CHECK(projection(*literal, 1).value == "a;b");
  CHECK(projection(*literal, 2).value == "a\\qb");
  CHECK(projection(*literal, 3).value == "a\tb");
}
void enterpriseSqlFrontends() {
  const auto hana = compile(Dialect::SapHana,
      "UPSERT app.events PARTITION (2) (id) VALUES (?) WITH PRIMARY KEY;");
  success(*hana);
  const auto &upsert = hana->model.at(0);
  CHECK(upsert.nativeUpsert && upsert.nativeUpsert->mode == NativeUpsertMode::HanaPrimaryKey);
  CHECK(upsert.nativeUpsert->partition == 2 && !upsert.replaceExisting);
  CHECK(hana->source.slice(upsert.nativeUpsert->origin) ==
        "UPSERT app.events PARTITION (2) (id) VALUES (?) WITH PRIMARY KEY");
  CHECK(dumpAST(*hana).find("hana-primary-key") != std::string::npos);
  CHECK(dumpModel(*hana).find("hana-primary-key") != std::string::npos);

  const auto hanaType = compile(Dialect::SapHana, "SELECT CAST('2025-01-01 00:00:00' AS SECONDDATE) FROM DUMMY;");
  success(*hanaType);
  const auto &secondDate = hanaType->model.types.get(projection(*hanaType).sqlType);
  CHECK(secondDate.family == TypeFamily::Timestamp && secondDate.precision == 0);

  const auto phoenix = compile(Dialect::Phoenix,
      "CREATE TABLE events (id UNSIGNED_LONG PRIMARY KEY) SALT_BUCKETS=0, IMMUTABLE_ROWS=false SPLIT ON (10, ?);");
  success(*phoenix);
  const auto &table = phoenix->model.at(0);
  CHECK(table.ddl && table.ddl->phoenixLayout);
  const auto &layout = *table.ddl->phoenixLayout;
  CHECK(layout.saltBuckets == 0 && layout.immutableRows == false && layout.splitPoints.size() == 2);
  CHECK(table.expressions.at(layout.splitPoints.back()).kind == ExprKind::Parameter);
  CHECK(dumpModel(*phoenix).find("\"saltBuckets\":0") != std::string::npos);
  CHECK(dumpAST(*phoenix).find("\"immutableRows\":false") != std::string::npos);

  const auto kylin = compile(Dialect::Kylin, "SELECT 1 AS amount OFFSET 2 ROWS FETCH FIRST 3 ROWS ONLY;");
  success(*kylin);
  const auto &query = kylin->model.at(0);
  CHECK(query.limitSyntax == LimitSyntax::Fetch && query.projections.front().alias == "AMOUNT");
  CHECK(query.expressions.at(query.limit).value == "3" && query.expressions.at(query.offset).value == "2");
}
void mppAndInformixFrontends() {
  const auto informix = compile(Dialect::Informix,
      "CREATE TEMP TABLE events (id SERIAL8) WITH NO LOG; SELECT SKIP 1 FIRST ? id FROM events;");
  success(*informix);
  CHECK(informix->source.slice(*informix->model.at(0).ddl->informixNoLog) == "WITH NO LOG");
  const auto &paged = informix->model.at(1);
  CHECK(paged.limitSyntax == LimitSyntax::InformixProjection);
  CHECK(paged.expressions.at(paged.limit).kind == ExprKind::Parameter);
  CHECK(paged.expressions.at(paged.offset).value == "1");

  const auto vertica = compile(Dialect::Vertica,
      "SELECT item, total FROM events LIMIT 2 OVER (PARTITION BY kind ORDER BY total DESC NULLS LAST);");
  success(*vertica);
  const auto &grouped = *vertica->model.at(0).limitBy;
  CHECK(grouped.keys.size() == 1 && grouped.order.size() == 1 && grouped.order.front().descending);
  CHECK(grouped.order.front().nulls == "LAST" && vertica->model.at(0).limit == 0);
  CHECK(vertica->model.at(0).expressions.at(grouped.order.front().expression).name == std::vector<std::string>{"total"});
  CHECK(dumpModel(*vertica).find("\"limitBy\":{") != std::string::npos);

  const auto teradata = compile(Dialect::Teradata,
      "CREATE SET TABLE events (id BIGINT PRIMARY KEY, shard BIGINT) UNIQUE PRIMARY INDEX pi_events(shard);");
  success(*teradata);
  const auto &ddl = *teradata->model.at(0).ddl;
  CHECK(ddl.teradataMultiset == false && ddl.mppLayout);
  CHECK(ddl.mppLayout->primaryIndex == TeradataPrimaryIndex::Unique);
  CHECK(ddl.mppLayout->primaryIndexName == "pi_events");
  CHECK(ddl.mppLayout->distributionColumns == std::vector<std::string>{"shard"});

  const auto exasol = compile(Dialect::Exasol,
      "CREATE TABLE events (shard INT, day_id DATE, DISTRIBUTE BY shard, PARTITION BY day_id);");
  success(*exasol);
  const auto &keys = *exasol->model.at(0).ddl->mppLayout;
  CHECK(keys.distributionColumns == std::vector<std::string>{"SHARD"});
  CHECK(keys.partitionColumns == std::vector<std::string>{"DAY_ID"});
}
void questDbTimeJoinModel() {
  const auto dialect = Dialect::QuestDb;
  const std::string sql =
      "CREATE TABLE trades (ts TIMESTAMP, sym SYMBOL, qty INT) TIMESTAMP(ts); "
      "CREATE TABLE quotes (ts TIMESTAMP_NS, sym SYMBOL, px DOUBLE); "
      "SELECT t.qty, q.px FROM trades t ASOF JOIN "
      "(SELECT * FROM quotes TIMESTAMP(ts)) q ON sym TOLERANCE 5s; "
      "SELECT t.qty, q.px FROM trades t LT JOIN "
      "(SELECT * FROM quotes TIMESTAMP(ts)) q ON q.sym = t.sym;";
  const auto verify = [&](const std::string &text) {
    const auto result = compile(dialect, text);
    success(*result);
    const auto &asofRelation = result->model.at(result->model.roots.at(2) - 1).relations.back();
    CHECK(asofRelation.questDbTimeJoin);
    const auto &asof = *asofRelation.questDbTimeJoin;
    CHECK(asof.kind == QuestDbTimeJoinKind::AsOf);
    CHECK(asof.sameNameKeys.size() == 1 && asof.sameNameKeys.front().name == "sym");
    CHECK(asof.boundKeys.size() == 1 && asof.boundKeys[0].first.table == 0 && asof.boundKeys[0].second.table == 1);
    CHECK(asof.tolerance && asof.tolerance->amount == 5 && asof.tolerance->unit == 's');
    CHECK(result->source.slice(asof.tolerance->origin) == "5s");
    const auto &ltRelation = result->model.at(result->model.roots.at(3) - 1).relations.back();
    CHECK(ltRelation.questDbTimeJoin);
    const auto &lt = *ltRelation.questDbTimeJoin;
    CHECK(lt.kind == QuestDbTimeJoinKind::LessThan && !lt.tolerance && lt.sameNameKeys.empty());
    CHECK(lt.boundKeys.size() == 1 && lt.boundKeys[0].first.table == 0 && lt.boundKeys[0].second.table == 1);
    CHECK(dumpAST(*result).find("\"questDbTimestampOverride\":") != std::string::npos);
    CHECK(dumpModel(*result).find("\"questDbTimeJoin\":") != std::string::npos);
  };
  verify(sql);
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  verify(formatted.sql);
}
void cnosDbInspectionModel() {
  constexpr auto dialect = Dialect::CnosDb;
  const std::string sql =
      "SHOW TABLES; SHOW DATABASES; SHOW QUERIES; "
      "DESC TABLE logging.sensors; DESCRIBE DATABASE logging;";
  const auto verify = [](const Compilation &compiled) {
    success(compiled);
    const auto &roots = compiled.model.roots;
    const auto statement = [&](size_t index) -> const ModelStatement & {
      return compiled.model.at(roots.at(index) - 1);
    };
    const auto output = [&](size_t index) -> const std::vector<ColumnDefinition> & {
      return statement(index).tables.front().definition->columns;
    };
    CHECK(roots.size() == 5);
    CHECK(output(0).size() == 1 && output(0)[0].name == "table_name");
    CHECK(output(1).size() == 1 && output(1)[0].name == "database_name");
    CHECK(output(2).size() == 8 && output(2)[0].name == "query_id" && output(2)[7].name == "duration");
    CHECK(statement(2).inspection->kind == InspectionKind::CnosDbQueries);
    CHECK(statement(3).inspection->object == InspectionObject::Table);
    CHECK(statement(3).inspection->target == (std::vector<std::string>{"logging", "sensors"}));
    CHECK(output(3).size() == 4 && output(3)[3].name == "compression_codec");
    CHECK(statement(4).inspection->object == InspectionObject::Database);
    CHECK(output(4).size() == 11 && output(4)[0].name == "ttl" && output(4)[10].name == "max_cache_readers");
  };
  verify(*compile(dialect, sql));
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  verify(*compile(dialect, formatted.sql));
}
void cnosDbDatabaseAndSchemaModel() {
  constexpr auto dialect = Dialect::CnosDb;
  const std::string sql =
      "CREATE DATABASE recordings WITH TTL '1h30m25us' SHARD 2 PRECISION 'ms' WAL_SYNC 'true'; "
      "ALTER DATABASE recordings SET VNODE_DURATION '7d'; "
      "CREATE TABLE recordings.readings (speed DOUBLE, TAGS(device)); "
      "ALTER TABLE recordings.readings ADD FIELD battery BIGINT CODEC(DELTA); "
      "ALTER TABLE recordings.readings RENAME COLUMN device TO unit_name; "
      "ALTER TABLE recordings.readings ALTER speed SET CODEC(QUANTILE); "
      "SELECT time, unit_name, battery FROM recordings.readings;";
  const auto verify = [&](const std::string &text) {
    const auto compiled = compile(dialect, text);
    success(*compiled);
    const auto &root = compiled->model.roots;
    const auto &options = compiled->model.at(root.at(0) - 1).ddl->cnosDbDatabaseOptions;
    CHECK(options.size() == 4);
    const auto &ttl = std::get<CnosDbDuration>(options.front().value);
    CHECK(ttl.seconds == 5400 && ttl.nanoseconds == 25000 && !ttl.unlimited);
    CHECK(compiled->source.slice(options.front().valueOrigin) == "'1h30m25us'");
    CHECK(std::get<CnosDbPrecision>(options.at(2).value) == CnosDbPrecision::Millisecond);
    CHECK(std::get<bool>(options.back().value));
    const auto &codec = compiled->model.at(root.at(5) - 1).ddl->actions.front();
    CHECK(codec.kind == AlterKind::CnosDbSetCodec && codec.cnosDbCodec && codec.cnosDbCodec->name == "QUANTILE");
    const auto &select = compiled->model.at(root.back() - 1);
    const auto &definition = *select.tables.front().definition;
    CHECK(definition.database == "recordings" && definition.columns.size() == 4);
    CHECK(definition.columns[0].cnosDbRole == CnosDbColumnRole::Time);
    CHECK(definition.columns[1].cnosDbRole == CnosDbColumnRole::Tag && definition.columns[1].name == "unit_name");
    CHECK(definition.columns[3].cnosDbRole == CnosDbColumnRole::Field && definition.columns[3].name == "battery");
    const auto &timeType = compiled->model.types.get(select.expressions.at(select.projections.front().expression).sqlType);
    CHECK(timeType.family == TypeFamily::Timestamp && timeType.precision == 3);
    CHECK(dumpAST(*compiled).find("\"cnosDbDatabaseOptions\":") != std::string::npos);
  };
  verify(sql);
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  verify(formatted.sql);
}
void timeSeriesSqlFrontends() {
  const auto quest = compile(Dialect::QuestDb, "CREATE TABLE ticks (code SYMBOL, ts TIMESTAMP_NS, v DOUBLE) "
      "TIMESTAMP(ts) PARTITION BY DAY; SELECT ts, AVG(v) FROM ticks SAMPLE BY 5m FILL(0) ALIGN TO CALENDAR;");
  success(*quest);
  const auto &storage = *quest->model.at(0).ddl->questDbTable;
  CHECK(storage.partition == QuestDbPartition::Day && storage.timestamp == "ts");
  const auto &query = quest->model.at(1);
  const auto &sample = *query.questDbSample;
  CHECK(sample.amount == 5 && sample.unit == 'm' && sample.alignment == QuestDbSampleAlignment::Calendar);
  CHECK(sample.fill.size() == 1 && sample.fill.front().kind == QuestDbFillKind::Value);
  CHECK(query.expressions.at(sample.fill.front().value).value == "0");
  const auto previous = compile(Dialect::QuestDb, "CREATE TABLE ticks (ts TIMESTAMP, v DOUBLE) TIMESTAMP(ts); "
      "SELECT ts, MAX(v) AS maximum, MIN(v) AS minimum FROM ticks SAMPLE BY 1h FILL(PREV(minimum), 0);");
  success(*previous);
  const auto &previousQuery = previous->model.at(previous->model.roots.back() - 1);
  const auto &fill = previousQuery.questDbSample->fill.front();
  CHECK(fill.kind == QuestDbFillKind::Previous && fill.value);
  CHECK(previousQuery.expressions.at(fill.value).name == std::vector<std::string>{"minimum"});
  CHECK(previous->source.slice(fill.origin) == "PREV(minimum)");
  CHECK(quest->source.slice(sample.origin) == "SAMPLE BY 5m FILL(0) ALIGN TO CALENDAR");
  CHECK(dumpAST(*quest).find("\"questDbSample\":") != std::string::npos);

  const auto influx = compile(Dialect::InfluxDb3,
      "SELECT selector_last(CAST(4 AS BIGINT), TIMESTAMP '2026-01-01 00:00:00')['value'], $measure;");
  success(*influx);
  const auto &selected = projection(*influx);
  CHECK(selected.kind == ExprKind::Subscript);
  const auto &valueType = influx->model.types.get(selected.sqlType);
  CHECK(valueType.family == TypeFamily::Integer && valueType.bits == 64);
  const auto &row = influx->model.at(0).expressions.at(selected.operands.front());
  const auto &rowType = influx->model.types.get(row.sqlType);
  CHECK((rowType.structured && rowType.structured->names == std::vector<std::string>{"time", "value"}));
  CHECK(projection(*influx, 1).kind == ExprKind::Parameter && projection(*influx, 1).value == "$measure");

  const auto cnos = compile(Dialect::CnosDb,
      "CREATE TABLE sensors (count_id BIGINT UNSIGNED CODEC(DELTA), TAGS(station)); "
      "SELECT time, station, count_id FROM sensors;");
  success(*cnos);
  const auto &ddl = *cnos->model.at(0).ddl;
  CHECK(ddl.cnosDbTags == std::vector<std::string>{"station"});
  CHECK(ddl.definitions.size() == 3 && ddl.definitions.front().name == "time");
  CHECK(ddl.definitions.back().cnosDbCodec && ddl.definitions.back().cnosDbCodec->name == "DELTA");
  const auto &read = cnos->model.at(1);
  CHECK(cnos->model.types.get(read.expressions.at(read.projections.back().expression).sqlType).unsignedInteger == true);
  CHECK(dumpModel(*cnos).find("\"cnosDbTags\":[\"station\"]") != std::string::npos);
}
void telemetrySqlFrontends() {
  const auto tdengine = compile(Dialect::Tdengine,
      "CREATE STABLE s (ts TIMESTAMP, v FLOAT) TAGS (site VARCHAR(16)); "
      "CREATE TABLE s1 USING s (site) TAGS ('east'); "
      "SELECT _wstart, AVG(v) FROM s1 PARTITION BY site INTERVAL(1h,10m) SLIDING(30m);");
  success(*tdengine);
  const auto &stable = *tdengine->model.at(0).ddl;
  CHECK(stable.tdengineSuperTable && stable.tdengineTags.size() == 1);
  CHECK(stable.tdengineTags.front().name == "site");
  const auto &child = tdengine->model.at(1);
  CHECK(child.ddl->tdengineSubtable->columns == std::vector<std::string>{"site"});
  CHECK(child.expressions.at(child.ddl->tdengineSubtable->values.front()).value == "east");
  const auto &query = tdengine->model.at(2);
  const auto &window = *query.tdengineWindow;
  CHECK(window.interval->amount == 1 && window.interval->unit == 'h');
  CHECK(window.offset->amount == 10 && window.sliding->amount == 30);
  CHECK(query.expressions.at(window.keys.front()).binding);
  CHECK(tdengine->model.types.get(query.expressions.at(query.projections.front().expression).sqlType).family ==
        TypeFamily::Timestamp);
  CHECK(dumpModel(*tdengine).find("\"tdengineWindow\":") != std::string::npos);

  const auto iotdb = compile(Dialect::IoTDbTable,
      "CREATE TABLE sensors (site TAG, location ATTRIBUTE, reading INT32) WITH (TTL=3600); "
      "SELECT time, reading FROM sensors;");
  success(*iotdb);
  const auto &table = *iotdb->model.at(0).ddl;
  CHECK(table.iotDbTtl->milliseconds == 3600 && table.definitions.size() == 4);
  CHECK(table.definitions[0].iotDbRole == IoTDbColumnRole::Time && table.definitions[0].name == "time");
  CHECK(table.definitions[1].iotDbRole == IoTDbColumnRole::Tag && table.definitions[1].type.name.front() == "string");
  CHECK(table.definitions[2].iotDbRole == IoTDbColumnRole::Attribute);
  CHECK(table.definitions[3].iotDbRole == IoTDbColumnRole::Field);
  CHECK(dumpModel(*iotdb).find("\"milliseconds\":3600") != std::string::npos);
}
void streamingSqlFrontends() {
  const auto cloud = *parseDialectProfile("cloudberry");
  LanguageOptions options;
  options.extension = cloud.extension;
  const auto distribution = compile(cloud.dialect,
      "CREATE TABLE sales (id BIGINT) DISTRIBUTED BY (id pg_catalog.int8_ops); "
      "CREATE TABLE copied AS SELECT id FROM sales WITH NO DATA DISTRIBUTED RANDOMLY;", options);
  success(*distribution);
  const auto &hash = *distribution->model.at(0).ddl->mppLayout;
  CHECK(hash.placement == MppPlacement::Hash);
  CHECK(hash.distributionColumns == std::vector<std::string>{"id"});
  CHECK(hash.distributionOperatorClasses.front() == (std::vector<std::string>{"pg_catalog", "int8_ops"}));
  const auto &copy = *distribution->model.at(1).ddl;
  CHECK(copy.withNoData && copy.mppLayout->placement == MppPlacement::Random);

  options.extension = SqlExtension::RisingWave;
  const auto risingwave = compile(Dialect::PostgreSQL,
      "CREATE TABLE events (ts TIMESTAMP, v INTEGER, WATERMARK FOR ts AS ts - INTERVAL '5 seconds') APPEND ONLY; "
      "CREATE MATERIALIZED VIEW m AS SELECT SUM(v) AS total FROM events EMIT ON UPDATE;",
      options);
  success(*risingwave);
  const auto &table = risingwave->model.at(0);
  CHECK(table.ddl->risingWaveAppendOnly && table.ddl->risingWaveWatermark->column == "ts");
  const auto &watermark = table.expressions.at(table.ddl->risingWaveWatermark->expression);
  CHECK(table.expressions.at(watermark.operands.front()).binding);
  CHECK(risingwave->model.at(1).ddl->risingWaveEmit == RisingWaveEmit::OnUpdate);
  CHECK(dumpModel(*risingwave).find("\"risingWaveEmit\":\"ON UPDATE\"") != std::string::npos);

  options.extension = SqlExtension::Materialize;
  const auto materialize = compile(Dialect::PostgreSQL,
      "CREATE MATERIALIZED VIEW m (id) IN CLUSTER \"Compute\" WITH (ASSERT NOT NULL id) AS SELECT 7;",
      options);
  success(*materialize);
  const auto &view = *materialize->model.at(0).ddl->materializeView;
  CHECK(view.cluster == "Compute" && view.assertNotNull.front().name == "id");
}
void greenplumPhysicalTableModel() {
  const auto profile = *parseDialectProfile("greenplum");
  CHECK(profile.extension == SqlExtension::Greenplum);
  LanguageOptions options;
  options.extension = profile.extension;
  const auto model = compile(profile.dialect,
      "CREATE TABLE events (id BIGINT, note TEXT ENCODING (compresstype=zlib, compresslevel=3), "
      "CONSTRAINT not_checked FOREIGN KEY (id) REFERENCES existing(id)) "
      "USING ao_column WITH (blocksize=16384) DISTRIBUTED BY (id); "
      "CREATE TABLE copy_events (event_id) AS SELECT id, note FROM events DISTRIBUTED BY (event_id); "
      "SELECT event_id, note FROM copy_events;", options);
  success(*model);
  const auto &table = *model->model.front().ddl;
  CHECK(table.definitions.at(1).mppEncoding->compression == MppCompressionMethod::Zlib);
  CHECK(table.mppStorage->accessMethod == (std::vector<std::string>{"ao_column"}));
  CHECK(table.mppStorage->encoding->blockSize == 16384);
  CHECK(table.mppStorage->relOptions.size() == 1);
  CHECK(table.constraints.front().notEnforced);
  const auto &select = model->model.at(model->model.roots.back() - 1);
  CHECK(select.tables.front().definition->columns.at(1).name == "note");
  CHECK(dumpModel(*model).find("\"compressionLevel\":3") != std::string::npos);
  CHECK(!compile(Dialect::PostgreSQL, "CREATE TABLE t (id INT) DISTRIBUTED BY (id)")->ok());
}
void igniteSqlFrontends() {
  const auto legacy = compile(Dialect::Ignite2,
      "CREATE TABLE example (id INT, city INT, label VARCHAR, PRIMARY KEY (id, city)) "
      "WITH \"BACKUPS=1,AFFINITY_KEY=city,CACHE_NAME=MixedCase\"; "
      "SELECT TOP 2 COUNT(*) FROM example WHERE city = ?;");
  success(*legacy);
  const auto &legacyTable = *legacy->model.at(0).ddl;
  const auto &cache = legacyTable.igniteTable->cacheOptions;
  CHECK(legacyTable.name.front() == "EXAMPLE" && cache.size() == 3);
  CHECK(cache[1].name == "AFFINITY_KEY" && cache[2].value == "MixedCase");
  CHECK(legacy->model.at(1).limitSyntax == LimitSyntax::Top);
  const auto &select = legacy->model.at(1);
  const auto &where = select.expressions.at(select.where);
  CHECK(select.expressions.at(where.operands.back()).kind == ExprKind::Parameter);

  const auto modern = compile(Dialect::Ignite3,
      "CREATE TABLE data (id INT, tenant INT, PRIMARY KEY USING SORTED (id DESC, tenant ASC)) "
      "COLOCATE BY (tenant) ZONE \"Default\" STORAGE PROFILE 'default';");
  success(*modern);
  const auto &ddl = *modern->model.at(0).ddl;
  CHECK(ddl.igniteTable->colocation == std::vector<std::string>{"TENANT"});
  CHECK(ddl.igniteTable->zone == "Default" && ddl.igniteTable->storageProfile == "default");
  const auto &index = *ddl.constraints.front().ignitePrimaryKey;
  CHECK(index.method == IgnitePrimaryIndex::Sorted);
  CHECK(index.descending == (std::vector<std::optional<bool>>{true, false}));
  CHECK(dumpModel(*modern).find("\"ignitePrimaryKey\":{\"method\":\"SORTED\"") != std::string::npos);

  const auto zones = compile(Dialect::Ignite3, R"S(
      CREATE ZONE app."EventZone" (PARTITIONS 16, REPLICAS ALL, AUTO SCALE UP OFF)
      STORAGE PROFILES ['default', 'with, comma'];
      ALTER ZONE IF EXISTS app."EventZone" RENAME TO renamed;
      ALTER ZONE renamed SET DEFAULT;
      DROP ZONE IF EXISTS renamed;
  )S");
  success(*zones);
  const auto &createZone = *zones->model.at(0).ddl;
  CHECK(createZone.object == ObjectKind::IgniteZone);
  CHECK(createZone.name == (std::vector<std::string>{"APP", "EventZone"}));
  CHECK(createZone.igniteZone->storageProfiles.at(1).name == "with, comma");
  const auto &options = createZone.igniteZone->options;
  CHECK(options.front().kind == IgniteZoneParameter::Partitions);
  CHECK(std::get<std::int64_t>(options.front().value) == 16);
  CHECK(std::get<IgniteZoneKeywordValue>(options.at(1).value) == IgniteZoneKeywordValue::All);
  CHECK(std::get<IgniteZoneKeywordValue>(options.at(2).value) == IgniteZoneKeywordValue::Off);
  CHECK(zones->model.at(1).ddl->igniteZone->renameTo == "RENAMED");
  CHECK(zones->model.at(2).ddl->igniteZone->makeDefault);
  CHECK(zones->model.at(3).ddl->ifExists);
  CHECK(dumpModel(*zones).find("\"igniteZone\":") != std::string::npos);

  const auto legacyIndex = compile(Dialect::Ignite2,
      "CREATE INDEX ON app.events (origin DESC) PARALLEL 0 INLINE_SIZE 80;");
  success(*legacyIndex);
  const auto &built = *legacyIndex->model.front().ddl;
  CHECK(built.name.empty() && built.indexedTable == (std::vector<std::string>{"APP", "EVENTS"}));
  CHECK(built.igniteIndex->inlineSize == 80 && built.igniteIndex->parallel == 0);
  const auto distributed = compile(Dialect::Ignite3,
      "CREATE INDEX sorted ON app.events USING SORTED (origin DESC NULLS FIRST); "
      "CREATE INDEX hashed ON app.events USING HASH (tenant);");
  success(*distributed);
  CHECK(distributed->model.front().ddl->keys.front().descending);
  CHECK(distributed->model.front().ddl->keys.front().nulls == "FIRST");
  CHECK(distributed->model.at(1).ddl->igniteIndex->kind == IgniteSecondaryIndexKind::Hash);
}
void accessAndInterSystemsFrontends() {
  const auto access = compile(Dialect::Access,
      "CREATE TABLE [History] ([Id] COUNTER PRIMARY KEY, [Posted At] DATETIME, [Amount] CURRENCY); "
      "SELECT TOP 25 PERCENT [Amount] FROM [history] WHERE [Posted At] >= #2026-12-03# ORDER BY [Amount] DESC; "
      "SELECT DISTINCTROW [Amount] FROM [History];");
  success(*access);
  const auto &q = access->model.at(1);
  CHECK(q.limitUnit == RowLimitUnit::Percent && q.limitWithTies);
  const auto &numeric = access->model.types.get(q.expressions.at(q.projections.front().expression).sqlType);
  CHECK(numeric.family == TypeFamily::Decimal && numeric.scale == 4 && numeric.precision == 19);
  const auto &date = q.expressions.at(q.expressions.at(q.where).operands.back());
  CHECK(date.kind == ExprKind::TypedLiteral && date.value == "2026-12-03");
  CHECK(access->model.types.get(date.sqlType).family == TypeFamily::Timestamp);
  CHECK(access->model.at(2).accessDistinctRow);

  const auto iris = compile(Dialect::Iris,
      "CREATE TABLE SQLUser.Employees (Name VARCHAR(64), City VARCHAR(64)); "
      "SELECT %NOLOCK DISTINCT BY (City) Name FROM SQLUser.Employees WHERE Name %STARTSWITH 'Al';");
  success(*iris);
  const auto &read = iris->model.at(1);
  CHECK(read.irisNoLock && read.irisDistinctBy && read.distinctOn.size() == 1);
  CHECK(read.expressions.at(read.distinctOn.front()).binding);
  const auto &predicate = read.expressions.at(read.where);
  CHECK(predicate.value == "%STARTSWITH" && iris->model.types.get(predicate.sqlType).family == TypeFamily::Boolean);
  CHECK(dumpModel(*iris).find("\"irisNoLock\":") != std::string::npos);
}
void embeddedJavaFrontends() {
  const auto hyper = compile(Dialect::HsqlDb,
      "CREATE CACHED TABLE store (id INT GENERATED BY DEFAULT AS IDENTITY (START WITH 2, INCREMENT BY 3, CYCLE), amount INT); "
      "CREATE TABLE copies (renamed, total) AS (SELECT id, amount FROM store) WITH DATA; "
      "SELECT LIMIT 2 5 total FROM copies ORDER BY renamed;");
  success(*hyper);
  const auto &store = *hyper->model.at(0).ddl;
  CHECK(store.hsqlTableStorage == HsqlTableStorage::Cached);
  CHECK(store.definitions.front().identityCycle == true);
  const auto &copy = *hyper->model.at(1).ddl;
  CHECK(!copy.withNoData && copy.columns == (std::vector<std::string>{"RENAMED", "TOTAL"}));
  const auto &slice = hyper->model.queries.at(hyper->model.roots.at(2) - 1);
  CHECK(slice.limitSyntax == LimitSyntax::HsqlPrefix);
  CHECK(slice.expressions.at(slice.limit).value == "5" && slice.expressions.at(slice.offset).value == "2");
  CHECK(slice.expressions.at(slice.projections.front().expression).binding);
  CHECK(dumpModel(*hyper).find("\"hsqlTableStorage\":\"CACHED\"") != std::string::npos);

  const auto derby = compile(Dialect::Derby,
      "CREATE TABLE source_table (id INT GENERATED ALWAYS AS IDENTITY (INCREMENT BY 2, NO CYCLE), "
      "payload VARCHAR(80) FOR BIT DATA); "
      "CREATE TABLE cloned (keyid, data) AS SELECT id, payload FROM source_table WITH NO DATA; "
      "SELECT data FROM cloned ORDER BY keyid FETCH FIRST ROW ONLY;");
  success(*derby);
  CHECK(derby->model.at(0).ddl->definitions.front().identityCycle == false);
  CHECK(derby->model.at(1).ddl->withNoData);
  const auto &read = derby->model.queries.at(derby->model.roots.at(2) - 1);
  const auto &binary = derby->model.types.get(read.expressions.at(read.projections.front().expression).sqlType);
  CHECK(binary.family == TypeFamily::VarBinary && binary.length == 80);
}
void domesticSqlFrontends() {
  LanguageOptions options;
  options.extension = SqlExtension::YashanDb;
  const auto yashan = compile(Dialect::Oracle,
      "CREATE TABLE telemetry (id INT, description VARCHAR2(32)) ORGANIZATION LSC "
      "ORDER BY (id, description) NULLS LAST DESC SCOL DISABLE COMPACT TRANSFORM; "
      "ALTER TABLE telemetry ENABLE COMPACT;", options);
  success(*yashan);
  const auto &storage = *yashan->model.at(0).ddl->yashanTable;
  CHECK(storage.organization == YashanTableOrganization::Lsc);
  CHECK(storage.sortColumns == (std::vector<std::string>{"ID", "DESCRIPTION"}));
  CHECK(storage.sortDescending == true && storage.sortNullsFirst == false && storage.sortScol);
  CHECK(storage.maintenance.size() == 2 && !storage.maintenance.front().enable);
  const auto &change = yashan->model.at(1).ddl->yashanTable->maintenance.front();
  CHECK(change.action == YashanMaintenance::Compact && change.enable);

  options.extension = SqlExtension::KwDb;
  const auto kw = compile(Dialect::PostgreSQL,
      "CREATE TS DATABASE telemetry RETENTIONS 50 d PARTITION INTERVAL 2 day; "
      "CREATE TABLE readings (ts TIMESTAMPTZ NOT NULL, value REAL) "
      "TAGS (device_id INTEGER NOT NULL, station VARCHAR(64)) PRIMARY TAGS (device_id) RETENTIONS 30d WITH HASH(256); "
      "SELECT station FROM readings WHERE device_id = $1;", options);
  success(*kw);
  const auto &database = *kw->model.at(0).ddl->kwDbTimeSeriesDatabase;
  CHECK(database.retention->amount == 50 && database.retention->unit == KwDbRetentionUnit::Day);
  CHECK(database.partitionInterval->amount == 2);
  const auto &table = *kw->model.at(1).ddl->kwDbTimeSeriesTable;
  CHECK(table.primaryTags == std::vector<std::string>{"device_id"});
  CHECK(table.tags.size() == 2 && table.retention->amount == 30 && table.hashSize == 256);
  CHECK(dumpModel(*kw).find("\"kwDbTimeSeriesTable\":") != std::string::npos);
  const auto &read = kw->model.at(2);
  CHECK(read.expressions.at(read.projections.front().expression).binding);
}
void shardSqlFrontends() {
  LanguageOptions options;
  options.extension = SqlExtension::TdSql;
  const auto tdsql = compile(Dialect::MySQL,
      "CREATE TABLE orders (tenant INT, order_id INT, PRIMARY KEY (tenant, order_id)) SHARDKEY=tenant; "
      "CREATE TABLE shared (id INT, value VARCHAR(20)) SHARDKEY=noshardkey_allset;", options);
  success(*tdsql);
  const auto &tenant = *tdsql->model.at(0).ddl->sharding;
  CHECK(tenant.placement == ShardPlacement::Hash && tenant.key == "tenant");
  CHECK(tdsql->model.at(1).ddl->sharding->placement == ShardPlacement::Broadcast);

  options.extension = SqlExtension::OpenTenBase;
  const auto open = compile(Dialect::PostgreSQL,
      "CREATE TABLE orders (tenant INT, order_id INT, PRIMARY KEY (tenant, order_id)) "
      "DISTRIBUTE BY SHARD (tenant) TO GROUP default_group;", options);
  success(*open);
  const auto &layout = *open->model.at(0).ddl->sharding;
  CHECK(layout.placement == ShardPlacement::Shard && layout.key == "tenant" && layout.group == "default_group");
  CHECK(open->model.sourceProfile().extension == SqlExtension::OpenTenBase);

  options.extension = SqlExtension::PolarDbX;
  const auto polar = compile(Dialect::MySQL,
      "CREATE TABLE orders (tenant INT, order_id INT, created DATE) "
      "DBPARTITION BY RANGE_HASH(tenant, order_id, 4) TBPARTITION BY MM(created) TBPARTITIONS 12 "
      "LOCALITY='dn=fixture';", options);
  success(*polar);
  const auto &drds = *polar->model.at(0).ddl->drdsLayout;
  CHECK(drds.database->algorithm == "RANGE_HASH" && drds.database->argument == 4);
  CHECK(drds.database->columns == (std::vector<std::string>{"tenant", "order_id"}));
  CHECK(drds.table->algorithm == "MM" && drds.tablePartitions == 12);
  CHECK(drds.locality == "dn=fixture");
  CHECK(dumpModel(*polar).find("\"drdsLayout\":") != std::string::npos);
  const auto autoPartition = compile(Dialect::MySQL,
      "CREATE DATABASE app PARTITION_MODE='partitioning' DEFAULT_SINGLE='off'; "
      "CREATE PARTITION TABLE app.orders (id INT PRIMARY KEY, created DATE, detail VARCHAR(24), "
      "UNIQUE GLOBAL KEY g_created(created) COVERING(detail) "
      "PARTITION BY RANGE(TO_DAYS(created)) "
      "(PARTITION historical VALUES LESS THAN (TO_DAYS('2026-01-01')), "
      "PARTITION current VALUES LESS THAN (MAXVALUE))) PARTITION BY KEY(id);", options);
  success(*autoPartition);
  const auto &database = *autoPartition->model.at(0).ddl->polarDbXDatabase;
  CHECK(database.mode == PolarDbXDatabaseMode::Auto && database.defaultSingle == false);
  const auto &table = autoPartition->model.at(1);
  CHECK(table.ddl->polarDbXPartitionPrefix);
  CHECK(table.ddl->partition->method == PartitionMethod::Key);
  const auto &secondary = table.ddl->tableIndexes.front();
  CHECK(secondary.unique && secondary.polarDbX->kind == PolarDbXIndexKind::Global);
  CHECK(secondary.polarDbX->coveringColumns == std::vector<std::string>{"detail"});
  const auto &indexPartition = *secondary.polarDbX->partition;
  CHECK(indexPartition.method == PartitionMethod::Range);
  const auto &partitionKey = table.expressions.at(indexPartition.keyExpression);
  CHECK(partitionKey.kind == ExprKind::Call);
  CHECK(table.expressions.at(partitionKey.operands.front()).binding);
  CHECK(table.expressions.at(indexPartition.definitions.front().values.front().front().expression).kind == ExprKind::Call);
  CHECK(indexPartition.definitions.back().values.front().front().maximum);
  CHECK(dumpModel(*autoPartition).find("\"polarDbXIndex\":") != std::string::npos);
}
void singleStoreSqlFrontend() {
  const auto profile = parseDialectProfile("singlestore");
  CHECK(profile && profile->dialect == Dialect::MySQL && profile->extension == SqlExtension::SingleStore);
  LanguageOptions options;
  options.extension = profile->extension;
  const auto result = compile(profile->dialect,
      "CREATE TABLE warehouse.events (tenant BIGINT, code BIGINT, logged DATETIME(6) SERIES TIMESTAMP, "
      "PRIMARY KEY(tenant, code), SHARD KEY `routing` (tenant) METADATA_ONLY, "
      "SORT KEY `lookup` (logged DESC, code ASC), COLUMN GROUP docs(*)) AUTOSTATS_SAMPLING=ON; "
      "CREATE ROWSTORE GLOBAL TEMPORARY TABLE scratch (id BIGINT PRIMARY KEY, SHARD KEY(id));", options);
  success(*result);
  const auto &ddl = *result->model.front().ddl;
  CHECK(ddl.definitions.at(2).singleStoreSeriesTimestamp);
  const auto &layout = *ddl.singleStoreLayout;
  CHECK(layout.shard->name == "routing" && layout.shard->metadataOnly);
  CHECK(layout.shard->columns == std::vector<std::string>{"tenant"});
  CHECK(layout.sort->descending == (std::vector<std::optional<bool>>{true, false}));
  CHECK(layout.columnGroupName == "docs" && layout.options.front().value == "ON");
  const auto &temporary = *result->model.at(1).ddl;
  CHECK(temporary.temporary && temporary.globalTemporary && temporary.singleStoreLayout->rowstore);
  CHECK(dumpModel(*result).find("\"singleStoreLayout\":") != std::string::npos);
}
void fireboltPhysicalTableModel() {
  LanguageOptions options;
  options.extension = SqlExtension::Firebolt;
  const auto result = compile(Dialect::PostgreSQL,
      "CREATE DIMENSION TABLE events (id BIGINT, ts TIMESTAMPNTZ, labels ARRAY(ARRAY(TEXT))) "
      "PRIMARY INDEX id PARTITION BY DATE_TRUNC('day', ts) WITH (index_granularity=256); "
      "ALTER TABLE events SET PRIMARY INDEX (ts,id); CREATE TABLE snapshot CLONE events;", options);
  success(*result);
  const auto &table = result->model.front();
  const auto &layout = *table.ddl->fireboltTable;
  CHECK(layout.kind == FireboltTableKind::Dimension);
  CHECK(layout.primaryIndex == std::vector<std::string>{"id"});
  CHECK(layout.primaryIndexAction == FireboltPrimaryIndexAction::Define);
  CHECK(table.expressions.at(layout.partitions.front()).name == std::vector<std::string>{"date_trunc"});
  CHECK(table.expressions.at(layout.options.front().expression).value == "256");
  CHECK(table.ddl->definitions.at(2).type.arrayDimensions == 2);
  const auto &alter = *result->model.at(1).ddl->fireboltTable;
  CHECK(alter.primaryIndexAction == FireboltPrimaryIndexAction::Replace);
  CHECK(alter.primaryIndex == (std::vector<std::string>{"ts", "id"}));
  CHECK(result->model.at(2).ddl->fireboltTable->clone);
  CHECK(result->model.at(2).ddl->likeTable == std::vector<std::string>{"events"});
  CHECK(dumpModel(*result).find("\"fireboltTable\":") != std::string::npos);
  success(*compile(Dialect::PostgreSQL, "SELECT 1 AS " + std::string(255, 'x'), options));
  CHECK(!compile(Dialect::PostgreSQL, "SELECT 1 AS " + std::string(256, 'x'), options)->ok());
}
void fireboltCoreCatalogModel() {
  const auto profile = *parseDialectProfile("firebolt-core");
  CHECK(profile.extension == SqlExtension::FireboltCore);
  LanguageOptions options;
  options.extension = profile.extension;
  const auto result = compile(profile.dialect,
      "CREATE TABLE parent (id BIGINT UNIQUE, note TEXT COMPRESSION zstd COMPRESSION_LEVEL 3); "
      "CREATE TABLE child (id BIGINT, FOREIGN KEY(id) REFERENCES parent(id) NOT ENFORCED); "
      "CREATE TABLE snapshot (item) AS SELECT id,note FROM parent; SELECT note FROM snapshot;", options);
  success(*result);
  const auto &parent = *result->model.front().ddl;
  CHECK(parent.definitions.at(1).fireboltCompression->codec == "ZSTD");
  CHECK(parent.definitions.at(1).fireboltCompression->level == 3);
  CHECK(parent.definitions.front().constraints.front().notEnforced);
  const auto &child = *result->model.at(result->model.roots.at(1) - 1).ddl;
  CHECK(child.constraints.front().notEnforced && child.constraints.front().referencedColumns.size() == 1);
  const auto &select = result->model.at(result->model.roots.back() - 1);
  CHECK(select.tables.front().definition->columns.at(1).name == "note");
  CHECK(dumpModel(*result).find("\"fireboltCompression\":") != std::string::npos);
}
void fabricWarehouseStorageModel() {
  constexpr auto dialect = Dialect::SQLServer;
  const DialectProfile profile{dialect, SqlExtension::FabricWarehouse};
  CHECK(parseDialectProfile("fabric-warehouse") == profile);
  CHECK(parseDialectProfile("microsoft-fabric-warehouse") == profile);
  CHECK(analysisOnlyProfile(profile));
  LanguageOptions options;
  options.extension = profile.extension;
  const auto create = compile(dialect,
      "CREATE TABLE dbo.Events (Id BIGINT IDENTITY, EventTime DATETIME2(4), "
      "Label VARCHAR(64)) WITH (CLUSTER BY (EventTime, Label));", options);
  if (!create->ok()) throw std::runtime_error(create->diagnostics.front().message);
  CHECK(create->statements.front().ddl->fabricWarehouseTable->clusteringColumns.size() == 2);
  const auto &ddl = *create->model.front().ddl;
  CHECK(ddl.fabricWarehouseTable->storage == FabricWarehouseTableStorage::Warehouse);
  CHECK(ddl.fabricWarehouseTable->clusteringColumns == (std::vector<std::string>{"EventTime", "Label"}));
  CHECK(create->source.slice(ddl.fabricWarehouseTable->clusteringOrigins.front()) == "EventTime");
  CHECK(dumpModel(*create).find("\"fabricWarehouseTable\"") != std::string::npos);
  const auto sql = "CREATE TABLE dbo.Facts (Id INT NOT NULL, NextId INT); "
      "ALTER TABLE dbo.Facts ADD CONSTRAINT pk_facts PRIMARY KEY NONCLUSTERED (Id) NOT ENFORCED; "
      "SELECT id FROM dbo.Facts;";
  CHECK(!checkSqlScript(dialect, sql, options).ok());
  options.sqlServerCaseSensitiveIdentifiers = false;
  CHECK(checkSqlScript(dialect, sql, options).ok());
  CHECK(compile(dialect, "SELECT CAST('sample' AS NVARCHAR(20));", options)->ok());
  CHECK(!compile(dialect, "CREATE TABLE dbo.Facts AS SELECT CAST('sample' AS NVARCHAR(20)) AS sample;", options)->ok());
}
void fabricWarehouseQueryModel() {
  constexpr auto dialect = Dialect::SQLServer;
  LanguageOptions options;
  options.extension = SqlExtension::FabricWarehouse;
  const std::string source = "FROM (VALUES (1, 3), (2, 9)) AS input(id, score) "
      "SELECT id, ROW_NUMBER() OVER (ORDER BY score DESC) AS ranking "
      "QUALIFY ranking <= 2 ORDER BY ALL DESC OFFSET 0 ROWS;";
  const auto parsed = compile(dialect, source, options);
  if (!parsed->ok()) throw std::runtime_error(parsed->diagnostics.front().message);
  const auto &model = parsed->model.front();
  CHECK(model.fabricWarehouseFromFirst && parsed->source.slice(*model.fabricWarehouseFromFirst) == "FROM");
  CHECK(model.fabricWarehouseOrderAll && model.fabricWarehouseOrderAll->descending == true);
  CHECK(parsed->source.slice(model.fabricWarehouseOrderAll->origin) == "ORDER BY ALL DESC");
  CHECK(model.offset && model.orderBy.empty());
  CHECK(model.expressions.at(model.expressions.at(model.qualify).operands.front()).outputColumn == 1);
  CHECK(model.expressions.at(model.projections[1].expression).window.has_value());
  CHECK(!compile(dialect, source)->ok());
}
void edbCompatibilityModel() {
  constexpr auto dialect = Dialect::PostgreSQL;
  constexpr DialectProfile profile{dialect, SqlExtension::EdbAdvancedServer};
  CHECK(parseDialectProfile("epas") == profile);
  CHECK(analysisOnlyProfile(profile));
  LanguageOptions options;
  options.extension = profile.extension;
  const auto script = compile(dialect,
      "CREATE TABLE default_date (event_time DATE); "
      "BEGIN; SET LOCAL edb_redwood_date = on; "
      "SAVEPOINT s; SET LOCAL edb_redwood_date = off; ROLLBACK TO s; "
      "CREATE TABLE scoped_date (event_time DATE); "
      "SELECT event_time FROM scoped_date; COMMIT; "
      "CREATE TABLE after_tx (event_time DATE); "
      "SELECT event_time FROM after_tx; "
      "SELECT CAST('2026-12-06 08:00:00' AS DATE), GREATEST(1,NULL), "
      "'prefix' || NULL; "
      "SET edb_redwood_strings = on; SET edb_redwood_greatest_least = off; "
      "SELECT SYSDATE, GREATEST(1,NULL), 'prefix' || NULL; "
      "RESET ALL; SELECT SYSDATE, GREATEST(1,NULL);", options);
  success(*script);
  std::vector<const ModelStatement *> queries;
  for (const auto root : script->model.roots) {
    const auto &statement = script->model.at(root - 1);
    if (statement.kind == StatementKind::Select) queries.push_back(&statement);
  }
  CHECK(queries.size() == 5);
  const auto type = [&](std::size_t query, std::size_t column) {
    const auto &select = *queries.at(query);
    return script->model.types.get(select.expressions.at(select.projections.at(column).expression).sqlType);
  };
  CHECK(type(0, 0).family == TypeFamily::Timestamp && type(0, 0).precision == 0);
  CHECK(type(1, 0).family == TypeFamily::Date);
  CHECK(type(2, 0).family == TypeFamily::Timestamp && type(2, 0).precision == 0);
  CHECK(type(2, 1).nullability == Nullability::Nullable);
  CHECK(type(2, 2).nullability == Nullability::Nullable);
  CHECK(type(3, 0).family == TypeFamily::Timestamp && type(3, 0).precision == 0);
  CHECK(type(3, 1).nullability == Nullability::NotNull);
  CHECK(type(3, 2).nullability == Nullability::NotNull);
  CHECK(type(4, 1).nullability == Nullability::Nullable);

  const auto large = compile(dialect, "CREATE TABLE payloads (raw_data LONG RAW);", options);
  success(*large);
  CHECK(large->source.slice(large->model.front().ddl->definitions.front().type.origin) == "LONG RAW");
  const auto decode = compile(dialect, "SELECT decode('41','hex'), decode(1,1,'A');", options);
  success(*decode);
  CHECK(decode->model.types.get(projection(*decode).sqlType).family == TypeFamily::Bytes);
}
void edbLexicalRoutineModel() {
  LanguageOptions options;
  options.extension = SqlExtension::EdbAdvancedServer;
  constexpr auto dialect = Dialect::PostgreSQL;
  const auto power = compile(dialect, "SELECT 2 + 3 ** 4 ^ 2 * 5;", options);
  success(*power);
  const auto &root = projection(*power);
  const auto &expressions = power->model.front().expressions;
  CHECK(root.value == "+");
  const auto &product = expressions.at(root.operands[1]);
  CHECK(product.value == "*");
  const auto &outerPower = expressions.at(product.operands[0]);
  CHECK(outerPower.value == "^");
  const auto &innerPower = expressions.at(outerPower.operands[0]);
  CHECK(innerPower.value == "**" && power->source.slice(innerPower.origin) == "3 ** 4");
  CHECK(!compile(dialect, "SELECT 3 ** 4;")->ok());

  const std::string sql = "CREATE FUNCTION event_copy(Value# VARCHAR2) RETURN DATE LANGUAGE SQL "
      "RETURN CAST(Value# AS DATE);";
  const auto routine = compileRoutine(dialect, sql, options);
  if (!routine.ok()) throw std::runtime_error(routine.diagnostics.front().message);
  CHECK(routine.ast.postgresBody == PostgresRoutineBody::SqlReturn);
  const auto parameter = routine.ast.parameters.front();
  CHECK(routine.ast.symbols.at(parameter).name == "value#");
  const auto &body = routine.model.nodes.at(routine.ast.body).code;
  CHECK(body.roots.size() == 1);
  const auto &returnQuery = body.at(body.roots.front() - 1);
  const auto &cast = returnQuery.expressions.at(returnQuery.projections.front().expression);
  CHECK(returnQuery.expressions.at(cast.operands.front()).localSymbol == parameter);
  CHECK(body.types.get(cast.sqlType).precision == 0);
  const auto signature = routineSignature(routine.ast);
  CHECK(signature.sqlType->family == TypeFamily::Timestamp && signature.sqlType->timeZone == TimeZoneKind::Without);
  CHECK(!compileRoutine(dialect, sql).ok());

  const std::string autonomousSql =
      "BEGIN DECLARE PRAGMA AUTONOMOUS_TRANSACTION; "
      "BEGIN COMMIT; BEGIN ROLLBACK; END; END; COMMIT; END;";
  const auto autonomous = compileRoutine(dialect, autonomousSql, options);
  if (!autonomous.ok()) throw std::runtime_error(autonomous.diagnostics.front().message);
  std::vector<bool> transactionScopes;
  for (const auto &entry : autonomous.model.nodes)
    for (const auto &query : entry.code.queries)
      if (query.transaction) transactionScopes.push_back(query.context.edbAutonomous);
  CHECK(transactionScopes == (std::vector<bool>{true, true, false}));
  CHECK(dumpRoutineModel(autonomous).find("\"edbAutonomousPragma\"") != std::string::npos);
  const auto outline = outlineSql(dialect, autonomousSql, options);
  const auto includesPragma = [&](const auto &self, const auto &nodes) -> bool {
    return std::any_of(nodes.begin(), nodes.end(), [&](const auto &node) {
      return (node.label == "PRAGMA AUTONOMOUS_TRANSACTION" &&
              autonomousSql.substr(node.range.begin, node.range.end - node.range.begin) ==
                  "PRAGMA AUTONOMOUS_TRANSACTION;") || self(self, node.children);
    });
  };
  CHECK(includesPragma(includesPragma, outline.roots));
}
void edbSynonymAndDatabaseLinkModel() {
  constexpr auto dialect = Dialect::PostgreSQL;
  LanguageOptions options;
  options.extension = SqlExtension::EdbAdvancedServer;
  MemoryCatalog catalog;
  const auto parsed = compile(dialect,
      "CREATE TABLE accounting.invoices (id NUMBER(10), amount NUMERIC(12,2)); "
      "CREATE PUBLIC SYNONYM current_invoices FOR accounting.invoices; "
      "BEGIN; DROP PUBLIC SYNONYM current_invoices; ROLLBACK; "
      "SELECT i.amount FROM public.current_invoices i; "
      "CREATE PUBLIC DATABASE LINK \"Warehouse\" CONNECT TO reader IDENTIFIED BY 'private-value' "
      "USING postgres_fdw 'private-connection'; "
      "ALTER DATABASE LINK local_link OWNER TO SESSION_USER; "
      "SELECT r.external_amount FROM accounting.invoices@\"Warehouse\" r;", options, &catalog);
  success(*parsed);
  const auto at = [&](std::size_t statement) -> const ModelStatement & {
    return parsed->model.at(parsed->model.roots.at(statement) - 1);
  };
  CHECK(at(1).transactionEffect == TransactionEffect::TransactionalDdl);
  const auto &query = at(5);
  CHECK(query.tables.front().oracleSynonym == OracleSynonymResolution::Resolved);
  CHECK(query.tables.front().definition->name == "invoices");
  CHECK(query.expressions.at(query.projections.front().expression).binding->column == 1);
  CHECK(at(6).oracleDatabaseLink->name == "Warehouse");
  CHECK(at(6).oracleDatabaseLink->edbConnector == EdbDatabaseLinkConnector::PostgresFdw);
  CHECK(at(6).transactionEffect == TransactionEffect::TransactionalDdl);
  CHECK(at(7).oracleDatabaseLink->edbOwner->kind == EdbDatabaseLinkOwnerKind::SessionUser);
  const auto &remote = at(8).tables.front();
  CHECK(remote.oracleDatabaseLink && remote.oracleDatabaseLink->name == "Warehouse");
  CHECK(parsed->source.slice(remote.oracleDatabaseLink->origin) == "@\"Warehouse\"");
  CHECK(!remote.definition && !at(8).catalogChecked);
  for (const auto &dump : {dumpAST(*parsed), dumpModel(*parsed)}) {
    CHECK(dump.find("private-value") == std::string::npos);
    CHECK(dump.find("private-connection") == std::string::npos);
    CHECK(dump.find("\"edbConnector\":\"postgres_fdw\"") != std::string::npos);
  }
}
void edbHierarchicalQueryModel() {
  constexpr auto dialect = Dialect::PostgreSQL;
  LanguageOptions options;
  options.extension = SqlExtension::EdbAdvancedServer;
  MemoryCatalog catalog;
  const auto sql = "CREATE TABLE org.tree (id INTEGER NOT NULL, parent_id INTEGER, level VARCHAR(10)); "
      "SELECT t.id, LEVEL AS depth, PRIOR t.id AS parent, CONNECT_BY_ROOT t.id AS root, t.level "
      "FROM org.tree t START WITH t.parent_id IS NULL "
      "CONNECT BY NOCYCLE PRIOR t.id = t.parent_id AND LEVEL <= 8 ORDER SIBLINGS BY t.id DESC; "
      "SELECT level FROM org.tree;";
  const auto result = compile(dialect, sql, options, &catalog);
  success(*result);
  const auto &read = result->model.at(result->model.roots.at(1) - 1);
  const auto &tree = *read.hierarchy;
  CHECK(tree.noCycle && result->source.slice(tree.startWithRange) == "START WITH t.parent_id IS NULL");
  CHECK(result->source.slice(tree.orderSiblingsRange) == "ORDER SIBLINGS BY t.id DESC");
  CHECK(read.orderBy.size() == 1 && read.orderBy.front().descending);
  const auto &level = read.expressions.at(read.projections[1].expression);
  const auto &parent = read.expressions.at(read.projections[2].expression);
  const auto &root = read.expressions.at(read.projections[3].expression);
  CHECK(level.kind == ExprKind::HierarchyValue && level.value == "LEVEL");
  CHECK(result->model.types.get(level.sqlType).bits == 32);
  CHECK(parent.value == "PRIOR" && result->model.types.get(parent.sqlType).nullability == Nullability::Nullable);
  const auto &rootColumn = read.expressions.at(root.operands.front());
  CHECK(root.value == "CONNECT_BY_ROOT" && rootColumn.binding && rootColumn.binding->column == 0);
  const auto &ordinary = result->model.at(result->model.roots.at(2) - 1);
  const auto &ordinaryLevel = ordinary.expressions.at(ordinary.projections.front().expression);
  CHECK(ordinaryLevel.kind == ExprKind::Name && ordinaryLevel.binding && ordinaryLevel.binding->column == 2);
  CHECK(!compile(dialect, sql, {}, &catalog)->ok());
}
void h2CompatibilityModel() {
  constexpr auto dialect = Dialect::H2;
  constexpr DialectProfile oracle{dialect, SqlExtension::H2Oracle};
  constexpr DialectProfile strict{dialect, SqlExtension::H2Strict};
  CHECK(parseDialectProfile("h2-oracle") == oracle && parseDialectProfile("h2-strict") == strict);
  CHECK(analysisOnlyProfile(oracle) && analysisOnlyProfile(strict));
  LanguageOptions options;
  options.extension = oracle.extension;
  const auto result = compile(dialect,
      "CREATE TABLE item (d DATE, title VARCHAR2(20 BYTE), payload RAW(24), price NUMBER);"
      "SELECT d, title, payload, price FROM item;"
      "SELECT '', U&'\\+01F600', X'00 ff', 0x80000000, 0x8000000000000000, DATE '2026-06-05', "
      "'name'||NULL, SYSDATE, SYSTIMESTAMP(4), HEXTORAW('6162'), CAST('' AS CHAR(10)) FROM DUAL;"
      "CREATE SEQUENCE s AS SMALLINT; SELECT NEXT VALUE FOR PUBLIC.s, s.NEXTVAL;"
      "CREATE SEQUENCE ds; SELECT ds.NEXTVAL FROM DUAL;", options);
  success(*result);
  const auto query = [&](std::size_t i) -> const auto & {
    return result->model.at(result->model.roots.at(i) - 1);
  };
  const auto expr = [&](std::size_t i, std::size_t column) -> const auto & {
    return query(i).expressions.at(query(i).projections.at(column).expression);
  };
  const auto type = [&](std::size_t i, std::size_t column) -> const auto & {
    return result->model.types.get(expr(i, column).sqlType);
  };
  CHECK(type(1, 0).family == TypeFamily::Timestamp && type(1, 0).precision == 0);
  CHECK(type(1, 1).family == TypeFamily::VarCharacter && type(1, 1).length == 20 &&
        type(1, 1).lengthUnit == LengthUnit::Utf16CodeUnits);
  CHECK(type(1, 2).family == TypeFamily::VarBinary && type(1, 2).length == 24);
  CHECK(type(1, 3).family == TypeFamily::Floating && type(1, 3).precision == 40);
  CHECK(result->ast.expression(result->statements.at(2).projections.front().expression).kind == ExprKind::String);
  CHECK(expr(2, 0).kind == ExprKind::Null && type(2, 0).family == TypeFamily::Null);
  CHECK(result->source.slice(expr(2, 0).origin) == "''");
  CHECK(expr(2, 1).value == "😀" && type(2, 1).length == 2);
  CHECK(expr(2, 2).kind == ExprKind::BinaryLiteral && expr(2, 2).value == "00FF");
  CHECK(type(2, 3).family == TypeFamily::Integer && type(2, 3).bits == 64);
  CHECK(type(2, 4).family == TypeFamily::Numeric && type(2, 4).scale == 0);
  CHECK(type(2, 5).family == TypeFamily::Date);
  CHECK(type(2, 6).nullability == Nullability::NotNull && type(2, 6).length == 4);
  CHECK(type(2, 7).family == TypeFamily::Timestamp && type(2, 7).precision == 0 &&
        type(2, 7).timeZone == TimeZoneKind::Without);
  CHECK(type(2, 8).family == TypeFamily::Timestamp && type(2, 8).precision == 4 &&
        type(2, 8).timeZone == TimeZoneKind::With);
  CHECK(type(2, 9).family == TypeFamily::VarBinary && type(2, 9).length == 2);
  CHECK(type(2, 10).nullability == Nullability::Nullable);
  CHECK(query(2).tables.front().definition->columns.empty());
  CHECK(expr(4, 0).kind == ExprKind::SequenceValue && expr(4, 1).kind == ExprKind::SequenceValue);
  CHECK(type(4, 0).bits == 16 && type(4, 1).bits == 16);
  CHECK(type(6, 0).family == TypeFamily::Decimal && type(6, 0).precision == 19);
  const auto regular = compile(dialect, "SELECT '', CAST('2026-06-05' AS DATE), NULL IN ();");
  success(*regular);
  CHECK(projection(*regular).kind == ExprKind::String);
  CHECK(regular->model.types.get(projection(*regular, 1).sqlType).family == TypeFamily::Date);
  CHECK(regular->model.types.get(projection(*regular, 2).sqlType).nullability == Nullability::NotNull);

  const auto session = compile(dialect,
      "CREATE SCHEMA studio; BEGIN; SET SCHEMA studio; CREATE TABLE item(label VARCHAR2(20)); "
      "ROLLBACK; CREATE SEQUENCE ids AS SMALLINT; SELECT item.label, ids.NEXTVAL, CURRENT_SCHEMA FROM item;",
      options);
  success(*session);
  const auto selected = [&](std::size_t i) -> const auto & {
    return session->model.at(session->model.roots.at(i) - 1);
  };
  CHECK(selected(0).transactionEffect == TransactionEffect::ImplicitCommit);
  CHECK(selected(2).transactionEffect == TransactionEffect::NonTransactionalWithoutCommit);
  CHECK(selected(3).transactionEffect == TransactionEffect::ImplicitCommit);
  CHECK(selected(6).context.schema == "STUDIO");
  CHECK(selected(6).tables.front().definition->schema == "STUDIO");
  const auto &sequence = selected(6).expressions.at(selected(6).projections.at(1).expression);
  CHECK(sequence.kind == ExprKind::SequenceValue && session->model.types.get(sequence.sqlType).bits == 16);

  const auto columns = compile(dialect,
      "CREATE TABLE item(d VARCHAR(19)); ALTER TABLE item ALTER COLUMN d SET DATA TYPE DATE; "
      "ALTER TABLE item ALTER COLUMN d SET NOT NULL; SELECT d FROM item;", options);
  success(*columns);
  const auto &select = columns->model.at(columns->model.roots.back() - 1);
  const auto &date = columns->model.types.get(select.expressions.at(select.projections.front().expression).sqlType);
  CHECK(date.family == TypeFamily::Timestamp && date.precision == 0 && date.nullability == Nullability::NotNull);
  const auto typedTable = compile(dialect, "SELECT d FROM TABLE(d DATE=ARRAY['2026-06-05 12:00:00']);", options);
  success(*typedTable);
  const auto &typedDate = typedTable->model.types.get(projection(*typedTable).sqlType);
  CHECK(typedDate.family == TypeFamily::Timestamp && typedDate.precision == 0);
  const auto rowNumber = compile(dialect, "SELECT ROWNUM, ROWNUM() FROM SYSTEM_RANGE(1,3);", options);
  success(*rowNumber);
  CHECK(rowNumber->model.types.get(projection(*rowNumber).sqlType).bits == 64);
  CHECK(projection(*rowNumber).routineVolatility == FunctionVolatility::Volatile);
}
void mysqlNdbStorageModel() {
  constexpr auto dialect = Dialect::MySQL;
  constexpr DialectProfile profile{dialect, SqlExtension::MySqlNdb};
  CHECK(parseDialectProfile("mysql-ndb") == profile && parseDialectProfile("ndbcluster") == profile);
  CHECK(analysisOnlyProfile(profile));
  LanguageOptions options;
  options.extension = profile.extension;
  const std::string write = "CREATE TABLE customer_docs (id INT PRIMARY KEY, owner VARCHAR(20), "
      "payload BLOB COMMENT 'NDB_COLUMN=BLOB_INLINE_SIZE=240,MAX_BLOB_PART_SIZE', INDEX owner_key(owner(5))) "
      "ENGINE=NDB COMMENT='owner docs NDB_TABLE=READ_BACKUP=1,PARTITION_BALANCE=FOR_RP_BY_NODE' "
      "PARTITION BY KEY(id);";
  const auto parsed = compile(dialect, write, options);
  success(*parsed);
  const auto &syntax = *parsed->statements.front().ddl;
  const auto &query = parsed->model.front();
  const auto &ddl = *query.ddl;
  CHECK(syntax.mysqlNdbTable->readBackup == true && ddl.mysqlNdbTable->readBackup == true);
  CHECK(ddl.mysqlNdbTable->partitionBalance == MySqlNdbPartitionBalance::PrimaryByNode);
  CHECK(parsed->source.slice(ddl.mysqlNdbTable->origin) ==
        "'owner docs NDB_TABLE=READ_BACKUP=1,PARTITION_BALANCE=FOR_RP_BY_NODE'");
  const auto &blob = *ddl.definitions.at(2).mysqlNdbBlob;
  CHECK(blob.inlineBytes == 240 && blob.maximumPartSize == true);
  CHECK(parsed->source.slice(blob.origin) == "'NDB_COLUMN=BLOB_INLINE_SIZE=240,MAX_BLOB_PART_SIZE'");
  CHECK(syntax.tableIndexes.front().keys.front().prefixLength != 0);
  const auto &key = ddl.tableIndexes.front().keys.front();
  CHECK(!key.prefixLength && key.mysqlNdbIgnoredPrefix);
  CHECK(parsed->source.slice(query.expressions.at(key.mysqlNdbIgnoredPrefix).origin) == "5");
  CHECK(dumpModel(*parsed).find("\"mysqlNdbIgnoredPrefix\":") != std::string::npos);
  CHECK(dumpAST(*parsed).find("\"partitionBalance\":\"FOR_RP_BY_NODE\"") != std::string::npos);

  const auto hash = compile(dialect, "CREATE TABLE t(id INT PRIMARY KEY) ENGINE=NDB PARTITION BY HASH(id);", options);
  success(*hash);
  CHECK(hash->model.front().ddl->mysqlNdbTable->deprecatedPartitioning);
  const auto other = compile(dialect, "CREATE TABLE t(id INT PRIMARY KEY) ENGINE=InnoDB COMMENT='NDB_TABLE=UNKNOWN=1';", options);
  success(*other);
  CHECK(!other->model.front().ddl->mysqlNdbTable);
  CHECK(!compile(dialect, write)->model.front().ddl->mysqlNdbTable);

  const auto catalog = compile(dialect,
      "CREATE TABLE t(id INT PRIMARY KEY, name VARCHAR(20)) ENGINE=InnoDB;"
      "ALTER TABLE t ENGINE=NDB COMMENT='NDB_TABLE=READ_BACKUP=1';"
      "ALTER TABLE t ADD COLUMN payload BLOB COMMENT 'NDB_COLUMN=BLOB_INLINE_SIZE=15';"
      "ALTER TABLE t ADD KEY alter_key(name(6));"
      "CREATE INDEX ndb_key ON t(name(7));"
      "CREATE TABLE copy_t LIKE t; SELECT name FROM copy_t;"
      "ALTER TABLE t ENGINE=InnoDB; CREATE UNIQUE INDEX native_key ON t(name(8));", options);
  success(*catalog);
  const auto compiled = [&](std::size_t i) -> const auto & {
    return catalog->model.at(catalog->model.roots.at(i) - 1);
  };
  CHECK(catalog->statements.at(1).ddl->mysqlNdbTable->readBackup == true);
  CHECK(compiled(2).ddl->actions.front().column->mysqlNdbBlob->inlineBytes == 15);
  const auto &alterKey = compiled(3).ddl->actions.front().index->keys.front();
  CHECK(!alterKey.prefixLength && alterKey.mysqlNdbIgnoredPrefix);
  const auto &ndbKey = compiled(4).ddl->keys.front();
  CHECK(catalog->statements.at(4).ddl->keys.front().prefixLength);
  CHECK(!ndbKey.prefixLength && ndbKey.mysqlNdbIgnoredPrefix);
  CHECK(catalog->source.slice(compiled(4).expressions.at(ndbKey.mysqlNdbIgnoredPrefix).origin) == "7");
  CHECK(compiled(6).tables.front().definition->mysqlNdbEngine == true);
  CHECK(compiled(8).ddl->keys.front().prefixLength && !compiled(8).ddl->keys.front().mysqlNdbIgnoredPrefix);
}
void synapseDedicatedTableModel() {
  LanguageOptions options;
  options.extension = SqlExtension::SynapseDedicated;
  const auto statements = compile(Dialect::SQLServer,
      "CREATE TABLE [warehouse].[Audit] (id BIGINT NOT NULL PRIMARY KEY NONCLUSTERED NOT ENFORCED, "
      "tenant INT, day_id INT) WITH (DISTRIBUTION=HASH(tenant,id), CLUSTERED COLUMNSTORE INDEX ORDER(day_id), "
      "PARTITION (day_id RANGE RIGHT FOR VALUES (20260101,20260201))); "
      "SELECT id FROM [warehouse].[Audit];", options);
  success(*statements);
  const auto &table = statements->model.front();
  const auto &layout = *table.ddl->synapseTable;
  CHECK(layout.distribution == SynapseDistribution::Hash);
  CHECK(layout.distributionKeys == (std::vector<std::string>{"tenant", "id"}));
  CHECK(layout.storage == SynapseStorage::Columnstore && layout.indexKeys.at(0).column == "day_id");
  CHECK(layout.partition && layout.partition->right && layout.partition->column == "day_id");
  CHECK(table.expressions.at(layout.partition->boundaries.at(0)).value == "20260101");
  CHECK(table.ddl->definitions.at(0).constraints.at(0).notEnforced);
  const auto &query = statements->model.at(statements->model.roots.at(1) - 1);
  CHECK(query.tables.at(0).definition && query.tables.at(0).definition->primaryKey.empty());
  CHECK(dumpModel(*statements).find("\"synapseTable\":") != std::string::npos);

  const std::string example = "CREATE TABLE t(a INTEGER,b INT) WITH (DISTRIBUTION=HASH(a,b));";
  options.synapseMultiColumnDistribution = false;
  CHECK(!compile(Dialect::SQLServer, example, options)->ok());
  options.synapseMultiColumnDistribution = true;
  success(*compile(Dialect::SQLServer, example, options));
  CHECK(!compile(Dialect::SQLServer, example)->ok());

  const auto batch = compile(Dialect::SQLServer,
      "ALTER DATABASE SCOPED CONFIGURATION SET DW_COMPATIBILITY_LEVEL=50; "
      "CREATE TABLE dist_source WITH (DISTRIBUTION=HASH(a,b)) AS "
      "SELECT 1 AS a, 2 AS b OPTION (MAXDOP 3); RENAME OBJECT dist_source TO moved; "
      "SELECT b FROM moved;", options);
  success(*batch);
  CHECK(batch->model.front().synapseCompatibility->level == 50);
  const auto &ctas = batch->model.at(batch->model.roots.at(1) - 1);
  CHECK(ctas.context.synapseMultiColumnDistribution == true);
  CHECK(ctas.ddl->synapseTable->maxDop == 3 && ctas.ddl->synapseTable->maxDopOrigin);
  const auto &renamed = batch->model.at(batch->model.roots.at(3) - 1);
  CHECK(renamed.tables.at(0).definition && renamed.tables.at(0).definition->columns.at(1).name == "b");
}
void drillWorkspaceAndFilesModel() {
  const auto result = compile(Dialect::Drill,
      "USE DFS.TMP; CREATE TABLE `Folder/Outcome` (a) PARTITION BY (A) AS SELECT 1 AS x; "
      "SELECT a FROM `Folder/Outcome`; SHOW TABLES IN dfs.tmp WHERE table_name = 'outcome';");
  success(*result);
  CHECK(result->model.front().drillCommand->workspace == (std::vector<std::string>{"dfs", "tmp"}));
  const auto &ddl = result->model.at(result->model.roots.at(1) - 1);
  CHECK(ddl.context.database == "dfs" && ddl.context.schema == "tmp");
  CHECK(ddl.ddl->name == std::vector<std::string>{"Folder/Outcome"});
  CHECK(ddl.ddl->drillTable->partitions == std::vector<std::string>{"A"});
  const auto &read = result->model.at(result->model.roots.at(2) - 1);
  CHECK(read.tables.at(0).definition && read.tables.at(0).definition->columns.at(0).name == "a");
  CHECK(read.expressions.at(read.projections.front().expression).binding);
  const auto &show = result->model.at(result->model.roots.at(3) - 1);
  CHECK(show.drillCommand->kind == DrillCommandKind::ShowTables && show.where);
  const auto &filter = show.expressions.at(show.where);
  CHECK(show.expressions.at(filter.operands.front()).binding);
  CHECK(dumpModel(*result).find("\"drillCommand\":") != std::string::npos);

  LanguageOptions mode;
  mode.drillIdentifierQuote = DrillIdentifierQuote::DoubleQuote;
  success(*compile(Dialect::Drill, "SELECT 1 AS \"double quote\"", mode));
  CHECK(!compile(Dialect::Drill, "SELECT 1 AS `backtick`", mode)->ok());
  mode.drillIdentifierQuote = DrillIdentifierQuote::Bracket;
  success(*compile(Dialect::Drill, "SELECT 1 AS [bracket identifier]", mode));
  CHECK(!compile(Dialect::Drill, "SELECT 1 AS \"double quote\"", mode)->ok());
}
void drillQuoteModesFollowTheScript() {
  const auto dialect = Dialect::Drill;
  const NameResolutionContext names{"dfs", "tmp", dialect};
  ScriptContext session(dialect, nullptr, names);
  const auto apply = [&](const std::string &sql) {
    const auto change = compile(dialect, sql, {}, &session, names);
    success(*change);
    CHECK(change->model.roots.size() == 1);
    const auto root = change->model.roots.front();
    const auto &statement = change->model.at(root - 1);
    CHECK(statement.drillCommand && statement.drillCommand->kind == DrillCommandKind::Quoting);
    CHECK(statement.drillCommand->quoting && change->source.slice(statement.drillCommand->quoting->origin) == sql);
    CHECK(!session.observe(change->model, root));
  };
  apply(R"sql(ALTER SYSTEM SET planner.parser.quoting_identifiers = '"')sql");
  success(*compile(dialect, R"sql(SELECT 1 AS "double quote")sql", {}, &session, names));
  apply(R"sql(SET "planner.parser.quoting_identifiers" = '[')sql");
  success(*compile(dialect, "SELECT 1 AS [bracket]", {}, &session, names));
  apply("RESET [planner.parser.quoting_identifiers]");
  success(*compile(dialect, R"sql(SELECT 1 AS "double again")sql", {}, &session, names));
  apply("ALTER SYSTEM RESET planner.parser.quoting_identifiers");
  success(*compile(dialect, "SELECT 1 AS `backtick`", {}, &session, names));

  const std::string source = R"sql(
    alter SYSTEM set planner.parser.quoting_identifiers = '"';
    SELECT "x" FROM (SELECT 1 AS "x") t;
    SET "planner.parser.quoting_identifiers"='[';
    SELECT [y] FROM (SELECT 1 AS [y]) t;
  )sql";
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  const auto script = compile(dialect, formatted.sql);
  success(*script);
  CHECK(script->model.roots.size() == 4);
  CHECK(dumpModel(*script).find("\"scope\":\"system\"") != std::string::npos);
  CHECK(dumpModel(*script).find("\"mode\":\"bracket\"") != std::string::npos);
}
void drillFileTableRetainsInlineTypes() {
  const auto dialect = Dialect::Drill;
  const std::string sql =
      "select t.account, t.amount, t.extra from table(dfs.tmp.`sample.csv`(type=>'text', extractHeader=>true, "
      "schema=>'inline=(account VARCHAR NOT NULL, amount DECIMAL(8,2)) "
      "PROPERTIES {`drill.strict`=`true`}')) t;";
  const auto verify = [dialect](const std::string &source) {
    const auto parsed = compile(dialect, source);
    success(*parsed);
    const auto &read = parsed->model.front();
    const auto &table = read.tables.front();
    CHECK(table.name == (std::vector<std::string>{"dfs", "tmp", "sample.csv"}));
    CHECK(table.drillFileRead && table.drillFileRead->strict);
    CHECK(table.drillFileRead->schemaKind == DrillFileRead::SchemaKind::Inline);
    CHECK(table.drillFileRead->options.size() == 3);
    CHECK(table.drillFileRead->fields.at(0).notNull);
    const auto &amount = table.drillFileRead->fields.at(1);
    CHECK(parsed->source.slice(amount.origin) == "amount DECIMAL(8,2)");
    CHECK(!table.definition->complete && table.definition->columns.size() == 2);
    const auto &projection = read.expressions.at(read.projections.at(1).expression);
    CHECK(projection.binding.has_value());
    const auto &type = parsed->model.types.get(projection.sqlType);
    CHECK(type.family == TypeFamily::Decimal && type.precision == 8 && type.scale == 2);
    CHECK(dumpModel(*parsed).find("\"drillFileRead\":") != std::string::npos);
  };
  verify(sql);
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  verify(formatted.sql);
  const auto malformed = compile(dialect,
      "SELECT * FROM TABLE(dfs.tmp.`file.csv`(schema=>'inline=(account VARCHAR total INT)'));");
  CHECK(!malformed->diagnostics.empty());
  CHECK(malformed->source.slice(malformed->diagnostics.front().range) == "total");
}
void crateDbTableModel() {
  LanguageOptions options;
  options.extension = SqlExtension::CrateDb;
  const auto result = compile(Dialect::PostgreSQL,
      "CREATE TABLE doc.events (id BIGINT, title TEXT INDEX USING FULLTEXT WITH (analyzer='simple'), "
      "tags ARRAY(ARRAY(TEXT)), attributes OBJECT(STRICT) AS (day DATE, label TEXT), "
      "INDEX search USING FULLTEXT (title, attributes['label'])) "
      "PARTITIONED BY (attributes['day']) CLUSTERED BY (id) INTO 2 SHARDS "
      "WITH (number_of_replicas='0-all');", options);
  success(*result);
  const auto &query = result->model.front();
  CHECK(query.ddl->name == (std::vector<std::string>{"doc", "events"}));
  const auto &layout = *query.ddl->crateTable;
  CHECK(layout.routing->column == "id" && layout.shards == 2 && layout.clusterOrigin);
  CHECK(layout.partitions.front().column == "attributes" &&
        layout.partitions.front().fields == std::vector<std::string>{"day"});
  CHECK(layout.fullTextIndexes.front().columns.at(1).fields == std::vector<std::string>{"label"});
  CHECK(query.ddl->definitions.at(1).crateIndex->analyzer == "simple");
  CHECK(query.ddl->definitions.at(2).type.arrayDimensions == 2);
  const auto &object = query.ddl->definitions.at(3).type;
  CHECK(object.structured && object.modifiers == std::vector<std::string>{"STRICT"});
  CHECK(query.expressions.at(layout.settings.front().expression).value == "0-all");
  CHECK(dumpModel(*result).find("\"crateTable\":") != std::string::npos);
}
void crateDbObjectExpressionModel() {
  const DialectProfile profile{Dialect::PostgreSQL, SqlExtension::CrateDb};
  LanguageOptions options;
  options.extension = profile.extension;
  const std::string sql =
      "create table inventory (item object(strict) as (\"Mixed\" int), "
      "batches array(object(strict) as (pieces bigint))); "
      "select {qty=2, \"Label\"='bolt'}, item['Mixed'], batches['pieces'], batches[2]['pieces'], "
      "[{x=1},{y=2}]['x'] from inventory; "
      "set error_on_unknown_object_key = false; select {a=1}['missing'];";
  const auto verify = [&](const std::string &source) {
    const auto compiled = compile(profile.dialect, source, options);
    success(*compiled);
    const auto &query = compiled->model.at(compiled->model.roots.at(1) - 1);
    const auto &object = query.expressions.at(query.projections.at(0).expression);
    CHECK(object.kind == ExprKind::CrateObject);
    CHECK(object.name == (std::vector<std::string>{"qty", "Label"}));
    CHECK(compiled->source.slice(object.origin).find("qty") != std::string_view::npos);
    const auto projected = [&](std::size_t ordinal) -> const SqlType & {
      return compiled->model.types.get(query.expressions.at(query.projections.at(ordinal).expression).sqlType);
    };
    CHECK(projected(0).structured && projected(0).structured->names == object.name);
    CHECK(projected(1).family == TypeFamily::Integer && projected(1).bits == 32);
    CHECK(projected(2).family == TypeFamily::Integer && projected(2).bits == 64 && projected(2).arrayDimensions == 1);
    CHECK(projected(3).family == TypeFamily::Integer && projected(3).bits == 64 && projected(3).arrayDimensions == 0);
    CHECK(projected(4).family == TypeFamily::Integer && projected(4).arrayDimensions == 1);
    CHECK(!compiled->model.at(compiled->model.roots.back() - 1).context.crateErrorOnUnknownObjectKey.value());
    CHECK(dumpModel(*compiled).find("\"crateObject\"") != std::string::npos);
    const auto emitted = generateExpression(compiled->model, query.id, query.projections.at(0).expression, profile);
    CHECK(emitted.ok());
    success(*compile(profile.dialect, "SELECT " + emitted.sql, options));
  };
  verify(sql);
  FormatOptions format;
  format.language = options;
  const auto formatted = formatSql(profile.dialect, sql, {}, format);
  CHECK(formatted.diagnostics.empty());
  verify(formatted.sql);
}
void ydbTableAndParameterModel() {
  const auto result = compile(Dialect::Ydb,
      "DECLARE $Id AS Uint64?; DECLARE $Id AS Uint32; SELECT $Id; "
      "CREATE TABLE audit (Created Timestamp NOT NULL, Id Uint64 NOT NULL, PRIMARY KEY(Created,Id)) "
      "PARTITION BY HASH(Id) WITH (STORE=COLUMN, AUTO_PARTITIONING_MIN_PARTITIONS_COUNT=8, "
      "TTL=Interval('PT2H5.5S') ON Created);");
  success(*result);
  CHECK(result->model.at(0).ydbDeclaration->optional);
  const auto &read = result->model.at(2);
  const auto &bound = read.expressions.at(read.projections.front().expression);
  const auto &type = result->model.types.get(bound.sqlType);
  CHECK(type.family == TypeFamily::Integer && type.bits == 64 && type.unsignedInteger == true);
  CHECK(type.nullability == Nullability::Nullable);
  const auto &layout = *result->model.at(3).ddl->ydbTable;
  CHECK(layout.storage == YdbStorage::Column && layout.partitions == std::vector<std::string>{"Id"});
  CHECK(layout.settings.at(1).integer == 8 && layout.ttl->column == "Created");
  CHECK(layout.ttl->tiers.front().microseconds == 7205500000ULL);
  const auto dump = dumpModel(*result);
  CHECK(dump.find("\"ydbDeclaration\":") != std::string::npos);
  CHECK(dump.find("\"ydbTable\":") != std::string::npos);
}
void ydbIndexesThroughScriptContext() {
  const auto dialect = Dialect::Ydb;
  const std::string sql =
      "CREATE TABLE records (id Uint64, email Utf8, flag Bool, PRIMARY KEY(id), "
      "INDEX i GLOBAL ASYNC ON(email) COVER(flag)); "
      "ALTER TABLE records RENAME INDEX i TO renamed; "
      "SELECT r.flag FROM records VIEW renamed AS r; "
      "SELECT id FROM records VIEW PRIMARY KEY;";
  const auto verify = [&](const std::string &source) {
    auto parsed = compile(dialect, source);
    success(*parsed);
    const auto &index = parsed->model.at(0).ddl->tableIndexes.front();
    CHECK(index.name == "i" && index.global && !index.unique);
    CHECK(index.ydb && index.ydb->asynchronous);
    CHECK(index.ydb->keyColumns == std::vector<std::string>{"email"});
    CHECK(index.ydb->coveredColumns == std::vector<std::string>{"flag"});
    CHECK(parsed->source.slice(index.ydb->coveredOrigins.front()) == "flag");
    const auto &table = parsed->model.at(2).tables.front();
    CHECK(table.ydbIndexView && table.ydbIndexView->index == "renamed");
    CHECK(table.definition && table.definition->ydbIndexes->count("renamed") == 1);
    CHECK(table.definition->ydbIndexes->count("i") == 0);
    const auto &primary = parsed->model.at(3).tables.front().ydbIndexView;
    CHECK(primary && !primary->index);
    CHECK(dumpAST(*parsed).find("\"ydbIndexView\":") != std::string::npos);
    CHECK(dumpModel(*parsed).find("\"ydbIndex\":") != std::string::npos);
  };
  verify(sql);
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  verify(formatted.sql);
  const auto stale = compile(dialect, sql + " SELECT id FROM records VIEW i;");
  CHECK(!stale->ok() && has(*stale, DiagnosticCode::InvalidQueryShape));
  CHECK(stale->source.slice(stale->diagnostics.back().range) == "i");
}
void monetDbSchemaSelection() {
  constexpr auto dialect = Dialect::MonetDb;
  const std::string sql =
      "CREATE TABLE main_schema.ledger (debit INT); "
      "CREATE TABLE \"ExactCase\".ledger (credit DOUBLE); "
      "SET SCHEMA main_schema; BEGIN TRANSACTION; "
      "SET CURRENT_SCHEMA \"ExactCase\"; ROLLBACK; "
      "SELECT credit, current_schema FROM ledger;";
  const auto verify = [&](const std::string &text) {
    const auto result = compile(dialect, text);
    success(*result);
    const auto &roots = result->model.roots;
    const auto &use = result->model.at(roots.at(4) - 1);
    CHECK(use.useSchema == "ExactCase" && use.transactionEffect == TransactionEffect::NonTransactionalWithoutCommit);
    const auto &query = result->model.at(roots.back() - 1);
    CHECK(query.context.schema == "ExactCase" && query.tables.front().definition->schema == "ExactCase");
    const auto &current = query.expressions.at(query.projections.at(1).expression);
    CHECK(current.kind == ExprKind::Call && current.value == "KEYWORD" && current.type == ValueType::String);
  };
  verify(sql);
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  verify(formatted.sql);
}
void monetDbIndexAndAccessModel() {
  constexpr auto dialect = Dialect::MonetDb;
  const std::string sql =
      "CREATE TABLE sales.sensor (id INT, label VARCHAR(20)); "
      "CREATE UNIQUE INDEX staged ON sales.sensor(id,label); "
      "ALTER TABLE sales.sensor SET READ ONLY; "
      "CREATE IMPRINTS INDEX search_name ON sales.sensor(label); "
      "CREATE ORDERED INDEX ordered_sensor ON sales.sensor(id,label); "
      "DROP INDEX sales.ordered_sensor; "
      "ALTER TABLE sales.sensor SET INSERT ONLY; "
      "INSERT INTO sales.sensor(id) VALUES (1);";
  const auto verify = [&](const std::string &text) {
    const auto compiled = compile(dialect, text);
    success(*compiled);
    const auto &roots = compiled->model.roots;
    const auto &ordinary = *compiled->model.at(roots.at(1) - 1).ddl;
    CHECK(ordinary.monetDbIndex && ordinary.monetDbIndex->kind == MonetDbIndexKind::Declared);
    CHECK(ordinary.monetDbIndex->uniqueSpelling && !ordinary.unique && ordinary.keys.size() == 2);
    CHECK(compiled->source.slice(ordinary.monetDbIndex->tableOrigin) == "sales.sensor");
    const auto &imprints = compiled->model.at(roots.at(3) - 1);
    CHECK(imprints.ddl->monetDbIndex->kind == MonetDbIndexKind::Imprints);
    CHECK(imprints.tables.front().definition->monetDbAccessMode == MonetDbAccessMode::ReadOnly);
    const auto &ordered = *compiled->model.at(roots.at(4) - 1).ddl;
    CHECK(ordered.monetDbIndex->kind == MonetDbIndexKind::Ordered && ordered.keys.size() == 2);
    const auto &insert = compiled->model.at(roots.back() - 1);
    CHECK(insert.target->definition->monetDbAccessMode == MonetDbAccessMode::InsertOnly);
    CHECK(dumpAST(*compiled).find("\"monetDbIndex\":") != std::string::npos);
    CHECK(dumpModel(*compiled).find("\"monetDbTableAccess\":") != std::string::npos);
  };
  verify(sql);
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  verify(formatted.sql);
  const auto transaction = compile(dialect,
      "CREATE TABLE sales.sensor (id INT); "
      "SET LOCAL TRANSACTION ISOLATION LEVEL SNAPSHOT; "
      "ALTER TABLE sales.sensor SET READ ONLY; ROLLBACK; "
      "INSERT INTO sales.sensor VALUES (1);");
  success(*transaction);
  const auto &begin = *transaction->model.at(transaction->model.roots.at(1) - 1).transaction;
  CHECK(begin.action == TransactionAction::Begin && begin.isolation == TransactionIsolation::Snapshot);
  const auto &afterRollback = transaction->model.at(transaction->model.roots.back() - 1);
  CHECK(afterRollback.target->definition &&
        afterRollback.target->definition->monetDbAccessMode == MonetDbAccessMode::ReadWrite);
}
void monetDbMergeTableModel() {
  const auto result = compile(Dialect::MonetDb,
      "CREATE MERGE TABLE audit (id INT, event_date DATE) PARTITION BY RANGE ON(event_date); "
      "ALTER TABLE audit ADD TABLE archived AS PARTITION FROM RANGE MINVALUE "
      "TO DATE '2026-07-01' WITH NULL VALUES;");
  success(*result);
  const auto &table = result->model.front();
  const auto &layout = *table.ddl->monetDbTable;
  CHECK(layout.kind == MonetDbTableKind::Merge && layout.strategy == MonetDbPartitionStrategy::Range);
  CHECK(layout.namedColumn && table.expressions.at(layout.key).binding);
  CHECK(table.expressions.at(layout.key).name == std::vector<std::string>{"event_date"});
  const auto &link = *result->model.at(1).ddl->monetDbLink;
  CHECK(link.action == MonetDbTableAction::Add && link.bound == MonetDbPartitionBound::Range);
  CHECK(!link.lower && link.upper && link.withNullValues);
  CHECK(link.relation == std::vector<std::string>{"archived"});
  const auto strings = compile(Dialect::MonetDb, R"sql(SELECT R'	', E'	', X'0 0';)sql");
  success(*strings);
  const auto &query = strings->model.front();
  CHECK(query.expressions.at(query.projections.at(0).expression).value == "\t");
  CHECK(query.expressions.at(query.projections.at(1).expression).value == "	");
  CHECK(query.expressions.at(query.projections.at(2).expression).value == "00");
}
void monetDbUnicodeTokens() {
  const auto dialect = Dialect::MonetDb;
  const std::string sql = R"sql(
CREATE TABLE U&"\8868" (U&"\5217" INT, U&"A""B" INT, "A""B" INT);
select u&'\4E2D', U&'\+01F680', U&'!00' /* split escape */ R'41' UESCAPE E'\041',
       U&"\5217", U&"A""B", U&"A\0022B" from "表";
)sql";
  const auto verifyValues = [dialect](const std::string &source) {
    const auto result = compile(dialect, source);
    success(*result);
    const auto &query = result->model.at(1);
    const auto projection = [&](std::size_t index) -> const auto & {
      return query.expressions.at(query.projections.at(index).expression);
    };
    CHECK(projection(0).value == "中");
    CHECK(projection(1).value == "🚀");
    CHECK(projection(2).value == "A");
    CHECK(result->source.slice(projection(2).origin) == R"sql(U&'!00' /* split escape */ R'41' UESCAPE E'\041')sql");
    CHECK(projection(3).name == std::vector<std::string>{"列"} && projection(3).binding);
    CHECK(projection(4).name == std::vector<std::string>{R"(A""B)"} && projection(4).binding);
    CHECK(projection(5).name == std::vector<std::string>{R"(A"B)"} && projection(5).binding);
  };
  verifyValues(sql);
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.diagnostics.empty());
  CHECK(formatSql(dialect, formatted.sql).sql == formatted.sql);
  verifyValues(formatted.sql);
  const auto invalid = compile(dialect, R"sql(SELECT U&'!0041' UESCAPE '!!';)sql");
  CHECK(!invalid->diagnostics.empty());
  CHECK(invalid->source.slice(invalid->diagnostics.front().range) == "'!!'");
}
void hologresTableOptions() {
  const auto dialect = parseDialectProfile("hologres");
  CHECK(dialect && dialect->dialect == Dialect::PostgreSQL && dialect->extension == SqlExtension::Hologres);
  LanguageOptions options;
  options.extension = dialect->extension;
  const auto result = compile(dialect->dialect,
      "CREATE TABLE events (id BIGINT PRIMARY KEY, category TEXT) "
      "WITH (orientation='row,column', distribution_key='id', clustering_key='id:desc', "
      "dictionary_encoding_columns='category:auto', time_to_live_in_seconds='3153600000');", options);
  success(*result);
  const auto &properties = *result->model.front().ddl->hologresProperties;
  CHECK(properties.size() == 5 && properties[0].orientation == HologresOrientation::Hybrid);
  CHECK(properties[1].columns.at(0).name == "id");
  CHECK(properties[2].columns.at(0).mode == HologresColumnMode::Descending);
  CHECK(properties[3].columns.at(0).mode == HologresColumnMode::Auto);
  CHECK(properties[4].ttlSeconds == 3153600000ULL);
  CHECK(result->source.slice(properties[3].valueOrigin) == "'category:auto'");
  CHECK(dumpModel(*result).find("\"hologresProperties\":") != std::string::npos);
}
void gBaseSqlFrontends() {
  LanguageOptions options;
  options.extension = SqlExtension::GBase8a;
  const auto analytic = compile(Dialect::MySQL,
      "CREATE TABLE events (id BIGINT) DISTRIBUTED BY ('id'); "
      "CREATE TABLE dimension (name VARCHAR(24)) REPLICATED;", options);
  success(*analytic);
  const auto &hash = *analytic->model.at(0).ddl->mppLayout;
  CHECK(hash.placement == MppPlacement::Hash && (hash.distributionColumns == std::vector<std::string>{"id"}));
  CHECK(analytic->model.at(1).ddl->mppLayout->placement == MppPlacement::Replicated);
  options.extension = SqlExtension::GBase8s;
  const auto transactional = compile(Dialect::Informix,
      "CREATE DATABASE fixture IN rootdbs WITH BUFFERED LOG NLSCASE INSENSITIVE; "
      "CREATE STANDARD TABLE events (id INT) FRAGMENT BY EXPRESSION "
      "PARTITION a id IN (1, 2) IN rootdbs, PARTITION b REMAINDER IN rootdbs LOCK MODE ROW;", options);
  success(*transactional);
  const auto &db = *transactional->model.at(0).ddl->gbase8sLayout;
  CHECK(db.logging == GBase8sDatabaseLogging::Buffered && db.nlsCaseInsensitive == true && db.dbspace == "rootdbs");
  const auto &tableQuery = transactional->model.at(1);
  const auto &table = *tableQuery.ddl->gbase8sLayout;
  CHECK(table.tableKind == GBase8sTableKind::Standard && table.lockMode == GBase8sLockMode::Row);
  const auto &entries = table.fragmentation->entries;
  CHECK(entries.size() == 2 && entries[0].name == "a" && entries[1].remainder && entries[1].dbspace == "rootdbs");
  const auto &predicate = tableQuery.expressions.at(entries[0].predicate);
  CHECK(predicate.kind == ExprKind::In);
  CHECK(tableQuery.expressions.at(predicate.operands.front()).binding.has_value());
  CHECK(dumpModel(*transactional).find("\"fragmentation\":") != std::string::npos);
}
void ioTDbTreeFrontend() {
  constexpr auto dialect = Dialect::IoTDbTree;
  const auto compiled = compile(dialect,
      "CREATE DATABASE root.Forge; "
      "CREATE ALIGNED TIMESERIES root.Forge.floor.device(Temperature(celsius) INT64 ENCODING=RLE, Active BOOLEAN); "
      "INSERT INTO root.Forge.floor.device(time, Temperature, Active) ALIGNED VALUES(1, 21, true); "
      "SELECT Temperature, celsius FROM root.Forge.floor.device WHERE time < 2026-12-05T12:00:00.123+08:00; "
      "SELECT * FROM root.Forge.** LIMIT 4 SLIMIT 3 SOFFSET 0 ALIGN BY DEVICE; "
      "SHOW DEVICES root.Forge.** WITH DATABASE; "
      "DELETE TIMESERIES root.Forge.floor.device.Temperature; "
      "SELECT Temperature, Active FROM root.Forge.floor.device;");
  success(*compiled);
  const auto &tree = *compiled->model.at(1).ddl->iotDbTree;
  CHECK(tree.aligned && tree.measurements[0].name == "Temperature");
  CHECK(tree.measurements[0].alias == "celsius" && tree.measurements[0].encoding == "RLE");
  CHECK(compiled->model.at(2).iotDbAlignedWrite);
  const auto &before = compiled->model.at(3);
  CHECK(before.tables[0].name == (std::vector<std::string>{"root", "Forge", "floor", "device"}));
  CHECK(before.expressions.at(before.projections[0].expression).binding);
  CHECK(before.expressions.at(before.projections[1].expression).binding);
  CHECK(compiled->model.types.get(before.expressions.at(before.projections[0].expression).sqlType).bits == 64);
  const auto &date = before.expressions.at(before.expressions.at(before.where).operands[1]);
  CHECK(date.kind == ExprKind::TypedLiteral && date.value == "2026-12-05T12:00:00.123+08:00");
  const auto &wild = compiled->model.at(4);
  CHECK(wild.tables[0].iotDbWildcards == std::vector<std::size_t>{2});
  CHECK(wild.iotDbRead->alignment == IoTDbTreeAlignment::Device);
  CHECK(wild.iotDbRead->seriesLimit == 3 && wild.iotDbRead->seriesOffset == 0);
  CHECK(compiled->model.at(5).iotDbCommand->kind == IoTDbTreeCommandKind::ShowDevices);
  CHECK(compiled->model.at(5).iotDbCommand->withDatabase);
  const auto &after = compiled->model.at(7);
  CHECK(!after.expressions.at(after.projections[0].expression).binding);
  CHECK(after.expressions.at(after.projections[1].expression).binding);
  CHECK(dumpModel(*compiled).find("\"iotDbWildcards\":[2]") != std::string::npos);
}
void xuguAndGBase8cFrontends() {
  LanguageOptions options;
  options.extension = SqlExtension::XuguDb;
  const auto xugu = compile(Dialect::Oracle,
      "CREATE TABLE logs (id INT, created DATETIME) "
      "PARTITION BY RANGE(created) INTERVAL 5 DAY PARTITIONS (early VALUES LESS THAN('2025-01-01 00:00:00')); "
      "CREATE TABLE sites (id INT, city VARCHAR(40)) PARTITION BY LIST(city) PARTITIONS (('Chengdu'),(OTHERVALUES)) "
      "SUBPARTITION BY HASH(id) SUBPARTITIONS 4; "
      "INSERT INTO sites (id, city) VALUES (1,'Chengdu')(2,'Wuhan'); "
      "SELECT id FROM sites SUBPARTITION (first_part);", options);
  success(*xugu);
  const auto &dated = xugu->model.at(0);
  const auto &range = dated.ddl->xuguPartitions->primary;
  CHECK(range.method == PartitionMethod::Range && range.keys == std::vector<std::string>{"CREATED"});
  CHECK(range.interval && range.interval->amount == 5 && range.interval->unit == IntervalUnit::Day);
  CHECK(range.entries[0].name == "EARLY");
  CHECK(dated.expressions.at(range.entries[0].values[0]).value == "2025-01-01 00:00:00");
  const auto &list = *xugu->model.at(1).ddl->xuguPartitions;
  CHECK(list.primary.entries[1].boundary == XuguPartitionBoundary::OtherValues);
  CHECK(list.secondary && list.secondary->count == 4);
  CHECK(xugu->model.at(2).rows.size() == 2);
  const auto &scan = xugu->model.at(3).tables[0];
  CHECK(scan.xuguSubpartition && scan.partitionSelection == std::vector<std::string>{"FIRST_PART"});
  CHECK(dumpModel(*xugu).find("\"xuguSubpartition\":true") != std::string::npos);

  options.extension = SqlExtension::GBase8c;
  const auto gbase = compile(Dialect::PostgreSQL,
      "CREATE TABLE orders (id INT, qty BIGINT) WITH (orientation=column) COMPRESS "
      "DISTRIBUTE BY HASH(id,qty) TO GROUP default_group; "
      "ALTER TABLE orders DISTRIBUTE BY MODULO (qty) TO NODE (dn1,dn2);", options);
  success(*gbase);
  const auto &table = *gbase->model.at(0).ddl;
  CHECK(table.gbase8cStorage->orientation == GBase8cOrientation::Column && table.gbase8cStorage->compressed == true);
  CHECK(table.mppLayout->targetGroup == "default_group");
  CHECK(table.mppLayout->distributionColumns == (std::vector<std::string>{"id", "qty"}));
  const auto &alter = *gbase->model.at(1).ddl->mppLayout;
  CHECK(alter.placement == MppPlacement::Modulo);
  CHECK(alter.targetNodes == (std::vector<std::string>{"dn1", "dn2"}));
}
void goldenDbAndManticoreFrontends() {
  LanguageOptions options;
  options.extension = SqlExtension::GoldenDb;
  const auto golden = compile(Dialect::MySQL,
      "CREATE TABLE archive (id INT PRIMARY KEY, tag VARCHAR(30), GLOBAL UNIQUE INDEX uq_tag(tag)) "
      "DISTRIBUTED BY RANGE(id)(older VALUES LESS THAN(100), current_group VALUES LESS THAN(MAXVALUE)); "
      "CREATE GLOBAL INDEX search_tag ON archive(tag);", options);
  success(*golden);
  const auto &ddl = *golden->model.at(0).ddl;
  CHECK(ddl.tableIndexes[0].global && ddl.tableIndexes[0].unique);
  const auto &distribution = *ddl.goldenDistribution;
  CHECK(distribution.range && distribution.keys == std::vector<std::string>{"id"});
  CHECK(distribution.shards[0].group == "older" && distribution.shards[1].maximum);
  CHECK(golden->model.at(0).expressions.at(distribution.shards[0].bound[0]).value == "100");
  CHECK(golden->model.at(1).ddl->globalIndex);
  CHECK(dumpModel(*golden).find("\"globalIndex\":true") != std::string::npos);

  options.extension = SqlExtension::ManticoreSearch;
  const auto search = compile(Dialect::MySQL,
      "CREATE TABLE posts (title TEXT, tag STRING ATTRIBUTE INDEXED, content TEXT STORED) morphology='stem_en'; "
      "SELECT id, WEIGHT() FROM posts WHERE MATCH('@title quesail') "
      "OPTION ranker=expr('sum(lcs)'), max_matches=100, field_weights=(title=10); SHOW META LIKE 'total%';", options);
  success(*search);
  const auto &fields = search->model.at(0).ddl->definitions;
  CHECK(fields[0].manticoreText->stored && fields[0].manticoreText->indexed);
  CHECK(fields[1].manticoreText->attribute && !fields[1].manticoreText->stored);
  const auto &query = search->model.at(1);
  CHECK(query.expressions.at(query.projections[0].expression).binding);
  CHECK(search->model.types.get(query.expressions.at(query.projections[1].expression).sqlType).bits == 64);
  CHECK(query.expressions.at(query.where).value == "MANTICORE_MATCH");
  CHECK(query.manticoreOptions->size() == 3);
  CHECK((query.manticoreOptions->at(2).weights ==
         std::vector<std::pair<std::string, std::uint64_t>>{{"title", 10}}));
  CHECK(search->model.at(2).inspection->kind == InspectionKind::ManticoreMeta);
  CHECK(dumpModel(*search).find("\"manticoreOptions\":") != std::string::npos);
}
void transwarpSqlFrontends() {
  LanguageOptions options;
  options.extension = SqlExtension::Inceptor;
  const auto inceptor = compile(Dialect::SparkSql,
      "CREATE TABLE logs (tenant INT, id BIGINT, note STRING COMMENT 'text') PARTITIONED BY (day DATE) "
      "CLUSTERED BY (tenant) SORTED BY (id DESC) INTO 8 BUCKETS STORED AS HOLODESK "
      "TBLPROPERTIES ('holodesk.storage.format'='row', 'holodesk.rowkey'='tenant,id'); "
      "ALTER TABLE logs ADD SECONDARY INDEX(note); SELECT day FROM logs;", options);
  success(*inceptor);
  const auto &layout = *inceptor->model.at(0).ddl->transwarpLayout;
  CHECK(layout.format == "HOLODESK" && layout.bucketCount == 8);
  CHECK(layout.rowKey == (std::vector<std::string>{"tenant", "id"}));
  CHECK(layout.order[0].column == "id" && layout.order[0].descending);
  CHECK(layout.partitionColumns[0].name == "day");
  CHECK(inceptor->model.at(1).ddl->transwarpSecondaryIndex->column == "note");
  const auto &select = inceptor->model.at(2);
  const auto &projected = select.expressions.at(select.projections[0].expression);
  CHECK(projected.binding);
  CHECK(inceptor->model.types.get(projected.sqlType).family == TypeFamily::Date);

  options.extension = SqlExtension::ArgoDb;
  const auto argo = compile(Dialect::SparkSql,
      "CREATE EXTERNAL TABLE events (event_id BIGINT) STORED AS CSVFILE "
      "LOCATION '/datasets/events.csv' TBLPROPERTIES ('field.delim'='|'); "
      "CREATE TABLE expiring (id BIGINT) STORED AS HOLODESK TBLPROPERTIES ('argodb.ttl'='3600');", options);
  success(*argo);
  const auto &external = *argo->model.at(0).ddl->transwarpLayout;
  CHECK(external.external && external.location == "/datasets/events.csv");
  CHECK(argo->model.at(1).ddl->transwarpLayout->properties[0].value == "3600");
  CHECK(dumpModel(*argo).find("\"transwarpLayout\":") != std::string::npos);
}
void doltgresAndIvorySqlFrontends() {
  constexpr auto pg = Dialect::PostgreSQL;
  LanguageOptions options;
  options.extension = SqlExtension::Doltgres;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "public", "tracks", {{"id", ValueType::Integer}}, true, true});
  auto historical = compile(pg, "SELECT old_column FROM tracks AS OF SYSTEM TIME 'HEAD~'; "
                                "DESCRIBE tracks AS OF 'HEAD~';", options, &catalog, {"app", "public", pg});
  success(*historical);
  const auto &query = historical->model.at(0);
  const auto &revision = *query.tables[0].doltRevision;
  CHECK(revision.explicitSystemTime && !revision.ignoredOnCte);
  CHECK(!query.tables[0].definition);
  CHECK(query.expressions.at(revision.expression).value == "HEAD~");
  const auto &describe = historical->model.at(1);
  CHECK(!describe.inspection->doltRevision->explicitSystemTime);
  CHECK(describe.expressions.at(describe.inspection->doltRevision->expression).value == "HEAD~");
  CHECK(dumpModel(*historical).find("\"explicitSystemTime\":true") != std::string::npos);

  options.extension = SqlExtension::IvorySql;
  auto ivory = compile(pg, "SET ivorysql.compatible_mode=oracle; "
      "CREATE TABLE prices(total NUMBER(9,2), label VARCHAR2(12)); "
      "SELECT total, label FROM prices; SELECT SYSDATE, SYSTIMESTAMP, 1::NUMBER(70,2) FROM dual; "
      "BEGIN; SET LOCAL ivorysql.compatible_mode=pg; SELECT 4::sys.NUMBER(8,1); ROLLBACK; "
      "SELECT dummy FROM dual; RESET ivorysql.compatible_mode; SELECT 1;", options);
  success(*ivory);
  const auto &model = ivory->model;
  const auto type = [&](std::size_t queryIndex, std::size_t projectionIndex) -> const SqlType & {
    const auto &select = model.at(queryIndex);
    return model.types.get(select.expressions.at(select.projections.at(projectionIndex).expression).sqlType);
  };
  CHECK(type(2, 0).family == TypeFamily::Decimal && type(2, 0).precision == 9 && type(2, 0).scale == 2);
  CHECK(type(2, 1).family == TypeFamily::VarCharacter && type(2, 1).length == 12);
  CHECK(type(3, 0).family == TypeFamily::Date && type(3, 1).family == TypeFamily::Timestamp);
  CHECK(type(3, 2).precision == 70);
  CHECK(model.at(6).context.ivorySqlMode == IvorySqlMode::PostgreSQL && type(6, 0).precision == 8);
  CHECK(model.at(8).context.ivorySqlMode == IvorySqlMode::Oracle);
  CHECK(model.at(10).context.ivorySqlMode == IvorySqlMode::PostgreSQL);
}
void sunDbAndOscarFrontends() {
  constexpr auto dialect = Dialect::Oracle;
  LanguageOptions options;
  options.extension = SqlExtension::SunDb;
  auto sunDb = compile(dialect,
      "CREATE TABLE sales (site VARCHAR(40), PRIMARY KEY(site)) SHARDING BY LIST(site) "
      "SHARD producers VALUES IN ('north', 'west') AT CLUSTER GROUP g1, "
      "SHARD other VALUES IN (DEFAULT) AT CLUSTER GROUP g2; ALTER TABLE sales REBALANCE;", options);
  success(*sunDb);
  const auto &create = sunDb->model.at(0);
  const auto &placement = *create.ddl->sunDbLayout;
  CHECK(placement.placement == SunDbPlacement::List && !placement.clusterWide);
  CHECK(placement.keys == std::vector<std::string>{"SITE"});
  CHECK(placement.shards.at(0).group == "G1");
  CHECK(create.expressions.at(placement.shards.at(0).values.at(1)).value == "west");
  CHECK(placement.shards.at(1).boundary == SunDbBoundary::Default);
  CHECK(sunDb->model.at(1).ddl->sunDbLayout->placement == SunDbPlacement::Rebalance);
  CHECK(dumpModel(*sunDb).find("\"placement\":\"LIST\"") != std::string::npos);

  options.extension = SqlExtension::Oscar;
  auto oscar = compile(dialect,
      "CREATE TABLESPACE archive DATAFILE '/data/archive.dbf' SIZE 100M AUTOEXTEND ON NEXT 10M; SELECT version();",
      options);
  success(*oscar);
  const auto &storage = *oscar->model.at(0).oracleStorage;
  CHECK(storage.action == OracleStorageAction::Create && storage.name == "ARCHIVE");
  CHECK(storage.files.at(0).name == "/data/archive.dbf");
  CHECK(storage.files.at(0).size->bytes() == 100 * 1024 * 1024);
  CHECK(storage.files.at(0).autoextend->next->bytes() == 10 * 1024 * 1024);
  const auto &select = oscar->model.at(1);
  const auto &result = select.expressions.at(select.projections.at(0).expression);
  CHECK(oscar->model.types.get(result.sqlType).family == TypeFamily::String);
}
void highGoLegacyCompatibility() {
  constexpr auto dialect = Dialect::PostgreSQL;
  LanguageOptions options;
  options.extension = SqlExtension::HighGo;
  options.nativeProductVersion = parseEngineVersion("9.0");
  options.postgresMajor = 9;
  const auto tags = compileRoutine(dialect, R"SQL(
CREATE FUNCTION fn_split_tags(p_tags text[])
RETURNS TABLE (tag text, tag_len integer) LANGUAGE sql IMMUTABLE AS $$
  SELECT t, length(t) FROM unnest(p_tags) AS t
$$;
)SQL", options);
  if (!tags.ok()) throw std::runtime_error(tags.diagnostics.front().message);
  const auto parameter = tags.ast.parameters.at(0);
  CHECK(tags.ast.symbols.at(parameter).name == "p_tags");
  const auto &body = tags.model.nodes.at(tags.ast.nodes.at(tags.ast.body).children.at(0)).code;
  const auto &select = body.at(body.roots.at(0) - 1);
  const auto &source = body.at(select.tables.at(0).query - 1);
  const auto &unnest = source.expressions.at(source.projections.at(0).expression);
  const auto &input = source.expressions.at(unnest.operands.at(0));
  CHECK(input.localSymbol == parameter);
  const auto &inputType = body.types.get(input.sqlType);
  CHECK(inputType.arrayDimensions == 1 && inputType.flavor == "TEXT");
  const auto &outputType = body.types.get(unnest.sqlType);
  CHECK(outputType.arrayDimensions == 0 && outputType.flavor == "TEXT");
  const auto signature = routineSignature(tags.ast);
  CHECK(signature.kind == RoutineKind::TableFunction);

  const auto unsupported = {
      "CREATE SEQUENCE seq_audit_id AS BIGINT START WITH 1 INCREMENT BY 1 CACHE 50;",
      "CREATE TABLE dim_customer(customer_id bigint GENERATED BY DEFAULT AS IDENTITY PRIMARY KEY);",
      "CREATE TABLE fact_order(qty int, unit_price numeric, amount numeric GENERATED ALWAYS AS (qty * unit_price) STORED);",
      "CREATE TABLE measurements(measured_on date) PARTITION BY RANGE(measured_on);",
  };
  for (const auto *sql : unsupported)
    CHECK(has(*compile(dialect, sql, options), DiagnosticCode::UnsupportedVersion));
  success(*compile(dialect,
      "CREATE SEQUENCE seq_audit_id START WITH 1 INCREMENT BY 1 CACHE 50; "
      "CREATE TABLE dim_customer(customer_id BIGSERIAL PRIMARY KEY);", options));
  CHECK(!compileRoutine(dialect, "CREATE PROCEDURE do_work() LANGUAGE plpgsql AS $$ BEGIN NULL; END $$;",
                        options).ok());
  options.postgresMajor.reset();
  success(*compile(dialect, unsupported.begin()[0], options));
  success(*compile(dialect, unsupported.begin()[1], options));
}
void vastbaseAndHighGoFrontends() {
  LanguageOptions options;
  options.extension = SqlExtension::Vastbase;
  const auto vastbase = compile(Dialect::PostgreSQL,
      "CREATE TABLE prices (id INT DELTA, price NUMBER(48,2), label VARCHAR2(80) DICTIONARY, "
      "PARTIAL CLUSTER KEY(id)) WITH (ORIENTATION=COLUMN, COMPRESSION='no'); "
      "SELECT price, label FROM prices;", options);
  success(*vastbase);
  const auto &ddl = *vastbase->model.at(0).ddl;
  CHECK(ddl.vastbaseLayout->orientation == TableStorageOrientation::Column);
  CHECK(ddl.vastbaseLayout->clusterKey == std::vector<std::string>{"id"});
  CHECK(ddl.vastbaseLayout->parameters.at(1).value == "no");
  CHECK(ddl.definitions.at(2).vastbaseCompression == VastbaseColumnCompression::Dictionary);
  const auto &query = vastbase->model.at(1);
  const auto &price = query.expressions.at(query.projections.at(0).expression);
  const auto &label = query.expressions.at(query.projections.at(1).expression);
  CHECK(price.binding && label.binding);
  CHECK(vastbase->model.types.get(price.sqlType).precision == 48);
  CHECK(vastbase->model.types.get(label.sqlType).length == 80);
  CHECK(vastbase->model.types.get(label.sqlType).lengthUnit == LengthUnit::Bytes);
  CHECK(dumpModel(*vastbase).find("\"vastbaseCompression\":\"DICTIONARY\"") != std::string::npos);

  options.extension = SqlExtension::HighGoMySql;
  constexpr auto mysql = Dialect::MySQL;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "sales", "orders", {{"item", ValueType::String}}, true, true});
  catalog.tables.push_back({"app", "archive", "orders", {{"closed", ValueType::Unknown}}, true, true});
  const auto highgo = compile(mysql,
      "USE sales; SELECT item FROM orders; USE archive; SELECT closed FROM orders; SELECT item FROM sales.orders;",
      options, &catalog, {"app", "public", mysql});
  success(*highgo);
  const auto &program = highgo->model;
  CHECK(program.at(0).useSchema == "sales" && program.at(2).useSchema == "archive");
  CHECK(program.at(1).context.schema == "sales" && program.at(1).context.database == "app");
  CHECK(program.at(3).context.schema == "archive" && program.at(3).context.database == "app");
  CHECK(program.at(1).tables.at(0).definition->schema == "sales");
  CHECK(program.at(3).tables.at(0).definition->schema == "archive");
  CHECK(program.at(4).tables.at(0).definition->schema == "sales");
  CHECK(dumpModel(*highgo).find("\"useSchema\":\"archive\"") != std::string::npos);

  const NameResolutionContext names{"app", "public", mysql};
  ScriptContext session(mysql, &catalog, names);
  const auto use = compile(mysql, "USE archive;", options, &session, names);
  success(*use);
  CHECK(!session.observe(use->model, use->model.roots.front()));
  const auto next = compile(mysql, "SELECT closed FROM orders;", options, &session, names);
  success(*next);
  CHECK(next->model.at(0).context.schema == "archive");
}
void flinkFrontend() {
  const auto compiled = compile(Dialect::Flink,
      "CREATE TABLE Events (Id BIGINT, EventTime TIMESTAMP_LTZ(3), OffsetId BIGINT METADATA FROM 'offset' VIRTUAL, "
      "Processing AS PROCTIME(), WATERMARK FOR EventTime AS EventTime - INTERVAL '5' SECOND, "
      "PRIMARY KEY(Id) NOT ENFORCED) WITH ('connector'='kafka', 'topic'='events'); "
      "SELECT Id, OffsetId FROM Events;");
  success(*compiled);
  const auto &create = compiled->model.at(0);
  const auto &ddl = *create.ddl;
  CHECK(ddl.name == std::vector<std::string>{"Events"});
  CHECK(ddl.flinkLayout->watermark->column == "EventTime");
  CHECK(ddl.flinkLayout->options.at(1).value == "events");
  CHECK(ddl.constraints.at(0).notEnforced);
  CHECK(ddl.definitions.at(2).flinkMetadata->virtualColumn && ddl.definitions.at(2).flinkMetadata->key == "offset");
  const auto &call = create.expressions.at(ddl.definitions.at(3).generated);
  const auto &clock = compiled->model.types.get(call.sqlType);
  CHECK(clock.family == TypeFamily::Timestamp && clock.timeZone == TimeZoneKind::Local && clock.precision == 3);
  const auto &read = compiled->model.at(1);
  CHECK(read.tables.at(0).definition->columns.at(2).writable == false);
  CHECK(read.expressions.at(read.projections.at(1).expression).binding);
  CHECK(dumpModel(*compiled).find("\"notEnforced\":true") != std::string::npos);
}
void cubridSerialAndQueryModel() {
  const auto result = compile(Dialect::Cubrid,
      "CREATE SERIAL sales.batch START WITH 9999999999999999999999 "
      "INCREMENT BY 2 CACHE 5; "
      "CREATE TABLE route (id INT, qty INT); "
      "SELECT sales.batch.NEXT_VALUE, SERIAL_CURRENT_VALUE(sales.batch), id "
      "FROM route USING INDEX NONE ORDER BY id LIMIT 2, 4 FOR UPDATE;");
  success(*result);
  const auto &serial = *result->model.front().ddl;
  CHECK(serial.cubridSerial.has_value());
  CHECK(serial.name == (std::vector<std::string>{"sales", "batch"}));
  CHECK(serial.sequenceOptions.size() == 3);
  const auto &query = result->model.at(result->model.roots.back() - 1);
  const auto &value = query.expressions.at(query.projections.front().expression);
  CHECK(value.kind == ExprKind::SequenceValue && value.value == "NEXT");
  CHECK(result->model.types.get(value.sqlType).precision == 38);
  CHECK(query.cubridIndexHints->mode == CubridIndexMode::None);
  CHECK(query.limitSyntax == LimitSyntax::CommaLimit && query.rowLocks.size() == 1);
  CHECK(dumpAST(*result).find("\"cubridSerial\":") != std::string::npos);
  CHECK(dumpModel(*result).find("\"cubridIndexHints\":") != std::string::npos);

  LanguageOptions options;
  options.cubridAnsiQuotes = false;
  const auto text = compile(Dialect::Cubrid, "SELECT \"literal\";", options);
  success(*text);
  const auto &queryWithText = text->model.front();
  CHECK(queryWithText.expressions.at(queryWithText.projections.front().expression).kind == ExprKind::String);

  const auto page = compile(Dialect::Cubrid,
      "CREATE TABLE route (id INT, qty INT); "
      "UPDATE route SET qty=qty+1 USING INDEX idx(+) KEYLIMIT 2, (4*3), spare "
      "ORDER BY id FOR qty > 0 LIMIT (1 + 2*3);");
  success(*page);
  const auto &update = page->model.at(page->model.roots.back() - 1);
  CHECK(update.orderBy.size() == 1 && update.cubridOrderFilter);
  const auto &force = update.cubridIndexHints->indexes.front();
  CHECK(update.cubridIndexHints->indexes.size() == 2);
  CHECK(force.disposition == CubridIndexDisposition::Force);
  CHECK(update.expressions.at(force.keyLimit.offset).value == "2");
  CHECK(update.expressions.at(force.keyLimit.count).value == "*");
  CHECK(update.expressions.at(update.limit).value == "+");
  CHECK(dumpModel(*page).find("\"cubridOrderFilter\":") != std::string::npos);
}
void cubridCollectionModel() {
  const auto dialect = Dialect::Cubrid;
  const std::string source =
      "create table stock (id int, tags set of varchar(20), numbers list(int)); "
      "select tags, list{1,2}+sequence{3,4} as ordered, "
      "set{1,1}*set{1,2} as distinct_values, set(select id, tags from stock) as cells "
      "from stock where 'bolt' in tags;";
  const auto verify = [dialect](const std::string &sql) {
    auto compilation = compile(dialect, sql);
    success(*compilation);
    const auto &ddl = *compilation->model.front().ddl;
    CHECK(ddl.definitions.at(1).type.structured->kind == StructuredTypeKind::CubridSet);
    CHECK(ddl.definitions.at(2).type.structured->kind == StructuredTypeKind::CubridSequence);
    const auto &read = compilation->model.at(compilation->model.roots.back() - 1);
    const auto projection = [&](std::size_t index) -> const SqlType & {
      return compilation->model.types.get(read.expressions.at(read.projections.at(index).expression).sqlType);
    };
    CHECK(projection(0).structured && projection(0).structured->kind == StructuredTypeKind::CubridSet);
    CHECK(projection(0).structured->fields.at(0).length == 20);
    CHECK(projection(1).structured && projection(1).structured->kind == StructuredTypeKind::CubridSequence);
    CHECK(projection(2).structured && projection(2).structured->kind == StructuredTypeKind::CubridSet);
    CHECK(projection(3).structured && projection(3).structured->fields.size() == 2);
    CHECK(read.expressions.at(read.where).kind == ExprKind::CubridCollectionPredicate);
    CHECK(read.expressions.at(read.where).type == ValueType::Boolean);
    CHECK(dumpModel(*compilation).find("\"cubridCollection\"") != std::string::npos);
    return compilation;
  };
  const auto parsed = verify(source);
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.diagnostics.empty());
  verify(formatted.sql);
  const auto &read = parsed->model.at(parsed->model.roots.back() - 1);
  const auto emitted = generateExpression(parsed->model, read.id, read.projections.at(1).expression, dialect);
  CHECK(emitted.ok() && emitted.sql.find("LIST{") != std::string::npos);
  auto roundTrip = compile(dialect, "SELECT " + emitted.sql);
  success(*roundTrip);
  const auto type = generateTypeSql(parsed->model.front().ddl->definitions.at(1).type, dialect);
  CHECK(type.ok() && type.sql == "SET(VARCHAR(20))");
  CHECK(!generateExpression(parsed->model, read.id, read.projections.at(1).expression, Dialect::PostgreSQL).ok());
}
void sqlAnywherePagingAndScopeModel() {
  const auto result = compile(Dialect::SqlAnywhere,
      "CREATE TABLE sales.stock (id INT, quantity INT); "
      "CREATE VARIABLE PageSize INTEGER = 10; "
      "SET QUOTED_IDENTIFIER OFF; "
      "SELECT TOP (pagesize - 1) START AT 3 ID, \"A\\x42\" AS label "
      "FROM SALES.Stock ORDER BY ID FOR UPDATE BY LOCK;");
  success(*result);
  const auto &declaration = result->model.at(result->model.roots.at(1) - 1);
  CHECK(declaration.sqlAnywhereVariable->action == SqlAnywhereVariableAction::Create);
  CHECK(declaration.sqlAnywhereVariable->type->name.front() == "INTEGER");
  const auto &select = result->model.at(result->model.roots.back() - 1);
  const auto &count = select.expressions.at(select.limit);
  const auto &variable = select.expressions.at(count.operands.front());
  const auto &offset = select.expressions.at(select.offset);
  CHECK(select.limitSyntax == LimitSyntax::SqlAnywhereTop && count.value == "-");
  CHECK(variable.kind == ExprKind::Variable && variable.localSymbol && variable.type == ValueType::Integer);
  CHECK(offset.kind == ExprKind::Binary && offset.operands.front() == select.sqlAnywhereStartAt);
  CHECK(select.expressions.at(offset.operands.back()).value == "1");
  CHECK(select.sqlAnywhereCursor->mode == SqlAnywhereCursorMode::Lock && select.rowLocks.empty());
  CHECK(select.expressions.at(select.projections.back().expression).value == "AB");
  CHECK(dumpModel(*result).find("\"sqlAnywhereStartAt\":") != std::string::npos);
  CHECK(dumpAST(*result).find("\"sqlAnywhereSetting\":") != std::string::npos);
}
void ksqlStreamWindowModel() {
  const auto result = compile(Dialect::KsqlDb,
      "CREATE STREAM orders (shop BIGINT KEY, trace BYTES HEADER('Trace-ID'), amount INT) "
      "WITH (KAFKA_TOPIC='order-events', VALUE_FORMAT='JSON'); "
      "SELECT shop, COUNT(*) AS item_count FROM orders "
      "WINDOW w HOPPING (SIZE 4 MINUTES, ADVANCE BY 30 SECONDS, RETENTION 1 DAY, "
      "GRACE PERIOD 0 MILLISECONDS) GROUP BY shop EMIT FINAL LIMIT 20;");
  success(*result);
  const auto &ddl = *result->model.front().ddl;
  CHECK(ddl.ksqlSource->kind == KsqlSourceKind::Stream);
  CHECK(ddl.ksqlSource->properties.front().value == "order-events");
  CHECK(ddl.definitions.front().ksqlColumn->role == KsqlColumnRole::Key);
  CHECK(ddl.definitions.at(1).ksqlColumn->header == "Trace-ID");
  const auto &query = result->model.at(result->model.roots.back() - 1);
  CHECK(query.ksqlQuery->emission == KsqlEmitMode::Final);
  const auto &window = *query.ksqlQuery->window;
  CHECK(window.name == "W" && window.kind == KsqlWindowKind::Hopping);
  CHECK(window.size.value == 4 && window.size.unit == KsqlTimeUnit::Minute);
  CHECK(window.advance->value == 30 && window.advance->unit == KsqlTimeUnit::Second);
  CHECK(window.grace->value == 0 && query.limit);
  CHECK(query.tables.front().definition->ksqlSource->kind == KsqlSourceKind::Stream);
  CHECK(query.tables.front().definition->columns.back().hidden);
  CHECK(dumpModel(*result).find("\"ksqlQuery\":") != std::string::npos);
  CHECK(dumpAST(*result).find("\"ksqlColumn\":") != std::string::npos);
}
void pinotTableModel() {
  const auto result = compile(Dialect::Pinot,
      "CREATE TABLE analytics.Events (id LONG NOT NULL, tags STRING DIMENSION ARRAY, "
      "ts LONG DATETIME FORMAT 'EPOCH|MILLISECONDS' GRANULARITY 'MILLISECONDS') "
      "PRIMARY KEY (id) TABLE_TYPE=OFFLINE PROPERTIES ('timeColumnName'='ts'); "
      "SHOW CREATE TABLE analytics.Events TYPE OFFLINE; SELECT id,tags FROM analytics.Events_OFFLINE;");
  success(*result);
  const auto &table = *result->model.front().ddl;
  CHECK(table.pinotTable->type == PinotTableType::Offline);
  CHECK(table.pinotTable->properties.front().value == "ts");
  CHECK(table.definitions.at(1).pinot->multiValue && table.definitions.at(1).type.arrayDimensions == 1);
  CHECK(table.definitions.at(2).pinot->role == PinotColumnRole::DateTime);
  CHECK(result->model.at(result->model.roots.at(1) - 1).inspection->pinotTableType == PinotTableType::Offline);
  const auto &query = result->model.at(result->model.roots.back() - 1);
  CHECK(query.tables.front().definition->database == "analytics");
  CHECK(query.tables.front().definition->columns.at(0).sqlType->bits == 64);
  CHECK(query.tables.front().definition->columns.at(1).sqlType->arrayDimensions == 1);
  CHECK(dumpAST(*result).find("\"pinotTable\":") != std::string::npos);
  CHECK(dumpModel(*result).find("\"pinotTableType\":\"OFFLINE\"") != std::string::npos);
}
void pinotRequestOptionsModel() {
  const auto result = compile(Dialect::Pinot,
      "SET useMultistageEngine=true; SET timeoutMs=1000; "
      "EXPLAIN PLAN FOR SELECT 1 OPTION(useMultistageEngine=false,maxExecutionThreads=2); SELECT 2;");
  success(*result);
  const auto &setting = result->model.front();
  const auto &explain = result->model.at(result->model.roots.at(2) - 1);
  const auto &next = result->model.at(result->model.roots.back() - 1);
  CHECK(setting.kind == StatementKind::PinotSetOption);
  CHECK(setting.pinotOptions->front().kind == PinotOptionValue::Boolean);
  CHECK(explain.pinotMultiStage == true);
  CHECK(explain.pinotEffectiveOptions->size() == 3);
  CHECK(explain.pinotEffectiveOptions->at(1).value == "1000");
  CHECK(result->model.at(explain.source - 1).pinotOptions->front().value == "false");
  CHECK(!next.pinotMultiStage && !next.pinotEffectiveOptions);
  CHECK(dumpAST(*result).find("\"pinotOptions\":[") != std::string::npos);
  CHECK(dumpModel(*result).find("\"pinotMultiStage\":true") != std::string::npos);
}
void druidIngestionModel() {
  const auto result = compile(Dialect::Druid,
      "INSERT INTO events SELECT TIMESTAMP '2026-12-01 00:00:00' AS __time, 1 AS n "
      "PARTITIONED BY TIME_FLOOR(__time, 'P1D') CLUSTERED BY n; "
      "REPLACE INTO events OVERWRITE WHERE __time >= TIMESTAMP '2026-12-01 00:00:00' "
      "AND __time < TIMESTAMP '2026-12-02 00:00:00' SELECT __time, n AS item FROM events "
      "PARTITIONED BY DAY CLUSTERED BY 2; SELECT n,item FROM events;");
  success(*result);
  const auto &first = result->model.front();
  const auto &load = *first.druidIngestion;
  CHECK(load.overwrite == DruidOverwriteMode::Append && load.granularitySyntax == DruidGranularitySyntax::TimeFloor);
  CHECK(load.granularity == "P1D" && load.clusteredBy.size() == 1);
  CHECK(first.targetReference->name.front() == "events");
  const auto &replace = result->model.at(result->model.roots.at(1) - 1);
  CHECK(replace.replaceExisting && replace.druidIngestion->overwrite == DruidOverwriteMode::Filter);
  CHECK(replace.expressions.at(replace.druidIngestion->overwriteWhere).value == "AND");
  const auto &interval = replace.druidIngestion->overwriteIntervals->front();
  CHECK(interval.startMillis == 1796083200000LL && interval.endMillis == 1796169600000LL);
  CHECK(dumpModel(*result).find("\"overwriteIntervals\":[") != std::string::npos);
  CHECK(dumpModel(*result).find("\"granularity\":\"P1D\"") != std::string::npos);
}
void cqlKeyspaceCatalogModel() {
  MemoryCatalog catalog;
  catalog.objects.push_back({CatalogObjectKind::Schema, "", "", "legacy"});
  catalog.tables.push_back({"", "legacy", "entries", {{"old_note", ValueType::String}}});
  LanguageOptions scylla;
  scylla.extension = SqlExtension::ScyllaDb;
  const auto result = compile(Dialect::Cassandra,
      "DROP KEYSPACE legacy; CREATE KEYSPACE legacy WITH "
      "REPLICATION={'class':'NetworkTopologyStrategy','dc1':1} AND TABLETS={'initial':4,'enabled':true}; "
      "USE legacy; CREATE TABLE entries (id INT PRIMARY KEY, note TEXT); SELECT note FROM entries WHERE id=1;",
      scylla, &catalog);
  success(*result);
  const auto &spec = *result->model.at(result->model.roots.at(1) - 1).ddl->cqlKeyspace;
  CHECK(spec.replication->strategy == CqlReplicationStrategy::NetworkTopology);
  CHECK(spec.replication->options.at(1).name == "dc1");
  CHECK(spec.tablets->initial == 4 && spec.tablets->enabled == true);
  CHECK(result->model.at(result->model.roots.at(2) - 1).useSchema == "legacy");
  const auto &query = result->model.at(result->model.roots.back() - 1);
  CHECK(query.context.schema == "legacy");
  CHECK(query.tables.front().definition->columns.at(1).name == "note");
  CHECK(dumpModel(*result).find("\"cqlKeyspace\":") != std::string::npos);
  const auto dropped = compile(Dialect::Cassandra,
      "DROP KEYSPACE legacy; SELECT old_note FROM legacy.entries;", scylla, &catalog);
  CHECK(!dropped->ok() && dropped->diagnostics.front().code == DiagnosticCode::UnknownTable);
}
void cqlIndexModel() {
  LanguageOptions options;
  options.extension = SqlExtension::ScyllaDb;
  const auto result = compile(Dialect::Cassandra,
      "CREATE TABLE nks.app (a INT,b INT,c INT,note TEXT,detail MAP<TEXT,TEXT>, PRIMARY KEY((a,b),c)); "
      "CREATE INDEX local_note ON nks.app((a,b),note); "
      "CREATE INDEX lookup ON nks.app(ENTRIES(detail)); "
      "DROP INDEX nks.lookup;", options);
  success(*result);
  const auto &local = result->model.at(result->model.roots.at(1) - 1);
  const auto &index = *local.ddl->cqlIndex;
  CHECK(index.localPartition == (std::vector<std::string>{"a", "b"}));
  CHECK(index.targets.front().selector == CqlIndexSelector::Column);
  CHECK(local.tables.front().definition->cqlPartitionKeyCount == 2);
  CHECK(result->model.at(result->model.roots.at(2) - 1).ddl->cqlIndex->targets.front().selector == CqlIndexSelector::Entries);
  CHECK(dumpModel(*result).find("\"localPartition\":[\"a\",\"b\"]") != std::string::npos);
}
void cqlFrontends() {
  const auto query = compile(Dialect::Cassandra,
      "CREATE TABLE events(tenant text, bucket int, ts timestamp, note text STATIC, "
      "PRIMARY KEY ((tenant,bucket),ts)) WITH CLUSTERING ORDER BY(ts DESC) AND default_time_to_live=60; "
      "INSERT INTO events(tenant,bucket,ts,note) VALUES('new',1,'2026-12-05','note') USING TTL 12; "
      "SELECT tenant FROM events PER PARTITION LIMIT :row_count LIMIT 7 ALLOW FILTERING;");
  success(*query);
  const auto &model = query->model;
  const auto &ddl = *model.at(0).ddl;
  CHECK(ddl.constraints.front().cqlPartitionCount == 2);
  CHECK(ddl.definitions.back().cqlStatic);
  CHECK(ddl.cqlLayout->clusteringOrder.at(0).name == "ts" && ddl.cqlLayout->clusteringOrder.at(0).descending);
  CHECK(ddl.cqlLayout->defaultTtl == 60);
  const auto &insert = model.at(1);
  CHECK(insert.expressions.at(insert.cqlWrite->ttl).value == "12");
  const auto &select = model.at(2);
  CHECK(select.cqlRead->allowFiltering);
  CHECK(select.expressions.at(select.cqlRead->perPartitionLimit).value == ":row_count");
  CHECK(dumpModel(*query).find("\"cqlPartitionCount\":2") != std::string::npos);

  LanguageOptions scylla;
  scylla.extension = SqlExtension::ScyllaDb;
  const auto read = compile(Dialect::Cassandra, "SELECT id FROM logs LIMIT 0 BYPASS CACHE;", scylla);
  success(*read);
  CHECK(read->model.at(0).cqlRead->bypassCache);
  CHECK(!compile(Dialect::Cassandra, "SELECT id FROM logs LIMIT 0;")->ok());
}
void sqlServerHierarchyId() {
  constexpr auto dialect = Dialect::SQLServer;
  const std::string source = "SELECT hierarchyid::GetRoot(), sys.hierarchyid::Parse('/7/3/').GetLevel(), "
      "hierarchyid::Parse('/7/3/').IsDescendantOf('/7/'), hierarchyid::Parse('/7/3/').ToString();";
  const auto compiled = compile(dialect, source);
  success(*compiled);
  const auto type = [&](std::size_t index) -> const SqlType & {
    CHECK(projection(*compiled, index).kind == ExprKind::SqlServerTypeMethod);
    return compiled->model.types.get(projection(*compiled, index).sqlType);
  };
  CHECK(type(0).opaqueName == std::vector<std::string>{"hierarchyid"});
  CHECK(type(0).nullability == Nullability::NotNull);
  CHECK(type(1).family == TypeFamily::Integer && type(1).bits == 16);
  CHECK(type(2).family == TypeFamily::Integer && type(2).bits == 1);
  CHECK(type(3).family == TypeFamily::VarCharacter && type(3).length == 4000 &&
        type(3).nationalCharacter == true);
  const auto emitted = generateSql(compiled->model, dialect);
  CHECK(emitted.ok() && emitted.sql.find("::[Parse](") != std::string::npos);
  success(*compile(dialect, emitted.sql));
  CHECK(!generateSql(compiled->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compile(dialect, formatted.sql));

  MemoryCatalog catalog;
  const auto hierarchyId = std::make_shared<const SqlType>(*catalogTypeFromText(dialect, "hierarchyid"));
  catalog.tables.push_back({"app", "dbo", "paths", {{"trees", ValueType::Unknown, hierarchyId}}, true, true});
  catalog.routines.push_back({"app", "trees", "GetLevel", 1, 1, false, false, ValueType::Integer});
  const NameResolutionContext names{"app", "dbo", dialect};
  const auto compileWithCatalog = [&](const std::string &query) {
    return compile(dialect, query, {}, &catalog, names);
  };
  const auto dotted = compileWithCatalog("SELECT p.trees.GetLevel() FROM dbo.paths AS p;");
  success(*dotted);
  const auto &method = projection(*dotted);
  CHECK(method.kind == ExprKind::SqlServerTypeMethod);
  const auto &receiver = dotted->model.front().expressions.at(method.operands.front());
  CHECK(receiver.binding && receiver.binding->column == 0);
  CHECK(dotted->source.slice(receiver.origin) == "p.trees");
  const auto dottedSql = generateSql(dotted->model, dialect);
  CHECK(dottedSql.ok() && dottedSql.sql.find("[p].[trees].[GetLevel]()") != std::string::npos);
  success(*compileWithCatalog(dottedSql.sql));
  const auto ambiguous = compileWithCatalog("SELECT trees.GetLevel() FROM dbo.paths;");
  CHECK(has(*ambiguous, DiagnosticCode::InvalidQueryShape));
  const auto udf = compileWithCatalog("SELECT trees.GetLevel(1) FROM dbo.paths;");
  success(*udf);
  CHECK(projection(*udf).kind == ExprKind::Call && projection(*udf).routineResolved);
  const auto explicitReceiver = compileWithCatalog("SELECT (trees).GetLevel() FROM dbo.paths;");
  success(*explicitReceiver);
  CHECK(projection(*explicitReceiver).kind == ExprKind::SqlServerTypeMethod);
}
void sqlServerXmlScalars() {
  constexpr auto dialect = Dialect::SQLServer;
  const std::string source = "SELECT CAST('<r><a>42</a></r>' AS xml).query('/r'), "
      "CAST('<r/>' AS xml).exist('false()'), "
      "CAST('<r><a>42</a></r>' AS xml).value('(/r/a/text())[1]', 'sys.int'), "
      "CAST('<r><a>42</a></r>' AS xml).value('(/r/a/text())[1]', 'decimal(12,3)');";
  const auto result = compile(dialect, source);
  success(*result);
  const auto typed = [&](std::size_t index) -> const SqlType & {
    const auto &expression = projection(*result, index);
    CHECK(expression.kind == ExprKind::SqlServerTypeMethod);
    return result->model.types.get(expression.sqlType);
  };
  CHECK(typed(0).opaqueName == std::vector<std::string>{"xml"});
  CHECK(typed(1).family == TypeFamily::Integer && typed(1).bits == 1);
  CHECK(typed(2).family == TypeFamily::Integer && typed(2).bits == 32);
  CHECK(typed(3).family == TypeFamily::Decimal && typed(3).precision == 12 && typed(3).scale == 3);
  CHECK(typed(3).nullability == Nullability::Nullable);
  const auto generated = generateSql(result->model, dialect);
  CHECK(generated.ok() && generated.sql.find(".[value](") != std::string::npos);
  success(*compile(dialect, generated.sql));
  CHECK(!generateSql(result->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find(".value(") != std::string::npos);
  success(*compile(dialect, formatted.sql));
}
void sqlServerTypedXml() {
  constexpr auto dialect = Dialect::SQLServer;
  const auto document = catalogTypeFromText(dialect, "sys.xml(DOCUMENT [dbo].[Order Schema])");
  CHECK(document && document->opaqueName == std::vector<std::string>{"xml"});
  CHECK(document->opaqueArguments == (std::vector<std::string>{"dbo", "Order Schema"}));
  CHECK(document->opaqueModifiers == std::vector<std::string>{"DOCUMENT"});
  const auto implicit = catalogTypeFromText(dialect, "xml([dbo].[Order Schema])");
  const auto content = catalogTypeFromText(dialect, "xml(CONTENT [dbo].[Order Schema])");
  CHECK(implicit && content && *implicit == *content && *implicit != *document);
  const std::string source = "SELECT CAST('<r>42</r>' AS XML(DOCUMENT [dbo].[Order Schema])), "
      "CAST('<r>42</r>' AS XML(DOCUMENT [dbo].[Order Schema])).query('/r');";
  const auto result = compile(dialect, source);
  success(*result);
  CHECK(result->model.types.get(projection(*result).sqlType).opaqueArguments == document->opaqueArguments);
  CHECK(result->model.types.get(projection(*result, 1).sqlType).opaqueArguments.empty());
  CHECK(dumpAST(*result).find("\"sqlServerXml\":{\"mode\":\"DOCUMENT\"") != std::string::npos);
  const auto generated = generateSql(result->model, dialect);
  CHECK(generated.ok() && generated.sql.find("XML(DOCUMENT [dbo].[Order Schema])") != std::string::npos);
  success(*compile(dialect, generated.sql));
  CHECK(!generateSql(result->model, Dialect::PostgreSQL).ok());
  const std::string create = "CREATE TABLE dbo.docs (body xml(CONTENT [dbo].[Order Schema]));";
  CHECK(convertSql(dialect, dialect, create).ok());
  CHECK(!convertSql(dialect, Dialect::PostgreSQL, create).ok());
}
void sqlServerXmlNodes() {
  constexpr auto dialect = Dialect::SQLServer;
  const std::string source = "CREATE TABLE #docs (body xml); "
      "SELECT n.item.value('(@id)[1]', 'int') FROM #docs AS d "
      "OUTER APPLY d.body.nodes('/r/a') AS n(item);";
  const auto result = compile(dialect, source);
  success(*result);
  const auto &query = result->model.queries.at(result->model.roots.back() - 1);
  const auto &table = query.tables.at(1);
  CHECK(table.sqlServerFunction && table.sqlServerFunction->kind == SqlServerRowFunction::XmlNodes);
  CHECK(table.sqlServerFunction->xmlReceiver && table.sqlServerFunction->argumentTables == std::vector<std::size_t>{0});
  CHECK(table.definition->columns.size() == 1 && table.definition->columns.front().name == "item");
  CHECK(table.definition->columns.front().sqlType->opaqueName == std::vector<std::string>{"xml"});
  const auto &value = query.expressions.at(query.projections.front().expression);
  CHECK(value.kind == ExprKind::SqlServerTypeMethod);
  CHECK(result->model.types.get(value.sqlType).bits == 32);
  CHECK(result->model.types.get(query.expressions.at(value.operands.front()).sqlType).nullability == Nullability::Nullable);
  const auto generated = generateSql(result->model, dialect);
  CHECK(generated.ok() && generated.sql.find("[d].[body].nodes(") != std::string::npos);
  success(*compile(dialect, generated.sql));
  CHECK(!generateSql(result->model, Dialect::PostgreSQL).ok());
}
void sqlServerXmlMutations() {
  constexpr auto dialect = Dialect::SQLServer;
  const std::string sql = "DECLARE @doc xml = N'<r>é</r>'; "
      "SET @doc.[modify](N'insert <n>甲</n> into (/r)[1]'); "
      "CREATE TABLE #docs (id int, body xml, revision int); "
      "UPDATE #docs SET body.modify('delete /r/n'), revision += 1 WHERE id=7;";
  const auto parsed = compile(dialect, sql);
  success(*parsed);
  const auto &variable = parsed->model.at(parsed->model.roots.at(1) - 1);
  CHECK(variable.sqlServerScalarAssignment &&
        variable.sqlServerScalarAssignment->operation == SqlServerScalarOperator::XmlModify);
  CHECK(variable.expressions.at(variable.arguments.front()).kind == ExprKind::String);
  const auto &update = parsed->model.at(parsed->model.roots.back() - 1);
  CHECK(update.assignments.size() == 2 && update.assignments[0].sqlServerOperation == SqlServerScalarOperator::XmlModify &&
        update.assignments[1].sqlServerOperation == SqlServerScalarOperator::Add);
  CHECK(update.expressions.at(update.assignments.front().targets.front()).binding.has_value());
  const auto emitted = generateSql(parsed->model, dialect);
  CHECK(emitted.ok() && emitted.sql.find("@doc.modify(N'insert") != std::string::npos &&
        emitted.sql.find("[body].modify('delete /r/n')") != std::string::npos);
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("body.modify(") != std::string::npos);
  success(*compile(dialect, emitted.sql));
  success(*compile(dialect, formatted.sql));
  CHECK(!convertSql(dialect, Dialect::PostgreSQL, sql).ok());
  const std::string procedure = "CREATE PROCEDURE dbo.trim_xml @doc xml OUTPUT AS BEGIN "
      "SET @doc.modify('delete /r/n[1]'); END;";
  const auto routine = convertSql(dialect, dialect, procedure);
  CHECK(routine.ok() && routine.sql.find("@doc.modify('delete /r/n[1]')") != std::string::npos);
  CHECK(checkSqlScript(dialect, routine.sql).ok());
  const auto formattedRoutine = formatSql(dialect, procedure);
  CHECK(formattedRoutine.ok() && formattedRoutine.syntaxSupported &&
        formattedRoutine.sql.find("@doc.modify(") != std::string::npos &&
        checkSqlScript(dialect, formattedRoutine.sql).ok());

  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "dbo", "docs", {{"id", ValueType::Integer}}, true, true});
  const NameResolutionContext names{"app", "dbo", dialect};
  const std::string procedurePrefix = "CREATE PROCEDURE dbo.trim_xml @doc xml OUTPUT AS BEGIN "
      "SET @doc.modify('delete /r/n[1]'); SELECT ";
  const auto known = compileRoutine(dialect, procedurePrefix + "id FROM dbo.docs; END;", {}, &catalog, names);
  CHECK(known.ok());
  const auto missing = compileRoutine(dialect, procedurePrefix + "absent FROM dbo.docs; END;", {}, &catalog, names);
  CHECK(std::any_of(missing.diagnostics.begin(), missing.diagnostics.end(), [](const auto &diagnostic) {
    return diagnostic.code == DiagnosticCode::UnknownColumn;
  }));
}
void timeZoneOperators() {
  constexpr auto pg = Dialect::PostgreSQL;
  constexpr auto ms = Dialect::SQLServer;
  constexpr auto ora = Dialect::Oracle;
  const auto verify = [](Dialect dialect, const std::string &sql, TypeFamily family, TimeZoneKind zone,
                        std::optional<int> precision = {}) {
    const auto parsed = compile(dialect, sql);
    success(*parsed);
    const auto &value = projection(*parsed);
    CHECK(value.kind == ExprKind::AtTimeZone);
    const auto &type = parsed->model.types.get(value.sqlType);
    if (type.family != family || type.timeZone != zone || type.precision != precision)
      throw std::runtime_error("unexpected time zone result type: " + sql);
    CHECK(dumpModel(*parsed).find("\"atTimeZone\"") != std::string::npos);
    const auto regenerated = generateSql(parsed->model, dialect);
    CHECK(regenerated.ok());
    const auto after = compile(dialect, regenerated.sql);
    success(*after);
    CHECK(after->model.types.get(projection(*after).sqlType) == type);
    const auto formatted = formatSql(dialect, sql);
    CHECK(formatted.ok() && formatted.syntaxSupported &&
          (formatted.sql.find("AT TIME ZONE") != std::string::npos || formatted.sql.find("AT LOCAL") != std::string::npos));
    success(*compile(dialect, formatted.sql));
  };
  verify(pg, "SELECT CAST('2026-12-04 08:00' AS timestamp(2)) at time zone 'UTC'",
        TypeFamily::Timestamp, TimeZoneKind::With);
  verify(pg, "SELECT TIMESTAMP WITH TIME ZONE '2026-12-04 08:00+08' AT TIME ZONE INTERVAL '+02:00'",
        TypeFamily::Timestamp, TimeZoneKind::Without);
  verify(pg, "SELECT DATE '2026-12-04' AT TIME ZONE 'UTC'", TypeFamily::Timestamp, TimeZoneKind::Without);
  verify(pg, "SELECT TIME '08:00' at local", TypeFamily::Time, TimeZoneKind::With);
  verify(pg, "SELECT '2026-12-04' AT LOCAL", TypeFamily::Timestamp, TimeZoneKind::Without);
  verify(pg, "SELECT TIMESTAMP '2026-12-04 08:00' AT TIME ZONE 'UTC' AT TIME ZONE 'Asia/Shanghai'",
        TypeFamily::Timestamp, TimeZoneKind::Without);
  verify(ms, "SELECT CAST('2026-12-04T08:00:00' AS datetime2(2)) at time zone CONCAT('U','TC')",
        TypeFamily::Timestamp, TimeZoneKind::With, 2);
  verify(ms, "SELECT CAST('2026-12-04' AS datetime) + 1 AT TIME ZONE 'UTC'",
        TypeFamily::Timestamp, TimeZoneKind::With, 3);
  verify(ms, "SELECT CAST('2026-12-04' AS smalldatetime) AT TIME ZONE 'UTC'", TypeFamily::Timestamp, TimeZoneKind::With, 0);
  verify(ms, "SELECT CURRENT_TIMESTAMP AT TIME ZONE 'UTC'", TypeFamily::Timestamp, TimeZoneKind::With, 3);
  verify(ms, "SELECT NULL AT TIME ZONE 'UTC'", TypeFamily::Timestamp, TimeZoneKind::With, 7);
  verify(ora, "SELECT CAST(TIMESTAMP '2026-12-04 08:00:00.12' AS TIMESTAMP(2)) at local FROM dual",
        TypeFamily::Timestamp, TimeZoneKind::With, 2);
  verify(ora, "SELECT (SYSTIMESTAMP AT TIME ZONE DBTIMEZONE) AT TIME ZONE SESSIONTIMEZONE FROM dual",
        TypeFamily::Timestamp, TimeZoneKind::With);

  for (const auto &[dialect, sql] : std::vector<std::pair<Dialect,std::string>>{
      {pg,"SELECT 7 AT TIME ZONE 'UTC'"}, {pg,"SELECT NOW() AT TIME ZONE 7"},
      {pg,"SELECT CAST('2026-12-04' AS text) AT TIME ZONE 'UTC'"},
      {ms,"SELECT CAST('2026-12-04' AS date) AT TIME ZONE 'UTC'"},
      {ms,"SELECT GETDATE() AT TIME ZONE CAST('UTC' AS text)"},
      {ora,"SELECT DATE '2026-12-04' AT LOCAL FROM dual"},
      {ora,"SELECT SYSTIMESTAMP AT TIME ZONE 7 FROM dual"},
      {ora,"SELECT SYSTIMESTAMP AT TIME ZONE 'UTC' AT LOCAL FROM dual"}})
    CHECK(has(*compile(dialect,sql), DiagnosticCode::InvalidQueryShape));
  LanguageOptions legacy;
  legacy.postgresMajor = 16;
  legacy.sqlServerMajor = 12;
  CHECK(has(*compile(pg,"SELECT NOW() AT LOCAL",legacy), DiagnosticCode::UnsupportedVersion));
  CHECK(has(*compile(ms,"SELECT GETDATE() AT TIME ZONE 'UTC'",legacy), DiagnosticCode::UnsupportedVersion));
  ConversionOptions conversion;
  conversion.targetLanguage = legacy;
  const auto downgraded = convertSql(pg,pg,"SELECT NOW() AT LOCAL, TIMESTAMP '2026-12-04 08:00' AT LOCAL AS zoned",conversion);
  CHECK(downgraded.ok() && downgraded.changes.size() >= 2 &&
        downgraded.sql.find("AS TIMESTAMP WITHOUT TIME ZONE") != std::string::npos &&
        downgraded.sql.find("AS TIMESTAMP WITH TIME ZONE") != std::string::npos);
  CHECK(!convertSql(pg,pg,"SELECT TIME '08:00' AT LOCAL",conversion).ok());
  CHECK(!convertSql(pg,pg,"SELECT unresolved_value AT LOCAL FROM unknown_table",conversion).ok());
  const auto returning = convertSql(pg,pg,"INSERT INTO items(id) VALUES(1) RETURNING NOW() AT LOCAL",conversion);
  CHECK(returning.ok() && returning.sql.find("AS \"timezone\"") != std::string::npos);
  CHECK(!convertSql(ms,pg,"SELECT GETDATE() AT TIME ZONE 'UTC'").ok());
  success(*compile(pg,"SELECT s.timezone FROM (SELECT NOW() AT TIME ZONE 'UTC') AS s"));
}
void mySqlUtcCast() {
  constexpr auto dialect = Dialect::MySQL;
  MemoryCatalog catalog;
  auto column = [&](const char *name, const char *type) {
    const auto known = std::make_shared<const SqlType>(*catalogTypeFromText(dialect, type));
    return ColumnDefinition{name, valueCategory(*known), known};
  };
  catalog.tables.push_back({"app", "", "events", {column("received", "timestamp(6)"), column("scheduled", "datetime(6)")}});
  const NameResolutionContext names{"app", "", dialect};
  const std::string sql = "SELECT CAST(t.received at time zone interval '+00:00' AS DATETIME(4)) AS utc "
                          "FROM events t;";
  const auto parsed = compile(dialect, sql, {}, &catalog, names);
  success(*parsed);
  const auto &cast = projection(*parsed);
  CHECK(cast.kind == ExprKind::AtTimeZone && cast.castType && cast.operands.size() == 2);
  CHECK(cast.value == "AT TIME ZONE INTERVAL" && parsed->model.types.get(cast.sqlType).precision == 4);
  const auto &input = parsed->model.front().expressions.at(cast.operands.front());
  CHECK(input.binding.has_value());
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("AT TIME ZONE INTERVAL") != std::string::npos);
  const auto generated = generateSql(parsed->model, dialect);
  CHECK(generated.ok() && generated.sql.find(" AT TIME ZONE INTERVAL '+00:00' AS DATETIME(4)") != std::string::npos);
  success(*compile(dialect, generated.sql, {}, &catalog, names));
  success(*compile(dialect, "SELECT CAST(TIMESTAMP '2026-12-04 08:00:00' AT TIME ZONE 'UTC' AS DATETIME)"));
  success(*compile(dialect, "SELECT CAST(NULL AT TIME ZONE '+00:00' AS DATETIME)"));
  CHECK(has(*compile(dialect, "SELECT CAST(scheduled AT TIME ZONE '+00:00' AS DATETIME) FROM events",
                     {}, &catalog, names), DiagnosticCode::InvalidQueryShape));
  LanguageOptions old;
  old.mySqlVersion = parseMySqlVersion("8.0.21");
  CHECK(has(*compile(dialect, sql, old, &catalog, names), DiagnosticCode::UnsupportedVersion));
  CHECK(has(*compile(Dialect::TiDB, sql), DiagnosticCode::UnsupportedSyntax));
  CHECK(!compile(dialect, "SELECT received AT TIME ZONE '+00:00' FROM events")->ok());
  CHECK(!convertSql(dialect, Dialect::PostgreSQL, sql).ok());
}
void compatibleTimeZones() {
  constexpr auto dialect = Dialect::PostgreSQL;
  for (const auto extension : {SqlExtension::YugabyteDb, SqlExtension::DuckDb}) {
    const bool duckDb = extension == SqlExtension::DuckDb;
    LanguageOptions language;
    language.extension = extension;
    const std::string sql = "SELECT DATE '2026-12-04' AT TIME ZONE 'UTC'";
    const auto compiled = compile(dialect, sql, language);
    success(*compiled);
    const auto &type = compiled->model.types.get(projection(*compiled).sqlType);
    CHECK(type.family == TypeFamily::Timestamp && type.timeZone == (duckDb ? TimeZoneKind::With : TimeZoneKind::Without));
    CHECK(compiled->model.front().projections.front().alias == (duckDb ? "" : "timezone"));
    const auto generated = generateSql(compiled->model, DialectProfile{dialect, extension});
    if (!generated.ok()) throw std::runtime_error(generated.diagnostics.front().message);
    success(*compile(dialect, generated.sql, language));
    CHECK(!generateSql(compiled->model, dialect).ok());
    CHECK(has(*compile(dialect,"SELECT CURRENT_TIMESTAMP AT LOCAL",language), DiagnosticCode::UnsupportedSyntax));
    const auto nullZone = compile(dialect,"SELECT NULL AT TIME ZONE 'UTC'",language);
    success(*nullZone);
    CHECK(nullZone->model.types.get(projection(*nullZone).sqlType).family ==
          (duckDb ? TypeFamily::Time : TypeFamily::Timestamp));
    for (const auto *example : {"SELECT TIME '08:00' AT TIME ZONE 'UTC'",
             "SELECT TIMESTAMP '2026-12-04 08:00:00' AT TIME ZONE INTERVAL '1 hour'",
             "SELECT '2026-12-04 08:00:00' AT TIME ZONE 'UTC'"})
      CHECK(has(*compile(dialect,example,language), DiagnosticCode::InvalidQueryShape) == duckDb);
    if (duckDb)
      CHECK(has(*compile(dialect,"SELECT TIMESTAMP '2026-12-04' AT TIME ZONE '+05:00'",language),
                DiagnosticCode::InvalidQueryShape));
  }
  LanguageOptions cockroach;
  cockroach.extension = SqlExtension::CockroachDb;
  const auto text = compile(dialect,"SELECT CAST('2026-12-04' AS varchar) AT TIME ZONE 'UTC'",cockroach);
  success(*text);
  CHECK(text->model.types.get(projection(*text).sqlType).timeZone == TimeZoneKind::Without);
  const auto nullZone = compile(dialect,"SELECT CURRENT_TIMESTAMP AT TIME ZONE NULL",cockroach);
  success(*nullZone);
  CHECK(nullZone->model.types.get(projection(*nullZone).sqlType).family == TypeFamily::Null);
  CHECK(has(*compile(dialect,"SELECT DATE '2026-12-04' AT TIME ZONE 'UTC'",cockroach), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(dialect,"SELECT CURRENT_TIMESTAMP AT TIME ZONE INTERVAL '1 hour'",cockroach), DiagnosticCode::InvalidQueryShape));
}
void openGaussTimeZones() {
  constexpr auto pg = Dialect::PostgreSQL;
  const DialectProfile profile{pg, SqlExtension::OpenGauss};
  LanguageOptions language;
  language.extension = profile.extension;
  language.openGaussVersion = parseEngineVersion("5.0.3");
  const std::string source = "SELECT DATE '2026-12-04' AT TIME ZONE 'UTC', "
      "CAST('2026-12-04' AS text) AT TIME ZONE 'UTC', "
      "TIMESTAMP '2026-12-04' AT TIME ZONE 3, "
      "TIMESTAMPTZ '2026-12-04 08:00:00+08' AT TIME ZONE INTERVAL '1 hour', "
      "TIME '08:00:00' AT TIME ZONE 'UTC', CURRENT_DATE AT TIME ZONE 'UTC', "
      "CURRENT_TIMESTAMP AT TIME ZONE 'UTC', NOW() AT TIME ZONE 'UTC'";
  const auto unknown = compile(pg, source, language);
  success(*unknown);
  CHECK(unknown->model.types.get(projection(*unknown).sqlType).timeZone == TimeZoneKind::Unknown);
  CHECK(unknown->model.types.get(projection(*unknown, 6).sqlType).timeZone == TimeZoneKind::Unknown);
  for (const auto mode : {OpenGaussMode::Oracle, OpenGaussMode::MySql, OpenGaussMode::Teradata,
                          OpenGaussMode::PostgreSql}) {
    language.openGaussMode = mode;
    const auto compiled = compile(pg, source, language);
    success(*compiled);
    const auto type = [&](std::size_t index) -> const SqlType & {
      return compiled->model.types.get(projection(*compiled, index).sqlType);
    };
    CHECK(type(0).timeZone == (mode == OpenGaussMode::Oracle ? TimeZoneKind::With : TimeZoneKind::Without));
    CHECK(type(1).timeZone == TimeZoneKind::With && type(2).timeZone == TimeZoneKind::With);
    CHECK(type(3).timeZone == TimeZoneKind::Without);
    CHECK(type(4).family == TypeFamily::Time && type(4).timeZone == TimeZoneKind::With);
    CHECK(type(5).timeZone == TimeZoneKind::Without);
    CHECK(type(6).timeZone == (mode == OpenGaussMode::MySql ? TimeZoneKind::With : TimeZoneKind::Without));
    CHECK(type(7) == type(6));
    CHECK(compiled->model.front().projections.front().alias == "timezone");
    const auto emitted = generateSql(compiled->model, profile);
    CHECK(emitted.ok());
    success(*compile(pg, emitted.sql, language));
    CHECK(!generateSql(compiled->model, pg).ok());
    FormatOptions format;
    format.language = language;
    const auto formatted = formatSql(pg, source, {}, format);
    CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("AT TIME ZONE") != std::string::npos);
    success(*compile(pg, formatted.sql, language));
    const auto numericOperand = compile(pg, "SELECT 20261204 AT TIME ZONE 'UTC'", language);
    CHECK(numericOperand->ok() == (mode == OpenGaussMode::MySql));
    CHECK(has(*compile(pg, "SELECT CAST(20261204 AS DOUBLE PRECISION) AT TIME ZONE 'UTC'", language),
              DiagnosticCode::InvalidQueryShape));
    CHECK(has(*compile(pg, "SELECT CURRENT_TIMESTAMP AT TIME ZONE TRUE", language), DiagnosticCode::InvalidQueryShape));
    CHECK(has(*compile(pg, "SELECT CURRENT_TIMESTAMP AT LOCAL", language), DiagnosticCode::UnsupportedSyntax));
  }
}
void h2TimeZones() {
  constexpr auto h2 = Dialect::H2;
  LanguageOptions language;
  language.nativeProductVersion = parseEngineVersion("2.3.232");
  const std::string source = "SELECT CAST('2026-12-04 08:00:00.123456789' AS TIMESTAMP(9)) AT TIME ZONE 'UTC' AS ts, "
      "TIME '08:00:00' AT LOCAL AS tm, TIMESTAMP '2026-12-04 08:00:00' AT TIME ZONE 1 + 2 AS calc, "
      "TIMESTAMP '2026-12-04 08:00:00' AT TIME ZONE INTERVAL -'2:30' HOUR(11) TO MINUTE AS shifted";
  auto compiled = compile(h2, source, language);
  success(*compiled);
  const auto type = [&](std::size_t index) -> const SqlType & {
    return compiled->model.types.get(projection(*compiled, index).sqlType);
  };
  CHECK(type(0).family == TypeFamily::Timestamp && type(0).timeZone == TimeZoneKind::With && type(0).precision == 9);
  CHECK(type(1).family == TypeFamily::Time && type(1).timeZone == TimeZoneKind::With);
  const auto &query = compiled->model.front();
  CHECK(query.expressions.at(projection(*compiled, 2).operands.back()).kind == ExprKind::Binary);
  const auto &interval = query.expressions.at(projection(*compiled, 3).operands.back());
  CHECK(interval.interval && interval.value == "-2:30" && interval.interval->leadingPrecision == 11);
  const auto emitted = generateSql(compiled->model, h2);
  CHECK(emitted.ok());
  success(*compile(h2, emitted.sql, language));
  FormatOptions options;
  options.language = language;
  const auto formatted = formatSql(h2, source, {}, options);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compile(h2, formatted.sql, language));
  success(*compile(h2, "SELECT CAST(INTERVAL '5.12' SECOND(12,3) AS INTERVAL SECOND(12,3))", language));
  CHECK(has(*compile(h2, "SELECT CURRENT_DATE AT TIME ZONE 'UTC'", language), DiagnosticCode::InvalidQueryShape));
  const auto clock = compile(h2, "SELECT CURRENT_TIME(9) AT LOCAL, CURRENT_TIMESTAMP AT LOCAL", language);
  success(*clock);
  CHECK(clock->model.types.get(projection(*clock).sqlType).precision == 9);
  CHECK(clock->model.types.get(projection(*clock, 1).sqlType).precision == 6);
  CHECK(has(*compile(h2, "SELECT NULL AT LOCAL", language), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(h2, "SELECT TIMESTAMP '2026-12-04' AT TIME ZONE INTERVAL '1' MONTH", language), DiagnosticCode::InvalidQueryShape));
  auto old = language;
  old.nativeProductVersion = parseEngineVersion("1.4.197");
  CHECK(has(*compile(h2, "SELECT CURRENT_TIMESTAMP AT LOCAL", old), DiagnosticCode::UnsupportedVersion));
  ConversionOptions crossing;
  crossing.language.nativeProductVersion = parseEngineVersion("2.1.214");
  crossing.targetLanguage = language;
  const std::string zoned = "SELECT TIMESTAMP WITH TIME ZONE '2026-12-04 08:00:00+00' AT LOCAL";
  CHECK(!convertSql(h2, h2, zoned, crossing).ok());
  CHECK(convertSql(h2, h2, "SELECT TIMESTAMP '2026-12-04 08:00:00' AT LOCAL", crossing).ok());
  crossing.language.nativeProductVersion = parseEngineVersion("2.2");
  CHECK(!convertSql(h2, h2, zoned, crossing).ok());
  crossing.language.nativeProductVersion = parseEngineVersion("2.2.220");
  CHECK(convertSql(h2, h2, zoned, crossing).ok());

  std::string nested = "SELECT TIMESTAMP '2026-12-04' ";
  for (int i = 0; i < 512; ++i) nested += "AT TIME ZONE TIMESTAMP '2026-12-04' ";
  nested += "AT TIME ZONE 'UTC'";
  auto limited = language;
  limited.limits.nesting = 96;
  CHECK(has(*compile(h2, nested, limited), DiagnosticCode::ResourceLimit));
}
void mySqlOrderedRoutineSet() {
  const std::string prefix = "CREATE PROCEDURE set_pair(IN seed INT) BEGIN "
      "DECLARE first_value INT DEFAULT seed; DECLARE second_value INT; ";
  const std::string body = "SET first_value = seed+1, @saved = first_value, "
      "second_value := IF(first_value>0,first_value,seed); SELECT second_value; END;";
  for (const auto dialect : {Dialect::MySQL, Dialect::MariaDB}) {
    const auto routine = compileRoutine(dialect, prefix + body);
    CHECK(routine.ok());
    const auto group = std::find_if(routine.ast.nodes.begin(), routine.ast.nodes.end(), [](const auto &node) {
      return node.kind == ProceduralKind::MySqlSetAssignments;
    });
    CHECK(group != routine.ast.nodes.end() && group->children.size() == 3);
    const auto first = routine.ast.nodes.at(group->children.front()).target;
    CHECK(first && routine.ast.symbols[first].name == "first_value");
    for (std::size_t i = 1; i < group->children.size(); ++i) {
      const auto &item = routine.model.nodes.at(group->children[i]);
      CHECK(!item.code.empty() && item.syntax.origin.begin > group->origin.begin);
      const auto &query = item.code.at(item.code.roots.front() - 1);
      CHECK(std::any_of(query.expressions.begin(), query.expressions.end(), [&](const auto &expression) {
        return expression.localSymbol == first;
      }));
    }
    const auto generated = convertSql(dialect, dialect, prefix + body);
    CHECK(generated.ok() && checkSqlScript(dialect, generated.sql).ok());
    CHECK(generated.sql.find(", @saved = ") != std::string::npos);
    const auto formatted = formatSql(dialect, prefix + body);
    CHECK(formatted.ok() && formatted.syntaxSupported && checkSqlScript(dialect, formatted.sql).ok());
    const auto missing = compileRoutine(dialect, prefix + "SET first_value=1, absent=first_value; END;");
    CHECK(std::any_of(missing.diagnostics.begin(), missing.diagnostics.end(), [](const auto &diagnostic) {
      return diagnostic.code == DiagnosticCode::UnknownColumn;
    }));
  }
  const auto reset = prefix + "SET seed=9, first_value=DEFAULT, second_value=first_value; END;";
  const auto maria = compileRoutine(Dialect::MariaDB, reset);
  CHECK(maria.ok() && dumpRoutineModel(maria).find("\"mariaDbAssignmentDefault\"") != std::string::npos);
  const auto emitted = convertSql(Dialect::MariaDB, Dialect::MariaDB, reset);
  CHECK(emitted.ok() && emitted.sql.find(" = DEFAULT,") != std::string::npos &&
        checkSqlScript(Dialect::MariaDB, emitted.sql).ok());
  CHECK(!compileRoutine(Dialect::MySQL, reset).ok());
  CHECK(!convertSql(Dialect::MariaDB, Dialect::MySQL, reset).ok());
  CHECK(!compileRoutine(Dialect::MariaDB, prefix + "SET @saved=DEFAULT; END;").ok());
}
void sharedRoutineBindings() {
  constexpr auto dialect = Dialect::MySQL;
  const auto scoped = compileRoutine(dialect, "CREATE PROCEDURE scope_test() BEGIN "
      "DECLARE score SMALLINT DEFAULT 10; SELECT score; "
      "BEGIN DECLARE score BIGINT DEFAULT score; SELECT score; BEGIN SELECT score; END; END; "
      "SELECT score; END;");
  CHECK(scoped.ok());
  std::vector<const ModelStatement *> selects;
  for (const auto &node : scoped.model.nodes)
    if (node.syntax.kind == ProceduralKind::Sql)
      selects.push_back(&node.code.at(node.code.roots.front() - 1));
  CHECK(selects.size() == 4 && selects.front()->context.localScope && selects[1]->context.localScope);
  CHECK(selects.front()->context.localScope == selects.back()->context.localScope);
  CHECK(selects[1]->context.localScope == selects[2]->context.localScope &&
        selects[1]->context.localScope != selects.front()->context.localScope);
  const auto local = [](const ModelStatement &statement) {
    return statement.expressions.at(statement.projections.front().expression).localSymbol;
  };
  const auto outer = local(*selects.front());
  const auto inner = local(*selects[1]);
  CHECK(outer && inner && outer != inner && local(*selects[2]) == inner && local(*selects.back()) == outer);
  const auto init = std::find_if(scoped.model.nodes.begin(), scoped.model.nodes.end(), [&](const auto &node) {
    return node.syntax.kind == ProceduralKind::Declare && node.syntax.target == inner;
  });
  CHECK(init != scoped.model.nodes.end());
  const auto &initializer = init->code.at(init->code.roots.front() - 1);
  CHECK(!initializer.context.localScope && local(initializer) == outer);

  std::string source = "CREATE PROCEDURE many_locals() BEGIN ";
  for (int i = 0; i < 512; ++i) source += "DECLARE v" + std::to_string(i) + " BIGINT; ";
  for (int i = 0; i < 128; ++i) source += "SET v" + std::to_string(i+1) + "=v" + std::to_string(i) + "; ";
  const auto many = compileRoutine(dialect, source + "END;");
  CHECK(many.ok());
  std::shared_ptr<const LocalBindingScope> scope;
  int assignments = 0;
  for (const auto &node : many.model.nodes) {
    if (node.syntax.kind != ProceduralKind::Assign) continue;
    const auto &query = node.code.at(node.code.roots.front() - 1);
    const auto &value = query.expressions.at(query.projections.front().expression);
    CHECK(query.context.localSymbols().size() == 512 && query.context.localScope);
    CHECK(value.localSymbol && node.code.types.get(value.sqlType).bits == 64);
    if (!scope) scope = query.context.localScope;
    CHECK(scope == query.context.localScope);
    ++assignments;
  }
  CHECK(assignments == 128);

  constexpr auto mariaDb = Dialect::MariaDB;
  std::string rows = "CREATE PROCEDURE many_locals_with_record() BEGIN "
      "DECLARE rec ROW (counter BIGINT, title VARCHAR(20)); ";
  for (int i = 0; i < 512; ++i) rows += "DECLARE v" + std::to_string(i) + " BIGINT; ";
  for (int i = 0; i < 128; ++i) rows += "SELECT REC.counter, rec.title; ";
  const auto mixed = compileRoutine(mariaDb, rows + "END;");
  CHECK(mixed.ok() && mixed.runtimeDiagnostics.empty());
  scope.reset();
  int reads = 0;
  for (const auto &node : mixed.model.nodes) {
    if (node.syntax.kind != ProceduralKind::Sql) continue;
    const auto &query = node.code.at(node.code.roots.front() - 1);
    CHECK(query.context.localSymbols().size() == 513 && query.context.localScope);
    const auto &count = query.expressions.at(query.projections.front().expression);
    const auto &title = query.expressions.at(query.projections.back().expression);
    CHECK(count.localSymbol == 1 && title.localSymbol == 1 && count.type == ValueType::Integer);
    CHECK(node.code.types.get(title.sqlType).length == 20);
    if (!scope) scope = query.context.localScope;
    CHECK(scope == query.context.localScope);
    ++reads;
  }
  CHECK(reads == 128);
}
void mariaDbRoutineAnchors() {
  constexpr auto dialect = Dialect::MariaDB;
  MemoryCatalog catalog;
  TableDefinition table{"warehouse", "", "ledger",
                        {{"Amount", ValueType::Decimal, std::make_shared<const SqlType>(
                             *catalogTypeFromText(dialect, "decimal(9,3)"))},
                         {"internal", ValueType::Integer, std::make_shared<const SqlType>(
                             *catalogTypeFromText(dialect, "smallint unsigned"))}}, true, true};
  table.columns.back().hidden = true;
  catalog.tables.push_back(table);
  table.database = "app";
  table.columns.front().sqlType = std::make_shared<const SqlType>(*catalogTypeFromText(dialect, "decimal(20,7)"));
  catalog.tables.push_back(table);
  const NameResolutionContext names{"app", "", dialect};
  const std::string source = "CREATE PROCEDURE warehouse.inspect_ledger() BEGIN "
      "DECLARE rec ROW TYPE OF ledger; DECLARE price TYPE OF ledger.amount; "
      "SELECT Amount, internal INTO rec FROM ledger; SET rec.AMOUNT=7.500; "
      "SELECT price, REC.amount, rec.internal; END;";
  const auto parsed = compileRoutine(dialect, source, {}, &catalog, names);
  if (!parsed.ok()) throw std::runtime_error(parsed.diagnostics.front().message);
  CHECK(parsed.runtimeDiagnostics.empty());
  const auto record = parsed.records.at(1);
  CHECK(record && record->database == "warehouse" && record->columns.size() == 2 && record->columns.back().hidden);
  const auto select = std::find_if(parsed.model.nodes.begin(), parsed.model.nodes.end(), [](const auto &node) {
    return !node.code.empty() && node.code.front().projections.size() == 3;
  });
  CHECK(select != parsed.model.nodes.end());
  const auto &query = select->code.front();
  const auto type = [&](std::size_t ordinal) -> const SqlType & {
    return select->code.types.get(query.expressions.at(query.projections.at(ordinal).expression).sqlType);
  };
  CHECK(type(0).precision == 9 && type(0).scale == 3 && type(1).precision == 9 && type(1).scale == 3);
  CHECK(type(2).bits == 16 && type(2).unsignedInteger == true);
  CHECK(dumpRoutineModel(parsed).find("\"typeAnchor\":\"ROW TYPE OF\"") != std::string::npos);
  const std::string star = "CREATE PROCEDURE warehouse.all_ledger() BEGIN "
      "DECLARE rec ROW TYPE OF ledger; SELECT * INTO rec FROM ledger; END;";
  const auto width = compileRoutine(dialect, star, {}, &catalog, names);
  CHECK(width.ok() && width.runtimeDiagnostics.size() == 1 &&
        width.runtimeDiagnostics.front().message.find("output width") != std::string::npos);
  const auto converted = convertSql(dialect, dialect, source);
  CHECK(converted.ok() && converted.sql.find("ROW TYPE OF ") != std::string::npos);
  CHECK(checkSqlScript(dialect, converted.sql, {}, &catalog, names).ok());
  CHECK(!convertSql(dialect, Dialect::MySQL, source).ok());
  const std::string oneField = "CREATE PROCEDURE warehouse.read_field() BEGIN "
      "DECLARE rec ROW TYPE OF ledger; SELECT 7 INTO rec.Amount; END;";
  const std::string twoFields = "CREATE PROCEDURE warehouse.read_field() BEGIN "
      "DECLARE rec ROW TYPE OF ledger; SELECT 7, 9 INTO rec.Amount; END;";
  LanguageOptions versions;
  versions.mariaDbVersion = {11, 4};
  CHECK(!compileRoutine(dialect, oneField, versions, &catalog, names).ok());
  versions.mariaDbVersion = {12, 3};
  CHECK(compileRoutine(dialect, oneField, versions, &catalog, names).ok());
  ConversionOptions versioned;
  versioned.language = versions;
  versioned.targetLanguage = versions;
  const auto nativeOne = convertSql(dialect, dialect, oneField, versioned);
  CHECK(nativeOne.ok() && checkSqlScript(dialect, nativeOne.sql, versions, &catalog, names).ok());
  versions.mariaDbVersion = {13, 0};
  CHECK(!compileRoutine(dialect, oneField, versions, &catalog, names).runtimeDiagnostics.empty());
  CHECK(compileRoutine(dialect, twoFields, versions, &catalog, names).ok());
  versioned.language = versions;
  versioned.targetLanguage = versions;
  CHECK(convertSql(dialect, dialect, twoFields, versioned).ok());
}
void mariaDbOracleRoutineScope() {
  constexpr auto dialect = Dialect::MariaDB;
  LanguageOptions options;
  options.extension = SqlExtension::MariaDbOracle;
  options.mariaDbVersion = {11, 8};
  const std::string source =
      "CREATE FUNCTION scoped_amount(p NUMBER) RETURN NUMBER AS "
      "  CURSOR amounts(value DECIMAL(12,2)) IS SELECT value AS amount; "
      "  amount_row amounts%ROWTYPE; "
      "  day DATE := CAST('2025-01-01' AS DATE); "
      "  total p%TYPE := p; "
      "BEGIN "
      "  OPEN amounts(total); "
      "  FETCH amounts INTO amount_row; "
      "  CLOSE amounts; "
      "  FOR element IN amounts(amount_row.amount) LOOP "
      "    total := total + element.amount; "
      "  END LOOP; "
      "  RETURN total; "
      "EXCEPTION WHEN TOO_MANY_ROWS THEN RETURN 0; END;";
  const auto parsed = compileRoutine(dialect, source, options);
  if (!parsed.ok()) throw std::runtime_error(parsed.diagnostics.front().message);
  if (!parsed.runtimeDiagnostics.empty()) throw std::runtime_error(parsed.runtimeDiagnostics.front().message);
  CHECK(parsed.ast.extension == SqlExtension::MariaDbOracle);
  const auto &symbols = parsed.ast.symbols;
  const auto &cursor = parsed.ast.cursors.at(1);
  CHECK(cursor.name == "amounts" && cursor.parameters.size() == 1);
  CHECK(symbols.at(cursor.parameters.front().symbol).kind == SymbolKind::CursorParameter);
  const auto record = std::find_if(symbols.begin(), symbols.end(), [](const auto &symbol) {
    return symbol.name == "amount_row";
  });
  CHECK(record != symbols.end() && record->typeCursor == cursor.id);
  CHECK(parsed.records.at(record->id)->columns.size() == 1);
  const auto &precision = *parsed.records.at(record->id)->columns.front().sqlType;
  CHECK(precision.precision == 12 && precision.scale == 2);
  const auto loop = std::find_if(parsed.model.nodes.begin(), parsed.model.nodes.end(), [](const auto &node) {
    return node.syntax.kind == ProceduralKind::QueryForSource;
  });
  CHECK(loop != parsed.model.nodes.end() && loop->syntax.cursor->cursor == cursor.id);
  CHECK(parsed.queryLoopRecords.at(loop->syntax.loopBodyScope).second->columns.front().name == "amount");
  const auto handler = std::find_if(parsed.model.nodes.begin(), parsed.model.nodes.end(), [](const auto &node) {
    return node.syntax.kind == ProceduralKind::ExceptionHandler;
  });
  CHECK(handler != parsed.model.nodes.end());
  CHECK(handler->syntax.conditions.front().errorCode == 1172);
  auto invalid = source;
  invalid.replace(invalid.find("element.amount"), std::string_view("element.amount").size(), "element.missing");
  const auto unknown = compileRoutine(dialect, invalid, options);
  CHECK(std::any_of(unknown.diagnostics.begin(), unknown.diagnostics.end(), [](const auto &error) {
    return error.code == DiagnosticCode::UnknownColumn && error.message.find("record: missing") != std::string::npos;
  }));
  CHECK(!compileRoutine(dialect, source).ok());
}
void routineScopeLookupPrecedence() {
  const auto shadowed = compileRoutine(Dialect::MariaDB,
      "CREATE PROCEDURE scope_fixture() BEGIN DECLARE seed INT; "
      "BEGIN DECLARE seed BIGINT; DECLARE inner_copy TYPE OF seed; END; "
      "BEGIN DECLARE outer_copy TYPE OF SEED; END; END;");
  CHECK(shadowed.ok());
  const auto &symbols = shadowed.ast.symbols;
  CHECK(symbols.size() == 5 && symbols.at(3).name == "inner_copy" && symbols.at(3).typeSource == 2);
  CHECK(symbols.at(4).name == "outer_copy" && symbols.at(4).typeSource == 1);
  const auto duplicate = compileRoutine(Dialect::SQLServer,
      "CREATE PROCEDURE dbo.scope_fixture AS BEGIN DECLARE @seed int; BEGIN DECLARE @seed bigint; END; END;");
  CHECK(!duplicate.ok() && std::any_of(duplicate.diagnostics.begin(), duplicate.diagnostics.end(), [](const auto &error) {
    return error.code == DiagnosticCode::DuplicateAlias;
  }));
  const auto implicit = compileRoutine(Dialect::PostgreSQL,
      "CREATE FUNCTION scope_fixture(found integer) RETURNS boolean LANGUAGE plpgsql "
      "AS $$ DECLARE saved found%TYPE; BEGIN RETURN saved; END $$;");
  CHECK(implicit.ok());
  const auto &saved = implicit.ast.symbols.back();
  CHECK(saved.name == "saved" && saved.typeSource &&
        implicit.ast.symbols.at(saved.typeSource).kind == SymbolKind::Implicit);
}
void mariaDbExplicitRowShapes() {
  constexpr auto dialect = Dialect::MariaDB;
  const std::string source = "CREATE PROCEDURE shape_fixture(input_row ROW (units SMALLINT UNSIGNED)) "
      "BEGIN DECLARE item ROW (Caption VARCHAR(12) CHARACTER SET utf8mb4 COLLATE utf8mb4_bin, Price DECIMAL(9,3)); "
      "DECLARE copied TYPE OF item; SET copied = ROW('example', 1.2346); "
      "SELECT input_row.UNITS, copied.caption, copied.PRICE; END;";
  const auto parsed = compileRoutine(dialect, source);
  CHECK(parsed.ok() && parsed.runtimeDiagnostics.empty());
  CHECK(parsed.records.size() == 3 && parsed.records.at(2) == parsed.records.at(3));
  const auto shape = parsed.records.at(2);
  CHECK(shape && shape->columns.size() == 2 && shape->columns.front().name == "Caption");
  CHECK(shape->columns.front().sqlType->characterSet == std::vector<std::string>{"utf8mb4"});
  CHECK(shape->columns.front().sqlType->collation == std::vector<std::string>{"utf8mb4_bin"});
  CHECK(shape->columns.back().sqlType->precision == 9 && shape->columns.back().sqlType->scale == 3);
  const auto roundTrip = convertSql(dialect, dialect, source);
  CHECK(roundTrip.ok() && checkSqlScript(dialect, roundTrip.sql).ok());
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.ok() && formatted.syntaxSupported && checkSqlScript(dialect, formatted.sql).ok());
  CHECK(!convertSql(dialect, Dialect::MySQL, source).ok());
  const std::string result = "CREATE FUNCTION row_fixture() RETURNS ROW (n INT, amount DECIMAL(9,3)) "
      "DETERMINISTIC RETURN ROW(7,1.2346);";
  ConversionOptions versions;
  versions.language.mariaDbVersion = {12, 3};
  versions.targetLanguage = versions.language;
  CHECK(compileRoutine(dialect, result, versions.language).ast.mariaDbRowResult);
  CHECK(convertSql(dialect, dialect, result, versions).ok());
  versions.targetLanguage->mariaDbVersion = {11, 4};
  CHECK(!convertSql(dialect, dialect, result, versions).ok());
}
void embeddedSqlLocalBindingsSurviveMacroScope() {
  constexpr auto dialect = Dialect::PostgreSQL;
  LanguageOptions language;
  language.extension = SqlExtension::DuckDb;
  NameResolutionContext names{"app", "main", dialect};
  names.locals = {
      {{"Written_Value"}, 51, ValueType::Integer},
      {{"written_value"}, 52, ValueType::String}};
  const auto compiled = compile(dialect,
      "SELECT written_value; CREATE MACRO scoped(written_value) AS written_value + 1; SELECT WRITTEN_VALUE;",
      language, nullptr, names);
  success(*compiled);
  CHECK(compiled->model.roots.size() == 3);
  for (const auto index : {0u, 2u}) {
    const auto &query = compiled->model.at(compiled->model.roots.at(index) - 1);
    const auto &binding = query.expressions.at(query.projections.front().expression);
    CHECK(binding.localSymbol == 51 && binding.type == ValueType::Integer);
  }
  const auto &macro = compiled->model.at(compiled->model.roots.at(1) - 1);
  const auto &body = compiled->model.at(macro.source - 1);
  const auto &value = body.expressions.at(body.projections.front().expression);
  CHECK(body.expressions.at(value.operands.front()).localSymbol == 1);
}
void mariaDbSequenceValues() {
  constexpr auto dialect = Dialect::MariaDB;
  const std::string source = "SELECT NEXT VALUE FOR app.invoice_seq, PREVIOUS VALUE FOR app.invoice_seq, "
      "NEXTVAL(invoice_seq), LASTVAL(invoice_seq), SETVAL(invoice_seq,-7,FALSE);";
  const auto result = compile(dialect, source);
  success(*result);
  for (std::size_t i = 0; i < 5; ++i) {
    const auto &value = projection(*result, i);
    CHECK(value.kind == ExprKind::SequenceValue && value.routineVolatility == FunctionVolatility::Volatile);
    const auto &type = result->model.types.get(value.sqlType);
    CHECK(type.family == TypeFamily::Integer && type.bits == 64 && type.unsignedInteger == false);
    CHECK(type.nullability == Nullability::Nullable);
  }
  CHECK(projection(*result).name == (std::vector<std::string>{"app", "invoice_seq"}));
  const auto sql = generateSql(result->model, dialect);
  CHECK(sql.ok() && sql.sql.find("SETVAL(`invoice_seq`, -7, FALSE)") != std::string::npos);
  success(*compile(dialect, sql.sql));
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compile(dialect, formatted.sql));
  CHECK(!convertSql(dialect, Dialect::PostgreSQL, source).ok());
  CHECK(!convertSql(dialect, Dialect::MySQL, source).ok());
  LanguageOptions legacy;
  legacy.mariaDbVersion = {10, 2};
  CHECK(has(*compile(dialect, source, legacy), DiagnosticCode::UnsupportedVersion));
  ConversionOptions conversion;
  conversion.targetLanguage = legacy;
  const auto downgraded = convertSql(dialect, dialect, source, conversion);
  CHECK(!downgraded.ok() && downgraded.diagnostics.front().code == DiagnosticCode::UnsupportedVersion);
}
void mariaDbSequenceDdl() {
  constexpr auto dialect = Dialect::MariaDB;
  LanguageOptions language;
  language.mariaDbVersion = {13, 0};
  const std::string source = "CREATE OR REPLACE SEQUENCE app.invoice_seq START=10 AS SMALLINT SIGNED "
      "MINVALUE=1 MAXVALUE=999 INCREMENT=3 NOCACHE ENGINE=InnoDB COMMENT='invoice range'; "
      "ALTER SEQUENCE IF EXISTS app.invoice_seq RESTART WITH 25;";
  const auto result = compile(dialect, source, language);
  success(*result);
  const auto &ddl = *result->model.front().ddl;
  CHECK(ddl.mariaDbSequenceType && ddl.mariaDbSequenceType->name == std::vector<std::string>{"SMALLINT"});
  CHECK(ddl.mariaDbSequenceType->modifiers == std::vector<std::string>{"SIGNED"});
  CHECK(ddl.engine == "InnoDB" && ddl.tableComment == "invoice range");
  CHECK(result->model.at(1).ddl->sequenceOptions.front().first == SequenceOptionKind::Restart);
  const auto generated = generateSql(result->model, dialect);
  CHECK(generated.ok() && generated.sql.find("AS SMALLINT SIGNED") != std::string::npos);
  CHECK(generated.sql.find("NOCACHE ENGINE=") != std::string::npos);
  CHECK(generated.sql.find("RESTART WITH 25") != std::string::npos);
  success(*compile(dialect, generated.sql, language));
  ConversionOptions conversion;
  conversion.language = language;
  auto older = language;
  older.mariaDbVersion = {11, 4};
  conversion.targetLanguage = older;
  CHECK(!convertSql(dialect, dialect, source, conversion).ok());
  CHECK(!convertSql(dialect, Dialect::MySQL, source, conversion).ok());
}
void mariaDbSequenceContextTypes() {
  constexpr auto dialect = Dialect::MariaDB;
  LanguageOptions language;
  language.mariaDbVersion = {13, 0};
  const NameResolutionContext names{"app", "app", dialect};
  MemoryCatalog catalog;
  catalog.objects.push_back({CatalogObjectKind::Sequence, "app", "app", "cached_seq", {}, "smallint unsigned"});
  const auto result = compile(dialect,
      "SELECT NEXTVAL(cached_seq); CREATE SEQUENCE IF NOT EXISTS cached_seq AS INT; "
      "SELECT LASTVAL(cached_seq); "
      "CREATE SEQUENCE local_seq AS TINYINT UNSIGNED; SELECT NEXT VALUE FOR local_seq; "
      "ALTER SEQUENCE local_seq AS INTEGER SIGNED; SELECT PREVIOUS VALUE FOR local_seq; "
      "DROP SEQUENCE local_seq; SELECT NEXTVAL(local_seq); "
      "CREATE SEQUENCE IF NOT EXISTS conditional_seq AS TINYINT UNSIGNED; SELECT NEXTVAL(conditional_seq); ",
      language, &catalog, names);
  success(*result);
  const auto type = [&](std::size_t statement) -> const SqlType & {
    const auto &query = result->model.queries.at(result->model.roots.at(statement) - 1);
    return result->model.types.get(query.expressions.at(query.projections.front().expression).sqlType);
  };
  for (const auto index : {0u, 2u, 4u, 6u, 8u, 10u})
    CHECK(type(index).family == TypeFamily::Integer && type(index).bits == 64);
  CHECK(type(0).unsignedInteger == true && type(2).unsignedInteger == true);
  CHECK(type(4).unsignedInteger == true);
  CHECK(type(6).unsignedInteger == false);
  CHECK(!type(8).unsignedInteger && !type(10).unsignedInteger);
}
void openGaussProfileAndCompatibility() {
  const auto profile = parseDialectProfile("openGauss");
  CHECK(profile && profile->dialect == Dialect::PostgreSQL && profile->extension == SqlExtension::OpenGauss);
  CHECK(dialectProfileName(*profile) == "opengauss");
  CHECK(parseOpenGaussMode("pg") == OpenGaussMode::PostgreSql);
  CHECK(!parseOpenGaussMode("postgres"));
  const std::string text = "SELECT 5 / 2 AS ratio, '' AS empty, TRIM(BOTH 'a' FROM 'aaa') AS trimmed;";
  LanguageOptions language;
  language.extension = profile->extension;
  language.openGaussVersion = parseEngineVersion("5.0.3");
  auto unknown = compile(profile->dialect, text, language);
  success(*unknown);
  CHECK(unknown->model.types.get(projection(*unknown, 1).sqlType).nullability == Nullability::Unknown);
  for (const auto mode : {OpenGaussMode::Oracle, OpenGaussMode::MySql, OpenGaussMode::Teradata,
                          OpenGaussMode::PostgreSql}) {
    language.openGaussMode = mode;
    auto checked = compile(profile->dialect, text, language);
    success(*checked);
    const auto type = [&](std::size_t index) -> const SqlType & {
      return checked->model.types.get(projection(*checked, index).sqlType);
    };
    CHECK(type(0).family == TypeFamily::Floating && type(0).bits == 64);
    CHECK((type(1).family == TypeFamily::Null) == (mode == OpenGaussMode::Oracle));
    CHECK((type(2).nullability == Nullability::Nullable) == (mode == OpenGaussMode::Oracle));
    CHECK(dumpModel(*checked).find("\"dialectProfile\":\"opengauss\"") != std::string::npos);
    CHECK(generateSql(checked->model, *profile).ok());
    CHECK(!generateSql(checked->model, Dialect::PostgreSQL).ok());
    ConversionOptions conversion;
    conversion.language = language;
    conversion.targetLanguage = language;
    CHECK(convertSql(profile->dialect, profile->dialect, text, conversion).ok());
    conversion.targetLanguage->openGaussMode = mode == OpenGaussMode::Oracle
        ? OpenGaussMode::PostgreSql : OpenGaussMode::Oracle;
    CHECK(!convertSql(profile->dialect, profile->dialect, text, conversion).ok());
    conversion.targetLanguage->extension = SqlExtension::None;
    CHECK(!convertSql(profile->dialect, profile->dialect, text, conversion).ok());
  }
  const auto postgres = compile(Dialect::PostgreSQL, text);
  success(*postgres);
  CHECK(postgres->model.types.get(projection(*postgres).sqlType).family == TypeFamily::Integer);
  const auto locked = compile(profile->dialect, "SELECT * FROM sales FOR UPDATE OF sales WAIT 0;", language);
  success(*locked);
  CHECK(locked->model.front().rowLocks.front().waitSeconds == "0");
  const auto emitted = generateSql(locked->model, *profile);
  CHECK(emitted.ok() && emitted.sql.find("WAIT 0") != std::string::npos);
  CHECK(!compile(Dialect::PostgreSQL, "SELECT * FROM sales FOR UPDATE WAIT 0;")->ok());
}
void openGaussDatabaseProperties() {
  constexpr auto dialect = Dialect::PostgreSQL;
  const DialectProfile profile{dialect, SqlExtension::OpenGauss};
  LanguageOptions language;
  language.extension = profile.extension;
  language.openGaussVersion = parseEngineVersion("5.0.3");
  language.openGaussMode = OpenGaussMode::PostgreSql;
  const std::string source = "create database app_b with encoding 'UTF8' dbcompatibility='b' connection limit 15;";
  const auto parsed = compile(dialect, source, language);
  success(*parsed);
  const auto &root = parsed->model.front();
  CHECK(root.transactionEffect == TransactionEffect::ForbiddenInTransaction);
  CHECK(root.ddl && root.ddl->postgresNamespace);
  const auto &option = root.ddl->postgresNamespace->options.at(1);
  CHECK(option.kind == PgDatabaseOptionKind::OpenGaussCompatibility);
  CHECK(std::get<OpenGaussMode>(option.value) == OpenGaussMode::MySql);
  CHECK(parsed->source.slice(option.origin) == "dbcompatibility='b'");
  CHECK(!checkSqlScript(dialect, "BEGIN; " + source + " ROLLBACK;", language).ok());
  const auto emitted = generateSql(parsed->model, profile);
  CHECK(emitted.ok() && emitted.sql.find("DBCOMPATIBILITY 'B'") != std::string::npos);
  success(*compile(dialect, emitted.sql, language));
  FormatOptions formatting;
  formatting.language = language;
  const auto formatted = formatSql(dialect, source, {}, formatting);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("DBCOMPATIBILITY") != std::string::npos);
  CHECK(formatSql(dialect, formatted.sql, {}, formatting).sql == formatted.sql);
  CHECK(!compile(dialect, source)->ok());
  ConversionOptions conversion;
  conversion.language = language;
  conversion.targetLanguage = language;
  conversion.language.openGaussVersion = parseEngineVersion("7.0");
  const auto downgraded = convertSql(dialect, dialect, "CREATE DATABASE IF NOT EXISTS app DBCOMPATIBILITY 'PG';", conversion);
  CHECK(!downgraded.ok() && downgraded.diagnostics.front().code == DiagnosticCode::UnsupportedVersion);
}
void openGaussUpsert() {
  constexpr auto dialect = Dialect::PostgreSQL;
  const DialectProfile profile{dialect, SqlExtension::OpenGauss};
  LanguageOptions language;
  language.extension = profile.extension;
  language.openGaussVersion = parseEngineVersion("5.0.3");
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "public", "stats", {{"id", ValueType::Integer}, {"qty", ValueType::Integer}}});
  catalog.tables.front().primaryKeyKnown = true;
  catalog.tables.front().primaryKey = {"id"};
  const NameResolutionContext names{"app", "public", dialect};
  const std::string insert = "INSERT INTO stats AS s (id, qty) VALUES(1, 2) ON DUPLICATE KEY UPDATE ";
  const auto checked = [&](const std::string &suffix) { return compile(dialect, insert + suffix, language, &catalog, names); };
  for (const auto mode : {OpenGaussMode::Oracle, OpenGaussMode::MySql, OpenGaussMode::Teradata,
                          OpenGaussMode::PostgreSql}) {
    language.openGaussMode = mode;
    const auto source = insert + "qty=VALUES(qty) WHERE qty < 9;";
    const auto parsed = compile(dialect, source, language, &catalog, names);
    success(*parsed);
    const auto &root = parsed->model.front();
    const auto &arm = root.conflicts.front();
    const auto &incoming = root.expressions.at(arm.assignments.front().value);
    CHECK(arm.action == ConflictClause::Action::DuplicateKey && arm.where);
    CHECK(incoming.openGaussIncomingValue && parsed->model.types.get(incoming.sqlType).family == TypeFamily::Integer);
    CHECK(dumpAST(*parsed).find("\"openGaussIncomingValue\":true") != std::string::npos);
    CHECK(dumpModel(*parsed).find("\"openGaussIncomingValue\":true") != std::string::npos);
    const auto emitted = generateSql(parsed->model, profile);
    CHECK(emitted.ok() && emitted.sql.find("VALUES(") != std::string::npos);
    success(*compile(dialect, emitted.sql, language, &catalog, names));
    const auto nothing = checked("NOTHING;");
    success(*nothing);
    CHECK(nothing->model.front().conflicts.front().action == ConflictClause::Action::DuplicateKeyNothing);
    CHECK(!checked("NOTHING RETURNING id;")->syntaxValid);
    CHECK(!compile(dialect, "WITH w AS (SELECT 1) " + source, language)->syntaxValid);
    CHECK(has(*checked("qty=VALUES(unavailable);"), DiagnosticCode::UnknownColumn));
    CHECK(checked("qty=VALUES(qty)+1;")->ok() == (mode == OpenGaussMode::MySql));
    CHECK(checked("id=3;")->ok() == (mode == OpenGaussMode::MySql));
    CHECK(checked("qty=EXCLUDED.qty+1;")->ok() == (mode != OpenGaussMode::MySql));
  }
  const std::string conflict = "INSERT INTO stats VALUES(1, 2) ON CONFLICT (id) DO UPDATE SET qty=EXCLUDED.qty;";
  CHECK(has(*compile(dialect, conflict, language), DiagnosticCode::UnsupportedVersion));
  ConversionOptions conversion;
  conversion.targetLanguage = language;
  language.openGaussVersion = parseEngineVersion("7.0");
  conversion.language = language;
  success(*compile(dialect, conflict, language, &catalog, names));
  const auto invalid = convertSql(dialect, dialect, conflict, conversion);
  CHECK(!invalid.ok() && invalid.diagnostics.front().code == DiagnosticCode::UnsupportedVersion);
}
void oracleSqlMacroDescriptors() {
  constexpr auto dialect = Dialect::Oracle;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "APP", "METRICS", {{"ID", ValueType::Integer}}});
  const NameResolutionContext names{"app", "APP", dialect};
  ScriptContext script(dialect, &catalog, names);
  const auto macro = compileRoutine(dialect,
      "CREATE FUNCTION select_rows(p_rows DBMS_TF.TABLE_T, p_attrs DBMS_TF.COLUMNS_T) "
      "RETURN VARCHAR2 SQL_MACRO(TABLE) AS BEGIN RETURN 'SELECT * FROM p_rows'; END;");
  CHECK(macro.ok());
  CHECK(!script.observe(macro));
  const auto run = [&](const std::string &sql) { return compile(dialect, sql, {}, &script, names); };
  const auto cte = run("WITH s AS (SELECT 7 id FROM sys.dual) "
      "SELECT id FROM select_rows(p_attrs=>COLUMNS(id,unused), p_rows=>s)");
  success(*cte);
  const auto &root = cte->model.at(cte->model.roots.front()-1);
  const auto &call = root.expressions.at(root.tables.front().oracleRowSource->syntax.value);
  const auto &columns = root.expressions.at(root.expressions.at(call.operands.at(0)).operands.front());
  const auto &relation = root.expressions.at(root.expressions.at(call.operands.at(1)).operands.front());
  CHECK(columns.oracleMacroOperand && columns.oracleMacroOperand->kind == OracleMacroOperandKind::ColumnNames);
  CHECK(relation.oracleMacroOperand && relation.oracleMacroOperand->relation &&
        relation.oracleMacroOperand->relation->columns.front().name == "ID");
  const auto generated = generateSql(cte->model, dialect);
  CHECK(generated.ok() && generated.sql.find("COLUMNS(") != std::string::npos);
  success(*run(generated.sql));
  const auto converted = convertSql(dialect, dialect,
      "CREATE FUNCTION select_rows(p_rows DBMS_TF.TABLE_T, p_attrs DBMS_TF.COLUMNS_T) "
      "RETURN VARCHAR2 SQL_MACRO(TABLE) AS BEGIN RETURN 'SELECT * FROM p_rows'; END;\n/\n"
      "WITH s AS (SELECT 7 id FROM dual) SELECT id FROM select_rows(s,COLUMNS(id,unused));");
  CHECK(converted.ok());
  success(*run("SELECT id FROM select_rows(APP.METRICS,COLUMNS(id))"));
  CHECK(has(*run("SELECT id FROM select_rows('APP.METRICS',COLUMNS(id))"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("SELECT id FROM select_rows(METRICS,COLUMNS(METRICS.id))"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("SELECT id FROM select_rows(METRICS,COLUMNS())"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("SELECT id FROM select_rows(METRICS,1)"), DiagnosticCode::InvalidQueryShape));
}
void cteLexicalScopes() {
  const std::string sql = "WITH visible_data(id) AS (SELECT 1), "
      "inner_data(id) AS (WITH \"VISIBLE_DATA\"(id) AS (SELECT 2) SELECT id FROM visible_data), "
      "sibling_data(id) AS (SELECT id FROM visible_data) "
      "SELECT inner_data.id, sibling_data.id FROM inner_data CROSS JOIN sibling_data;";
  for (const auto profile : {DialectProfile{Dialect::PostgreSQL}, DialectProfile{Dialect::SQLite},
                             DialectProfile{Dialect::PostgreSQL, SqlExtension::DuckDb}}) {
    LanguageOptions language;
    language.extension = profile.extension;
    const bool caseSensitive = profile.dialect == Dialect::PostgreSQL && profile.extension == SqlExtension::None;
    const auto parsed = compile(profile.dialect, sql, language);
    success(*parsed);
    const auto &root = parsed->model.front();
    const auto outer = root.ctes.front().query;
    const auto &inner = parsed->model.at(root.ctes[1].query-1);
    const auto &sibling = parsed->model.at(root.ctes[2].query-1);
    CHECK(inner.tables.front().query == (caseSensitive ? outer : inner.ctes.front().query));
    CHECK(sibling.tables.front().query == outer);
    const auto duplicate = compile(profile.dialect, "WITH a AS (SELECT 1), \"A\" AS (SELECT 2) SELECT * FROM a;", language);
    CHECK(duplicate->ok() == caseSensitive);
    if (!caseSensitive) CHECK(has(*duplicate, DiagnosticCode::DuplicateAlias));
  }
}
void longCteTypeDependencies() {
  for (const auto profile : {DialectProfile{Dialect::PostgreSQL}, DialectProfile{Dialect::SQLite},
                             DialectProfile{Dialect::MySQL}, DialectProfile{Dialect::PostgreSQL, SqlExtension::DuckDb},
                             DialectProfile{Dialect::PostgreSQL, SqlExtension::OpenGauss}}) {
    const int last = profile.dialect == Dialect::MySQL ? 40 : 160;
    std::string sql = "WITH step0 AS (SELECT 1 AS amount)";
    for (int i = 1; i <= last; ++i)
      sql += ", step" + std::to_string(i) + " AS (SELECT amount+1 AS amount FROM step" + std::to_string(i-1) + ")";
    sql += " SELECT amount FROM step" + std::to_string(last) + ";";
    LanguageOptions language;
    language.extension = profile.extension;
    const auto parsed = compile(profile.dialect, sql, language);
    success(*parsed);
    CHECK(parsed->model.front().ctes.size() == std::size_t(last+1));
    CHECK(parsed->model.types.get(projection(*parsed).sqlType).family == TypeFamily::Integer);
  }
}
void mySqlExpandedSelectNesting() {
  std::string prefix = "WITH step0 AS (SELECT 1 AS amount)";
  for (int i = 1; i < 64; ++i)
    prefix += ", step" + std::to_string(i) + " AS (SELECT amount+1 AS amount FROM step" + std::to_string(i-1) + ")";
  constexpr auto mysql = Dialect::MySQL;
  success(*compile(mysql, prefix + " SELECT 1;"));
  success(*compile(mysql, prefix + " SELECT amount FROM step62;"));
  const auto direct = prefix + " SELECT amount FROM step63;";
  const auto expanded = compile(mysql, direct);
  CHECK(expanded->syntaxValid && has(*expanded, DiagnosticCode::InvalidQueryShape));
  CHECK(expanded->source.slice(expanded->diagnostics.front().range) == "step63");
  CHECK(has(*compile(mysql, prefix + " SELECT (SELECT amount FROM step62);"), DiagnosticCode::InvalidQueryShape));
  success(*compile(Dialect::PostgreSQL, direct));
  const auto converted = convertSql(Dialect::PostgreSQL, mysql, direct);
  CHECK(!converted.ok() && converted.sql.empty());
  CHECK(converted.diagnostics.front().message.find("63 nested SELECT") != std::string::npos);
}
void openGaussJsonOperatorCapabilities() {
  constexpr auto dialect = Dialect::PostgreSQL;
  const DialectProfile profile{dialect, SqlExtension::OpenGauss};
  LanguageOptions language;
  language.extension = profile.extension;
  language.openGaussVersion = parseEngineVersion("5.0.3");
  const std::string read = R"sql(SELECT '{"a": 2}'::jsonb -> 'a' AS doc,
     '{"a":{"b":2}}'::json #>> ARRAY['a','b'] AS value,
     'hello:1'::tsvector @@ 'hello'::tsquery AS matched,
     '[1,2,3]'::jsonb -> -1 AS trailing)sql";
  for (const auto mode : {OpenGaussMode::Oracle, OpenGaussMode::MySql, OpenGaussMode::Teradata,
                          OpenGaussMode::PostgreSql}) {
    language.openGaussMode = mode;
    const auto parsed = compile(dialect, read, language);
    success(*parsed);
    CHECK(postgresNativeType(parsed->model.types.get(projection(*parsed).sqlType), "jsonb"));
    CHECK(valueCategory(parsed->model.types.get(projection(*parsed, 1).sqlType)) == ValueType::String);
    CHECK(parsed->model.types.get(projection(*parsed, 2).sqlType).family == TypeFamily::Boolean);
    CHECK(parsed->model.types.get(projection(*parsed, 3).sqlType).nullability == Nullability::Nullable);
    const auto emitted = generateSql(parsed->model, profile);
    CHECK(emitted.ok());
    success(*compile(dialect, emitted.sql, language));
    for (const auto *statement : {
           "SELECT '{}'::jsonb @? '$.a';", "SELECT '{}'::jsonb @@ '$.a == 1';",
           "SELECT '{}'::jsonb || '{}'::jsonb;", "SELECT '{}'::jsonb - 'key';",
           "SELECT '{}'::jsonb #- ARRAY['a'];", "SELECT ('{}'::jsonb)['a'];"}) {
      const auto invalid = compile(dialect, statement, language);
      CHECK(invalid->syntaxValid && has(*invalid, DiagnosticCode::UnsupportedSyntax));
      success(*compile(dialect, statement));
    }
  }
  LanguageOptions old;
  old.postgresMajor = 13;
  CHECK(has(*compile(dialect, "SELECT ('{}'::jsonb)['a'];", old), DiagnosticCode::UnsupportedVersion));
}
void oraclePackageSqlMacros() {
  constexpr auto dialect = Dialect::Oracle;
  const std::string specification =
      "CREATE PACKAGE reporting AS "
      "FUNCTION scale_score(p NUMBER) RETURN VARCHAR2 sql_macro(scalar); "
      "FUNCTION input_rows(t DBMS_TF.TABLE_T, cols DBMS_TF.COLUMNS_T) RETURN VARCHAR2 SQL_MACRO(TABLE); "
      "END reporting;";
  const std::string body =
      "CREATE PACKAGE BODY reporting AS "
      "FUNCTION scale_score(p NUMBER) RETURN VARCHAR2 AS BEGIN RETURN 'scale_score.p * 2'; END; "
      "FUNCTION input_rows(t DBMS_TF.TABLE_T, cols DBMS_TF.COLUMNS_T) RETURN VARCHAR2 sql_macro(TABLE) AS "
      "BEGIN RETURN 'SELECT * FROM t'; END; END reporting;";
  const auto spec = compile(dialect, specification);
  success(*spec);
  CHECK(spec->model.front().package->declarations.front().oracleSqlMacro->kind == OracleSqlMacroKind::Scalar);
  CHECK(dumpAST(*spec).find("\"oracleSqlMacro\":\"table\"") != std::string::npos);
  const auto packageBody = compileRoutine(dialect, body);
  CHECK(packageBody.ok());
  CHECK(dumpRoutineModel(packageBody).find("\"oracleSqlMacro\":\"table\"") != std::string::npos);
  const auto prefix = specification + "\n/\n" + body + "\n/\n";
  const auto sql = prefix +
      "SELECT reporting.scale_score(7) FROM sys.dual; "
      "SELECT dummy FROM reporting.input_rows(sys.dual,COLUMNS(dummy,unused));";
  const auto script = checkSqlScript(dialect, sql);
  CHECK(script.ok() && script.oracleSqlMacroAttributes.size() == 3);
  const auto converted = convertSql(dialect, dialect, sql);
  CHECK(converted.ok() && converted.sql.find("COLUMNS(") != std::string::npos);
  CHECK(checkSqlScript(dialect, converted.sql).ok());
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatSql(dialect, formatted.sql).sql == formatted.sql);
  CHECK(!checkSqlScript(dialect, prefix + "SELECT * FROM reporting.scale_score(7);").ok());
  CHECK(!checkSqlScript(dialect, prefix + "SELECT reporting.input_rows(sys.dual,COLUMNS(dummy)) FROM sys.dual;").ok());
  const auto invalid = compile(dialect, "CREATE PACKAGE bad AUTHID CURRENT_USER AS "
      "FUNCTION f RETURN VARCHAR2 SQL_MACRO; END;");
  CHECK(has(*invalid, DiagnosticCode::InvalidQueryShape));
  const auto invalidType = compile(dialect, "CREATE PACKAGE bad AS FUNCTION f RETURN NUMBER SQL_MACRO; END;");
  CHECK(has(*invalidType, DiagnosticCode::InvalidQueryShape));
  LanguageOptions old;
  old.oracleMajor = 19;
  old.oracleReleaseUpdate = 7;
  CHECK(has(*compile(dialect, specification, old), DiagnosticCode::UnsupportedVersion));
  success(*compile(dialect, "CREATE PACKAGE legacy AS FUNCTION f RETURN VARCHAR2 SQL_MACRO; END;", old));
}
void cockroachNativeUpsert() {
  constexpr auto dialect = Dialect::PostgreSQL;
  const DialectProfile profile{dialect, SqlExtension::CockroachDb};
  LanguageOptions language;
  language.extension = profile.extension;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "public", "items",
      {{"id", ValueType::Integer}, {"qty", ValueType::Integer}}});
  const NameResolutionContext names{"app", "public", dialect};
  const std::string upsert = "upsert into items as i(id,qty) values(1,2) returning nothing;";
  const auto parsed = compile(dialect, upsert, language, &catalog, names);
  success(*parsed);
  const auto &root = parsed->model.front();
  CHECK(root.kind == StatementKind::Insert && root.cockroachUpsert && root.cockroachReturningNothing);
  CHECK(parsed->source.slice(*root.cockroachUpsert) == "upsert");
  CHECK(root.conflicts.empty() && root.returning.empty());
  CHECK(dumpAST(*parsed).find("\"cockroachUpsert\"") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"cockroachReturningNothing\"") != std::string::npos);
  CHECK(!generateSql(parsed->model, dialect).ok());
  FormatOptions formatting;
  formatting.language = language;
  ConversionOptions conversion;
  conversion.language = language;
  conversion.targetLanguage = language;
  for (const auto &source : {upsert,
         std::string("UPSERT INTO items DEFAULT VALUES RETURNING id;"),
         std::string("WITH batch AS (SELECT 1 AS id, 2 AS qty) UPSERT INTO items(id,qty) SELECT id,qty FROM batch;"),
         std::string("WITH r AS (UPSERT INTO items(id,qty) VALUES(1,2) RETURNING qty) SELECT qty FROM r;"),
         std::string("DELETE FROM items WHERE id=1 RETURNING NOTHING;")}) {
    const auto compiled = compile(dialect, source, language, &catalog, names);
    success(*compiled);
    const auto printed = generateSql(compiled->model, profile);
    CHECK(printed.ok());
    success(*compile(dialect, printed.sql, language, &catalog, names));
    CHECK(convertSql(dialect, dialect, source, conversion).ok());
    const auto formatted = formatSql(dialect, source, {}, formatting);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    CHECK(formatSql(dialect, formatted.sql, {}, formatting).sql == formatted.sql);
  }
  CHECK(!compile(dialect, upsert)->ok());
  CHECK(!compile(dialect, "UPSERT INTO items VALUES(1,2) ON CONFLICT DO NOTHING;", language)->syntaxValid);
  CHECK(!compile(dialect, "UPSERT INTO items(id,qty) OVERRIDING SYSTEM VALUE VALUES(1,2);", language)->syntaxValid);
  conversion.targetLanguage = LanguageOptions{};
  CHECK(!convertSql(dialect, dialect, upsert, conversion).ok());
}
void cockroachHistoricalReads() {
  constexpr auto dialect = Dialect::PostgreSQL;
  const DialectProfile profile{dialect, SqlExtension::CockroachDb};
  LanguageOptions language;
  language.extension = profile.extension;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "public", "items", {{"new_qty", ValueType::Integer}}});
  const NameResolutionContext names{"app", "public", dialect};
  const auto run = [&](const std::string &sql) { return compile(dialect, sql, language, &catalog, names); };
  CHECK(has(*run("SELECT old_qty FROM items"), DiagnosticCode::UnknownColumn));
  const std::string read = "WITH s AS (SELECT old_qty FROM previous_items) "
      "SELECT old_qty FROM s AS OF SYSTEM TIME 1710000000000000000.000";
  const auto parsed = run(read);
  success(*parsed);
  CHECK(parsed->model.front().context.cockroachHistoricalRead && parsed->model.front().systemTime);
  const auto &cte = parsed->model.at(parsed->model.front().ctes.front().query - 1);
  CHECK(cte.context.cockroachHistoricalRead && !cte.tables.front().definition && !cte.catalogChecked);
  const auto emitted = generateSql(parsed->model, profile);
  CHECK(emitted.ok() && emitted.sql.find("AS OF SYSTEM TIME") != std::string::npos);
  success(*run(emitted.sql));
  CHECK(!generateSql(parsed->model, dialect).ok());
  ConversionOptions conversion;
  conversion.language = language;
  conversion.targetLanguage = language;
  CHECK(convertSql(dialect, dialect, read, conversion).ok());
  const auto joined = convertSql(dialect, dialect, "SELECT i.old_qty FROM items AS i JOIN other o "
      "ON o.id = i.id AS OF SYSTEM TIME 100", conversion);
  CHECK(joined.ok());
  success(*run(joined.sql));
  success(*run("SELECT * FROM (SELECT old_qty FROM items AS OF SYSTEM TIME 100.0) s AS OF SYSTEM TIME 100"));
  CHECK(has(*run("SELECT * FROM (SELECT old_qty FROM items AS OF SYSTEM TIME 100) s"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("SELECT * FROM (SELECT old_qty FROM items AS OF SYSTEM TIME 100) s AS OF SYSTEM TIME 101"),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("SELECT * FROM items AS OF SYSTEM TIME 100 UNION ALL SELECT 1"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("SELECT old_qty FROM items AS OF SYSTEM TIME 100 FOR UPDATE"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("SELECT old_qty FROM items AS OF SYSTEM TIME 100 LIMIT 1 FOR UPDATE"),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("SELECT old_qty FROM items AS OF SYSTEM TIME $1"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("SELECT old_qty FROM items AS OF SYSTEM TIME TRUE"), DiagnosticCode::InvalidQueryShape));
}
void cockroachSnapshotTransactions() {
  constexpr auto dialect = Dialect::PostgreSQL;
  const DialectProfile profile{dialect, SqlExtension::CockroachDb};
  LanguageOptions language;
  language.extension = profile.extension;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "public", "items", {{"new_qty", ValueType::Integer}}});
  const NameResolutionContext names{"app", "public", dialect};
  const auto run = [&](const std::string &sql) { return compile(dialect, sql, language, &catalog, names); };
  const std::string script =
      "BEGIN PRIORITY LOW READ ONLY AS OF SYSTEM TIME 100.000;"
      "SELECT 1; SAVEPOINT keep; SELECT old_qty FROM items;"
      "ROLLBACK TO keep; SELECT old_qty FROM items AS OF SYSTEM TIME 100;"
      "RELEASE keep; COMMIT; SELECT new_qty FROM items;";
  const auto parsed = run(script);
  success(*parsed);
  CHECK(parsed->model.front().transaction->cockroachTimestamp);
  CHECK(parsed->model.front().transaction->cockroachPriority == TransactionPriority::Low);
  const auto &inside = parsed->model.at(parsed->model.roots.at(3) - 1);
  const auto &after = parsed->model.at(parsed->model.roots.back() - 1);
  CHECK(inside.context.cockroachHistoricalRead && !inside.catalogChecked);
  CHECK(*inside.context.cockroachTransactionTimestamp == "100");
  CHECK(!after.context.cockroachHistoricalRead && after.catalogChecked);
  const auto emitted = generateSql(parsed->model, profile);
  CHECK(emitted.ok());
  success(*run(emitted.sql));
  CHECK(!generateSql(parsed->model, dialect).ok());
  ConversionOptions conversion;
  conversion.language = language;
  conversion.targetLanguage = language;
  CHECK(convertSql(dialect, dialect, script, conversion).ok());
  conversion.targetLanguage = {};
  CHECK(!convertSql(dialect, dialect, script, conversion).ok());
  success(*run("BEGIN; SET TRANSACTION AS OF SYSTEM TIME 100; SELECT old_qty FROM items; ROLLBACK;"
               "SELECT new_qty FROM items"));
  success(*run("SET TRANSACTION AS OF SYSTEM TIME 100; SELECT new_qty FROM items"));
  CHECK(has(*run("SET TRANSACTION AS OF SYSTEM TIME 100; SELECT old_qty FROM items"), DiagnosticCode::UnknownColumn));
  CHECK(has(*run("BEGIN AS OF SYSTEM TIME 100; UPDATE items SET old_qty=8; ROLLBACK"),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("BEGIN AS OF SYSTEM TIME 100; SELECT old_qty FROM items FOR UPDATE; ROLLBACK"),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("BEGIN AS OF SYSTEM TIME 100; SELECT old_qty FROM items AS OF SYSTEM TIME 101; ROLLBACK"),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("BEGIN AS OF SYSTEM TIME 100; SELECT * FROM (SELECT 1 FROM items AS OF SYSTEM TIME 100) s"),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("BEGIN READ WRITE AS OF SYSTEM TIME 100"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("BEGIN AS OF SYSTEM TIME 100; SET TRANSACTION READ WRITE"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("BEGIN AS OF SYSTEM TIME with_max_staleness('1 second')"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("BEGIN AS OF SYSTEM TIME $1"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("BEGIN AS OF SYSTEM TIME FALSE"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("COMMIT AND CHAIN"), DiagnosticCode::ExpectedToken));
  CHECK(!compile(dialect, "BEGIN AS OF SYSTEM TIME 100")->ok());
  const auto lock = run("SELECT i.new_qty FROM items i FOR KEY SHARE OF i SKIP LOCKED LIMIT 1");
  success(*lock);
  CHECK(lock->model.front().rowLocks.front().strength == RowLockStrength::KeyShare);
  const auto lockSql = generateSql(lock->model, profile);
  CHECK(lockSql.ok());
  success(*run(lockSql.sql));
  CHECK(!generateSql(lock->model, dialect).ok());
  CHECK(has(*run("SELECT i.new_qty FROM items i FOR UPDATE OF public.items"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("SELECT i.new_qty FROM items i FOR UPDATE OF items"), DiagnosticCode::InvalidQueryShape));
  CHECK(!run("SELECT new_qty FROM items FOR UPDATE WAIT 1")->syntaxValid);
}
void cockroachExplainModes() {
  constexpr auto dialect = Dialect::PostgreSQL;
  const DialectProfile profile{dialect, SqlExtension::CockroachDb};
  LanguageOptions language;
  language.extension = profile.extension;
  language.describeQueryOutput = true;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "public", "items", {{"id", ValueType::Integer}}});
  const NameResolutionContext names{"app", "public", dialect};
  const auto run = [&](const std::string &sql) { return compile(dialect, sql, language, &catalog, names); };
  for (const auto *sql : {
           "EXPLAIN (SELECT 1)",
           "EXPLAIN (OPT, MEMO, VERBOSE) SELECT id FROM items",
           "EXPLAIN (VEC, TYPES) SELECT id FROM items",
           "EXPLAIN (DISTSQL, JSON) SELECT id FROM items",
           "EXPLAIN (PLAN, REDACT) UPSERT INTO items(id) VALUES(1)",
           "EXPLAIN (DDL) CREATE INDEX i ON items(id)",
           "EXPLAIN ANALYSE (PLAN, TYPES) UPDATE items SET id = 2 WHERE id = 1",
           "EXPLAIN (\"analyze\", \"PLAN\") DELETE FROM items",
           "EXPLAIN SELECT old_id FROM dropped_table AS OF SYSTEM TIME 100",
       }) {
    const auto parsed = run(sql);
    success(*parsed);
    CHECK(parsed->model.front().source && parsed->model.front().cockroachExplain);
    const auto emitted = generateSql(parsed->model, profile);
    CHECK(emitted.ok());
    success(*run(emitted.sql));
    CHECK(!generateSql(parsed->model, dialect).ok());
  }
  const auto executed = run("EXPLAIN (\"analyze\") DELETE FROM items");
  success(*executed);
  CHECK(executed->statements.front().cockroachExplain->analyze);
  CHECK(executed->model.front().cockroachExplain->analyze);
  const auto distributed = run("EXPLAIN (DISTSQL) SELECT id FROM items");
  success(*distributed);
  CHECK(distributed->queryOutput && !distributed->queryOutput->arityKnown);
  const auto normal = run("EXPLAIN (PLAN) SELECT id FROM items");
  success(*normal);
  CHECK(normal->queryOutput->columns.front().name == "info");
  const std::string fingerprint = "EXPLAIN (FINGERPRINT) SELECT id FROM items WHERE id = 3";
  auto old = language;
  old.nativeProductVersion = parseEngineVersion("25.4.0");
  const auto rejected = compile(dialect, fingerprint, old);
  CHECK(has(*rejected, DiagnosticCode::UnsupportedVersion));
  CHECK(rejected->source.slice(rejected->diagnostics.front().range) == "FINGERPRINT");
  auto current = language;
  current.nativeProductVersion = parseEngineVersion("26.1.0");
  const auto typed = compile(dialect, fingerprint, current);
  success(*typed);
  CHECK(typed->model.front().cockroachExplain->mode == CockroachExplainMode::Fingerprint);
  const auto emittedFingerprint = generateSql(typed->model, profile);
  CHECK(emittedFingerprint.ok() && emittedFingerprint.sql == fingerprint + ";");
  const auto absent = compile(dialect, "EXPLAIN (FINGERPRINT) SELECT old_column FROM absent_table",
                              current, &catalog, names);
  success(*absent);
  CHECK(!absent->model.at(absent->model.front().source - 1).catalogChecked);
  CHECK(has(*compile(dialect, "EXPLAIN SELECT old_column FROM absent_table", current, &catalog, names),
            DiagnosticCode::UnknownTable));
  ConversionOptions conversion;
  conversion.language = current;
  conversion.targetLanguage = current;
  CHECK(convertSql(dialect, dialect, fingerprint, conversion).ok());
  conversion.targetLanguage = old;
  CHECK(!convertSql(dialect, dialect, fingerprint, conversion).ok());
  for (const auto *text : {
           "EXPLAIN (FORMAT JSON) SELECT 1", "EXPLAIN (ANALYZE) SELECT 1",
           "EXPLAIN (PLAN, OPT) SELECT 1", "EXPLAIN (DEBUG) SELECT 1",
           "EXPLAIN (JSON) SELECT 1", "EXPLAIN ANALYZE (DISTSQL, JSON) SELECT 1",
           "EXPLAIN (OPT, REDACT, ENV) SELECT 1", "EXPLAIN (DDL) SELECT 1"})
    CHECK(!run(text)->ok());
}
void cockroachNativeBuiltinProfiles() {
  constexpr auto pg = Dialect::PostgreSQL;
  const DialectProfile profile{pg, SqlExtension::CockroachDb};
  LanguageOptions language;
  language.extension = profile.extension;
  struct CompleteEmptyCatalog : CatalogSnapshot {
    std::optional<TableDefinition> findTable(const NameResolutionContext &,
                                              const std::vector<std::string> &) const override {
      return {};
    }
    bool routineLookupComplete(const NameResolutionContext &, const std::vector<std::string> &, bool) const override {
      return true;
    }
  } catalog;
  const auto native = builtinOperator(profile, {"pg_catalog", "unique_rowid"}, {}, 0);
  CHECK(native && native->nativeProfile == SqlExtension::CockroachDb &&
        native->volatility == FunctionVolatility::Volatile);
  CHECK(!builtinOperator(pg, {"unique_rowid"}, {}, 0));
  CHECK(!builtinOperator(profile, {"app", "unique_rowid"}, {}, 0));
  CHECK(!builtinOperator(profile, {"UNIQUE_ROWID"}, {true}, 0));
  const auto pgObjectAggregate = builtinOperator(pg, {"json_object_agg"}, {}, 2);
  const auto mysqlObjectAggregate = builtinOperator(Dialect::MySQL, {"json_objectagg"}, {}, 2);
  CHECK(pgObjectAggregate && pgObjectAggregate->kind == RoutineKind::Aggregate);
  CHECK(mysqlObjectAggregate && mysqlObjectAggregate->kind == RoutineKind::Aggregate);
  CHECK(!builtinOperator(Dialect::MySQL, {"json_object_agg"}, {}, 2));
  const auto compiled = compile(pg,
      "SELECT pg_catalog.follower_read_timestamp(), cluster_logical_timestamp(), unique_rowid()",
      language, &catalog);
  success(*compiled);
  const auto type = [&](std::size_t i) -> const SqlType & {
    return compiled->model.types.get(projection(*compiled, i).sqlType);
  };
  CHECK(type(0).family == TypeFamily::Timestamp && type(0).timeZone == TimeZoneKind::With);
  CHECK(type(1).family == TypeFamily::Decimal);
  CHECK(type(2).family == TypeFamily::Integer && type(2).bits == 64);
  CHECK(projection(*compiled, 2).routineResolved &&
        projection(*compiled, 2).routineVolatility == FunctionVolatility::Volatile);
  const auto aggregate = compile(pg, "SELECT json_object_agg('key',1)", language);
  success(*aggregate);
  CHECK(aggregate->model.types.get(projection(*aggregate).sqlType).opaqueName ==
        std::vector<std::string>{"jsonb"});
  CHECK(has(*compile(pg, "SELECT pg_catalog.unique_rowid(1)", language, &catalog),
            DiagnosticCode::RoutineArgumentCount));
  CHECK(has(*compile(pg, "SELECT with_max_staleness(TRUE)", language, &catalog),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(pg, "SELECT unique_rowid()", {}, &catalog), DiagnosticCode::UnknownRoutine));
  CHECK(generateSql(compiled->model, profile).ok());
  CHECK(!generateSql(compiled->model, pg).ok());
  ConversionOptions conversion;
  conversion.language = language;
  conversion.targetLanguage = language;
  CHECK(convertSql(pg, pg, "SELECT unique_rowid()", conversion).ok());
  conversion.targetLanguage = LanguageOptions{};
  CHECK(!convertSql(pg, pg, "SELECT unique_rowid()", conversion).ok());
  MemoryCatalog routines;
  routines.routines.push_back({"app", "lab", "unique_rowid", 1, 1, false, false,
                               ValueType::String, RoutineKind::Scalar});
  const auto user = compile(pg, "SELECT lab.unique_rowid('user')", language, &routines, {"app", "lab", pg});
  success(*user);
  CHECK(projection(*user).routineSchema == "lab");
  CHECK(user->model.types.get(projection(*user).sqlType).family == TypeFamily::String);

  language.extension = SqlExtension::OpenGauss;
  for (const auto mode : {OpenGaussMode::Oracle, OpenGaussMode::MySql, OpenGaussMode::Teradata,
                          OpenGaussMode::PostgreSql}) {
    language.openGaussMode = mode;
    const auto product = compile(pg, "SELECT pg_get_tabledef('t'), working_version_num(), instr('aba','a',2,1)",
                                 language, &catalog);
    success(*product);
    CHECK(product->model.types.get(projection(*product, 0).sqlType).family == TypeFamily::String);
    CHECK(product->model.types.get(projection(*product, 1).sqlType).bits == 32);
    CHECK(product->model.types.get(projection(*product, 2).sqlType).bits == 32);
    CHECK(!generateSql(product->model, pg).ok());
    success(*compile(pg, "SELECT instr(123,23), instr('abc','c',TRUE)", language, &catalog));
    CHECK(has(*compile(pg, "SELECT instr(TRUE,'t')", language, &catalog), DiagnosticCode::InvalidQueryShape));
  }
}
void mariaDbReturning() {
  constexpr auto maria = Dialect::MariaDB;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "", "items", {{"id", ValueType::Integer}, {"v", ValueType::Integer}}});
  catalog.tables.push_back({"app", "", "staged", {{"id", ValueType::Integer}, {"from_source", ValueType::Integer}}});
  const NameResolutionContext names{"app", "", maria};
  LanguageOptions current;
  current.mariaDbVersion = {{13, 0}};
  FormatOptions formatting;
  formatting.language = current;
  for (const auto *sql : {
         "INSERT INTO items (id, v) VALUES(1,5) RETURNING items.*, v + 1 AS plus;",
         "INSERT INTO items SELECT id, from_source FROM staged RETURNING id, v;",
         "INSERT INTO items VALUES(1,5) ON DUPLICATE KEY UPDATE v = v + 1 RETURNING id;",
         "REPLACE INTO items SET id=1, v=5 RETURNING *;",
         "DELETE FROM items AS i WHERE i.id=1 ORDER BY i.v LIMIT 1 RETURNING i.id;",
         "UPDATE items AS i SET i.v=i.v+1 WHERE i.id=1 RETURNING i.id, i.v;"}) {
    const auto parsed = compile(maria, sql, current, &catalog, names);
    success(*parsed);
    const auto &root = parsed->model.front();
    CHECK(!root.returning.empty());
    const auto generated = generateSql(parsed->model, maria);
    CHECK(generated.ok());
    CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
    const auto again = compile(maria, generated.sql, current, &catalog, names);
    success(*again);
    CHECK(again->model.front().returning.size() == root.returning.size());
    auto formatted = formatSql(maria, sql, FormatStyle{}, formatting);
    CHECK(formatted.ok());
    CHECK(formatSql(maria, formatted.sql, FormatStyle{}, formatting).sql == formatted.sql);
    success(*compile(maria, formatted.sql, current, &catalog, names));
  }
  for (const auto *sql : {
         "UPDATE items i JOIN staged s ON i.id=s.id SET i.v=s.from_source RETURNING i.id",
         "DELETE i FROM items i JOIN staged s ON i.id=s.id RETURNING i.id"})
    CHECK(has(*compile(maria, sql, current), DiagnosticCode::ExpectedToken));
  for (const auto *sql : {
           "INSERT INTO items SELECT id, from_source FROM staged RETURNING from_source",
           "UPDATE items SET v=v+1 RETURNING OLD.v"})
    CHECK(has(*compile(maria, sql, current, &catalog, names), DiagnosticCode::UnknownColumn));
  const auto before13 = compile(maria, "UPDATE items SET v=v+1 RETURNING v");
  CHECK(has(*before13, DiagnosticCode::UnsupportedVersion));
  CHECK(before13->source.slice(before13->diagnostics.front().range) == "RETURNING");
  LanguageOptions oldServer;
  oldServer.mariaDbVersion = {{10, 4}};
  CHECK(has(*compile(maria, "INSERT INTO items VALUES(1,5) RETURNING v", oldServer),
            DiagnosticCode::UnsupportedVersion));
  success(*compile(maria, "DELETE FROM items RETURNING id", oldServer));
  auto u = compile(Dialect::PostgreSQL, "UPDATE items SET v=v+1 RETURNING v");
  success(*u);
  CHECK(!generateSql(u->model, maria).ok());
}
void sqlServerDdlBoundaries() {
  for (const auto *sql : {"CREATE SEQUENCE dbo.audit_seq CACHE;",
                          "CREATE SEQUENCE dbo.audit_seq NO CACHE;",
                          "ALTER SEQUENCE dbo.audit_seq NO CACHE;",
                          "CREATE VIEW dbo.audit_v AS SELECT TOP(17) id FROM audit_items ORDER BY id;",
                          "CREATE VIEW audit_v AS SELECT id FROM audit_items ORDER BY id OFFSET 0 ROWS;",
                          "CREATE INDEX audit_idx ON audit_items(id DESC);"}) {
    const auto parsed=compile(Dialect::SQLServer,sql);
    success(*parsed);
    const auto generated=generateSql(parsed->model,Dialect::SQLServer);
    CHECK(generated.ok());
    success(*compile(Dialect::SQLServer,generated.sql));
  }
  const auto noSize=compile(Dialect::SQLServer,"CREATE SEQUENCE audit_seq CACHE;");
  success(*noSize);
  CHECK(noSize->model.front().ddl->sequenceOptions.front().second==0);
  CHECK(!generateSql(noSize->model,Dialect::PostgreSQL).ok());
  const auto functionKey=compile(Dialect::PostgreSQL,"CREATE INDEX audit_idx ON audit_items(ABS(id));");
  success(*functionKey);
  const auto rejectedIndex=generateSql(functionKey->model,Dialect::SQLServer);
  CHECK(!rejectedIndex.ok() && rejectedIndex.sql.empty());
  const auto orderedView=compile(Dialect::PostgreSQL,"CREATE VIEW audit_v AS SELECT id FROM audit_items ORDER BY id;");
  success(*orderedView);
  const auto rejectedView=generateSql(orderedView->model,Dialect::SQLServer);
  CHECK(!rejectedView.ok() && rejectedView.sql.empty());
}
void sqlServerFilteredIndexes() {
  const auto parsed=compile(Dialect::SQLServer,
      "CREATE INDEX audit_idx ON audit_items(id) WHERE id>CAST(17 AS INT) AND label IS NOT NULL;");
  success(*parsed);
  const auto &query=parsed->model.front();
  const auto root=query.ddl->predicate;
  CHECK(query.expressions.at(root).kind==ExprKind::Binary);
  CHECK(query.expressions.at(root).value=="AND");
  const auto comparison=query.expressions.at(root).operands[0];
  CHECK(query.expressions.at(query.expressions.at(comparison).operands[1]).kind==ExprKind::Cast);
  const auto generated=generateSql(parsed->model,Dialect::SQLServer);
  CHECK(generated.ok());
  success(*compile(Dialect::SQLServer,generated.sql));
  auto changed=parsed->model;
  changed.queries.front().expressions.at(root).value="OR";
  const auto rejected=generateSql(changed,Dialect::SQLServer);
  CHECK(!rejected.ok() && rejected.sql.empty());
  for (const auto *sql:{
      "CREATE INDEX audit_idx ON audit_items(id) WHERE id < CAST(CAST(17 AS INT) AS INT);",
      "CREATE INDEX audit_idx ON audit_items(id) WHERE id < CONVERT(INT,CONVERT(INT,23));",
      "CREATE INDEX audit_idx ON audit_items(id) WHERE id > @minimum;"}) {
    const auto invalid=compile(Dialect::SQLServer,sql);
    CHECK(!invalid->syntaxValid && has(*invalid,DiagnosticCode::ExpectedToken));
  }
  const auto distinct=compile(Dialect::SQLServer,
      "SELECT id FROM audit_items WHERE id IS NOT DISTINCT FROM other_id;");
  success(*distinct);
  const auto &predicate=distinct->model.front().expressions.at(distinct->model.front().where);
  CHECK(predicate.kind==ExprKind::Binary && predicate.value=="IS NOT DISTINCT FROM");
  CHECK(distinct->model.types.get(predicate.sqlType).nullability==Nullability::NotNull);
  const auto distinctSql=generateSql(distinct->model,Dialect::SQLServer);
  CHECK(distinctSql.ok());
  success(*compile(Dialect::SQLServer,distinctSql.sql));
}
void sqlServerJsonConstructors() {
  const auto parsed=compile(Dialect::SQLServer,
      "SELECT JSON_OBJECT('item':17,'label':NULL ABSENT ON NULL),JSON_ARRAY(17,NULL NULL ON NULL);");
  success(*parsed);
  const auto &object=projection(*parsed);
  const auto &array=projection(*parsed,1);
  CHECK(object.jsonConstructor && object.jsonConstructor->nullPolicy==JsonNullPolicy::AbsentOnNull);
  CHECK(object.operands.size()==4);
  CHECK(array.jsonConstructor && array.jsonConstructor->nullPolicy==JsonNullPolicy::NullOnNull);
  CHECK(array.operands.size()==2);
  const auto &q=parsed->model.front();
  CHECK(q.expressions.at(object.operands[0]).value=="item");
  CHECK(q.expressions.at(object.operands[1]).value=="17");
  CHECK(q.expressions.at(object.operands[2]).value=="label");
  CHECK(q.expressions.at(object.operands[3]).kind==ExprKind::Null);
  const auto &type=parsed->model.types.get(object.sqlType);
  CHECK(type.family==TypeFamily::VarCharacter && type.nationalCharacter==true);
  CHECK(type.flavor=="max" && type.lengthUnit==LengthUnit::Utf16CodeUnits);
  CHECK(type.nullability==Nullability::NotNull);
  const auto emitted=generateSql(parsed->model,Dialect::SQLServer);
  CHECK(emitted.ok() && emitted.sql.find(": 17")!=std::string::npos);
  const auto again=compile(Dialect::SQLServer,emitted.sql);
  success(*again);
  CHECK(projection(*again).jsonConstructor->nullPolicy==JsonNullPolicy::AbsentOnNull);
  const auto formatted=formatSql(Dialect::SQLServer,emitted.sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatSql(Dialect::SQLServer,formatted.sql).sql==formatted.sql);
  CHECK(dumpAST(*parsed).find("\"jsonConstructor\"")!=std::string::npos);
  CHECK(dumpModel(*parsed).find("ABSENT ON NULL")!=std::string::npos);
  auto malformed=parsed->model;
  const auto id=malformed.front().projections.front().expression;
  malformed.queries.front().expressions.at(id).operands.pop_back();
  const auto rejected=generateSql(malformed,Dialect::SQLServer);
  CHECK(!rejected.ok() && rejected.sql.empty());
  const auto native=compile(Dialect::SQLServer,"SELECT JSON_ARRAY(17 RETURNING JSON);");
  success(*native);
  const auto &nativeType=native->model.types.get(projection(*native).sqlType);
  CHECK(nativeType.opaqueName==std::vector<std::string>{"json"});
  CHECK(nativeType.nullability==Nullability::NotNull);
  const auto nativeSql=generateSql(native->model,Dialect::SQLServer);
  CHECK(nativeSql.ok() && nativeSql.sql.find("RETURNING JSON")!=std::string::npos);
  success(*compile(Dialect::SQLServer,nativeSql.sql));
}
void dialectFeatureProfiles() {
  using Status = FeatureStatus;
  CHECK(parseDialect("POSTGRES") == Dialect::PostgreSQL);
  CHECK(parseDialect("SQLServer") == Dialect::SQLServer);
  CHECK(!parseDialect("duckdb"));
  CHECK(!parseDialectProfile("unknown"));
  LanguageOptions options;
  options.mySqlVersion = MySqlVersion{8, 0, 18};
  CHECK(featureStatus(Dialect::MySQL, options, SqlFeature::MySqlValuesRow) == Status::RequiresNewerVersion);
  CHECK(featureStatus(Dialect::MariaDB, options, SqlFeature::MySqlValuesRow) == Status::Unavailable);
  CHECK(featureStatus(Dialect::TiDB, options, SqlFeature::BoundedRecursiveUnion) == Status::Available);

  options.sqlServerMajor = 16;
  CHECK(featureStatus(Dialect::SQLServer, options, SqlFeature::SqlServerJsonConstructor) == Status::Available);
  CHECK(featureStatus(Dialect::SQLServer, options, SqlFeature::SqlServerJsonAggregate) == Status::RequiresNewerVersion);

  const auto profile = parseDialectProfile("duckdb");
  CHECK(profile);
  options.extension = profile->extension;
  const auto program = compile(profile->dialect, "SELECT 1 AS n QUALIFY ROW_NUMBER() OVER () = 1", options);
  success(*program);
  CHECK(program->model.sourceProfile().extension == SqlExtension::DuckDb);
  CHECK(hasFeatureGrammar(program->model.sourceProfile(), SqlFeature::Qualify));
  CHECK(!hasFeatureGrammar({Dialect::PostgreSQL}, SqlFeature::Qualify));
}

void sqlServerJsonAggregates() {
  constexpr auto server = Dialect::SQLServer;
  LanguageOptions modern;
  modern.sqlServerMajor = 17;
  const auto parsed = compile(server, "SELECT JSON_ARRAYAGG(v ORDER BY seq DESC, id ASC NULL ON NULL RETURNING JSON) "
                                      "FROM dbo.events", modern);
  success(*parsed);
  const auto &e = projection(*parsed);
  CHECK(e.jsonConstructor && e.jsonConstructor->aggregate && e.jsonConstructor->ordering);
  CHECK(e.argumentCount() == 1 && e.operands.size() == 3);
  CHECK(e.jsonConstructor->ordering->at(0).descending);
  CHECK(e.jsonConstructor->ordering->at(1).explicitAscending);
  CHECK(e.jsonConstructor->nullPolicy == JsonNullPolicy::NullOnNull && e.jsonConstructor->returningJson);
  CHECK(parsed->model.types.get(e.sqlType).opaqueName == std::vector<std::string>{"json"});
  CHECK(dumpAST(*parsed).find("\"aggregate\":true") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"ordering\":[{\"descending\":true") != std::string::npos);
  const auto sql = generateSql(parsed->model, server);
  CHECK(sql.ok());
  success(*compile(server, sql.sql, modern));
  CHECK(!generateSql(parsed->model, Dialect::MySQL).ok());
  const auto object = compile(server, "SELECT JSON_OBJECTAGG(k:v ABSENT ON NULL) FROM dbo.events", modern);
  success(*object);
  CHECK(projection(*object).argumentCount() == 2);
  CHECK(object->model.types.get(projection(*object).sqlType).family == TypeFamily::VarCharacter);
  auto legacy = modern;
  legacy.sqlServerMajor = 16;
  CHECK(has(*compile(server, "SELECT JSON_ARRAYAGG(id) FROM events", legacy), DiagnosticCode::UnsupportedVersion));
  CHECK(has(*compile(server, "SELECT JSON_ARRAY(id RETURNING JSON) FROM events", legacy), DiagnosticCode::UnsupportedVersion));
  success(*compile(server, "SELECT JSON_ARRAY(id) FROM events", legacy));
}

void sqlServerConversions() {
  MemoryCatalog catalog;
  catalog.tables={{"audit","dbo","audit_items",{
      {"item_id",ValueType::Integer},{"label",ValueType::String},
      {"stamp",ValueType::String},{"style_code",ValueType::Integer}},true,true}};
  const auto parsed=compile(Dialect::SQLServer,
      "SELECT CONVERT(INT,item_id),TRY_CONVERT(NVARCHAR(20),label),"
      "TRY_CAST(label AS INT),CONVERT(DATETIME,stamp,style_code) FROM audit_items;",
      {},&catalog,{"audit","dbo",Dialect::SQLServer});
  success(*parsed);
  const auto &q=parsed->model.front();
  const auto &convert=projection(*parsed);
  CHECK(convert.kind==ExprKind::Convert && convert.value=="CONVERT");
  CHECK(convert.operands.size()==1 && convert.castType && convert.castType->name.size()==1);
  CHECK(convert.castType->name.front()=="INT");
  CHECK(q.expressions.at(convert.operands[0]).binding.has_value());
  CHECK(parsed->model.types.get(convert.sqlType).family==TypeFamily::Integer);
  CHECK(parsed->model.types.get(convert.sqlType).bits==32);
  CHECK(parsed->model.types.get(projection(*parsed,1).sqlType).length==20);
  CHECK(parsed->model.types.get(projection(*parsed,1).sqlType).nullability==Nullability::Nullable);
  CHECK(projection(*parsed,2).value=="TRY_CAST");
  CHECK(projection(*parsed,3).operands.size()==2);
  CHECK(q.expressions.at(projection(*parsed,3).operands[1]).binding->column==3);
  const auto generated=generateSql(parsed->model,Dialect::SQLServer);
  CHECK(generated.ok() && generated.sql.find("CONVERT(")!=std::string::npos && generated.sql.find("TRY_CAST(")!=std::string::npos);
  success(*compile(Dialect::SQLServer,generated.sql,{},&catalog,{"audit","dbo",Dialect::SQLServer}));
  const auto formatted=formatSql(Dialect::SQLServer,generated.sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatSql(Dialect::SQLServer,formatted.sql).sql==formatted.sql);
  auto damaged=parsed->model;
  damaged.queries.front().expressions.at(damaged.front().projections.front().expression).operands.clear();
  const auto bad=generateSql(damaged,Dialect::SQLServer);
  CHECK(!bad.ok() && bad.sql.empty());
}
void postgresProjectionKeywords() {
  const auto parsed=compile(Dialect::PostgreSQL,
      "SELECT NULL ISNULL AND,17+23 OR,17 IS,23 AS FROM;");
  success(*parsed);
  const auto &q=parsed->model.front();
  CHECK(q.projections[0].alias=="and" && q.projections[1].alias=="or");
  CHECK(q.projections[2].alias=="is" && q.projections[3].alias=="from");
  CHECK(projection(*parsed).kind==ExprKind::IsNull);
  CHECK(projection(*parsed,1).kind==ExprKind::Binary && projection(*parsed,1).value=="+");
  CHECK(projection(*parsed,2).kind==ExprKind::Number);
  const auto emitted=generateSql(parsed->model,Dialect::PostgreSQL);
  CHECK(emitted.ok());
  const auto again=compile(Dialect::PostgreSQL,emitted.sql);
  success(*again);
  CHECK(again->model.front().projections[0].alias=="and");
  const auto formatted=formatSql(Dialect::PostgreSQL,"select 17 and;");
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatSql(Dialect::PostgreSQL,formatted.sql).sql==formatted.sql);
  const auto named=compile(Dialect::PostgreSQL,"SELECT ESCAPE 'audit';");
  success(*named);
  CHECK(projection(*named).kind==ExprKind::TypedLiteral);
  CHECK(named->model.types.get(projection(*named).sqlType).opaqueName==std::vector<std::string>{"escape"});
  const auto literalSql=generateSql(named->model,Dialect::PostgreSQL);
  CHECK(literalSql.ok());
  success(*compile(Dialect::PostgreSQL,literalSql.sql));
}
void postgresIdentifierContexts() {
  MemoryCatalog catalog;
  catalog.tables={{"audit","public","audit_items",{
      {"analyse",ValueType::Integer},{"like",ValueType::String},
      {"exists",ValueType::Integer},{"coalesce",ValueType::Integer},
      {"filter",ValueType::Integer},{"current_date",ValueType::String}},true,true}};
  const auto parsed=compile(Dialect::PostgreSQL,
      "SELECT audit_items.analyse,audit_items.like,exists,coalesce,filter,\"current_date\",CURRENT_DATE FROM audit_items;",
      {},&catalog,{"audit","public",Dialect::PostgreSQL});
  success(*parsed);
  for (std::size_t i=0;i<6;++i) {
    CHECK(projection(*parsed,i).kind==ExprKind::Name);
    CHECK(projection(*parsed,i).binding && projection(*parsed,i).binding->column==i);
  }
  CHECK(projection(*parsed,6).kind==ExprKind::Call);
  CHECK(!projection(*parsed,6).binding);
  const auto emitted=generateSql(parsed->model,Dialect::PostgreSQL);
  CHECK(emitted.ok());
  success(*compile(Dialect::PostgreSQL,emitted.sql,{},&catalog,{"audit","public",Dialect::PostgreSQL}));
  const auto roles=compile(Dialect::PostgreSQL,
      "SELECT CURRENT_CATALOG,CURRENT_ROLE,CURRENT_SCHEMA,USER,current_schema();");
  success(*roles);
  for (std::size_t i=0;i<5;++i) {
    const auto &e=projection(*roles,i);
    CHECK(e.kind==ExprKind::Call && callKind(e,Dialect::PostgreSQL)==RoutineKind::Scalar);
    CHECK(callVolatility(e,Dialect::PostgreSQL)==FunctionVolatility::Stable);
  }
  const auto functionAndType=compile(Dialect::PostgreSQL,"SELECT like('audit'),like 'audit';");
  success(*functionAndType);
  CHECK(projection(*functionAndType).kind==ExprKind::Call);
  CHECK(projection(*functionAndType,1).kind==ExprKind::TypedLiteral);
  CHECK(functionAndType->model.types.get(projection(*functionAndType,1).sqlType).opaqueName==std::vector<std::string>{"like"});
}
void postgresPaginationExpressions() {
  const auto pg=Dialect::PostgreSQL;
  for (const auto *sql:{
      "SELECT 17 LIMIT 1+1 OFFSET NULL;",
      "SELECT 17 OFFSET (1-1) ROWS FETCH FIRST ABS(-1) ROW ONLY;",
      "SELECT 17 ORDER BY 1 OFFSET 1-1 FETCH FIRST (1+1) ROWS WITH TIES;"}) {
    const auto parsed=compile(pg,sql);
    success(*parsed);
    for (const bool compact:{false,true}) {
      GenerationOptions options;
      options.compactExpressions=compact;
      const auto generated=generateSql(parsed->model,pg,options);
      CHECK(generated.ok());
      success(*compile(pg,generated.sql));
    }
    const auto formatted=formatSql(pg,sql);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    CHECK(formatSql(pg,formatted.sql).sql==formatted.sql);
  }
  const auto arithmetic=compile(pg,"SELECT 17 LIMIT 1+1 OFFSET NULL;");
  success(*arithmetic);
  const auto &q=arithmetic->model.front();
  CHECK(q.expressions.at(q.limit).kind==ExprKind::Binary);
  CHECK(q.expressions.at(q.limit).value=="+");
  CHECK(q.expressions.at(q.offset).kind==ExprKind::Null);
  const auto prepared=compile(pg,"SELECT 17 LIMIT $1 OFFSET $2;");
  success(*prepared);
  const auto &parameters=prepared->model.front();
  CHECK(prepared->model.types.get(parameters.expressions.at(parameters.limit).sqlType).bits==64);
  CHECK(prepared->model.types.get(parameters.expressions.at(parameters.offset).sqlType).bits==64);
  MemoryCatalog catalog;
  catalog.tables={{"audit","public","audit_items",{{"item_id",ValueType::Integer}},true,true}};
  const auto local=compile(pg,"SELECT item_id FROM audit_items LIMIT item_id;",{},&catalog,{"audit","public",pg});
  CHECK(local->syntaxValid && has(*local,DiagnosticCode::InvalidQueryShape));
  const auto correlated=compile(pg,"SELECT (SELECT 17 LIMIT audit_items.item_id) FROM audit_items;",
      {},&catalog,{"audit","public",pg});
  success(*correlated);
  const auto inner=projection(*correlated).query;
  const auto &child=correlated->model.queries.at(inner-1);
  CHECK(child.expressions.at(child.limit).binding->scope!=child.id);
}
void sqlitePaginationExpressions() {
  const auto sqlite=Dialect::SQLite;
  for (const auto *sql:{"SELECT 17 LIMIT -1 OFFSET -1;","SELECT 17 LIMIT 1-1,1+1;",
                        "SELECT 17 LIMIT ABS(-1);","SELECT 17 LIMIT 1.0;"}) {
    const auto parsed=compile(sqlite,sql);
    success(*parsed);
    const auto generated=generateSql(parsed->model,sqlite);
    CHECK(generated.ok());
    success(*compile(sqlite,generated.sql));
    const auto formatted=formatSql(sqlite,sql);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    CHECK(formatSql(sqlite,formatted.sql).sql==formatted.sql);
  }
  const auto comma=compile(sqlite,"SELECT 17 LIMIT 0,1+1;");
  success(*comma);
  const auto &q=comma->model.front();
  CHECK(q.limitSyntax==LimitSyntax::CommaLimit);
  CHECK(q.expressions.at(q.offset).value=="0");
  CHECK(q.expressions.at(q.limit).kind==ExprKind::Binary);
  MemoryCatalog catalog;
  catalog.tables={{"owned","main","audit_items",{{"item_id",ValueType::Integer},{"TRUE",ValueType::Integer}},true,true}};
  const auto boolean=compile(sqlite,"SELECT item_id FROM audit_items LIMIT TRUE;",{},&catalog,{"owned","main",sqlite});
  success(*boolean);
  CHECK(boolean->model.front().expressions.at(boolean->model.front().limit).kind==ExprKind::Boolean);
  const auto outer=compile(sqlite,"SELECT (SELECT 17 LIMIT audit_items.item_id) FROM audit_items;",
      {},&catalog,{"owned","main",sqlite});
  CHECK(outer->syntaxValid && has(*outer,DiagnosticCode::UnknownColumn));
}
void postgresAnonymousDerivedTables() {
  const auto pg=Dialect::PostgreSQL;
  const auto parsed=compile(pg,"SELECT item_id FROM (SELECT 17 AS item_id);");
  success(*parsed);
  const auto &q=parsed->model.front();
  CHECK(q.tables.front().alias.empty() && q.tables.front().name.empty());
  CHECK(q.tables.front().query && projection(*parsed).binding);
  CHECK(projection(*parsed).binding->table==0 && projection(*parsed).binding->column==0);
  const auto generated=generateSql(parsed->model,pg);
  CHECK(generated.ok());
  success(*compile(pg,generated.sql));
  CHECK(!generateSql(parsed->model,Dialect::MySQL).ok());
  const auto values=compile(pg,"SELECT column1 FROM (VALUES(17),(23));");
  success(*values);
  CHECK(projection(*values).binding.has_value());
  CHECK(values->model.front().tables.front().definition->columns.front().name=="column1");
  const auto lateral=compile(pg,
      "SELECT next_id FROM (SELECT 17 AS item_id) items CROSS JOIN LATERAL (SELECT items.item_id+1 AS next_id);");
  success(*lateral);
  CHECK(lateral->model.front().tables[1].alias.empty());
  CHECK(projection(*lateral).binding && projection(*lateral).binding->table==1);
  const auto formatted=formatSql(pg,generated.sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatSql(pg,formatted.sql).sql==formatted.sql);
}
void tiDbRecovery() {
  constexpr auto dialect = Dialect::TiDB;
  using Action = TiDbRecoveryAction;
  const NameResolutionContext names{"app", "", dialect};
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "", "current_orders", {{"id", ValueType::Integer}}});
  const auto test = [&](const char *sql, Action action) {
    const auto parsed = compile(dialect, sql, {}, &catalog, names);
    success(*parsed);
    const auto &statement = parsed->model.front();
    CHECK(statement.kind == StatementKind::TiDbRecovery && statement.tiDbRecovery->action == action);
    CHECK(statement.transactionEffect == TransactionEffect::ImplicitCommit);
    const auto generated = generateSql(parsed->model, dialect);
    CHECK(generated.ok() && !generateSql(parsed->model, Dialect::MySQL).ok());
    const auto regenerated = compile(dialect, generated.sql, {}, &catalog, names);
    success(*regenerated);
    CHECK(regenerated->model.front().tiDbRecovery->historicalName == statement.tiDbRecovery->historicalName);
    CHECK(regenerated->model.front().tiDbRecovery->job == statement.tiDbRecovery->job);
    CHECK(regenerated->model.front().tiDbRecovery->newName == statement.tiDbRecovery->newName);
    const auto formatted = formatSql(dialect, sql);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    CHECK(formatSql(dialect, formatted.sql).sql == formatted.sql);
    CHECK(formatted.sql.find(action == Action::RecoverTable || action == Action::RecoverJob
          ? "RECOVER" : "FLASHBACK") == 0);
    CHECK(dumpAST(*parsed).find("\"tiDbRecovery\"") != std::string::npos);
    CHECK(dumpModel(*parsed).find("\"tiDbRecovery\"") != std::string::npos);
  };
  test("recover table archive.orders 7;", Action::RecoverTable);
  test("recover table by job 9223372036854775807;", Action::RecoverJob);
  test("flashback table current_orders to recover;", Action::FlashbackTable);
  test("flashback schema original to renamed;", Action::FlashbackDatabase);

  ScriptContext context(dialect, &catalog, names);
  const auto dropped = compile(dialect, "DROP TABLE current_orders;", {}, &context, names);
  success(*dropped);
  CHECK(!context.observe(dropped->model, dropped->model.roots.front()));
  CHECK(!context.findTable(names, {"current_orders"}));
  auto restored = compile(dialect, "RECOVER TABLE current_orders;", {}, &context, names);
  success(*restored);
  CHECK(!context.observe(restored->model, restored->model.roots.front()));
  CHECK(context.findTable(names, {"current_orders"}));
  CHECK(!context.findTable(names, {"current_orders"})->complete);
  success(*compile(dialect, "SELECT unknown_historical_column FROM current_orders;", {}, &context, names));
  const auto occupied = compile(dialect, "FLASHBACK TABLE old_name TO current_orders;", {}, &context, names);
  CHECK(has(*occupied, DiagnosticCode::InvalidQueryShape));
  CHECK(occupied->source.slice(occupied->diagnostics.front().range) == "current_orders");
}
void tidbNativeGrammarEdges() {
  const auto dynamic=compile(Dialect::TiDB,"SELECT NOW(1+1),NOW('3'),NOW(NULL),NOW(000006),NOW(-0);");
  success(*dynamic);
  CHECK(projection(*dynamic).kind==ExprKind::Call);
  CHECK(!dynamic->model.types.get(projection(*dynamic).sqlType).precision);
  CHECK(dynamic->model.types.get(projection(*dynamic,2).sqlType).precision==0);
  CHECK(dynamic->model.types.get(projection(*dynamic,2).sqlType).nullability==Nullability::NotNull);
  CHECK(dynamic->model.types.get(projection(*dynamic,3).sqlType).precision==6);
  const auto negative=compile(Dialect::TiDB,"SELECT NOW(-1);");
  CHECK(negative->syntaxValid && has(*negative,DiagnosticCode::InvalidQueryShape));
  const auto modifiers=compile(Dialect::TiDB,"SELECT SUM(DISTINCT ALL 17),AVG(DISTINCTROW ALL 23),STD(DISTINCTROW ALL 17);");
  success(*modifiers);
  for (std::size_t i=0;i<3;++i)CHECK(projection(*modifiers,i).distinct);
  const auto modifierSql=generateSql(modifiers->model,Dialect::TiDB);
  CHECK(modifierSql.ok());
  success(*compile(Dialect::TiDB,modifierSql.sql));
  LanguageOptions noBackslash;
  noBackslash.mysqlNoBackslashEscapes=true;
  success(*compile(Dialect::TiDB,"SELECT 'item' LIKE 'i%' ESCAPE '';",noBackslash));
  const auto unicode=compile(Dialect::TiDB,"SELECT 'item' LIKE 'i%' ESCAPE '§';");
  CHECK(unicode->syntaxValid && has(*unicode,DiagnosticCode::InvalidQueryShape));
  for (const auto *sql:{"ALTER TABLE audit_items ALTER COLUMN id SET DEFAULT (17+23);",
                        "ALTER TABLE audit_items ALTER COLUMN created_at SET DEFAULT (NOW());"}) {
    const auto parsed=compile(Dialect::TiDB,sql);
    success(*parsed);
    CHECK(parsed->model.front().ddl->actions.front().defaultParenthesized);
    const auto generated=generateSql(parsed->model,Dialect::TiDB);
    CHECK(generated.ok() && generated.sql.find(" SET DEFAULT (")!=std::string::npos);
    success(*compile(Dialect::TiDB,generated.sql));
    auto corrupt=parsed->model;
    corrupt.queries.front().ddl->actions.front().defaultParenthesized=false;
    const auto rejected=generateSql(corrupt,Dialect::TiDB);
    CHECK(!rejected.ok() && rejected.sql.empty());
  }
}
void mysqlNativeFunctionSpacing() {
  for (auto dialect:{Dialect::MySQL,Dialect::MariaDB,Dialect::TiDB}) {
    LanguageOptions mode;
    mode.mysqlIgnoreSpace=true;
    for (const auto *sql:{"SELECT SUM (ALL 17);","SELECT CURDATE ();","SELECT CAST (17 AS SIGNED);"}) {
      const auto ordinary=compile(dialect,sql);
      CHECK(!ordinary->syntaxValid && has(*ordinary,DiagnosticCode::UnsupportedSyntax));
      const auto enabled=compile(dialect,sql,mode);
      success(*enabled);
      const auto generated=generateSql(enabled->model,dialect);
      CHECK(generated.ok());
      success(*compile(dialect,generated.sql));
    }
    const auto comment=compile(dialect,"SELECT SUM/**/(ALL 17);",mode);
    if (dialect==Dialect::MariaDB) success(*comment);
    else CHECK(!comment->syntaxValid && has(*comment,DiagnosticCode::UnsupportedSyntax));
    const auto generic=compile(dialect,"SELECT audit_tools.sum (17);");
    success(*generic);
    CHECK(projection(*generic).name.size()==2 && callKind(projection(*generic),dialect)==RoutineKind::Unknown);
    const auto invalid=compile(dialect,"SELECT CURDATE (1);",mode);
    CHECK(!invalid->syntaxValid && has(*invalid,DiagnosticCode::ExpectedToken));
  }
}
void explicitFunctionAll() {
  for (auto dialect:{Dialect::MySQL,Dialect::PostgreSQL,Dialect::SQLServer,Dialect::Oracle,
                    Dialect::SQLite,Dialect::MariaDB,Dialect::TiDB,Dialect::OceanBase}) {
    const auto from=dialect==Dialect::Oracle?" FROM dual":"";
    const auto parsed=compile(dialect,std::string("SELECT SUM(ALL 17)")+from+";");
    const auto normal=compile(dialect,std::string("SELECT SUM(17)")+from+";");
    success(*parsed);success(*normal);
    CHECK(projection(*parsed).kind==ExprKind::Call && !projection(*parsed).distinct && projection(*parsed).operands.size()==1);
    const auto generated=generateSql(parsed->model,dialect);
    CHECK(generated.ok() && generated.sql==generateSql(normal->model,dialect).sql);
    success(*compile(dialect,generated.sql));
  }
  for (auto dialect:{Dialect::MySQL,Dialect::MariaDB,Dialect::TiDB,Dialect::OceanBase}) {
    const auto parsed=compile(dialect,"SELECT BIT_AND(17),JSON_ARRAYAGG(17),JSON_OBJECTAGG('item',17),STD(17);");
    success(*parsed);
    for (std::size_t i=0;i<4;++i)CHECK(callKind(projection(*parsed,i),dialect)==RoutineKind::Aggregate);
  }
  const auto maria=compile(Dialect::MariaDB,"SELECT JSON_ARRAYAGG(DISTINCT 17);");
  success(*maria);
  CHECK(generateSql(maria->model,Dialect::MariaDB).ok());
  const auto incompatible=generateSql(maria->model,Dialect::MySQL);
  CHECK(!incompatible.ok() && incompatible.sql.empty());
  const auto tidb=compile(Dialect::TiDB,"SELECT STD(DISTINCT 17);");
  success(*tidb);
  CHECK(!generateSql(tidb->model,Dialect::MariaDB).ok());
}
void oracleAnonymousInlineViews() {
  const auto parsed=compile(Dialect::Oracle,
      "SELECT item_id,event_id FROM (SELECT 17 AS item_id FROM dual) "
      "CROSS JOIN (SELECT 23 AS event_id FROM dual);");
  success(*parsed);
  const auto &q=parsed->model.front();
  CHECK(q.tables.size()==2 && q.tables[0].alias.empty() && q.tables[1].alias.empty());
  CHECK(q.projections.size()==2);
  CHECK(projection(*parsed).binding && projection(*parsed,1).binding);
  const auto generated=generateSql(parsed->model,Dialect::Oracle);
  CHECK(generated.ok());
  success(*compile(Dialect::Oracle,generated.sql));
  CHECK(!generateSql(parsed->model,Dialect::MySQL).ok());
  const auto ambiguous=compile(Dialect::Oracle,
      "SELECT item_id FROM (SELECT 17 AS item_id FROM dual),(SELECT 23 AS item_id FROM dual);");
  CHECK(ambiguous->syntaxValid && has(*ambiguous,DiagnosticCode::AmbiguousColumn));
}
void sqlitePredicatePrecedence() {
  const auto parsed=compile(Dialect::SQLite,"SELECT 2=0 LIKE '0',2=0 IN (0),2 BETWEEN 0=0 AND 3,2 BETWEEN 0 AND 3=1;");
  success(*parsed);
  const auto &q=parsed->model.front();
  CHECK(projection(*parsed).value=="LIKE");
  CHECK(q.expressions.at(projection(*parsed).operands[0]).value=="=");
  CHECK(projection(*parsed,1).kind==ExprKind::In);
  CHECK(q.expressions.at(projection(*parsed,1).operands[0]).value=="=");
  CHECK(projection(*parsed,2).kind==ExprKind::Between);
  CHECK(q.expressions.at(projection(*parsed,2).operands[1]).value=="=");
  CHECK(projection(*parsed,3).kind==ExprKind::Binary && projection(*parsed,3).value=="=");
  CHECK(q.expressions.at(projection(*parsed,3).operands[0]).kind==ExprKind::Between);
  const auto generated=generateSql(parsed->model,Dialect::SQLite);
  CHECK(generated.ok());
  success(*compile(Dialect::SQLite,generated.sql));
}
void mysqlRegexpGrammar() {
  for (auto d : {Dialect::MySQL,Dialect::MariaDB,Dialect::TiDB,Dialect::OceanBase}) {
    const auto parsed=compile(d,"SELECT 'item' RLIKE '^i',NULL NOT REGEXP '^i' FROM audit_items WHERE NOT label REGEXP '^i' AND item_id=17;");
    success(*parsed);
    const auto &q=parsed->model.front();
    CHECK(projection(*parsed).kind==ExprKind::Binary && projection(*parsed).value=="REGEXP");
    CHECK(projection(*parsed,1).value=="NOT REGEXP");
    CHECK(parsed->model.types.get(projection(*parsed,1).sqlType).nullability==Nullability::Nullable);
    const auto &condition=q.expressions.at(q.where);
    CHECK(condition.value=="AND");
    const auto &negation=q.expressions.at(condition.operands.front());
    CHECK(negation.kind==ExprKind::Unary && negation.value=="NOT");
    CHECK(q.expressions.at(negation.operands.front()).value=="REGEXP");
    const auto generated=generateSql(parsed->model,d);
    CHECK(generated.ok());
    success(*compile(d,generated.sql));
    CHECK(!generateSql(parsed->model,Dialect::PostgreSQL).ok());
    // Regex syntax and collation rules differ even within the MySQL family.
    CHECK(!generateSql(parsed->model,d==Dialect::MySQL?Dialect::MariaDB:Dialect::MySQL).ok());
  }
  const auto maria=compile(Dialect::MariaDB,"SELECT 2=0 REGEXP '^0$',2=0 LIKE '0',2=0 IN (0),2=0 IS NULL;");
  success(*maria);
  const auto &query=maria->model.front();
  for (std::size_t i=0;i<3;++i) {
    const auto &comparison=projection(*maria,i);
    CHECK(comparison.kind==ExprKind::Binary && comparison.value=="=");
    const auto &predicate=query.expressions.at(comparison.operands[1]);
    CHECK(predicate.kind==(i==2?ExprKind::In:ExprKind::Binary));
  }
  CHECK(projection(*maria,3).kind==ExprKind::IsNull);
  CHECK(query.expressions.at(projection(*maria,3).operands[0]).value=="=");
  const auto roundTrip=generateSql(maria->model,Dialect::MariaDB);
  CHECK(roundTrip.ok());
  success(*compile(Dialect::MariaDB,roundTrip.sql));
  const auto mysql=compile(Dialect::MySQL,"SELECT 2=0 LIKE '0';");
  success(*mysql);
  CHECK(projection(*mysql).value=="=");
  for (const auto dialect:{Dialect::MySQL,Dialect::MariaDB,Dialect::TiDB,Dialect::OceanBase}) {
    const auto boundaries=compile(dialect,
        "SELECT 0=0 BETWEEN 0 AND 1, 0 BETWEEN 0 AND 1=1, "
        "0 BETWEEN 0 AND 1 BETWEEN 0 AND 0, 0=0 IS TRUE;");
    success(*boundaries);
    const auto &expressions=boundaries->model.front().expressions;
    CHECK(projection(*boundaries,0).value=="=");
    CHECK(expressions.at(projection(*boundaries,0).operands[1]).kind==ExprKind::Between);
    CHECK(projection(*boundaries,1).value=="=");
    CHECK(expressions.at(projection(*boundaries,1).operands[0]).kind==ExprKind::Between);
    CHECK(projection(*boundaries,2).kind==ExprKind::Between);
    CHECK(expressions.at(projection(*boundaries,2).operands[2]).kind==ExprKind::Between);
    CHECK(projection(*boundaries,3).kind==ExprKind::TruthTest);
    CHECK(expressions.at(projection(*boundaries,3).operands[0]).value=="=");
  }
}
void postgresNonAssociativeExpressions() {
  for (const auto sql:{"SELECT TRUE BETWEEN 17=17 AND TRUE;",
                       "SELECT TRUE BETWEEN 17 IS DISTINCT FROM 23 AND TRUE;"}) {
    const auto parsed=compile(Dialect::PostgreSQL,sql);
    success(*parsed);
    const auto &between=projection(*parsed);
    CHECK(between.kind==ExprKind::Between);
    const auto &low=parsed->model.front().expressions.at(between.operands[1]);
    CHECK(low.kind==ExprKind::Binary && (low.value=="=" || low.value=="IS DISTINCT FROM"));
    const auto generated=generateSql(parsed->model,Dialect::PostgreSQL);
    CHECK(generated.ok());
    success(*compile(Dialect::PostgreSQL,generated.sql));
  }
  for (const auto sql:{"SELECT 17=23=29;","SELECT TRUE IS DISTINCT FROM FALSE ISNULL;",
                       "SELECT 17 BETWEEN 0 AND 23 IN(TRUE);",
                       "SELECT TRUE BETWEEN 17 IN(17) AND TRUE;"}) {
    const auto parsed=compile(Dialect::PostgreSQL,sql);
    CHECK(!parsed->syntaxValid && has(*parsed,DiagnosticCode::ExpectedToken));
  }
  for (const auto sql:{"SELECT TRUE IS TRUE IS TRUE;","SELECT NULL ISNULL ISNULL;",
                       "SELECT 17 IN(17) IN(TRUE);","SELECT 17=ANY(ARRAY[17])=TRUE;"})
    success(*compile(Dialect::PostgreSQL,sql));
  // Fixed-token IN chains are legal; recursive comparisons are not.
  CHECK(compile(Dialect::MySQL,"SELECT 17=23=29;")->syntaxValid);
}
void sqlServerProjectionAliases() {
  MemoryCatalog catalog;
  catalog.tables={{"owned","dbo","audit_items",{{"item_id",ValueType::Integer},{"TRUE",ValueType::Integer},{"FALSE",ValueType::Integer}},true,true}};
  NameResolutionContext context{"owned","dbo",Dialect::SQLServer};
  const auto named=compile(Dialect::SQLServer,"SELECT flag=item_id,TRUE,FALSE FROM audit_items;",{},&catalog,context);
  success(*named);
  CHECK(named->model.front().projections[0].alias=="flag");
  for (std::size_t i=0;i<3;++i) {
    CHECK(projection(*named,i).kind==ExprKind::Name);
    CHECK(projection(*named,i).binding.has_value());
  }
  for (const auto sql:{"SELECT flag=17,other=23;","SELECT 'field label'=17;",
                       "SELECT [field label]=17;","SELECT TRUE=17,FALSE=23;",
                       "SELECT 17 AS 'field label';","SELECT 17 'field label';"}) {
    const auto parsed=compile(Dialect::SQLServer,sql);
    success(*parsed);
    CHECK(!parsed->model.front().projections.front().alias.empty());
    const auto generated=generateSql(parsed->model,Dialect::SQLServer);
    CHECK(generated.ok());
    success(*compile(Dialect::SQLServer,generated.sql));
    const auto formatted=formatSql(Dialect::SQLServer,sql);
    CHECK(formatted.ok());
    success(*compile(Dialect::SQLServer,formatted.sql));
  }
  const auto assignment = compile(Dialect::SQLServer, "DECLARE @flag INT; SELECT @flag=17;");
  CHECK(assignment->ok() && assignment->model.at(assignment->model.roots.back() - 1).sqlServerAssignsFromSelect());
  CHECK(!compile(Dialect::SQLServer,"SELECT flag=17 AS other;")->syntaxValid);
  CHECK(!compile(Dialect::SQLServer,"UPDATE audit_items SET item_id=17 OUTPUT flag=inserted.item_id;")->ok());
}
void postgresqlOptionalDdlNames() {
  for (const auto *sql:{"CREATE TABLE audit_empty();",
                        "CREATE TEMP TABLE audit_empty();",
                        "CREATE UNLOGGED TABLE audit_empty();",
                        "CREATE INDEX ON audit_items(item_id);",
                        "CREATE UNIQUE INDEX ON audit_items(item_id DESC) WHERE item_id>17;",
                        "CREATE INDEX ON audit_items USING \"btree\"(item_id);",
                        "CREATE INDEX ON owned.audit_items USING btree(item_id);"}) {
    const auto parsed=compile(Dialect::PostgreSQL,sql);
    success(*parsed);
    CHECK(parsed->model.front().ddl.has_value());
    const auto generated=generateSql(parsed->model,Dialect::PostgreSQL);
    CHECK(generated.ok());
    success(*compile(Dialect::PostgreSQL,generated.sql));
    for (const auto target:{Dialect::MySQL,Dialect::MariaDB,Dialect::TiDB,Dialect::OceanBase,
                            Dialect::SQLite,Dialect::SQLServer,Dialect::Oracle}) {
      const auto rejected=generateSql(parsed->model,target);
      CHECK(!rejected.ok());
      CHECK(rejected.sql.empty());
    }
  }
  const auto empty=compile(Dialect::PostgreSQL,"CREATE TABLE audit_empty();");
  CHECK(empty->model.front().ddl->definitions.empty());
  const auto unnamed=compile(Dialect::PostgreSQL,"CREATE INDEX ON audit_items(item_id);");
  CHECK(unnamed->model.front().ddl->name.empty());
  for (const auto *sql:{"CREATE INDEX ON audit_items((17));",
                        "CREATE INDEX ON audit_items((item_id+17));",
                        "CREATE INDEX ON audit_items(ABS(item_id));",
                        "CREATE INDEX ON audit_items(CAST(item_id AS INT));",
                        "CREATE INDEX ON audit_items((item_id::INT));",
                        "CREATE INDEX ON audit_items((audit_items.item_id));"}) {
    const auto parsed=compile(Dialect::PostgreSQL,sql);
    success(*parsed);
    const auto generated=generateSql(parsed->model,Dialect::PostgreSQL);
    CHECK(generated.ok());
    success(*compile(Dialect::PostgreSQL,generated.sql));
  }
  auto invalid=unnamed->model;
  invalid.queries.front().ddl->ifNotExists=true;
  const auto rejected=generateSql(invalid,Dialect::PostgreSQL);
  CHECK(!rejected.ok());
  CHECK(rejected.sql.empty());
  invalid=unnamed->model;
  invalid.queries.front().ddl->indexMethod={"pg_catalog","btree"};
  const auto invalidMethod=generateSql(invalid,Dialect::PostgreSQL);
  CHECK(!invalidMethod.ok() && invalidMethod.sql.empty());
  for (const auto *sql:{"CREATE TABLE audit_empty;","CREATE TABLE audit_empty(,);",
                        "CREATE TABLE audit_empty() AS SELECT 17;",
                        "CREATE TABLE audit_items(item_id INT) AS SELECT 17;",
                        "CREATE INDEX IF NOT EXISTS ON audit_items(item_id);",
                        "CREATE INDEX owned.audit_idx ON audit_items(item_id);",
                        "CREATE INDEX ON audit_items USING pg_catalog.btree(item_id);",
                        "CREATE INDEX ON audit_items(17);",
                        "CREATE INDEX ON audit_items(NULL);",
                        "CREATE INDEX ON audit_items(TRUE);",
                        "CREATE INDEX ON audit_items(item_id+17);",
                        "CREATE INDEX ON audit_items((item_id)+17);",
                        "CREATE INDEX ON audit_items(ABS(item_id)+17);",
                        "CREATE INDEX ON audit_items(item_id::INT);",
                        "CREATE INDEX ON audit_items(ROW(item_id));",
                        "CREATE INDEX ON audit_items(audit_items.item_id);",
                        "CREATE INDEX ON audit_items(SUM(item_id) FILTER(WHERE item_id>0));"})
    CHECK(!compile(Dialect::PostgreSQL,sql)->syntaxValid);
  const auto concurrent = compile(Dialect::PostgreSQL, "CREATE INDEX CONCURRENTLY ON audit_items(item_id);");
  CHECK(concurrent->ok() && concurrent->model.at(0).transactionEffect == TransactionEffect::ForbiddenInTransaction);
  {
    MemoryCatalog indexCatalog;
    indexCatalog.tables.push_back({"app", "public", "audit_items",
        {{"item_id", ValueType::Integer}, {"name", ValueType::String}}, true, true});
    const NameResolutionContext context{"app", "public", Dialect::PostgreSQL};
    CHECK(has(*compile(Dialect::PostgreSQL,
        "CREATE INDEX ON missing (id);", {}, &indexCatalog, context), DiagnosticCode::UnknownTable));
    CHECK(has(*compile(Dialect::PostgreSQL,
        "CREATE INDEX ON audit_items(name) INCLUDE (missing);", {}, &indexCatalog, context), DiagnosticCode::UnknownColumn));
    CHECK(has(*compile(Dialect::PostgreSQL,
        "CREATE INDEX ON audit_items(item_id COLLATE \"C\");", {}, &indexCatalog, context), DiagnosticCode::InvalidQueryShape));
  }
  for (const auto *sql:{"CREATE INDEX ON audit_items(CURRENT_DATE);",
                        "CREATE INDEX ON audit_items(random());",
                        "CREATE INDEX ON audit_items((item_id+random()));",
                        "CREATE INDEX ON audit_items(item_id) WHERE CURRENT_DATE>DATE '2020-01-01';"}) {
    const auto parsed=compile(Dialect::PostgreSQL,sql);
    CHECK(parsed->syntaxValid);
    CHECK(!parsed->ok());
    CHECK(has(*parsed,DiagnosticCode::InvalidQueryShape));
  }
  success(*compile(Dialect::PostgreSQL,"CREATE TABLE audit_items(created_at TIMESTAMP DEFAULT NOW());"));
}
void sqlServerKeywordContexts() {
  MemoryCatalog catalog;
  catalog.tables={{"owned","dbo","audit_items",{{"fillfactor",ValueType::Integer},{"LOCALTIME",ValueType::Integer},
      {"LOCALTIMESTAMP",ValueType::Integer},{"USER",ValueType::Integer},{"label",ValueType::String}},true,true}};
  const auto named=compile(Dialect::SQLServer,"SELECT [fillfactor],LOCALTIME,LOCALTIMESTAMP,[USER],USER FROM audit_items;",{},&catalog,{"owned","dbo",Dialect::SQLServer});
  success(*named);
  for (std::size_t i=0;i<4;++i) CHECK(projection(*named,i).kind==ExprKind::Name && projection(*named,i).binding);
  CHECK(projection(*named,4).kind==ExprKind::Call && projection(*named,4).type==ValueType::String);
  for (const auto sql:{"SELECT USER,CURRENT_USER,SESSION_USER,SYSTEM_USER;",
                       "SELECT COALESCE(NULL,17),NULLIF(17,23),LEFT('item',1),RIGHT('item',1);",
                       "SELECT 17 FROM audit_items WHERE CONTAINS(label,'item');",
                       "SELECT DISK,DUMP,LOAD,PRECISION,SECURITYAUDIT FROM audit_items;",
                       "CREATE TABLE audit_items(amount DOUBLE PRECISION);"}) {
    const auto parsed=compile(Dialect::SQLServer,sql);
    success(*parsed);
    const auto generated=generateSql(parsed->model,Dialect::SQLServer);
    CHECK(generated.ok());
    success(*compile(Dialect::SQLServer,generated.sql));
    const auto formatted=formatSql(Dialect::SQLServer,sql);
    CHECK(formatted.ok());
    success(*compile(Dialect::SQLServer,formatted.sql));
  }
  for (const auto sql:{"CREATE SCHEMA audit;SELECT 17;",
                       "SELECT 17;CREATE VIEW audit_v AS SELECT 17 AS item_id;",
                       "CREATE TABLE audit_items(FILLFACTOR INT);"})
    CHECK(!compile(Dialect::SQLServer,sql)->syntaxValid);
  CHECK(has(*compile(Dialect::SQLServer,"SELECT IDENTITYCOL FROM audit_items;"),DiagnosticCode::UnsupportedSyntax));
  auto fabricated=compile(Dialect::PostgreSQL,"CREATE VIEW audit_v AS SELECT 17 AS item_id;SELECT item_id FROM audit_v;")->model;
  fabricated.sourceDialect=Dialect::SQLServer;
  const auto rejected=generateSql(fabricated,Dialect::SQLServer);
  CHECK(!rejected.ok() && rejected.sql.empty());
}
void tidbDdlProductionBoundaries() {
  for (const auto sql:{"CREATE TABLE audit_items (item_id INT3,label SET('item','other'));",
                       "CREATE TABLE audit_items (item_id INT1,amount FIXED(17,2),label VARCHARACTER(23));",
                       "CREATE TABLE audit_items (item_id INT,CONSTRAINT PRIMARY KEY(item_id));",
                       "CREATE TABLE audit_items (item_id INT CONSTRAINT CHECK(item_id>0));",
                       "CREATE TABLE audit_items (`ssl` INT,`require` INT);"}) {
    const auto parsed=compile(Dialect::TiDB,sql);
    success(*parsed);
    const auto generated=generateSql(parsed->model,Dialect::TiDB);
    CHECK(generated.ok());
    success(*compile(Dialect::TiDB,generated.sql));
    const auto formatted=formatSql(Dialect::TiDB,sql);
    CHECK(formatted.ok());
    success(*compile(Dialect::TiDB,formatted.sql));
  }
  const auto generatedAuto=compile(Dialect::TiDB,"CREATE TABLE audit_items (item_id INT,next_id INT AS(item_id+1) PRIMARY KEY AUTO_INCREMENT);");
  CHECK(generatedAuto->syntaxValid && has(*generatedAuto,DiagnosticCode::InvalidQueryShape));
  const auto decimal=compile(Dialect::TiDB,"CREATE TABLE audit_items (amount FIXED(17,2));");
  success(*decimal);
  const auto type=resolveDeclaredType(decimal->model.front().ddl->definitions.front().type,Dialect::TiDB).type;
  CHECK(type.family==TypeFamily::Decimal && type.precision==17 && type.scale==2);
}
void sqliteGlobPredicates() {
  for (const auto sql:{"SELECT 'item_17' GLOB 'item_*';","SELECT 'item_17' NOT GLOB 'item_*';",
                       "SELECT NOT 'item_17' GLOB 'item_*';",
                       "SELECT 'item_17' GLOB 'item_'||'*'=1;"}) {
    const auto parsed=compile(Dialect::SQLite,sql);
    success(*parsed);
    CHECK(projection(*parsed).type==ValueType::Boolean);
    const auto generated=generateSql(parsed->model,Dialect::SQLite);
    CHECK(generated.ok());
    success(*compile(Dialect::SQLite,generated.sql));
    CHECK(!generateSql(parsed->model,Dialect::PostgreSQL).ok());
    const auto formatted=formatSql(Dialect::SQLite,sql);
    CHECK(formatted.ok());
    success(*compile(Dialect::SQLite,formatted.sql));
    CHECK(formatSql(Dialect::SQLite,formatted.sql).sql==formatted.sql);
  }
  const auto missing=compile(Dialect::SQLite,"SELECT NULL GLOB '*';");
  success(*missing);
  CHECK(missing->model.types.get(projection(*missing).sqlType).nullability==Nullability::Nullable);
  const auto negated=compile(Dialect::SQLite,"SELECT 'item_17' NOT GLOB 'item_*';");
  CHECK(projection(*negated).value=="NOT GLOB" && projection(*negated).operands.size()==2);
}
void sqlServerPaginationExpressions() {
  for (const auto sql:{"SELECT TOP(1+1) 17;","SELECT TOP 1 +1;","SELECT TOP 1.5 17;",
                       "SELECT TOP(@take+1) 17;","SELECT TOP(9%2) 17;",
                       "SELECT 17 ORDER BY 1 OFFSET @skip+1 ROWS FETCH NEXT @take+1 ROWS ONLY;",
                       "UPDATE TOP(1+1) audit_items SET item_id=17;",
                       "DELETE TOP(@take+1) FROM audit_items;"}) {
    const auto parsed=compile(Dialect::SQLServer,sql);
    success(*parsed);
    const auto generated=generateSql(parsed->model,Dialect::SQLServer);
    CHECK(generated.ok());
    success(*compile(Dialect::SQLServer,generated.sql));
    const auto formatted=formatSql(Dialect::SQLServer,sql);
    CHECK(formatted.ok());
    success(*compile(Dialect::SQLServer,formatted.sql));
    CHECK(formatSql(Dialect::SQLServer,formatted.sql).sql==formatted.sql);
  }
  const auto bare=compile(Dialect::SQLServer,"SELECT TOP 1 +1;");
  CHECK(bare->model.front().expressions.at(bare->model.front().limit).kind==ExprKind::Number);
  CHECK(projection(*bare).kind==ExprKind::Unary);
  for (const auto sql:{"SELECT TOP(-1) 17;",
                       "SELECT 17 ORDER BY 1 OFFSET -1 ROWS;",
                       "SELECT 17 ORDER BY 1 OFFSET 0 ROWS FETCH NEXT 0 ROWS ONLY;"}) {
    const auto parsed=compile(Dialect::SQLServer,sql);
    CHECK(parsed->syntaxValid && has(*parsed,DiagnosticCode::InvalidQueryShape));
  }
  CHECK(has(*compile(Dialect::SQLServer,"SELECT TOP((SELECT 1)) 17;"),DiagnosticCode::UnsupportedSyntax));
}
void oraclePaginationLiterals() {
  for (const auto sql:{"SELECT 17 FROM dual OFFSET -1 ROWS;",
                       "SELECT 17 FROM dual OFFSET NULL ROWS FETCH NEXT 1.5 ROWS ONLY;",
                       "SELECT 17 FROM dual FETCH FIRST NULL ROWS ONLY;",
                       "SELECT 17 FROM dual FETCH NEXT (1+1) ROWS ONLY;",
                       "SELECT 17 FROM dual FETCH FIRST ROWS WITH TIES;"}) {
    const auto parsed=compile(Dialect::Oracle,sql);
    success(*parsed);
    const auto generated=generateSql(parsed->model,Dialect::Oracle);
    CHECK(generated.ok());
    success(*compile(Dialect::Oracle,generated.sql));
    const auto formatted=formatSql(Dialect::Oracle,sql);
    CHECK(formatted.ok());
    success(*compile(Dialect::Oracle,formatted.sql));
  }
  const auto negative=compile(Dialect::Oracle,"SELECT 17 FROM dual FETCH FIRST -1 ROWS ONLY;");
  success(*negative);
  CHECK(negative->model.front().expressions.at(negative->model.front().limit).kind==ExprKind::Unary);
  success(*compile(Dialect::Oracle,"SELECT 17 FROM dual FETCH NEXT ABS(1) ROWS ONLY;"));
  success(*compile(Dialect::Oracle,"SELECT 17 FROM dual FETCH FIRST 17 PERCENT ROWS ONLY;"));
}
void mysqlWindowArgumentProductions() {
  const std::vector<std::pair<Dialect,std::string>> valid={
    {Dialect::MySQL,"SELECT NTILE(2) OVER(ORDER BY ABS(17)),NTH_VALUE(17,(1+1)) OVER(ORDER BY ABS(17)),LAG(17,1,0) OVER(ORDER BY ABS(17));"},
    {Dialect::MariaDB,"SELECT NTILE(1+1) OVER(ORDER BY ABS(17)),NTH_VALUE(17,1+1) OVER(ORDER BY ABS(17)),LAG(17,1+1) OVER(ORDER BY ABS(17));"},
    {Dialect::TiDB,"SELECT NTILE((1+1)) OVER(ORDER BY ABS(17)),NTH_VALUE(17,(1+1)) OVER(ORDER BY ABS(17)),LAG(17,1,0) OVER(ORDER BY ABS(17));"},
    {Dialect::OceanBase,"SELECT NTILE(1+1) OVER(ORDER BY ABS(17)),NTH_VALUE(17,(1+1)) OVER(ORDER BY ABS(17)),LAG(17,1+1,0) OVER(ORDER BY ABS(17));"}};
  for (const auto &[dialect,sql]:valid) {
    const auto parsed=compile(dialect,sql);
    success(*parsed);
    const auto formatted=formatSql(dialect,sql);
    CHECK(formatted.ok());
    success(*compile(dialect,formatted.sql));
    CHECK(formatSql(dialect,formatted.sql).sql==formatted.sql);
  }
  for (const auto sql:{"SELECT NTILE(NULL) OVER();","SELECT NTILE((1)) OVER();",
                       "SELECT LAG(17,-1) OVER();","SELECT LEAD(17,1.5) OVER();"})
    CHECK(!compile(Dialect::MySQL,sql)->syntaxValid);
  CHECK(!compile(Dialect::TiDB,"SELECT NTILE(1+1) OVER();")->syntaxValid);
  CHECK(!compile(Dialect::TiDB,"SELECT LAG(17,@step) OVER();")->syntaxValid);
  CHECK(!compile(Dialect::MariaDB,"SELECT LAG(17,1,0) OVER();")->syntaxValid);
  NameResolutionContext context;
  context.dialect=Dialect::MySQL;
  context.localPolicy=LocalNamePolicy::PreferColumns;
  context.locals.push_back({{"bucket_count"},17,ValueType::Integer});
  const std::string query="SELECT NTILE(bucket_count) OVER(ORDER BY item_id) FROM (SELECT 2 AS bucket_count,17 AS item_id) AS audit_items;";
  const auto bound=compile(Dialect::MySQL,query,{},nullptr,context);
  success(*bound);
  const auto &model=bound->model.front();
  const auto &window=projection(*bound);
  CHECK(window.kind==ExprKind::Window);
  const auto &call=model.expressions.at(window.operands.front());
  const auto &argument=model.expressions.at(call.operands.front());
  CHECK(argument.localSymbol==17 && !argument.binding);
  const auto undeclared=compile(Dialect::MySQL,query);
  CHECK(undeclared->syntaxValid && has(*undeclared,DiagnosticCode::UnknownColumn));
  for (const auto dialect:{Dialect::MySQL,Dialect::MariaDB,Dialect::TiDB}) {
    const auto zero=compile(dialect,"SELECT NTILE(0) OVER(ORDER BY ABS(17));");
    CHECK(zero->syntaxValid && has(*zero,DiagnosticCode::InvalidQueryShape));
  }
  const auto nullable=compile(Dialect::TiDB,"SELECT NTILE(NULL) OVER(ORDER BY ABS(17));");
  success(*nullable);
  CHECK(nullable->model.types.get(projection(*nullable).sqlType).nullability==Nullability::Nullable);
}
void mysqlDeleteProductions() {
  for (const auto dialect:{Dialect::MySQL,Dialect::MariaDB,Dialect::TiDB,Dialect::OceanBase}) {
    const auto wildcard=compile(dialect,"DELETE FROM item.* USING audit_other other JOIN audit_items item ON item.item_id=other.item_id;");
    success(*wildcard);
    CHECK(wildcard->model.front().deleteTargets==std::vector<std::vector<std::string>>{{"item"}});
    CHECK(wildcard->statements.front().targetInTables);
    CHECK(wildcard->model.front().targetTable==std::optional<std::size_t>(1));
    const auto hiddenTarget=compile(dialect,"DELETE FROM audit_items USING audit_items AS item;");
    CHECK(hiddenTarget->syntaxValid && has(*hiddenTarget,DiagnosticCode::UnknownTable));
    const auto generated=generateSql(wildcard->model,dialect);
    CHECK(generated.ok());
    success(*compile(dialect,generated.sql));
    for (const auto sql:{"DELETE FROM audit_items AS item USING audit_items item;",
                        "DELETE FROM audit_items item,audit_other USING audit_items,audit_other;",
                        "DELETE FROM audit_items.* WHERE item_id=17;",
                        "DELETE FROM (SELECT 17 AS item_id) item;"}) {
      const auto bad=compile(dialect,sql);
      CHECK(!bad->syntaxValid && has(*bad,DiagnosticCode::ExpectedToken));
    }
  }
  for (const auto dialect:{Dialect::MySQL,Dialect::MariaDB}) {
    const auto flags=compile(dialect,"DELETE IGNORE QUICK LOW_PRIORITY QUICK IGNORE FROM audit_items WHERE item_id=17;");
    success(*flags);
    CHECK(flags->model.front().modifiers==std::vector<std::string>({"LOW_PRIORITY","QUICK","IGNORE"}));
    const auto generated=generateSql(flags->model,dialect);
    CHECK(generated.ok());
    success(*compile(dialect,generated.sql));
    CHECK(generated.sql.find("DELETE LOW_PRIORITY QUICK IGNORE ")==0);
  }
  const auto ocean=compile(Dialect::OceanBase,"DELETE IGNORE QUICK LOW_PRIORITY QUICK FROM audit_items;");
  success(*ocean);
  const auto oceanSql=generateSql(ocean->model,Dialect::OceanBase);
  CHECK(oceanSql.ok() && oceanSql.sql.find("DELETE IGNORE LOW_PRIORITY QUICK ")==0);
  success(*compile(Dialect::OceanBase,oceanSql.sql));
  for (const auto source:{Dialect::MySQL,Dialect::TiDB,Dialect::OceanBase}) {
    const auto alias=compile(source,"DELETE FROM audit_items AS item WHERE item.item_id=17;");
    success(*alias);
  }
  const auto maria=compile(Dialect::MariaDB,"DELETE FROM audit_items AS item WHERE item.item_id=17;");
  CHECK(!maria->syntaxValid && has(*maria,DiagnosticCode::ExpectedToken));
  CHECK(!compile(Dialect::TiDB,"DELETE QUICK LOW_PRIORITY FROM audit_items;")->syntaxValid);
  const auto missingQuick=compile(Dialect::TiDB,"DELETE QUICK QUICK FROM audit_items;");
  CHECK(missingQuick->syntaxValid && has(*missingQuick,DiagnosticCode::UnknownTable));
  const auto quickTarget=compile(Dialect::TiDB,"DELETE QUICK QUICK FROM audit_items AS QUICK;");
  success(*quickTarget);
  CHECK(quickTarget->model.front().modifiers==std::vector<std::string>{"QUICK"});
  CHECK(quickTarget->model.front().deleteTargets.size()==1);
}
void mysqlTemporalGrammar() {
  for (auto d : {Dialect::MySQL,Dialect::MariaDB,Dialect::TiDB,Dialect::OceanBase}) {
    const auto parsed=compile(d,"SELECT CURDATE(),UTC_DATE,CURTIME(3),UTC_TIME,UTC_TIMESTAMP(6),NOW();");
    success(*parsed);
    const auto &types=parsed->model.types;
    CHECK(types.get(projection(*parsed,0).sqlType).family==TypeFamily::Date);
    CHECK(types.get(projection(*parsed,1).sqlType).nullability==Nullability::NotNull);
    const auto &time=types.get(projection(*parsed,2).sqlType);
    CHECK(time.family==TypeFamily::Time && time.precision==3 && time.timeZone==TimeZoneKind::Without);
    CHECK(types.get(projection(*parsed,3).sqlType).precision==0);
    const auto &timestamp=types.get(projection(*parsed,4).sqlType);
    CHECK(timestamp.family==TypeFamily::Timestamp && timestamp.precision==6 && timestamp.flavor=="datetime");
    const auto generated=generateSql(parsed->model,d);
    CHECK(generated.ok());
    const auto reparsed=compile(d,generated.sql);
    success(*reparsed);
    CHECK(reparsed->model.types.get(projection(*reparsed,4).sqlType)==timestamp);
    const auto columns=compile(d,"SELECT t.curtime,`curtime` FROM audit_clock t;");
    success(*columns);
    CHECK(projection(*columns).kind==ExprKind::Name && projection(*columns,1).kind==ExprKind::Name);
    const auto bare=compile(d,"SELECT curdate,curtime,now FROM audit_clock;");
    success(*bare);
    CHECK(projection(*bare).kind==ExprKind::Name && projection(*bare,1).kind==ExprKind::Name && projection(*bare,2).kind==ExprKind::Name);
    const auto badLiteral=compile(d,"SELECT UTC_TIMESTAMP('3');");
    CHECK(!badLiteral->syntaxValid && has(*badLiteral,DiagnosticCode::ExpectedToken));
    const auto badRange=compile(d,"SELECT UTC_TIMESTAMP(7);");
    CHECK(badRange->syntaxValid && has(*badRange,DiagnosticCode::InvalidQueryShape));
  }
}
void upstreamGrammarBoundaries() {
  for (auto d : {Dialect::MySQL,Dialect::MariaDB,Dialect::TiDB,Dialect::OceanBase}) {
    const auto xorQuery=compile(d,"SELECT 1 XOR 0 AND 1,1 OR 0 XOR 1,NULL XOR 1;");
    success(*xorQuery);
    const auto &xq=xorQuery->model.front();
    CHECK(projection(*xorQuery).value=="XOR");
    CHECK(xq.expressions.at(projection(*xorQuery).operands[1]).value=="AND");
    CHECK(projection(*xorQuery,1).value=="OR");
    CHECK(xq.expressions.at(projection(*xorQuery,1).operands[1]).value=="XOR");
    CHECK(xorQuery->model.types.get(projection(*xorQuery,2).sqlType).nullability==Nullability::Nullable);
    const auto xorSql=generateSql(xorQuery->model,d);
    CHECK(xorSql.ok());
    success(*compile(d,xorSql.sql));
    CHECK(!generateSql(xorQuery->model,Dialect::PostgreSQL).ok());
    for (const auto *query : {"COMMIT AND CHAIN RELEASE;", "ROLLBACK AND CHAIN RELEASE;",
                              "INSERT INTO t(id) SET id=17;", "SELECT + NOT EXISTS(SELECT 17);"}) {
      const auto rejected=compile(d,query);
      CHECK(!rejected->syntaxValid && has(*rejected,DiagnosticCode::ExpectedToken));
    }
    const auto mismatch=compile(d,"INSERT INTO t(id) VALUES();");
    CHECK(mismatch->syntaxValid && has(*mismatch,DiagnosticCode::InvalidQueryShape));
    const auto transaction=compile(d,"COMMIT AND CHAIN NO RELEASE;");
    success(*transaction);
    auto corrupt=transaction->model;
    corrupt.queries.front().transaction->release=TransactionEndOption::Yes;
    const auto rejected=generateSql(corrupt,d);
    CHECK(!rejected.ok() && rejected.sql.empty());
  }
  const auto natural=compile(Dialect::TiDB,"SELECT * FROM t NATURAL JOIN u;");
  success(*natural);
  const auto naturalSql=generateSql(natural->model,Dialect::TiDB);
  CHECK(naturalSql.ok() && naturalSql.sql.find("NATURAL INNER")==std::string::npos);
  success(*compile(Dialect::TiDB,naturalSql.sql));
  const auto empty=compile(Dialect::PostgreSQL,"SELECT FROM (SELECT 17 AS id) AS q;");
  success(*empty);
  CHECK(empty->model.front().projections.empty());
  const auto emptySql=generateSql(empty->model,Dialect::PostgreSQL);
  CHECK(emptySql.ok());
  success(*compile(Dialect::PostgreSQL,emptySql.sql));
  CHECK(!generateSql(empty->model,Dialect::MySQL).ok());
  const auto tsql=compile(Dialect::SQLServer,"SELECT id FROM t WHERE NOT label LIKE 'item%' AND id=17;");
  success(*tsql);
  const auto &q=tsql->model.front();
  const auto &condition=q.expressions.at(q.where);
  CHECK(condition.kind==ExprKind::Binary && condition.value=="AND");
  const auto &negation=q.expressions.at(condition.operands.front());
  CHECK(negation.kind==ExprKind::Unary && negation.value=="NOT");
  CHECK(q.expressions.at(negation.operands.front()).value=="LIKE");
  const auto generated=generateSql(tsql->model,Dialect::SQLServer);
  CHECK(generated.ok());
  success(*compile(Dialect::SQLServer,generated.sql));
}
void explicitLikeEscape() {
  for (auto dialect : {Dialect::MySQL,Dialect::PostgreSQL,Dialect::SQLServer,Dialect::Oracle,
                        Dialect::SQLite,Dialect::MariaDB,Dialect::TiDB,Dialect::OceanBase}) {
    const auto from = dialect==Dialect::Oracle ? " FROM dual" : "";
    const auto parsed=compile(dialect,std::string("SELECT 1")+from+
        " WHERE 'a_b' NOT LIKE 'a!_b' ESCAPE '!';");
    success(*parsed);
    const auto &query=parsed->model.front();
    const auto &pattern=query.expressions.at(query.where);
    CHECK(pattern.kind==ExprKind::LikeEscape && pattern.operands.size()==3);
    CHECK(pattern.value=="NOT LIKE" && pattern.type==ValueType::Boolean);
    CHECK(query.expressions.at(pattern.operands[2]).value=="!");
    CHECK(parsed->source.slice(query.expressions.at(pattern.operands[2]).origin)=="'!'");
    const auto generated=generateSql(parsed->model,dialect);
    CHECK(generated.ok() && generated.sql.find(" ESCAPE ")!=std::string::npos);
    success(*compile(dialect,generated.sql));
    auto malformed=parsed->model;
    malformed.queries.front().expressions.at(query.where).operands.pop_back();
    const auto rejected=generateSql(malformed,dialect);
    CHECK(!rejected.ok() && rejected.sql.empty());
  }
  const auto pg=compile(Dialect::PostgreSQL,"SELECT 'A_B' NOT ILIKE 'a!_b' ESCAPE '!';");
  success(*pg);
  CHECK(projection(*pg).kind==ExprKind::LikeEscape && projection(*pg).value=="NOT ILIKE");
  CHECK(!generateSql(pg->model,Dialect::SQLite).ok());
  LanguageOptions noBackslash;
  noBackslash.mysqlNoBackslashEscapes=true;
  const auto empty=compile(Dialect::MySQL,"SELECT 'a_b' LIKE 'a_b' ESCAPE '';",noBackslash);
  CHECK(empty->syntaxValid && !empty->ok() && has(*empty,DiagnosticCode::InvalidQueryShape));
  const auto sqlite=compile(Dialect::SQLite,"SELECT 'a_b' LIKE 'a§_b' ESCAPE '§';");
  success(*sqlite);
  CHECK(dumpAST(*sqlite).find("likeEscape")!=std::string::npos);
  const auto nullEscape=compile(Dialect::SQLite,"SELECT 'a_b' LIKE 'a_b' ESCAPE NULL;");
  success(*nullEscape);
  CHECK(nullEscape->model.types.get(projection(*nullEscape).sqlType).nullability==Nullability::Nullable);
  const auto mysqlNull=compile(Dialect::MySQL,"SELECT 'a_b' LIKE 'a_b' ESCAPE NULL;");
  success(*mysqlNull);
  CHECK(mysqlNull->model.types.get(projection(*mysqlNull).sqlType).nullability==Nullability::NotNull);
  CHECK(!generateSql(mysqlNull->model,Dialect::SQLite).ok());
  const auto oracleEmpty=compile(Dialect::Oracle,"SELECT 1 FROM dual WHERE 'a_b' LIKE 'a_b' ESCAPE '';");
  success(*oracleEmpty);
  const auto &oracleQuery=oracleEmpty->model.front();
  CHECK(oracleEmpty->model.types.get(oracleQuery.expressions.at(oracleQuery.where).sqlType).nullability==Nullability::Nullable);
  CHECK(!generateSql(oracleEmpty->model,Dialect::PostgreSQL).ok());
}
void sqliteEmptyInAndNullTests() {
  const auto d = Dialect::SQLite;
  for (const auto *query : {"SELECT NULL IN ();", "SELECT NULL NOT IN ();"}) {
    const auto parsed = compile(d, query);
    success(*parsed);
    const auto &predicate = projection(*parsed);
    CHECK(predicate.kind == ExprKind::In && predicate.operands.size() == 1);
    CHECK(parsed->model.types.get(predicate.sqlType).nullability == Nullability::NotNull);
    const auto generated = generateSql(parsed->model, d);
    CHECK(generated.ok());
    success(*compile(d, generated.sql));
    for (auto other : {Dialect::MySQL, Dialect::PostgreSQL, Dialect::Oracle,
                       Dialect::SQLServer, Dialect::MariaDB, Dialect::TiDB, Dialect::OceanBase}) {
      CHECK(!compile(other, other == Dialect::Oracle ?
          std::string(query).substr(0, std::string(query).size() - 1) + " FROM dual;" : query)->syntaxValid);
      const auto foreign = generateSql(parsed->model, other);
      CHECK(!foreign.ok() && foreign.sql.empty());
    }
  }
  for (const auto *query : {"SELECT NULL ISNULL;", "SELECT 1 NOTNULL;", "SELECT 1 NOT NULL;"}) {
    const auto parsed = compile(d, query);
    success(*parsed);
    CHECK(projection(*parsed).kind == ExprKind::IsNull);
    const auto generated = generateSql(parsed->model, d);
    CHECK(generated.ok());
    success(*compile(d, generated.sql));
  }
  const auto precedence = compile(d, "SELECT 3 + NULL ISNULL, NULL ISNULL AND 1 NOTNULL;");
  success(*precedence);
  CHECK(projection(*precedence).kind == ExprKind::IsNull);
  CHECK(precedence->model.front().expressions.at(projection(*precedence).operands[0]).value == "+");
  CHECK(projection(*precedence, 1).value == "AND");
  const auto derived = compile(d, "SELECT item_id FROM (SELECT 17 AS item_id);");
  success(*derived);
  CHECK(derived->model.front().tables.front().alias.empty());
  CHECK(projection(*derived).binding.has_value());
  const auto generated = generateSql(derived->model, d);
  CHECK(generated.ok());
  success(*compile(d, generated.sql));
  const auto foreign = generateSql(derived->model, Dialect::MySQL);
  CHECK(!foreign.ok() && foreign.sql.empty());
}
void postgresOperatorTokens() {
  constexpr auto pg = Dialect::PostgreSQL;
  const auto builtin = compile(pg, "SELECT 2*-3,2<=-3,2+/* gap */3,2+-- gap\n3,2% -3;");
  success(*builtin);
  const auto custom = compile(pg, "SELECT 2%-3;");
  CHECK(!custom->ok());
  CHECK(std::any_of(custom->tokens.begin(), custom->tokens.end(), [](const auto &token) {
    return token.kind == TokenKind::Symbol && token.value == "%-" &&
           token.range.begin == 8 && token.range.end == 10;
  }));
  CHECK(!compile(pg, "SELECT 2!=-3;")->ok());
  CHECK(!compile(pg, "SELECT 2+-*3;")->ok());
  success(*compile(Dialect::SQLite, "SELECT 2%-3;"));
}
void distributedDdl() {
  const auto tidb = Dialect::TiDB, ob = Dialect::OceanBase;
  const auto ti = compile(tidb, "CREATE TABLE a(id BIGINT /*T![auto_rand] AUTO_RANDOM(7,60) */, "
                           "PRIMARY KEY(id) /*T![clustered_index] CLUSTERED */) /*T! PRE_SPLIT_REGIONS=4 */;");
  success(*ti);
  CHECK(ti->statements.front().ddl->definitions.front().autoRandom->shardBits == 7);
  CHECK(ti->model.front().ddl->definitions.front().autoRandom->rangeBits == 60);
  CHECK(ti->model.front().ddl->constraints.front().clustering == PrimaryKeyClustering::Clustered);
  CHECK(std::get<std::uint64_t>(ti->model.front().ddl->distribution.front().value) == 4);
  CHECK(ti->source.slice(ti->model.front().ddl->definitions.front().autoRandom->origin) == "AUTO_RANDOM(7,60)");
  const auto nativeTi = generateSql(ti->model, tidb);
  CHECK(nativeTi.ok() && nativeTi.sql.find("AUTO_RANDOM(7, 60)") != std::string::npos);
  success(*compile(tidb, nativeTi.sql));
  CHECK(!generateSql(ti->model, Dialect::MySQL).ok());
  const auto views = compile(ob, "CREATE TABLEGROUP g SHARDING='NONE'; ALTER TABLE t SET TABLEGROUP=''; "
                                 "CREATE INDEX i ON t(id) GLOBAL; SHOW CREATE TABLEGROUP g;");
  success(*views);
  CHECK(views->model.at(0).ddl->object == ObjectKind::TableGroup);
  CHECK(std::holds_alternative<std::monostate>(views->model.at(1).ddl->distribution.front().value));
  CHECK(views->model.at(2).ddl->indexScope == IndexScope::Global);
  const auto nativeOb = generateSql(views->model, ob);
  CHECK(nativeOb.ok());
  success(*compile(ob, nativeOb.sql));
  CHECK(!generateSql(views->model, Dialect::MySQL).ok());
  const auto inspection = compile(tidb, "ADMIN SHOW DDL JOBS 3 WHERE JOB_ID > 1;");
  success(*inspection);
  CHECK(inspection->model.front().inspection->jobCount == 3);
  CHECK(generateSql(inspection->model, tidb).ok());
  CHECK(projection(*compile(tidb, "SELECT TIDB_VERSION();")).type == ValueType::String);
}
void dialects() {
  postgresOperatorTokens();
  distributedDdl();
  for (auto d :
       {Dialect::MySQL, Dialect::PostgreSQL, Dialect::Oracle, Dialect::SQLite,
        Dialect::SQLServer, Dialect::MariaDB, Dialect::OceanBase, Dialect::TiDB}) {
    CHECK(parseDialect(dialectName(d)) == d);
    auto c = compile(
        d,
        "SELECT t.id, 1 + 2 * 3 AS score FROM items t WHERE t.id BETWEEN 1 AND "
        "5 ORDER BY score DESC;");
    success(*c);
    CHECK(c->statements.size() == 1);
    CHECK(c->model[0].scope.tables.size() == 1);
    CHECK(!c->model[0].catalogChecked);
    auto ddl = compile(d, "CREATE TABLE t (id int)");
    success(*ddl);
    CHECK(ddl->model[0].kind == StatementKind::Create);
    CHECK(ddl->model[0].ddl.has_value());
  }
  success(*compile(Dialect::PostgreSQL,"SELECT value,t.select FROM t;"));
  success(*compile(Dialect::MySQL,"SELECT t.from,t.order FROM t;"));
  CHECK(!compile(Dialect::PostgreSQL,"SELECT t. FROM t;")->ok());
  CHECK(!compile(Dialect::Oracle,"SELECT t.FROM FROM t;")->ok());
  CHECK(!parseDialect("other"));
  {
    const auto pg = Dialect::PostgreSQL, my = Dialect::MySQL, ms = Dialect::SQLServer;
    const auto partial = compile(pg, "SELECT d.renamed,d.keep FROM (SELECT 1 AS old,2 AS keep) AS d(renamed);");
    success(*partial);
    CHECK(partial->model.front().tables.front().columnAliases == std::vector<std::string>{"renamed"});
    CHECK(projection(*partial,0).binding && projection(*partial,0).binding->column == 0);
    CHECK(projection(*partial,1).binding && projection(*partial,1).binding->column == 1);
    CHECK(has(*compile(pg, "SELECT d.old FROM (SELECT 1 AS old,2 AS keep) AS d(renamed);"), DiagnosticCode::UnknownColumn));
    CHECK(has(*compile(pg, "SELECT d.x FROM (SELECT 1) AS d(x,y);"), DiagnosticCode::InvalidQueryShape));
    success(*compile(pg, "SELECT 1 FROM (SELECT 1,2) AS d(x,x);"));
    CHECK(has(*compile(pg, "SELECT d.x FROM (SELECT 1,2) AS d(x,x);"), DiagnosticCode::AmbiguousColumn));
    for (const auto d : {my, ms}) {
      const auto all = compile(d, "SELECT d.x,d.y FROM (SELECT 1 AS a,2 AS b) AS d(x,y);");
      success(*all);
      CHECK(projection(*all,1).binding && projection(*all,1).binding->column == 1);
      const auto generated = generateSql(all->model, d);
      CHECK(generated.ok());
      success(*compile(d, generated.sql));
      CHECK(has(*compile(d, "SELECT x FROM (SELECT 1 AS a,2 AS b) AS d(x);"), DiagnosticCode::InvalidQueryShape));
      CHECK(has(*compile(d, "SELECT 1 FROM (SELECT 1,2) AS d(x,x);"), DiagnosticCode::DuplicateAlias));
    }
    // Unknown '*' arity cannot assign a typed later expression to the first alias.
    const auto offline = compile(my, "SELECT d.x FROM (SELECT *, 1 AS later FROM unavailable) AS d(x,y);");
    success(*offline);
    CHECK(projection(*offline).binding && projection(*offline).type == ValueType::Unknown);

    const auto constructor = compile(ms,
        "SELECT d.id,d.n FROM (VALUES (1,4),(2,NULL)) AS d(id,n);");
    success(*constructor);
    const auto id = constructor->model.front().tables.front().query;
    CHECK(constructor->model.queries.at(id - 1).sqlServerValueConstructor);
    CHECK(projection(*constructor,1).binding && projection(*constructor,1).binding->column == 1);
    CHECK(!compile(ms, "VALUES (1),(2);")->ok());
    CHECK(!compile(ms, "SELECT d.x FROM (VALUES (1)) AS d;")->ok());
    CHECK(!compile(ms, "SELECT d.x FROM (VALUES (1,2),(3)) AS d(x,y);")->ok());
    const auto lateral = compile(ms,
        "SELECT r.n FROM (SELECT 1 AS id) l CROSS APPLY (VALUES (l.id),(l.id+1)) r(n);");
    success(*lateral);
    const auto &nested = lateral->model.queries.at(lateral->model.front().tables.at(1).query - 1);
    CHECK(nested.scope.parent == lateral->model.front().id);
    CHECK(nested.expressions.at(nested.rows.at(0).at(0)).binding);
    const auto generated = generateSql(lateral->model, ms);
    CHECK(generated.ok());
    success(*compile(ms, generated.sql));
  }
  for (const auto dialect : {Dialect::MySQL, Dialect::PostgreSQL}) {
    for (const auto *query : {
             "TABLE items ORDER BY id LIMIT 5;",
             "TABLE items UNION ALL TABLE archived_items;",
             "SELECT id FROM items WHERE id IN (TABLE archived_items);",
             "INSERT INTO items TABLE archived_items;"}) {
      const auto compiled = compile(dialect, query);
      success(*compiled);
      CHECK(std::any_of(compiled->model.begin(), compiled->model.end(),
                        [](const auto &q) { return q.tableQuery == TableQuerySyntax::Table; }));
      const auto generated = generateSql(compiled->model, dialect);
      CHECK(generated.ok());
      success(*compile(dialect, generated.sql));
    }
    const auto bad = compile(dialect, "TABLE items WHERE id=1;");
    CHECK(!bad->syntaxValid && has(*bad, DiagnosticCode::ExpectedToken));
  }
  auto only = compile(Dialect::PostgreSQL, "TABLE ONLY (public.items) ORDER BY id;");
  success(*only);
  CHECK(only->model.front().tableQuery == TableQuerySyntax::Only);
  const auto explicitDescendants = compile(Dialect::PostgreSQL, "TABLE public.items *;");
  success(*explicitDescendants);
  CHECK(explicitDescendants->model.front().tableQuery == TableQuerySyntax::IncludeDescendants);
  CHECK(has(*compile(Dialect::SQLite, "TABLE items;"), DiagnosticCode::UnsupportedSyntax));
  for (const auto dialect : {Dialect::MySQL, Dialect::PostgreSQL, Dialect::SQLite}) {
    const bool mysql = dialect == Dialect::MySQL;
    const auto sql = mysql ? "VALUES ROW(1,'a'), ROW(2,'b');" : "VALUES (1,'a'), (2,'b');";
    const auto values = compile(dialect, sql);
    success(*values);
    CHECK(values->model.front().valuesQuery && values->model.front().rows.size() == 2);
    CHECK(values->model.front().projections.front().alias == (mysql ? "column_0" : "column1"));
    CHECK(values->model.types.get(projection(*values).sqlType).family == TypeFamily::Integer);
    const auto emitted = generateSql(values->model, dialect);
    CHECK(emitted.ok());
    success(*compile(dialect, emitted.sql));
  }
  const auto unequal = compile(Dialect::PostgreSQL, "VALUES (1), (2,3);");
  CHECK(unequal->syntaxValid && has(*unequal, DiagnosticCode::InvalidQueryShape));
  CHECK(!compile(Dialect::SQLite, "VALUES (1),(2) ORDER BY 1;")->syntaxValid);
  CHECK(!compile(Dialect::SQLite, "SELECT 1 UNION ALL VALUES (2) LIMIT 1;")->syntaxValid);
  auto derivedValues = compile(Dialect::PostgreSQL, "SELECT v.column1 FROM (VALUES(1), (2)) v;");
  success(*derivedValues);
  CHECK(projection(*derivedValues).binding.has_value());
  CHECK(derivedValues->model.types.get(projection(*derivedValues).sqlType).family == TypeFamily::Integer);
  success(*compile(Dialect::PostgreSQL, "WITH RECURSIVE s(n) AS (VALUES (1) UNION ALL "
                                      "SELECT n+1 FROM s WHERE n<3) SELECT n FROM s;"));
  const auto forward = compile(Dialect::PostgreSQL,
      "WITH RECURSIVE a(v) AS (SELECT (SELECT k FROM b) AS v), b(k) AS (SELECT 7) SELECT v FROM a;");
  success(*forward);
  const auto &orderedCtes=forward->model.front().ctes;
  CHECK(orderedCtes.size()==2 && orderedCtes[0].name=="a" && orderedCtes[0].query>orderedCtes[1].query);
  CHECK(projection(*forward).binding);
  CHECK(has(*compile(Dialect::PostgreSQL,
      "WITH RECURSIVE a AS (SELECT * FROM b),b AS (SELECT * FROM a) SELECT * FROM a;"),
      DiagnosticCode::UnsupportedSyntax));
  success(*compile(Dialect::PostgreSQL,
      "WITH RECURSIVE a(v) AS (WITH b(v) AS (SELECT 4) SELECT v FROM b), "
      "b(v) AS (SELECT v FROM a) SELECT v FROM b;"));
  const auto partial = compile(Dialect::PostgreSQL,
      "WITH s(a) AS (SELECT 1 AS old,2 AS kept) SELECT s.a,s.kept FROM s;");
  success(*partial);
  const auto &partialCte = partial->model.front().ctes.front();
  CHECK(partialCte.columns == std::vector<std::string>{"a"} && partialCte.definition &&
        partialCte.definition->arityKnown && partialCte.definition->columns.size() == 2);
  CHECK(projection(*partial, 1).binding && projection(*partial, 1).binding->column == 1);
  const auto unknown = compile(Dialect::PostgreSQL,
      "WITH s(a) AS (SELECT * FROM offline_table) SELECT s.a,s.unknown_remainder FROM s;");
  success(*unknown);
  const auto &unknownCte = unknown->model.front().ctes.front();
  CHECK(!unknownCte.definition->arityKnown && unknownCte.definition->columns.front().name == "a");
  CHECK(!projection(*unknown).binding && !projection(*unknown, 1).binding);
  CHECK(has(*compile(Dialect::PostgreSQL, "WITH s(a,b) AS (SELECT 1) SELECT a FROM s;"),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(Dialect::MySQL, "WITH s(a) AS (SELECT 1,2 AS kept) SELECT a FROM s;"),
            DiagnosticCode::InvalidQueryShape));
  const auto keywordAlias = compile(Dialect::PostgreSQL,
      "SELECT sub.select FROM (SELECT 1 AS select) sub;");
  success(*keywordAlias);
  CHECK(projection(*keywordAlias).binding);
  for (const auto &[dialect, sql] : std::vector<std::pair<Dialect, const char *>>{
      {Dialect::PostgreSQL, "SELECT value FROM t ORDER BY value OFFSET 1 ROW FETCH NEXT 2 ROWS WITH TIES;"},
      {Dialect::PostgreSQL, "SELECT value FROM t ORDER BY value FETCH FIRST ROW WITH TIES OFFSET 1;"},
      {Dialect::Oracle, "SELECT n FROM t ORDER BY n FETCH FIRST 2 ROWS WITH TIES;"},
      {Dialect::Oracle, "SELECT n FROM t FETCH FIRST 2 ROWS WITH TIES;"},
      {Dialect::SQLServer, "SELECT TOP (2) WITH TIES n FROM t ORDER BY n;"}}) {
    const auto limited = compile(dialect, sql);
    success(*limited);
    CHECK(limited->model.front().limitWithTies);
    const auto generated = generateSql(limited->model, dialect);
    CHECK(generated.ok());
    const auto roundTrip = compile(dialect, generated.sql);
    success(*roundTrip);
    CHECK(roundTrip->model.front().limitWithTies);
  }
  success(*compile(Dialect::PostgreSQL, "SELECT 1 FETCH FIRST ROW ONLY;"));
  CHECK(!compile(Dialect::PostgreSQL, "SELECT 1 FETCH FIRST ROW WITH TIES;")->ok());
  CHECK(!compile(Dialect::PostgreSQL, "SELECT 1 OFFSET 1 LIMIT ALL FETCH FIRST ROW ONLY;")->ok());
  CHECK(!compile(Dialect::SQLServer, "SELECT TOP (2) WITH TIES n FROM t;")->ok());
  CHECK(!compile(Dialect::SQLServer, "SELECT n FROM t ORDER BY n OFFSET 1 ROW FETCH NEXT 2 ROWS WITH TIES;")->ok());
  MemoryCatalog applyCatalog;
  TableDefinition items;
  items.name = "items";
  items.columns = {{"id", ValueType::Integer}};
  applyCatalog.tables.push_back(items);
  for (auto keyword : {"CROSS APPLY", "OUTER APPLY"}) {
    const auto sql = "SELECT a.id, r.n FROM items a " + std::string(keyword) +
                     " (SELECT a.id AS n) r;";
    const auto apply = compile(Dialect::SQLServer, sql, {}, &applyCatalog);
    success(*apply);
    const auto &root = apply->model.front();
    CHECK(root.relations.back().lateral);
    const auto &right = apply->model.at(root.tables.at(1).query - 1);
    CHECK(right.scope.parent == root.id && right.scope.parentTables == std::vector<std::size_t>{0});
    const auto &binding = right.expressions[right.projections.front().expression].binding;
    CHECK(binding && binding->scope == root.id && binding->table == 0);
    if (std::string(keyword) == "OUTER APPLY")
      CHECK(apply->model.types.get(projection(*apply, 1).sqlType).nullability == Nullability::Nullable);
    const auto emitted = generateSql(apply->model, Dialect::SQLServer);
    CHECK(emitted.ok() && emitted.sql.find(keyword) != std::string::npos);
    success(*compile(Dialect::SQLServer, emitted.sql, {}, &applyCatalog));
  }
  const auto outOfScope = compile(Dialect::SQLServer,
      "SELECT r.n FROM items a CROSS APPLY (SELECT b.id AS n) r JOIN items b ON a.id=b.id;",
      {}, &applyCatalog);
  CHECK(outOfScope->syntaxValid && has(*outOfScope, DiagnosticCode::UnknownColumn));
  CHECK(!compile(Dialect::SQLServer,
                 "SELECT r.n FROM items a CROSS APPLY (SELECT 1 AS n) r ON 1=1;")->syntaxValid);
  const auto lateral = compile(Dialect::PostgreSQL,
      "SELECT r.n FROM items a LEFT JOIN LATERAL (SELECT a.id AS n) r ON TRUE;", {}, &applyCatalog);
  success(*lateral);
  CHECK(lateral->statements.front().relations.back().condition != 0);
  CHECK(lateral->model.front().relations.back().lateral && lateral->model.front().relations.back().condition == 0);
  CHECK(has(*compile(Dialect::PostgreSQL,
      "SELECT r.n FROM items a LEFT JOIN LATERAL (SELECT a.id AS n) r ON r.n>0;", {}, &applyCatalog),
      DiagnosticCode::UnsupportedSyntax));
  success(*compile(Dialect::Oracle,
      "SELECT r.n FROM items a CROSS APPLY (SELECT a.id AS n FROM dual) r;"));
}
void precedence() {
  auto c = compile(Dialect::PostgreSQL,
                   "SELECT 1+2*3, -2+4, NOT a=1 AND b=2 OR c=3 FROM t");
  success(*c);
  const auto &m = c->model[0];
  CHECK(projection(*c).value == "+");
  CHECK(m.expressions[projection(*c).operands[1]].value == "*");
  CHECK(projection(*c, 2).value == "OR");
  const auto &andExpr = m.expressions[projection(*c, 2).operands[0]];
  CHECK(andExpr.value == "AND");
  CHECK(m.expressions[andExpr.operands[0]].value == "NOT");
  auto scientific = compile(Dialect::MySQL, "SELECT 1e-3 + .5");
  success(*scientific);
  CHECK(scientific->model[0].expressions[1].value == "1e-3");
  CHECK(scientific->model[0].expressions[1].type == ValueType::Decimal);
}
void sqlServerRankedFullTextRows() {
  constexpr auto dialect = Dialect::SQLServer;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "dbo", "docs",
      {{"id", ValueType::Integer}, {"title", ValueType::String}, {"body", ValueType::String}}});
  const NameResolutionContext names{"app","dbo",dialect};
  LanguageOptions options;
  options.describeQueryOutput = true;
  const auto sql = "SELECT d.id, r.[KEY], r.RANK FROM dbo.docs AS d "
                   "JOIN CONTAINSTABLE(app..docs, (title,body), N'metal', 5, LANGUAGE 0x409) r "
                   "ON d.id=r.[KEY] ORDER BY r.RANK DESC";
  const auto c = compile(dialect, sql, options, &catalog, names);
  success(*c);
  const auto &search = *c->model.front().tables.at(1).sqlServerFunction;
  CHECK(search.kind == SqlServerRowFunction::ContainsTable && search.arguments.size() == 3 && search.fullText);
  CHECK((search.fullText->relation == std::vector<std::string>{"app", "", "docs"}));
  CHECK(search.fullText->columns.size() == 2 && search.fullText->language && search.fullText->limit);
  CHECK(c->queryOutput && c->queryOutput->columns.at(2).type == ValueType::Integer);
  const auto &row = c->model.front();
  CHECK(c->model.types.get(row.expressions.at(row.projections.at(2).expression).sqlType).bits == 32);
  CHECK(c->model.types.get(row.expressions.at(row.projections.at(1).expression).sqlType).family == TypeFamily::Unknown);
  CHECK(dumpAST(*c).find("\"fullTextRowSource\"") != std::string::npos);
  CHECK(dumpModel(*c).find("\"rankLimit\":true") != std::string::npos);
  const auto emitted = generateSql(c->model, dialect);
  CHECK(emitted.ok());
  success(*compile(dialect, emitted.sql, options, &catalog, names));
  CHECK(!generateSql(c->model, Dialect::PostgreSQL).ok());
  CHECK(has(*compile(dialect,
      "SELECT * FROM FREETEXTTABLE(dbo.docs, title, N'x', LANGUAGE 0x123456789) r", options, &catalog, names),
      DiagnosticCode::InvalidQueryShape));
}

void tiDbHistoricalTransactions() {
  constexpr auto ti = Dialect::TiDB;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "", "items", {{"current_amount", ValueType::Integer}}});
  const NameResolutionContext names{"app", "", ti};
  const std::string timestamp = "AS OF TIMESTAMP '2026-10-18 14:15:16'";
  const auto script = "SET SESSION TRANSACTION READ ONLY " + timestamp +
      "; SELECT 1; SELECT old_amount FROM items; SELECT current_amount FROM items;";
  const auto checked = compile(ti, script, {}, &catalog, names);
  success(*checked);
  const auto &roots = checked->model.roots;
  const auto root = [&](std::size_t i) -> const auto & { return checked->model.at(roots[i] - 1); };
  CHECK(root(0).transaction->action == TransactionAction::SetSnapshot);
  CHECK(root(0).transaction->tiDbExplicitSession && root(0).transaction->tiDbSnapshot);
  CHECK(root(1).context.tiDbReadContext == TiDbReadContext::NextSnapshot);
  CHECK(root(2).context.tiDbReadContext == TiDbReadContext::NextSnapshot);
  CHECK(!root(2).tables.front().definition);
  CHECK(root(3).context.tiDbReadContext == TiDbReadContext::Current);
  CHECK(root(3).tables.front().definition);
  CHECK(dumpModel(*checked).find("\"explicitSession\":true") != std::string::npos);
  const auto regenerated = generateSql(checked->model, ti);
  CHECK(regenerated.ok());
  CHECK(regenerated.sql.find("SET SESSION TRANSACTION READ ONLY AS OF TIMESTAMP") != std::string::npos);
  success(*compile(ti, regenerated.sql, {}, &catalog, names));
  CHECK(!generateSql(checked->model, Dialect::MySQL).ok());

  ScriptContext state(ti, &catalog, names);
  const auto compiled = compile(ti, "START TRANSACTION READ ONLY " + timestamp, {}, &state, names);
  success(*compiled);
  CHECK(!state.observe(compiled->model, compiled->model.roots.front()));
  success(*compile(ti, "SELECT old_amount FROM items", {}, &state, names));
  CHECK(has(*compile(ti, "UPDATE items SET current_amount=0", {}, &state, names),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(ti, "SELECT current_amount FROM items " + timestamp, {}, &state, names),
            DiagnosticCode::InvalidQueryShape));
  const auto rollback = compile(ti, "ROLLBACK", {}, &state, names);
  success(*rollback);
  CHECK(!state.observe(rollback->model, rollback->model.roots.front()));
  CHECK(has(*compile(ti, "SELECT old_amount FROM items", {}, &state, names), DiagnosticCode::UnknownColumn));
}
void tiDbExplainQueries() {
  constexpr auto ti = Dialect::TiDB;
  const std::string raw = "DESCRIBE ANALYZE FORMAT = TIDB_JSON SELECT id FROM items;";
  const auto checked = compile(ti, raw);
  success(*checked);
  const auto &plan = checked->model.front();
  CHECK(plan.tiDbExplain && plan.tiDbExplain->analyze);
  CHECK(plan.tiDbExplain->format == TiDbExplainFormat::TiDbJson);
  CHECK(checked->model.at(plan.source - 1).kind == StatementKind::Select);
  CHECK(dumpAST(*checked).find("\"format\":\"tidb_json\"") != std::string::npos);
  CHECK(dumpModel(*checked).find("\"analyze\":true") != std::string::npos);
  const auto generated = generateSql(checked->model, ti);
  CHECK(generated.ok() && generated.sql.find("EXPLAIN ANALYZE FORMAT = 'tidb_json'") != std::string::npos);
  success(*compile(ti, generated.sql));
  CHECK(!generateSql(checked->model, Dialect::MySQL).ok());
  const auto connection = compile(ti, "EXPLAIN FORMAT=BRIEF FOR CONNECTION 18446744073709551615;");
  success(*connection);
  CHECK(connection->model.front().tiDbExplain->connection == UINT64_MAX);
  CHECK(!connection->model.front().source);
  CHECK(generateSql(connection->model, ti).ok());
  CHECK(!compile(ti, "EXPLAIN ANALYZE FOR CONNECTION 7")->syntaxValid);
  CHECK(!compile(ti, "EXPLAIN FORMAT=JSON SELECT 1")->ok());
  CHECK(!compile(ti, "EXPLAIN items 'id'")->ok());
  CHECK(formatSql(ti, "EXPLAIN ANALYZE UPDATE items SET v=5 WHERE id=7;").ok());
}
void tiDbIndexAdvisorCommands() {
  constexpr auto ti = Dialect::TiDB;
  LanguageOptions language;
  language.tiDbVersion = parseEngineVersion("8.5.3");
  const std::string sql = "recommend index run for 'SELECT a FROM items WHERE name = ''a;b''' "
                          "WITH max_num_index=2, max_index_columns=3, timeout='1m20.5s';";
  const auto compiled = compile(ti, sql, language);
  success(*compiled);
  const auto &query = compiled->model.front();
  CHECK(query.kind == StatementKind::TiDbIndexAdvisor && query.tiDbIndexAdvisor);
  const auto &advisor = *query.tiDbIndexAdvisor;
  CHECK(advisor.action == TiDbAdvisorAction::Run && advisor.options.size() == 3);
  CHECK(query.expressions.at(advisor.queryText).value == "SELECT a FROM items WHERE name = 'a;b'");
  CHECK(std::get<std::uint64_t>(advisor.options.front().value) == 2);
  CHECK(std::get<std::string>(advisor.options.back().value) == "1m20.5s");
  CHECK(dumpAST(*compiled).find("\"indexAdvisor\":{\"action\":\"RUN\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"name\":\"timeout\"") != std::string::npos);
  const auto generated = generateSql(compiled->model, ti);
  CHECK(generated.ok());
  success(*compile(ti, generated.sql, language));
  CHECK(!generateSql(compiled->model, Dialect::MySQL).ok());
  FormatOptions formatting;
  formatting.language = language;
  const auto fmt = formatSql(ti, sql, {}, formatting);
  CHECK(fmt.ok() && fmt.syntaxSupported);
  success(*compile(ti, fmt.sql, language));
  CHECK(formatSql(ti, fmt.sql, {}, formatting).sql == fmt.sql);
  auto old = language;
  old.tiDbVersion = parseEngineVersion("8.4.0");
  CHECK(has(*compile(ti, sql, old), DiagnosticCode::UnsupportedVersion));
  ConversionOptions conversion;
  conversion.language = language;
  CHECK(convertSql(ti, ti, sql, conversion).ok());
  CHECK(!convertSql(ti, Dialect::MySQL, sql, conversion).ok());
  conversion.targetLanguage = old;
  CHECK(!convertSql(ti, ti, sql, conversion).ok());

  for (const auto *command : {"RECOMMEND INDEX SHOW", "RECOMMEND INDEX RUN",
                             "RECOMMEND INDEX RUN WITH max_num_query=10",
                             "RECOMMEND INDEX SET timeout='+.5s', max_num_index=3, max_num_query=50"})
    success(*compile(ti, command, language));
  for (const auto *command : {"RECOMMEND INDEX SHOW OPTION", "RECOMMEND INDEX SET",
      "RECOMMEND INDEX APPLY 1", "RECOMMEND INDEX IGNORE 1", "RECOMMEND INDEX RUN FOR SELECT 1",
      "RECOMMEND INDEX SET MAX_NUM_INDEX=2", "RECOMMEND INDEX SET max_num_index=0",
      "RECOMMEND INDEX SET max_num_index='2'", "RECOMMEND INDEX SET timeout='soon'",
      "RECOMMEND INDEX SET timeout='-1s'", "RECOMMEND INDEX SET timeout='3000000h'",
      "RECOMMEND INDEX SET max_num_query=9223372036854775808",
      "RECOMMEND INDEX RUN WITH timeout=2", "RECOMMEND INDEX RUN WITH max_num_index=1+1"})
    CHECK(!compile(ti, command, language)->ok());

  language.checkEmbeddedSql = true;
  const auto innerError = checkSqlScript(ti, "RECOMMEND INDEX RUN FOR 'SELECT FROM items';", language);
  CHECK(innerError.ok() && !innerError.runtimeDiagnostics.empty());
}
void oracleGroupingAliases() {
  constexpr auto ora = Dialect::Oracle;
  LanguageOptions current;
  current.oracleMajor = 23;
  current.oracleReleaseUpdate = 26;
  auto old = current;
  old.oracleMajor = 19;
  old.oracleReleaseUpdate = 28;
  MemoryCatalog catalog;
  const NameResolutionContext names{"APP", "PUBLIC", ora};
  catalog.tables.push_back({"APP", "PUBLIC", "SALES", {{"X", ValueType::Integer}, {"Y", ValueType::Integer}}});
  const std::string sql = "SELECT x + 1 AS bucket, COUNT(*) AS found FROM sales "
                          "GROUP BY bucket HAVING COALESCE(found, 0) > 1 ORDER BY bucket;";
  const auto compileWith = [&](std::string query, const LanguageOptions &language) {
    return compile(ora, std::move(query), language, &catalog, names);
  };
  const auto parsed = compileWith(sql, current);
  success(*parsed);
  const auto &query = parsed->model.front();
  CHECK(query.expressions.at(query.groupBy.front()).outputColumn == 0);
  CHECK(std::any_of(query.expressions.begin(), query.expressions.end(), [](const auto &entry) {
    return entry.name == std::vector<std::string>{"FOUND"} && entry.outputColumn == 1;
  }));
  CHECK(has(*compileWith(sql, old), DiagnosticCode::UnknownColumn));

  FormatOptions formatting;
  formatting.language = current;
  const auto formatted = formatSql(ora, sql, {}, formatting);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compileWith(formatted.sql, current));
  CHECK(formatSql(ora, formatted.sql, {}, formatting).sql == formatted.sql);
  ConversionOptions convert;
  convert.catalog = &catalog;
  convert.names = names;
  convert.language = current;
  convert.targetLanguage = old;
  const auto legacy = convertSql(ora, ora, sql, convert);
  CHECK(legacy.ok());
  CHECK(std::count_if(legacy.changes.begin(), legacy.changes.end(), [](const auto &entry) {
    return entry.kind == ConversionChangeKind::GroupingAlias;
  }) == 2);
  success(*compileWith(legacy.sql, old));
  convert.targetLanguage.reset();
  CHECK(convertSql(ora, Dialect::PostgreSQL, sql, convert).ok());

  for (const auto *valid : {
      "SELECT x+1 AS k, y+2 AS r, COUNT(*) AS n FROM sales GROUP BY GROUPING SETS ((k), (r)) HAVING n>0",
      "SELECT x+1 AS \"mixedCase\", COUNT(*) AS \"Found\" FROM sales GROUP BY \"mixedCase\" HAVING \"Found\">1",
      "SELECT x+1 AS k, COUNT(*) AS n FROM sales HAVING n>1 GROUP BY k ORDER BY k",
      "SELECT x AS k, COUNT(*) AS x FROM sales GROUP BY k HAVING x=2"})
    success(*compileWith(valid, current));
  for (const auto *invalid : {
      "SELECT y+1 AS x, COUNT(*) FROM sales GROUP BY x",
      "SELECT x+1 AS k, COUNT(*) FROM sales GROUP BY k+0",
      "SELECT x AS k, y AS k, COUNT(*) FROM sales GROUP BY k",
      "SELECT x, COUNT(*) AS n FROM sales GROUP BY n",
      "SELECT x, COUNT(*) FROM sales HAVING COUNT(*)>1 GROUP BY x HAVING COUNT(*)<10",
      "SELECT y, COUNT(*) AS x FROM sales GROUP BY y HAVING x>1",
      "SELECT x AS \"mixedCase\", COUNT(*) FROM sales GROUP BY mixedCase"})
    CHECK(!compileWith(invalid, current)->ok());
}
void oracleGroupingPositions() {
  constexpr auto ora = Dialect::Oracle;
  LanguageOptions current;
  current.oracleMajor = 23;
  current.oracleReleaseUpdate = 26;
  MemoryCatalog catalog;
  NameResolutionContext names{"APP", "PUBLIC", ora};
  catalog.tables.push_back({"APP", "PUBLIC", "SALES", {{"X", ValueType::Integer}, {"Y", ValueType::Integer}}});
  const std::string select = "SELECT x, COUNT(*) AS n FROM sales GROUP BY ";
  CHECK(!compile(ora, select + "1", current, &catalog, names)->ok());
  const auto script = compile(ora, "ALTER SESSION SET GROUP_BY_POSITION_ENABLED=TRUE;" + select +
      "1.9; ALTER SESSION SET GROUP_BY_POSITION_ENABLED=FALSE;"
      "SELECT COUNT(*) FROM sales GROUP BY 1;", current, &catalog, names);
  success(*script);
  const auto &on = script->model.at(script->model.roots.at(1) - 1);
  const auto &off = script->model.at(script->model.roots.at(3) - 1);
  CHECK(on.context.oracleGroupByPositionEnabled && on.expressions.at(on.groupBy.front()).outputColumn == 0);
  CHECK(!off.context.oracleGroupByPositionEnabled && !off.expressions.at(off.groupBy.front()).outputColumn);
  CHECK(checkSqlScript(ora, "ALTER SESSION SET GROUP_BY_POSITION_ENABLED=TRUE;" + select + "1;",
                       current, &catalog, names).ok());
  auto old = current;
  old.oracleReleaseUpdate = 9;
  CHECK(has(*compile(ora, "ALTER SESSION SET GROUP_BY_POSITION_ENABLED=TRUE;", old), DiagnosticCode::UnsupportedVersion));
  CHECK(!compile(ora, "ALTER SESSION SET GROUP_BY_POSITION_ENABLED='TRUE';", current)->ok());

  names.oracleGroupByPositionEnabled = true;
  for (const auto *position : {"1", "+1", "1.9", "1E0", "(1)", "ROLLUP(1)"}) {
    const auto statement = compile(ora, select + position, current, &catalog, names);
    success(*statement);
    const auto &query = statement->model.front();
    CHECK(query.expressions.at(query.groupBy.front()).outputColumn == 0);
  }
  for (const auto *position : {"0", "0.9", "-1", "3", "2", "1+0", "184467440737095516160"})
    CHECK(!compile(ora, select + position, current, &catalog, names)->ok());
  CHECK(has(*compile(ora, select + "1.9999999999999999999999999999999999999999999999",
                     current, &catalog, names), DiagnosticCode::UnsupportedSyntax));

  ConversionOptions options;
  options.names = names;
  options.catalog = &catalog;
  options.language = current;
  options.targetLanguage = old;
  const auto legacy = convertSql(ora, ora, select + "1.7", options);
  CHECK(legacy.ok());
  const auto reparsed = compile(ora, legacy.sql, old, &catalog, names);
  success(*reparsed);
  const auto &reparsedKey = reparsed->model.front().expressions.at(reparsed->model.front().groupBy.front());
  CHECK(reparsedKey.kind == ExprKind::Name && reparsedKey.name.back() == "X" && !reparsedKey.outputColumn);
  options.targetLanguage.reset();
  CHECK(convertSql(ora, Dialect::PostgreSQL, select + "1.7", options).ok());
  CHECK(convertSql(ora, Dialect::PostgreSQL, "SELECT sales.*, COUNT(*) FROM sales GROUP BY 1,2", options).ok());
  CHECK(!compile(ora, "SELECT sales.*, COUNT(*) FROM sales GROUP BY 1", current, &catalog, names)->ok());
  options.names.oracleGroupByPositionEnabled = false;
  const auto constant = convertSql(ora, Dialect::PostgreSQL, "SELECT COUNT(*) FROM sales GROUP BY 1", options);
  CHECK(constant.ok() && constant.sql.find("1 + 0") != std::string::npos);
  CHECK(!convertSql(ora, Dialect::SQLServer, "SELECT COUNT(*) FROM sales GROUP BY 1", options).ok());
}
void oracleGroupingAll() {
  constexpr auto ora = Dialect::Oracle;
  LanguageOptions current;
  current.oracleMajor = 23;
  current.oracleReleaseUpdate = 26;
  auto old = current;
  old.oracleReleaseUpdate = 9;
  MemoryCatalog catalog;
  const NameResolutionContext names{"APP", "PUBLIC", ora};
  catalog.tables.push_back({"APP", "PUBLIC", "SALES", {{"X", ValueType::Integer}, {"Y", ValueType::Integer}}});
  const auto compileWith = [&](std::string query, const LanguageOptions &language) {
    return compile(ora, std::move(query), language, &catalog, names);
  };
  const std::string raw = "SELECT x, y+1 AS shifted, COUNT(*) AS n FROM sales GROUP BY ALL HAVING n>0";
  const auto parsed = compileWith(raw, current);
  success(*parsed);
  const auto &query = parsed->model.front();
  CHECK(query.groupByAll && query.oracleGroupingKeysResolved && query.groupBy.size() == 2);
  CHECK(query.groupBy.front() == query.projections.front().expression);
  CHECK(has(*compileWith(raw, old), DiagnosticCode::UnsupportedVersion));
  CHECK(!compileWith("SELECT x, COUNT(*) FROM sales GROUP BY ALL,x", current)->ok());
  CHECK(!compileWith("SELECT x+SUM(y) FROM sales GROUP BY ALL", current)->ok());
  success(*compileWith("SELECT x, x+SUM(y) FROM sales GROUP BY ALL", current));

  for (const auto &[projection, keyCount] : std::vector<std::pair<std::string, std::size_t>>{
      {"COUNT(*)", 0}, {"42, COUNT(*)", 0}, {"+42, COUNT(*)", 0}, {"-42, COUNT(*)", 1},
      {"CAST(NULL AS NUMBER), COUNT(*)", 1}, {"1+2, COUNT(*)", 1}, {"NULL, COUNT(*)", 0},
      {"x, GROUPING(x), COUNT(*)", 1}, {"x, ROW_NUMBER() OVER(ORDER BY x), COUNT(*)", 1}}) {
    const auto statement = compileWith("SELECT " + projection + " FROM sales GROUP BY ALL", current);
    success(*statement);
    CHECK(statement->model.front().oracleGroupingKeysResolved &&
          statement->model.front().groupBy.size() == keyCount);
  }

  const auto native = generateSql(parsed->model, ora);
  CHECK(native.ok() && native.sql.find("GROUP BY ALL") != std::string::npos);
  success(*compileWith(native.sql, current));
  FormatOptions format;
  format.language = current;
  const auto formatted = formatSql(ora, raw, {}, format);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatSql(ora, formatted.sql, {}, format).sql == formatted.sql);
  ConversionOptions options;
  options.language = current;
  options.targetLanguage = old;
  options.catalog = &catalog;
  options.names = names;
  const auto legacy = convertSql(ora, ora, raw, options);
  CHECK(legacy.ok() && legacy.sql.find("GROUP BY ALL") == std::string::npos);
  success(*compileWith(legacy.sql, old));
  CHECK(std::any_of(legacy.changes.begin(), legacy.changes.end(), [](const auto &entry) {
    return entry.kind == ConversionChangeKind::GroupingAll;
  }));
  options.targetLanguage.reset();
  CHECK(convertSql(ora, Dialect::PostgreSQL, raw, options).ok());
  const std::string wildcard = "SELECT sales.*, COUNT(*) FROM sales GROUP BY ALL";
  const auto expanded = compileWith(wildcard, current);
  success(*expanded);
  CHECK(expanded->model.front().projections.size() == 3);
  CHECK(expanded->model.front().oracleGroupingKeysResolved && expanded->model.front().groupBy.size() == 2);
  CHECK(convertSql(ora, Dialect::PostgreSQL, wildcard, options).ok());
  catalog.tables[0].complete = false;
  const auto unresolved = compileWith(wildcard, current);
  success(*unresolved);
  CHECK(!unresolved->model.front().oracleGroupingKeysResolved && generateSql(unresolved->model, ora).ok());
  CHECK(!convertSql(ora, Dialect::PostgreSQL, wildcard, options).ok());
}
void oracleGroupedWildcards() {
  constexpr auto ora = Dialect::Oracle;
  LanguageOptions current;
  current.oracleMajor = 23;
  current.oracleReleaseUpdate = 26;
  MemoryCatalog catalog;
  const NameResolutionContext names{"APP", "PUBLIC", ora};
  const auto integer = std::make_shared<const SqlType>(*catalogTypeFromText(ora, "NUMBER(9)"));
  catalog.tables.push_back({"APP", "PUBLIC", "SALES",
      {{"KEY", ValueType::Integer, integer}, {"mixed Label", ValueType::Integer, integer},
       {"INVISIBLE", ValueType::Integer, integer, false, true}}});
  catalog.tables.push_back({"APP", "PUBLIC", "RETURNS", {{"KEY", ValueType::Integer, integer}}});
  const auto compileWith = [&](std::string sql) { return compile(ora, std::move(sql), current, &catalog, names); };
  const auto query = compileWith("SELECT s.*, r.*, COUNT(*) AS n FROM sales s JOIN returns r ON r.key=s.key GROUP BY ALL");
  success(*query);
  const auto &root = query->model.front();
  CHECK(root.projections.size() == 4 && root.groupBy.size() == 3);
  CHECK(root.expressions.at(root.projections[0].expression).name == (std::vector<std::string>{"S", "KEY"}));
  CHECK(root.expressions.at(root.projections[1].expression).name == (std::vector<std::string>{"S", "mixed Label"}));
  CHECK(root.expressions.at(root.projections[2].expression).name == (std::vector<std::string>{"R", "KEY"}));
  const auto native = generateSql(query->model, ora);
  CHECK(native.ok() && native.sql.find("INVISIBLE") == std::string::npos);
  success(*compileWith(native.sql));
  const auto suspended = compileWith("SELECT * FROM sales JOIN returns USING (key) GROUP BY ALL");
  success(*suspended);
  CHECK(!suspended->model.front().oracleGroupingKeysResolved);
  CHECK(!compileWith("SELECT *, COUNT(*) FROM sales GROUP BY ALL")->ok());
  const auto unqualified = compileWith("SELECT * FROM sales GROUP BY ALL");
  success(*unqualified);
  CHECK(unqualified->model.front().groupBy.size() == 2);
}
void sqlServerOrderedStringAgg() {
  constexpr auto dialect = Dialect::SQLServer;
  LanguageOptions language;
  language.sqlServerMajor = 14;
  language.sqlServerCompatibilityLevel = 110;
  const std::string input =
      "select string_agg(cast(t.name as nvarchar(max)), N' | ') within group "
      "(order by t.rank_id desc, t.name asc) as names from dbo.employees t;";
  const auto parsed = compile(dialect, input, language);
  success(*parsed);
  const auto &expr = projection(*parsed);
  CHECK(expr.aggregateInputOrder && expr.argumentCount() == 2 && expr.operands.size() == 4);
  CHECK(expr.aggregateInputOrder->placement == AggregateOrderPlacement::WithinGroup &&
        expr.aggregateInputOrder->ordering.front().descending && expr.aggregateInputOrder->ordering.back().explicitAscending);
  const auto &type = parsed->model.types.get(expr.sqlType);
  CHECK(type.family == TypeFamily::VarCharacter && type.nationalCharacter == true &&
        type.lengthUnit == LengthUnit::Utf16CodeUnits && type.flavor == "max" && type.nullability == Nullability::Nullable);
  CHECK(dumpAST(*parsed).find("\"withinGroupOrder\":{\"arguments\":2") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"withinGroupOrder\":{\"arguments\":2") != std::string::npos);
  const auto emitted = generateSql(parsed->model, dialect);
  CHECK(emitted.ok() && emitted.sql.find("N' | '") != std::string::npos &&
        emitted.sql.find(") WITHIN GROUP (ORDER BY ") != std::string::npos);
  success(*compile(dialect, emitted.sql, language));
  const auto format = formatSql(dialect, input);
  CHECK(format.ok() && format.syntaxSupported &&
        formatSql(dialect, format.sql).sql == format.sql);
  success(*compile(dialect, format.sql, language));
  ConversionOptions conversion;
  conversion.language = language;
  CHECK(convertSql(dialect, dialect, input, conversion).ok());
  CHECK(!convertSql(dialect, Dialect::PostgreSQL, input, conversion).ok());
  const auto legacy = compile(Dialect::PostgreSQL, "SELECT string_agg(name, ' ' ORDER BY id) FROM t;");
  success(*legacy);
  CHECK(dumpModel(*legacy).find("\"postgresAggregateOrder\":") != std::string::npos);
  const auto pg = generateSql(legacy->model, Dialect::PostgreSQL);
  CHECK(pg.ok() && pg.sql.find("ORDER BY") != std::string::npos && pg.sql.find("WITHIN GROUP") == std::string::npos);

  for (const auto &item : std::vector<std::pair<const char *, int>>{
      {"SELECT STRING_AGG(CAST('x' AS varchar(12)), ',')", 8000},
      {"SELECT STRING_AGG(CAST('x' AS nchar(12)), N',')", 4000},
      {"SELECT STRING_AGG(CAST(7 AS int), ',')", 4000},
      {"SELECT STRING_AGG(N'a', N',')", 4000},
      {"SELECT STRING_AGG('a', ',')", 8000},
      {"SELECT STRING_AGG(N'a', CHAR(13))", 4000}}) {
    const auto bounded = compile(dialect, item.first, language);
    success(*bounded);
    const auto &result = bounded->model.types.get(projection(*bounded).sqlType);
    CHECK(result.length == item.second && result.nationalCharacter == (item.second == 4000));
  }

  auto old = language;
  old.sqlServerMajor = 13;
  CHECK(has(*compile(dialect, "SELECT STRING_AGG('a', ',')", old), DiagnosticCode::UnsupportedVersion));
  old = language;
  old.sqlServerCompatibilityLevel = 100;
  success(*compile(dialect, "SELECT STRING_AGG('a', ',')", old));
  CHECK(has(*compile(dialect, input, old), DiagnosticCode::UnsupportedVersion));
  for (const auto *invalid : {
      "SELECT STRING_AGG(DISTINCT n, ',') FROM t",
      "SELECT STRING_AGG(ALL n, ',') FROM t",
      "SELECT STRING_AGG(n, ',', '|') FROM t",
      "SELECT STRING_AGG(n, CAST(1 AS int)) FROM t",
      "SELECT STRING_AGG(n, CAST('x' AS varchar(max))) FROM t",
      "SELECT STRING_AGG(n, t.delimiter) FROM t",
      "SELECT STRING_AGG(CAST(n AS varchar(10)), N'|') FROM t",
      "SELECT STRING_AGG(n, ',') OVER (PARTITION BY k) FROM t",
      "SELECT STRING_AGG(n, ',') WITHIN GROUP (ORDER BY 1) FROM t",
      "SELECT STRING_AGG(n, ',') WITHIN GROUP (ORDER BY k NULLS FIRST) FROM t"})
    CHECK(!compile(dialect, invalid, language)->ok());
}
void sqlServerExactPercentiles() {
  constexpr auto ss = Dialect::SQLServer;
  LanguageOptions supported;
  supported.sqlServerMajor = 11;
  supported.sqlServerCompatibilityLevel = 110;
  const std::string query =
      "SELECT PERCENTILE_CONT(.95) WITHIN GROUP (ORDER BY CAST(price AS decimal(12,2)) DESC)"
      " OVER (PARTITION BY category) AS c, "
      "PERCENTILE_DISC(5e-1) WITHIN GROUP (ORDER BY CAST(price AS decimal(12,2))) OVER () AS d FROM orders;";
  const auto parsed = compile(ss, query, supported);
  success(*parsed);
  const auto &root = parsed->model.front();
  const auto &c = root.expressions.at(root.projections.at(0).expression);
  const auto &d = root.expressions.at(root.projections.at(1).expression);
  CHECK(c.kind == ExprKind::Window && c.window && c.window->partitions == 1 && c.window->ordering.empty());
  CHECK(d.kind == ExprKind::Window && d.window && d.window->partitions == 0);
  const auto &call = root.expressions.at(c.operands.front());
  CHECK(call.withinGroup && call.withinGroup->descending && call.operands.size() == 2);
  CHECK(callKind(call, ss) == RoutineKind::Window && callVolatility(call, ss) == FunctionVolatility::Volatile);
  const auto ct = parsed->model.types.get(c.sqlType);
  const auto dt = parsed->model.types.get(d.sqlType);
  CHECK(ct.family == TypeFamily::Floating && ct.bits == 64);
  CHECK(dt.family == TypeFamily::Decimal && dt.precision == 12 && dt.scale == 2 &&
        dt.nullability == Nullability::Nullable);
  const auto text = compile(ss,
      "SELECT PERCENTILE_DISC(0.5) WITHIN GROUP (ORDER BY CAST('x' AS varchar(30))) OVER ()", supported);
  success(*text);
  const auto &result = text->model.types.get(projection(*text).sqlType);
  CHECK(result.family == TypeFamily::VarCharacter && result.length == 30);
  const auto generated = generateSql(parsed->model,ss);
  CHECK(generated.ok() && generated.sql.find("OVER (PARTITION BY") != std::string::npos);
  success(*compile(ss, generated.sql, supported));
  CHECK(!generateSql(parsed->model,Dialect::PostgreSQL).ok());
  ConversionOptions conversion;
  conversion.language = supported;
  CHECK(convertSql(ss,ss,query,conversion).ok());
  const auto x = convertSql(ss,Dialect::PostgreSQL,query,conversion);
  CHECK(!x.ok() && x.sql.empty());
  FormatOptions format;
  format.language = supported;
  const auto formatted = formatSql(ss,query,{},format);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compile(ss,formatted.sql,supported));
  CHECK(formatSql(ss,formatted.sql,{},format).sql == formatted.sql);
  auto old = supported;
  old.sqlServerMajor = 10;
  CHECK(has(*compile(ss,query,old),DiagnosticCode::UnsupportedVersion));
  old = supported;
  old.sqlServerCompatibilityLevel = 100;
  CHECK(has(*compile(ss,query,old),DiagnosticCode::UnsupportedVersion));
  conversion.targetLanguage = old;
  CHECK(!convertSql(ss,ss,query,conversion).ok());
  for (const auto *sql : {
      "SELECT PERCENTILE_CONT(.5) OVER ()",
      "SELECT PERCENTILE_DISC(.5) WITHIN GROUP (ORDER BY 1)",
      "SELECT PERCENTILE_CONT(.5) WITHIN GROUP (ORDER BY 1,2) OVER ()",
      "SELECT PERCENTILE_CONT(.5) WITHIN GROUP (ORDER BY 1 NULLS FIRST) OVER ()",
      "SELECT PERCENTILE_CONT(.5) WITHIN GROUP (ORDER BY CAST('x' AS varchar(2))) OVER ()",
      "SELECT PERCENTILE_DISC(.5) WITHIN GROUP (ORDER BY CAST('<x/>' AS XML)) OVER ()",
      "SELECT PERCENTILE_CONT(1.000000000000000000000000001) WITHIN GROUP (ORDER BY 1) OVER ()",
      "SELECT PERCENTILE_CONT(@f) WITHIN GROUP (ORDER BY 1) OVER ()",
      "SELECT PERCENTILE_DISC(0.5) WITHIN GROUP (ORDER BY 1) OVER (ORDER BY a) FROM t",
      "SELECT PERCENTILE_CONT(0.5) WITHIN GROUP (ORDER BY 1) OVER (ROWS CURRENT ROW)",
      "SELECT PERCENTILE_CONT(0.5) WITHIN GROUP (ORDER BY 1) OVER named FROM t",
      "SELECT 1 WHERE PERCENTILE_CONT(.5) WITHIN GROUP (ORDER BY 1) OVER () > 1"})
    CHECK(!compile(ss,sql,supported)->ok());
}
void sqlServerApproximatePercentiles() {
  constexpr auto ss = Dialect::SQLServer;
  LanguageOptions current;
  current.sqlServerMajor = 16;
  current.sqlServerCompatibilityLevel = 110;
  const std::string query =
      "SELECT APPROX_PERCENTILE_CONT(.95) WITHIN GROUP (ORDER BY CAST(10 AS decimal(12,2)) DESC) AS c, "
      "APPROX_PERCENTILE_DISC(5e-1) WITHIN GROUP (ORDER BY CAST(12 AS bigint) ASC) AS d;";
  const auto parsed = compile(ss, query, current);
  success(*parsed);
  const auto &root = parsed->model.front();
  const auto &continuous = root.expressions.at(root.projections.at(0).expression);
  const auto &discrete = root.expressions.at(root.projections.at(1).expression);
  CHECK(continuous.withinGroup && continuous.withinGroup->descending && discrete.withinGroup);
  const auto &continuousType = parsed->model.types.get(continuous.sqlType);
  const auto &discreteType = parsed->model.types.get(discrete.sqlType);
  CHECK(continuousType.family == TypeFamily::Floating && continuousType.bits == 64);
  CHECK(discreteType.family == TypeFamily::Integer && discreteType.bits == 64);
  CHECK(discreteType.nullability == Nullability::Nullable);

  auto legacy = current;
  legacy.sqlServerMajor = 15;
  auto compatibility = current;
  compatibility.sqlServerCompatibilityLevel = 100;
  CHECK(has(*compile(ss, query, legacy), DiagnosticCode::UnsupportedVersion));
  CHECK(has(*compile(ss, query, compatibility), DiagnosticCode::UnsupportedVersion));
  const auto native = generateSql(parsed->model, ss);
  CHECK(native.ok() && native.sql.find("WITHIN GROUP") != std::string::npos);
  success(*compile(ss, native.sql, current));
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
  ConversionOptions conversion;
  conversion.language = current;
  CHECK(convertSql(ss, ss, query, conversion).ok());
  CHECK(!convertSql(ss, Dialect::PostgreSQL, query, conversion).ok());
  conversion.targetLanguage = legacy;
  CHECK(!convertSql(ss, ss, query, conversion).ok());
  FormatOptions format;
  format.language = current;
  const auto formatted = formatSql(ss, query, {}, format);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compile(ss, formatted.sql, current));
  CHECK(formatSql(ss, formatted.sql, {}, format).sql == formatted.sql);

  for (const auto *fraction : {"0", "1", "0.5", "+0.5", "-0", "1.0e0", "1.0e-2"}) {
    const auto sql = "SELECT APPROX_PERCENTILE_DISC(" + std::string(fraction) +
                     ") WITHIN GROUP (ORDER BY CAST(7 AS money))";
    success(*compile(ss, sql, current));
  }
  for (const auto *fraction : {"1.01", "-0.001", "@p", "'0.5'", "1/2", "NULL", "1, 2", "DISTINCT 0.5"})
    CHECK(!compile(ss, "SELECT APPROX_PERCENTILE_CONT(" + std::string(fraction) +
                    ") WITHIN GROUP (ORDER BY CAST(7 AS int))", current)->ok());
  for (const auto *sql : {
      "SELECT APPROX_PERCENTILE_DISC(0.5)",
      "SELECT APPROX_PERCENTILE_DISC(0.5) OVER ()",
      "SELECT APPROX_PERCENTILE_DISC(0.5) WITHIN GROUP (ORDER BY CAST(7 AS int)) OVER ()",
      "SELECT APPROX_PERCENTILE_DISC(0.5) WITHIN GROUP (ORDER BY CAST(7 AS int), CAST(8 AS int))",
      "SELECT APPROX_PERCENTILE_DISC(0.5) WITHIN GROUP (ORDER BY CAST(7 AS int) NULLS LAST)",
      "SELECT APPROX_PERCENTILE_DISC(0.5) WITHIN GROUP (ORDER BY CAST(7 AS decimal(10,2)))",
      "SELECT APPROX_PERCENTILE_CONT(0.5) WITHIN GROUP (ORDER BY CAST('a' AS varchar(8)))"})
    CHECK(!compile(ss, sql, current)->ok());
}
void tiDbHistoricalQueries() {
  constexpr auto ti = Dialect::TiDB;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "", "records", {{"current_data", ValueType::String}}});
  const NameResolutionContext names{"app", "", ti};
  const std::string sql = "SELECT r.old_total FROM records AS r AS OF TIMESTAMP NOW(3) - INTERVAL 5 SECOND;";
  const auto read = compile(ti, sql, {}, &catalog, names);
  success(*read);
  CHECK(read->model.front().tables.front().tiDbSnapshot);
  CHECK(!read->model.front().tables.front().definition);
  CHECK(dumpAST(*read).find("\"tiDbSnapshot\":") != std::string::npos);
  CHECK(dumpModel(*read).find("\"tiDbSnapshot\":") != std::string::npos);
  const auto native = generateSql(read->model, ti);
  CHECK(native.ok() && native.sql.find("AS `r` AS OF TIMESTAMP") != std::string::npos);
  success(*compile(ti, native.sql, {}, &catalog, names));
  CHECK(formatSql(ti, sql).ok());
  CHECK(!generateSql(read->model, Dialect::MySQL).ok());
  CHECK(!compile(Dialect::MySQL, sql)->syntaxValid);
  success(*compile(ti, "SELECT old_total FROM old_records AS OF TIMESTAMP '2026-10-18 14:15:16';", {},
                   &catalog, names));
  CHECK(has(*compile(ti, "SELECT current_data FROM records AS OF TIMESTAMP current_data;", {}, &catalog, names),
            DiagnosticCode::UnknownColumn));
  CHECK(has(*compile(ti, "SELECT * FROM records AS OF TIMESTAMP SUM(1);"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(ti, "SELECT * FROM records AS OF TIMESTAMP TIDB_BOUNDED_STALENESS(NOW());"),
            DiagnosticCode::RoutineArgumentCount));
}

void oracleQualifiedUpdateAndTransactions() {
  constexpr auto oracle = Dialect::Oracle;
  LanguageOptions modern;
  modern.oracleMajor = 23;
  const std::string joined = "UPDATE target t SET t.amount=s.amount FROM source s WHERE s.id=t.id";
  const auto modernUpdate = compile(oracle, joined, modern);
  success(*modernUpdate);
  const auto &update = modernUpdate->model.at(modernUpdate->model.roots.front() - 1);
  CHECK(update.sourceFrom && update.target && update.target->alias == "T");
  CHECK(update.expressions.at(update.assignments.front().targets.front()).name ==
        (std::vector<std::string>{"T", "AMOUNT"}));
  CHECK(generateSql(modernUpdate->model, oracle).ok());
  const auto inlineUpdate = compile(oracle, "UPDATE (SELECT id,amount FROM sales) t SET t.amount=9 WHERE t.id=7", modern);
  success(*inlineUpdate);
  const auto inlineSql = generateSql(inlineUpdate->model, oracle);
  CHECK(inlineSql.ok());
  success(*compile(oracle, inlineSql.sql, modern));
  CHECK(!convertSql(oracle, Dialect::PostgreSQL, joined).ok());
  LanguageOptions legacy;
  legacy.oracleMajor = 19;
  CHECK(has(*compile(oracle, joined, legacy), DiagnosticCode::UnsupportedVersion));
  CHECK(convertSql(oracle, Dialect::PostgreSQL, "UPDATE sales t SET t.amount=t.amount+1 WHERE t.id=7").ok());
  const auto transaction = compile(oracle, "SET TRANSACTION READ ONLY NAME N'report''ing'; SELECT 1 FROM DUAL; COMMIT;");
  success(*transaction);
  const auto &control = transaction->model.at(transaction->model.roots.front() - 1).transaction;
  CHECK(control && control->action == TransactionAction::OracleSet && control->access == TransactionAccess::ReadOnly);
  CHECK(control->oracleNationalName && control->oracleTransactionName == "report'ing");
  CHECK(dumpAST(*transaction).find("\"oracleTransactionName\":\"report'ing\"") != std::string::npos);
  const auto emitted = generateSql(transaction->model, oracle);
  CHECK(emitted.ok() && emitted.sql.find("NAME N'report''ing'") != std::string::npos);
  CHECK(!generateSql(transaction->model, Dialect::PostgreSQL).ok());
  CHECK(has(*compile(oracle, "SET TRANSACTION NAME '" + std::string(256, 'a') + "'"), DiagnosticCode::InvalidQueryShape));
  const auto formatted = formatSql(oracle, "set transaction read only name N'R';\nselect 1 from dual;");
  CHECK(formatted.ok() && formatted.sql.find("N'R'") != std::string::npos);
}

void oracleSessionSettings() {
  constexpr auto oracle = Dialect::Oracle;
  MemoryCatalog catalog;
  catalog.tables = {
      {"", "MAIN", "RECORDS", {{"MAIN_VALUE", ValueType::Integer}}},
      {"", "Reporting", "RECORDS", {{"REPORT_VALUE", ValueType::Integer}}}
  };
  const NameResolutionContext names{"", "MAIN", oracle};
  const std::string script = "SELECT main_value FROM records; "
      "ALTER SESSION SET CURRENT_SCHEMA = \"Reporting\" NLS_DATE_FORMAT = q'[YYYY-MM-DD]'; "
      "COMMIT; SELECT report_value FROM records;";
  const auto compilation = compile(oracle, script, {}, &catalog, names);
  success(*compilation);
  CHECK(compilation->model.at(compilation->model.roots.back() - 1).context.schema == "Reporting");
  CHECK(dumpAST(*compilation).find("\"parameter\":\"NLS_DATE_FORMAT\"") != std::string::npos);
  CHECK(dumpModel(*compilation).find("\"value\":\"YYYY-MM-DD\"") != std::string::npos);
  const auto emitted = generateSql(compilation->model, oracle);
  CHECK(emitted.ok());
  success(*compile(oracle, emitted.sql, {}, &catalog, names));
  CHECK(!generateSql(compilation->model, Dialect::PostgreSQL).ok());
  const auto tz = compile(oracle, "SELECT SESSIONTIMEZONE, DBTIMEZONE FROM dual");
  success(*tz);
  const auto emittedTimeZone = generateSql(tz->model, oracle);
  CHECK(emittedTimeZone.ok() && emittedTimeZone.sql.find("SESSIONTIMEZONE, DBTIMEZONE") != std::string::npos);
  CHECK(!generateSql(tz->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(oracle, script);
  CHECK(formatted.ok());
  success(*compile(oracle, formatted.sql, {}, &catalog, names));
  const auto failed = compile(oracle, "ALTER SESSION SET CURRENT_SCHEMA = \"Reporting\" "
      "NLS_LENGTH_SEMANTICS = INVALID; SELECT main_value FROM records;", {}, &catalog, names);
  CHECK(has(*failed, DiagnosticCode::InvalidQueryShape));
  CHECK(failed->model.at(failed->model.roots.back() - 1).context.schema == "MAIN");
}

void mysqlFamilyAlterIndexes() {
  constexpr auto mysql = Dialect::MySQL, maria = Dialect::MariaDB, tidb = Dialect::TiDB, ocean = Dialect::OceanBase;
  const auto basic = "ALTER TABLE jobs ADD KEY ix_contact (contact(8)), ADD UNIQUE INDEX ix_number (number DESC);";
  const auto change = "ALTER TABLE jobs RENAME KEY ix_contact TO ix_current; ALTER TABLE jobs DROP INDEX ix_current;";
  for (const auto dialect : {mysql, maria, tidb, ocean}) {
    MemoryCatalog catalog;
    catalog.tables.push_back({"app", "app", "jobs", {{"contact", ValueType::String}, {"number", ValueType::Integer}}});
    const NameResolutionContext names{"app", "app", dialect};
    const auto parsed = compile(dialect, basic, {}, &catalog, names);
    success(*parsed);
    const auto &actions = parsed->model.front().ddl->actions;
    CHECK(actions.size() == 2 && actions[0].kind == AlterKind::AddIndex && actions[1].kind == AlterKind::AddIndex);
    CHECK(actions[0].index->keys.front().prefixLength && actions[1].index->unique);
    CHECK(actions[1].index->keys.front().descending);
    const auto emitted = generateSql(parsed->model, dialect);
    CHECK(emitted.ok() && emitted.sql.find("UNIQUE KEY") != std::string::npos);
    success(*compile(dialect, emitted.sql, {}, &catalog, names));
    auto ddl = compile(dialect, change);
    success(*ddl);
    CHECK(ddl->model.front().ddl->actions.front().kind == AlterKind::RenameIndex);
    CHECK(ddl->model.at(ddl->model.roots.back() - 1).ddl->actions.front().kind == AlterKind::DropIndex);
    CHECK(convertSql(dialect, dialect, change).ok());
    CHECK(!convertSql(dialect, Dialect::PostgreSQL, basic).ok());
    const auto formatted = formatSql(dialect, change, {});
    CHECK(formatted.ok() && formatted.syntaxSupported);
    success(*compile(dialect, formatted.sql, {}, &catalog, names));
    CHECK(has(*compile(dialect, "ALTER TABLE jobs ADD INDEX ix_missing (misspelled);", {}, &catalog, names),
              DiagnosticCode::UnknownColumn));
    const std::string sameStatement =
        "ALTER TABLE jobs ADD INDEX ix_priority (priority), ADD COLUMN priority INT;";
    if (dialect == tidb)
      CHECK(has(*compile(dialect, sameStatement, {}, &catalog, names), DiagnosticCode::UnknownColumn));
    else
      success(*compile(dialect, sameStatement, {}, &catalog, names));
  }
  const std::string addGuard = "ALTER TABLE jobs ADD INDEX IF NOT EXISTS idx (number);";
  for (auto d : {maria, tidb}) {
    const auto parsed = compile(d, addGuard);
    success(*parsed);
    CHECK(parsed->model.front().ddl->actions.front().ifNotExists);
    success(*compile(d, "ALTER TABLE jobs DROP KEY IF EXISTS idx;"));
    CHECK(convertSql(d, d, addGuard).ok());
  }
  for (auto d : {mysql, ocean}) CHECK(has(*compile(d, addGuard), DiagnosticCode::UnsupportedSyntax));
  success(*compile(maria, "ALTER TABLE jobs ADD UNIQUE INDEX IF NOT EXISTS idx (number), RENAME INDEX IF EXISTS old TO newer;"));
  CHECK(has(*compile(tidb, "ALTER TABLE jobs ADD UNIQUE INDEX IF NOT EXISTS idx (number);"), DiagnosticCode::UnsupportedSyntax));
  CHECK(has(*compile(tidb, "ALTER TABLE jobs RENAME INDEX IF EXISTS idx TO newer;"), DiagnosticCode::UnsupportedSyntax));
}
void mysqlIndexScriptContext() {
  for (const auto dialect : {Dialect::MySQL, Dialect::MariaDB, Dialect::TiDB, Dialect::OceanBase}) {
    MemoryCatalog catalog;
    catalog.tables.push_back({"app", "app", "jobs", {{"number", ValueType::Integer}}});
    catalog.tables.push_back({"app", "app", "archive", {{"number", ValueType::Integer}}});
    catalog.objects.push_back({CatalogObjectKind::Index, "app", "app", "Ix_Original", "jobs", "", {"number"}});
    catalog.objects.push_back({CatalogObjectKind::Index, "app", "app", "Ix_Original", "archive", "", {"number"}});
    const NameResolutionContext names{"app", "app", dialect};
    ScriptContext context(dialect, &catalog, names);
    const auto observe = [&](std::string sql) {
      const auto compiled = compile(dialect, std::move(sql), {}, &context, names);
      success(*compiled);
      CHECK(compiled->model.roots.size() == 1);
      CHECK(!context.observe(compiled->model, compiled->model.roots.front()));
    };
    const std::vector<std::string> original{"Ix_Original"}, number{"number"}, priority{"priority"};
    observe("ALTER TABLE jobs ADD COLUMN priority INT;");
    CHECK(context.listTableIndexes(names, {"jobs"}, 10) == original);
    observe("ALTER TABLE jobs RENAME INDEX ix_original TO Ix_New;");
    CHECK(context.listTableIndexes(names, {"jobs"}, 10) == std::vector<std::string>{"Ix_New"});
    CHECK(context.tableIndexKeys(names, {"jobs"}, "ix_new") == number);
    CHECK(context.listTableIndexes(names, {"archive"}, 10) == original);
    if (dialect == Dialect::MariaDB || dialect == Dialect::TiDB) {
      observe("ALTER TABLE jobs ADD INDEX IF NOT EXISTS IX_NEW (missing_column);");
      CHECK(context.tableIndexKeys(names, {"jobs"}, "Ix_New") == number);
      CHECK(has(*compile(dialect, "ALTER TABLE jobs ADD INDEX IF NOT EXISTS ix_absent (missing_column);",
                         {}, &context, names), DiagnosticCode::UnknownColumn));
    }
    observe("ALTER TABLE jobs ADD INDEX Ix_Extra (priority);");
    CHECK(context.tableIndexKeys(names, {"jobs"}, "ix_extra") == priority);
    observe("ALTER TABLE jobs DROP INDEX IX_NEW;");
    CHECK(context.listTableIndexes(names, {"jobs"}, 10) == std::vector<std::string>{"Ix_Extra"});
    observe("ALTER TABLE jobs DROP COLUMN priority;");
    CHECK(context.listTableIndexes(names, {"jobs"}, 10).empty());
    CHECK(context.tableIndexKeys(names, {"jobs"}, "ix_extra").empty());
    observe("CREATE TABLE fresh (number INT, KEY ix_inline (number));");
    CHECK(context.tableIndexKeys(names, {"fresh"}, "IX_INLINE") == number);
    observe("DROP TABLE fresh;");
    CHECK(context.listTableIndexes(names, {"fresh"}, 10).empty());
    for (const auto &object : context.listObjects(names, CatalogObjectKind::Index, 10))
      CHECK(object.parent != "fresh");
    observe("CREATE TABLE fresh (other INT, KEY ix_second (other));");
    CHECK(context.listTableIndexes(names, {"fresh"}, 10) == std::vector<std::string>{"ix_second"});
  }
}
void mysqlFunctionalIndexKeys() {
  const std::string inlineDdl =
      "CREATE TABLE jobs (qty INT, note VARCHAR(40), KEY ix_calc ((qty + 1) DESC, note(4)));";
  const std::string standaloneDdl = "CREATE INDEX ix_calc ON jobs ((qty + 1) DESC, note(4));";
  const std::string alterDdl = "ALTER TABLE jobs ADD UNIQUE INDEX ix_calc ((qty + 1), note);";
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "app", "jobs", {{"qty", ValueType::Integer},
      {"note", ValueType::String}, {"payload", ValueType::Unknown}}});
  for (const auto dialect : {Dialect::MySQL, Dialect::TiDB, Dialect::OceanBase}) {
    const NameResolutionContext names{"app", "app", dialect};
    for (const auto &sql : {inlineDdl, standaloneDdl, alterDdl}) {
      const auto parsed = compile(dialect, sql, {}, &catalog, names);
      success(*parsed);
      CHECK(dumpAST(*parsed).find("\"mysqlExpressionKey\":true") != std::string::npos);
      CHECK(dumpModel(*parsed).find("\"mysqlExpressionKey\":true") != std::string::npos);
      const auto emitted = generateSql(parsed->model, dialect);
      CHECK(emitted.ok() && emitted.sql.find("((") != std::string::npos);
      CHECK(emitted.sql.find("(((") == std::string::npos);
      success(*compile(dialect, emitted.sql, {}, &catalog, names));
      const auto formatting = formatSql(dialect, sql);
      CHECK(formatting.ok() && formatting.syntaxSupported);
      CHECK(formatSql(dialect, formatting.sql).sql == formatting.sql);
      success(*compile(dialect, formatting.sql, {}, &catalog, names));
      CHECK(convertSql(dialect, dialect, sql).ok());
      CHECK(!convertSql(dialect, Dialect::PostgreSQL, sql).ok());
    }
    success(*compile(dialect, "CREATE INDEX ix_json ON jobs ((JSON_LENGTH(payload)));", {}, &catalog, names));
    const auto plain = compile(dialect, "CREATE INDEX ix_calc ON jobs (qty + 1);");
    CHECK(!plain->syntaxValid);
    CHECK(has(*compile(dialect, "CREATE INDEX ix_calc ON jobs ((qty));", {}, &catalog, names),
              DiagnosticCode::InvalidQueryShape));
    CHECK(has(*compile(dialect, "CREATE INDEX ix_calc ON jobs ((typo + 1));", {}, &catalog, names),
              DiagnosticCode::UnknownColumn));
    for (const auto *sql : {"CREATE INDEX ix ON jobs ((RAND() + qty));",
                            "ALTER TABLE jobs ADD INDEX ix ((qty + @delta));",
                            "CREATE TABLE x (qty INT, KEY ix ((SUM(qty))));",
                            "CREATE INDEX ix ON jobs (((SELECT 1)));"})
      CHECK(has(*compile(dialect, sql, {}, &catalog, names), DiagnosticCode::InvalidQueryShape));
  }
  CHECK(has(*compile(Dialect::MariaDB, standaloneDdl), DiagnosticCode::UnsupportedSyntax));
  LanguageOptions legacy;
  legacy.mySqlVersion = MySqlVersion{8, 0, 12};
  CHECK(has(*compile(Dialect::MySQL, standaloneDdl, legacy), DiagnosticCode::UnsupportedVersion));
  ConversionOptions options;
  options.targetLanguage = legacy;
  const auto downgraded = convertSql(Dialect::MySQL, Dialect::MySQL, standaloneDdl, options);
  CHECK(!downgraded.ok());
  CHECK(std::any_of(downgraded.diagnostics.begin(), downgraded.diagnostics.end(), [](const auto &diagnostic) {
    return diagnostic.code == DiagnosticCode::UnsupportedVersion;
  }));
}
void mysqlIndexVisibility() {
  for (const auto dialect : {Dialect::MySQL, Dialect::MariaDB, Dialect::TiDB, Dialect::OceanBase}) {
    const bool maria = dialect == Dialect::MariaDB;
    const std::string off = maria ? "ignored" : "invisible", on = maria ? "not ignored" : "visible";
    const std::string change = "alter table jobs alter index ix_value " + off + ";";
    const auto parsed = compile(dialect, change);
    success(*parsed);
    const auto &action = parsed->model.front().ddl->actions.front();
    CHECK(action.kind == AlterKind::SetIndexVisibility && action.indexVisibility && !action.indexVisibility->visible);
    CHECK(parsed->source.slice(action.indexVisibility->origin) == off);
    CHECK(dumpAST(*parsed).find("\"indexVisibility\":{\"visible\":false") != std::string::npos);
    CHECK(dumpModel(*parsed).find("\"indexVisibility\":{\"visible\":false") != std::string::npos);
    const auto inlineDdl = "create table jobs (id int primary key, value int, key ix_value (value) " + off + ");";
    const auto standalone = "create index ix_value on jobs (value) " + on + ";";
    for (const auto &sql : {change, inlineDdl, standalone}) {
      const auto once = formatSql(dialect, sql);
      CHECK(once.ok() && once.syntaxSupported && formatSql(dialect, once.sql).sql == once.sql);
      const auto spelling = sql == standalone ? (maria ? "NOT IGNORED" : "VISIBLE")
                                              : (maria ? "IGNORED" : "INVISIBLE");
      CHECK(once.sql.find(spelling) != std::string::npos);
      success(*compile(dialect, once.sql));
      CHECK(convertSql(dialect, dialect, sql).ok());
      CHECK(!convertSql(dialect, Dialect::PostgreSQL, sql).ok());
    }
    const auto add = compile(dialect, "alter table jobs add index ix_value (value) " + off + ";");
    if (dialect == Dialect::OceanBase)
      CHECK(has(*add, DiagnosticCode::UnsupportedSyntax));
    else success(*add);
    CHECK(has(*compile(dialect, "alter table jobs alter index `PRIMARY` " + off + ";"),
              DiagnosticCode::InvalidQueryShape));
    success(*compile(dialect, "alter table jobs alter index ix_value " + on + ";"));
  }
  success(*compile(Dialect::MariaDB, "ALTER TABLE jobs ALTER KEY IF EXISTS ix NOT IGNORED;"));
  CHECK(!compile(Dialect::MySQL, "ALTER TABLE jobs ALTER KEY ix INVISIBLE")->ok());
  CHECK(!compile(Dialect::TiDB, "ALTER TABLE jobs ALTER INDEX IF EXISTS ix INVISIBLE")->ok());
  LanguageOptions my5, maria10;
  my5.mySqlVersion = MySqlVersion{5, 7, 44};
  maria10.mariaDbVersion = std::pair{10, 5};
  CHECK(has(*compile(Dialect::MySQL, "CREATE INDEX ix ON jobs (id) INVISIBLE", my5),
            DiagnosticCode::UnsupportedVersion));
  CHECK(has(*compile(Dialect::MariaDB, "ALTER TABLE jobs ALTER INDEX ix IGNORED", maria10),
            DiagnosticCode::UnsupportedVersion));
  ConversionOptions legacy;
  legacy.targetLanguage = my5;
  CHECK(!convertSql(Dialect::MySQL, Dialect::MySQL, "CREATE INDEX ix ON jobs (id) INVISIBLE", legacy).ok());
}
void mysqlOnlineAlterDirectives() {
  constexpr auto mysql = Dialect::MySQL, maria = Dialect::MariaDB;
  const std::string sql = "alter table jobs algorithm inplace, add column priority int, lock=none;";
  for (auto dialect : {mysql, maria}) {
    const auto parsed = compile(dialect, sql);
    success(*parsed);
    const auto &ddl = *parsed->model.front().ddl;
    CHECK(ddl.actions.size() == 1 && ddl.actions.front().kind == AlterKind::AddColumn);
    CHECK(ddl.mysqlAlterDirectives.size() == 2);
    CHECK(std::get<MySqlAlterAlgorithm>(ddl.mysqlAlterDirectives.front().value) == MySqlAlterAlgorithm::Inplace);
    CHECK(std::get<MySqlAlterLock>(ddl.mysqlAlterDirectives.back().value) == MySqlAlterLock::None);
    CHECK(parsed->source.slice(ddl.mysqlAlterDirectives.front().origin) == "algorithm inplace");
    CHECK(dumpModel(*parsed).find("\"algorithm\":\"INPLACE\"") != std::string::npos);
    const auto generated = generateSql(parsed->model, dialect);
    CHECK(generated.ok() && generated.sql.find("ALGORITHM = INPLACE, LOCK = NONE") != std::string::npos);
    success(*compile(dialect, generated.sql));
    const auto formatted = formatSql(dialect, sql, {});
    CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("ALGORITHM INPLACE") != std::string::npos);
    CHECK(formatted.sql.find("LOCK = NONE") != std::string::npos);
    CHECK(formatSql(dialect, formatted.sql, {}).sql == formatted.sql);
    CHECK(convertSql(dialect, dialect, sql).ok());
    CHECK(!convertSql(dialect, Dialect::PostgreSQL, sql).ok());
    CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
    CHECK(!compile(dialect, "ALTER TABLE jobs ADD COLUMN v INT, ALGORITHM='INPLACE';")->ok());
    success(*compile(dialect, "ALTER TABLE jobs ALGORITHM=INPLACE;"));
    success(*compile(dialect, "ALTER TABLE jobs ADD COLUMN v INT, LOCK=NONE, "
                                     "ALGORITHM=INSTANT, LOCK=DEFAULT;"));
    CHECK(checkSqlScript(dialect, "CREATE TABLE jobs (id INT PRIMARY KEY); "
             "ALTER TABLE jobs ALGORITHM=INPLACE, ADD COLUMN priority INT, LOCK=NONE; "
             "SELECT priority FROM jobs;").ok());
  }
  CHECK(has(*compile(mysql, "ALTER TABLE jobs ADD COLUMN v INT, ALGORITHM=NOCOPY;"), DiagnosticCode::UnsupportedSyntax));
  success(*compile(maria, "ALTER TABLE jobs ADD COLUMN v INT, ALGORITHM=NOCOPY, LOCK=NONE;"));
  const std::string instant = "ALTER TABLE jobs ADD COLUMN v INT, ALGORITHM=INSTANT, LOCK=NONE;";
  const auto invalid = compile(mysql, instant);
  CHECK(has(*invalid, DiagnosticCode::InvalidQueryShape));
  CHECK(invalid->source.slice(invalid->diagnostics.front().range) == "LOCK=NONE");
  success(*compile(maria, instant));
  LanguageOptions oldMySql;
  oldMySql.mySqlVersion = MySqlVersion{8, 0, 11};
  const std::string instantDefault = "ALTER TABLE jobs ADD COLUMN v INT, ALGORITHM=INSTANT, LOCK=DEFAULT;";
  const auto old = compile(mysql, instantDefault, oldMySql);
  CHECK(has(*old, DiagnosticCode::UnsupportedVersion));
  CHECK(old->source.slice(old->diagnostics.front().range) == "INSTANT");
  ConversionOptions target;
  target.targetLanguage = oldMySql;
  const auto downgraded = convertSql(mysql, mysql, instantDefault, target);
  CHECK(!downgraded.ok() && downgraded.diagnostics.front().code == DiagnosticCode::UnsupportedVersion);
  success(*compile(Dialect::TiDB, instantDefault));
  const std::string copyNone = "ALTER TABLE jobs ADD COLUMN v INT, ALGORITHM=COPY, LOCK=NONE;";
  CHECK(has(*compile(mysql, copyNone), DiagnosticCode::InvalidQueryShape));
  success(*compile(maria, copyNone));
  LanguageOptions oldMaria;
  oldMaria.mariaDbVersion = std::pair{11, 1};
  CHECK(has(*compile(maria, copyNone, oldMaria), DiagnosticCode::UnsupportedVersion));
  CHECK(!convertSql(maria, mysql, copyNone).ok());

  for (const auto *partition : {
         "ALTER TABLE jobs ALGORITHM=INPLACE, LOCK=NONE, ADD PARTITION (PARTITION p1 VALUES LESS THAN MAXVALUE);",
         "ALTER TABLE jobs ALGORITHM=INPLACE, LOCK=NONE, DROP PARTITION p0;",
         "ALTER TABLE jobs ALGORITHM=COPY, LOCK=SHARED REMOVE PARTITIONING;",
         "ALTER TABLE jobs ALGORITHM=DEFAULT, LOCK=DEFAULT PARTITION BY HASH (id) PARTITIONS 2;"}) {
    const auto parsed = compile(mysql, partition);
    success(*parsed);
    const auto generated = generateSql(parsed->model, mysql);
    CHECK(generated.ok());
    success(*compile(mysql, generated.sql));
  }
}
void tiDbOnlineAlterAssertions() {
  constexpr auto tidb = Dialect::TiDB;
  LanguageOptions current;
  current.tiDbVersion = parseEngineVersion("v8.5.7");
  CHECK(current.tiDbVersion && current.tiDbVersion->couldMeet(8, 5, 7));
  CHECK(!current.tiDbVersion->couldMeet(8, 5, 8));
  const auto oceanbase = parseEngineVersion("4.3.5.5");
  CHECK(oceanbase && oceanbase->revision == 5 && !oceanbase->couldMeet(4, 3, 5, 6));
  CHECK(!parseEngineVersion("0.1") && !parseEngineVersion("4..3"));
  CHECK(!parseEngineVersion("4.3.5.5.1") && !parseEngineVersion("8.5.999999999999999999"));
  CHECK(parseEngineVersion("8")->couldMeet(8, 5, 7) && !parseEngineVersion("8")->couldMeet(9));
  const auto source = "alter table jobs algorithm inplace, add index ix_value(value), lock = exclusive;";
  const auto compiled = compile(tidb, source, current);
  success(*compiled);
  const auto &ddl = *compiled->model.front().ddl;
  CHECK(ddl.actions.front().kind == AlterKind::AddIndex && ddl.mysqlAlterDirectives.size() == 2);
  CHECK(std::get<MySqlAlterAlgorithm>(ddl.mysqlAlterDirectives.front().value) == MySqlAlterAlgorithm::Inplace);
  CHECK(std::get<MySqlAlterLock>(ddl.mysqlAlterDirectives.back().value) == MySqlAlterLock::Exclusive);
  CHECK(dumpModel(*compiled).find("\"algorithm\":\"INPLACE\"") != std::string::npos);
  const auto emitted = generateSql(compiled->model, tidb);
  CHECK(emitted.ok() && emitted.sql.find("ALGORITHM = INPLACE, LOCK = EXCLUSIVE") != std::string::npos);
  success(*compile(tidb, emitted.sql, current));
  FormatOptions format;
  format.language = current;
  const auto formatted = formatSql(tidb, source, {}, format);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("LOCK = EXCLUSIVE") != std::string::npos);
  CHECK(formatSql(tidb, formatted.sql, {}, format).sql == formatted.sql);
  ConversionOptions conversion;
  conversion.language = current;
  CHECK(convertSql(tidb, tidb, source, conversion).ok());
  CHECK(!convertSql(tidb, Dialect::MySQL, source, conversion).ok());
  auto legacy = current;
  legacy.tiDbVersion = parseEngineVersion("2.1.19");
  CHECK(has(*compile(tidb, source, legacy), DiagnosticCode::UnsupportedVersion));
  conversion.targetLanguage = legacy;
  const auto downgrade = convertSql(tidb, tidb, source, conversion);
  CHECK(!downgrade.ok() && downgrade.diagnostics.front().code == DiagnosticCode::UnsupportedVersion);
  success(*compile(tidb, "ALTER TABLE jobs ADD INDEX ix_value(value), ALGORITHM=COPY, LOCK=NONE;", current));
  success(*compile(tidb, "ALTER TABLE jobs ALGORITHM=INSTANT, ADD INDEX ix_value(value), ALGORITHM=INPLACE;", current));
  const auto rejected = compile(tidb, "ALTER TABLE jobs ALGORITHM=INPLACE, ADD INDEX ix_value(value), ALGORITHM=INSTANT;", current);
  CHECK(rejected->syntaxValid && has(*rejected, DiagnosticCode::InvalidQueryShape));
  CHECK(rejected->source.slice(rejected->diagnostics.front().range) == "ALGORITHM=INSTANT");
  CHECK(has(*compile(tidb, "ALTER TABLE jobs ADD COLUMN q INT, ALGORITHM=NOCOPY;", current), DiagnosticCode::UnsupportedSyntax));
}
void tiDbTableTtl() {
  constexpr auto tidb = Dialect::TiDB;
  LanguageOptions native;
  native.tiDbVersion = parseEngineVersion("8.5.7");
  const std::string table = "CREATE TABLE events(id int, created_at TIMESTAMP, expired_on DATE)";
  const std::string rule = " TTL = created_at + INTERVAL 3 DAY TTL_ENABLE='OFF'";
  const std::string source = table + rule + " TTL_JOB_INTERVAL='1d1.5h30m'; "
      "ALTER TABLE events TTL = expired_on + INTERVAL 0 DAY TTL_ENABLE = 'OFF'; "
      "ALTER TABLE events TTL_JOB_INTERVAL = '2h'; "
      "ALTER TABLE events RENAME COLUMN expired_on TO expires_at; "
      "ALTER TABLE events REMOVE TTL; ALTER TABLE events DROP COLUMN expires_at;";
  const auto parsed = compile(tidb, source, native);
  success(*parsed);
  const auto &first = parsed->model.at(parsed->model.roots.front() - 1);
  const auto &ttl = *first.ddl->tiDbTtl;
  CHECK(ttl.rule && ttl.rule->column == "created_at" && ttl.rule->unit == IntervalUnit::Day);
  CHECK(ttl.enabled == false && first.expressions.at(ttl.jobInterval).value == "1d1.5h30m");
  CHECK(dumpModel(*parsed).find("\"tiDbTtl\"") != std::string::npos);
  const auto generated = generateSql(parsed->model, tidb);
  CHECK(generated.ok() && generated.sql.find("REMOVE TTL") != std::string::npos);
  success(*compile(tidb, generated.sql, native));
  const auto comment = table +
      " /*T![ttl] ttl=created_at + interval _utf8mb4'1:30' minute_second */ "
      "/*T![ttl] ttl_enable='OFF' */ /*T![ttl] ttl_job_interval='1h' */;";
  success(*compile(tidb, comment, native));
  const auto inert = compile(Dialect::MySQL, comment);
  success(*inert);
  CHECK(!inert->model.at(inert->model.roots.front() - 1).ddl->tiDbTtl);
  FormatOptions formatter;
  formatter.language = native;
  const std::string lowerCase = table + " ttl=created_at+interval 2 day ttl_enable='Off';";
  const auto formatted = formatSql(tidb, lowerCase, {}, formatter);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("TTL_ENABLE") != std::string::npos);
  success(*compile(tidb, formatted.sql, native));
  CHECK(formatted.sql == formatSql(tidb, formatted.sql, {}, formatter).sql);
  for (const auto *suffix : {" TTL = id + INTERVAL 1 HOUR;", " TTL = missing + INTERVAL 1 DAY;",
                             " TTL = created_at + INTERVAL NULL DAY;", " TTL = created_at + INTERVAL 'bad' DAY;",
                             " TTL_ENABLE='OFF';",
                             " TTL_JOB_INTERVAL='2h';", " TTL = created_at + INTERVAL -1 DAY;",
                             " TTL = created_at + INTERVAL (1+2) DAY;",
                             " TTL = events.created_at + INTERVAL 1 DAY;",
                             " TTL = created_at + INTERVAL 1 BOGUS;",
                             " TTL = created_at + INTERVAL 1 HOUR TTL_ENABLE='false';",
                             " TTL = created_at + INTERVAL 1 HOUR TTL_JOB_INTERVAL='30s';"})
    CHECK(!compile(tidb, table + suffix, native)->ok());
  for (const auto *alter : {"ALTER TABLE events DROP COLUMN created_at;",
                            "ALTER TABLE events MODIFY created_at int;",
                            "ALTER TABLE events RENAME COLUMN created_at TO renamed; ALTER TABLE events DROP COLUMN renamed;",
                            "ALTER TABLE events REMOVE TTL; ALTER TABLE events TTL_ENABLE='OFF';",
                            "ALTER TABLE events TTL=created_at+INTERVAL 0 DAY, TTL_ENABLE='OFF';"})
    CHECK(!compile(tidb, table + rule + "; " + alter, native)->ok());
  CHECK(!compile(tidb, "CREATE TEMPORARY TABLE events(created_at DATE)" + rule + ";", native)->ok());
  success(*compile(tidb, "ALTER TABLE external_table TTL_ENABLE='OFF';", native));
  success(*compile(tidb, table + rule + ", TTL=expired_on+INTERVAL 1 DAY;", native));
  LanguageOptions earlier;
  earlier.tiDbVersion = parseEngineVersion("6.4");
  CHECK(has(*compile(tidb, table + rule + ";", earlier), DiagnosticCode::UnsupportedVersion));
  earlier.tiDbVersion = parseEngineVersion("6.5.0");
  success(*compile(tidb, table + rule + ";", earlier));
  CHECK(has(*compile(tidb, source, earlier), DiagnosticCode::UnsupportedVersion));
  ConversionOptions convert;
  convert.language = native;
  convert.targetLanguage = earlier;
  CHECK(!convertSql(tidb, tidb, source, convert).ok());
  CHECK(!convertSql(tidb, Dialect::MySQL, table + rule + ";", convert).ok());
  CHECK(convertSql(tidb, tidb, table + rule + ";", convert).ok());
}
void tiDbPartialIndexes() {
  constexpr auto tidb = Dialect::TiDB;
  LanguageOptions language;
  language.tiDbVersion = parseEngineVersion("8.5.7");
  auto previous = language;
  previous.tiDbVersion = parseEngineVersion("8.5.6");
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "app", "jobs",
      {{"id", ValueType::Integer}, {"score", ValueType::Integer}, {"label", ValueType::String}}});
  const NameResolutionContext names{"app", "app", tidb};
  const std::vector<std::string> statements{
      "CREATE UNIQUE INDEX ix ON jobs (label) WHERE score > 10 INVISIBLE;",
      "ALTER TABLE jobs ADD INDEX ix (label) INVISIBLE WHERE 10 < jobs.score;",
      "CREATE TABLE jobs (id INT PRIMARY KEY, label VARCHAR(20), INDEX ix (label) WHERE score IS NOT NULL, score INT);",
      "CREATE INDEX ix ON jobs ((LOWER(label))) WHERE score <> 10;"
  };
  for (const auto &statement : statements) {
    const auto compiled = compile(tidb, statement, language, &catalog, names);
    success(*compiled);
    const auto &query = compiled->model.front();
    const auto &ddl = *query.ddl;
    const auto predicate = ddl.predicate ? ddl.predicate :
        !ddl.tableIndexes.empty() ? ddl.tableIndexes.front().predicate : ddl.actions.front().index->predicate;
    CHECK(predicate && !query.expressions.at(predicate).operands.empty());
    CHECK(std::any_of(query.expressions.at(predicate).operands.begin(), query.expressions.at(predicate).operands.end(),
        [&](auto child) { return query.expressions.at(child).binding.has_value(); }));
    CHECK(has(*compile(tidb, statement, previous, &catalog, names), DiagnosticCode::UnsupportedVersion));
    CHECK(!compile(Dialect::MySQL, statement)->ok());
    const auto output = generateSql(compiled->model, tidb);
    CHECK(output.ok() && output.sql.find(" WHERE ") != std::string::npos);
    success(*compile(tidb, output.sql, language, &catalog, names));
    CHECK(!generateSql(compiled->model, Dialect::PostgreSQL).ok());
    FormatOptions format;
    format.language = language;
    const auto formatted = formatSql(tidb, statement, {}, format);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    success(*compile(tidb, formatted.sql, language, &catalog, names));
    CHECK(formatSql(tidb, formatted.sql, {}, format).sql == formatted.sql);
    ConversionOptions conversion;
    conversion.language = language;
    conversion.catalog = &catalog;
    conversion.names = names;
    CHECK(convertSql(tidb, tidb, statement, conversion).ok());
    conversion.targetLanguage = previous;
    const auto rejected = convertSql(tidb, tidb, statement, conversion);
    CHECK(!rejected.ok() && rejected.diagnostics.front().code == DiagnosticCode::UnsupportedVersion);
  }
  for (const auto &predicate : {"score > -1", "score > 1 AND id > 0", "(score > 1)", "score = NULL",
                                "score > id", "ABS(score) > 1", "score IN (1, 2)"})
    CHECK(!compile(tidb, std::string("CREATE INDEX ix ON jobs(label) WHERE ") + predicate, language)->ok());
  const auto unknown = compile(tidb, "CREATE INDEX ix ON jobs(label) WHERE missing > 1", language, &catalog, names);
  CHECK(has(*unknown, DiagnosticCode::UnknownColumn));
  const auto wrong = compile(tidb, "CREATE INDEX ix ON jobs(label) WHERE score > '10'", language, &catalog, names);
  CHECK(has(*wrong, DiagnosticCode::InvalidQueryShape));
  CHECK(wrong->source.slice(wrong->diagnostics.front().range) == "'10'");
  CHECK(!checkSqlScript(tidb, "CREATE TABLE jobs(id INT PRIMARY KEY, label VARCHAR(20)); "
      "ALTER TABLE jobs ADD COLUMN score INT, ADD INDEX ix (label) WHERE score > 0;", language).ok());
}
void tiDbIndexCatalogOptions() {
  constexpr auto tidb = Dialect::TiDB;
  LanguageOptions language;
  language.tiDbVersion = parseEngineVersion("8.5.7");
  const std::string predicate = "WHERE score > 5";
  const auto standalone = "CREATE INDEX ix USING HASH ON jobs (id) COMMENT 'old' " +
      predicate + " COMMENT 'worker''s queue' INVISIBLE";
  const auto compiled = compile(tidb, standalone, language);
  success(*compiled);
  const auto &index = *compiled->model.front().ddl;
  CHECK(index.mysqlIndexMethod == TableIndexMethod::Hash);
  CHECK(index.mysqlIndexComment && *index.mysqlIndexComment == "worker's queue");
  CHECK(index.mysqlIndexVisibility && !index.mysqlIndexVisibility->visible && index.predicate);
  const auto dumped = dumpModel(*compiled);
  CHECK(dumped.find("\"mysqlIndexMethod\":\"HASH\"") != std::string::npos);
  CHECK(dumped.find("worker's queue") != std::string::npos);
  const auto generated = generateSql(compiled->model, tidb);
  CHECK(generated.ok() && generated.sql.find("COMMENT 'worker''s queue'") != std::string::npos);
  success(*compile(tidb, generated.sql, language));

  const std::string native = "CREATE TABLE `jobs` (`id` int NOT NULL, `score` int DEFAULT NULL, "
      "PRIMARY KEY (`id`) /*T![clustered_index] CLUSTERED */, "
      "KEY `ix` (`id`) WHERE `score` > 5 /*!80000 INVISIBLE */ COMMENT 'worker''s queue') "
      "ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin;";
  const auto table = compile(tidb, native, language);
  success(*table);
  const auto &inlineIndex = table->model.front().ddl->tableIndexes.front();
  CHECK(inlineIndex.comment && *inlineIndex.comment == "worker's queue");
  CHECK(inlineIndex.predicate && inlineIndex.visibility && !inlineIndex.visibility->visible);
  const auto reconstructed = generateSql(table->model, tidb);
  CHECK(reconstructed.ok() && reconstructed.sql.find("INVISIBLE") != std::string::npos);
  success(*compile(tidb, reconstructed.sql, language));
  FormatOptions format;
  format.language = language;
  const auto formatted = formatSql(tidb, native, {}, format);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("/*!80000 INVISIBLE */") != std::string::npos);
  success(*compile(tidb, formatted.sql, language));
  CHECK(!compile(tidb, "SELECT /*!80000 1 + 2 */")->ok());
}
void mySqlSpecialIndexes() {
  constexpr auto mysql = Dialect::MySQL;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "app", "articles",
      {{"id", ValueType::Integer}, {"body", ValueType::String}}});
  const NameResolutionContext names{"app", "app", mysql};
  const auto standalone = "CREATE FULLTEXT INDEX keyword_idx ON articles (body) WITH PARSER ngram;";
  const auto parsed = compile(mysql, standalone, {}, &catalog, names);
  success(*parsed);
  CHECK(parsed->model.front().ddl->mysqlSpecialIndex->kind == MySqlIndexKind::FullText);
  CHECK(parsed->model.front().ddl->mysqlSpecialIndex->parser == "ngram");
  CHECK(dumpModel(*parsed).find("\"kind\":\"FULLTEXT\"") != std::string::npos);
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
  CHECK(!convertSql(mysql, Dialect::PostgreSQL, standalone).ok());
  CHECK(convertSql(mysql, mysql, standalone).ok());
  for (const auto *sql : {
         standalone,
         "CREATE TABLE messages (body TEXT, FULLTEXT KEY lookup (body(10)) WITH PARSER ngram);",
         "CREATE TABLE messages (body TEXT, FULLTEXT (body));",
         "CREATE TABLE locations (shape GEOMETRY NOT NULL, SPATIAL INDEX shape_idx (shape));",
         "CREATE SPATIAL INDEX shape_idx ON locations (shape);",
         "CREATE TABLE locations (shape POINT NOT NULL, SPATIAL KEY (shape));"}) {
    const auto compiled = compile(mysql, sql);
    success(*compiled);
    const auto &ddl = *compiled->model.front().ddl;
    CHECK(ddl.mysqlSpecialIndex || (!ddl.tableIndexes.empty() && ddl.tableIndexes.front().mysqlSpecialIndex));
    const auto generated = generateSql(compiled->model, mysql);
    CHECK(generated.ok());
    success(*compile(mysql, generated.sql));
    const auto formatted = formatSql(mysql, sql, {});
    CHECK(formatted.ok() && formatted.syntaxSupported);
    CHECK(formatSql(mysql, formatted.sql, {}).sql == formatted.sql);
    success(*compile(mysql, formatted.sql));
  }
  for (const auto *bad : {
        "CREATE FULLTEXT INDEX keyword_idx ON articles (id);",
        "CREATE TABLE invalid (body BLOB, FULLTEXT INDEX lookup (body));",
        "CREATE TABLE invalid (shape POINT, SPATIAL INDEX lookup (shape));",
        "CREATE TABLE invalid (shape INT NOT NULL, SPATIAL KEY lookup (shape));",
        "CREATE TABLE invalid (shape POINT NOT NULL, SPATIAL INDEX lookup (shape(10)));",
        "CREATE FULLTEXT INDEX keyword_idx ON articles (body DESC);",
        "CREATE SPATIAL INDEX lookup ON locations (a,b);"}) {
    CHECK(has(*compile(mysql, bad, {}, &catalog, names), DiagnosticCode::InvalidQueryShape));
  }
  CHECK(!compile(Dialect::TiDB, standalone)->ok());
  success(*compile(Dialect::MariaDB, "CREATE FULLTEXT INDEX lookup ON articles (body);"));
  success(*compile(Dialect::MariaDB, "CREATE SPATIAL INDEX lookup ON geo (point_column DESC);"));

  catalog.tables.push_back({"app", "app", "surveys",
      {{"id", ValueType::Integer}, {"shape", ValueType::String}}});
  for (const auto dialect : {mysql, Dialect::MariaDB}) {
    for (const auto *sql : {
           "ALTER TABLE articles ADD FULLTEXT KEY search_idx (body) WITH PARSER ngram;",
           "ALTER TABLE surveys ADD SPATIAL INDEX loc_idx (location), ADD COLUMN location POINT NOT NULL;",
           "ALTER TABLE surveys MODIFY shape POINT NOT NULL, ADD SPATIAL KEY loc_idx (shape);",
           "ALTER TABLE surveys ADD FULLTEXT (abstract), ADD COLUMN abstract TEXT;",
           "ALTER TABLE surveys ADD COLUMN abstract TEXT, ADD FULLTEXT (abstract);"}) {
      const auto compiled = compile(dialect, sql, {}, &catalog, names);
      success(*compiled);
      const auto &statement = compiled->model.front();
      const auto &actions = statement.ddl->actions;
      const auto action = std::find_if(actions.begin(), actions.end(),
                                       [](const auto &entry) { return entry.kind == AlterKind::AddIndex; });
      CHECK(action != actions.end() && action->index && action->index->mysqlSpecialIndex);
      CHECK(statement.expressions.at(action->index->keys.front().expression).binding);
      CHECK(dumpModel(*compiled).find("\"mysqlSpecialIndex\"") != std::string::npos);
      const auto generated = generateSql(compiled->model, dialect);
      CHECK(generated.ok());
      success(*compile(dialect, generated.sql, {}, &catalog, names));
      const auto formatted = formatSql(dialect, sql, {});
      CHECK(formatted.ok() && formatted.syntaxSupported);
      CHECK(formatSql(dialect, formatted.sql, {}).sql == formatted.sql);
      success(*compile(dialect, formatted.sql, {}, &catalog, names));
      CHECK(convertSql(dialect, dialect, sql).ok());
      CHECK(!convertSql(dialect, Dialect::PostgreSQL, sql).ok());
    }
  }
  for (const auto *sql : {
         "ALTER TABLE surveys ADD SPATIAL INDEX p(location), ADD COLUMN location POINT;",
         "ALTER TABLE surveys ADD SPATIAL INDEX p(location), ADD COLUMN location INT NOT NULL;"}) {
    CHECK(has(*compile(mysql, sql, {}, &catalog, names), DiagnosticCode::InvalidQueryShape));
  }
  CHECK(has(*compile(mysql, "ALTER TABLE articles ADD FULLTEXT KEY i(body), ADD FULLTEXT KEY i(body);",
                     {}, &catalog, names), DiagnosticCode::DuplicateAlias));
  CHECK(has(*compile(mysql, "ALTER TABLE articles ADD FULLTEXT KEY i(body), DROP COLUMN body;",
                     {}, &catalog, names), DiagnosticCode::UnknownColumn));
  CHECK(!compile(Dialect::TiDB, "ALTER TABLE articles ADD FULLTEXT KEY i(body);")->ok());
  success(*compile(mysql, "CREATE TABLE article_archive (id INT PRIMARY KEY, body TEXT); "
                          "ALTER TABLE article_archive ADD FULLTEXT KEY lookup (body); "
                          "SELECT id FROM article_archive;"));
}
void mySqlFullTextSearches() {
  using Mode = MySqlFullTextMode;
  for (const auto dialect : {Dialect::MySQL, Dialect::MariaDB}) {
    MemoryCatalog catalog;
    catalog.tables.push_back({"app", "app", "articles",
        {{"id", ValueType::Integer}, {"title", ValueType::String}, {"body", ValueType::String}}});
    catalog.tables.push_back({"app", "app", "notes", {{"body", ValueType::String}}});
    const NameResolutionContext names{"app", "app", dialect};
    const std::pair<Mode,const char *> examples[] = {
      {Mode::Default, "select match(a.title) against(?) from articles a"},
      {Mode::NaturalLanguage, "select match(title) against('forest' in natural language mode) from articles"},
      {Mode::Boolean, "select match(title,body) against(lower('+FOREST') in boolean mode) from articles"},
      {Mode::QueryExpansion, "select match(title) against((select 'forest') with query expansion) from articles"},
      {Mode::NaturalLanguageExpansion, "select match(a.title, a.body) against(@word "
          "in natural language mode with query expansion) from articles a"},
      {Mode::Default, "select match(title) against(('forest' = 'forest')) from articles"},
      {Mode::Default, "select match(title) against(NULL) from articles"},
      {Mode::Default, "select match(title,title) against(123) from articles"},
    };
    for (const auto &[mode, sql] : examples) {
      const auto compiled = compile(dialect, sql, {}, &catalog, names);
      success(*compiled);
      const auto &search = projection(*compiled);
      CHECK(search.mySqlFullText == mode && search.type == ValueType::Decimal);
      CHECK(compiled->model.types.get(search.sqlType).family == TypeFamily::Floating);
      CHECK(compiled->model.types.get(search.sqlType).bits == 64);
      CHECK(compiled->model.front().expressions.at(search.operands.front()).binding);
      CHECK(dumpAST(*compiled).find("\"mySqlFullText\"") != std::string::npos);
      CHECK(dumpModel(*compiled).find("\"mySqlFullText\"") != std::string::npos);
      const auto generated = generateSql(compiled->model, dialect);
      CHECK(generated.ok());
      const auto roundTrip = compile(dialect, generated.sql, {}, &catalog, names);
      success(*roundTrip);
      CHECK(projection(*roundTrip).mySqlFullText == mode);
      const auto formatted = formatSql(dialect, sql, {});
      CHECK(formatted.ok() && formatted.syntaxSupported);
      CHECK(formatSql(dialect, formatted.sql, {}).sql == formatted.sql);
      const auto formattedParsed = compile(dialect, formatted.sql, {}, &catalog, names);
      success(*formattedParsed);
      CHECK(projection(*formattedParsed).mySqlFullText == mode);
      CHECK(convertSql(dialect, dialect, sql).ok());
      CHECK(!convertSql(dialect, Dialect::PostgreSQL, sql).ok());
      CHECK(!generateSql(compiled->model, Dialect::PostgreSQL).ok());
    }
    for (const auto *bad : {
           "select match(id) against('x') from articles",
           "select match(a.title, n.body) against('x') from articles a cross join notes n",
           "select match(title) against(lower(body)) from articles"})
      CHECK(has(*compile(dialect, bad, {}, &catalog, names), DiagnosticCode::InvalidQueryShape));
    for (const auto *bad : {
           "select match() against('forest') from articles",
           "select match(title) against('forest' = 'forest') from articles",
           "select match(title) against('forest' in boolean mode with query expansion) from articles",
           "select match(title) against('forest') over() from articles"})
      CHECK(!compile(dialect, bad)->syntaxValid);
  }
  CHECK(!compile(Dialect::TiDB, "SELECT MATCH(title) AGAINST('forest') FROM articles")->ok());
}
void oracleRoutineExistenceGuards() {
  constexpr auto ora = Dialect::Oracle;
  LanguageOptions current;
  current.oracleMajor = 19;
  current.oracleReleaseUpdate = 28;
  auto older = current;
  older.oracleReleaseUpdate = 27;
  const std::string function = "CREATE FUNCTION IF NOT EXISTS safe_value(a NUMBER) RETURN NUMBER AS "
                               "BEGIN RETURN a + 2; END;";
  const std::string procedure = "CREATE PROCEDURE IF NOT EXISTS safe_update(a NUMBER) AS "
                                "seen NUMBER; BEGIN seen := a; INSERT INTO work_log VALUES(a); END;";
  for (const auto &sql : {function, procedure}) {
    const auto parsed = compileRoutine(ora, sql, current);
    CHECK(parsed.ok() && parsed.ast.ifNotExists && parsed.ast.ifNotExistsOrigin);
    const auto range = *parsed.ast.ifNotExistsOrigin;
    CHECK(sql.substr(range.begin, range.end - range.begin) == "IF NOT EXISTS");
    CHECK(dumpRoutineModel(parsed).find("\"ifNotExistsRange\"") != std::string::npos);
    const auto unsupported = compileRoutine(ora, sql, older);
    CHECK(!unsupported.ok() && unsupported.diagnostics.front().code == DiagnosticCode::UnsupportedVersion);
    const auto oldRange = unsupported.diagnostics.front().range;
    CHECK(sql.substr(oldRange.begin, oldRange.end - oldRange.begin) == "IF");
    auto compatibility = current;
    compatibility.extension = SqlExtension::OceanBaseOracle;
    const auto job = compileRoutine(ora, sql, compatibility);
    CHECK(!job.ok() && job.diagnostics.front().code == DiagnosticCode::UnsupportedSyntax);
    ConversionOptions options;
    options.language = current;
    const auto same = convertSql(ora, ora, sql, options);
    CHECK(same.ok() && same.sql.find("IF NOT EXISTS") != std::string::npos);
    CHECK(compileRoutine(ora, same.sql, current).ok());
    options.targetLanguage = older;
    const auto rejected = convertSql(ora, ora, sql, options);
    CHECK(!rejected.ok() && rejected.sql.empty() && rejected.diagnostics.front().code == DiagnosticCode::UnsupportedVersion);
    CHECK(rejected.diagnostics.front().range.begin == range.begin);
    CHECK(!convertSql(ora, Dialect::PostgreSQL, sql, options).ok());
    FormatOptions formatting;
    formatting.language = current;
    const auto formatted = formatSql(ora, sql, {}, formatting);
    CHECK(formatted.ok() && formatted.syntaxSupported && compileRoutine(ora, formatted.sql, current).ok());
  }
  CHECK(!compileRoutine(ora, "CREATE OR REPLACE " + function.substr(7), current).ok());
  CHECK(!compileRoutine(ora, "CREATE PROCEDURE IF EXISTS p AS BEGIN NULL; END;", current).ok());
  const auto transaction = checkSqlScript(ora,
      "INSERT INTO work_log VALUES(1);\n" + procedure +
      "\n/\nSET TRANSACTION READ ONLY;\nSELECT 1 FROM dual;", current);
  CHECK(transaction.ok());
  const auto unchanged = checkSqlScript(ora,
      "CREATE FUNCTION safe_value(a NUMBER) RETURN NUMBER AS BEGIN RETURN a; END;\n/\n"
      "CREATE FUNCTION IF NOT EXISTS safe_value(a NUMBER, b NUMBER) RETURN NUMBER AS "
      "BEGIN RETURN b; END;\n/\nSELECT safe_value(1) FROM dual;", current);
  CHECK(unchanged.ok());
  const auto wrongSignature = checkSqlScript(ora,
      "CREATE FUNCTION safe_value(a NUMBER) RETURN NUMBER AS BEGIN RETURN a; END;\n/\n"
      "CREATE FUNCTION IF NOT EXISTS safe_value(a NUMBER, b NUMBER) RETURN NUMBER AS "
      "BEGIN RETURN b; END;\n/\nSELECT safe_value(1,2) FROM dual;", current);
  CHECK(!wrongSignature.ok());
}
void oracleRoutineCompilation() {
  constexpr auto ora = Dialect::Oracle;
  LanguageOptions version;
  version.oracleMajor = 19;
  version.oracleReleaseUpdate = 28;
  FormatOptions formatting;
  formatting.language = version;
  const auto statement = "alter function if exists reporting.f_score compile plsql_optimize_level=3 "
      "plsql_code_type=interpreted reuse settings;";
  const auto compiled = compile(ora, statement, version);
  success(*compiled);
  const auto &feature = *compiled->model.front().oracleRoutineAlter;
  CHECK(feature.object == OracleRoutineObject::Function && feature.compile && feature.ifExists && feature.reuseSettings);
  CHECK(feature.settings.size() == 2 && compiled->source.slice(feature.settings[0].valueOrigin) == "3");
  CHECK(compiled->model.front().transactionEffect == TransactionEffect::ImplicitCommit);
  CHECK(dumpAST(*compiled).find("\"oracleRoutineAlter\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"parameter\":\"PLSQL_CODE_TYPE\"") != std::string::npos);
  const auto fmt = formatSql(ora, statement, {}, formatting);
  CHECK(fmt.ok() && fmt.syntaxSupported && fmt.sql.find("COMPILE PLSQL_OPTIMIZE_LEVEL") != std::string::npos);
  CHECK(formatSql(ora, fmt.sql, {}, formatting).sql == fmt.sql);
  const auto emitted = generateSql(compiled->model, ora);
  CHECK(emitted.ok() && emitted.sql.find("REUSE SETTINGS") != std::string::npos);
  success(*compile(ora, emitted.sql, version));
  ConversionOptions conversion;
  conversion.language = version;
  CHECK(convertSql(ora, ora, statement, conversion).ok());
  CHECK(!convertSql(ora, Dialect::PostgreSQL, statement, conversion).ok());
  auto old = version;
  old.oracleReleaseUpdate = 27;
  CHECK(has(*compile(ora, statement, old), DiagnosticCode::UnsupportedVersion));
  conversion.targetLanguage = old;
  CHECK(!convertSql(ora, ora, statement, conversion).ok());
  auto compatibility = version;
  compatibility.extension = SqlExtension::OceanBaseOracle;
  CHECK(has(*compile(ora, statement, compatibility), DiagnosticCode::UnsupportedSyntax));
  const auto package = compile(ora, "ALTER PACKAGE reporting.pkg COMPILE DEBUG BODY REUSE SETTINGS;", version);
  success(*package);
  CHECK(package->model.front().oracleRoutineAlter->part == OraclePackageCompilePart::Body);
  CHECK(package->model.front().oracleRoutineAlter->debug);
  success(*compile(ora, "ALTER PROCEDURE p_job NONEDITIONABLE;", version));
  for (const auto *sql : {"ALTER FUNCTION fn COMPILE PLSQL_OPTIMIZE_LEVEL=4;",
                          "ALTER FUNCTION fn COMPILE PLSQL_CODE_TYPE='NATIVE';",
                          "ALTER FUNCTION fn COMPILE PLSQL_DEBUG=FALSE PLSQL_DEBUG=TRUE;"})
    CHECK(has(*compile(ora, sql, version), DiagnosticCode::InvalidQueryShape));
  CHECK(!compile(ora, "ALTER PACKAGE PK COMPILE BODY DEBUG;", version)->syntaxValid);

  MemoryCatalog catalog;
  catalog.routines.push_back({"database", "REPORTING", "F_SCORE", 1, 1});
  catalog.routines.push_back({"database", "REPORTING", "F_OTHER", 1, 1});
  catalog.tables.push_back({"database", "REPORTING", "AUDIT_LOG", {{"ID", ValueType::Decimal}}});
  const NameResolutionContext names{"database", "REPORTING", ora};
  ScriptContext context(ora, &catalog, names);
  const auto observe = [&](std::string sql) {
    const auto result = compile(ora, std::move(sql), version, &context, names);
    success(*result);
    CHECK(!context.observe(result->model, result->model.roots.front()));
  };
  observe("ALTER FUNCTION F_SCORE COMPILE PLSQL_OPTIMIZE_LEVEL=3 REUSE SETTINGS;");
  CHECK(context.findRoutines(names, {"F_SCORE"}, false).size() == 1);
  observe("ALTER FUNCTION F_SCORE COMPILE PLSQL_CCFLAGS='NEW_API:TRUE' REUSE SETTINGS;");
  CHECK(context.findRoutines(names, {"F_SCORE"}, false).empty());
  CHECK(!context.routineLookupComplete(names, {"F_SCORE"}, false));
  CHECK(context.findRoutines(names, {"F_OTHER"}, false).size() == 1);
  CHECK(context.findTable(names, {"AUDIT_LOG"}));
  const auto definition = compileRoutine(ora, "CREATE OR REPLACE FUNCTION F_SCORE RETURN NUMBER AS BEGIN RETURN 0; END;", version);
  CHECK(definition.ok() && !context.observe(definition));
  const auto replacement = context.findRoutines(names, {"F_SCORE"}, false);
  CHECK(replacement.size() == 1 && replacement.front().minArguments == 0);
  CHECK(checkSqlScript(ora, "INSERT INTO AUDIT_LOG VALUES(1); ALTER FUNCTION IF EXISTS F_SCORE COMPILE; "
      "SET TRANSACTION READ ONLY; SELECT ID FROM AUDIT_LOG;", version, &catalog, names).ok());
}
void oracleExistenceGuards() {
  constexpr auto oracle = Dialect::Oracle;
  LanguageOptions current;
  current.oracleMajor = 19;
  current.oracleReleaseUpdate = 28;
  auto older = current;
  older.oracleReleaseUpdate = 27;
  FormatOptions formatting;
  formatting.language = current;
  for (const auto *sql : {
         "create table if not exists sample_table (id NUMBER);",
         "alter table if exists sample_table add (label VARCHAR2(20));",
         "create view if not exists sample_view as select 1 id from dual;",
         "create index if not exists sample_idx on sample_table (id);",
         "create sequence if not exists sample_seq start with 10;",
         "alter sequence if exists sample_seq increment by 10;",
         "drop table if exists sample_table purge;",
         "drop view if exists sample_view;",
         "drop function if exists sample_fn;",
         "drop procedure if exists sample_proc;"}) {
    const auto compiled = compile(oracle, sql, current);
    success(*compiled);
    CHECK(compiled->model.front().ddl->ifNotExists || compiled->model.front().ddl->ifExists);
    const auto prior = compile(oracle, sql, older);
    CHECK(has(*prior, DiagnosticCode::UnsupportedVersion));
    CHECK(prior->source.slice(prior->diagnostics.front().range) == "if");
    const auto emitted = generateSql(compiled->model, oracle);
    CHECK(emitted.ok());
    success(*compile(oracle, emitted.sql, current));
    const auto formatted = formatSql(oracle, sql, {}, formatting);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    CHECK(formatSql(oracle, formatted.sql, {}, formatting).sql == formatted.sql);
    success(*compile(oracle, formatted.sql, current));
  }
  auto compatibility = current;
  compatibility.extension = SqlExtension::OceanBaseOracle;
  CHECK(has(*compile(oracle, "CREATE TABLE IF NOT EXISTS small_t(id NUMBER)", compatibility),
            DiagnosticCode::UnsupportedSyntax));
  CHECK(!compile(oracle, "CREATE OR REPLACE VIEW IF NOT EXISTS v AS SELECT 1 id FROM dual", current)->ok());
  ConversionOptions conversion;
  conversion.language = current;
  conversion.targetLanguage = older;
  const auto rejected = convertSql(oracle, oracle, "CREATE TABLE IF NOT EXISTS sample_table (id NUMBER)", conversion);
  CHECK(!rejected.ok() && rejected.diagnostics.front().code == DiagnosticCode::UnsupportedVersion);
  conversion.targetLanguage = current;
  CHECK(convertSql(oracle, oracle, "CREATE TABLE IF NOT EXISTS sample_table (id NUMBER)", conversion).ok());
}
void oracleFlashbackQueries() {
  constexpr auto dialect = Dialect::Oracle;
  MemoryCatalog catalog;
  catalog.tables.push_back({"", "APP", "EVENTS", {{"ID", ValueType::Integer}, {"AMOUNT", ValueType::Integer}}});
  LanguageOptions options;
  options.describeQueryOutput = true;
  const NameResolutionContext scope{"", "APP", dialect};
  const auto sql = "SELECT e.VERSIONS_XID, e.VERSIONS_STARTTIME, e.ID "
                   "FROM events AS OF SCN :snapshot VERSIONS BETWEEN SCN MINVALUE AND MAXVALUE e";
  const auto compiled = compile(dialect, sql, options, &catalog, scope);
  success(*compiled);
  const auto &q = compiled->model.front();
  const auto &table = q.tables.front();
  CHECK(table.oracleFlashback && table.oracleFlashback->asOf && table.oracleFlashback->versions);
  CHECK(table.oracleFlashback->versions->lower == 0 && table.oracleFlashback->versions->upper == 0);
  CHECK(q.expressions.at(table.oracleFlashback->asOf->value).kind == ExprKind::Parameter);
  CHECK(compiled->model.types.get(q.expressions.at(q.projections[0].expression).sqlType).length == 8);
  CHECK(compiled->model.types.get(q.expressions.at(q.projections[1].expression).sqlType).family == TypeFamily::Timestamp);
  CHECK(dumpAST(*compiled).find("\"oracleFlashback\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"versions\":{\"unit\":\"SCN\",\"lower\":0,\"upper\":0}") != std::string::npos);
  const auto printed = generateSql(compiled->model, dialect);
  CHECK(printed.ok());
  success(*compile(dialect, printed.sql, options, &catalog, scope));
  CHECK(!generateSql(compiled->model, Dialect::PostgreSQL).ok());
  const auto star = compile(dialect, "SELECT e.* FROM events VERSIONS BETWEEN SCN 10 AND 10 e",
                            options, &catalog, scope);
  success(*star);
  CHECK(star->queryOutput && star->queryOutput->columns.size() == 2);
  auto view = catalog.tables.front();
  view.name = "EVENT_VIEW";
  view.kind = ObjectKind::View;
  catalog.tables.push_back(std::move(view));
  auto temporary = catalog.tables.front();
  temporary.name = "EVENT_TEMP";
  temporary.sessionTemporary = true;
  catalog.tables.push_back(std::move(temporary));
  for (const auto *name : {"event_view", "event_temp"}) {
    const auto checked = compile(dialect, std::string("SELECT id FROM ") + name +
                                 " VERSIONS BETWEEN SCN 10 AND 20", {}, &catalog, scope);
    CHECK(has(*checked, DiagnosticCode::InvalidQueryShape));
  }
}

void mysqlJsonValue() {
  constexpr auto dialect = Dialect::MySQL;
  LanguageOptions options;
  options.mySqlVersion = parseMySqlVersion("8.4.11");
  const auto input = "SELECT JSON_VALUE('{}',N'$.code' RETURNING DECIMAL(8,2) "
                     "DEFAULT -1.25 ON EMPTY ERROR ON ERROR);";
  const auto parsed = compile(dialect, input, options);
  success(*parsed);
  const auto &value = projection(*parsed);
  const auto &type = parsed->model.types.get(value.sqlType);
  CHECK(value.mySqlJsonValue->pathIntroducer == "N");
  CHECK(value.mySqlJsonValue->onEmpty == JsonValueResponse::Default);
  CHECK(value.mySqlJsonValue->onError == JsonValueResponse::Error);
  CHECK(value.argumentCount() == 2 && value.operands.size() == 3);
  CHECK(type.family == TypeFamily::Decimal && type.precision == 8 && type.scale == 2);
  CHECK(type.nullability == Nullability::Nullable);
  CHECK(dumpAST(*parsed).find(R"("returnType":)") != std::string::npos);
  CHECK(dumpModel(*parsed).find(R"("onEmpty":"default")") != std::string::npos);
  const auto generated = generateSql(parsed->model, dialect);
  CHECK(generated.ok() && generated.sql.find("DEFAULT -1.25 ON EMPTY") != std::string::npos);
  success(*compile(dialect, generated.sql));
  CHECK(!generateSql(parsed->model, Dialect::MariaDB).ok());
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(dialect, input);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("N'$.code'") != std::string::npos);
  CHECK(formatSql(dialect, formatted.sql).sql == formatted.sql);

  const auto defaults = compile(dialect, "SELECT JSON_VALUE('{}','$')", options);
  success(*defaults);
  const auto &text = defaults->model.types.get(projection(*defaults).sqlType);
  CHECK(text.family == TypeFamily::VarCharacter && text.length == 512 &&
        text.collation == std::vector<std::string>{"utf8mb4_0900_bin"});
  const auto bytes = compile(dialect, "SELECT JSON_VALUE('{}','$' RETURNING CHAR(12) CHARACTER SET binary)");
  success(*bytes);
  const auto &binary = bytes->model.types.get(projection(*bytes).sqlType);
  CHECK(binary.family == TypeFamily::VarBinary && binary.length == 12);
  for (const auto *invalid : {
          "SELECT JSON_VALUE('{}','$.missing' RETURNING DECIMAL(5) DEFAULT 1.01 ON EMPTY)",
          "SELECT JSON_VALUE('{}','$.missing' RETURNING CHAR(1) DEFAULT 'abcd' ON EMPTY)",
          "SELECT JSON_VALUE('{}','$.missing' RETURNING UNSIGNED DEFAULT '-1' ON EMPTY)",
          "SELECT JSON_VALUE('{}','$.missing' RETURNING SIGNED DEFAULT 9223372036854775808 ON EMPTY)",
          "SELECT JSON_VALUE('{}','$.missing' RETURNING SIGNED DEFAULT 'bad' ON EMPTY)",
          "SELECT JSON_VALUE('{}','$[1to2]')",
          "SELECT JSON_VALUE('{}','$...')",
          "SELECT JSON_VALUE(3, '$')",
          "SELECT JSON_VALUE('{}',_binary'$.x')"})
    CHECK(has(*compile(dialect, invalid), DiagnosticCode::InvalidQueryShape));
  for (const auto *sql : {
           "SELECT JSON_VALUE('{}','$[last - 2 to last]')",
           "SELECT JSON_VALUE('{}','$' '.*')",
           "SELECT JSON_VALUE('{}','$.商品')",
           "SELECT JSON_VALUE('{}','$.x' DEFAULT x'31' ON EMPTY)",
           "SELECT JSON_VALUE('{}','$.x' DEFAULT DATE '2026-12-02' ON EMPTY)",
           "SELECT JSON_VALUE('{}','$' RETURNING UNSIGNED DEFAULT 18446744073709551615 ON EMPTY)"}) {
    const auto compilation = compile(dialect, sql);
    success(*compilation);
    const auto emitted = generateSql(compilation->model, dialect);
    CHECK(emitted.ok());
    success(*compile(dialect, emitted.sql));
  }
  options.mySqlVersion = parseMySqlVersion("8.0.20");
  CHECK(has(*compile(dialect, input, options), DiagnosticCode::UnsupportedVersion));
  options.mySqlVersion = parseMySqlVersion("8.0.21");
  CHECK(has(*compile(dialect, "SELECT JSON_VALUE('{}','$' RETURNING YEAR)", options), DiagnosticCode::UnsupportedVersion));
  success(*compile(dialect, "SELECT JSON_VALUE('{}','$')", options));
  success(*compile(Dialect::MariaDB, "SELECT JSON_VALUE('{}',CONCAT('$','.id'))"));
  CHECK(!compile(Dialect::MariaDB, input)->syntaxValid);
}

void postgresJsonOperators() {
  constexpr auto pg = Dialect::PostgreSQL;
  const auto sql = "SELECT '{\"a\":1}'::json -> 'a', '{\"a\":1}'::jsonb#>'{a}', "
                   "'{\"a\":1}'::jsonb ->> 'a', '{\"a\":1}'::jsonb #>> ARRAY['a'], "
                   "'{\"a\":1}'::jsonb ? 'a', '{\"a\":1}'::jsonb ?| ARRAY['a','b'], "
                   "'{\"a\":1}'::jsonb ?& ARRAY['a'], '[1]'::jsonb @> '[1]', '[1]'::jsonb <@ '[1,2]', "
                   "'{}'::jsonb @? '$.a', '{}'::jsonb @@ '$.a == 1', '{}'::jsonb #- ARRAY['a'];";
  const auto parsed = compile(pg, sql);
  success(*parsed);
  const auto type = [&](std::size_t index) -> const SqlType & {
    return parsed->model.types.get(projection(*parsed, index).sqlType);
  };
  CHECK(postgresNativeType(type(0), "json"));
  CHECK(postgresNativeType(type(1), "jsonb"));
  CHECK(type(2).flavor == "TEXT" && type(3).nullability == Nullability::Nullable);
  for (std::size_t i = 4; i < 11; ++i) CHECK(type(i).family == TypeFamily::Boolean);
  CHECK(type(10).nullability == Nullability::Nullable);
  CHECK(postgresNativeType(type(11), "jsonb"));
  for (const auto &token : parsed->tokens) CHECK(token.kind != TokenKind::Parameter);

  const auto formatted = formatSql(pg, sql, {});
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatSql(pg, formatted.sql, {}).sql == formatted.sql);
  success(*compile(pg, formatted.sql));
  const auto sameDialect = convertSql(pg, pg, sql);
  CHECK(sameDialect.ok());
  success(*compile(pg, sameDialect.sql));
  CHECK(!convertSql(pg, Dialect::MySQL, "SELECT payload -> 'id' FROM events").ok());
  CHECK(!generateSql(parsed->model, Dialect::SQLite).ok());

  const auto chain = compile(pg, "SELECT '{}'::jsonb || '{}'::jsonb -> 'a' ->> -1");
  success(*chain);
  const auto &root = projection(*chain);
  const auto &expressions = chain->model.front().expressions;
  CHECK(root.value == "->>" && expressions.at(root.operands.front()).value == "->");
  CHECK(expressions.at(expressions.at(root.operands.front()).operands.front()).value == "CONCAT");
  const auto rightNested = compile(pg, "SELECT '{}'::jsonb || ('{}'::jsonb -> 'a')");
  success(*rightNested);
  GenerationOptions compact;
  compact.compactExpressions = true;
  const auto generated = generateSql(rightNested->model, pg, compact);
  CHECK(generated.ok());
  const auto roundTrip = compile(pg, generated.sql);
  success(*roundTrip);
  CHECK(projection(*roundTrip).value == "CONCAT");

  const auto overloaded = compile(pg,
      "SELECT ARRAY[1] @> ARRAY[1], numrange(1,2) @> 1::numeric, to_tsvector('a') @@ to_tsquery('a')");
  success(*overloaded);
  CHECK(overloaded->model.types.get(projection(*overloaded).sqlType).family == TypeFamily::Boolean);
  LanguageOptions old;
  old.postgresMajor = 11;
  success(*compile(pg, "SELECT to_tsvector('a') @@ to_tsquery('a')", old));
  CHECK(has(*compile(pg, "SELECT '{}'::jsonb @? '$'", old), DiagnosticCode::UnsupportedVersion));
  CHECK(has(*compile(pg, "SELECT '{}'::jsonb @@ '$.a == 1'", old), DiagnosticCode::UnsupportedVersion));
  success(*compile(pg, "SELECT '{}'::jsonb -> 1::smallint, '{}'::jsonb ?| ARRAY['a'::varchar]"));
  for (const auto *bad : {"SELECT '{}'::jsonb -> 1::bigint", "SELECT '{}'::json ? 'a'",
                          "SELECT '{}'::jsonb ? 1", "SELECT '{}'::jsonb #- ARRAY[1]",
                          "SELECT '{}'::jsonb @> '{}'::text", "SELECT '{}'::jsonb @? '$'::text"})
    CHECK(has(*compile(pg, bad), DiagnosticCode::InvalidQueryShape));

  const auto binds = compile(pg, "SELECT '{}'::jsonb -> $1, '{}'::jsonb ?| $2, '{}'::jsonb @? $3, '{}'::jsonb @> $4");
  success(*binds);
  const auto argument = [&](std::size_t index) -> const SqlType & {
    const auto &parameter = binds->model.front().expressions.at(projection(*binds, index).operands.back());
    CHECK(parameter.kind == ExprKind::Parameter);
    return binds->model.types.get(parameter.sqlType);
  };
  CHECK(argument(0).flavor == "TEXT");
  CHECK(argument(1).flavor == "TEXT" && argument(1).arrayDimensions == 1);
  CHECK(postgresNativeType(argument(2), "jsonpath") && postgresNativeType(argument(3), "jsonb"));
}

void postgresJsonTableSources() {
  constexpr auto pg = Dialect::PostgreSQL;
  LanguageOptions options;
  options.postgresMajor = 17;
  options.describeQueryOutput = true;
  const auto input = "SELECT jt.* FROM (VALUES ('{\"x\":[2],\"label\":\"ok\"}', 1)) d(doc, n) "
                     "LEFT JOIN LATERAL JSON_TABLE(d.doc, '$' AS root PASSING d.n AS threshold "
                     "COLUMNS(NESTED PATH '$.x[*]' COLUMNS(child FOR ORDINALITY, item integer PATH '$'), "
                     "parent FOR ORDINALITY, label text, yes integer EXISTS PATH '$.label' FALSE ON ERROR)) jt "
                     "ON jt.label IS NOT NULL";
  auto old = options;
  old.postgresMajor = 16;
  CHECK(has(*compile(pg, input, old), DiagnosticCode::UnsupportedVersion));
  const auto c = compile(pg, input, options);
  success(*c);
  const auto &q = c->model.front();
  const auto &table = q.tables.at(1);
  CHECK(table.postgresJsonTable && table.postgresJsonTable->columns.size() == 4);
  CHECK(table.postgresJsonTable->argumentTables == std::vector<std::size_t>{0});
  CHECK(q.expressions.at(table.postgresJsonTable->document).binding.has_value());
  CHECK(q.expressions.at(table.postgresJsonTable->passing.front().value).binding.has_value());
  CHECK(table.definition && table.definition->columns.size() == 5);
  CHECK(table.definition->columns[0].name == "parent" && table.definition->columns[0].sqlType->bits == 32);
  CHECK(table.definition->columns[3].name == "child" && table.definition->columns[3].sqlType->nullability == Nullability::Nullable);
  CHECK(dumpAST(*c).find("\"postgresJsonTable\"") != std::string::npos);
  CHECK(dumpModel(*c).find("\"pathName\":\"root\"") != std::string::npos);
  const auto emitted = generateSql(c->model, pg);
  CHECK(emitted.ok());
  success(*compile(pg, emitted.sql, options));
  CHECK(!generateSql(c->model, Dialect::MySQL).ok());
}

void postgresSqlJsonQuery() {
  constexpr auto pg = Dialect::PostgreSQL;
  LanguageOptions version;
  version.postgresMajor = 16;
  CHECK(has(*compile(pg, "SELECT JSON_EXISTS('{}', '$.n')", version), DiagnosticCode::UnsupportedVersion));
  version.postgresMajor = 17;
  const auto c = compile(pg,
      "SELECT JSON_QUERY(v.doc FORMAT JSON, v.path PASSING v.n AS n, 4 AS \"Other\" "
      "RETURNING text FORMAT JSON WITHOUT WRAPPER OMIT QUOTES ON SCALAR STRING "
      "DEFAULT '[1]' ON EMPTY DEFAULT '[2]' ON ERROR) "
      "FROM (VALUES ('{}', '$.n', 1)) v(doc, path, n)", version);
  success(*c);
  const auto &call = projection(*c);
  CHECK(call.postgresJson);
  CHECK(call.postgresJson->function == PostgresJsonFunction::Query);
  CHECK(call.postgresJson->quotes == PostgresJsonQuotes::Omit);
  CHECK(call.postgresJson->passing.size() == 2);
  CHECK(call.postgresJson->passing[0].name == "n");
  CHECK(call.postgresJson->passing[1].name == "Other");
  CHECK(call.operands.size() == 6 && call.argumentCount() == 2);
  CHECK(call.type == ValueType::String);
  CHECK(dumpAST(*c).find("\"postgresJson\":{\"function\":\"JSON_QUERY\"") != std::string::npos);
  CHECK(dumpModel(*c).find("\"passing\":[{\"name\":\"n\"") != std::string::npos);
  const auto generated = generateSql(c->model, pg);
  CHECK(generated.ok());
  success(*compile(pg, generated.sql, version));
  CHECK(!generateSql(c->model, Dialect::MySQL).ok());
  const auto testType = [&](const std::string &sql) {
    const auto typed = compile(pg, sql, version);
    success(*typed);
    return typed->model.types.get(projection(*typed).sqlType);
  };
  CHECK(testType("SELECT JSON_EXISTS('{}', '$')").family == TypeFamily::Boolean);
  CHECK(testType("SELECT JSON_VALUE('{}', '$')").family == TypeFamily::String);
  CHECK(testType("SELECT JSON_QUERY('{}', '$')").opaqueName == std::vector<std::string>{"jsonb"});
  CHECK(testType("SELECT JSON_VALUE('{}', '$' RETURNING decimal(8,2))").precision == 8);
  CHECK(testType("SELECT JSON_VALUE('{}', '$' RETURNING integer[])").arrayDimensions == 1);
  const auto missing = compile(pg, "SELECT JSON_EXISTS('{}', '$' PASSING v.missing AS n) "
                                   "FROM (VALUES (1)) v(n)");
  CHECK(has(*missing, DiagnosticCode::UnknownColumn));
}

void postgresJsonPredicates() {
  constexpr auto pg = Dialect::PostgreSQL;
  LanguageOptions version;
  version.postgresMajor = 16;
  const auto c = compile(pg, "SELECT '{\"x\":1,\"x\":2}' IS NOT JSON OBJECT WITH UNIQUE KEYS", version);
  success(*c);
  const auto &predicate = projection(*c);
  CHECK(predicate.kind == ExprKind::PostgresJsonPredicate && predicate.postgresJsonPredicate);
  CHECK(predicate.postgresJsonPredicate->kind == PostgresJsonPredicateKind::Object);
  CHECK(predicate.postgresJsonPredicate->keys == PostgresJsonKeys::WithUnique);
  CHECK(predicate.postgresJsonPredicate->negated);
  CHECK(dumpAST(*c).find("\"postgresJsonPredicate\":{\"kind\":\"OBJECT\"") != std::string::npos);
  CHECK(dumpModel(*c).find("\"keys\":\"withUnique\"") != std::string::npos);
  CHECK(c->model.types.get(predicate.sqlType).family == TypeFamily::Boolean);
  const auto nullable = compile(pg, "SELECT NULL IS NOT JSON", version);
  success(*nullable);
  CHECK(nullable->model.types.get(projection(*nullable).sqlType).nullability == Nullability::Nullable);
  const auto generated = generateSql(c->model, pg);
  CHECK(generated.ok());
  success(*compile(pg, generated.sql, version));
  CHECK(!generateSql(c->model, Dialect::Oracle).ok());
  version.postgresMajor = 15;
  CHECK(has(*compile(pg, "SELECT '[]' IS JSON ARRAY", version), DiagnosticCode::UnsupportedVersion));
}

void mySqlValuesRowAndRecursiveLimit() {
  constexpr auto mysql = Dialect::MySQL;
  const std::string insert = "INSERT INTO events VALUES ROW(1, DEFAULT), ROW(2, 'done')";
  const auto rows = compile(mysql, insert);
  success(*rows);
  CHECK(rows->model.front().insertSource == InsertSource::Values);
  CHECK(rows->model.front().rows.size() == 2);
  const auto normalized = generateSql(rows->model, mysql);
  CHECK(normalized.ok());
  success(*compile(mysql, normalized.sql));
  const auto query = compile(mysql, "INSERT INTO events VALUES ROW(1, 'x') LIMIT 1");
  success(*query);
  CHECK(query->model.front().insertSource == InsertSource::Query);

  const std::string recursive = "WITH RECURSIVE r(n) AS "
      "(SELECT 1 UNION ALL SELECT n + 1 FROM r LIMIT 3 OFFSET 1) SELECT n FROM r";
  for (const auto dialect : {mysql, Dialect::TiDB}) {
    const auto compiled = compile(dialect, recursive);
    success(*compiled);
    const auto &body = compiled->model.at(compiled->model.front().ctes.front().query - 1);
    CHECK(body.setOperation && body.setOperation->recursive && body.limit && body.offset);
    const auto emitted = generateSql(compiled->model, dialect);
    CHECK(emitted.ok());
    success(*compile(dialect, emitted.sql));
    CHECK(!generateSql(compiled->model, Dialect::PostgreSQL).ok());
  }
  LanguageOptions old;
  old.mySqlVersion = MySqlVersion{8, 0, 18};
  CHECK(has(*compile(mysql, insert, old), DiagnosticCode::UnsupportedVersion));
  CHECK(has(*compile(mysql, recursive, old), DiagnosticCode::UnsupportedVersion));
  const auto locked = compile(mysql, "(SELECT id FROM jobs) UNION ALL (SELECT id FROM claims) "
      "LIMIT 1 FOR UPDATE OF claims");
  success(*locked);
  const auto &set = locked->model.front();
  CHECK(set.setOperation && set.rowLocks.empty() && set.limit);
  CHECK(locked->model.at(set.setOperation->left - 1).rowLocks.empty());
  CHECK(locked->model.at(set.setOperation->right - 1).rowLocks.size() == 1);
  const auto lockedSql = generateSql(locked->model, mysql);
  CHECK(lockedSql.ok());
  success(*compile(mysql, lockedSql.sql));

}

void mySqlLiteralsAndJsonPaths() {
  constexpr auto my = Dialect::MySQL;
  for (const auto dialect : {my, Dialect::MariaDB, Dialect::TiDB}) {
    const auto bits = compile(dialect, "SELECT b'101', 0xF, X''");
    success(*bits);
    const auto &bitType = bits->model.types.get(projection(*bits).sqlType);
    CHECK(bitType.family == TypeFamily::VarBinary && bitType.length == 1);
    CHECK(bitType.characterSet == std::vector<std::string>{"binary"});
    const auto tagged = compile(dialect, "SELECT _utf8mb4 'a' 'b', _latin1 0x41, N'xyz'");
    success(*tagged);
    CHECK(projection(*tagged).value == (dialect == Dialect::TiDB ? "a" : "ab"));
    CHECK(projection(*tagged).mySqlLiteralIntroducer == "_utf8mb4");
    CHECK(tagged->model.types.get(projection(*tagged).sqlType).characterSet == std::vector<std::string>{"utf8mb4"});
    CHECK(dumpModel(*tagged).find("\"mySqlLiteralIntroducer\":\"_latin1\"") != std::string::npos);
    CHECK(!generateSql(tagged->model, Dialect::PostgreSQL).ok());
    auto formatted = formatSql(dialect, "select N'xyz', _binary'x', x'4a';");
    CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("N'xyz'") != std::string::npos);
    CHECK(generateSql(tagged->model, dialect).ok());
  }
  for (const auto dialect : {my, Dialect::TiDB}) {
    const auto c = compile(dialect, "SELECT d.payload->'$.a' AS j, d.payload->>'$.n' AS s "
                                    "FROM (SELECT '{\"a\":1}' AS payload) d");
    success(*c);
    CHECK(projection(*c).kind == ExprKind::Binary && projection(*c).value == "->");
    CHECK(c->model.types.get(projection(*c).sqlType).opaqueName == std::vector<std::string>{"json"});
    CHECK(!generateSql(c->model, Dialect::PostgreSQL).ok());
    const auto generated = generateSql(c->model, dialect);
    CHECK(generated.ok());
    success(*compile(dialect, generated.sql));
    CHECK(has(*compile(dialect, "SELECT j->'$.a' FROM (SELECT 1 AS j) d"), DiagnosticCode::InvalidQueryShape));
    CHECK(has(*compile(dialect, "SELECT j->>'$.' FROM (SELECT '{}' AS j) d"), DiagnosticCode::InvalidQueryShape));
    CHECK(!compile(dialect, "SELECT '{}'->'$.a'")->syntaxValid);
    CHECK(!compile(dialect, "SELECT (j)->'$.a' FROM (SELECT '{}' AS j) d")->syntaxValid);
  }
  LanguageOptions old;
  old.mySqlVersion = parseMySqlVersion("5.7.8");
  CHECK(has(*compile(my, "SELECT j->'$.a' FROM (SELECT '{}' AS j) d", old), DiagnosticCode::UnsupportedVersion));
  old.mySqlVersion = parseMySqlVersion("5.7.12");
  success(*compile(my, "SELECT j->'$.a' FROM (SELECT '{}' AS j) d", old));
  CHECK(has(*compile(my, "SELECT j->>'$.a' FROM (SELECT '{}' AS j) d", old), DiagnosticCode::UnsupportedVersion));
  CHECK(!compile(Dialect::MariaDB, "SELECT j->'$.a' FROM (SELECT '{}' AS j) d")->syntaxValid);
}

void mysqlJsonMembership() {
  constexpr auto mysql = Dialect::MySQL, tidb = Dialect::TiDB;
  CHECK(parseMySqlVersion("8.0.16-commercial")->patch == 16);
  CHECK(!parseMySqlVersion("8.0")->patch);
  CHECK(!parseMySqlVersion("8..3") && !parseMySqlVersion("8.0.11.2"));
  LanguageOptions oldMysql;
  oldMysql.mySqlVersion = parseMySqlVersion("8.0.16");
  CHECK(has(*compile(mysql, "SELECT 1 MEMBER OF ('[1]')", oldMysql), DiagnosticCode::UnsupportedVersion));
  oldMysql.mySqlVersion = parseMySqlVersion("8.0.17");
  success(*compile(mysql, "SELECT 1 MEMBER OF ('[1]')", oldMysql));
  for (const auto dialect : {mysql, tidb}) {
    for (const auto *sql : {
           "SELECT 2 = 1 MEMBER OF (JSON_ARRAY(1));",
           "SELECT NOT 1 MEMBER OF ('[1]') AND 1;",
           "SELECT (1 MEMBER OF ('[1]')) + 1;",
           "SELECT 1+1 MEMBER OF (JSON_ARRAY(2));",
           "SELECT 1 MEMBER OF ((SELECT JSON_ARRAY(1)));",
           "SELECT JSON_ARRAY(1,2) MEMBER OF (JSON_ARRAY(JSON_ARRAY(1,2)));",
           "SELECT 1 MEMBER OF ('[1]') IS TRUE;"}) {
      const auto parsed = compile(dialect, sql);
      success(*parsed);
      const auto generated = generateSql(parsed->model, dialect);
      CHECK(generated.ok());
      success(*compile(dialect, generated.sql));
      const auto formatted = formatSql(dialect, sql);
      CHECK(formatted.ok() && formatted.syntaxSupported);
      success(*compile(dialect, formatted.sql));
      CHECK(formatSql(dialect, formatted.sql).sql == formatted.sql);
    }
    for (const auto *sql : {
           "SELECT 1 MEMBER OF (1 + 2)",
           "SELECT 1 MEMBER OF ('[1]') + 1",
           "SELECT 1 MEMBER OF ('[1]') IN (1)",
           "SELECT 1 MEMBER OF (SELECT JSON_ARRAY(1))",
           "SELECT 1 NOT MEMBER OF ('[1]')"})
      CHECK(!compile(dialect, sql)->syntaxValid);
    for (const auto *sql : {"SELECT 1 MEMBER OF (2)", "SELECT 1 MEMBER OF ((1,2))"})
      CHECK(has(*compile(dialect, sql), DiagnosticCode::InvalidQueryShape));
  }
  success(*compile(mysql, "SELECT 1 MEMBER ('[1]'), 1 MEMBER OF (NULL)"));
  CHECK(!compile(tidb, "SELECT 1 MEMBER ('[1]')")->syntaxValid);
  CHECK(has(*compile(tidb, "SELECT 1 MEMBER OF (NULL)"), DiagnosticCode::InvalidQueryShape));
  CHECK(!compile(Dialect::MariaDB, "SELECT 1 MEMBER OF ('[1]')")->syntaxValid);
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "app", "events", {{"id", ValueType::Integer}}});
  const auto withCatalog = compile(mysql, "SELECT id MEMBER OF (JSON_ARRAY(id)) FROM events",
                                   {}, &catalog, {"app", "app", mysql});
  success(*withCatalog);
  const auto &document = withCatalog->model.front().expressions.at(projection(*withCatalog).operands.back());
  CHECK(withCatalog->model.types.get(document.sqlType).opaqueName == std::vector<std::string>{"json"});
  const auto model = compile(mysql, "SELECT 2 = 1 MEMBER OF ('[1]')");
  success(*model);
  const auto &statement = model->model.front();
  const auto &comparison = projection(*model);
  const auto &predicate = statement.expressions.at(comparison.operands.back());
  CHECK(comparison.value == "=" && predicate.value == "MEMBER OF");
  CHECK(model->model.types.get(predicate.sqlType).family == TypeFamily::Boolean);
  CHECK(!generateSql(model->model, tidb).ok());
  CHECK(!generateSql(model->model, Dialect::PostgreSQL).ok());
}

void mysqlLockingReads() {
  const auto dialect = Dialect::MySQL;
  auto c = compile(dialect,
      "select o.id from orders o join items i on i.id=o.id "
      "order by o.id limit 1 for update of o skip locked for share of i nowait;");
  success(*c);
  const auto &locks = c->model.front().rowLocks;
  CHECK(locks.size() == 2);
  CHECK(locks[0].strength == RowLockStrength::Update);
  CHECK(locks[0].wait == RowLockWait::SkipLocked);
  CHECK(locks[0].targets.front().front() == "o");
  CHECK(locks[1].strength == RowLockStrength::Share);
  CHECK(locks[1].wait == RowLockWait::NoWait);
  CHECK(dumpAST(*c).find("\"rowLocks\"") != std::string::npos);
  CHECK(dumpModel(*c).find("\"rowLocks\"") != std::string::npos);
  const auto generated = generateSql(c->model, dialect);
  CHECK(generated.ok());
  success(*compile(dialect, generated.sql));
  CHECK(!generateSql(c->model, Dialect::SQLite).ok());
  const auto formatted = formatSql(dialect, c->source.text());
  CHECK(formatted.ok());
  CHECK(formatted.sql.find("FOR UPDATE OF o SKIP LOCKED") != std::string::npos);
  success(*compile(dialect, formatted.sql));

  const auto set = compile(dialect,
      "(SELECT id FROM orders FOR UPDATE) UNION ALL (SELECT id FROM items LOCK IN SHARE MODE);");
  success(*set);
  const auto setSql = generateSql(set->model, dialect);
  CHECK(setSql.ok());
  success(*compile(dialect, setSql.sql));
}
void postgresLockingReads() {
  constexpr auto dialect = Dialect::PostgreSQL;
  const auto parsed = compile(dialect,
      "select i.id from invoice i join customers c on c.id = i.customer_id "
      "order by i.id for no key update of i skip locked for key share of c nowait limit 5;");
  success(*parsed);
  const auto &locks = parsed->model.front().rowLocks;
  CHECK(locks.size() == 2);
  CHECK(locks[0].strength == RowLockStrength::NoKeyUpdate);
  CHECK(locks[0].targets == std::vector<std::vector<std::string>>{{"i"}});
  CHECK(locks[1].strength == RowLockStrength::KeyShare);
  CHECK(locks[1].wait == RowLockWait::NoWait);
  CHECK(dumpAST(*parsed).find("NO KEY UPDATE") != std::string::npos);
  CHECK(dumpModel(*parsed).find("KEY SHARE") != std::string::npos);
  const auto generated = generateSql(parsed->model, dialect);
  CHECK(generated.ok());
  CHECK(generated.sql.find("FOR NO KEY UPDATE") != std::string::npos);
  const auto roundTrip = compile(dialect, generated.sql);
  success(*roundTrip);
  CHECK(roundTrip->model.front().rowLocks.size() == locks.size());
  CHECK(!generateSql(parsed->model, Dialect::MySQL).ok());
  const auto formatted = formatSql(dialect, parsed->source.text());
  CHECK(formatted.ok());
  CHECK(formatted.sql.find("\nFOR NO KEY UPDATE OF i SKIP LOCKED") != std::string::npos);
  success(*compile(dialect, formatted.sql));
}
void oraclePaginationExpressions() {
  constexpr auto dialect = Dialect::Oracle;
  const auto input = "WITH bounds AS (SELECT 25 AS n FROM DUAL) "
      "SELECT 1 FROM DUAL ORDER BY 1 OFFSET ABS(-1) ROWS "
      "FETCH NEXT (SELECT n FROM bounds) PERCENT ROWS WITH TIES;";
  const auto parsed = compile(dialect, input);
  success(*parsed);
  const auto &root = parsed->model.at(parsed->model.roots.front() - 1);
  CHECK(parsed->statements.front().limit.unit == RowLimitUnit::Percent);
  CHECK(root.limitUnit == RowLimitUnit::Percent && root.limitWithTies);
  CHECK(root.expressions.at(root.limit).kind == ExprKind::Subquery);
  CHECK(root.expressions.at(root.offset).kind == ExprKind::Call);
  CHECK(dumpAST(*parsed).find(R"("unit":"percent")") != std::string::npos);
  CHECK(dumpModel(*parsed).find(R"("limitUnit":"percent")") != std::string::npos);
  const auto generated = generateSql(parsed->model, dialect);
  CHECK(generated.ok());
  CHECK(generated.sql.find("PERCENT ROWS WITH TIES") != std::string::npos);
  const auto replayed = compile(dialect, generated.sql);
  success(*replayed);
  CHECK(replayed->model.at(replayed->model.roots.front() - 1).limitUnit == RowLimitUnit::Percent);
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(dialect, input);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compile(dialect, formatted.sql));
  CHECK(formatSql(dialect, formatted.sql).sql == formatted.sql);
  const auto set = compile(dialect, "SELECT 1 FROM DUAL UNION ALL SELECT 2 FROM DUAL FETCH FIRST 25 PERCENT ROWS ONLY");
  success(*set);
  CHECK(set->model.at(set->model.roots.front() - 1).limitUnit == RowLimitUnit::Percent);
  LanguageOptions eleven;
  eleven.oracleMajor = 11;
  CHECK(has(*compile(dialect, input, eleven), DiagnosticCode::UnsupportedVersion));
  LanguageOptions nineteen;
  nineteen.oracleMajor = 19;
  CHECK(has(*compile(dialect, "SELECT 1 FROM DUAL FETCH FIRST (1=1) ROWS ONLY", nineteen),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(dialect, "SELECT 1 FROM DUAL FETCH FIRST DATE '2026-01-01' ROWS ONLY"),
            DiagnosticCode::InvalidQueryShape));
}

void oracleLockingReads() {
  constexpr auto dialect = Dialect::Oracle;
  const auto parsed = compile(dialect, "select j.id from jobs j for update of j.owner_id wait 0;");
  success(*parsed);
  const auto &lock = parsed->model.front().rowLocks.at(0);
  CHECK(lock.waitSeconds == "0");
  CHECK(lock.targets.size() == 1 && lock.targets.front().front() == "J");
  CHECK(dumpAST(*parsed).find("\"waitSeconds\":\"0\"") != std::string::npos);
  const auto generated = generateSql(parsed->model, dialect);
  CHECK(generated.ok());
  CHECK(generated.sql.find("WAIT 0") != std::string::npos);
  const auto roundTrip = compile(dialect, generated.sql);
  success(*roundTrip);
  CHECK(roundTrip->model.front().rowLocks.at(0).targets == lock.targets);
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(dialect, parsed->source.text());
  CHECK(formatted.ok());
  CHECK(formatted.sql.find("\nFOR UPDATE OF j.owner_id WAIT 0") != std::string::npos);
  success(*compile(dialect, formatted.sql));
  const std::string explicitWait = "select j.id from jobs j for update of j.owner_id wait 3 milliseconds;";
  LanguageOptions current;
  current.oracleMajor = 23;
  current.oracleReleaseUpdate = 26;
  const auto timed = compile(dialect, explicitWait, current);
  success(*timed);
  const auto &duration = timed->model.front().rowLocks.front().explicitWait;
  CHECK(duration && duration->interval == "3" && duration->unit == RowLockWaitUnit::Milliseconds);
  CHECK(dumpAST(*timed).find(R"("waitUnit":"MILLISECONDS")") != std::string::npos);
  CHECK(dumpModel(*timed).find(R"("waitInterval":"3")") != std::string::npos);
  const auto timedSql = generateSql(timed->model, dialect);
  CHECK(timedSql.ok() && timedSql.sql.find("WAIT 3 MILLISECONDS") != std::string::npos);
  success(*compile(dialect, timedSql.sql, current));
  CHECK(!generateSql(timed->model, Dialect::PostgreSQL).ok());
  const auto styled = formatSql(dialect, explicitWait);
  CHECK(styled.ok() && styled.syntaxSupported && styled.sql.find("WAIT 3 MILLISECONDS") != std::string::npos);
  CHECK(formatSql(dialect, styled.sql).sql == styled.sql);

  const std::string indefinite = "SELECT id FROM jobs FOR UPDATE WAIT FOREVER;";
  const auto forever = compile(dialect, indefinite, current);
  success(*forever);
  CHECK(forever->model.front().rowLocks.front().wait == RowLockWait::Forever);
  const auto foreverSql = generateSql(forever->model, dialect);
  CHECK(foreverSql.ok() && foreverSql.sql.find("WAIT FOREVER") != std::string::npos);
  auto previous = current;
  previous.oracleReleaseUpdate = 9;
  CHECK(has(*compile(dialect, explicitWait, previous), DiagnosticCode::UnsupportedVersion));
  CHECK(has(*compile(dialect, indefinite, previous), DiagnosticCode::UnsupportedVersion));
  success(*compile(dialect, parsed->source.text(), previous));
}
void mysqlCompatibleLockingReads() {
  const std::vector<std::pair<Dialect, std::string>> cases{
      {Dialect::MariaDB, "SELECT id FROM jobs UNION SELECT id FROM old_jobs LOCK IN SHARE MODE WAIT 1.9;"},
      {Dialect::TiDB, "SELECT id FROM jobs FOR UPDATE OF jobs WAIT 10;"},
      {Dialect::OceanBase, "SELECT id FROM jobs FOR UPDATE WAIT 0.125;"}};
  for (const auto &[dialect, sql] : cases) {
    const auto parsed = compile(dialect, sql);
    success(*parsed);
    const auto &locks = parsed->model.queries.at(parsed->model.roots.front() - 1).rowLocks;
    CHECK(locks.size() == 1 && locks.front().waitSeconds);
    const auto generated = generateSql(parsed->model, dialect);
    CHECK(generated.ok());
    CHECK(generated.sql.find("WAIT " + *locks.front().waitSeconds) != std::string::npos);
    success(*compile(dialect, generated.sql));
    CHECK(!generateSql(parsed->model, Dialect::MySQL).ok());
    const auto formatted = formatSql(dialect, sql);
    CHECK(formatted.ok());
    success(*compile(dialect, formatted.sql));
  }
}
void postgresDistinctOn() {
  constexpr auto dialect = Dialect::PostgreSQL;
  const auto c = compile(dialect,
      "select distinct on (account_id, 2) id, status as current_status "
      "from jobs order by current_status, account_id, updated_at desc;");
  success(*c);
  const auto &q = c->model.front();
  CHECK(q.distinct && q.distinctOn.size() == 2);
  CHECK(q.expressions.at(q.distinctOn.at(1)).outputColumn == std::size_t{1});
  CHECK(dumpAST(*c).find("\"distinctOn\":[") != std::string::npos);
  CHECK(dumpModel(*c).find("\"distinctOn\":[") != std::string::npos);
  const auto generated = generateSql(c->model, dialect);
  CHECK(generated.ok() && generated.sql.find("DISTINCT ON (") != std::string::npos);
  success(*compile(dialect, generated.sql));
  CHECK(!generateSql(c->model, Dialect::Oracle).ok());
  const auto formatted = formatSql(dialect, c->source.text());
  CHECK(formatted.ok() && formatted.sql.find("DISTINCT ON (") != std::string::npos);
  success(*compile(dialect, formatted.sql));
}
void oracleHierarchyQueries() {
  constexpr auto dialect = Dialect::Oracle;
  const auto parsed = compile(dialect,
      "select level, connect_by_root id, connect_by_iscycle, prior id, sys_connect_by_path(label, '/') "
      "from nodes connect by nocycle prior id = parent_id start with id = 1 order siblings by id;");
  success(*parsed);
  const auto &q = parsed->model.front();
  CHECK(q.hierarchy && q.hierarchy->startWith && q.hierarchy->connectBy && q.hierarchy->noCycle);
  CHECK(q.hierarchy->connectByRange.begin < q.hierarchy->startWithRange.begin);
  const auto &level = q.expressions.at(q.projections.at(0).expression);
  CHECK(level.kind == ExprKind::HierarchyValue);
  CHECK(parsed->model.types.get(level.sqlType).family == TypeFamily::Decimal);
  const auto &parent = q.expressions.at(q.projections.at(3).expression);
  CHECK(parsed->model.types.get(parent.sqlType).nullability == Nullability::Nullable);
  CHECK(dumpAST(*parsed).find("\"hierarchy\":{") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"orderSiblings\":true") != std::string::npos);
  const auto generated = generateSql(parsed->model, dialect);
  CHECK(generated.ok());
  CHECK(generated.sql.find("CONNECT BY NOCYCLE") < generated.sql.find("START WITH"));
  success(*compile(dialect, generated.sql));
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(dialect, parsed->source.text());
  CHECK(formatted.ok() && formatted.sql.find("\nORDER SIBLINGS BY") != std::string::npos);
  success(*compile(dialect, formatted.sql));
}
void postgresIdentityOverridesAndInference() {
  constexpr auto dialect = Dialect::PostgreSQL;
  const auto parsed = compile(dialect,
      "insert into t (id, email) overriding user value values (99,'a') "
      "on conflict ((t.email) collate pg_catalog.\"C\" pg_catalog.text_ops (scale = -1, mode = 'fast')) "
      "do nothing returning id;");
  success(*parsed);
  const auto &query = parsed->model.front();
  CHECK(query.identityOverride == IdentityOverride::User);
  const auto &target = query.conflicts.at(0).targets.at(0);
  CHECK(target.parenthesized && target.collation == (std::vector<std::string>{"pg_catalog", "C"}));
  CHECK(target.operatorClass == (std::vector<std::string>{"pg_catalog", "text_ops"}));
  CHECK(target.operatorClassOptions.at(0).argument.value == "-1");
  CHECK(target.operatorClassOptions.at(1).argument.kind == TokenKind::String);
  CHECK(dumpAST(*parsed).find("\"identityOverride\":\"user\"") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"operatorClassOptions\":[") != std::string::npos);
  const auto generated = generateSql(parsed->model, dialect);
  CHECK(generated.ok() && generated.sql.find("OVERRIDING USER VALUE") != std::string::npos);
  success(*compile(dialect, generated.sql));
  CHECK(!generateSql(parsed->model, Dialect::MySQL).ok());
  const auto formatted = formatSql(dialect, parsed->source.text());
  CHECK(formatted.ok());
  success(*compile(dialect, formatted.sql));
}
void mysqlPartitionLayouts() {
  constexpr auto dialect = Dialect::MySQL;
  const auto parsed = compile(dialect,
      "create table deliveries (account_id int, region varchar(8)) partition by list columns(account_id,region) "
      "(partition central values in ((1,'east'),(2,null)) comment='central list',partition other values in ((3,'west')));");
  success(*parsed);
  const auto &partition = *parsed->model.front().ddl->partition;
  CHECK(partition.method == PartitionMethod::List && partition.columnList);
  CHECK(partition.columns == (std::vector<std::string>{"account_id", "region"}));
  CHECK(partition.definitions[0].values.size() == 2);
  CHECK(partition.definitions[0].comment == std::optional<std::string>{"central list"});
  CHECK(dumpAST(*parsed).find("\"method\":\"list\"") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"columnList\":true") != std::string::npos);
  const auto generated = generateSql(parsed->model, dialect);
  CHECK(generated.ok());
  success(*compile(dialect, generated.sql));
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(dialect, parsed->source.text());
  CHECK(formatted.ok() && formatted.sql.find("\nPARTITION BY LIST COLUMNS (") != std::string::npos);
  success(*compile(dialect, formatted.sql));

  const auto composite = compile(dialect,
      "create table sales (id int, purchased date) partition by range (year(purchased)) "
      "subpartition by hash (to_days(purchased)) subpartitions 2 "
      "(partition p0 values less than (2025) (subpartition early, subpartition late), "
      "partition p1 values less than maxvalue (subpartition current_a, subpartition current_b));");
  success(*composite);
  const auto &layout = *composite->model.front().ddl->partition;
  CHECK(layout.subpartition && layout.subpartition->keyExpression && layout.subpartition->count == 2);
  CHECK(layout.definitions.back().subpartitions.front().name == "current_a");
  CHECK(dumpAST(*composite).find("\"subpartition\":{") != std::string::npos);
  CHECK(dumpModel(*composite).find("\"subpartitions\":[") != std::string::npos);
  const auto regenerated = generateSql(composite->model, dialect);
  CHECK(regenerated.ok());
  success(*compile(dialect, regenerated.sql));
  const auto compositeFormatted = formatSql(dialect, composite->source.text());
  CHECK(compositeFormatted.ok() && compositeFormatted.sql.find("\nSUBPARTITION BY HASH (") != std::string::npos);
  success(*compile(dialect, compositeFormatted.sql));

  const auto partitionedDml = compile(dialect,
      "ALTER TABLE log EXCHANGE PARTITION history WITH TABLE archive WITHOUT VALIDATION; "
      "UPDATE log PARTITION(history) AS history_row SET kind=0 WHERE history_row.id=1; "
      "SELECT * FROM log PARTITION (current, history);");
  success(*partitionedDml);
  const auto &exchange = *partitionedDml->model.front().ddl->partitionOperation;
  CHECK(exchange.kind == PartitionOperationKind::Exchange && exchange.validation == false);
  CHECK(exchange.exchangeTable == std::vector<std::string>{"archive"});
  const auto &update = partitionedDml->model.queries[partitionedDml->model.roots[1] - 1];
  CHECK(update.target && update.target->partitionSelection == std::vector<std::string>{"history"});
  const auto emitted = generateSql(partitionedDml->model, dialect);
  CHECK(emitted.ok());
  success(*compile(dialect, emitted.sql));
  CHECK(!generateSql(partitionedDml->model, Dialect::PostgreSQL).ok());
  const auto dmlFormatted = formatSql(dialect, partitionedDml->source.text());
  CHECK(dmlFormatted.ok() && dmlFormatted.sql.find("PARTITION (history)") != std::string::npos);
  success(*compile(dialect, dmlFormatted.sql));

  const auto scalarBounds = compile(dialect,
      "CREATE TABLE partition_bounds (id int) PARTITION BY LIST(id) "
      "(PARTITION p VALUES IN (-1, +2, -2 * 3 + 4, 9 DIV 2 + 3, 2 * (1 + 3)));");
  success(*scalarBounds);
  const auto emittedBounds = generateSql(scalarBounds->model, dialect);
  CHECK(emittedBounds.ok());
  success(*compile(dialect, emittedBounds.sql));
}
void postgresReturningRows() {
  constexpr auto dialect = Dialect::PostgreSQL;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "public", "items", {{"id", ValueType::Integer, {}, true},
      {"label", ValueType::String, {}, true}, {"old", ValueType::String}}});
  const NameResolutionContext names{"app", "public", dialect};
  const auto parsed = compile(dialect,
      "insert into items(id,label) values (1,'one') returning with (new as current_row, old as previous_row) "
      "previous_row.id, current_row.id, row_to_json(previous_row.*), previous_row, old;",
      {}, &catalog, names);
  success(*parsed);
  const auto &q = parsed->model.front();
  CHECK(q.postgresReturning && q.postgresReturning->aliases.size() == 2);
  CHECK(q.postgresReturning->aliases[0].version == DmlRowVersion::New);
  const auto &before = q.expressions.at(q.returning.at(0).expression);
  const auto &after = q.expressions.at(q.returning.at(1).expression);
  CHECK(before.binding && q.tables.at(before.binding->table).rowVersion == DmlRowVersion::Old);
  CHECK(after.binding && q.tables.at(after.binding->table).rowVersion == DmlRowVersion::New);
  CHECK(parsed->model.types.get(before.sqlType).nullability == Nullability::Nullable);
  CHECK(parsed->model.types.get(after.sqlType).nullability == Nullability::NotNull);
  CHECK(q.expressions.at(q.returning.at(3).expression).rowBinding);
  CHECK(!q.expressions.at(q.returning.at(4).expression).rowBinding);
  CHECK(dumpAST(*parsed).find("\"postgresReturning\":{") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"rowVersion\":\"old\"") != std::string::npos);
  const auto generated = generateSql(parsed->model, dialect);
  CHECK(generated.ok() && generated.sql.find("RETURNING WITH (NEW AS") != std::string::npos);
  success(*compile(dialect, generated.sql, {}, &catalog, names));
  CHECK(!generateSql(parsed->model, Dialect::SQLServer).ok());
  const auto formatted = formatSql(dialect, parsed->source.text());
  CHECK(formatted.ok() && formatted.sql.find("WITH (NEW AS") != std::string::npos);
  success(*compile(dialect, formatted.sql, {}, &catalog, names));

  LanguageOptions older;
  older.postgresMajor = 17;
  CHECK(has(*compile(dialect, parsed->source.text(), older), DiagnosticCode::UnsupportedVersion));
  const std::string nativeMerge =
      "MERGE INTO items i USING staged s ON i.id=s.id WHEN NOT MATCHED BY SOURCE THEN DELETE RETURNING MERGE_ACTION();";
  success(*compile(dialect, nativeMerge, older));
  const auto oldOutput = compile(dialect, "UPDATE items SET label='x' RETURNING id;", older, &catalog, names);
  success(*oldOutput);
  CHECK(std::none_of(oldOutput->model.front().tables.begin(), oldOutput->model.front().tables.end(),
      [](const auto &table) { return table.rowVersion.has_value(); }));
  older.postgresMajor = 16;
  CHECK(has(*compile(dialect, nativeMerge, older), DiagnosticCode::UnsupportedVersion));
  success(*compile(dialect, "MERGE INTO items i USING staged s ON i.id=s.id WHEN MATCHED THEN DELETE;", older));
  older.postgresMajor = 14;
  CHECK(has(*compile(dialect, "MERGE INTO items i USING staged s ON i.id=s.id WHEN MATCHED THEN DELETE;", older),
            DiagnosticCode::UnsupportedVersion));
}
void sqliteJsonRowSources() {
  constexpr auto dialect = Dialect::SQLite;
  LanguageOptions options;
  options.describeQueryOutput = true;
  const std::string query =
      "WITH data AS (SELECT '[1,2]' AS payload) "
      "SELECT j.*, j.json, J.ROOT FROM json_tree(d.payload, '$') AS j, data AS d;";
  const auto checked = compile(dialect, query, options);
  success(*checked);
  const auto &root = checked->model.queries.at(checked->model.roots.front() - 1);
  CHECK(root.tables.front().sqliteJsonWalk->kind == SqliteJsonWalkKind::Tree);
  CHECK(checked->queryOutput && checked->queryOutput->columns.size() == 10);
  CHECK(checked->queryOutput->columns[0].name == "key" && checked->queryOutput->columns[7].name == "path");
  CHECK(checked->queryOutput->columns[8].name == "json");
  CHECK(root.tables.front().definition->columns[4].sqlType->bits == 64);
  CHECK(root.tables.front().definition->columns[8].hidden);
  const auto argument = root.tables.front().sqliteJsonWalk->arguments.front();
  CHECK(root.expressions.at(argument).binding->table == 1);
  const auto generated = generateSql(checked->model, dialect);
  CHECK(generated.ok());
  success(*compile(dialect, generated.sql, options));
  CHECK(!generateSql(checked->model, Dialect::PostgreSQL).ok());

  const auto assertArity = [&](const std::string &sql, std::size_t size) {
    const auto c = compile(dialect, sql, options);
    success(*c);
    CHECK(c->queryOutput && c->queryOutput->columns.size() == size);
  };
  const std::string data = "WITH d AS (SELECT '[1,2]' AS json) ";
  assertArity(data + "SELECT * FROM d NATURAL JOIN json_each(d.json) AS j;", 9);
  assertArity(data + "SELECT * FROM d JOIN json_each('[1,2]') AS j USING (json);", 9);
  assertArity(data + "SELECT * FROM json_each('[1,2]') AS j JOIN d USING (json);", 8);
  assertArity("WITH json_each AS (SELECT 1 AS k) SELECT * FROM JSON_EACH;", 1);
  assertArity("SELECT rowid, j._rowid_, j.oid FROM json_each('[1]') AS j;", 3);
  assertArity("SELECT rowid FROM json_each('[1]') AS j, (SELECT 99 AS rowid) AS other;", 1);
  CHECK(has(*compile(dialect, "SELECT rowid FROM json_each('[1]') j, json_each('[2]') k;"),
            DiagnosticCode::AmbiguousColumn));
  CHECK(has(*compile(dialect, "SELECT * FROM json_each('[1]') j JOIN (SELECT 1 AS rowid) k USING (rowid);"),
            DiagnosticCode::UnknownColumn));
  CHECK(has(*compile(dialect, data + "SELECT json FROM d, json_each(d.json) j;"),
            DiagnosticCode::AmbiguousColumn));
  CHECK(has(*compile(dialect, "SELECT * FROM json_tree('[1]', 'wrong');"), DiagnosticCode::InvalidQueryShape));
  success(*compile(dialect, "SELECT * FROM json_tree(NULL, 'wrong');"));
  success(*compile(dialect, "SELECT * FROM json_tree(X'5b315d');"));
  CHECK(!compile(dialect, "SELECT * FROM json_tree(X'1');")->syntaxValid);
  options.sqliteVersionNumber = 3050002;
  CHECK(has(*compile(dialect, "SELECT * FROM jsonb_each('[]');", options), DiagnosticCode::UnsupportedVersion));
  options.sqliteVersionNumber = 3054001;
  success(*compile(dialect, "SELECT * FROM jsonb_each('[]');", options));
  options.sqliteBinaryJsonWalk = false;
  CHECK(has(*compile(dialect, "SELECT * FROM jsonb_each('[]');", options), DiagnosticCode::UnsupportedVersion));
  success(*compile(dialect, "SELECT * FROM json_each('[]');", options));
}

void sqliteNativeJoinPrecedence() {
  constexpr auto dialect = Dialect::SQLite;
  MemoryCatalog catalog;
  catalog.tables.push_back({"db", "main", "a", {{"aa", ValueType::String}, {"id", ValueType::Integer}}});
  catalog.tables.push_back({"db", "main", "b", {{"bb", ValueType::String}, {"id", ValueType::Integer}}});
  catalog.tables.push_back({"db", "main", "c", {{"cc", ValueType::String}, {"id", ValueType::Integer}}});
  const NameResolutionContext names{"db", "main", dialect};
  const auto mixed = compile(dialect, "SELECT a.aa,b.bb,c.cc FROM a,b FULL JOIN c ON a.id=c.id;", {}, &catalog, names);
  success(*mixed);
  const auto &q = mixed->model.front();
  const auto &full = q.relations.at(q.from - 1);
  CHECK(full.join == JoinKind::Full && q.relations.at(full.left - 1).comma);
  const auto generated = generateSql(mixed->model, dialect);
  CHECK(generated.ok());
  success(*compile(dialect, generated.sql, {}, &catalog, names));

  const auto cross = compile(dialect, "SELECT a.aa,b.bb FROM a CROSS JOIN b ON a.id=b.id;", {}, &catalog, names);
  success(*cross);
  const auto &crossQuery = cross->model.front();
  CHECK(crossQuery.relations.at(crossQuery.from - 1).fixedOrder);
  CHECK(generateSql(cross->model, dialect).ok());
  CHECK(!generateSql(cross->model, Dialect::PostgreSQL).ok());

  const auto right = compile(dialect, "WITH joined AS (SELECT * FROM a RIGHT JOIN b USING(id)) SELECT id FROM joined;", {}, &catalog, names);
  success(*right);
  const auto &root = right->model.queries.at(right->model.roots.front() - 1);
  const auto &cols = root.ctes.front().definition->columns;
  CHECK(cols.size() == 3 && cols[0].name == "aa" && cols[1].name == "id" && cols[2].name == "bb");
  const auto direct = compile(dialect, "SELECT id FROM a RIGHT JOIN b USING(id);", {}, &catalog, names);
  success(*direct);
  const auto &id = projection(*direct);
  CHECK(id.binding && id.binding->table == 1);
}
void sqliteUpsertArms() {
  constexpr auto dialect = Dialect::SQLite;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "main", "contact", {{"id", ValueType::Integer},
      {"email", ValueType::String}, {"name", ValueType::String}}});
  const NameResolutionContext names{"app", "main", dialect};
  const auto parsed = compile(dialect,
      "insert into contact values(1, 'a', 'A') on conflict(id asc) do update set name=excluded.name "
      "on conflict(email collate nocase desc) do nothing on conflict do update set name=excluded.name returning id;",
      {}, &catalog, names);
  success(*parsed);
  const auto &q = parsed->model.front();
  CHECK(q.conflicts.size() == 3 && q.conflicts.back().targets.empty());
  CHECK(q.conflicts[0].targets[0].sort == ConflictSort::Ascending);
  CHECK(q.conflicts[1].targets[0].sort == ConflictSort::Descending);
  CHECK(q.conflicts[1].targets[0].collation == std::vector<std::string>{"nocase"});
  CHECK(q.conflicts[0].incomingTable && q.conflicts[0].incomingTable == q.conflicts[2].incomingTable);
  CHECK(!q.conflicts[1].incomingTable);
  for (const auto *arm : {&q.conflicts[0], &q.conflicts[2]}) {
    const auto &ref = q.expressions.at(arm->assignments.at(0).value);
    CHECK(ref.binding && ref.binding->table == arm->incomingTable);
  }
  CHECK(dumpAST(*parsed).find("\"conflicts\":[") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"targetModifiers\":[") != std::string::npos);
  const auto generated = generateSql(parsed->model, dialect);
  CHECK(generated.ok());
  const auto roundTrip = compile(dialect, generated.sql, {}, &catalog, names);
  success(*roundTrip);
  CHECK(roundTrip->model.front().conflicts.size() == 3);
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(dialect, parsed->source.text());
  CHECK(formatted.ok() && formatted.sql.find("\nON CONFLICT") != std::string::npos);
  success(*compile(dialect, formatted.sql, {}, &catalog, names));
}
void sqlServerTableFunctions() {
  constexpr auto dialect = Dialect::SQLServer;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "dbo", "docs", {{"payload", ValueType::String}}});
  const NameResolutionContext names{"app", "dbo", dialect};
  const auto parsed = compile(dialect,
      "select j.id,j.subdoc from docs d outer apply openjson(d.payload) "
      "with (id int N'$.id', subdoc nvarchar(max) '$.details' as json) j;", {}, &catalog, names);
  success(*parsed);
  const auto &query = parsed->model.front();
  const auto &source = query.tables.at(1);
  CHECK(source.sqlServerFunction->kind == SqlServerRowFunction::OpenJson);
  CHECK(source.sqlServerFunction->columns.at(1).asJson);
  CHECK(source.sqlServerFunction->argumentTables == std::vector<std::size_t>{0});
  const auto &binding = query.expressions.at(source.sqlServerFunction->arguments.front()).binding;
  CHECK(binding && binding->table == 0);
  CHECK(query.relations.at(query.from - 1).join == JoinKind::Left);
  const auto &idType = parsed->model.types.get(projection(*parsed).sqlType);
  CHECK(idType.bits == 32);
  CHECK(idType.nullability == Nullability::Nullable);
  CHECK(dumpAST(*parsed).find("\"tableFunction\":{\"kind\":\"OPENJSON\"") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"asJson\":true") != std::string::npos);
  const auto generated = generateSql(parsed->model, dialect);
  CHECK(generated.ok());
  CHECK(generated.sql.find("OUTER APPLY OPENJSON") != std::string::npos);
  CHECK(generated.sql.find("N'$.id'") != std::string::npos);
  success(*compile(dialect, generated.sql, {}, &catalog, names));
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(dialect, parsed->source.text());
  CHECK(formatted.ok());
  success(*compile(dialect, formatted.sql, {}, &catalog, names));

  const auto defaults = compile(dialect,
      "SELECT j.[key], j.value, j.type FROM OPENJSON(N'{\"a\":null}') j;");
  success(*defaults);
  const auto &key = defaults->model.types.get(projection(*defaults).sqlType);
  const auto &value = defaults->model.types.get(projection(*defaults, 1).sqlType);
  CHECK(key.family == TypeFamily::VarCharacter && key.length == 4000 && key.nationalCharacter == true);
  CHECK(value.family == TypeFamily::VarCharacter && value.flavor == "max" && value.nationalCharacter == true);
  CHECK(defaults->model.types.get(projection(*defaults, 2).sqlType).bits == 32);
  const auto split = compile(dialect,
      "SELECT s.value, s.ordinal FROM STRING_SPLIT(CAST('a,b' AS varchar(12)), N',', 1) s;");
  success(*split);
  const auto &part = split->model.types.get(projection(*split).sqlType);
  CHECK(part.family == TypeFamily::VarCharacter && part.nationalCharacter == true && part.length == 12);
  CHECK(split->model.types.get(projection(*split, 1).sqlType).bits == 64);
}
void sqlServerSerializedOutput() {
  constexpr auto dialect = Dialect::SQLServer;
  const std::string input =
      "select (select 1 as id, N'active' as [row.status] for json path, root(N'任务'), include_null_values) as payload, "
      "(select 1 as id for xml path(''), type, elements xsinil) as xml_payload;";
  const auto parsed = compile(dialect, input);
  success(*parsed);
  const auto &q = parsed->model.front();
  const auto &document = q.expressions.at(q.projections.at(0).expression);
  const auto &json = parsed->model.queries.at(document.query - 1).sqlServerOutput;
  CHECK(json && json->mode == SqlServerOutputMode::JsonPath && json->root && json->includeNullValues);
  const auto &jsonType = parsed->model.types.get(document.sqlType);
  CHECK(jsonType.family == TypeFamily::VarCharacter && jsonType.nationalCharacter == true && jsonType.flavor == "max");
  const auto &xml = q.expressions.at(q.projections.at(1).expression);
  CHECK(parsed->model.types.get(xml.sqlType).opaqueName == std::vector<std::string>{"xml"});
  CHECK(dumpAST(*parsed).find("\"mode\":\"JSON PATH\"") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"typedXml\":true") != std::string::npos);
  const auto generated = generateSql(parsed->model, dialect);
  CHECK(generated.ok() && generated.sql.find("ROOT(N'任务')") != std::string::npos);
  CHECK(generated.sql.find("FOR XML PATH('')") != std::string::npos);
  success(*compile(dialect, generated.sql));
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(dialect, input);
  CHECK(formatted.ok() && formatted.sql.find("FOR JSON PATH") != std::string::npos);
  success(*compile(dialect, formatted.sql));
}
void mysql() {
  auto c =
      compile(Dialect::MySQL, "SELECT `x`, \"a\", 'b\\n' FROM `t` LIMIT 4, 10");
  success(*c);
  CHECK(projection(*c).name[0] == "x");
  CHECK(projection(*c, 1).kind == ExprKind::String);
  CHECK(projection(*c, 2).value == "b\n");
  const auto &m = c->model[0];
  CHECK(m.expressions[m.limit].value == "10");
  CHECK(m.expressions[m.offset].value == "4");
  auto logical = compile(Dialect::MySQL, "SELECT a || b && c FROM t");
  success(*logical);
  CHECK(projection(*logical).value == "OR");
  LanguageOptions options;
  options.mysqlAnsiQuotes = true;
  options.mysqlPipesAsConcat = true;
  options.mysqlNoBackslashEscapes = true;
  auto modes =
      compile(Dialect::MySQL, "SELECT \"x\" || 'b\\n' FROM t", options);
  success(*modes);
  CHECK(projection(*modes).value == "CONCAT");
  CHECK(modes->model[0].expressions[2].value == "b\\n");
  auto unaryConcat = compile(Dialect::MySQL, "SELECT -a || b FROM t", options);
  success(*unaryConcat);
  CHECK(projection(*unaryConcat).value == "CONCAT");
  auto between = compile(Dialect::MySQL, "SELECT a BETWEEN 1 AND b=3 FROM t");
  success(*between);
  CHECK(projection(*between).value == "=");
  CHECK(between->model[0].expressions[projection(*between).operands[0]].kind ==
        ExprKind::Between);
  auto nullSafe = compile(Dialect::MySQL, "SELECT a <=> ? FROM t");
  success(*nullSafe);
  CHECK(projection(*nullSafe).value == "NULL_SAFE_EQUAL");
  CHECK(
      !compile(Dialect::MySQL, "SELECT * FROM a FULL JOIN b ON a.x=b.x")->ok());
  success(*compile(Dialect::MySQL, "SELECT 2--1"));
  success(*compile(Dialect::MySQL, "SELECT 1 # trailing comment"));
}
void postgres() {
  auto c = compile(
      Dialect::PostgreSQL,
      "SELECT MiXeD, \"MiXeD\", $tag$a'b$tag$, E'a\\n', x::numeric(10,2) FROM "
      "Public.Items WHERE x ILIKE $1 LIMIT ALL OFFSET 2");
  success(*c);
  CHECK(projection(*c).name[0] == "mixed");
  CHECK(projection(*c, 1).name[0] == "MiXeD");
  CHECK(projection(*c, 2).value == "a'b");
  CHECK(projection(*c, 3).value == "a\n");
  CHECK(projection(*c, 4).kind == ExprKind::Cast);
  CHECK(c->model[0].limit == 0);
  CHECK(c->model[0].offset != 0);
  CHECK(c->model[0].tables[0].name[0] == "public");
  success(
      *compile(Dialect::PostgreSQL, "SELECT 1 /* outer /* nested */ done */"));
  CHECK(!compile(Dialect::PostgreSQL, "SELECT `x`")->ok());
  CHECK(!compile(Dialect::PostgreSQL, "SELECT $0")->ok());
  const auto escaped = compile(Dialect::PostgreSQL,
      R"(SELECT E'\141\x62\u4E2D\U0001F642\uD83D\uDE00', E'\xC3\xA9', E'\x\8';)");
  success(*escaped);
  CHECK(projection(*escaped).value == "ab中🙂😀");
  CHECK(projection(*escaped, 1).value == "é");
  CHECK(projection(*escaped, 2).value == "x8");
  const auto continued = compile(Dialect::PostgreSQL,
      "SELECT E'a' -- continuation\n '\\n'\r 'b', 'x'\n '\\n';");
  success(*continued);
  CHECK(projection(*continued).value == "a\nb");
  CHECK(projection(*continued, 1).value == "x\\n");
  for (const auto *bad : {
         R"(SELECT E'\uD83D';)", R"(SELECT E'\U00110000';)", R"(SELECT E'\xFF';)",
         R"(SELECT E'\0';)", R"(SELECT 'one' 'two';)", "SELECT 'one' /* split */\n 'two';"})
    CHECK(!compile(Dialect::PostgreSQL, bad)->ok());
  auto concat = compile(Dialect::PostgreSQL, "SELECT a||b+c FROM t");
  success(*concat);
  CHECK(projection(*concat).value == "CONCAT");
  CHECK(concat->model[0].expressions[projection(*concat).operands[1]].value ==
        "+");
  auto between =
      compile(Dialect::PostgreSQL, "SELECT a BETWEEN 1 AND b=3 FROM t");
  success(*between);
  CHECK(projection(*between).value == "=");
}
void oracle() {
  auto c =
      compile(Dialect::Oracle,
              "SELECT mixed, \"mixed\", q'[it's ok]', :name FROM app.items i "
              "ORDER BY i.id NULLS LAST OFFSET 2 ROWS FETCH NEXT 5 ROWS ONLY");
  success(*c);
  CHECK(projection(*c).name[0] == "MIXED");
  CHECK(projection(*c, 1).name[0] == "mixed");
  CHECK(projection(*c, 2).value == "it's ok");
  CHECK(projection(*c, 3).kind == ExprKind::Parameter);
  CHECK(c->model[0].expressions[c->model[0].limit].value == "5");
  CHECK(!compile(Dialect::Oracle, "SELECT x FROM t AS a")->ok());
  CHECK(!compile(Dialect::Oracle, "SELECT x FROM t LIMIT 2")->ok());
  CHECK(!compile(Dialect::Oracle, "SELECT 1")->ok());
  success(
      *compile(Dialect::Oracle, "SELECT x AS a FROM t FETCH FIRST ROW ONLY"));
}
void sqlserver() {
  auto c = compile(Dialect::SQLServer,
                   "SELECT TOP (10) [a]]b], N'你好', @id FROM [dbo].[items]");
  success(*c);
  CHECK(projection(*c).name[0] == "a]b");
  CHECK(projection(*c, 1).value == "你好");
  CHECK(c->model[0].expressions[c->model[0].limit].value == "10");
  success(*compile(
      Dialect::SQLServer,
      "SELECT id FROM t ORDER BY id OFFSET 2 ROWS FETCH NEXT 3 ROWS ONLY"));
  CHECK(!compile(Dialect::SQLServer, "SELECT id FROM t OFFSET 2 ROWS")->ok());
  CHECK(!compile(Dialect::SQLServer, "SELECT TOP 10 PERCENT id FROM t")->ok());
  CHECK(!compile(Dialect::SQLServer,
                 "SELECT TOP 10 id FROM t ORDER BY id OFFSET 2 ROWS")
             ->ok());
  CHECK(!compile(Dialect::SQLServer, "SELECT TOP @n id FROM t")->ok());
  CHECK(
      !compile(Dialect::SQLServer,
               "SELECT id FROM t ORDER BY id OFFSET 0 ROWS FETCH NEXT ROW ONLY")
           ->ok());
  success(*compile(Dialect::SQLServer, "SELECT TOP (@n) id FROM t"));
}
void sqlite() {
  auto c =
      compile(Dialect::SQLite,
              "SELECT [name], ?1, :p, @p, $p FROM main.items LIMIT 3 OFFSET 4");
  success(*c);
  CHECK(projection(*c, 1).value == "?1");
  CHECK(projection(*c, 4).value == "$p");
  auto concat = compile(Dialect::SQLite, "SELECT 'a'||'b'+'c'");
  success(*concat);
  CHECK(projection(*concat).value == "+");
  auto unary = compile(Dialect::SQLite, "SELECT -a||b FROM t");
  success(*unary);
  CHECK(projection(*unary).value == "CONCAT");
  CHECK(!compile(Dialect::SQLite, "SELECT [a]]b] FROM t")->ok());
}
void scopes() {
  MemoryCatalog cat;
  cat.tables = {{"demo",
                 "public",
                 "items",
                 {{"id", ValueType::Integer}, {"title", ValueType::String}}},
                {"demo", "public", "other", {{"id", ValueType::Integer}}}};
  auto c = compile(Dialect::PostgreSQL,
                   "SELECT i.id, i.title AS label FROM items i LEFT JOIN other "
                   "o ON i.id=o.id "
                   "WHERE o.id IS NOT NULL ORDER BY label",
                   {}, &cat, {"demo", "public"});
  success(*c);
  CHECK(c->model[0].catalogChecked);
  CHECK(projection(*c).binding.has_value());
  CHECK(projection(*c).binding->table == 0);
  CHECK(projection(*c, 1).type == ValueType::String);
  CHECK(c->model[0].tables[1].join == JoinKind::Left);
  auto ambiguous = compile(Dialect::PostgreSQL,
                           "SELECT id FROM items i JOIN other o ON i.id=o.id",
                           {}, &cat, {"demo", "public"});
  CHECK(has(*ambiguous, DiagnosticCode::AmbiguousColumn));
  CHECK(has(*compile(Dialect::PostgreSQL, "SELECT missing FROM items", {}, &cat,
                     {"demo", "public"}),
            DiagnosticCode::UnknownColumn));
  CHECK(has(*compile(Dialect::PostgreSQL, "SELECT id FROM absent", {}, &cat,
                     {"demo", "public"}),
            DiagnosticCode::UnknownTable));
  CHECK(has(*compile(Dialect::PostgreSQL,
                     "SELECT 1 FROM items i JOIN other i ON 1=1"),
            DiagnosticCode::DuplicateAlias));
  CHECK(has(*compile(Dialect::PostgreSQL, "SELECT items.id FROM items i"),
            DiagnosticCode::UnknownColumn));
  CHECK(has(*compile(Dialect::PostgreSQL,
                     "SELECT i.id FROM items i JOIN other o ON "
                     "z.id=o.id JOIN items z ON z.id=i.id"),
            DiagnosticCode::UnknownColumn));
  auto unchecked =
      compile(Dialect::PostgreSQL, "SELECT missing FROM unknown_table");
  success(*unchecked);
  CHECK(!projection(*unchecked).binding);
  CHECK(!unchecked->model[0].catalogChecked);
  MemoryCatalog mysqlCat;
  mysqlCat.tables = {{"shop", "", "items", {{"id", ValueType::Integer}}}};
  success(*compile(Dialect::MySQL, "SELECT id FROM shop.items", {}, &mysqlCat));
  MemoryCatalog starCat;
  starCat.tables = {{"", "", "items", {{"*", ValueType::Integer}}}};
  auto literalStar = compile(Dialect::PostgreSQL,
                             "SELECT \"*\", items.* FROM items", {}, &starCat);
  success(*literalStar);
  CHECK(projection(*literalStar).kind == ExprKind::Name);
  CHECK(projection(*literalStar).binding.has_value());
  CHECK(projection(*literalStar, 1).kind == ExprKind::Star);
  CHECK(has(*compile(Dialect::PostgreSQL, "SELECT invalid.* FROM items"),
            DiagnosticCode::UnknownColumn));
}
void sourceAndRecovery() {
  auto c = compile(Dialect::PostgreSQL,
                   "-- first\r\nSELECT '中文' /* keep */;\rSELECT 2");
  success(*c);
  CHECK(c->source.position(10).line == 2);
  CHECK(c->source.position(10).byteColumn == 1);
  CHECK(c->statements.size() == 2);
  CHECK(c->tokens[0].kind == TokenKind::Comment);
  auto token = c->tokens[2];
  CHECK(c->source.slice(token.range) == "'中文'");
  auto bad =
      compile(Dialect::MySQL, "SELECT ; SELECT 2; CREATE TABLE ; SELECT 3;");
  CHECK(!bad->syntaxValid);
  CHECK(bad->statements.size() == 2);
  CHECK(bad->model.empty());
  CHECK(bad->diagnostics.size() == 2);
  CHECK(!compile(Dialect::MySQL, "SELECT 1 /*!80000 + 2 */")->ok());
  CHECK(!compile(Dialect::Oracle, "SELECT /*+ INDEX(t) */ 1 FROM t")->ok());
  CHECK(!compile(Dialect::MySQL, "SELECT 'unterminated")->ok());
  CHECK(has(
      *compile(Dialect::PostgreSQL, std::string("SELECT '") + char(0xff) + "'"),
      DiagnosticCode::InvalidEncoding));
  CHECK(has(*compile(Dialect::MySQL, std::string("SELECT 1\0;", 10)),
            DiagnosticCode::InvalidEncoding));
  CHECK(!compile(Dialect::PostgreSQL,"SELECT x OVER() FROM t")->ok());
  success(*compile(Dialect::PostgreSQL,"SELECT * FROM (SELECT 1)"));
  for (const auto dialect : {Dialect::MySQL, Dialect::MariaDB, Dialect::PostgreSQL, Dialect::SQLite}) {
    const std::string source = "WITH RECURSIVE seq(n) AS (SELECT 1 UNION ALL "
                               "SELECT n + 1 FROM seq WHERE n < 6) SELECT n FROM seq;";
    auto compiled = compile(dialect, source);
    success(*compiled);
    const auto &root = compiled->model.front();
    CHECK(root.recursiveWith && root.ctes.size() == 1);
    const auto &cte = compiled->model.at(root.ctes.front().query - 1);
    CHECK(cte.setOperation && cte.setOperation->recursive && cte.setOperation->all);
    const auto &member = compiled->model.at(cte.setOperation->right - 1);
    CHECK(member.tables.size() == 1 && member.tables.front().workingTableOf == cte.id);
    CHECK(member.tables.front().query == cte.setOperation->left);
    CHECK(compiled->model.types.get(projection(*compiled).sqlType).family == TypeFamily::Integer);
    const auto emitted = generateSql(compiled->model, dialect);
    CHECK(emitted.ok() && emitted.sql.find("WITH RECURSIVE") != std::string::npos);
    success(*compile(dialect, emitted.sql));
  }
  auto nonrecursive = compile(Dialect::PostgreSQL, "WITH RECURSIVE t(n) AS (SELECT 1) SELECT n FROM t;");
  success(*nonrecursive);
  CHECK(nonrecursive->model.front().recursiveWith);
  CHECK(!nonrecursive->model.at(nonrecursive->model.front().ctes.front().query - 1).setOperation);
  for (auto sql : {
           "WITH RECURSIVE t(n) AS (SELECT n FROM t UNION ALL SELECT 1) SELECT n FROM t;",
           "WITH RECURSIVE t(n) AS (SELECT 1 UNION ALL SELECT n FROM (SELECT n FROM t) x) SELECT n FROM t;",
           "WITH RECURSIVE t(n) AS (SELECT 1 UNION ALL SELECT a.n FROM t a JOIN t b ON a.n=b.n) SELECT n FROM t;",
           "WITH RECURSIVE t(n) AS (SELECT 1 UNION ALL SELECT SUM(n) FROM t) SELECT n FROM t;"}) {
    auto rejected = compile(Dialect::PostgreSQL, sql);
    CHECK(rejected->syntaxValid && has(*rejected, DiagnosticCode::UnsupportedSyntax));
  }
  auto wrongArity = compile(Dialect::PostgreSQL,
      "WITH RECURSIVE t(n) AS (SELECT 1 UNION ALL SELECT n, n FROM t) SELECT n FROM t;");
  CHECK(wrongArity->syntaxValid && has(*wrongArity, DiagnosticCode::InvalidQueryShape));
  for (auto sql : {"SELECT * + 1 FROM t", "SELECT * AS x FROM t",
                   "SELECT x FROM t WHERE *", "SELECT x FROM t ORDER BY *",
                   "SELECT COUNT(*, 1) FROM t"})
    CHECK(!compile(Dialect::PostgreSQL, sql)->ok());
  success(*compile(Dialect::PostgreSQL,
                   "SELECT COUNT(*), CAST(price AS numeric(10,2)) FROM items "
                   "WHERE id NOT IN (1,2) "
                   "GROUP BY price HAVING COUNT(*) > 1 ORDER BY price"));
}
void limits() {
  LanguageOptions options;
  options.limits.sourceBytes = 8;
  CHECK(has(*compile(Dialect::MySQL, "SELECT 10", options),
            DiagnosticCode::ResourceLimit));
  options = {};
  options.limits.tokens = 2;
  CHECK(has(*compile(Dialect::MySQL, "SELECT 1+2", options),
            DiagnosticCode::ResourceLimit));
  options = {};
  options.limits.nodes = 2;
  CHECK(has(*compile(Dialect::MySQL, "SELECT 1+2", options),
            DiagnosticCode::ResourceLimit));
  options = {};
  options.limits.nesting = 4;
  CHECK(has(*compile(Dialect::MySQL, "SELECT (((((1)))))", options),
            DiagnosticCode::ResourceLimit));
  options = {};
  options.limits.statements = 1;
  CHECK(has(*compile(Dialect::MySQL, "SELECT 1; SELECT 2", options),
            DiagnosticCode::ResourceLimit));
  options = {};
  options.limits.diagnostics = 1;
  CHECK(compile(Dialect::MySQL, "SELECT ;SELECT ;SELECT ;", options)
            ->diagnostics.size() == 1);
  std::string flat = "SELECT 1";
  for (int i = 0; i < 10000; ++i)
    flat += "+1";
  success(*compile(Dialect::PostgreSQL, flat));
}
void ownershipAndParallelism() {
  ModelSelect retained;
  {
    auto c = compile(
        Dialect::Oracle,
        "SELECT x AS label FROM items OFFSET 2 ROWS FETCH NEXT 3 ROWS ONLY");
    success(*c);
    retained = c->model[0];
  }
  CHECK(retained.tables[0].name[0] == "ITEMS");
  CHECK(retained.projections[0].alias == "LABEL");
  std::vector<std::future<bool>> jobs;
  for (int i = 0; i < 16; ++i)
    jobs.push_back(std::async(std::launch::async, [i] {
      auto c = compile(i % 2 ? Dialect::Oracle : Dialect::PostgreSQL,
                       "SELECT Mixed FROM Items");
      return c->ok() && projection(*c).name[0] == (i % 2 ? "MIXED" : "mixed");
    }));
  for (auto &job : jobs)
    CHECK(job.get());
  auto dump = compile(Dialect::MySQL, "SELECT 'a\\0b', 'x\"y'");
  success(*dump);
  CHECK(dumpAST(*dump).find("\\u0000") != std::string::npos);
  CHECK(dumpModel(*dump).find("\"queries\"") != std::string::npos);
}
void nestedQueriesAndCases() {
  for (auto d :
       {Dialect::MySQL, Dialect::PostgreSQL, Dialect::Oracle, Dialect::SQLite,
        Dialect::SQLServer, Dialect::MariaDB, Dialect::OceanBase, Dialect::TiDB}) {
    auto c = compile(
        d,
        "WITH q AS (SELECT id FROM items) SELECT CASE WHEN q.id > 0 THEN 'yes' "
        "ELSE 'no' END, COUNT(DISTINCT q.id) FROM q GROUP BY q.id");
    success(*c);
    CHECK(c->model.roots.size() == 1);
    CHECK(c->model.size() == 2);
    CHECK(projection(*c).kind == ExprKind::Case);
    CHECK(projection(*c, 1).distinct);
    CHECK(c->model[0].tables[0].query == c->model[0].ctes[0].query);
  }
  auto implicit = compile(
      Dialect::PostgreSQL,
      "SELECT CASE x WHEN 1 THEN 'one' WHEN 2 THEN 'two' END FROM items");
  success(*implicit);
  CHECK(projection(*implicit).value == "simple");
  CHECK(implicit->model[0]
            .expressions[projection(*implicit).operands.back()]
            .kind == ExprKind::Null);
  CHECK(!implicit->ast
             .expression(implicit->statements[0].projections[0].expression)
             .explicitElse);
  CHECK(!compile(Dialect::PostgreSQL, "SELECT CASE WHEN 1 THEN END")->ok());
  CHECK(!compile(Dialect::PostgreSQL, "SELECT COUNT(DISTINCT *) FROM items")
             ->ok());
  auto derived =
      compile(Dialect::PostgreSQL, "SELECT d.id FROM (SELECT 1 AS id) d");
  success(*derived);
  CHECK(projection(*derived).binding.has_value());
  CHECK(projection(*derived).type == ValueType::Integer);
  auto chained = compile(
      Dialect::PostgreSQL,
      "WITH a(n) AS (SELECT 1), b AS (SELECT n FROM a) SELECT b.n FROM b");
  success(*chained);
  CHECK(projection(*chained).binding.has_value());
  CHECK(chained->model.size() == 3);
  CHECK(has(*compile(Dialect::PostgreSQL,
                     "WITH a(x,y) AS (SELECT 1) SELECT x FROM a"),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(Dialect::PostgreSQL,
                     "WITH a AS (SELECT 1), a AS (SELECT 2) SELECT * FROM a"),
            DiagnosticCode::DuplicateAlias));
  CHECK(has(*compile(Dialect::PostgreSQL, "SELECT (SELECT 1,2)"),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(Dialect::PostgreSQL, "SELECT 1 IN (SELECT 1,2)"),
            DiagnosticCode::InvalidQueryShape));
  success(*compile(Dialect::PostgreSQL, "SELECT EXISTS (SELECT 1,2)"));
  auto partialStar = compile(
      Dialect::PostgreSQL, "SELECT q.id FROM (SELECT * FROM unknown_table) q");
  success(*partialStar);
  CHECK(!projection(*partialStar).binding);
}
void correlatedScopeAndOwnership() {
  MemoryCatalog catalog;
  catalog.tables = {
      {"demo",
       "public",
       "items",
       {{"id", ValueType::Integer}, {"title", ValueType::String}}},
      {"demo", "public", "other", {{"id", ValueType::Integer}}}};
  auto c = compile(Dialect::PostgreSQL,
                   "SELECT i.id, (SELECT o.id FROM other o WHERE o.id=i.id) AS "
                   "related FROM items i",
                   {}, &catalog, {"demo", "public"});
  success(*c);
  CHECK(c->model.size() == 2);
  CHECK(c->model.roots[0] == 1);
  const auto child = projection(*c, 1).query;
  CHECK(child != 0);
  const auto &inner = c->model[child - 1];
  CHECK(inner.scope.parent == c->model[0].id);
  bool correlated = false;
  for (const auto &e : inner.expressions)
    if (e.binding && e.binding->scope == 1)
      correlated = true;
  CHECK(correlated);
  auto fallback = compile(Dialect::PostgreSQL,
                          "SELECT (SELECT title FROM other o) FROM items i", {},
                          &catalog, {"demo", "public"});
  success(*fallback);
  const auto &expr =
      fallback->model[1]
          .expressions[fallback->model[1].projections[0].expression];
  CHECK(expr.binding->scope == 1);
  auto shadow = compile(Dialect::PostgreSQL,
                        "SELECT (SELECT x.title FROM other x) FROM items x", {},
                        &catalog, {"demo", "public"});
  CHECK(has(*shadow, DiagnosticCode::UnknownColumn));
  auto illegalLateral =
      compile(Dialect::PostgreSQL,
              "SELECT d.id FROM items i JOIN (SELECT i.id) d ON d.id=i.id", {},
              &catalog, {"demo", "public"});
  CHECK(has(*illegalLateral, DiagnosticCode::UnknownColumn));
  auto forward = compile(Dialect::PostgreSQL,
                         "SELECT i.id FROM items i JOIN other o ON "
                         "EXISTS(SELECT z.id) JOIN items z ON z.id=i.id",
                         {}, &catalog, {"demo", "public"});
  CHECK(has(*forward, DiagnosticCode::UnknownColumn));
  ModelProgram retained = c->model;
  c.reset();
  CHECK(retained.queries[child - 1].scope.parent == 1);
  CHECK(retained.queries[child - 1].tables[0].name.back() == "other");
  std::string many = "WITH ";
  for (int i = 0; i < 180; ++i) {
    if (i)
      many += ",";
    many += "q" + std::to_string(i) + " AS (SELECT 1 AS n)";
  }
  many += " SELECT n FROM q179";
  auto arena = compile(Dialect::PostgreSQL, many);
  success(*arena);
  CHECK(arena->model.size() == 181);
  CHECK(projection(*arena).binding.has_value());
  LanguageOptions options;
  options.limits.nesting = 12;
  std::string deep = "1";
  for (int i = 0; i < 20; ++i)
    deep = "(SELECT " + deep + ")";
  CHECK(has(*compile(Dialect::PostgreSQL, "SELECT " + deep, options),
            DiagnosticCode::ResourceLimit));
  options = {};
  options.shouldStop = [] { return true; };
  auto stopped = compile(Dialect::PostgreSQL, "SELECT 1", options);
  CHECK(has(*stopped, DiagnosticCode::Stopped));
  CHECK(stopped->model.empty());
}
void inferredShapeBudgets() {
  std::string sql = "WITH q0 AS (SELECT 1 AS n)";
  for (int i = 1; i < 30; ++i)
    sql += ",q" + std::to_string(i) + " AS (SELECT p.*,p.* FROM q" +
           std::to_string(i - 1) + " p)";
  sql += " SELECT * FROM q29";
  auto bounded = compile(Dialect::PostgreSQL, sql);
  CHECK(has(*bounded, DiagnosticCode::ResourceLimit));
  CHECK(bounded->model.empty());
  LanguageOptions options;
  options.limits.queries = 2;
  CHECK(has(
      *compile(Dialect::PostgreSQL,
               "WITH a AS(SELECT 1 AS n),b AS(SELECT n FROM a) SELECT n FROM b",
               options),
      DiagnosticCode::ResourceLimit));
  options = {};
  options.limits.columnsPerQuery = 1;
  CHECK(has(*compile(Dialect::PostgreSQL,
                     "SELECT d.a FROM (SELECT 1 AS a,2 AS b) d", options),
            DiagnosticCode::ResourceLimit));
  options = {};
  options.limits.inferredColumns = 0;
  CHECK(has(*compile(Dialect::PostgreSQL,
                     "WITH a AS (SELECT 1 AS n) SELECT n FROM a", options),
            DiagnosticCode::ResourceLimit));
}
void dmlStatementsAndOwnership() {
  for (auto d :
       {Dialect::MySQL, Dialect::PostgreSQL, Dialect::Oracle, Dialect::SQLite,
        Dialect::SQLServer, Dialect::MariaDB, Dialect::OceanBase, Dialect::TiDB}) {
    for (auto sql :
         {"INSERT INTO items(id,title) VALUES(1,'one')",
          "INSERT INTO items(id) SELECT id FROM other WHERE id IN(SELECT id "
          "FROM third)",
          "UPDATE items SET title='new', id=id+1 WHERE EXISTS(SELECT 1 FROM "
          "other WHERE other.id=items.id)",
          "DELETE FROM items WHERE id=(SELECT max(id) FROM other)"}) {
      auto c = compile(d, sql);
      success(*c);
      CHECK(c->model.roots.size() == 1);
      CHECK(c->model[0].target.has_value());
      CHECK(c->model[0].kind != StatementKind::Select);
      CHECK(!dumpAST(*c).empty());
      CHECK(dumpModel(*c).find("target") != std::string::npos);
    }
  }
  auto c = compile(Dialect::PostgreSQL,
                   "WITH q AS(SELECT id FROM other) INSERT INTO items(id) "
                   "SELECT id FROM q RETURNING id");
  success(*c);
  CHECK(c->model[0].kind == StatementKind::Insert);
  CHECK(c->model[0].source != 0);
  CHECK(c->model[0].returning.size() == 1);
  CHECK(c->model[c->model[0].source - 1].tables[0].query != 0);
  auto m = c->model;
  c.reset();
  CHECK(m[0].target->name.back() == "items");
  CHECK(m[m[0].source - 1].tables[0].name.back() == "q");
  auto many =
      compile(Dialect::SQLite, "INSERT INTO items VALUES(1,2),(3,4);UPDATE "
                               "items SET id=2;DELETE FROM items;SELECT 3");
  success(*many);
  CHECK(many->model.roots.size() == 4);
  CHECK(many->model[0].rows.size() == 2);
  CHECK(many->model[1].assignments.size() == 1);
  CHECK(many->model[2].kind == StatementKind::Delete);
}
void dmlDialectExtensions() {
  {
    const auto source=R"(SELECT j.ord,j.val,j.item FROM (SELECT '[{"a":1}]' AS doc) AS src
       LEFT JOIN JSON_TABLE(src.doc, '$[*]' COLUMNS(
         ord FOR ORDINALITY, val INT PATH '$.a' DEFAULT '0' ON EMPTY,
         NESTED PATH '$.items[*]' COLUMNS(item DECIMAL(10,2) PATH '$')
       )) j ON j.val=1;)";
    const auto compiled=compile(Dialect::MySQL,source);
    success(*compiled);
    const auto &query=compiled->model.front();
    CHECK(query.tables.size()==2 && query.tables[1].jsonTable);
    CHECK(query.tables[1].jsonTable->documentTables==std::vector<std::size_t>{0});
    CHECK(query.tables[1].definition->columns.size()==3);
    CHECK(compiled->model.types.get(projection(*compiled).sqlType).unsignedInteger==true);
    CHECK(compiled->model.types.get(projection(*compiled,2).sqlType).precision==10);
    CHECK(query.relations.back().implicitLateral && query.relations.back().condition);
    CHECK(dumpModel(*compiled).find("\"implicitLateral\":true")!=std::string::npos);
    const auto canonical=generateSql(compiled->model,Dialect::MySQL);
    CHECK(canonical.ok() && canonical.sql.find("NESTED PATH")!=std::string::npos);
    success(*compile(Dialect::MySQL,canonical.sql));
    CHECK(has(*compile(Dialect::MySQL,
        R"(SELECT j.val FROM a CROSS JOIN JSON_TABLE(future.doc, '$[*]' COLUMNS(val INT PATH '$')) j
           JOIN b future ON 1=1;)"),DiagnosticCode::UnknownColumn));
    CHECK(has(*compile(Dialect::MySQL,
        R"(SELECT j.x FROM JSON_TABLE('[]', '$[*]' COLUMNS(x INT PATH '$', NESTED PATH '$' COLUMNS(X INT PATH '$'))) j;)"),
        DiagnosticCode::DuplicateAlias));
    CHECK(!compile(Dialect::MySQL,"SELECT * FROM JSON_TABLE('[]','$' COLUMNS(ord FOR ORDINALITY));")->ok());
  }
  const auto control = compile(Dialect::MySQL, "START TRANSACTION WITH CONSISTENT SNAPSHOT, READ ONLY;");
  success(*control);
  CHECK(control->statements.front().kind == StatementKind::Transaction);
  CHECK(control->model.front().transaction && control->model.front().transaction->consistentSnapshot);
  CHECK(control->model.front().transaction->access == TransactionAccess::ReadOnly);
  CHECK(control->model.front().transactionEffect == TransactionEffect::ExplicitControl);
  for (const auto source : {"START TRANSACTION READ ONLY, READ WRITE;",
                            "START TRANSACTION WITH CONSISTENT SNAPSHOT,;",
                            "COMMIT AND RELEASE;", "SAVEPOINT;"})
    CHECK(!compile(Dialect::MySQL,source)->ok());
  CHECK(!compile(Dialect::SQLServer,"RELEASE SAVEPOINT s;")->ok());
  for (auto d : {Dialect::MySQL, Dialect::MariaDB, Dialect::OceanBase}) {
    for (auto sql :
         {"INSERT IGNORE INTO items(id,title) VALUES(1,DEFAULT),(2,'two') ON "
          "DUPLICATE KEY UPDATE title=VALUES(title)",
          "INSERT items SET id=1,title=DEFAULT",
          "UPDATE items i JOIN other o ON i.id=o.id SET i.title=o.title WHERE "
          "o.id>0",
          "UPDATE items SET id=3 ORDER BY id DESC LIMIT 1",
          "DELETE i FROM items i JOIN other o ON i.id=o.id WHERE i.id=1",
          "DELETE FROM items USING items JOIN other ON items.id=other.id",
          "DELETE FROM items ORDER BY id LIMIT 1",
          "INSERT INTO items () VALUES ()",
          "INSERT INTO items () SELECT 3, 'three'",
          "INSERT INTO items (SELECT 4, 'four')",
          "REPLACE INTO items(id,title) VALUES(1,'new')",
          "REPLACE LOW_PRIORITY items SET id=1,title='new'",
          "INSERT INTO items(id) WITH q AS(SELECT id FROM other) SELECT id "
          "FROM q"})
      success(*compile(d, sql));
    const auto replaced=compile(d, "REPLACE INTO items(id) VALUES(1);");
    CHECK(replaced->statements.front().replaceExisting && replaced->model.front().replaceExisting);
    const auto emitted=generateSql(replaced->model, d);
    CHECK(emitted.ok() && emitted.sql.find("REPLACE INTO") == 0);
    CHECK(!compile(d, "REPLACE INTO items(id) VALUES(1) ON DUPLICATE KEY UPDATE title='x';")->ok());
    for (const auto sql : {"SELECT 1 IN (SELECT 1 LIMIT 1);",
                           "SELECT 1 NOT IN (SELECT 1 LIMIT 1);",
                           "SELECT 1 = ANY (SELECT 1 LIMIT 1);",
                           "SELECT 1 = ALL (SELECT 1 LIMIT 1);"}) {
      const auto result = compile(d, sql);
      CHECK(result->syntaxValid && has(*result, DiagnosticCode::InvalidQueryShape));
      CHECK(result->source.slice(result->diagnostics.front().range) == "1");
    }
    success(*compile(d, "SELECT EXISTS(SELECT 1 LIMIT 1),"
                        " 1 IN (SELECT id FROM (SELECT 1 AS id LIMIT 1) t);"));
  }
  success(*compile(Dialect::PostgreSQL, "SELECT 1 IN (SELECT 1 LIMIT 1);"));
  {
    MemoryCatalog catalog;
    catalog.tables = {{"", "", "items", {{"a",ValueType::Integer},{"b",ValueType::Integer},{"c",ValueType::Integer}}}};
    const std::string prefix = "INSERT INTO items(a,b) VALUES(1,2) AS incoming";
    const auto compiled=compile(Dialect::MySQL, prefix +
        "(x,y) ON DUPLICATE KEY UPDATE items.c=incoming.x+items.b;",{},&catalog);
    success(*compiled);
    const auto &model=compiled->model.front();
    const auto &conflict=model.conflicts.at(0);
    CHECK(conflict.incomingTable && conflict.columnAliases.size()==2);
    const auto &incoming=model.tables[*conflict.incomingTable];
    CHECK(incoming.pseudo && incoming.definition && incoming.definition->complete &&
          incoming.definition->columns[0].name=="x");
    const auto &value=model.expressions[conflict.assignments[0].value];
    CHECK(model.expressions[value.operands[0]].binding->table==*conflict.incomingTable);
    CHECK(model.expressions[value.operands[1]].binding->table==*model.targetTable);
    const auto generated=generateSql(compiled->model,Dialect::MySQL);
    CHECK(generated.ok());
    success(*compile(Dialect::MySQL,generated.sql,{},&catalog));
    success(*compile(Dialect::MySQL, "INSERT INTO items SET a=1,b=2 AS incoming(x,y) "
                                    "ON DUPLICATE KEY UPDATE c=x+y;",{},&catalog));
    success(*compile(Dialect::MySQL, "INSERT INTO future_items VALUES(1,2,3) AS r "
                                    "ON DUPLICATE KEY UPDATE c=r.c;"));
    success(*compile(Dialect::MySQL, prefix + "(x,y);",{},&catalog));
    success(*compile(Dialect::MySQL, prefix + "(x,y) ON DUPLICATE KEY UPDATE c=incoming.X;"));
    CHECK(has(*compile(Dialect::MySQL,prefix+" ON DUPLICATE KEY UPDATE c=b;",{},&catalog),
              DiagnosticCode::AmbiguousColumn));
    CHECK(has(*compile(Dialect::MySQL,prefix+" ON DUPLICATE KEY UPDATE c=incoming.c;",{},&catalog),
              DiagnosticCode::UnknownColumn));
    CHECK(has(*compile(Dialect::MySQL,prefix+"(x,X) ON DUPLICATE KEY UPDATE c=1;",{},&catalog),
              DiagnosticCode::DuplicateAlias));
    CHECK(has(*compile(Dialect::MySQL,"INSERT INTO items(a,b) VALUES(1,2) AS items;",{},&catalog),
              DiagnosticCode::DuplicateAlias));
    CHECK(!compile(Dialect::MySQL,prefix+"(x) ON DUPLICATE KEY UPDATE c=x;")->syntaxValid);
    CHECK(!compile(Dialect::MariaDB,prefix+"(x,y) ON DUPLICATE KEY UPDATE c=x;")->ok());
  }
  for (auto sql :
       {"INSERT INTO items AS i(id,title) VALUES(1,DEFAULT),(2,'x') ON "
        "CONFLICT(id) DO UPDATE SET title=excluded.title WHERE i.id>0 "
        "RETURNING id,title",
        "INSERT INTO items DEFAULT VALUES RETURNING *",
        "UPDATE items i SET title=o.title FROM other o WHERE o.id=i.id "
        "RETURNING i.id",
        "DELETE FROM items i USING other o WHERE i.id=o.id RETURNING i.id",
        "UPDATE items SET (id,title)=(SELECT id,title FROM other)",
        "WITH q AS(SELECT id FROM other) DELETE FROM items WHERE id IN(SELECT "
        "id FROM q)"})
    success(*compile(Dialect::PostgreSQL, sql));
  for (auto sql :
       {"INSERT OR IGNORE INTO items VALUES(1,2) RETURNING *",
        "INSERT INTO items(id) VALUES(1) ON CONFLICT DO NOTHING",
        "UPDATE items SET (id,title)=(1,'two') RETURNING id",
        "DELETE FROM items WHERE id IN(SELECT id FROM other) RETURNING *"})
    success(*compile(Dialect::SQLite, sql));
  for (auto sql : {"INSERT INTO items(id) VALUES(1) RETURNING id INTO :v",
                   "UPDATE items i SET (id,title)=(SELECT id,title FROM other) "
                   "WHERE id=1 RETURNING id INTO :v",
                   "DELETE FROM items WHERE id=1 RETURNING id INTO :v"})
    success(*compile(Dialect::Oracle, sql));
  for (auto sql :
       {"INSERT TOP(1) INTO items(id) OUTPUT inserted.id VALUES(1),(2)",
        "INSERT INTO items OUTPUT INSERTED.* DEFAULT VALUES",
        "UPDATE TOP(1) i SET i.title=o.title OUTPUT inserted.id,deleted.title "
        "FROM items i JOIN other o ON i.id=o.id WHERE i.id=1",
        "DELETE TOP(1) i OUTPUT deleted.id FROM items i JOIN other o ON "
        "i.id=o.id WHERE i.id=1",
        "INSERT items DEFAULT VALUES"})
    success(*compile(Dialect::SQLServer, sql));
  for (auto sql : {
        "INSERT INTO items OUTPUT id DEFAULT VALUES",
        "INSERT INTO items OUTPUT * DEFAULT VALUES",
        "INSERT INTO items OUTPUT deleted.* DEFAULT VALUES",
        "DELETE FROM items OUTPUT inserted.id",
        "UPDATE i SET i.title=o.title OUTPUT i.id FROM items i JOIN other o ON i.id=o.id"}) {
    const auto checked=compile(Dialect::SQLServer,sql);
    CHECK(checked->syntaxValid && !checked->ok());
  }
}
void dmlBindingAndErrors() {
  MemoryCatalog cat;
  cat.tables = {{"",
                 "",
                 "items",
                 {{"id", ValueType::Integer}, {"title", ValueType::String}}},
                {"",
                 "",
                 "other",
                 {{"id", ValueType::Integer}, {"title", ValueType::String}}}};
  for (auto sql : {"INSERT INTO items(id,title) VALUES(1,'one') RETURNING id",
                   "INSERT INTO items(id) SELECT id FROM other",
                   "UPDATE items i SET title=(SELECT o.title FROM other o "
                   "WHERE o.id=i.id) WHERE i.id=1",
                   "DELETE FROM items WHERE id IN(SELECT id FROM other)",
                   "INSERT INTO items(id,title) VALUES(1,'x') ON CONFLICT(id) "
                   "DO UPDATE SET title=excluded.title RETURNING id"})
    success(*compile(Dialect::PostgreSQL, sql, {}, &cat));
  CHECK(
      has(*compile(Dialect::PostgreSQL, "UPDATE items SET absent=1", {}, &cat),
          DiagnosticCode::UnknownColumn));
  CHECK(has(*compile(Dialect::PostgreSQL, "INSERT INTO items(absent) VALUES(1)",
                     {}, &cat),
            DiagnosticCode::UnknownColumn));
  CHECK(has(*compile(Dialect::PostgreSQL,
                     "INSERT INTO items(id) SELECT id,title FROM other", {},
                     &cat),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(Dialect::PostgreSQL,
                     "UPDATE items SET (id,title)=(SELECT id FROM other)", {},
                     &cat),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(Dialect::PostgreSQL,
                     "INSERT INTO items(id) VALUES(items.id)", {}, &cat),
            DiagnosticCode::UnknownColumn));
  for (auto sql : {"INSERT INTO items(id) VALUES(1,2)",
                   "INSERT INTO items VALUES(1),(1,2)",
                   "INSERT INTO items VALUES", "UPDATE items SET",
                   "UPDATE items SET id= WHERE id=1", "DELETE FROM WHERE id=1",
                   "DELETE items", "INSERT INTO items VALUES(1) garbage"})
    CHECK(!compile(Dialect::PostgreSQL, sql)->ok());
  CHECK(!compile(Dialect::MySQL, "DELETE FROM items RETURNING id")->ok());
  CHECK(!compile(Dialect::MySQL, "INSERT INTO items DEFAULT VALUES")->ok());
  CHECK(!compile(Dialect::Oracle, "INSERT INTO items VALUES(1),(2)")->ok());
  LanguageOptions oracle19;
  oracle19.oracleMajor = 19;
  CHECK(has(*compile(Dialect::Oracle, "UPDATE items SET id=1 FROM other", oracle19),
            DiagnosticCode::UnsupportedVersion));
  CHECK(!compile(Dialect::SQLite, "DELETE FROM items USING other")->ok());
  CHECK(!compile(Dialect::PostgreSQL, "UPDATE items SET id=1 LIMIT 1")->ok());
  CHECK(!compile(Dialect::SQLServer, "INSERT INTO items VALUES(1) RETURNING id")
             ->ok());
  auto recovery = compile(
      Dialect::PostgreSQL,
      "INSERT INTO items VALUES(;DELETE FROM items;UPDATE items SET id=2");
  CHECK(!recovery->syntaxValid);
  CHECK(recovery->model.empty());
  CHECK(recovery->statements.size() == 2);
}
void joinTreesAndMergedColumns() {
  MemoryCatalog cat;
  cat.tables = {
      {"", "", "a", {{"id", ValueType::Integer}, {"x", ValueType::String}}},
      {"", "", "b", {{"id", ValueType::Integer}, {"y", ValueType::String}}},
      {"", "", "c", {{"id", ValueType::Integer}}}};
  for (auto d : {Dialect::PostgreSQL, Dialect::MySQL, Dialect::Oracle,
                 Dialect::SQLite}) {
    auto q = compile(d, "SELECT id FROM a JOIN b USING(id)");
    success(*q);
    CHECK(q->model[0].relations.size() == 3);
    CHECK(q->model[0].relations.back().usingColumns.size() == 1);
  }
  auto q =
      compile(Dialect::PostgreSQL,
              "SELECT id,a.id,b.id FROM a FULL JOIN b USING(id)", {}, &cat);
  success(*q);
  CHECK(projection(*q).coalescedBindings.size() == 2);
  auto star = compile(
      Dialect::PostgreSQL,
      "SELECT d.id,d.x,d.y FROM (SELECT * FROM a NATURAL JOIN b) d", {}, &cat);
  success(*star);
  CHECK(projection(*star).binding.has_value());
  success(*compile(
      Dialect::PostgreSQL,
      "SELECT a.id FROM a LEFT JOIN (b JOIN c ON b.id=c.id) ON a.id=b.id", {},
      &cat));
  success(*compile(Dialect::PostgreSQL,
                   "SELECT a.id FROM a,b JOIN c ON b.id=c.id", {}, &cat));
  CHECK(has(*compile(Dialect::PostgreSQL,
                     "SELECT a.id FROM a,b JOIN c ON a.id=c.id", {}, &cat),
            DiagnosticCode::UnknownColumn));
  CHECK(has(*compile(Dialect::PostgreSQL,
                     "SELECT id FROM a JOIN b USING(absent)", {}, &cat),
            DiagnosticCode::UnknownColumn));
  CHECK(!compile(Dialect::SQLServer, "SELECT * FROM a JOIN b USING(id)")->ok());
  CHECK(!compile(Dialect::MySQL, "SELECT * FROM a FULL JOIN b ON a.id=b.id")
             ->ok());
  CHECK(!compile(Dialect::PostgreSQL,
                 "SELECT * FROM a NATURAL JOIN b ON a.id=b.id")
             ->ok());
}
void subqueryPredicatesAndLimits() {
  success(*compile(Dialect::MySQL,
                   "DELETE a.*,b FROM items a JOIN other b ON a.id=b.id"));
  success(*compile(Dialect::MySQL,
                   "DELETE FROM a,b USING items a JOIN other b ON a.id=b.id"));
  success(*compile(Dialect::SQLServer,
                   "INSERT INTO items(id) OUTPUT INSERTED.id VALUES(1)"));
  CHECK(!compile(Dialect::SQLite, "INSERT INTO items VALUES(DEFAULT)")->ok());
  auto boundedJson = compile(Dialect::PostgreSQL, "SELECT 1");
  bool limited = false;
  try {
    dumpModel(*boundedJson, 10);
  } catch (const std::exception &) {
    limited = true;
  }
  CHECK(limited);
  CHECK(dumpModel(*boundedJson).find("SELECT") != std::string::npos);

  success(*compile(Dialect::PostgreSQL,
                   "SELECT id FROM items WHERE (id,title) IN(SELECT id,title "
                   "FROM other) AND id>=ALL(SELECT id FROM other)"));
  CHECK(!compile(Dialect::SQLite,
                 "SELECT id FROM items WHERE id=ANY(SELECT id FROM other)")
             ->ok());
  LanguageOptions o;
  o.limits.nesting = 8;
  std::string source = "a";
  for (int i = 0; i < 15; ++i)
    source = "(" + source + " JOIN b" + std::to_string(i) + " ON 1=1)";
  CHECK(has(*compile(Dialect::PostgreSQL, "SELECT * FROM " + source, o),
            DiagnosticCode::ResourceLimit));
  std::string values = "INSERT INTO items VALUES(1)";
  for (int i = 0; i < 100; ++i)
    values += ",(2)";
  o = {};
  o.limits.nodes = 30;
  CHECK(has(*compile(Dialect::PostgreSQL, values, o),
            DiagnosticCode::ResourceLimit));
}
void routineCallsAndCatalogValidation() {
  MemoryCatalog catalog;
  catalog.routines = {{"demo", "public", "p", 2, 2, true, false},
                      {"demo", "public", "f", 1, 2, false, false},
                      {"demo", "public", "f", 3, 3, false, false}};
  NameResolutionContext context{"demo", "public", Dialect::PostgreSQL};
  auto valid = compile(Dialect::PostgreSQL, "CALL public.p(1,NULL)", {},
                       &catalog, context);
  success(*valid);
  CHECK(valid->model[0].kind == StatementKind::Call);
  CHECK(valid->model[0].arguments.size() == 2);
  CHECK(dumpAST(*valid).find("routine") != std::string::npos);
  CHECK(dumpModel(*valid).find("CALL") != std::string::npos);
  auto sql = generateSql(valid->model, Dialect::PostgreSQL);
  CHECK(sql.ok());
  success(*compile(Dialect::PostgreSQL, sql.sql));
  CHECK(has(
      *compile(Dialect::PostgreSQL, "CALL public.p(1)", {}, &catalog, context),
      DiagnosticCode::RoutineArgumentCount));
  success(*compile(Dialect::PostgreSQL, "SELECT public.f(1)", {}, &catalog,
                   context));
  success(*compile(Dialect::PostgreSQL, "SELECT public.f(1,2,3)", {}, &catalog,
                   context));
  CHECK(has(
      *compile(Dialect::PostgreSQL, "SELECT public.f()", {}, &catalog, context),
      DiagnosticCode::RoutineArgumentCount));
  auto mysql = compile(Dialect::MySQL, "CALL p(1,@result)");
  success(*mysql);
  CHECK(mysql->model[0].expressions[mysql->model[0].arguments[1]].kind ==
        ExprKind::Variable);
  auto emitted = generateSql(mysql->model, Dialect::MySQL);
  CHECK(emitted.ok());
  success(*compile(Dialect::MySQL, emitted.sql));
  auto settings =
      compile(Dialect::MySQL, "SELECT @@version,@@session.sql_mode,@value");
  success(*settings);
  emitted = generateSql(settings->model, Dialect::MySQL);
  CHECK(emitted.ok());
  success(*compile(Dialect::MySQL, emitted.sql));
  CHECK(!compile(Dialect::SQLite, "CALL p(1)")->ok());
}
void ddlCoreAndOwningModel() {
  for (auto d : {Dialect::MySQL, Dialect::PostgreSQL, Dialect::Oracle,
                 Dialect::SQLite, Dialect::SQLServer}) {
    for (auto sql :
         {"CREATE TABLE items(id INTEGER PRIMARY KEY,title VARCHAR(40) NOT "
          "NULL,n DECIMAL(10,2) DEFAULT 0,CONSTRAINT ck CHECK(n>=0))",
          "ALTER TABLE items ADD extra INTEGER",
          "CREATE VIEW item_view AS SELECT id FROM items",
          "CREATE INDEX item_idx ON items(id DESC)", "DROP VIEW item_view",
          "DROP TABLE items"}) {
      auto c = compile(d, sql);
      success(*c);
      CHECK(c->model[0].ddl.has_value());
      CHECK(c->model.sourceDialect == d);
      CHECK(!dumpAST(*c).empty());
      CHECK(dumpModel(*c).find("ddl") != std::string::npos);
    }
  }
  auto c =
      compile(Dialect::MySQL,
              "CREATE TABLE items(id BIGINT UNSIGNED AUTO_INCREMENT PRIMARY "
              "KEY,title VARCHAR(50) CHARACTER SET utf8mb4 COMMENT "
              "'title',created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP) "
              "ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='hello'");
  success(*c);
  CHECK(c->model[0].ddl->engine == "InnoDB");
  CHECK(c->model[0].ddl->definitions[0].identity ==
        IdentityKind::AutoIncrement);
  CHECK(c->model[0].ddl->definitions[1].comment == "title");
  ModelProgram owned = c->model;
  c.reset();
  CHECK(owned[0].ddl->tableComment == "hello");
  CHECK(owned.sourceDialect == Dialect::MySQL);
}
void ddlDialectCases() {
  for (auto sql :
       {"CREATE TABLE IF NOT EXISTS app.items(id bigint GENERATED ALWAYS AS "
        "IDENTITY(START WITH 5 INCREMENT BY 2),tags int[],stamp timestamp WITH "
        "TIME ZONE DEFAULT CURRENT_TIMESTAMP)",
        "CREATE UNIQUE INDEX IF NOT EXISTS ix ON items USING btree(id DESC) "
        "INCLUDE(title) WHERE id>0",
        "ALTER TABLE items ALTER COLUMN id TYPE bigint USING id::bigint, ALTER "
        "COLUMN title SET DEFAULT 'x'",
        "ALTER TABLE items ALTER COLUMN title DROP DEFAULT,ALTER COLUMN title "
        "SET NOT NULL",
        "TRUNCATE TABLE items,other RESTART IDENTITY CASCADE",
        "CREATE SEQUENCE seq START WITH 5 INCREMENT BY 2 CACHE 10 NO CYCLE",
        "COMMENT ON TABLE items IS 'hello'"})
    success(*compile(Dialect::PostgreSQL, sql));
  for (auto sql :
       {"CREATE GLOBAL TEMPORARY TABLE items(id NUMBER(10),title VARCHAR2(40 "
        "CHAR),stamp DATE DEFAULT SYSDATE) ON COMMIT DELETE ROWS",
        "ALTER TABLE items MODIFY title VARCHAR2(80)",
        "ALTER TABLE items RENAME COLUMN title TO label",
        "DROP TABLE items CASCADE CONSTRAINTS PURGE",
        "TRUNCATE TABLE items REUSE STORAGE",
        "CREATE SEQUENCE seq START WITH 1 INCREMENT BY 1 NOCACHE NOCYCLE",
        "RENAME items TO newer"})
    success(*compile(Dialect::Oracle, sql));
  for (auto sql :
       {"CREATE TABLE dbo.items(id int IDENTITY(1,1) NOT NULL,extra AS(id+1) "
        "PERSISTED)",
        "ALTER TABLE dbo.items ALTER COLUMN title nvarchar(100) NULL",
        "CREATE UNIQUE INDEX ix ON dbo.items(id) INCLUDE(title) WHERE id>0",
        "DROP TABLE IF EXISTS dbo.items", "TRUNCATE TABLE dbo.items"})
    success(*compile(Dialect::SQLServer, sql));
  for (auto sql : {"CREATE TEMP TABLE items(id PRIMARY KEY,title)",
                   "CREATE TABLE IF NOT EXISTS items(id INTEGER, title TEXT "
                   "GENERATED ALWAYS AS('x') STORED)",
                   "ALTER TABLE items RENAME COLUMN title TO label",
                   "CREATE INDEX IF NOT EXISTS ix ON items(id) WHERE id>0"})
    success(*compile(Dialect::SQLite, sql));
  for (auto sql :
       {"ALTER TABLE items CHANGE title label VARCHAR(90)",
        "ALTER TABLE items MODIFY id BIGINT NOT NULL", "DROP INDEX ix ON items",
        "RENAME TABLE items TO newer,other TO older",
        "CREATE TABLE IF NOT EXISTS items LIKE other",
        "CREATE TABLE items AS SELECT id FROM other"})
    success(*compile(Dialect::MySQL, sql));
}
void ddlBoundariesAndEffects() {
  CHECK(!compile(Dialect::MySQL, "TRUNCATE t,other")->ok());
  for (auto sql :
       {"CREATE TABLE", "CREATE TABLE t(id)", "CREATE TABLE t(id int,)",
        "CREATE TABLE t(id int DEFAULT)", "ALTER TABLE t", "DROP TABLE",
        "CREATE TABLE t(id int) unsupported"})
    CHECK(!compile(Dialect::PostgreSQL, sql)->ok());
  CHECK(
      !compile(Dialect::MySQL, "CREATE INDEX IF NOT EXISTS ix ON t(id)")->ok());
  CHECK(!compile(Dialect::MySQL, "CREATE SEQUENCE seq")->ok());
  LanguageOptions oracleBeforeGuards;
  oracleBeforeGuards.oracleMajor = 19;
  oracleBeforeGuards.oracleReleaseUpdate = 27;
  CHECK(!compile(Dialect::Oracle, "CREATE TABLE IF NOT EXISTS t(id int)", oracleBeforeGuards)->ok());
  CHECK(!compile(
             Dialect::Oracle,
             "ALTER TABLE t ADD id int REFERENCES other(id) ON UPDATE CASCADE")
             ->ok());
  CHECK(!compile(Dialect::SQLite, "TRUNCATE TABLE t")->ok());
  CHECK(!compile(Dialect::SQLServer, "RENAME TABLE t TO newer")->ok());
  CHECK(
      compile(Dialect::MySQL, "TRUNCATE TABLE t")->model[0].transactionEffect ==
      TransactionEffect::ImplicitCommit);
  CHECK(compile(Dialect::Oracle, "TRUNCATE TABLE t")
            ->model[0]
            .transactionEffect == TransactionEffect::ImplicitCommit);
  CHECK(compile(Dialect::PostgreSQL, "TRUNCATE TABLE t")
            ->model[0]
            .transactionEffect == TransactionEffect::TransactionalDdl);
  CHECK(compile(Dialect::SQLServer, "TRUNCATE TABLE t")
            ->model[0]
            .transactionEffect == TransactionEffect::TransactionalDdl);
  LanguageOptions o;
  o.limits.nodes = 5;
  CHECK(has(*compile(Dialect::PostgreSQL,
                     "CREATE TABLE t(a int,b int,c int,d int)", o),
            DiagnosticCode::ResourceLimit));
}
void ddlValidationAndLiteralModes() {
  for (const auto &text :
       {"CREATE TABLE t(a int,a int)",
        "CREATE TABLE t(a int PRIMARY KEY,b int PRIMARY KEY)",
        "CREATE TABLE t(a int,PRIMARY KEY(missing))",
        "CREATE TABLE t(a int,CONSTRAINT ck CHECK(a>0),CONSTRAINT ck "
        "CHECK(a<9))",
        "CREATE VIEW v(a,b) AS SELECT 1"})
    CHECK(!compile(Dialect::PostgreSQL, text)->ok());
  for (bool noEscapes : {false, true}) {
    LanguageOptions options;
    options.mysqlNoBackslashEscapes = noEscapes;
    auto c = compile(Dialect::MySQL,
                     R"(SELECT 'a\b''c',1-(2-3),8/(4/2),'中文')", options);
    success(*c);
    auto emitted = generateSql(c->model, Dialect::MySQL);
    CHECK(emitted.ok());
    auto again = compile(Dialect::MySQL, emitted.sql, options);
    success(*again);
    const auto &a = c->model[0];
    const auto &b = again->model[0];
    CHECK(a.expressions[a.projections[0].expression].value ==
          b.expressions[b.projections[0].expression].value);
    CHECK(generateSql(again->model, Dialect::MySQL).sql == emitted.sql);
  }
}
void canonicalSqlRoundTrips() {
  const std::vector<std::pair<Dialect, std::string>> cases = {
      {Dialect::Oracle,
       "ALTER TABLE items ADD(extra NUMBER(10),title VARCHAR2(40))"},
      {Dialect::Oracle,
       "ALTER TABLE items MODIFY(title VARCHAR2(90),extra NOT NULL)"},
      {Dialect::Oracle,
       "CREATE VIEW v AS SELECT id FROM items WITH CHECK OPTION"},
      {Dialect::SQLServer,
       "CREATE VIEW v AS SELECT id FROM items WITH CHECK OPTION"},
      {Dialect::PostgreSQL,
       "CREATE SEQUENCE seq START WITH -5 INCREMENT BY -1 CACHE 5"},
      {Dialect::MySQL,
       "INSERT IGNORE INTO items(id,title) VALUES(1,'one'),(2,DEFAULT) ON "
       "DUPLICATE KEY UPDATE title=VALUES(title)"},
      {Dialect::MySQL, "UPDATE items i JOIN other o ON i.id=o.id SET "
                       "i.title=o.title WHERE o.id>0"},
      {Dialect::MySQL,
       "DELETE i FROM items i JOIN other o ON i.id=o.id WHERE i.id=1"},
      {Dialect::MySQL, "CREATE TABLE items(id BIGINT UNSIGNED AUTO_INCREMENT "
                       "PRIMARY KEY,title VARCHAR(50),stamp TIMESTAMP DEFAULT "
                       "CURRENT_TIMESTAMP) ENGINE=InnoDB COMMENT='hello'"},
      {Dialect::MySQL, "CREATE INDEX ix ON items(title(10) DESC)"},
      {Dialect::PostgreSQL, "WITH q AS(SELECT id FROM other) INSERT INTO "
                            "items(id) SELECT id FROM q RETURNING id"},
      {Dialect::PostgreSQL, "UPDATE items i SET title=o.title FROM other o "
                            "WHERE i.id=o.id RETURNING i.id"},
      {Dialect::PostgreSQL,
       "DELETE FROM items i USING other o WHERE i.id=o.id RETURNING i.id"},
      {Dialect::PostgreSQL,
       "SELECT id,CASE WHEN id>0 THEN 'yes' ELSE 'no' END,(SELECT id FROM "
       "other o WHERE o.id=i.id) FROM items i WHERE id IN(SELECT id FROM "
       "other) ORDER BY id LIMIT 3"},
      {Dialect::PostgreSQL, "SELECT id FROM a NATURAL LEFT JOIN b JOIN c "
                            "USING(id) WHERE id>=ALL(SELECT id FROM other)"},
      {Dialect::PostgreSQL,
       "CREATE TABLE app.items(id bigint GENERATED ALWAYS AS IDENTITY(START "
       "WITH 5 INCREMENT BY 2),tags int[],stamp timestamp WITH TIME ZONE "
       "DEFAULT CURRENT_TIMESTAMP)"},
      {Dialect::PostgreSQL,
       "CREATE VIEW v AS SELECT id FROM items WITH LOCAL CHECK OPTION"},
      {Dialect::PostgreSQL, "CREATE UNIQUE INDEX ix ON items USING btree(id "
                            "DESC NULLS LAST) INCLUDE(title) WHERE id>0"},
      {Dialect::PostgreSQL,
       "ALTER TABLE items DROP COLUMN a CASCADE,DROP COLUMN b RESTRICT"},
      {Dialect::PostgreSQL,
       "TRUNCATE TABLE ONLY items,other * RESTART IDENTITY CASCADE"},
      {Dialect::Oracle,
       "CREATE GLOBAL TEMPORARY TABLE items(id NUMBER(10),title VARCHAR2(40 "
       "CHAR),stamp DATE DEFAULT SYSDATE) ON COMMIT DELETE ROWS"},
      {Dialect::Oracle, "UPDATE items SET (id,title)=(SELECT id,title FROM "
                        "other) RETURNING id INTO :v"},
      {Dialect::Oracle,
       "SELECT id FROM items ORDER BY id OFFSET 2 ROWS FETCH NEXT 3 ROWS ONLY"},
      {Dialect::Oracle, "DROP TABLE items CASCADE CONSTRAINTS PURGE"},
      {Dialect::SQLite,
       "INSERT INTO items(id) VALUES(1) ON CONFLICT DO NOTHING RETURNING id"},
      {Dialect::SQLite, "CREATE TABLE IF NOT EXISTS items(id INTEGER PRIMARY "
                        "KEY,title TEXT GENERATED ALWAYS AS('x') STORED)"},
      {Dialect::SQLServer,
       "UPDATE TOP(1) i SET i.title=o.title OUTPUT inserted.id FROM items i "
       "JOIN other o ON i.id=o.id WHERE i.id=1"},
      {Dialect::SQLServer, "DELETE TOP(1) i OUTPUT deleted.id FROM items i "
                           "JOIN other o ON i.id=o.id WHERE i.id=1"},
      {Dialect::SQLServer,
       "CREATE TABLE dbo.items(id int IDENTITY(1,1) NOT NULL,title "
       "nvarchar(max),extra AS(id+1) PERSISTED)"},
      {Dialect::SQLServer,
       "INSERT INTO items(title) OUTPUT inserted.title VALUES(N'中文')"}};
  for (const auto &sample : cases) {
    auto c = compile(sample.first, sample.second);
    success(*c);
    auto generated = generateSql(c->model, sample.first);
    if (!generated.ok())
      throw std::runtime_error(std::string("generation failed for ") +
                               sample.second + ": " +
                               generated.diagnostics.front().message);
    auto again = compile(sample.first, generated.sql);
    if (!again->ok())
      throw std::runtime_error(std::string("generated SQL failed to parse: ") +
                               generated.sql + ": " +
                               again->diagnostics.front().message);
    auto stable = generateSql(again->model, sample.first);
    CHECK(stable.ok());
    CHECK(stable.sql == generated.sql);
    CHECK(c->model.roots.size() == again->model.roots.size());
  }
}
void generationSafetyAndBudgets() {
  auto c = compile(Dialect::PostgreSQL, "SELECT 1");
  success(*c);
  auto cross = generateSql(c->model, Dialect::MySQL);
  CHECK(!cross.ok());
  CHECK(cross.sql.empty());
  GenerationOptions options;
  options.maxBytes = 5;
  auto shortSql = generateSql(c->model, Dialect::PostgreSQL, options);
  CHECK(!shortSql.ok());
  CHECK(shortSql.sql.empty());
  options = {};
  options.shouldStop = [] { return true; };
  auto stopped = generateSql(c->model, Dialect::PostgreSQL, options);
  CHECK(!stopped.ok());
  CHECK(stopped.diagnostics[0].code == DiagnosticCode::Stopped);
  std::string longSql = "SELECT 1";
  for (int i = 0; i < 10000; ++i)
    longSql += "+1";
  auto longModel = compile(Dialect::PostgreSQL, longSql);
  success(*longModel);
  auto flat = generateSql(longModel->model, Dialect::PostgreSQL);
  CHECK(flat.ok());
  auto reparsed = compile(Dialect::PostgreSQL, flat.sql);
  success(*reparsed);
  CHECK(generateSql(reparsed->model, Dialect::PostgreSQL).sql == flat.sql);
  auto cycle = c->model;
  cycle.queries[0].projections[0].expression = 1;
  cycle.queries[0].expressions[1].kind = ExprKind::Subquery;
  cycle.queries[0].expressions[1].query = 1;
  auto bounded = generateSql(cycle, Dialect::PostgreSQL);
  CHECK(!bounded.ok());
  CHECK(bounded.sql.empty());
}
void malformedInputs() {
  // Deterministic malformed editor input: recovery, progress and bounded
  // output.
  std::mt19937 random(19);
  const std::vector<std::string> pieces = {
      "a",        "1",           " ",         "(",          ")",
      ",",        ";",           "+",         "-",          "*",
      "=",        "'",           "\"",        "NOT ",       "IN ",
      "BETWEEN ", "AND ",        "SELECT ",   "FROM ",      "WHERE ",
      "LIMIT ",   "::",          "$",         "/*",         "*/",
      "\n",       "INSERT ",     "VALUES ",   "UPDATE ",    "DELETE ",
      "SET ",     "JOIN ",       "USING ",    "RETURNING ", "CREATE ",
      "ALTER ",   "DROP ",       "TABLE ",    "DEFAULT ",   "CONSTRAINT ",
      "CHECK ",   "REFERENCES ", "TRUNCATE ", "RENAME "};
  for (int i = 0; i < 2000; ++i) {
    std::string sql = std::vector<std::string>{
        "SELECT ",         "INSERT INTO t ",
        "UPDATE t SET ",   "DELETE FROM t ",
        "WITH q AS(",      "CREATE TABLE t(",
        "ALTER TABLE t ",  "DROP TABLE ",
        "TRUNCATE TABLE ", "CREATE INDEX ix ON t("}[i % 10];
    for (int j = 0, count = int(random() % 60); j < count; ++j)
      sql += pieces[random() % pieces.size()];
    auto c = compile(static_cast<Dialect>(i % 7), sql);
    CHECK(c->ast.size() + c->ast.queryCount() <= c->options.limits.nodes);
    CHECK(c->diagnostics.size() <= c->options.limits.diagnostics);
    if (!c->syntaxValid)
      CHECK(c->model.empty());
    for (const auto &diagnostic : c->diagnostics)
      CHECK(diagnostic.range.end <= sql.size());
  }
}


void setOperationsAndOutputScopes() {
  for(auto dialect:{Dialect::MySQL,Dialect::PostgreSQL,Dialect::Oracle,Dialect::SQLServer,Dialect::SQLite}) {
    const auto from=dialect==Dialect::Oracle?" FROM dual":"";
    auto source=std::string("SELECT 1 AS id")+from+" UNION ALL SELECT 2"+from+" INTERSECT SELECT 2"+from+" ORDER BY id";
    auto c=compile(dialect,source);success(*c);CHECK(c->model.front().setOperation.has_value());
    const auto root=c->model.front().setOperation->kind;
    CHECK(root==((dialect==Dialect::Oracle||dialect==Dialect::SQLite)?SetKind::Intersect:SetKind::Union));
    auto generated=generateSql(c->model,dialect);CHECK(generated.ok());success(*compile(dialect,generated.sql));CHECK(dumpModel(*c).find("setOperation")!=std::string::npos);
    const auto difference=dialect==Dialect::Oracle?" MINUS ":" EXCEPT ";
    c=compile(dialect,std::string("SELECT 1 AS id")+from+difference+"SELECT 2"+from);success(*c);
    CHECK(!compile(dialect,std::string("SELECT 1 AS id,2 AS x")+from+" UNION SELECT 2"+from)->ok());
    CHECK(!compile(dialect,std::string("SELECT 1 AS id")+from+" UNION SELECT 2"+from+" ORDER BY missing")->ok());
    CHECK(!compile(dialect,std::string("SELECT 1 AS id")+from+" UNION SELECT 2"+from+" ORDER BY 2")->ok());
    CHECK(!compile(dialect,std::string("SELECT 1 AS id")+from+" UNION SELECT 2"+from+" ORDER BY t.id")->ok());
    if(dialect!=Dialect::SQLite) {
      c=compile(dialect,std::string("(SELECT 1 AS id")+from+" UNION SELECT 2"+from+") INTERSECT SELECT 2"+from);success(*c);
      generated=generateSql(c->model,dialect);CHECK(generated.ok());success(*compile(dialect,generated.sql));
    }
  }
  for(auto dialect:{Dialect::PostgreSQL,Dialect::MySQL}) {
    auto c=compile(dialect,"WITH q AS(SELECT 1 AS id) SELECT id FROM q UNION ALL SELECT id+1 FROM q ORDER BY id LIMIT 2;");success(*c);auto generated=generateSql(c->model,dialect);CHECK(generated.ok());success(*compile(dialect,generated.sql));
    success(*compile(dialect,"SELECT id FROM (SELECT 1 AS id UNION SELECT 2) u ORDER BY id"));
    success(*compile(dialect,"INSERT INTO t(id) SELECT 1 UNION ALL SELECT 2;"));
    success(*compile(dialect,"SELECT (SELECT 1 UNION SELECT 2 LIMIT 1);"));
    success(*compile(dialect,"SELECT 1 INTERSECT ALL SELECT 1;"));
  }
  for(auto dialect:{Dialect::SQLServer,Dialect::SQLite})CHECK(!compile(dialect,"SELECT 1 INTERSECT ALL SELECT 1;")->ok());
  Limits limits;LanguageOptions options;options.limits.nesting=8;std::string chain="SELECT 1";for(int i=0;i<30;++i)chain+=" UNION SELECT 1";auto bounded=compile(Dialect::PostgreSQL,chain,options);CHECK(!bounded->ok());CHECK(has(*bounded,DiagnosticCode::ResourceLimit));
}
void duplicateAssignmentsRespectDialectRules() {
  for(auto d:{Dialect::PostgreSQL,Dialect::Oracle,Dialect::SQLServer})
    CHECK(!compile(d,"UPDATE t SET x=1,x=2;")->ok());
  success(*compile(Dialect::MySQL,"UPDATE t SET x=1,x=2;"));
  success(*compile(Dialect::SQLite,"UPDATE t SET x=1,x=2;"));
  CHECK(!compile(Dialect::PostgreSQL,"UPDATE t SET (x,x)=(1,2);")->ok());
  CHECK(!compile(Dialect::PostgreSQL,"INSERT INTO t(x) VALUES(1) ON CONFLICT(x) DO UPDATE SET x=2,x=3;")->ok());
}
void nullSafeAndPatternPredicates() {
  for(auto sql:{"SELECT NULL IS DISTINCT FROM NULL;","SELECT x IS NOT DISTINCT FROM y FROM t;",
                "SELECT x FROM t WHERE x NOT ILIKE 'a%' OR y IS DISTINCT FROM NULL;",
                "SELECT (1=1)=TRUE,('x' NOT ILIKE 'X')=FALSE,(NULL IS DISTINCT FROM NULL)=FALSE;"}) {
    auto c=compile(Dialect::PostgreSQL,sql);success(*c);auto emitted=generateSql(c->model,Dialect::PostgreSQL);CHECK(emitted.ok());success(*compile(Dialect::PostgreSQL,emitted.sql));
    auto formatted=formatSql(Dialect::PostgreSQL,sql);CHECK(formatted.ok() && formatted.syntaxSupported);
  }
  for(auto d:{Dialect::PostgreSQL,Dialect::MySQL,Dialect::SQLite}) {
    auto c=compile(d,"SELECT (1=1)=TRUE;");success(*c);auto emitted=generateSql(c->model,d);CHECK(emitted.ok());auto roundtrip=compile(d,emitted.sql);success(*roundtrip);
    const auto &q=roundtrip->model.front();const auto &root=q.expressions.at(q.projections[0].expression);CHECK(root.kind==ExprKind::Binary && q.expressions.at(root.operands[0]).kind==ExprKind::Binary);
  }
  CHECK(!compile(Dialect::MySQL,"SELECT x IS DISTINCT FROM y FROM t;")->ok());
  for (auto dialect : {Dialect::PostgreSQL,Dialect::MySQL}) {
    auto sql="SELECT (1=1) is not false, NULL is unknown, TRUE is not unknown;";
    const auto checked=compile(dialect,sql);
    success(*checked);
    CHECK(projection(*checked).kind==ExprKind::TruthTest);
    CHECK(checked->model.types.get(projection(*checked).sqlType).nullability==Nullability::NotNull);
    const auto emitted=generateSql(checked->model,dialect);
    CHECK(emitted.ok());success(*compile(dialect,emitted.sql));
    const auto formatted=formatSql(dialect,sql);
    CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("IS UNKNOWN")!=std::string::npos);
  }
  CHECK(!compile(Dialect::PostgreSQL,"SELECT 2 IS TRUE;")->ok());
  success(*compile(Dialect::MySQL,"SELECT 2 IS TRUE;"));
  const auto symmetric=compile(Dialect::PostgreSQL,
      "SELECT 2 BETWEEN SYMMETRIC 3 AND 1, 0 NOT BETWEEN ASYMMETRIC 1 AND 3;");
  success(*symmetric);
  CHECK(projection(*symmetric).value=="BETWEEN SYMMETRIC");
  const auto generatedBetween=generateSql(symmetric->model,Dialect::PostgreSQL);
  CHECK(generatedBetween.ok());success(*compile(Dialect::PostgreSQL,generatedBetween.sql));
  const auto sqlite = Dialect::SQLite;
  for (const auto *sql : {"SELECT 2 IS TRUE, 0 IS NOT FALSE, 1==1;",
                          "SELECT 1 IS NOT DISTINCT FROM NULL, 1 IS NULL < 2;",
                          "SELECT a IS NOT /* kept */ DISTINCT FROM b FROM t;"}) {
    const auto compiled = compile(sqlite, sql);
    success(*compiled);
    const auto generated = generateSql(compiled->model, sqlite);
    CHECK(generated.ok());
    success(*compile(sqlite, generated.sql));
    const auto formatted = formatSql(sqlite, sql);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    CHECK(formatted.sql.find("DISTINCT\nFROM") == std::string::npos);
  }
  const auto renamed = compile(sqlite, "WITH t(true) AS (VALUES (7)) SELECT TRUE, t.column1 FROM t;");
  success(*renamed);
  CHECK(projection(*renamed).kind == ExprKind::Boolean && projection(*renamed,1).binding);
  MemoryCatalog sqliteCatalog;
  sqliteCatalog.tables.push_back({"", "", "flags", {{"TRUE", ValueType::Integer}}});
  const auto shadowed = compile(sqlite, "SELECT TRUE FROM flags;", {}, &sqliteCatalog);
  success(*shadowed);
  CHECK(projection(*shadowed).kind == ExprKind::Name && projection(*shadowed).binding);
  const auto uncertain = compile(sqlite, "SELECT FALSE FROM unknown_table;");
  success(*uncertain);
  CHECK(projection(*uncertain).unresolvedBooleanName);
}
void positionalAndDistinctOrderScopes() {
  for(auto call:{"pg_catalog.sum(n)","\"pg_catalog\".\"sum\"(n)","pg_catalog.count(*)"}) {
    auto c=compile(Dialect::PostgreSQL,std::string("SELECT ")+call+" FROM t;");success(*c);
    auto features=inspectQueryFeatures(c->model.front(),Dialect::PostgreSQL);CHECK(features && features->aggregate);
    CHECK(!compile(Dialect::PostgreSQL,std::string("SELECT id,")+call+" FROM t;")->ok());
  }
  for(auto call:{"other.sum(n)","\"PG_CATALOG\".sum(n)","pg_catalog.\"SUM\"(n)"}) {
    auto c=compile(Dialect::PostgreSQL,std::string("SELECT ")+call+" FROM t;");success(*c);
    auto features=inspectQueryFeatures(c->model.front(),Dialect::PostgreSQL);CHECK(features && !features->aggregate);
  }
  for(auto bad:{"SELECT id,n FROM t ORDER BY 0;","SELECT id,n FROM t ORDER BY 3;",
      "SELECT id,n FROM t ORDER BY -1;","SELECT COUNT(*) FROM t GROUP BY -1;",
      "SELECT id FROM t ORDER BY 1.0;","SELECT COUNT(*) FROM t GROUP BY 'x';",
      "SELECT id FROM t ORDER BY TRUE;","SELECT id FROM t ORDER BY NULL;",
      "SELECT DISTINCT id FROM t ORDER BY n;","SELECT DISTINCT id FROM t ORDER BY id+1;"})
    CHECK(!compile(Dialect::PostgreSQL,bad)->ok());
  for(auto good:{"SELECT id,n FROM t ORDER BY 2;","SELECT DISTINCT id AS n FROM t ORDER BY n;",
      "SELECT DISTINCT id+1 FROM t ORDER BY id+1;","SELECT DISTINCT id+01 FROM t ORDER BY id+1;",
      "SELECT DISTINCT lower(x) FROM t ORDER BY pg_catalog.lower(x);",
      "SELECT DISTINCT id::integer FROM t ORDER BY id::int;",
      "SELECT DISTINCT (SELECT 1) FROM t ORDER BY (SELECT 1);",
      "SELECT DISTINCT id FROM t ORDER BY CAST(id AS INTEGER);",
      "SELECT id FROM t ORDER BY +4;","SELECT COUNT(*) FROM t GROUP BY +1;",
      "SELECT * FROM t ORDER BY 9;","SELECT a.*,a.id FROM(SELECT 1 id,2 n) a GROUP BY 1,2;"})success(*compile(Dialect::PostgreSQL,good));
  for(auto d:{Dialect::PostgreSQL,Dialect::MySQL,Dialect::SQLite}) {
    auto c=compile(d,"SELECT id,n FROM t ORDER BY 2;SELECT id,COUNT(*) FROM t GROUP BY 1;");success(*c);
    const auto &first=c->model.queries.at(c->model.roots[0]-1),&second=c->model.queries.at(c->model.roots[1]-1);
    CHECK(first.expressions.at(first.orderBy[0].expression).outputColumn==1);
    CHECK(second.expressions.at(second.groupBy[0]).outputColumn==0);
    auto emitted=generateSql(c->model,d);CHECK(emitted.ok());success(*compile(d,emitted.sql));
    auto set = compile(d, "SELECT 1 AS a,2 AS b UNION ALL SELECT 3,4 ORDER BY 2;");
    success(*set);
    const auto &result = set->model.front();
    CHECK(result.expressions.at(result.orderBy.front().expression).outputColumn == 1);
  }
  // DML ordering is not a SELECT positional list.
  success(*compile(Dialect::MySQL,"UPDATE t SET n=1 ORDER BY 1 LIMIT 1;"));
}
void groupedColumnSemantics() {
  CHECK(!compile(Dialect::SQLite,"SELECT 1 FROM t HAVING 1;")->ok());
  success(*compile(Dialect::SQLite,"SELECT COUNT(*) FROM t HAVING COUNT(*)>0;"));
  success(*compile(Dialect::SQLite,"SELECT custom_aggregate(n) FROM t HAVING custom_aggregate(n)>0;"));
  success(*compile(Dialect::PostgreSQL,"SELECT custom_aggregate(n),COUNT(*) FROM t;"));
  auto featureSource=compile(Dialect::PostgreSQL,"SELECT SUM(SUM(n)) OVER() FROM t;");success(*featureSource);
  auto features=inspectQueryFeatures(featureSource->model.front(),Dialect::PostgreSQL);
  CHECK(features && features->aggregate && features->window);
  CHECK(!inspectQueryFeatures(featureSource->model.front(),Dialect::PostgreSQL,1));
  CHECK(!inspectQueryFeatures(featureSource->model.front(),Dialect::PostgreSQL,100,[]{return true;}));
  for(auto dialect:{Dialect::PostgreSQL,Dialect::Oracle,Dialect::SQLServer}) {
    for(auto sql:{"SELECT id,COUNT(*) FROM t;","SELECT id FROM t HAVING COUNT(*)>1;",
                  "SELECT SUM(id),SUM(n) OVER() FROM t;"})
      CHECK(!compile(dialect,sql)->ok());
    for(auto sql:{"SELECT COUNT(*) FROM t;","SELECT id+1,SUM(n) FROM t GROUP BY id;",
                  "SELECT id+1,SUM(n) FROM t GROUP BY id+1;",
                  "SELECT SUM(SUM(n)) OVER() FROM t;",
                  "SELECT COUNT(*) OVER() FROM t ORDER BY SUM(n);"})success(*compile(dialect,sql));
  }
  for(auto dialect:{Dialect::Oracle,Dialect::SQLServer}) {
    CHECK(!compile(dialect,"SELECT id,n,SUM(n) FROM t GROUP BY id;")->ok());
    CHECK(!compile(dialect,"SELECT id,SUM(n) FROM t GROUP BY id+1;")->ok());
    success(*compile(dialect,"SELECT t.id,SUM(t.n) FROM t GROUP BY id;"));
  }
  success(*compile(Dialect::PostgreSQL,"SELECT id,SUM(n) FROM t GROUP BY 1;"));
  CHECK(!compile(Dialect::PostgreSQL,"SELECT SUM(n) FROM t GROUP BY 1;")->ok());
  CHECK(!compile(Dialect::PostgreSQL,"CREATE TABLE t(id INTEGER PRIMARY KEY DEFERRABLE,n INTEGER);SELECT id,n,COUNT(*) FROM t GROUP BY id;")->ok());
  CHECK(!compile(Dialect::PostgreSQL,"SELECT id,SUM(n) FROM t GROUP BY 3;")->ok());
  CHECK(!compile(Dialect::PostgreSQL,"WITH q AS(SELECT 1 id,2 n) SELECT id,n,COUNT(*) FROM q GROUP BY id;")->ok());
  // Bare columns can be enabled in MySQL/SQLite; do not invent session modes.
  success(*compile(Dialect::MySQL,"SELECT id,COUNT(*) FROM t;"));
  success(*compile(Dialect::SQLite,"SELECT id,COUNT(*) FROM t;"));
  success(*compile(Dialect::PostgreSQL,"CREATE TABLE t(id INTEGER PRIMARY KEY,n INTEGER);SELECT id,n,COUNT(*) FROM t GROUP BY id;"));
  CHECK(!compile(Dialect::PostgreSQL,"CREATE TABLE t(id INTEGER,n INTEGER);SELECT id,n,COUNT(*) FROM t GROUP BY id;")->ok());
  CHECK(!compile(Dialect::PostgreSQL,"CREATE TABLE t(id INTEGER,n INTEGER,PRIMARY KEY(id,n));SELECT n,COUNT(*) FROM t GROUP BY id;")->ok());
  success(*compile(Dialect::PostgreSQL,"CREATE TABLE t(id INTEGER,n INTEGER,PRIMARY KEY(id,n));SELECT id,n,COUNT(*) FROM t GROUP BY id,n;"));
}
void postgresqlSourceStructure() {
  const auto native=[&](const std::string &sql) {
    auto c=compile(Dialect::PostgreSQL,sql); success(*c);
    ModelProgram owned=c->model; c.reset();
    const auto generated=generateSql(owned,Dialect::PostgreSQL);
    CHECK(generated.ok()); success(*compile(Dialect::PostgreSQL,generated.sql));
    return generated.sql;
  };
  const auto windows=native("SELECT SUM(n) OVER w,SUM(n) OVER(w) FROM generate_series(2,4) AS g(n) WINDOW base AS(),w AS(base ORDER BY n ASC),unused AS();");
  CHECK(windows.find("OVER \"w\"")!=std::string::npos);
  CHECK(windows.find("OVER (\"w\"")!=std::string::npos);
  CHECK(windows.find("WINDOW \"base\" AS ()")!=std::string::npos);
  CHECK(windows.find("\"unused\" AS ()")!=std::string::npos);
  CHECK(windows.find(" ASC")!=std::string::npos);
  CHECK(native("SELECT generate_series FROM generate_series(2,4);").find(" AS ")==std::string::npos);
  CHECK(native("SELECT n,ordinality FROM generate_series(2,4) WITH ORDINALITY AS g(n);").find("AS \"g\"(\"n\")")!=std::string::npos);
  CHECK(native("SELECT a.n,b.n FROM generate_series(2,4) AS a(n) JOIN LATERAL(SELECT a.n+7 AS n) AS b ON TRUE;").find("INNER JOIN LATERAL")!=std::string::npos);
  CHECK(native("CREATE TABLE audit_items(id SERIAL PRIMARY KEY NOT NULL,UNIQUE(id),cost INT NOT NULL DEFAULT 17);").find("PRIMARY KEY NOT NULL")!=std::string::npos);
  CHECK(native("SELECT CASE WHEN TRUE THEN 17 END;").find("ELSE")==std::string::npos);
  CHECK(native("SELECT CASE WHEN TRUE THEN 17 ELSE NULL END;").find("ELSE NULL")!=std::string::npos);
  auto c=compile(Dialect::PostgreSQL,"SELECT ARRAY[17,23];"); success(*c);
  auto owned=c->model;
  CHECK(owned.queries[0].projections[0].implicitAlias);
  owned.queries[0].projections[0].alias="renamed";
  CHECK(generateSql(owned,Dialect::PostgreSQL).sql.find("AS \"renamed\"")!=std::string::npos);
  c=compile(Dialect::PostgreSQL,"SELECT CASE WHEN TRUE THEN 17 END;"); success(*c);
  owned=c->model;
  auto &conditional=owned.queries[0].expressions[owned.queries[0].projections[0].expression];
  auto &fallback=owned.queries[0].expressions[conditional.operands.back()];
  fallback.kind=ExprKind::Number; fallback.value="31";
  CHECK(generateSql(owned,Dialect::PostgreSQL).sql.find("ELSE 31")!=std::string::npos);
  c=compile(Dialect::PostgreSQL,"SELECT SUM(n) OVER w FROM generate_series(2,4) AS g(n) WINDOW w AS(ORDER BY n ASC);"); success(*c);
  owned=c->model;
  auto &q=owned.queries[0];
  auto &window=q.expressions[q.projections[0].expression];
  const auto standalone=generateExpression(owned,owned.roots[0],q.projections[0].expression,Dialect::PostgreSQL);
  CHECK(standalone.ok() && standalone.sql.find(" OVER (")!=std::string::npos);
  CHECK(standalone.sql.find("OVER \"w\"")==std::string::npos);
  CHECK(window.windowSource && window.windowSource->bare);
  window.window->ordering[0].descending=true;
  const auto changed=generateSql(owned,Dialect::PostgreSQL);
  CHECK(changed.ok() && changed.sql.find("OVER \"w\"")==std::string::npos);
  CHECK(changed.sql.find(" DESC")!=std::string::npos);
  success(*compile(Dialect::PostgreSQL,changed.sql));
  GenerationOptions stopped; stopped.shouldStop=[] {return true;};
  const auto cancelled=generateSql(owned,Dialect::PostgreSQL,stopped);
  CHECK(!cancelled.ok() && cancelled.sql.empty());
  c=compile(Dialect::PostgreSQL,"SELECT a.n,b.n,c.n FROM (VALUES(1)) AS a(n),(VALUES(2)) AS b(n) CROSS JOIN (VALUES(3)) AS c(n);"); success(*c);
  owned=c->model;
  auto &relations=owned.queries[0].relations;
  auto comma=std::find_if(relations.begin(),relations.end(),[](const auto &r){return r.comma;});
  auto joined=std::find_if(relations.begin(),relations.end(),[](const auto &r){return r.left && !r.comma;});
  CHECK(comma!=relations.end() && joined!=relations.end());
  // Keep the relation acyclic while moving a comma list into an explicit JOIN operand.
  comma->right=joined->left;
  joined->left=static_cast<RelationId>(comma-relations.begin()+1);
  owned.queries[0].from=static_cast<RelationId>(joined-relations.begin()+1);
  const auto unsafe=generateSql(owned,Dialect::PostgreSQL);
  CHECK(!unsafe.ok() && unsafe.sql.empty());
  for(const auto *sql:{"SELECT SUM(n) OVER missing FROM generate_series(2,4) AS g(n);",
      "SELECT 17 WINDOW w AS(),w AS();","SELECT 17 WINDOW a AS(b),b AS(a);",
      "SELECT SUM(n) OVER(w PARTITION BY n) FROM generate_series(2,4) AS g(n) WINDOW w AS();"}) {
    c=compile(Dialect::PostgreSQL,sql);
    CHECK(c->syntaxValid && !c->ok() && c->model.empty());
    CHECK(!compile(Dialect::PostgreSQL,std::string(sql)+"SELECT (;")->syntaxValid);
  }
  for(const auto *clause:{"PARTITION BY item_id","ORDER BY item_id"}) {
    c=compile(Dialect::PostgreSQL,std::string("SELECT COUNT(*) FROM (VALUES(17),(23)) AS audit_items(item_id) WINDOW unused AS(")+clause+");");
    CHECK(c->syntaxValid && !c->ok() && has(*c,DiagnosticCode::InvalidQueryShape));
  }
}
void namedWindowsAndSemanticRules() {
  const auto copiedFrame=compile(Dialect::PostgreSQL,"SELECT SUM(x) OVER(w) FROM t WINDOW w AS(ROWS UNBOUNDED PRECEDING);");
  CHECK(copiedFrame->syntaxValid && !copiedFrame->ok() && has(*copiedFrame,DiagnosticCode::InvalidQueryShape));
  CHECK(copiedFrame->model.empty());
  const auto unsafe=generateSql(copiedFrame->model,Dialect::PostgreSQL);
  CHECK(!unsafe.ok() && unsafe.sql.empty());
  CHECK(!compile(Dialect::PostgreSQL,"SELECT SUM(x) OVER(w) FROM t WINDOW w AS(ROWS UNBOUNDED PRECEDING);SELECT (; ")->syntaxValid);
  for(auto d:{Dialect::PostgreSQL,Dialect::MySQL,Dialect::SQLite}) {
    auto c=compile(d,"SELECT x+SUM(x) OVER w AS total,ROW_NUMBER() OVER w FROM t WINDOW w AS(PARTITION BY g ORDER BY x ROWS BETWEEN 1 PRECEDING AND CURRENT ROW) ORDER BY total;");success(*c);
    CHECK(c->model[0].namedWindows.size()==1);const auto &q=c->model[0];
    CHECK(q.namedWindows[0].keys.size()==3);
    for(const auto &e:q.expressions)for(auto child:e.operands)CHECK(child>0 && child<q.expressions.size());
    auto generated=generateSql(c->model,d);CHECK(generated.ok());success(*compile(d,generated.sql));CHECK(generated.sql.find("window:")==std::string::npos);
    c=compile(d,"SELECT SUM(x) OVER(w ROWS UNBOUNDED PRECEDING) FROM t WINDOW w AS(PARTITION BY g ORDER BY x);");success(*c);
    c=compile(d,"SELECT SUM(x) OVER w2 FROM t WINDOW w AS(PARTITION BY g),w2 AS(w ORDER BY x);");success(*c);
    for(auto bad:{"SELECT SUM(x) OVER missing FROM t;","SELECT SUM(x) OVER w FROM t WINDOW w AS(),w AS();","SELECT SUM(x) OVER(w ORDER BY y) FROM t WINDOW w AS(ORDER BY x);","SELECT SUM(x) OVER(w) FROM t WINDOW w AS(ROWS UNBOUNDED PRECEDING);","SELECT (SELECT SUM(y) OVER w FROM u) FROM t WINDOW w AS();"}) CHECK(!compile(d,bad)->ok());
    auto formatted=formatSql(d,"select sum(x) over w from t window w as(partition by g order by x);");CHECK(formatted.ok());CHECK(formatted.sql.find("\nWINDOW")!=std::string::npos);CHECK(formatted.sql.find("PARTITION BY")!=std::string::npos);
    for(auto sql:{"SELECT SUM(x) OVER(ORDER BY x RANGE BETWEEN 1 PRECEDING AND CURRENT ROW) FROM t;","SELECT SUM(SUM(x)) OVER(ORDER BY g) FROM t GROUP BY g;"})success(*compile(d,sql));
  }
  success(*compile(Dialect::MySQL,"SELECT SUM(x) OVER w1 FROM t WINDOW w1 AS(w2),w2 AS(PARTITION BY g);"));
  CHECK(!compile(Dialect::PostgreSQL,"SELECT SUM(x) OVER w1 FROM t WINDOW w1 AS(w2),w2 AS();")->ok());
  CHECK(!compile(Dialect::MySQL,"SELECT SUM(x) OVER w1 FROM t WINDOW w1 AS(w2),w2 AS(w1);")->ok());
  for(auto d:{Dialect::MySQL,Dialect::PostgreSQL,Dialect::SQLServer,Dialect::Oracle}) {
    const auto from=d==Dialect::Oracle?" FROM dual":" FROM t";
    for(auto expression:{"ROW_NUMBER()","COUNT()","SUM(DISTINCT *)","SUM(ROW_NUMBER() OVER(ORDER BY x))","SUM(AVG(x))"})CHECK(!compile(d,std::string("SELECT ")+expression+from)->ok());
    CHECK(!compile(d,std::string("SELECT x")+from+" WHERE ROW_NUMBER() OVER(ORDER BY x)=1")->ok());
    CHECK(!compile(d,std::string("SELECT SUM(x) OVER(ORDER BY x ROWS -1 PRECEDING)")+from)->ok());
    if(d!=Dialect::PostgreSQL)CHECK(!compile(d,std::string("SELECT SUM(x) OVER(ORDER BY x ROWS 1.5 PRECEDING)")+from)->ok());
    else success(*compile(d,std::string("SELECT SUM(x) OVER(ORDER BY x ROWS 1.5 PRECEDING)")+from));
    CHECK(!compile(d,std::string("SELECT LAG(x,x,x,x) OVER(ORDER BY x)")+from)->ok());
  }
  CHECK(!compile(Dialect::SQLServer,"SELECT ROW_NUMBER() OVER() FROM t")->ok());
  success(*compile(Dialect::MySQL,"SELECT COUNT(DISTINCT a,b) FROM t"));
  success(*compile(Dialect::SQLite,"SELECT MAX(a,b),MIN(a,b) FROM t"));
  MemoryCatalog catalog;TableDefinition table;table.name="t";table.columns={{"x",ValueType::Integer}};catalog.tables.push_back(table);
  CHECK(!compile(Dialect::PostgreSQL,"SELECT x FROM t WINDOW unused AS(ORDER BY absent)",{},&catalog)->ok());
}
void sqlServerNamedWindows() {
  constexpr auto server = Dialect::SQLServer;
  LanguageOptions current;
  current.sqlServerMajor = 16;
  current.sqlServerCompatibilityLevel = 160;
  auto older = current;
  older.sqlServerCompatibilityLevel = 150;
  const auto sql = "SELECT SUM(v) OVER child AS total FROM t "
      "WINDOW child AS (base PARTITION BY bucket), base AS (ORDER BY id ROWS BETWEEN 2 PRECEDING AND CURRENT ROW) "
      "ORDER BY id";
  const auto parsed = compile(server, sql, current);
  success(*parsed);
  const auto &q = parsed->model.front();
  const auto &window = projection(*parsed);
  CHECK(q.namedWindows.size() == 2);
  CHECK(window.window && window.window->partitions == 1 && window.window->ordering.size() == 1 &&
        window.window->frameUnit == "ROWS" && window.window->start == WindowBound::Preceding &&
        window.window->end == WindowBound::CurrentRow && window.operands.size() == 4);
  CHECK(q.expressions.at(window.operands[1]).name.front() == "bucket");
  CHECK(q.expressions.at(window.operands[2]).name.front() == "id");
  CHECK(q.expressions.at(window.operands[3]).value == "2");
  CHECK(has(*compile(server, sql, older), DiagnosticCode::UnsupportedVersion));
  auto previousServer = current;
  previousServer.sqlServerMajor = 15;
  CHECK(has(*compile(server, sql, previousServer), DiagnosticCode::UnsupportedVersion));
  CHECK(has(*compile(server, "SELECT 1 WINDOW w AS ()", older), DiagnosticCode::UnsupportedVersion));
  const auto generated = generateSql(parsed->model, server);
  CHECK(generated.ok() && generated.sql.find("WINDOW") == std::string::npos);
  const auto inlined = compile(server, generated.sql, older);
  success(*inlined);
  CHECK(projection(*inlined).window->partitions == 1);
  FormatOptions formatting;
  formatting.language = current;
  const auto formatted = formatSql(server, sql, {}, formatting);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("WINDOW") != std::string::npos);
  success(*compile(server, formatted.sql, current));
  ConversionOptions conversion;
  conversion.language = current;
  conversion.targetLanguage = previousServer;
  const auto converted = convertSql(server, server, sql, conversion);
  CHECK(converted.ok() && converted.sql.find("WINDOW") == std::string::npos);
  CHECK(std::count_if(converted.changes.begin(), converted.changes.end(), [](const auto &change) {
          return change.kind == ConversionChangeKind::WindowDeclaration;
        }) == 2);
  success(*compile(server, converted.sql, previousServer));
  auto caseSensitive = current;
  caseSensitive.sqlServerCaseSensitiveIdentifiers = true;
  success(*compile(server, "SELECT SUM(v) OVER A FROM t WINDOW A AS (), a AS ()", caseSensitive));
  CHECK(!compile(server, "SELECT SUM(v) OVER A FROM t WINDOW a AS ()", caseSensitive)->ok());
  success(*compile(server, "SELECT SUM(v) OVER A FROM t WINDOW a AS ()", current));
  for (const auto *valid : {
         "SELECT SUM(v) OVER (Base) FROM t WINDOW base AS (ORDER BY id ROWS UNBOUNDED PRECEDING)",
         "SELECT SUM(v) OVER (base ORDER BY id) FROM t WINDOW base AS (PARTITION BY bucket)",
         "SELECT id FROM t WINDOW win AS (ORDER BY id) ORDER BY SUM(v) OVER win",
         "SELECT FIRST_VALUE(v) IGNORE NULLS OVER [Working] FROM t WINDOW [working] AS (ORDER BY id)"}) {
    success(*compile(server, valid, current));
  }
  for (const auto *invalid : {
         "SELECT SUM(v) OVER a FROM t WINDOW a AS (b), b AS (a)",
         "SELECT SUM(v) OVER a FROM t WINDOW a AS (b)",
         "SELECT SUM(v) OVER a FROM t WINDOW a AS (), A AS ()",
         "SELECT SUM(v) OVER (a PARTITION BY x) FROM t WINDOW a AS (PARTITION BY y)",
         "SELECT SUM(v) OVER (a ORDER BY x) FROM t WINDOW a AS (ORDER BY y)",
         "SELECT SUM(v) OVER (a ROWS 1 PRECEDING) FROM t WINDOW a AS (ORDER BY y ROWS CURRENT ROW)",
         "SELECT SUM(v) OVER a FROM t WINDOW a AS (ROWS CURRENT ROW)",
         "SELECT (SELECT SUM(v) OVER a FROM inner_t) FROM t WINDOW a AS (ORDER BY id)"}) {
    CHECK(has(*compile(server, invalid, current), DiagnosticCode::InvalidQueryShape) ||
          !compile(server, invalid, current)->syntaxValid);
  }
}
void windowsAndDialectDiagnostics() {
  for(auto d:{Dialect::MySQL,Dialect::PostgreSQL,Dialect::Oracle,Dialect::SQLServer,Dialect::SQLite,Dialect::MariaDB,Dialect::OceanBase}){
    for(auto source:{"SELECT ROW_NUMBER() OVER(PARTITION BY user_id ORDER BY created_at DESC) AS rn FROM orders",
        "WITH valid_orders AS(SELECT user_id,total_amt FROM orders), totals AS(SELECT user_id,SUM(total_amt) AS lifetime_amt,RANK() OVER(ORDER BY SUM(total_amt) DESC) AS amt_rank FROM valid_orders GROUP BY user_id) SELECT * FROM totals",
        "SELECT SUM(amount) OVER(PARTITION BY user_id ORDER BY id ROWS BETWEEN 2 PRECEDING AND CURRENT ROW) FROM orders",
        "SELECT COUNT(*) OVER(), SUM(amount) OVER(ORDER BY id RANGE UNBOUNDED PRECEDING) FROM orders"}){
      auto c=compile(d,source);success(*c);auto generated=generateSql(c->model,d);CHECK(generated.ok());success(*compile(d,generated.sql));CHECK(dumpAST(*c).find("\"window\"")!=std::string::npos);CHECK(dumpModel(*c).find("\"partitions\"")!=std::string::npos);
      ModelProgram owned=c->model;c.reset();CHECK(generateSql(owned,d).ok());
    }
  }
  auto mysql=compile(Dialect::MySQL,"INSERT INTO hot_products(product_id,rank_no) WITH sales AS(SELECT id FROM products) SELECT id,ROW_NUMBER() OVER(ORDER BY id DESC) FROM sales ON CONFLICT(product_id) DO UPDATE SET rank_no=EXCLUDED.rank_no");
  CHECK(!mysql->ok());CHECK(!has(*mysql,DiagnosticCode::UnsupportedSyntax));CHECK(mysql->diagnostics[0].message.find("ON DUPLICATE KEY UPDATE")!=std::string::npos);
  for(auto bad:{"SELECT ROW_NUMBER() OVER(ORDER BY) FROM t","SELECT 1 OVER() FROM t","SELECT SUM(x) OVER(ROWS BETWEEN CURRENT ROW AND 1 PRECEDING) FROM t","SELECT SUM(x) OVER(ROWS UNBOUNDED FOLLOWING) FROM t"})CHECK(!compile(Dialect::MySQL,bad)->ok());
  MemoryCatalog cat;cat.tables.push_back({"owned","public","orders",{{"id",ValueType::Integer},{"amount",ValueType::Integer}}});
  auto missing=compile(Dialect::PostgreSQL,"SELECT SUM(amount) OVER(PARTITION BY absent ORDER BY id) FROM orders",{},&cat,{"owned","public"});CHECK(has(*missing,DiagnosticCode::UnknownColumn));
}
void crossDialectClauseSemantics() {
  for (auto dialect : {Dialect::MySQL, Dialect::PostgreSQL, Dialect::Oracle,
                       Dialect::SQLServer, Dialect::SQLite, Dialect::MariaDB,
                       Dialect::OceanBase}) {
    MemoryCatalog catalog;
    TableDefinition table;
    table.name = dialect == Dialect::Oracle ? "ITEMS" : "items";
    table.columns = {{dialect == Dialect::Oracle ? "ID" : "id", ValueType::Integer},
                     {dialect == Dialect::Oracle ? "QTY" : "qty", ValueType::Integer}};
    catalog.tables.push_back(table);
    const auto expect = [&](const std::string &sql, DiagnosticCode code,
                            std::string_view span, std::string_view explanation) {
      auto c = compile(dialect, sql, {}, &catalog);
      if (!std::any_of(c->diagnostics.begin(), c->diagnostics.end(), [&](const auto &d) {
            return d.code == code && c->source.slice(d.range) == span &&
                   d.message.find(explanation) != std::string::npos;
          })) {
        throw std::runtime_error(dialectName(dialect) + std::string(" ") + sql +
            (c->diagnostics.empty() ? " was accepted" : " produced " + c->diagnostics.front().message));
      }
    };
    const auto shape = DiagnosticCode::InvalidQueryShape;
    success(*compile(dialect, "SELECT SUM(qty) OVER(ORDER BY id), "
                    "ROW_NUMBER() OVER(ORDER BY id) FROM items", {}, &catalog));
    expect("SELECT ABS(qty) OVER(ORDER BY id) FROM items", shape, "ABS(qty)",
           "OVER requires an aggregate or window function");
    expect("UPDATE items SET qty=ROW_NUMBER() OVER(ORDER BY id)", shape,
           "ROW_NUMBER() OVER(ORDER BY id)", "window functions are not allowed");
    expect("DELETE FROM items WHERE SUM(qty)>1", shape, "SUM(qty)",
           "aggregate functions are not allowed");
    expect("CREATE TABLE draft (id INTEGER, CHECK (SUM(id)>0))", shape,
           "SUM(id)", "aggregate");
    expect("CREATE TABLE draft (id INTEGER DEFAULT (SUM(1)))", shape,
           "SUM(1)", "aggregate");
    const std::string subquery = dialect == Dialect::Oracle ? "(SELECT 1 FROM dual)" : "(SELECT 1)";
    expect("CREATE TABLE draft (id INTEGER, CHECK (id > " + subquery + "))",
           shape, subquery, "subqueries are not allowed in CHECK constraints");
    expect("CREATE TABLE draft (id INTEGER DEFAULT (" + subquery + "))",
           shape, subquery, "subqueries are not allowed in column defaults");
    success(*compile(dialect, "CREATE TABLE draft (id INTEGER DEFAULT (1), "
                     "CHECK (id > 0))", {}, &catalog));
    expect("INSERT INTO items (id, absent) VALUES (1,2)",
           DiagnosticCode::UnknownColumn, "absent", "unknown INSERT column");
    expect("INSERT INTO items (id, id) VALUES (1,2)", shape, "id", "duplicate INSERT column");
    expect("INSERT INTO items VALUES (1,2,3)", shape, "1,2,3", "more values");
    const std::string source = "SELECT 1,2,3 FROM items";
    expect("INSERT INTO items " + source, shape, source, "more values");
    expect("INSERT INTO items (qty) " + source, shape, source, "counts differ");
    success(*compile(dialect, "INSERT INTO items (id, qty) SELECT id, qty FROM items", {}, &catalog));
    catalog.tables.front().complete = false;
    success(*compile(dialect, "INSERT INTO items (absent) VALUES (1)", {}, &catalog));
    success(*compile(dialect, "INSERT INTO items VALUES (1,2,3)", {}, &catalog));
  }
  MemoryCatalog catalog;
  catalog.tables.push_back({"", "", "t", {{"id", ValueType::Integer}}});
  const auto aliasCase = compile(Dialect::MySQL, "INSERT INTO t (ID) VALUES (1)", {}, &catalog);
  success(*aliasCase);
  const auto duplicate = compile(Dialect::MySQL,
      "INSERT INTO t (id, ID) VALUES (1,2)", {}, &catalog);
  CHECK(!duplicate->ok() && duplicate->source.slice(duplicate->diagnostics.front().range) == "ID");
  const auto pg = Dialect::PostgreSQL;
  CHECK(!compile(pg, "CREATE INDEX ix ON t ((SUM(id)))")->ok());
  CHECK(!compile(pg, "CREATE INDEX ix ON t (id) WHERE SUM(id)>0")->ok());
  CHECK(!compile(pg, "CALL p(SUM(1))")->ok());
  CHECK(!compile(pg, "INSERT INTO t (id) VALUES (1) "
                     "ON CONFLICT (id) DO UPDATE SET id=2 WHERE SUM(id)>0")->ok());
  success(*compile(pg, "INSERT INTO t (id) VALUES (1) "
                       "ON CONFLICT (id) DO UPDATE SET id=2 "
                       "WHERE (SELECT SUM(id) FROM t)>0"));
}
void windowExclusionsAndTypedFrames() {
  for(auto dialect:{Dialect::PostgreSQL,Dialect::SQLite})for(auto mode:{"NO OTHERS","CURRENT ROW","GROUP","TIES"}) {
    auto sql=std::string("SELECT COUNT(*) OVER(ORDER BY x ROWS BETWEEN UNBOUNDED PRECEDING AND UNBOUNDED FOLLOWING EXCLUDE ")+mode+") FROM t;";
    auto c=compile(dialect,sql);success(*c);const auto &q=c->model.front();const auto &e=q.expressions[q.projections[0].expression];
    CHECK(e.window && std::string(windowExclusionName(e.window->exclusion))==mode);
    CHECK(dumpAST(*c).find("exclusion")!=std::string::npos && dumpModel(*c).find(mode)!=std::string::npos);
    auto generated=generateSql(c->model,dialect);CHECK(generated.ok());success(*compile(dialect,generated.sql));
    CHECK(generated.sql.find(std::string("EXCLUDE ")+mode)!=std::string::npos);
    auto formatted=formatSql(dialect,sql);CHECK(formatted.ok() && formatted.syntaxSupported);success(*compile(dialect,formatted.sql));CHECK(formatSql(dialect,formatted.sql).sql==formatted.sql);
    auto model=c->model;c.reset();CHECK(generateSql(model,dialect).ok());
  }
  success(*compile(Dialect::PostgreSQL,"SELECT COUNT(*) OVER w FROM t WINDOW w AS(ORDER BY x GROUPS BETWEEN 1 PRECEDING AND CURRENT ROW EXCLUDE TIES);"));
  success(*compile(Dialect::SQLite,"SELECT COUNT(*) OVER w FROM t WINDOW base AS(ORDER BY x),w AS(base ROWS UNBOUNDED PRECEDING EXCLUDE CURRENT ROW);"));
  for(auto dialect:{Dialect::MySQL,Dialect::SQLServer,Dialect::Oracle})CHECK(!compile(dialect,"SELECT COUNT(*) OVER(ORDER BY x ROWS UNBOUNDED PRECEDING EXCLUDE CURRENT ROW) FROM t;")->ok());
  for(auto sql:{"SELECT COUNT(*) OVER(EXCLUDE TIES);","SELECT COUNT(*) OVER(ROWS UNBOUNDED PRECEDING EXCLUDE NO);","SELECT COUNT(*) OVER(ROWS UNBOUNDED PRECEDING EXCLUDE OTHER);","SELECT COUNT(*) OVER(ROWS UNBOUNDED PRECEDING EXCLUDE TIES EXCLUDE GROUP);"})CHECK(!compile(Dialect::PostgreSQL,sql)->ok());
  auto c=compile(Dialect::PostgreSQL,"SELECT COUNT(*) OVER(ROWS UNBOUNDED PRECEDING EXCLUDE TIES);");success(*c);
  CHECK(!generateSql(c->model,Dialect::MySQL).ok());auto bad=c->model;bad.queries.front().expressions.at(bad.front().projections[0].expression).window->exclusion=static_cast<WindowExclusion>(99);CHECK(!generateSql(bad,Dialect::PostgreSQL).ok());
  for(auto dialect:{Dialect::PostgreSQL,Dialect::MySQL}) {
    const auto offset=dialect==Dialect::MySQL?"INTERVAL 1 DAY":"INTERVAL '1' DAY";
    success(*compile(dialect,std::string("SELECT COUNT(*) OVER(ORDER BY DATE '2024-01-01' RANGE ")+offset+" PRECEDING);"));
    CHECK(!compile(dialect,"SELECT COUNT(*) OVER(ORDER BY DATE '2024-01-01' RANGE 1 PRECEDING);")->ok());
    CHECK(!compile(dialect,std::string("SELECT COUNT(*) OVER(ORDER BY CAST(1 AS ")+(dialect==Dialect::MySQL?"SIGNED":"INTEGER")+") RANGE "+offset+" PRECEDING);")->ok());
    CHECK(!compile(dialect,std::string("SELECT COUNT(*) OVER(ROWS ")+offset+" PRECEDING);")->ok());
  }
  success(*compile(Dialect::MySQL,"SELECT 1 WINDOW w AS(ORDER BY DATE '2024-01-01' RANGE INTERVAL 1 DAY PRECEDING);"));
  CHECK(!compile(Dialect::MySQL,"SELECT 1 WINDOW w AS(ORDER BY DATE '2024-01-01' RANGE 1 PRECEDING);")->ok());
  CHECK(!compile(Dialect::PostgreSQL,"SELECT 1 FROM t WINDOW w AS(ORDER BY n ROWS n PRECEDING);")->ok());
  CHECK(!compile(Dialect::PostgreSQL,"SELECT 1 WINDOW w AS(ROWS INTERVAL '1' DAY PRECEDING);")->ok());
  CHECK(!compile(Dialect::PostgreSQL,"SELECT 1 WINDOW w AS(ROWS SUM(1) PRECEDING);")->ok());
  CHECK(!compile(Dialect::PostgreSQL,"SELECT COUNT(*) OVER(ROWS SUM(1) PRECEDING);")->ok());
  success(*compile(Dialect::SQLite,"SELECT COUNT(*) OVER(ROWS TRUE PRECEDING);"));
  CHECK(!compile(Dialect::PostgreSQL,"SELECT COUNT(*) OVER(ROWS NULL PRECEDING);")->ok());
}
void sourcePreservingFormatting() {
  std::vector<std::pair<Dialect,std::string>> corpus = {
    {Dialect::PostgreSQL,"select count(*) over(order by x rows between unbounded preceding and unbounded following exclude ties) from t;"},
    {Dialect::SQLite,"select count(*) over w from t window w as(order by x groups 1 preceding exclude current row);"},
    {Dialect::MySQL,"select count(*) over(order by date '2024-01-01' range interval 1 day preceding);"},
    {Dialect::MySQL,"select MixedCase, begin from SensitiveTable where id=1 and x between 2 and 3;"},
    {Dialect::PostgreSQL,"with q as(select a,b from t),r as(select * from q) select case when a>0 then a else 0 end as answer,b from r left join t on t.a=r.a where exists(select 1 from t where t.a=r.a) order by a;"},
    {Dialect::MySQL,"insert into t(a,b) values(1,2),(3,4);insert into t select a,b from q;update t set a=1,long_column=2 where id=3;delete from t where a=1;"},
    {Dialect::SQLite,"begin immediate; update t set a=1; savepoint mark; rollback to mark; commit;"},
    {Dialect::MySQL,"create table t(id int primary key,name varchar(50),constraint ck check(id>0));alter table t add column x int,add column y int;create index ix on t(x,y);drop table t;"},
    {Dialect::MySQL,"DELIMITER $$\nCREATE PROCEDURE p(IN n INT,OUT v INT) BEGIN DECLARE x INT DEFAULT 0; IF n>0 THEN SET v=n; ELSE SET v=0; END IF; WHILE x<n DO SET x=x+1; END WHILE; SELECT x; END$$\nDELIMITER ;"},
    {Dialect::MySQL,"DELIMITER //\nCREATE FUNCTION f(n INT) RETURNS INT BEGIN RETURN n+1; END//\nDELIMITER ;"},
    {Dialect::MySQL,"DELIMITER //\nCREATE FUNCTION f(n INT) RETURNS INT BEGIN CASE n WHEN 1 THEN RETURN CASE WHEN n=1 THEN 2 ELSE 0 END; ELSE RETURN 3; END CASE; END//\nDELIMITER ;"},
    {Dialect::PostgreSQL,"create function f(n int) returns int language plpgsql as $body$begin case when n>0 then return n+1; else return 0; end case; end;$body$;"},
    {Dialect::MySQL,"DELIMITER //\nCREATE FUNCTION f(n INT) RETURNS INT BEGIN REPEAT SET n=n+1; UNTIL n>=3 END REPEAT; RETURN n; END//\nDELIMITER ;"},
    {Dialect::PostgreSQL,"CREATE FUNCTION f(n INT) RETURNS INT LANGUAGE plpgsql AS $$ BEGIN LOOP n:=n+1; CASE WHEN n>2 THEN EXIT WHEN n>=3; ELSE NULL; END CASE; END LOOP; RETURN n; END; $$;"},
    {Dialect::MySQL,"DELIMITER //\nCREATE FUNCTION f(n INT) RETURNS INT BEGIN first_loop: REPEAT SET n=n+1; IF n<1 THEN ITERATE first_loop; END IF; UNTIL n>2 END REPEAT first_loop; RETURN n; END//\nDELIMITER ;"},
    {Dialect::PostgreSQL,"CREATE FUNCTION f(n INT) RETURNS INT LANGUAGE plpgsql AS $$ BEGIN <<again>> LOOP n:=n+1; CASE WHEN n>2 THEN EXIT again WHEN n>=3; ELSE CONTINUE again; END CASE; END LOOP again; RETURN n; END; $$;"},
    {Dialect::PostgreSQL,"create function f(n int) returns int language plpgsql as $body$declare x int; begin if n>0 then return n+1; else return 0; end if; end;$body$;"},
    {Dialect::PostgreSQL,"create function f() returns int as $$select 1+2;$$ language sql;"},
    {Dialect::PostgreSQL,"create function f() returns text as $$not a SQL body$$ language python;"},
    {Dialect::Oracle,"CREATE OR REPLACE PROCEDURE p(n IN NUMBER) AS x NUMBER; BEGIN IF n>0 THEN x:=n; ELSE x:=0; END IF; EXCEPTION WHEN OTHERS THEN RAISE; END;\n/"},
    {Dialect::Oracle,"CREATE OR REPLACE PACKAGE BODY pkg AS PROCEDURE p IS x NUMBER; BEGIN x:=1; END p; END pkg;\n/"},
    {Dialect::SQLServer,"CREATE PROCEDURE p @n int AS BEGIN IF @n>0 BEGIN SELECT @n; END ELSE BEGIN SELECT 0; END; END;\nGO"},
    {Dialect::SQLite,"select \"Odd Name\",'中 文',0.5,-1 from \"T\"; -- keep this\n/* comment */ select 2;"},
    {Dialect::PostgreSQL,"create table intervals(a interval year to month,b interval day to second(3)[]);select cast('1 second' as interval hour to second(2));"},
    {Dialect::Oracle,"create table intervals(a interval year(3) to month,b interval day(4) to second(0));"},
    {Dialect::PostgreSQL,"select interval '1-2' year to month,interval '1:02:03.1234' hour to second(3),extract(year from date '2024-01-01');"},
    {Dialect::MySQL,"select date '2024-01-01'+interval 1 day,extract(day_hour from timestamp '2024-01-01 12:00:00'),interval(23,1,15,17,30);"},
    {Dialect::Oracle,"select interval '123-2' year(3) to month,interval '30.12345' second(2,4),extract(year from date '2024-01-01') from sys.dual;"},
    {Dialect::PostgreSQL,"select date '2024-02-29', timestamp(3) with time zone '2024-02-29 12:34:56.123+08', interval '1 day', numeric(6,-2) '12345';"},
    {Dialect::MySQL,"select date '2024-02-29', time '12:34:56', timestamp '2024-02-29 12:34:56', DATE('2024-01-01') 'alias';"},
    {Dialect::Oracle,"select date '2024-02-29',timestamp '2024-02-29 12:34:56' from sys.dual;"},
    {Dialect::MySQL,"select /*+ MAX_EXECUTION_TIME(1000) */ a from t; /*!40101 SET @x=1 */;"},
    {Dialect::PostgreSQL,"select 'a'\n'b', E'a\\nb', $$raw ; begin end$$, x::text from t;"},
    {Dialect::SQLServer,"select [Name],N'a b' from [MixedCase] where [id]=@id;"}
  };
  for(auto& item:corpus) {
    for(auto preset:{"Readable","Compact","Expanded"}) {
      auto style=formatPreset(preset);
      for(int variant=0;variant<3;++variant) {
        if(variant==1){style.commaPosition=CommaPosition::Leading;style.lineEnding=LineEnding::CRLF;style.finalNewline=true;}
        if(variant==2){style.keywordCase=KeywordCase::Lower;style.useTabs=true;style.spacesInParentheses=true;}
        auto a=formatSql(item.first,item.second,style);
        if(!a.ok())throw std::runtime_error(std::string(preset)+": "+a.diagnostics[0].message+" SQL="+item.second);
        auto b=formatSql(item.first,a.sql,style);
        if(!b.ok() || a.sql!=b.sql)throw std::runtime_error("not idempotent: "+a.sql+"\nSECOND:\n"+b.sql);
        CHECK(!a.mapping.empty());
        for(const auto& map:a.mapping){CHECK(map.before.end<=item.second.size());CHECK(map.after.end<=a.sql.size());}
      }
    }
  }
  {
    for (const auto &profile : {std::string("duckdb"), std::string("clickhouse"),
                               std::string("starrocks"), std::string("doris")}) {
      const auto dialect = parseDialectProfile(profile);
      CHECK(dialect);
      FormatOptions options;
      options.language.extension = dialect->extension;
      const std::string modifier = profile == "clickhouse" || profile == "doris" ? "EXCEPT" : "EXCLUDE";
      const std::string column = profile == "doris" ? "s.removed" : "removed";
      const std::string sql = "select s.* " + modifier + "(" + column + ") from sales s;";
      const auto formatted = formatSql(dialect->dialect, sql, {}, options);
      CHECK(formatted.ok() && formatted.syntaxSupported);
      CHECK(formatted.sql.find("s.* " + modifier + " (" + column + ")") != std::string::npos);
      CHECK(formatSql(dialect->dialect, formatted.sql, {}, options).sql == formatted.sql);
      const auto parsed = compile(dialect->dialect, formatted.sql, options.language);
      success(*parsed);
      CHECK(!generateSql(parsed->model, dialect->dialect).ok());
    }
  }
  auto names=formatSql(Dialect::MySQL,"select MixedCase from SensitiveTable;");
  {
    FormatOptions options;
    options.language.extension = SqlExtension::StarRocks;
    const std::string sql = "select id from sales qualify row_number() over (order by amount) = 1;";
    const auto formatted = formatSql(Dialect::MySQL, sql, {}, options);
    CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("\nQUALIFY ") != std::string::npos);
    CHECK(formatSql(Dialect::MySQL, formatted.sql, {}, options).sql == formatted.sql);
    const auto parsed = compile(Dialect::MySQL, formatted.sql, options.language);
    success(*parsed);
    CHECK(parsed->model.at(parsed->model.roots.front() - 1).qualify != 0);
  }
  CHECK(names.sql.find("MixedCase")!=std::string::npos);
  CHECK(names.sql.find("SensitiveTable")!=std::string::npos);
  for (const auto *preset : {"Readable", "Compact", "Expanded"}) {
    const auto style = formatPreset(preset);
    const auto routine = formatSql(Dialect::MySQL,
        "CREATE DEFINER = `root` @ `localhost` FUNCTION f() RETURNS INT DETERMINISTIC RETURN 1;", style);
    CHECK(routine.ok());
    CHECK(routine.sql.find("`root`@`localhost`") != std::string::npos);
    const auto view = formatSql(Dialect::MySQL,
        "CREATE DEFINER = 'admin' @ 'localhost' VIEW v AS SELECT 1;", style);
    CHECK(view.ok());
    CHECK(view.sql.find("'admin'@'localhost'") != std::string::npos);
    CHECK(compile(Dialect::MySQL, view.sql)->ok());
    const auto variables = formatSql(Dialect::MySQL,
        "SELECT @x, @@session.sql_mode;", style);
    CHECK(variables.ok());
    CHECK(variables.sql.find("@x") != std::string::npos);
    CHECK(variables.sql.find("@@session.sql_mode") != std::string::npos);
  }
  auto noBody=FormatStyle{};noBody.formatRoutineBodies=false;
  auto routine=formatSql(Dialect::PostgreSQL,"create function f() returns int as $$select 1+2;$$ language sql;",noBody);
  CHECK(routine.ok());CHECK(routine.sql.find("$$select 1+2;$$")!=std::string::npos);
  auto hint=formatSql(Dialect::MySQL,"select /*+ MAX_EXECUTION_TIME(1000) */ a from t; /*!40101 SET @x=1 */;");
  CHECK(hint.ok());CHECK(hint.sql.find("/*+ MAX_EXECUTION_TIME(1000) */")!=std::string::npos);CHECK(hint.sql.find("/*!40101 SET @x=1 */")!=std::string::npos);CHECK(hint.sql.find("FROM t")!=std::string::npos || hint.sql.find("from t")!=std::string::npos);
  auto dollars=formatSql(Dialect::MySQL,"DELIMITER $$\nCREATE PROCEDURE p() BEGIN SELECT 'a$$b'; END$$\nDELIMITER ;");
  CHECK(dollars.ok());CHECK(dollars.sql.find("'a$$b'")!=std::string::npos);
  CHECK(!formatSql(Dialect::SQLite,"select 'unterminated").ok());
  CHECK(!formatSql(Dialect::SQLite,"select (1").ok());
  FormatOptions options;options.maxOutputBytes=4;
  CHECK(!formatSql(Dialect::SQLite,"select 1;",{},options).ok());
  options={};options.language.limits.tokens=2;
  CHECK(!formatSql(Dialect::SQLite,"select a,b,c;",{},options).ok());
  options={};options.language.shouldStop=[]{return true;};
  CHECK(!formatSql(Dialect::SQLite,"select 1;",{},options).ok());
  options={};options.shouldStop=[]{return true;};
  CHECK(!formatSql(Dialect::SQLite,"select 1;",{},options).ok());
  std::string longList="select ";for(int i=0;i<10000;++i){if(i)longList+=',';longList+="c"+std::to_string(i);}longList+=" from t";
  auto many=formatSql(Dialect::PostgreSQL,longList);CHECK(many.ok());
}
void mergeStatementsAndBranchScopes() {
  const std::string pg="MERGE INTO target_t AS t USING source_t AS s ON t.id=s.id WHEN MATCHED AND s.n<0 THEN DELETE WHEN MATCHED THEN UPDATE SET n=s.n WHEN NOT MATCHED THEN INSERT(id,n) VALUES(s.id,s.n);";
  const std::string ora="MERGE INTO target_t t USING source_t s ON(t.id=s.id) WHEN MATCHED THEN UPDATE SET t.n=s.n WHERE s.n>0 DELETE WHERE t.n=0 WHEN NOT MATCHED THEN INSERT(t.id,t.n) VALUES(s.id,s.n) WHERE s.n>0;";
  const std::string ms="MERGE TOP(10) INTO target_t AS t USING source_t AS s ON t.id=s.id WHEN MATCHED AND s.n<0 THEN DELETE WHEN MATCHED THEN UPDATE SET t.n=s.n WHEN NOT MATCHED BY TARGET THEN INSERT(id,n) VALUES(s.id,s.n) WHEN NOT MATCHED BY SOURCE THEN DELETE;";
  for(auto entry:std::vector<std::pair<Dialect,std::string>>{{Dialect::PostgreSQL,pg},{Dialect::Oracle,ora},{Dialect::SQLServer,ms}}) {
    MemoryCatalog catalog;TableDefinition target;target.name=entry.first==Dialect::Oracle?"TARGET_T":"target_t";target.columns={{entry.first==Dialect::Oracle?"ID":"id",ValueType::Integer},{entry.first==Dialect::Oracle?"N":"n",ValueType::Integer}};catalog.tables.push_back(target);target.name=entry.first==Dialect::Oracle?"SOURCE_T":"source_t";catalog.tables.push_back(target);
    auto c=compile(entry.first,entry.second,{},&catalog);success(*c);CHECK(c->model[0].kind==StatementKind::Merge);CHECK(c->model[0].mergeOn!=0);CHECK(c->model[0].tables.size()==2);CHECK(c->model[0].mergeClauses.size()>=2);
    auto generated=generateSql(c->model,entry.first);CHECK(generated.ok());auto again=compile(entry.first,generated.sql,{},&catalog);success(*again);CHECK(generateSql(again->model,entry.first).sql==generated.sql);
    CHECK(dumpAST(*c).find("\"merge\"")!=std::string::npos);CHECK(dumpModel(*c).find("notMatchedTarget")!=std::string::npos);
    auto formatted=formatSql(entry.first,entry.second);CHECK(formatted.ok());success(*compile(entry.first,formatted.sql,{},&catalog));CHECK(formatSql(entry.first,formatted.sql).sql==formatted.sql);
    const std::string prefix = "MERGE INTO target_t t USING source_t s ON (t.id=s.id) "
                               "WHEN NOT MATCHED THEN INSERT ";
    auto missing = compile(entry.first, prefix + "(absent) VALUES (s.id);", {}, &catalog);
    CHECK(std::any_of(missing->diagnostics.begin(), missing->diagnostics.end(), [&](const auto &d) {
      return d.code == DiagnosticCode::UnknownColumn &&
             missing->source.slice(d.range) == "absent";
    }));
    auto extra = compile(entry.first, prefix + "VALUES (s.id,s.n,3);", {}, &catalog);
    CHECK(std::any_of(extra->diagnostics.begin(), extra->diagnostics.end(), [](const auto &d) {
      return d.code == DiagnosticCode::InvalidQueryShape &&
             d.message.find("more values") != std::string::npos;
    }));
  }
  for(auto text:{"MERGE INTO t USING s ON t.id=s.id;","MERGE INTO t USING s ON t.id=s.id WHEN NOT MATCHED THEN UPDATE SET n=1;","MERGE INTO t USING s ON t.id=s.id WHEN MATCHED THEN INSERT(id) VALUES(s.id);","MERGE INTO t USING s ON t.id=s.id WHEN MATCHED THEN DELETE WHEN MATCHED THEN UPDATE SET n=1;"})CHECK(!compile(Dialect::PostgreSQL,text)->ok());
  CHECK(!compile(Dialect::SQLServer,"MERGE INTO t USING s ON t.id=s.id WHEN MATCHED THEN DELETE")->ok());
  CHECK(!compile(Dialect::SQLServer,"MERGE INTO t USING s ON t.id=s.id WHEN MATCHED AND s.id=1 THEN UPDATE SET n=1 WHEN MATCHED THEN UPDATE SET n=2;")->ok());
  CHECK(!compile(Dialect::Oracle,"MERGE INTO t USING s ON(t.id=s.id) WHEN MATCHED THEN UPDATE SET t.id=s.id;")->ok());
  CHECK(!compile(Dialect::Oracle,"MERGE INTO t USING s ON(t.id=s.id) WHEN MATCHED THEN DELETE;")->ok());
  CHECK(!compile(Dialect::PostgreSQL,"MERGE INTO t USING s ON t.id=s.id WHEN MATCHED THEN UPDATE SET n=1,n=2;")->ok());
  CHECK(!compile(Dialect::PostgreSQL,"CREATE TABLE t(n INTEGER CHECK(n));")->ok());
  CHECK(!compile(Dialect::MySQL,pg)->ok());
  MemoryCatalog catalog;catalog.tables={{"","","t",{{"id",ValueType::Integer},{"n",ValueType::Integer}}},{"","","s",{{"id",ValueType::Integer},{"n",ValueType::Integer}}}};
  CHECK(has(*compile(Dialect::PostgreSQL,"MERGE INTO t USING s ON t.id=s.id WHEN NOT MATCHED THEN INSERT(id) VALUES(t.id);",{},&catalog),DiagnosticCode::UnknownColumn));
  CHECK(has(*compile(Dialect::SQLServer,"MERGE INTO t USING s ON t.id=s.id WHEN NOT MATCHED BY SOURCE AND s.n>0 THEN DELETE;",{},&catalog),DiagnosticCode::UnknownColumn));
  success(*compile(Dialect::SQLServer,"MERGE INTO t AS a USING t AS b ON a.id=b.id WHEN MATCHED THEN UPDATE SET a.n=b.n;",{},&catalog));
  success(*compile(Dialect::PostgreSQL,"WITH changes AS(SELECT 1 AS id) MERGE INTO t USING changes s ON t.id=s.id WHEN MATCHED THEN DO NOTHING;",{},&catalog));
}
void postgresSearchPathContexts() {
  constexpr auto pg = Dialect::PostgreSQL;
  MemoryCatalog catalog;
  TableDefinition table;
  table.database = "app";
  table.schema = "archive";
  table.name = "items";
  table.columns = {{"archived_at", ValueType::String}};
  catalog.tables.push_back(table);
  table.schema = "public";
  table.columns = {{"current_id", ValueType::Integer}};
  catalog.tables.push_back(table);
  const NameResolutionContext names{"app", "public", pg};
  const auto script = compile(pg,
      "SET search_path TO public, archive; "
      "SELECT current_id FROM items; "
      "BEGIN; SET LOCAL search_path TO archive, public; "
      "SAVEPOINT local_path; SET SESSION search_path TO public; "
      "SELECT current_id FROM items; ROLLBACK TO local_path; "
      "SELECT archived_at FROM items; COMMIT; SELECT current_id FROM items; "
      "CREATE SCHEMA custom; SET search_path TO custom; CREATE TABLE created_here (item_id integer); "
      "SELECT item_id FROM custom.created_here; RESET search_path; "
      "SELECT current_id FROM public.items;", {}, &catalog, names);
  success(*script);
  std::vector<std::string> schemas;
  for (const auto root : script->model.roots) {
    const auto &statement = script->model.at(root - 1);
    if (statement.kind == StatementKind::Select) {
      CHECK(statement.tables.front().definition);
      schemas.push_back(statement.tables.front().definition->schema);
    }
  }
  CHECK((schemas == std::vector<std::string>{"public", "public", "archive", "public", "custom", "public"}));
  CHECK(has(*compile(pg, "SET search_path TO archive, public; SELECT current_id FROM items;", {}, &catalog, names),
            DiagnosticCode::UnknownColumn));
  const auto uncertain = compile(pg, "SET search_path TO \"$user\", archive; SELECT current_id FROM items;", {}, &catalog, names);
  success(*uncertain);
  CHECK(!uncertain->model.queries.back().tables.front().definition->complete);
  LanguageOptions pg18;
  pg18.postgresMajor = 18;
  CHECK(has(*compile(pg, "SET search_path TO NULL;", pg18), DiagnosticCode::UnsupportedVersion));
  const auto resetAll = compile(pg,
      "SET search_path TO archive; BEGIN; RESET ALL; SELECT * FROM items; "
      "ROLLBACK; SELECT archived_at FROM items;", {}, &catalog, names);
  success(*resetAll);
  CHECK(resetAll->model.queries.at(3).context.postgresSearchPathUnknown);
  CHECK(resetAll->model.queries.back().tables.front().definition->schema == "archive");

  const auto localRole = compile(pg,
      "BEGIN; SAVEPOINT saved; SET LOCAL ROLE app_user; SELECT * FROM public.items; "
      "ROLLBACK TO saved; SELECT current_id FROM public.items; "
      "SET LOCAL SESSION AUTHORIZATION app_user; COMMIT; SELECT current_id FROM public.items;",
      {}, &catalog, names);
  success(*localRole);
  CHECK(!localRole->model.queries.at(3).tables.front().definition);
  CHECK(localRole->model.queries.at(5).tables.front().definition);
  CHECK(localRole->model.queries.back().tables.front().definition);

  LanguageOptions describe;
  describe.describeQueryOutput = true;
  const auto shown = compile(pg, "SHOW ALL;", describe);
  success(*shown);
  CHECK(shown->queryOutput && shown->queryOutput->columns.size() == 3);
  CHECK(shown->queryOutput->columns.at(2).name == "description");
  const auto zone = compile(pg, "SHOW TIME ZONE;", describe);
  success(*zone);
  CHECK(zone->queryOutput && zone->queryOutput->columns.front().name == "TimeZone");
  CHECK(!compile(pg, "SET TIME ZONE INTERVAL '3' DAY;")->ok());
  CHECK(!compile(pg, "SET statement_timeout TO 1 + 2;")->ok());
  CHECK(!compile(pg, "SET datestyle TO ISO, DEFAULT;")->ok());
  CHECK(has(*compile(pg, "SET temp_tablespaces TO NULL;", pg18), DiagnosticCode::UnsupportedVersion));
}

void scriptDeclarationContexts() {
  {
    MemoryCatalog catalog;
    catalog.tables.push_back({"app", "", "visible_before_role", {{"id", ValueType::Integer}}});
    const NameResolutionContext names{"app", "", Dialect::MySQL};
    const auto session = compile(Dialect::MySQL,
        "SELECT id FROM visible_before_role; SET ROLE NONE; SELECT id FROM visible_before_role;",
        {}, &catalog, names);
    success(*session);
    CHECK(session->model[0].catalogChecked && !session->model[2].catalogChecked);
    const auto account = compile(Dialect::MySQL,
        "SET DEFAULT ROLE NONE TO user1; SELECT id FROM visible_before_role;",
        {}, &catalog, names);
    success(*account);
    CHECK(account->model[1].catalogChecked);
  }
  for(auto dialect:{Dialect::MySQL,Dialect::PostgreSQL,Dialect::SQLServer,Dialect::SQLite}) {
    auto c=compile(dialect,"CREATE TABLE script_owned(id INTEGER,title VARCHAR(30)); SELECT id,title FROM script_owned;");success(*c);
    const auto &q=c->model.at(1);CHECK(q.catalogChecked);CHECK(q.expressions.at(q.projections[0].expression).binding.has_value());
    CHECK(has(*compile(dialect,"CREATE TABLE script_owned(id INTEGER);SELECT missing FROM script_owned;"),DiagnosticCode::UnknownColumn));
    CHECK(has(*compile(dialect,"CREATE TABLE script_owned(id INTEGER);DROP TABLE script_owned;SELECT id FROM script_owned;"),DiagnosticCode::UnknownTable));
  }
  success(*compile(Dialect::PostgreSQL,"CREATE TABLE script_owned(id INTEGER);ALTER TABLE script_owned ADD COLUMN title TEXT;ALTER TABLE script_owned RENAME COLUMN title TO renamed;SELECT renamed FROM script_owned;"));
  CHECK(has(*compile(Dialect::PostgreSQL,"CREATE TABLE script_owned(id INTEGER);ALTER TABLE script_owned DROP COLUMN id;SELECT id FROM script_owned;"),DiagnosticCode::UnknownColumn));
  success(*compile(Dialect::PostgreSQL,"CREATE TABLE script_owned AS SELECT 1 AS id;CREATE VIEW script_view AS SELECT id FROM script_owned;SELECT id FROM script_view;"));
  success(*compile(Dialect::PostgreSQL,"CREATE TABLE script_owned(id INTEGER);ALTER TABLE script_owned RENAME TO renamed_owned;SELECT id FROM renamed_owned;"));
  success(*compile(Dialect::PostgreSQL,"CREATE TABLE IF NOT EXISTS script_owned(id INTEGER);SELECT missing FROM script_owned;"));
  MemoryCatalog absent;CHECK(has(*compile(Dialect::PostgreSQL,"CREATE TABLE IF NOT EXISTS script_owned(id INTEGER);SELECT missing FROM script_owned;",{},&absent),DiagnosticCode::UnknownColumn));
  CHECK(!compile(Dialect::PostgreSQL,"CREATE TABLE script_owned(id INTEGER);ALTER TABLE script_owned ADD COLUMN id INTEGER;")->ok());
  CHECK(!compile(Dialect::PostgreSQL,"CREATE TABLE script_owned(id INTEGER);ALTER TABLE script_owned DROP COLUMN missing;")->ok());
  auto separate=compile(Dialect::PostgreSQL,"SELECT id FROM script_owned;");success(*separate);CHECK(!separate->model[0].catalogChecked);
  CHECK(has(*compile(Dialect::PostgreSQL,"CREATE TABLE script_owned AS SELECT 1 AS id;CREATE VIEW script_view AS SELECT id FROM script_owned;SELECT missing FROM script_view;"),DiagnosticCode::UnknownColumn));
}
void filteredAggregates() {
  for(auto dialect:{Dialect::PostgreSQL,Dialect::SQLite}) {
    for(auto text:{"SELECT SUM(x) FILTER(WHERE x>1) FROM t;","SELECT COUNT(*) FILTER(WHERE x IS NOT NULL) OVER w FROM t WINDOW w AS(ORDER BY x);","SELECT SUM(SUM(x)) FILTER(WHERE SUM(x)>0) OVER() FROM t;"}) {
      auto c=compile(dialect,text);
      if(dialect==Dialect::PostgreSQL && std::string(text).find("WHERE SUM")!=std::string::npos){CHECK(!c->ok());continue;}
      success(*c);auto generated=generateSql(c->model,dialect);CHECK(generated.ok());success(*compile(dialect,generated.sql));
    }
    for(auto text:{"SELECT ROW_NUMBER() FILTER(WHERE x>0) OVER() FROM t;","SELECT ABS(x) FILTER(WHERE x>0) FROM t;","SELECT SUM(x) FILTER(WHERE MAX(x)>0) FROM t;","SELECT SUM(x) FILTER(WHERE ROW_NUMBER() OVER()>0) FROM t;","SELECT 1 FROM t WHERE SUM(x) FILTER(WHERE x>0)>1;"})CHECK(!compile(dialect,text)->ok());
  }
  CHECK(!compile(Dialect::PostgreSQL,"SELECT COUNT(*) FILTER(WHERE 1) FROM t;")->ok());
  success(*compile(Dialect::SQLite,"SELECT COUNT(*) FILTER(WHERE 1) FROM t;"));
  for(auto dialect:{Dialect::MySQL,Dialect::Oracle,Dialect::SQLServer})CHECK(!compile(dialect,"SELECT COUNT(*) FILTER(WHERE x>0) FROM t;")->ok());
}
void predicateAndScalarEnvironments() {
  for(auto dialect:{Dialect::SQLServer,Dialect::Oracle}) {
    const auto from=dialect==Dialect::Oracle?" FROM SYS.DUAL":"";
    CHECK(!compile(dialect,"SELECT 1=1"+std::string(from)+";")->ok());
    CHECK(!compile(dialect,"SELECT TRUE"+std::string(from)+";")->ok());
    CHECK(!compile(dialect,"SELECT 1"+std::string(from)+" WHERE NULL;")->ok());
    success(*compile(dialect,"SELECT CASE WHEN 1=1 THEN 1 ELSE 0 END"+std::string(from)+";"));
  }
  success(*compile(Dialect::PostgreSQL,"SELECT 1=1 WHERE NULL;"));
  CHECK(!compile(Dialect::SQLServer,"CREATE TABLE t(flag BIT);SELECT 1 FROM t WHERE flag;")->ok());
  success(*compile(Dialect::SQLServer,"CREATE TABLE t(flag BIT);SELECT flag FROM t WHERE flag=1;"));
  success(*compile(Dialect::SQLServer,"SELECT 1 FROM t WHERE CONTAINS(note,'hello');"));
  success(*compile(Dialect::Oracle,"SELECT 1 FROM t WHERE REGEXP_LIKE(note,'hello');"));
}
void conditionTypesAndQuotedRoutines() {
  for(auto dialect:{Dialect::PostgreSQL,Dialect::Oracle,Dialect::SQLServer}) {
    auto sql=[&](std::string text){
      if(dialect==Dialect::Oracle && text.rfind("SELECT",0)==0) {
        auto where=text.find("WHERE");
        text.insert(where==std::string::npos?text.size()-1:where," FROM SYS.DUAL ");
      }
      return text;
    };
    for(auto text:{"SELECT 1 WHERE 1;","SELECT 1 WHERE 1=1 AND 2;","SELECT CASE WHEN 1 THEN 2 ELSE 3 END;","CREATE TABLE t(n INTEGER,CHECK(1));"})
      CHECK(has(*compile(dialect,sql(text)),DiagnosticCode::InvalidQueryShape));
    success(*compile(dialect,sql("SELECT 1 WHERE 1=1 AND 2=2;")));
    success(*compile(dialect,sql("SELECT CASE WHEN 1=1 THEN 2 ELSE 3 END;")));
  }
  success(*compile(Dialect::MySQL,"SELECT 1 WHERE 1;"));
  success(*compile(Dialect::SQLite,"SELECT 1 WHERE 1;"));
  success(*compile(Dialect::PostgreSQL,"SELECT 1 WHERE 'true';"));
  success(*compile(Dialect::PostgreSQL,"SELECT \"ROW_NUMBER\"(1,2);"));
  CHECK(!compile(Dialect::PostgreSQL,"SELECT row_number(1,2);")->ok());
}
void rowSecurityFlagsStayInTheScriptTransaction() {
  constexpr auto pg = Dialect::PostgreSQL;
  MemoryCatalog catalog;
  TableDefinition table;
  table.name = "secured";
  table.columns = {{"id", ValueType::Integer}};
  table.rowSecurityDisabledKnown = true;
  catalog.tables.push_back(table);
  const NameResolutionContext names{"", "", pg};
  ScriptContext context(pg, &catalog, names);
  const auto apply = [&](std::string sql) {
    auto compilation = compile(pg, std::move(sql), {}, &context, names);
    success(*compilation);
    for (auto root : compilation->model.roots) CHECK(!context.observe(compilation->model, root));
    return compilation;
  };
  const auto disabled = [&] { return context.findTable(names, {"secured"})->rowSecurityDisabledKnown; };
  CHECK(disabled());
  apply("BEGIN;");
  auto enabled = apply("ALTER TABLE secured ENABLE ROW LEVEL SECURITY, FORCE ROW LEVEL SECURITY;");
  CHECK(!disabled());
  CHECK(!generateSql(enabled->model, Dialect::Oracle).ok());
  const auto rendered = generateSql(enabled->model, pg);
  CHECK(rendered.ok() && rendered.sql.find("FORCE ROW LEVEL SECURITY") != std::string::npos);
  apply("ROLLBACK;");
  CHECK(disabled());
  apply("ALTER TABLE secured ENABLE ROW LEVEL SECURITY;");
  CHECK(!disabled());
  apply("ALTER TABLE secured NO FORCE ROW LEVEL SECURITY;");
  CHECK(!disabled());
  apply("ALTER TABLE secured DISABLE ROW LEVEL SECURITY;");
  CHECK(disabled());
}
void tableLockStatements() {
  MemoryCatalog catalog;
  TableDefinition relation;
  relation.name = "records";
  relation.columns = {{"id", ValueType::Integer}};
  relation.kind = ObjectKind::View;
  catalog.tables.push_back(relation);
  const auto pg = Dialect::PostgreSQL;
  const auto ora = Dialect::Oracle;
  auto target = compile(pg, "LOCK TABLE ONLY records IN ROW SHARE MODE NOWAIT;", {}, &catalog);
  success(*target);
  const auto &query = target->model.front();
  CHECK(query.kind == StatementKind::LockTable && query.tableLock);
  CHECK(query.tableLock->mode == TableLockMode::RowShare && query.tableLock->nowait);
  CHECK(query.tableLock->targets.front().inheritance == TableInheritance::Only);
  CHECK(query.transactionEffect == TransactionEffect::PreservesTransaction);
  CHECK(dumpAST(*target).find("tableLock") != std::string::npos);
  CHECK(dumpModel(*target).find("ROW SHARE") != std::string::npos);
  CHECK(!generateSql(target->model, ora).ok());
  catalog.tables.front().name = "RECORDS";
  CHECK(has(*compile(ora, "LOCK TABLE records PARTITION (p1) IN SHARE MODE;", {}, &catalog),
            DiagnosticCode::InvalidQueryShape));
  catalog.tables.front().name = "records";
  catalog.tables.front().kind = ObjectKind::MaterializedView;
  CHECK(has(*compile(pg, "LOCK TABLE records;", {}, &catalog), DiagnosticCode::InvalidQueryShape));
}
void mysqlInspectionStatements() {
  const std::vector<std::string> statements = {
    "SHOW DATABASES LIKE 'app%';", "SHOW SCHEMAS WHERE `Database`='app';",
    "SHOW EXTENDED FULL TABLES IN app LIKE 'i%';",
    "SHOW FULL TABLES FROM app WHERE table_type='VIEW';",
    "SHOW COLUMNS FROM app.items;", "SHOW FULL FIELDS IN items FROM app WHERE field='id';",
    "SHOW EXTENDED INDEXES IN app.items WHERE non_unique=0;",
    "SHOW KEYS FROM items IN app;", "SHOW TABLE STATUS FROM app WHERE name='items';",
    "SHOW GLOBAL VARIABLES LIKE 'max_%';", "SHOW SESSION STATUS WHERE variable_name='Questions';",
    "SHOW FULL PROCESSLIST;", "SHOW CREATE DATABASE IF NOT EXISTS app;",
    "SHOW CREATE TABLE app.items;", "SHOW CREATE VIEW app.v;",
    "SHOW CREATE FUNCTION app.f;", "SHOW CREATE PROCEDURE app.p;",
    "SHOW CREATE TRIGGER app.tr;", "SHOW CREATE EVENT app.e;",
    "DESCRIBE app.items;", "DESC app.items id;", "DESCRIBE app.items 'id%';",
    "EXPLAIN app.items id;", "EXPLAIN app.items 'id%';"};
  for (const auto &text : statements) {
    auto result = compile(Dialect::MySQL, text); success(*result);
    CHECK(result->model[0].kind == StatementKind::Inspect);
    CHECK(result->model[0].inspection.has_value());
    CHECK(result->model[0].transactionEffect == TransactionEffect::PreservesTransaction);
    const auto sql = generateSql(result->model, Dialect::MySQL); CHECK(sql.ok());
    auto reparsed = compile(Dialect::MySQL, sql.sql); success(*reparsed);
    CHECK(generateSql(reparsed->model, Dialect::MySQL).sql == sql.sql);
    CHECK(dumpAST(*result).find("inspection") != std::string::npos);
    CHECK(dumpModel(*result).find("inspection") != std::string::npos);
    CHECK(!generateSql(result->model, Dialect::PostgreSQL).ok());
    CHECK(!generateSql(result->model, Dialect::MariaDB).ok());
    auto formatted = formatSql(Dialect::MySQL, text); CHECK(formatted.ok());
    success(*compile(Dialect::MySQL, formatted.sql));
  }
  MemoryCatalog catalog;
  TableDefinition table; table.database="app"; table.name="items";
  table.columns={{"id", ValueType::Integer}}; catalog.tables.push_back(table);
  const NameResolutionContext names{"app", "", Dialect::MySQL};
  success(*compile(Dialect::MySQL, "SHOW FULL COLUMNS FROM items WHERE field='id';", {}, &catalog, names));
  CHECK(has(*compile(Dialect::MySQL, "SHOW COLUMNS FROM missing;", {}, &catalog, names), DiagnosticCode::UnknownTable));
  CHECK(has(*compile(Dialect::MySQL, "SHOW COLUMNS FROM items WHERE missing=1;", {}, &catalog, names), DiagnosticCode::UnknownColumn));
  CHECK(has(*compile(Dialect::MySQL, "SHOW TABLES FROM app WHERE missing=1;"), DiagnosticCode::UnknownColumn));
  success(*compile(Dialect::MySQL, "SHOW TABLES WHERE Tables_in_unknown='x';"));
  CHECK(has(*compile(Dialect::MySQL, "SHOW TABLES FROM app WHERE COUNT(*)>1;"), DiagnosticCode::InvalidQueryShape));
  for (auto text : {"SHOW TABLES LIKE 1;", "SHOW TABLES LIKE 'x' WHERE a=1;",
                    "SHOW FULL DATABASES;", "SHOW GLOBAL TABLES;", "SHOW EXTENDED STATUS;",
                    "SHOW INDEX FROM app.items LIKE 'id';", "SHOW COLUMNS items;",
                    "SHOW CREATE DATABASE app.other;", "SHOW COLUMNS FROM app.items FROM other;",
                    "WITH x AS (SELECT 1) SHOW TABLES;", "SHOW TABLES junk;"})
    CHECK(!compile(Dialect::MySQL, text)->ok());
  CHECK(has(*compile(Dialect::MySQL, "SHOW ENGINE INNODB STATUS;"), DiagnosticCode::UnsupportedSyntax));
  for (const auto *text : {"DESCRIBE SELECT 1;", "EXPLAIN FORMAT=JSON SELECT 1;", "EXPLAIN FOR CONNECTION 2;"}) {
    const auto result = compile(Dialect::MySQL, text);
    CHECK(result->ok() && result->statements.front().mysqlExplain.has_value());
  }
  auto view = table;
  view.kind = ObjectKind::View;
  view.name = "item_view";
  catalog.tables.push_back(view);
  CHECK(has(*compile(Dialect::MySQL,
      "ALTER TABLE items EXCHANGE PARTITION p0 WITH TABLE item_view;", {}, &catalog, names),
      DiagnosticCode::InvalidQueryShape));
  for (auto d : {Dialect::PostgreSQL, Dialect::Oracle, Dialect::SQLServer, Dialect::SQLite})
    CHECK(has(*compile(d, "SHOW TABLES;"), DiagnosticCode::UnsupportedSyntax));
  success(*compile(Dialect::MariaDB, "SHOW TABLES;"));
  success(*compile(Dialect::OceanBase, "SHOW COLUMNS FROM t;"));
  success(*compile(Dialect::OceanBase, "SHOW RECYCLEBIN;"));
  success(*compile(Dialect::OceanBase,
      "ALTER SEQUENCE `test`.`new_sequence` INCREMENT BY 1 MINVALUE 1 MAXVALUE 9223372036854775807 CACHE 20 NOCYCLE;"));
  auto recovered = compile(Dialect::MySQL, "SHOW TABLES LIKE 1; SELECT 2;");
  CHECK(!recovered->ok()); CHECK(recovered->model.empty());
  CHECK(recovered->statements.size() == 1);
  CHECK(recovered->statements[0].kind == StatementKind::Select);
}
void groupingSetsAndBoundedExpansion() {
  MemoryCatalog catalog;TableDefinition table;table.name="t";table.columns={{"a",ValueType::Integer},{"b",ValueType::Integer},{"c",ValueType::Integer}};table.primaryKeyKnown=true;table.primaryKey={"a"};catalog.tables.push_back(table);
  for(auto d:{Dialect::PostgreSQL,Dialect::Oracle,Dialect::SQLServer}) {
    for(auto group:{"GROUPING SETS ((a,b),(a),())","ROLLUP(a,b)","CUBE(a,b)","a,GROUPING SETS((b),())","ROLLUP((a,b),c)","()"}) {
      auto sql=std::string("SELECT COUNT(*) FROM t GROUP BY ")+group+";";
      auto result=compile(d,sql);success(*result);CHECK(!result->model[0].groupingSets.empty());
      auto generated=generateSql(result->model,d);CHECK(generated.ok());success(*compile(d,generated.sql));
      CHECK(dumpModel(*result).find("groupingSets")!=std::string::npos);
    }
  }
  auto result=compile(Dialect::PostgreSQL,"SELECT a,b,COUNT(*),GROUPING(a,b) FROM t GROUP BY CUBE(a,b);",{},&catalog);success(*result);CHECK(result->model[0].groupingSets.size()==4);
  result=compile(Dialect::PostgreSQL,"SELECT COUNT(*) FROM t GROUP BY GROUPING SETS ((),());");success(*result);CHECK(result->model[0].groupingSets.size()==2);
  CHECK(!compile(Dialect::PostgreSQL,"SELECT c FROM t GROUP BY GROUPING SETS((a),());",{},&catalog)->ok());
  CHECK(!compile(Dialect::PostgreSQL,"SELECT GROUPING(c) FROM t GROUP BY CUBE(a,b);",{},&catalog)->ok());
  CHECK(!compile(Dialect::PostgreSQL,"SELECT GROUPING(1);")->ok());
  CHECK(!compile(Dialect::PostgreSQL,"SELECT a FROM t GROUP BY ();",{},&catalog)->ok());
  success(*compile(Dialect::PostgreSQL,"SELECT (a+1)*2,COUNT(*) FROM t GROUP BY (a+1)*2;",{},&catalog));
  success(*compile(Dialect::PostgreSQL,"SELECT COUNT(*) FROM t GROUP BY (SELECT 1);",{},&catalog));
  success(*compile(Dialect::PostgreSQL,"SELECT COUNT(*) FROM t GROUP BY (a)=1;",{},&catalog));
  success(*compile(Dialect::PostgreSQL,"SELECT COUNT(*) FROM t GROUP BY (a) IS NULL;",{},&catalog));
  result=compile(Dialect::MySQL,"SELECT a,b,COUNT(*),GROUPING(a,b) FROM t GROUP BY a,b WITH ROLLUP;",{},&catalog);success(*result);CHECK(result->model[0].groupingSets.size()==3);
  auto sql=generateSql(result->model,Dialect::MySQL);CHECK(sql.ok());CHECK(sql.sql.find("WITH ROLLUP")!=std::string::npos);success(*compile(Dialect::MySQL,sql.sql));
  CHECK(!compile(Dialect::SQLite,"SELECT COUNT(*) FROM t GROUP BY CUBE(a);")->ok());
  CHECK(has(*compile(Dialect::MySQL,"SELECT COUNT(*) FROM t GROUP BY GROUPING SETS((a),());"),DiagnosticCode::UnsupportedSyntax));
  CHECK(has(*compile(Dialect::MySQL,"SELECT COUNT(*) FROM t GROUP BY CUBE(a);"),DiagnosticCode::UnsupportedSyntax));
  LanguageOptions small;small.limits.groupingSets=3;
  CHECK(has(*compile(Dialect::PostgreSQL,"SELECT COUNT(*) FROM t GROUP BY CUBE(a,b);",small),DiagnosticCode::ResourceLimit));
  small.limits.groupingSets=256;small.limits.groupingReferences=3;
  CHECK(has(*compile(Dialect::PostgreSQL,"SELECT COUNT(*) FROM t GROUP BY CUBE(a,b,c);",small),DiagnosticCode::ResourceLimit));
  CHECK(has(*compile(Dialect::PostgreSQL,"SELECT COUNT(*) FROM t GROUP BY CUBE(a,b,c,d,e,f,g,h,i);"),DiagnosticCode::ResourceLimit));
}
void postgresCopyJson() {
  constexpr auto pg = Dialect::PostgreSQL;
  LanguageOptions current;
  current.postgresMajor = 19;
  auto older = current;
  older.postgresMajor = 18;
  const std::string source = "copy (select 1 as id, 'json' as force_array) to stdout "
                             "with (format json, force_array, encoding 'UTF8', header false);";
  const auto parsed = compile(pg, source, current);
  success(*parsed);
  const auto &copy = *parsed->model.front().copy;
  CHECK(copy.format == CopyFormat::Json && copy.forceArray == true && copy.direction == CopyDirection::To);
  CHECK(parsed->model.front().source && copy.header == CopyHeader::Disabled && copy.encoding == "UTF8");
  CHECK(parsed->source.slice(copy.formatOrigin) == "json");
  CHECK(parsed->source.slice(copy.forceArrayOrigin) == "force_array");
  CHECK(dumpModel(*parsed).find("\"forceArray\":true") != std::string::npos);
  const auto generated = generateSql(parsed->model, pg);
  CHECK(generated.ok() && generated.sql.find("FORCE_ARRAY TRUE") != std::string::npos);
  success(*compile(pg, generated.sql, current));
  FormatOptions format;
  format.language = current;
  const auto formatted = formatSql(pg, source, {}, format);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("FORMAT JSON, FORCE_ARRAY") != std::string::npos);
  CHECK(formatted.sql.find("'json' AS force_array") != std::string::npos);
  CHECK(formatSql(pg, formatted.sql, {}, format).sql == formatted.sql);
  success(*compile(pg, formatted.sql, current));
  CHECK(convertSql(pg, pg, source).ok());
  CHECK(!convertSql(pg, Dialect::SQLServer, source).ok());
  CHECK(!generateSql(parsed->model, Dialect::SQLServer).ok());
  const auto unavailable = compile(pg, source, older);
  CHECK(has(*unavailable, DiagnosticCode::UnsupportedVersion));
  CHECK(unavailable->source.slice(unavailable->diagnostics.front().range) == "json");
  auto yugabyte = current;
  yugabyte.extension = SqlExtension::YugabyteDb;
  CHECK(has(*compile(pg, source, yugabyte), DiagnosticCode::UnsupportedSyntax));
  ConversionOptions downgrade;
  downgrade.language = current;
  downgrade.targetLanguage = older;
  const auto rejected = convertSql(pg, pg, source, downgrade);
  CHECK(!rejected.ok() && rejected.sql.empty() && rejected.diagnostics.front().code == DiagnosticCode::UnsupportedVersion);
  CHECK(source.substr(rejected.diagnostics.front().range.begin, 4) == "json");

  const std::string noop = "COPY (SELECT 1 AS id) TO STDOUT WITH (FORMAT CSV, FORCE_ARRAY FALSE);";
  const auto preserved = convertSql(pg, pg, noop);
  CHECK(preserved.ok() && preserved.sql.find("FORCE_ARRAY FALSE") != std::string::npos);
  const auto compatible = convertSql(pg, pg, noop, downgrade);
  CHECK(compatible.ok() && compatible.sql.find("FORCE_ARRAY") == std::string::npos && compatible.changes.size() == 1);
  CHECK(compatible.changes.front().kind == ConversionChangeKind::CopyOption);
  success(*compile(pg, compatible.sql, older));
  CHECK(has(*compile(pg, noop, older), DiagnosticCode::UnsupportedVersion));
  success(*compile(pg, "COPY t (id, label) TO STDOUT WITH (FORCE_ARRAY ON, FORMAT 'json');", current));
  success(*compile(pg, "COPY t FROM STDIN WITH (FORMAT CSV, FORCE_ARRAY FALSE);", current));
  success(*compile(pg, "COPY (SELECT 1 AS id) TO STDOUT WITH (FORMAT CSV, FORCE_QUOTE (id));", current));
  for (const auto *invalid : {
         "COPY t FROM STDIN WITH (FORMAT JSON);",
         "COPY t TO STDOUT WITH (FORMAT CSV, FORCE_ARRAY);",
         "COPY t TO STDOUT WITH (FORMAT JSON, HEADER TRUE);",
         "COPY t TO STDOUT WITH (FORMAT JSON, FREEZE);",
         "COPY t TO STDOUT WITH (FORMAT JSON, DELIMITER ',');",
         "COPY t TO STDOUT WITH (FORMAT JSON, FORCE_ARRAY, FORCE_ARRAY FALSE);"})
    CHECK(has(*compile(pg, invalid, current), DiagnosticCode::InvalidQueryShape));
}
void postgresConflictSelect() {
  constexpr auto pg = Dialect::PostgreSQL;
  LanguageOptions language;
  language.postgresMajor = 19;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "public", "events", {{"id", ValueType::Integer}, {"label", ValueType::String}}});
  const NameResolutionContext names{"app", "public", pg};
  const std::string head = "INSERT INTO events AS e(id,label) VALUES (1,'candidate') ";
  const auto source = head + "ON CONFLICT(id) DO SELECT FOR NO KEY UPDATE "
      "WHERE e.label <> excluded.label RETURNING WITH (OLD AS before,NEW AS after) before.label,after.label;";
  const auto parsed = compile(pg, source, language, &catalog, names);
  success(*parsed);
  const auto &q = parsed->model.front();
  const auto &arm = q.conflicts.front();
  CHECK(arm.action == ConflictClause::Action::Select && arm.selectLock == RowLockStrength::NoKeyUpdate);
  CHECK(arm.incomingTable && arm.where && arm.assignments.empty() && q.returning.size() == 2);
  const auto &predicate = q.expressions.at(arm.where);
  const auto excluded = q.expressions.at(predicate.operands.at(1)).binding;
  CHECK(excluded && excluded->table == *arm.incomingTable);
  CHECK(dumpModel(*parsed).find("\"selectLock\":\"NO KEY UPDATE\"") != std::string::npos);
  const auto generated = generateSql(parsed->model, pg);
  CHECK(generated.ok() && generated.sql.find("DO SELECT FOR NO KEY UPDATE") != std::string::npos);
  success(*compile(pg, generated.sql, language, &catalog, names));
  const auto formatted = formatSql(pg, source, {});
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatted.sql.find("DO SELECT FOR NO KEY UPDATE") != std::string::npos);
  CHECK(formatSql(pg, formatted.sql, {}).sql == formatted.sql);
  success(*compile(pg, formatted.sql, language, &catalog, names));
  CHECK(convertSql(pg, pg, source).ok());
  CHECK(!convertSql(pg, Dialect::SQLite, source).ok());
  CHECK(!generateSql(parsed->model, Dialect::SQLite).ok());
  auto old = language;
  old.postgresMajor = 18;
  const auto unsupported = compile(pg, source, old, &catalog, names);
  CHECK(has(*unsupported, DiagnosticCode::UnsupportedVersion));
  CHECK(unsupported->source.slice(unsupported->diagnostics.front().range) == "SELECT");
  ConversionOptions downgrade;
  downgrade.targetLanguage = old;
  CHECK(!convertSql(pg, pg, source, downgrade).ok());

  for (const auto *lock : {"", " FOR UPDATE", " FOR SHARE", " FOR KEY SHARE"}) {
    success(*compile(pg, head + "ON CONFLICT ON CONSTRAINT events_pkey DO SELECT" + lock +
                     " RETURNING id;", language, &catalog, names));
  }
  for (const auto *invalid : {"ON CONFLICT DO SELECT RETURNING id;", "ON CONFLICT(id) DO SELECT;",
                             "ON CONFLICT(id) DO SELECT WHERE 1 RETURNING id;"})
    CHECK(has(*compile(pg, head + invalid, language, &catalog, names), DiagnosticCode::InvalidQueryShape));
  CHECK(!compile(pg, head + "ON CONFLICT(id) DO SELECT FOR UPDATE NOWAIT RETURNING id;", language)->ok());
  CHECK(has(*compile(pg, head + "ON CONFLICT(id) DO SELECT RETURNING excluded.id;", language, &catalog, names),
            DiagnosticCode::UnknownColumn));
}
void dialectWindowModifiers() {
  struct Example {
    Dialect dialect;
    const char *expression;
    WindowNullTreatment mode;
    std::optional<WindowValuePosition> position;
  };
  using Mode = WindowNullTreatment;
  using Position = WindowValuePosition;
  const Example examples[] = {
    {Dialect::Oracle, "FIRST_VALUE(v IGNORE NULLS) OVER (ORDER BY id)", Mode::Ignore, {}},
    {Dialect::Oracle, "LAST_VALUE(v RESPECT NULLS) OVER (ORDER BY id)", Mode::Respect, {}},
    {Dialect::Oracle, "FIRST_VALUE(COALESCE(v,0) IGNORE NULLS) OVER (ORDER BY id)", Mode::Ignore, {}},
    {Dialect::Oracle, "LAG(v) IGNORE NULLS OVER (ORDER BY id)", Mode::Ignore, {}},
    {Dialect::Oracle, "LEAD(v,0,-5) RESPECT NULLS OVER (ORDER BY id)", Mode::Respect, {}},
    {Dialect::Oracle, "NTH_VALUE(v,2) FROM LAST IGNORE NULLS OVER (ORDER BY id)", Mode::Ignore, Position::Last},
    {Dialect::Oracle, "NTH_VALUE(v,2) FROM FIRST RESPECT NULLS OVER (ORDER BY id)", Mode::Respect, Position::First},
    {Dialect::MySQL, "NTH_VALUE(v,2) FROM FIRST RESPECT NULLS OVER (ORDER BY id)", Mode::Respect, Position::First},
    {Dialect::MySQL, "LAG(v,0) RESPECT NULLS OVER (ORDER BY id)", Mode::Respect, {}},
    {Dialect::SQLServer, "FIRST_VALUE(v) IGNORE NULLS OVER (ORDER BY id)", Mode::Ignore, {}},
    {Dialect::SQLServer, "LAST_VALUE(v) RESPECT NULLS OVER (ORDER BY id)", Mode::Respect, {}},
    {Dialect::SQLServer, "LEAD(v,2) IGNORE NULLS OVER (ORDER BY id)", Mode::Ignore, {}},
  };
  for (const auto &example : examples) {
    const auto dialect = example.dialect;
    const auto sql = std::string("SELECT ") + example.expression + " FROM window_data";
    LanguageOptions language;
    language.sqlServerMajor = 16;
    const auto assertMode = [&](const Compilation &parsed) {
      success(parsed);
      const auto &window = projection(parsed);
      CHECK(window.windowNullTreatment && window.windowNullTreatment->mode == example.mode);
      CHECK(bool(window.windowValuePosition) == bool(example.position));
      if (example.position) CHECK(window.windowValuePosition->direction == *example.position);
      CHECK(!parsed.model.front().expressions.at(window.operands.front()).windowNullTreatment);
    };
    const auto parsed = compile(dialect, sql, language);
    assertMode(*parsed);
    const auto native = generateSql(parsed->model, dialect);
    CHECK(native.ok());
    assertMode(*compile(dialect, native.sql, language));
    FormatOptions formatting;
    formatting.language = language;
    const auto format = formatSql(dialect, sql, {}, formatting);
    CHECK(format.ok() && format.syntaxSupported);
    CHECK(formatSql(dialect, format.sql, {}, formatting).sql == format.sql);
    assertMode(*compile(dialect, format.sql, language));
    ConversionOptions conversion;
    conversion.language = language;
    const auto same = convertSql(dialect, dialect, sql, conversion);
    CHECK(same.ok());
    assertMode(*compile(dialect, same.sql, language));
    if (dialect == Dialect::SQLServer) {
      language.sqlServerMajor = 15;
      CHECK(has(*compile(dialect, sql, language), DiagnosticCode::UnsupportedVersion));
    }
  }
  for (const auto *bad : {
         "SELECT LEAD(v,0) IGNORE NULLS OVER (ORDER BY id) FROM t",
         "SELECT LEAD(v,-1) RESPECT NULLS OVER (ORDER BY id) FROM t"})
    CHECK(has(*compile(Dialect::Oracle, bad), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(Dialect::MySQL, "SELECT LAG(v) IGNORE NULLS OVER (ORDER BY id) FROM t"), DiagnosticCode::UnsupportedSyntax));
  CHECK(has(*compile(Dialect::MySQL, "SELECT NTH_VALUE(v,2) FROM LAST OVER (ORDER BY id) FROM t"), DiagnosticCode::UnsupportedSyntax));
  CHECK(has(*compile(Dialect::SQLServer, "SELECT FIRST_VALUE(v) IGNORE NULLS OVER () FROM t"), DiagnosticCode::InvalidQueryShape));
  CHECK(!compile(Dialect::Oracle, "SELECT FIRST_VALUE(v IGNORE NULLS) RESPECT NULLS OVER () FROM t")->ok());
  CHECK(!compile(Dialect::Oracle, "SELECT FIRST_VALUE(v IGNORE NULLS) FROM t")->ok());
  CHECK(!compile(Dialect::Oracle, "SELECT NTH_VALUE(v,2) IGNORE NULLS FROM LAST OVER () FROM t")->ok());
  LanguageOptions oceanbase;
  oceanbase.extension = SqlExtension::OceanBaseOracle;
  CHECK(has(*compile(Dialect::Oracle, "SELECT LAG(v) IGNORE NULLS OVER (ORDER BY id) FROM t", oceanbase),
            DiagnosticCode::UnsupportedSyntax));
}
void postgresWindowNullTreatments() {
  constexpr auto postgres = Dialect::PostgreSQL;
  LanguageOptions current;
  current.postgresMajor = 19;
  auto older = current;
  older.postgresMajor = 18;
  FormatOptions formatting;
  formatting.language = current;
  for (const auto *call : {
         "lead(v) ignore nulls over w",
         "lag(v, 1, -1) ignore nulls over (w rows unbounded preceding)",
         "first_value(v) ignore nulls over (w rows unbounded preceding exclude current row)",
         "last_value(v) respect nulls over w",
         "nth_value(v, 2) ignore nulls over w",
         "pg_catalog.\"lead\"(v) ignore nulls over w"}) {
    const auto sql = std::string("select ") + call +
        " from (values (1, 10), (2, null), (3, 30)) t(id,v) window w as (order by id)";
    const auto compiled = compile(postgres, sql, current);
    success(*compiled);
    const auto &window = projection(*compiled);
    CHECK(window.kind == ExprKind::Window && window.windowNullTreatment);
    CHECK(window.windowNullTreatment->mode == (sql.find("respect") == std::string::npos ?
          WindowNullTreatment::Ignore : WindowNullTreatment::Respect));
    CHECK(dumpAST(*compiled).find("\"windowNullTreatment\"") != std::string::npos);
    CHECK(dumpModel(*compiled).find("\"windowNullTreatment\"") != std::string::npos);
    const auto prior = compile(postgres, sql, older);
    CHECK(has(*prior, DiagnosticCode::UnsupportedVersion));
    const auto marker = prior->source.slice(prior->diagnostics.front().range);
    CHECK(marker == "ignore" || marker == "respect");
    const auto generated = generateSql(compiled->model, postgres);
    CHECK(generated.ok());
    const auto regenerated = compile(postgres, generated.sql, current);
    success(*regenerated);
    CHECK(projection(*regenerated).windowNullTreatment->mode == window.windowNullTreatment->mode);
    const auto formatted = formatSql(postgres, sql, {}, formatting);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    CHECK(formatSql(postgres, formatted.sql, {}, formatting).sql == formatted.sql);
    const auto formattedParsed = compile(postgres, formatted.sql, current);
    success(*formattedParsed);
    CHECK(projection(*formattedParsed).windowNullTreatment->mode == window.windowNullTreatment->mode);
    ConversionOptions conversion;
    conversion.language = current;
    CHECK(convertSql(postgres, postgres, sql, conversion).ok());
    conversion.targetLanguage = older;
    const auto downgraded = convertSql(postgres, postgres, sql, conversion);
    if (window.windowNullTreatment->mode == WindowNullTreatment::Respect) {
      CHECK(downgraded.ok() && downgraded.sql.find("RESPECT NULLS") == std::string::npos);
      CHECK(std::any_of(downgraded.changes.begin(), downgraded.changes.end(), [](const auto &change) {
        return change.kind == ConversionChangeKind::WindowNullTreatment;
      }));
      success(*compile(postgres, downgraded.sql, older));
    } else {
      CHECK(!downgraded.ok() && downgraded.sql.empty() &&
            downgraded.diagnostics.front().code == DiagnosticCode::UnsupportedVersion);
      CHECK(!generateSql(compiled->model, Dialect::MySQL).ok());
      CHECK(!convertSql(postgres, Dialect::MySQL, sql, conversion).ok());
    }
  }
  CHECK(has(*compile(postgres, "select sum(1) ignore nulls over ()", current), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(postgres, "select row_number() respect nulls over ()", current), DiagnosticCode::InvalidQueryShape));
  CHECK(!compile(postgres, "select lead(1) ignore nulls", current)->ok());
  CHECK(!compile(postgres, "select nth_value(1,2) from first ignore nulls over ()", current)->ok());
  success(*compile(postgres, "select abs(1) respect", current));
  auto compatibility = current;
  compatibility.extension = SqlExtension::YugabyteDb;
  CHECK(has(*compile(postgres, "select lead(1) ignore nulls over ()", compatibility), DiagnosticCode::UnsupportedSyntax));
}
void postgresGroupingQuantifier() {
  constexpr auto pg = Dialect::PostgreSQL;
  const std::string input = "SELECT a AS category, b, COUNT(*) FROM (VALUES (1,2),(1,3)) t(a,b) "
      "GROUP BY DISTINCT GROUPING SETS ((category,b),(b,t.a),(1,b),(a,a),(),());";
  const auto compiled = compile(pg, input);
  success(*compiled);
  const auto &q = compiled->model.front();
  CHECK(q.groupQuantifier && q.groupQuantifier->value == GroupingQuantifier::Distinct);
  CHECK(q.groupingSetMultiplicityResolved && q.groupingSets.size() == 3);
  CHECK(dumpAST(*compiled).find("\"groupQuantifier\":\"distinct\"") != std::string::npos);
  CHECK(q.groupingSets[0].size() == 2 && q.groupingSets[1].size() == 1 && q.groupingSets[2].empty());
  const auto generated = generateSql(compiled->model, pg);
  CHECK(generated.ok() && generated.sql.find("GROUP BY DISTINCT GROUPING SETS") != std::string::npos);
  success(*compile(pg, generated.sql));
  const auto formatted = formatSql(pg, input, {});
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatSql(pg, formatted.sql, {}).sql == formatted.sql);
  success(*compile(pg, formatted.sql));

  LanguageOptions older;
  older.postgresMajor = 13;
  const auto rejected = compile(pg, input, older);
  CHECK(has(*rejected, DiagnosticCode::UnsupportedVersion));
  CHECK(rejected->source.slice(rejected->diagnostics.front().range) == "DISTINCT");
  ConversionOptions downgrade;
  downgrade.targetLanguage = older;
  const auto converted = convertSql(pg, pg, input, downgrade);
  CHECK(converted.ok());
  CHECK(converted.sql.find("GROUP BY DISTINCT") == std::string::npos);
  CHECK(std::any_of(converted.changes.begin(), converted.changes.end(), [](const auto &change) {
    return change.kind == ConversionChangeKind::GroupingQuantifier;
  }));
  success(*compile(pg, converted.sql, older));
  const auto sqlServer = convertSql(pg, Dialect::SQLServer,
      "SELECT a,b FROM (VALUES (1,2),(1,3)) t(a,b) GROUP BY DISTINCT GROUPING SETS ((a,b),(b,a),(a),(),());");
  CHECK(sqlServer.ok());
  const auto target = compile(Dialect::SQLServer, sqlServer.sql);
  success(*target);
  CHECK(target->model.front().groupingSets.size() == 3);

  auto unresolved = compile(pg, "SELECT a+1 FROM t GROUP BY DISTINCT GROUPING SETS ((a+1),(a+1));");
  success(*unresolved);
  CHECK(!unresolved->model.front().groupingSetMultiplicityResolved);
  CHECK(generateSql(unresolved->model, pg).ok());
  CHECK(!convertSql(pg, pg, "SELECT a+1 FROM t GROUP BY DISTINCT GROUPING SETS ((a+1),(a+1));", downgrade).ok());
  auto all = compile(pg, "SELECT a FROM (VALUES (1)) t(a) GROUP BY ALL GROUPING SETS ((a),(a));");
  success(*all);
  CHECK(all->model.front().groupingSetMultiplicityResolved && all->model.front().groupingSets.size() == 2);
  CHECK(all->model.front().groupQuantifier->value == GroupingQuantifier::All);
  CHECK(!compile(pg, "SELECT a FROM (VALUES (1)) t(a) GROUP BY ALL;")->ok());
}
void operatorCatalogAndRoutineFacts() {
  using RK=RoutineKind;using FV=FunctionVolatility;
  CHECK(builtinOperator(Dialect::PostgreSQL,{"pg_catalog","sum"},{},1)->kind==RK::Aggregate);
  CHECK(!builtinOperator(Dialect::PostgreSQL,{"pg_catalog","SUM"},{false,true},1));
  CHECK(!builtinOperator(Dialect::PostgreSQL,{"pg_catalog","coalesce"},{},2));
  CHECK(!builtinOperator(Dialect::SQLite,{"date_add"},{},2));
  CHECK(has(*compile(Dialect::PostgreSQL,"SELECT lower(1,2);"),DiagnosticCode::RoutineArgumentCount));
  CHECK(has(*compile(Dialect::MySQL,"SELECT replace('a','b');"),DiagnosticCode::RoutineArgumentCount));
  CHECK(!builtinOperator(Dialect::PostgreSQL,{"app","sum"},{},1));
  CHECK(builtinOperator(Dialect::SQLite,{"max"},{},2)->kind==RK::Scalar);
  CHECK(builtinOperator(Dialect::SQLite,{"max"},{},1)->kind==RK::Aggregate);
  CHECK(projection(*compile(Dialect::SQLServer,"SELECT AVG(1); ")).type==ValueType::Integer);
  CHECK(projection(*compile(Dialect::PostgreSQL,"SELECT AVG(1); ")).type==ValueType::Decimal);
  MemoryCatalog catalog;TableDefinition table;table.name="t";table.columns={{"x",ValueType::Integer}};
  catalog.tables.push_back(table);
  RoutineDefinition f;f.name="own_total";f.minArguments=f.maxArguments=1;f.resultType=ValueType::Integer;
  f.kind=RK::Aggregate;f.volatility=FV::Immutable;catalog.routines.push_back(f);
  auto c=compile(Dialect::PostgreSQL,"SELECT own_total(x) FROM t;",{},&catalog);success(*c);
  CHECK(projection(*c).routineResolved);CHECK(projection(*c).routineKind==RK::Aggregate);
  CHECK(projection(*c).routineVolatility==FV::Immutable);
  CHECK(!compile(Dialect::PostgreSQL,"SELECT x,own_total(x) FROM t;",{},&catalog)->ok());
  CHECK(!compile(Dialect::PostgreSQL,"SELECT x FROM t WHERE own_total(x)>1;",{},&catalog)->ok());
  CHECK(!compile(Dialect::PostgreSQL,"SELECT own_total(own_total(x)) FROM t;",{},&catalog)->ok());
  success(*compile(Dialect::PostgreSQL,"SELECT own_total(x) OVER() FROM t;",{},&catalog));
  f.name="own_window";f.kind=RK::Window;catalog.routines.push_back(f);
  CHECK(!compile(Dialect::PostgreSQL,"SELECT own_window(x) FROM t;",{},&catalog)->ok());
  success(*compile(Dialect::PostgreSQL,"SELECT own_window(x) OVER() FROM t;",{},&catalog));
  f.name="own_total";f.kind=RK::Scalar;f.volatility=FV::Volatile;catalog.routines.push_back(f);
  c=compile(Dialect::PostgreSQL,"SELECT own_total(x) FROM t;",{},&catalog);success(*c);
  CHECK(projection(*c).routineKind==RK::Unknown);CHECK(projection(*c).routineVolatility==FV::Volatile);
  f.name="own_scalar";f.kind=RK::Scalar;catalog.routines.push_back(f);
  c=compile(Dialect::PostgreSQL,"SELECT own_scalar(x) FROM t;",{},&catalog);success(*c);
  CHECK(dumpModel(*c).find("volatile")!=std::string::npos);
}
void outputAliasScopes() {
  for(auto dialect:{Dialect::MySQL,Dialect::PostgreSQL,Dialect::SQLite}) {
    MemoryCatalog catalog; TableDefinition table;
    table.name="t"; table.columns={{"x",ValueType::Integer},{"g",ValueType::Integer}};
    catalog.tables.push_back(table);
    auto c=compile(dialect,"SELECT x+1 AS z FROM t GROUP BY z ORDER BY z;",{},&catalog);
    success(*c);
    const auto &q=c->model[0];
    CHECK(q.expressions.at(q.groupBy[0]).outputColumn==0);
    CHECK(q.expressions.at(q.orderBy[0].expression).outputColumn==0);
    c=compile(dialect,"SELECT x AS g FROM t GROUP BY g ORDER BY g;",{},&catalog);
    success(*c);
    const auto &collision=c->model[0];
    CHECK(!collision.expressions.at(collision.groupBy[0]).outputColumn);
    CHECK(collision.expressions.at(collision.groupBy[0]).binding.has_value());
    CHECK(collision.expressions.at(collision.orderBy[0].expression).outputColumn==0);
    CHECK(!compile(dialect,"SELECT SUM(x) AS z FROM t GROUP BY z;",{},&catalog)->ok());
    if(dialect==Dialect::MySQL || dialect==Dialect::SQLite) {
      success(*compile(dialect,"SELECT SUM(x) AS total FROM t HAVING total>1;",{},&catalog));
      CHECK(!compile(dialect,"SELECT ROW_NUMBER() OVER(ORDER BY x) AS rn FROM t HAVING rn>1;",{},&catalog)->ok());
    } else CHECK(has(*compile(dialect,"SELECT SUM(x) AS total FROM t HAVING total>1;",{},&catalog),DiagnosticCode::UnknownColumn));
  }
}
const SqlOutlineNode *outlineNode(const std::vector<SqlOutlineNode> &nodes,
                                  std::string_view prefix) {
  for (const auto &node : nodes) {
    if (node.label.compare(0, prefix.size(), prefix) == 0) return &node;
    if (auto *child = outlineNode(node.children, prefix)) return child;
  }
  return nullptr;
}

void sourceOutlineNavigatesNestedSql() {
  const std::string sql = u8"-- 数据 😀\n"
    "WITH recent AS (SELECT id FROM orders) "
    "SELECT r.id FROM recent r JOIN customers c ON r.id=c.id "
    "WHERE EXISTS (SELECT 1 FROM audit_log);\n"
    "CREATE TABLE owned (id INT, title VARCHAR(8), CONSTRAINT pk PRIMARY KEY(id));\n"
    "ALTER TABLE owned ADD COLUMN flag INT;\n"
    "DROP TABLE owned;";
  const auto outline = outlineSql(Dialect::PostgreSQL, sql);
  CHECK(!outline.partial && !outline.truncated && outline.roots.size() == 4);
  CHECK(outline.roots[0].range.begin == sql.find("WITH"));
  CHECK(outlineNode(outline.roots[0].children, "CTE recent"));
  CHECK(outlineNode(outline.roots[0].children, "JOIN customers"));
  CHECK(outlineNode(outline.roots[0].children, "SUBQUERY"));
  CHECK(outlineNode(outline.roots[1].children, "COLUMN title"));
  CHECK(outlineNode(outline.roots[1].children, "PRIMARY KEY pk"));
  CHECK(outlineNode(outline.roots[2].children, "ADD COLUMN flag"));
  CHECK(outline.roots.back().label == "DROP TABLE owned");
  CHECK(sql.substr(outline.roots.back().range.begin) == "DROP TABLE owned;");

  const std::string mysql =
      "DELIMITER $$\n"
      "CREATE PROCEDURE owned(IN p INT) BEGIN\n"
      "  DECLARE x INT DEFAULT 0;\n"
      "  DECLARE CONTINUE HANDLER FOR NOT FOUND SET x = 1;\n"
      "  IF p > 0 THEN SELECT '分号;' AS note; ELSE SET x = 2; END IF;\n"
      "END$$\nDELIMITER ;\nDROP TABLE owned;";
  const auto routine = outlineSql(Dialect::MySQL, mysql);
  CHECK(routine.roots.size() == 2 && !routine.truncated);
  CHECK(outlineNode(routine.roots[0].children, "HEADER"));
  CHECK(outlineNode(routine.roots[0].children, "PARAM p"));
  CHECK(outlineNode(routine.roots[0].children, "BODY"));
  CHECK(outlineNode(routine.roots[0].children, "DECLARE CONTINUE HANDLER"));
  CHECK(outlineNode(routine.roots[0].children, "IF p > 0"));
  auto *select = outlineNode(routine.roots[0].children, "SELECT '分号;'");
  CHECK(select && mysql.substr(select->range.begin, select->range.end - select->range.begin) ==
                     u8"SELECT '分号;' AS note;");
  CHECK(mysql.at(routine.roots[0].range.end) == '$');

  const std::string pg =
      "CREATE FUNCTION owned() RETURNS INT AS $runner$\n"
      "BEGIN RETURN 3; EXCEPTION WHEN OTHERS THEN RETURN 4; END;\n"
      "$runner$ LANGUAGE plpgsql;\nSELECT 2;";
  const auto function = outlineSql(Dialect::PostgreSQL, pg);
  CHECK(function.roots.size() == 2);
  auto *returned = outlineNode(function.roots[0].children, "RETURN 4");
  CHECK(returned && pg.substr(returned->range.begin, returned->range.end - returned->range.begin) == "RETURN 4;");
  CHECK(outlineNode(function.roots[0].children, "EXCEPTION"));
  CHECK(outlineNode(function.roots[0].children, "WHEN OTHERS"));

  const std::string oracle =
      "CREATE PACKAGE owned AS PROCEDURE save_value(p IN NUMBER); END owned;\n/\n"
      "CREATE OR REPLACE PACKAGE BODY owned AS\n"
      "  PROCEDURE save_value(p IN NUMBER) IS local_id NUMBER;\n"
      "  BEGIN IF p > 0 THEN local_id := p; ELSE NULL; END IF;\n"
      "  EXCEPTION WHEN OTHERS THEN NULL; END save_value;\n"
      "  FUNCTION get_value RETURN NUMBER IS BEGIN RETURN 1; END get_value;\n"
      "BEGIN NULL; END owned;\n/\nDROP PACKAGE BODY owned;";
  const auto package = outlineSql(Dialect::Oracle, oracle);
  CHECK(package.roots.size() == 3 && package.partial);
  CHECK(outlineNode(package.roots[0].children, "PARAM p"));
  CHECK(package.roots[1].label == "CREATE PACKAGE BODY owned");
  CHECK(outlineNode(package.roots[1].children, "PROCEDURE save_value"));
  CHECK(outlineNode(package.roots[1].children, "FUNCTION get_value"));
  CHECK(outlineNode(package.roots[1].children, "WHEN OTHERS"));
  CHECK(outlineNode(package.roots[1].children, "local_id := p"));
  CHECK(package.roots[2].label == "DROP PACKAGE BODY owned");
  CHECK(oracle.substr(package.roots[2].range.begin) == "DROP PACKAGE BODY owned;");

  const auto mariaPackage=outlineSql(Dialect::MariaDB,
      "CREATE DEFINER=\"fixture\"@\"localhost\" PACKAGE BODY `app`.`api` AS "
      "PROCEDURE run(p INT) AS BEGIN SELECT p; END run; END api;");
  CHECK(mariaPackage.roots.size()==1);
  CHECK(outlineNode(mariaPackage.roots[0].children,"PROCEDURE run"));
  const auto firebirdPackage=outlineSql(Dialect::Firebird,
      "CREATE PACKAGE BODY API AS BEGIN PROCEDURE run AS BEGIN END END");
  CHECK(firebirdPackage.roots.size()==1);
  CHECK(outlineNode(firebirdPackage.roots[0].children,"PROCEDURE run"));
  const auto gaussPackage=outlineSql(Dialect::PostgreSQL,
      "CREATE PACKAGE BODY api AS PROCEDURE run(p INT) AS BEGIN NULL; END run; BEGIN NULL; END api;");
  CHECK(gaussPackage.roots.size()==1);
  CHECK(outlineNode(gaussPackage.roots[0].children,"PROCEDURE run"));
  const std::string quotedPackageSql=
      "CREATE OR REPLACE NONEDITIONABLE PACKAGE BODY \"public\".\"API\" AS $quesail$\n"
      "PROCEDURE run(p INT) AS BEGIN NULL; END; BEGIN NULL; END;\n$quesail$;\nSELECT 2;";
  const auto quotedPackage=outlineSql(Dialect::PostgreSQL,quotedPackageSql);
  CHECK(quotedPackage.roots.size()==2);
  CHECK(quotedPackage.roots[0].label.find("PACKAGE BODY")!=std::string::npos);
  const auto* quotedMember=outlineNode(quotedPackage.roots[0].children,"PROCEDURE run");
  CHECK(quotedMember);
  CHECK(quotedPackageSql.substr(quotedMember->range.begin,quotedMember->range.end-quotedMember->range.begin).find("PROCEDURE run")==0);
  const auto qualifiedPackage=outlineSql(Dialect::Oracle,
      "CREATE OR REPLACE FORCE PACKAGE BODY APP.API AS PROCEDURE run(p INT) AS BEGIN NULL; END; BEGIN NULL; END APP.API;");
  CHECK(qualifiedPackage.roots.size()==1);
  CHECK(outlineNode(qualifiedPackage.roots[0].children,"PROCEDURE run"));

  const auto anonymous = outlineSql(Dialect::Oracle,
      "DECLARE value NUMBER := 2; BEGIN put_value(value); END;\n/\nSELECT 1 FROM DUAL;");
  CHECK(!anonymous.partial && anonymous.roots.size() == 2);
  CHECK(anonymous.roots[0].label == "PL/SQL block");
  CHECK(outlineNode(anonymous.roots[0].children, "put_value(value)"));
  CHECK(outlineNode(anonymous.roots[1].children, "FROM DUAL"));

  const auto trigger = outlineSql(Dialect::MySQL,
      "DELIMITER $$\nCREATE TRIGGER owned BEFORE INSERT ON src FOR EACH ROW "
      "BEGIN IF NEW.id > 10 THEN SET NEW.id = 10; END IF; END$$\nDELIMITER ;");
  CHECK(trigger.roots.size() == 1);
  CHECK(outlineNode(trigger.roots[0].children, "IF NEW.id"));
  CHECK(outlineNode(trigger.roots[0].children, "SET NEW.id"));
  const auto sqlite = outlineSql(Dialect::SQLite,
      "CREATE TRIGGER owned AFTER INSERT ON src BEGIN INSERT INTO log VALUES (NEW.id); END; SELECT 1;");
  CHECK(sqlite.roots.size() == 2 && !sqlite.partial);
  CHECK(outlineNode(sqlite.roots[0].children, "HEADER"));
  CHECK(outlineNode(sqlite.roots[0].children, "BODY"));
  CHECK(outlineNode(sqlite.roots[0].children, "INSERT INTO log"));
  const auto sqlServer = outlineSql(Dialect::SQLServer,
      "CREATE OR ALTER PROCEDURE dbo.owned AS BEGIN TRY SELECT 1; "
      "END TRY BEGIN CATCH THROW; END CATCH;\nGO\nDROP TABLE dbo.owned;");
  CHECK(sqlServer.roots.size() == 2);
  CHECK(outlineNode(sqlServer.roots[0].children, "TRY"));
  CHECK(outlineNode(sqlServer.roots[0].children, "CATCH"));
  CHECK(outlineNode(sqlServer.roots[0].children, "THROW;"));
  const auto bareSqlServer = outlineSql(Dialect::SQLServer,
      "CREATE PROC dbo.p AS SELECT 1; IF 1=1 SELECT 2 ELSE SELECT 3; "
      "SELECT 4;\nGO\nDROP TABLE dbo.items;");
  CHECK(bareSqlServer.roots.size() == 2);
  CHECK(outlineNode(bareSqlServer.roots[0].children, "SELECT 1"));
  const auto *tsqlIf = outlineNode(bareSqlServer.roots[0].children, "IF 1=1");
  CHECK(tsqlIf && outlineNode(tsqlIf->children, "SELECT 2"));
  CHECK(outlineNode(tsqlIf->children, "SELECT 3"));
  CHECK(outlineNode(bareSqlServer.roots[0].children, "SELECT 4"));
  const auto pgTrigger = outlineSql(Dialect::PostgreSQL,
      "CREATE TRIGGER owned AFTER INSERT ON src FOR EACH ROW EXECUTE FUNCTION notify_change();");
  CHECK(pgTrigger.roots.size() == 1);
  CHECK(outlineNode(pgTrigger.roots[0].children, "EXECUTE FUNCTION notify_change"));
  const auto incomplete = outlineSql(Dialect::PostgreSQL, "SELECT 1;\nSELECT (");
  CHECK(incomplete.roots.size() == 2 && incomplete.partial);
  LanguageOptions small;
  small.limits.nodes = 2;
  CHECK(outlineSql(Dialect::PostgreSQL, sql, small).truncated);
}

void sqlServerStatisticsDdl() {
  constexpr auto dialect = Dialect::SQLServer;
  const std::string input = "create statistics [active cards] on dbo.inventory (id, amount) "
      "where status IN (1, 2) and paid_at is not null with fullscan, auto_drop = on; "
      "drop statistics dbo.inventory.[active cards], warehouse..orders.old_stat;";
  const auto build = compile(dialect, input);
  success(*build);
  const auto &create = build->model.at(build->model.roots.front() - 1);
  const auto &drop = build->model.at(build->model.roots.back() - 1);
  CHECK(create.kind == StatementKind::SqlServerCreateStatistics && create.sqlServerCreateStatistics);
  const auto &statistics = *create.sqlServerCreateStatistics;
  CHECK(statistics.columns.size() == 2 && statistics.options.size() == 2);
  CHECK(create.expressions.at(statistics.filter).value == "AND");
  CHECK(drop.kind == StatementKind::SqlServerDropStatistics && drop.sqlServerDropStatistics.size() == 2);
  CHECK(drop.sqlServerDropStatistics.back().table[1].empty());
  const auto emitted = generateSql(build->model, dialect);
  CHECK(emitted.ok() && emitted.sql.find("[warehouse]..[orders].[old_stat]") != std::string::npos);
  success(*compile(dialect, emitted.sql));
  CHECK(!generateSql(build->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(dialect, input);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("DROP STATISTICS") != std::string::npos);
  CHECK(formatSql(dialect, formatted.sql).sql == formatted.sql);
}
void sqlServerUpdateStatistics() {
  const std::string sql = "update statistics [warehouse]..[inventory] ([ix_items], [ix_status]) "
      "with resample on partitions (1, 3 to 5), norecompute, maxdop = 4;";
  const auto parsed = compile(Dialect::SQLServer, sql);
  success(*parsed);
  const auto &model = parsed->model.at(parsed->model.roots.front() - 1);
  CHECK(model.kind == StatementKind::SqlServerUpdateStatistics);
  CHECK(model.sqlServerUpdateStatistics && model.sqlServerUpdateStatistics->options.size() == 3);
  CHECK(model.sqlServerUpdateStatistics->table.at(1).empty());
  const auto &ranges = std::get<SqlServerStatisticsPartitions>(model.sqlServerUpdateStatistics->options.front().value);
  CHECK(ranges.size() == 2 && ranges.at(1).second == 5);
  const auto emitted = generateSql(parsed->model, Dialect::SQLServer);
  CHECK(emitted.ok() && emitted.sql.find("[warehouse]..[inventory]") != std::string::npos);
  success(*compile(Dialect::SQLServer, emitted.sql));
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(Dialect::SQLServer, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("UPDATE STATISTICS") != std::string::npos);
  CHECK(formatSql(Dialect::SQLServer, formatted.sql).sql == formatted.sql);
}
void postgresStatistics() {
  const std::string sql = "create statistics public.metrics (mcv) on a, (b + 1) from public.events; "
      "alter statistics if exists public.metrics set statistics default; "
      "drop statistics public.metrics restrict;";
  const auto parsed = compile(Dialect::PostgreSQL, sql);
  success(*parsed);
  const auto &create = parsed->model.at(parsed->model.roots.front() - 1);
  CHECK(create.kind == StatementKind::PostgresStatistics && create.postgresStatistics);
  CHECK(create.postgresStatistics->elements.size() == 2);
  CHECK(create.postgresStatistics->kinds.front() == PostgresStatisticsKind::MostCommonValues);
  CHECK(parsed->model.roots.size() == 3);
  const auto emitted = generateSql(parsed->model, Dialect::PostgreSQL);
  CHECK(emitted.ok() && emitted.sql.find("CREATE STATISTICS") != std::string::npos);
  success(*compile(Dialect::PostgreSQL, emitted.sql));
  CHECK(!generateSql(parsed->model, Dialect::MySQL).ok());
  const auto formatted = formatSql(Dialect::PostgreSQL, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("CREATE STATISTICS") != std::string::npos);
  CHECK(formatSql(Dialect::PostgreSQL, formatted.sql).sql == formatted.sql);
  LanguageOptions options;
  options.postgresMajor = 13;
  CHECK(!compile(Dialect::PostgreSQL, "CREATE STATISTICS s ON (a + 1) FROM t;", options)->ok());
  options.postgresMajor = 15;
  CHECK(!compile(Dialect::PostgreSQL, "CREATE STATISTICS ON a, b FROM t;", options)->ok());
  options.postgresMajor = 16;
  success(*compile(Dialect::PostgreSQL, "CREATE STATISTICS ON a, b FROM t;", options));
  CHECK(!compile(Dialect::PostgreSQL, "ALTER STATISTICS s SET STATISTICS DEFAULT;", options)->ok());
}
void dorisWildcardReplacement() {
  const std::string sql = "select * except(id) replace('open' as STATUS) from (select 1 id, 0 status) s;";
  LanguageOptions language;
  language.extension = SqlExtension::Doris;
  language.describeQueryOutput = true;
  const auto parsed = compile(Dialect::MySQL, sql, language);
  success(*parsed);
  CHECK(parsed->queryOutput && parsed->queryOutput->columns.size() == 1);
  CHECK(parsed->queryOutput->columns.front().name == "STATUS");
  CHECK(parsed->queryOutput->columns.front().type == ValueType::String);
  const auto &projection = parsed->model.at(parsed->model.roots.front() - 1).projections.front();
  CHECK(projection.replacements.size() == 1);
  CHECK(!generateSql(parsed->model, Dialect::MySQL).ok());
  FormatOptions options;
  options.language = language;
  const auto formatted = formatSql(Dialect::MySQL, sql, {}, options);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("REPLACE (") != std::string::npos);
  CHECK(formatSql(Dialect::MySQL, formatted.sql, {}, options).sql == formatted.sql);
  success(*compile(Dialect::MySQL, formatted.sql, language));
}
void clickHouseTimeSeriesFill() {
  const std::string input = "select 1 as id, 2 as amount order by id with /* gap */ fill "
      "from 0 to 5 step 1 interpolate(amount as amount + 1);";
  LanguageOptions options;
  options.extension = SqlExtension::ClickHouse;
  const auto compiled = compile(Dialect::MySQL, input, options);
  success(*compiled);
  const auto &syntax = compiled->statements.front();
  CHECK(syntax.orderBy.front().clickHouseFill && syntax.clickHouseInterpolation);
  const auto &query = compiled->model.front();
  const auto &fill = query.orderBy.front().clickHouseFill;
  CHECK(fill && query.expressions.at(fill->step).value == "1");
  CHECK(compiled->source.slice(fill->fromKeyword) == "from");
  CHECK(query.clickHouseInterpolation && query.clickHouseInterpolation->items.size() == 1);
  const auto &item = query.clickHouseInterpolation->items.front();
  CHECK(query.expressions.at(item.target).outputColumn == 1);
  CHECK(query.expressions.at(item.expression).kind == ExprKind::Binary);
  CHECK(!generateSql(compiled->model, Dialect::PostgreSQL).ok());
  CHECK(!generateSql(compiled->model, Dialect::MySQL).ok());

  FormatOptions formatting;
  formatting.language = options;
  const auto formatted = formatSql(Dialect::MySQL, input, {}, formatting);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatted.sql.find("FILL FROM 0 TO 5 STEP 1") != std::string::npos);
  CHECK(formatted.sql.find("INTERPOLATE (amount AS amount + 1)") != std::string::npos);
  CHECK(formatSql(Dialect::MySQL, formatted.sql, {}, formatting).sql == formatted.sql);
  CHECK(!compile(Dialect::MySQL, input)->syntaxValid);
}
void sqlServerFullTextPredicates() {
  constexpr auto dialect = Dialect::SQLServer;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "dbo", "docs", {{"id", ValueType::Integer},
      {"title", ValueType::String}, {"body", ValueType::String}, {"attachment", ValueType::Binary}}});
  const auto datetime = catalogTypeFromText(dialect, "datetime2").value();
  catalog.tables.front().columns.push_back({"modified", ValueType::Unknown, std::make_shared<const SqlType>(datetime)});
  catalog.tables.push_back({"app", "dbo", "tags", {{"tag_id", ValueType::Integer}, {"caption", ValueType::String}}});
  const auto parse = [&](const std::string &sql) {
    return compile(dialect, sql, {}, &catalog, {"app", "dbo", dialect});
  };
  const auto input = "SELECT d.id FROM dbo.docs d WHERE NOT CONTAINS((d.title,d.body), N'a', LANGUAGE 0x409);";
  const auto parsed = parse(input);
  success(*parsed);
  const auto &q = parsed->model.front();
  const auto &call = q.expressions.at(q.expressions.at(q.where).operands.front());
  CHECK(call.sqlServerFullText->target == SqlServerFullTextTarget::Columns);
  CHECK(call.type == ValueType::Boolean && call.operands.size() == 3);
  CHECK(q.expressions.at(q.expressions.at(call.operands.front()).operands.back()).binding.has_value());
  CHECK(dumpAST(*parsed).find("\"sqlServerFullText\":{\"target\":\"columns\"}") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"sqlServerFullText\":{\"target\":\"columns\"}") != std::string::npos);
  for (const auto *sql : {
         input,
         "SELECT d.id FROM dbo.docs d WHERE FREETEXT(d.*, @@LANGUAGE, LANGUAGE @lcid);",
         "SELECT d.id FROM dbo.docs d WHERE CONTAINS(PROPERTY(attachment, N'Author''s Name'), N'fox');",
         "SELECT d.id FROM dbo.docs d WHERE FREETEXT((d.title), @query, LANGUAGE N'English');",
         "SELECT d.id FROM dbo.docs d JOIN dbo.tags t ON CONTAINS(d.title, @query);",
         "SELECT CASE WHEN CONTAINS(title, @search) THEN 1 ELSE 0 END FROM dbo.docs;"}) {
    const auto compilation = parse(sql);
    success(*compilation);
    const auto generated = generateSql(compilation->model, dialect);
    CHECK(generated.ok());
    success(*parse(generated.sql));
    CHECK(!generateSql(compilation->model, Dialect::PostgreSQL).ok());
    const auto formatted = formatSql(dialect, sql);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    success(*parse(formatted.sql));
    CHECK(formatSql(dialect, formatted.sql).sql == formatted.sql);
  }
  for (const auto *sql : {
         "SELECT id FROM docs WHERE CONTAINS(id, N'one');",
         "SELECT id FROM docs WHERE CONTAINS(modified, N'one');",
         "SELECT id FROM docs WHERE CONTAINS(title, N'one') = 1;",
         "SELECT ABS(CONTAINS(title, N'one')) FROM docs;",
         "SELECT CASE id WHEN CONTAINS(title, N'one') THEN 1 END FROM docs;",
         "SELECT d.id FROM docs d JOIN tags t ON CONTAINS((d.title,t.caption), N'one');"})
    CHECK(has(*parse(sql), DiagnosticCode::InvalidQueryShape));
  for (const auto *sql : {
         "SELECT id FROM docs WHERE CONTAINS(missing, N'one');",
         "SELECT id FROM docs d WHERE FREETEXT(missing.*, N'one');"})
    CHECK(has(*parse(sql), DiagnosticCode::UnknownColumn));
}

void yugabyteExplainProfiles() {
  constexpr auto pg = Dialect::PostgreSQL;
  const DialectProfile profile{pg, SqlExtension::YugabyteDb};
  LanguageOptions language;
  language.extension = profile.extension;
  language.nativeProductVersion = parseEngineVersion("2026.1.3.0");
  language.describeQueryOutput = true;
  const auto run = [&](const std::string &sql) { return compile(pg, sql, language); };
  const auto distributed = run("EXPLAIN (ANALYZE, DIST, DEBUG, FORMAT JSON) SELECT 1");
  success(*distributed);
  const auto &plan = *distributed->model.front().postgresExplain;
  CHECK(plan.analyze());
  CHECK(plan.enabled(PgExplainOptionKind::Dist));
  CHECK(plan.enabled(PgExplainOptionKind::Debug));
  CHECK(std::get<PgExplainFormat>(plan.options.back().value) == PgExplainFormat::Json);
  const auto emitted = generateSql(distributed->model, profile);
  CHECK(emitted.ok());
  success(*run(emitted.sql));
  CHECK(!generateSql(distributed->model, pg).ok());
  const auto disabled = run("EXPLAIN (ANALYZE OFF, DIST OFF) DELETE FROM items");
  success(*disabled);
  CHECK(!disabled->model.front().postgresExplain->analyze());
  CHECK(!disabled->model.front().postgresExplain->enabled(PgExplainOptionKind::Dist));
  CHECK(has(*run("EXPLAIN (DIST) SELECT 1"), DiagnosticCode::InvalidQueryShape));
  success(*run("EXPLAIN (BUFFERS) SELECT 1"));
  CHECK(!run("EXPLAIN (MEMORY) SELECT 1")->syntaxValid);
  CHECK(!run("EXPLAIN (GENERIC_PLAN) SELECT 1")->syntaxValid);
  CHECK(!compile(pg, "EXPLAIN (ANALYZE, DIST) SELECT 1")->syntaxValid);

  const std::string identified = "EXPLAIN (QUERYID, PLANID, FORMAT JSON) SELECT id+1 FROM public.items";
  const auto identifiers = run(identified);
  success(*identifiers);
  CHECK(identifiers->model.front().postgresExplain->enabled(PgExplainOptionKind::QueryIdentifier));
  const auto emittedIds = generateSql(identifiers->model, profile);
  CHECK(emittedIds.ok() && emittedIds.sql.find("SELECT id+1 FROM public.items;") != std::string::npos);
  auto older = language;
  older.nativeProductVersion = parseEngineVersion("2025.2.2.0");
  const auto rejected = compile(pg, identified, older);
  CHECK(has(*rejected, DiagnosticCode::UnsupportedVersion));
  CHECK(rejected->source.slice(rejected->diagnostics.front().range) == "QUERYID");
  ConversionOptions conversion;
  conversion.language = language;
  conversion.targetLanguage = language;
  CHECK(convertSql(pg, pg, identified, conversion).ok());
  conversion.targetLanguage = older;
  CHECK(!convertSql(pg, pg, identified, conversion).ok());
}
void yugabyteRowLockProfiles() {
  constexpr auto pg = Dialect::PostgreSQL;
  const DialectProfile profile{pg, SqlExtension::YugabyteDb};
  LanguageOptions language;
  language.extension = profile.extension;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "public", "items", {{"id", ValueType::Integer}}});
  catalog.tables.push_back({"app", "public", "groups", {{"id", ValueType::Integer}}});
  const auto run = [&](const std::string &sql) {
    return compile(pg, sql, language, &catalog, {"app", "public", pg});
  };
  const auto sql = "SELECT i.id FROM items i JOIN groups g ON i.id = g.id "
                   "FOR KEY SHARE OF g FOR UPDATE OF i SKIP LOCKED";
  const auto parsed = run(sql);
  success(*parsed);
  const auto &locks = parsed->model.front().rowLocks;
  CHECK(locks.size() == 2 && locks.front().strength == RowLockStrength::KeyShare);
  CHECK(locks.front().targets.front().front() == "g");
  CHECK(locks.back().wait == RowLockWait::SkipLocked);
  const auto emitted = generateSql(parsed->model, profile);
  CHECK(emitted.ok());
  success(*run(emitted.sql));
  CHECK(!generateSql(parsed->model, pg).ok());
  ConversionOptions conversion;
  conversion.language = language;
  conversion.targetLanguage = language;
  CHECK(convertSql(pg, pg, sql, conversion).ok());
  conversion.targetLanguage = LanguageOptions{};
  CHECK(!convertSql(pg, pg, sql, conversion).ok());
  const auto outerJoin = "SELECT i.id FROM items i LEFT JOIN groups g ON i.id = g.id FOR UPDATE OF ";
  success(*run(std::string(outerJoin) + "i"));
  CHECK(has(*run(std::string(outerJoin) + "g"), DiagnosticCode::InvalidQueryShape));
}
void yugabyteBuiltinRowTypes() {
  constexpr auto pg = Dialect::PostgreSQL;
  const DialectProfile profile{pg, SqlExtension::YugabyteDb};
  LanguageOptions language;
  language.extension = profile.extension;
  language.describeQueryOutput = true;
  language.nativeProductVersion = parseEngineVersion("2026.1.3.0");
  const auto run = [&](const std::string &sql) { return compile(pg, sql, language); };
  const auto servers = run("SELECT s.host, s.port, s.universe_uuid, s.ordinality "
                           "FROM pg_catalog.yb_servers() WITH ORDINALITY AS s");
  success(*servers);
  const auto &output = servers->queryOutput;
  CHECK(output && output->arityKnown && output->columns.size() == 4);
  CHECK(output->columns[0].type == ValueType::String);
  CHECK(output->columns[1].sqlType && output->columns[1].sqlType->bits == 64);
  CHECK(output->columns[3].sqlType && output->columns[3].sqlType->bits == 64);
  CHECK(servers->model.front().tables.front().definition->columns.size() == 11);
  const auto emitted = generateSql(servers->model, profile);
  CHECK(emitted.ok());
  success(*run(emitted.sql));
  CHECK(!generateSql(servers->model, pg).ok());
  const auto properties = run("SELECT p.num_tablets, p.is_colocated, p.tablegroup_oid "
                              "FROM yb_table_properties(table_oid => $1) AS p");
  success(*properties);
  CHECK(properties->queryOutput && properties->queryOutput->columns[1].type == ValueType::Boolean);
  CHECK(properties->queryOutput->columns[2].sqlType &&
        properties->queryOutput->columns[2].sqlType->opaqueName == std::vector<std::string>{"oid"});
  const auto scalar = run("SELECT yb_hash_code(42), yb_server_region(), yb_get_current_transaction()");
  success(*scalar);
  CHECK(scalar->queryOutput && scalar->queryOutput->columns.size() == 3);
  CHECK(scalar->queryOutput->columns[0].sqlType && scalar->queryOutput->columns[0].sqlType->bits == 32);
  CHECK(scalar->queryOutput->columns[1].sqlType && scalar->queryOutput->columns[1].sqlType->family == TypeFamily::VarCharacter);
  CHECK(scalar->queryOutput->columns[2].sqlType &&
        scalar->queryOutput->columns[2].sqlType->opaqueName == std::vector<std::string>{"uuid"});
  CHECK(!builtinOperator({pg, SqlExtension::None}, {"yb_servers"}, {}, 0));

  auto old = language;
  old.nativeProductVersion = parseEngineVersion("2.20.0.0");
  const std::string latestField = "SELECT s.universe_uuid FROM yb_servers() AS s";
  CHECK(has(*compile(pg, latestField, old), DiagnosticCode::UnknownColumn));
  ConversionOptions conversion;
  conversion.language = language;
  conversion.targetLanguage = language;
  CHECK(convertSql(pg, pg, latestField, conversion).ok());
  conversion.targetLanguage = old;
  CHECK(!convertSql(pg, pg, latestField, conversion).ok());
  CHECK(!convertSql(pg, pg, "SELECT * FROM yb_servers()", conversion).ok());
  auto unknownRelease = language;
  unknownRelease.nativeProductVersion.reset();
  const auto unknown = compile(pg, "SELECT * FROM yb_servers()", unknownRelease);
  success(*unknown);
  CHECK(!unknown->model.front().tables.front().definition->arityKnown);
}
void postgresCompositeFields() {
  constexpr auto pg = Dialect::PostgreSQL;
  LanguageOptions options;
  options.describeQueryOutput = true;
  const std::string sql =
      "SELECT (ROW(1, ARRAY[1, 5])).f2[2]::bigint AS n, (p).price "
      "FROM (SELECT 5::bigint AS price) AS p";
  const auto parsed = compile(pg, sql, options);
  success(*parsed);
  CHECK(parsed->queryOutput && parsed->queryOutput->columns.size() == 2);
  CHECK(parsed->queryOutput->columns[0].sqlType && parsed->queryOutput->columns[0].sqlType->bits == 64);
  CHECK(parsed->queryOutput->columns[1].name == "price");
  CHECK(parsed->queryOutput->columns[1].sqlType && parsed->queryOutput->columns[1].sqlType->bits == 64);
  CHECK(dumpModel(*parsed).find("composite-field") != std::string::npos);
  const auto emitted = generateSql(parsed->model, pg);
  CHECK(emitted.ok());
  success(*compile(pg, emitted.sql, options));
  CHECK(!convertSql(pg, Dialect::MySQL, sql).ok());

  options.extension = SqlExtension::YugabyteDb;
  const auto tableProperties = compile(pg, "SELECT (yb_table_properties($1)).num_tablets", options);
  success(*tableProperties);
  const auto &field = tableProperties->queryOutput->columns.front();
  CHECK(field.name == "num_tablets" && field.sqlType && field.sqlType->bits == 64);
  CHECK(has(*compile(pg, "SELECT (yb_table_properties($1)).undocumented_column", options),
            DiagnosticCode::UnknownColumn));
  const auto expanded = compile(pg, "SELECT (yb_table_properties($1)).* ORDER BY num_tablets, 5", options);
  success(*expanded);
  CHECK(expanded->queryOutput && expanded->queryOutput->columns.size() == 5);
  CHECK(expanded->queryOutput->columns.front().sqlType && expanded->queryOutput->columns.front().sqlType->bits == 64);
  const auto &order = expanded->model.front().expressions.at(expanded->model.front().orderBy.front().expression);
  CHECK(order.expandedOutputField == 1 && expanded->model.types.get(order.sqlType).bits == 64);
  const auto emittedExpansion = generateSql(expanded->model, DialectProfile{pg, SqlExtension::YugabyteDb});
  CHECK(emittedExpansion.ok() && emittedExpansion.sql.find(").*") != std::string::npos);
  success(*compile(pg, emittedExpansion.sql, options));
  const auto cte = compile(pg, "WITH r AS (SELECT (ROW(17::bigint, 'ok'::text)).*, TRUE AS visible) "
                               "SELECT f1, f2, visible FROM r", options);
  success(*cte);
  CHECK(cte->queryOutput && cte->queryOutput->columns[0].sqlType && cte->queryOutput->columns[0].sqlType->bits == 64);
}
void postgresDeclaredTypeContext() {
  constexpr auto pg = Dialect::PostgreSQL;
  LanguageOptions language;
  language.describeQueryOutput = true;
  const NameResolutionContext names{"app", "public", pg};
  ScriptContext script(pg, nullptr, names);
  const auto advance = [&](const std::string &sql) {
    const auto compiled = compile(pg, sql, language, &script, names);
    success(*compiled);
    for (const auto root : compiled->model.roots)
      CHECK(!script.observe(compiled->model, root));
  };
  advance("CREATE TYPE public.state AS ENUM ('New', 'Done', 'can''t')");
  advance("CREATE TYPE public.address AS (code BIGINT, city TEXT COLLATE \"C\")");
  const auto parsed = compile(pg, "SELECT (ROW(7, 'Shanghai')::address).code AS code, 'can''t'::state AS label",
                              language, &script, names);
  success(*parsed);
  CHECK(parsed->queryOutput && parsed->queryOutput->columns.front().sqlType &&
        parsed->queryOutput->columns.front().sqlType->bits == 64);
  CHECK(has(*compile(pg, "SELECT 'wrong'::state", language, &script, names), DiagnosticCode::InvalidQueryShape));
  advance("CREATE TABLE person (id INTEGER, home address)");
  const auto fromTable = compile(pg, "SELECT (p.home).city FROM person p", language, &script, names);
  success(*fromTable);
  CHECK(fromTable->queryOutput && fromTable->queryOutput->columns.front().type == ValueType::String);
  CHECK(has(*compile(pg, "SELECT (p.home).unknown_field FROM person p", language, &script, names),
            DiagnosticCode::UnknownColumn));
  advance("BEGIN; SAVEPOINT type_change");
  advance("DROP TYPE public.state");
  CHECK(!script.findPostgresType(names, {"state"}));
  advance("ROLLBACK TO SAVEPOINT type_change; COMMIT");
  CHECK(script.findPostgresType(names, {"state"}).has_value());
  const auto conversion = convertSql(pg, pg, "CREATE TYPE address AS (code BIGINT, city TEXT COLLATE \"C\");"
                                       "CREATE TYPE state AS ENUM ('can''t'); DROP TYPE IF EXISTS address, state RESTRICT;");
  CHECK(conversion.ok());
  CHECK(conversion.sql.find("'can''t'") != std::string::npos);
  CHECK(!convertSql(pg, Dialect::MySQL, "CREATE TYPE address AS (code bigint)").ok());

  advance("ALTER TYPE public.address ALTER ATTRIBUTE code TYPE smallint, ADD ATTRIBUTE apt integer");
  advance("ALTER TYPE public.address RENAME ATTRIBUTE apt TO unit");
  const auto modified = compile(pg, "SELECT (ROW(7, 'Shanghai', 1)::address).code",
                                language, &script, names);
  success(*modified);
  CHECK(modified->queryOutput->columns.front().sqlType->bits == 16);
  const auto record = script.findPostgresType(names, {"address"});
  CHECK(record->postgresType->composite->columns.back().name == "unit");

  advance("ALTER TYPE public.state ADD VALUE 'first' BEFORE 'New'");
  advance("ALTER TYPE public.state ADD VALUE IF NOT EXISTS 'New' AFTER 'missing'");
  advance("ALTER TYPE public.state RENAME VALUE 'Done' TO 'ready'");
  const auto labels = script.findPostgresType(names, {"state"});
  CHECK(labels->postgresType->enumeration->front().value == "first");
  CHECK(labels->postgresType->enumValues.count("ready"));
  CHECK(!labels->postgresType->enumValues.count("Done"));
  const auto emitted = convertSql(pg, pg, "ALTER TYPE address ALTER ATTRIBUTE code SET DATA TYPE smallint, "
                                    "DROP ATTRIBUTE IF EXISTS city CASCADE; ALTER TYPE state ADD VALUE 'A' AFTER ''");
  CHECK(emitted.ok() && emitted.sql.find("DROP ATTRIBUTE IF EXISTS") != std::string::npos);

  ConversionOptions yugabyte;
  yugabyte.language.extension = SqlExtension::YugabyteDb;
  yugabyte.language.nativeProductVersion = parseEngineVersion("2026.1.3.0");
  yugabyte.targetLanguage = yugabyte.language;
  auto transaction = convertSql(pg, pg, "CREATE TYPE state AS ENUM ('a'); BEGIN; "
      "ALTER TYPE state RENAME VALUE 'a' TO 'b'; ROLLBACK; SELECT 'b'::state;", yugabyte);
  CHECK(transaction.ok() && transaction.sql.find("ROLLBACK") != std::string::npos);
  auto legacy = yugabyte.language;
  legacy.nativeProductVersion = parseEngineVersion("2025.2.4.0");
  yugabyte.targetLanguage = legacy;
  auto downgrade = convertSql(pg, pg, "ALTER TYPE address DROP ATTRIBUTE city", yugabyte);
  CHECK(!downgrade.ok() && !downgrade.diagnostics.empty() &&
        downgrade.diagnostics.front().code == DiagnosticCode::UnsupportedVersion);

  advance("CREATE TYPE public.postal_info AS (\"Zip Code\" bigint)");
  advance("CREATE TYPE public.shipping_point AS (destination postal_info, history postal_info[])");
  const std::string definition =
      "CREATE FUNCTION shipped(p shipping_point) RETURNS bigint LANGUAGE plpgsql AS $$ "
      "DECLARE parcel shipping_point := p; old_value bigint; BEGIN "
      "old_value := $1.destination.\"Zip Code\"; "
      "parcel.destination.\"Zip Code\" := old_value + 1; "
      "RETURN (parcel.destination).\"Zip Code\" + parcel.history[1].\"Zip Code\"; END $$";
  const auto routine = compileRoutine(pg, definition, language, &script, names);
  CHECK(routine.ok());
  CHECK(routine.records.size() >= 2);
  ConversionOptions namedTypes;
  namedTypes.names = names;
  const auto generated = convertSql(pg, pg,
      "CREATE TYPE public.postal_info AS (\"Zip Code\" bigint); "
      "CREATE TYPE public.shipping_point AS (destination postal_info, history postal_info[]); " +
      definition + ";", namedTypes);
  CHECK(generated.ok() && generated.sql.find("\"Zip Code\"") != std::string::npos);
  namedTypes.language.extension = SqlExtension::YugabyteDb;
  namedTypes.targetLanguage = namedTypes.language;
  const auto generatedYugabyte = convertSql(pg, pg,
      "CREATE TYPE public.postal_info AS (\"Zip Code\" bigint); "
      "CREATE TYPE public.shipping_point AS (destination postal_info, history postal_info[]); " +
      definition + ";", namedTypes);
  CHECK(generatedYugabyte.ok() && generatedYugabyte.sql.find("\"Zip Code\"") != std::string::npos);
  const auto invalidAssignment = compileRoutine(pg,
      "DO $$ DECLARE parcel shipping_point; BEGIN parcel.destination.missing := 1; END $$",
      language, &script, names);
  CHECK(std::any_of(invalidAssignment.diagnostics.begin(), invalidAssignment.diagnostics.end(),
      [](const auto &diagnostic) { return diagnostic.code == DiagnosticCode::UnknownColumn; }));
  const auto invalidAccess = compileRoutine(pg,
      "CREATE FUNCTION absent_field(p shipping_point) RETURNS bigint LANGUAGE plpgsql AS "
      "$$ BEGIN RETURN (p.destination).missing; END $$", language, &script, names);
  CHECK(std::any_of(invalidAccess.diagnostics.begin(), invalidAccess.diagnostics.end(),
      [](const auto &diagnostic) { return diagnostic.code == DiagnosticCode::UnknownColumn; }));
}
void yugabyteTableLayout() {
  using Order = YugabyteIndexOrder;
  constexpr auto dialect = Dialect::PostgreSQL;
  LanguageOptions options;
  options.extension = SqlExtension::YugabyteDb;
  const auto sql = "create table sample (tenant int, stamp int, primary key (tenant desc nulls last, stamp)) "
                   "split at values ((9), (3, 2), (0, maxvalue));";
  const auto parsed = compile(dialect, sql, options);
  success(*parsed);
  const auto &ddl = *parsed->model.front().ddl;
  CHECK(ddl.yugabyteTableHasRangePrefix() && ddl.yugabyteSplitPoints.size() == 3);
  const auto &key = *ddl.yugabyteTablePrimaryKey();
  CHECK(key.yugabyteKeyOrder.front().order == Order::Descending);
  CHECK(key.yugabyteKeyOrder.front().nulls == "LAST");
  CHECK(key.yugabyteKeyOrder.back().order == Order::Implicit);
  CHECK(ddl.yugabyteSplitPoints.back().bounds.back().kind == YugabyteSplitBoundKind::Maximum);
  CHECK(dumpModel(*parsed).find("\"yugabyteKeyOrder\"") != std::string::npos);
  CHECK(!compile(dialect, sql)->ok());
  CHECK(!generateSql(parsed->model, dialect).ok());
  FormatOptions formatting;
  formatting.language = options;
  const auto formatted = formatSql(dialect, sql, FormatStyle{}, formatting);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatSql(dialect, formatted.sql, FormatStyle{}, formatting).sql == formatted.sql);
  success(*compile(dialect, formatted.sql, options));

  const auto hash = compile(dialect, "CREATE TABLE sample (client INT, key INT, stamp INT, "
                           "PRIMARY KEY ((client,key) HASH, stamp DESC)) SPLIT INTO 2 TABLETS", options);
  success(*hash);
  const auto &hashDdl = *hash->model.front().ddl;
  CHECK(!hashDdl.yugabyteTableHasRangePrefix() && hashDdl.tabletCount == 2);
  CHECK(hashDdl.yugabyteTablePrimaryKey()->yugabyteKeyOrder.front().hashGroupSize == 2);
  CHECK(hashDdl.yugabyteTablePrimaryKey()->yugabyteKeyOrder[1].order == Order::Hash);
}
void h2TypedTableSources() {
  constexpr auto dialect = Dialect::H2;
  LanguageOptions options;
  options.describeQueryOutput = true;
  const auto c = compile(dialect,
      "SELECT d.* FROM TABLE_DISTINCT(v INTEGER=(1,2), label VARCHAR(5)=ARRAY['a','b'], "
      "nested SMALLINT ARRAY[2]=ARRAY[ARRAY[1,2], ARRAY[3]]) d", options);
  success(*c);
  CHECK(c->queryOutput && c->queryOutput->columns.size() == 3);
  const auto &columns = c->queryOutput->columns;
  CHECK(columns[0].name == "V" && columns[0].sqlType->bits == 32);
  CHECK(columns[1].name == "LABEL" && columns[1].sqlType->length == 5);
  CHECK(columns[1].sqlType->nullability == Nullability::Nullable);
  CHECK(columns[1].sqlType->lengthUnit == LengthUnit::Utf16CodeUnits);
  CHECK(columns[2].sqlType->arrayDimensions == 1 && columns[2].sqlType->bits == 16);
  const auto &table = *c->model.front().tables.front().h2RowFunction;
  CHECK(table.kind == H2RowFunctionKind::TableDistinct && table.columns.size() == 3);
  CHECK(table.columns[2].type->h2ArrayCardinalities.front() == 2);
  CHECK(dumpAST(*c).find("\"h2ArrayCardinalities\":[2]") != std::string::npos);
  CHECK(dumpModel(*c).find("\"h2RowFunction\":{\"name\":\"TABLE_DISTINCT\"") != std::string::npos);
  const auto emitted = generateSql(c->model, dialect);
  CHECK(emitted.ok());
  success(*compile(dialect, emitted.sql));
  CHECK(!generateSql(c->model, Dialect::PostgreSQL).ok());
  const auto call = compile(dialect, "CALL TABLE(V INTEGER=ROW(1,2))", options);
  success(*call);
  CHECK(call->queryOutput && call->queryOutput->columns.front().name == "V");
  CHECK(call->model.front().h2TableCall && generateSql(call->model, dialect).sql.find("CALL TABLE(") == 0);
}

void h2RowFunctions() {
  constexpr auto h2 = Dialect::H2;
  for (const auto *sql : {
         "SELECT r.v FROM PUBLIC.SYSTEM_RANGE(5,1,-2) AS r(v);",
         "SELECT SYSTEM_RANGE.X FROM GENERATE_SERIES(1,2);",
         "SELECT u.n, u.word, u.ordinal FROM UNNEST(ARRAY[1,2], ARRAY['word']) "
         "WITH ORDINALITY AS u(n,word,ordinal);",
         "SELECT * FROM UNNEST(JSON '[1,null,2]') WITH ORDINALITY;",
         "SELECT * FROM UNNEST(ARRAY(SELECT X FROM SYSTEM_RANGE(1,3)));",
         "SELECT ARRAY[ARRAY[1,2], ARRAY[3]][2][1];"}) {
    const auto parsed = compile(h2, sql);
    success(*parsed);
    const auto generated = generateSql(parsed->model, h2);
    CHECK(generated.ok());
    CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
    success(*compile(h2, generated.sql));
    const auto formatted = formatSql(h2, sql);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    CHECK(formatSql(h2, formatted.sql).sql == formatted.sql);
    success(*compile(h2, formatted.sql));
  }
  auto typed = compile(h2, "SELECT u.c1,u.c2,u.nord FROM UNNEST(ARRAY[1,2], "
                           "ARRAY['word']) WITH ORDINALITY u");
  success(*typed);
  const auto &root = typed->model.front();
  const auto &table = root.tables.front();
  const auto &columns = table.definition->columns;
  CHECK(table.h2RowFunction->withOrdinality && columns.size() == 3);
  CHECK(columns[0].name == "C1" && columns[0].sqlType->bits == 32);
  CHECK(columns[1].name == "C2" && columns[1].sqlType->family == TypeFamily::VarCharacter);
  CHECK(columns[2].name == "NORD" && columns[2].sqlType->bits == 32);
  CHECK(projection(*typed, 0).binding);
  CHECK(typed->model.types.get(projection(*typed, 0).sqlType).nullability == Nullability::Nullable);
  CHECK(dumpModel(*typed).find("\"h2RowFunction\"") != std::string::npos);
  const auto nested = compile(h2, "SELECT u.c1 FROM UNNEST(ARRAY[ARRAY[1], ARRAY[2]]) u");
  success(*nested);
  CHECK(nested->model.types.get(projection(*nested).sqlType).arrayDimensions == 1);
  const auto sum = compile(h2, "SELECT * FROM UNNEST(ARRAY[SUM(1)])");
  CHECK(has(*sum, DiagnosticCode::InvalidQueryShape));
}
void h2Explain() {
  constexpr auto h2 = Dialect::H2;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "PUBLIC", "READINGS", {{"ID", ValueType::Integer},
      {"AMOUNT", ValueType::Integer}}});
  const NameResolutionContext names{"app", "PUBLIC", h2};
  struct Case { const char *sql; H2ExplainMode mode; StatementKind inner; };
  for (const auto &[sql, mode, inner] : {
           Case{"explain select amount from readings where id=1;", H2ExplainMode::Plain, StatementKind::Select},
           Case{"explain plan for values (17,18);", H2ExplainMode::PlanFor, StatementKind::Select},
           Case{"explain plan for (select amount from readings);", H2ExplainMode::PlanFor, StatementKind::Select},
           Case{"explain analyze table readings;", H2ExplainMode::Analyze, StatementKind::Select},
           Case{"explain analyze with t as (select amount from readings) select amount from t;",
                H2ExplainMode::Analyze, StatementKind::Select},
           Case{"explain analyze update readings set amount=amount+1;",
                H2ExplainMode::Analyze, StatementKind::Update},
           Case{"explain plan for delete from readings;", H2ExplainMode::PlanFor, StatementKind::Delete},
           Case{"explain plan for insert into readings values(1,17);", H2ExplainMode::PlanFor, StatementKind::Insert},
           Case{"explain analyze merge into readings key(id) values(1,17);",
                H2ExplainMode::Analyze, StatementKind::Merge}}) {
    const auto parsed = compile(h2, sql, {}, &catalog, names);
    success(*parsed);
    const auto &root = parsed->model.front();
    CHECK(root.kind == StatementKind::Explain && root.h2Explain == mode && root.source);
    CHECK(parsed->model.at(root.source - 1).kind == inner);
    const auto generated = generateSql(parsed->model, h2);
    CHECK(generated.ok());
    CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
    const auto regenerated = compile(h2, generated.sql, {}, &catalog, names);
    success(*regenerated);
    CHECK(regenerated->model.front().h2Explain == mode);
    CHECK(dumpModel(*parsed).find(mode == H2ExplainMode::Analyze ?
          "\"analyze\":true" : "\"analyze\":false") != std::string::npos);
    const auto formatted = formatSql(h2, sql);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    CHECK(formatSql(h2, formatted.sql).sql == formatted.sql);
    success(*compile(h2, formatted.sql, {}, &catalog, names));
  }
  for (const auto *sql : {"EXPLAIN PLAN SELECT 1", "EXPLAIN ANALYZE PLAN FOR SELECT 1",
                          "EXPLAIN (ANALYZE FALSE) SELECT 1", "EXPLAIN EXPLAIN SELECT 1",
                          "EXPLAIN CREATE TABLE unwanted(id INT)"}) {
    CHECK(!compile(h2, sql)->syntaxValid);
  }
  auto invalid = compile(h2, "EXPLAIN PLAN FOR SELECT unknown FROM readings", {}, &catalog, names);
  CHECK(invalid->syntaxValid && has(*invalid, DiagnosticCode::UnknownColumn));
}
void h2KeyedMerge() {
  using D = Dialect;
  CHECK(parseDialect("h2") == D::H2);
  const std::string input = "merge into PUBLIC.readings (id, \"amount\") key (id) values row(1, DEFAULT);";
  const auto compiled = compile(D::H2, input);
  success(*compiled);
  const auto &q = compiled->model.front();
  CHECK(q.kind == StatementKind::Merge && q.h2MergeKeys && q.h2MergeKeys->size() == 1);
  CHECK(q.h2MergeKeys->front() == "ID");
  CHECK(q.columns.size() == 2 && q.columns[1] == "amount");
  const auto emitted = generateSql(compiled->model, D::H2);
  CHECK(emitted.ok());
  CHECK(emitted.sql.find(" KEY (\"ID\")") != std::string::npos);
  success(*compile(D::H2, emitted.sql));
  CHECK(!generateSql(compiled->model, D::PostgreSQL).ok());
  const auto formatted = formatSql(D::H2, input);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("MERGE INTO") != std::string::npos);
  CHECK(formatSql(D::H2, formatted.sql).sql == formatted.sql);
  const auto select = compile(D::H2, "SELECT TOP (1 + 1) id FROM readings ORDER BY id;");
  success(*select);
  const auto page = generateSql(select->model, D::H2);
  CHECK(page.ok() && page.sql.find(" LIMIT ") != std::string::npos);
  success(*compile(D::H2, page.sql));
}
void duckDbListLambdas() {
  auto language = LanguageOptions{};
  language.extension = SqlExtension::DuckDb;
  constexpr auto pg = Dialect::PostgreSQL;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "main", "orders", {{"x", ValueType::Integer}, {"id", ValueType::Integer}}});
  const NameResolutionContext names{"app", "main", pg};
  const std::string sql = "SELECT list_transform([1,2], lambda X, i: X + x + i) AS v FROM orders;";
  const auto compiled = compile(pg, sql, language, &catalog, names);
  success(*compiled);
  const auto &query = compiled->model.front();
  const auto &call = query.expressions.at(query.projections.front().expression);
  CHECK(call.operands.size() == 2);
  const auto &lambda = query.expressions.at(call.operands.at(1));
  CHECK(lambda.kind == ExprKind::DuckDbLambda && lambda.duckDbLambda);
  CHECK(lambda.duckDbLambda->size() == 2 && lambda.duckDbLambda->front().name == "X");
  std::size_t captures = 0, parameters = 0, indices = 0;
  for (const auto &expr : query.expressions) {
    if (expr.kind != ExprKind::Name) continue;
    if (expr.duckDbLambdaSymbol) {
      ++parameters;
      if (expr.name == std::vector<std::string>{"i"}) {
        const auto &type = compiled->model.types.get(expr.sqlType);
        CHECK(type.family == TypeFamily::Integer && type.bits == 64);
        ++indices;
      }
    } else if (expr.binding) {
      CHECK(expr.name == std::vector<std::string>{"x"});
      ++captures;
    }
  }
  CHECK(captures == 1 && parameters == 2 && indices == 1);
  CHECK(compiled->model.types.get(call.sqlType).arrayDimensions == 1);
  CHECK(dumpModel(*compiled).find("\"lambdaParameters\":") != std::string::npos);
  CHECK(dumpAST(*compiled).find("\"lambdaSymbol\":") != std::string::npos);
  const auto generated = generateSql(compiled->model, pg);
  CHECK(generated.ok() && generated.sql.find("LAMBDA \"X\", \"i\":") != std::string::npos);
  success(*compile(pg, generated.sql, language, &catalog, names));
  CHECK(!generateSql(compiled->model, Dialect::MySQL).ok());
  CHECK(!compile(pg, sql)->syntaxValid);

  const auto qualified = compile(pg, "SELECT list_transform([1,2], lambda orders: orders.id) FROM orders;",
                                 language, &catalog, names);
  success(*qualified);
  CHECK(std::any_of(qualified->model.front().expressions.begin(), qualified->model.front().expressions.end(),
      [](const auto &expr) { return expr.binding && !expr.duckDbLambdaSymbol && expr.name.size() == 2; }));
  const auto aggregate = compile(pg, "SELECT list_transform([1,2], lambda x: SUM(x)) FROM orders;",
                                  language, &catalog, names);
  success(*aggregate);
  CHECK(std::any_of(aggregate->model.front().expressions.begin(), aggregate->model.front().expressions.end(),
      [](const auto &expr) { return expr.binding && !expr.duckDbLambdaSymbol && expr.name.size() == 1; }));
  CHECK(has(*compile(pg, "SELECT list_filter([1], lambda X,x: X=x);", language), DiagnosticCode::DuplicateAlias));
  CHECK(has(*compile(pg, "SELECT list_reduce([1,2], lambda x: x);", language), DiagnosticCode::RoutineArgumentCount));
  CHECK(has(*compile(pg, "SELECT list_transform([1], lambda x:(SELECT 1));", language), DiagnosticCode::InvalidQueryShape));
}
void duckDbColumnsSelectors() {
  constexpr auto dialect = Dialect::PostgreSQL;
  LanguageOptions language;
  language.extension = SqlExtension::DuckDb;
  language.describeQueryOutput = true;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "public", "sales",
      {{"id", ValueType::Integer}, {"a", ValueType::Integer}, {"b", ValueType::String}}});
  catalog.tables.push_back({"app", "public", "products",
      {{"id", ValueType::Integer}, {"a", ValueType::Integer}, {"c", ValueType::String}}});
  const auto parse = [&](std::string query) {
    return compile(dialect, std::move(query), language, &catalog, {"app", "public", dialect});
  };
  const auto names = [&](std::string query) {
    const auto compiled = parse(std::move(query));
    success(*compiled);
    CHECK(compiled->queryOutput && compiled->queryOutput->arityKnown);
    std::vector<std::string> output;
    for (const auto &column : compiled->queryOutput->columns) output.push_back(column.name);
    return output;
  };
  CHECK((names("SELECT COLUMNS(lambda name: name LIKE '%d' OR name = 'a') FROM sales") ==
         std::vector<std::string>{"id", "a"}));
  CHECK((names("SELECT COLUMNS(lambda name, i: i IN (2, 3)) FROM sales") ==
         std::vector<std::string>{"a", "b"}));
  CHECK((names("SELECT COLUMNS(lambda name, i: i % 2 = 1) AS 'picked_\\0' FROM sales") ==
         std::vector<std::string>{"picked_id", "picked_b"}));
  CHECK(has(*parse("SELECT COLUMNS(lambda n: n = 'missing') FROM sales"), DiagnosticCode::UnknownColumn));
  CHECK(has(*parse("SELECT COLUMNS(lambda n: id = 1) FROM sales"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*parse("SELECT COLUMNS(lambda n, i, extra: i = 1) FROM sales"), DiagnosticCode::RoutineArgumentCount));
  CHECK(has(*parse("SELECT COLUMNS(lambda n: [true]) FROM sales"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*parse("SELECT COLUMNS(lambda n: true)"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*parse("SELECT COLUMNS(lambda n: true) + COLUMNS(lambda n: true) FROM sales"),
            DiagnosticCode::InvalidQueryShape));
  const auto lambda = parse("SELECT COLUMNS(lambda name, i: regexp_matches(name, '[0-9]') OR i = 1) FROM sales");
  success(*lambda);
  CHECK(lambda->queryOutput && !lambda->queryOutput->arityKnown);
  CHECK(dumpAST(*lambda).find("\"duckDbColumns\":{\"selection\":\"lambda\"") != std::string::npos);
  CHECK(!generateSql(lambda->model, dialect).ok());
  const auto &scope = lambda->model.at(lambda->model.roots.front() - 1);
  for (const auto &expression : scope.expressions) {
    if (!expression.duckDbLambdaSymbol) continue;
    const auto &type = lambda->model.types.get(expression.sqlType);
    if (expression.name.front() == "name") CHECK(type.family == TypeFamily::String);
    else if (expression.name.front() == "i") CHECK(type.family == TypeFamily::Integer && type.bits == 64);
  }
  CHECK((names("SELECT COLUMNS(['b','a','B',]) FROM sales") == std::vector<std::string>{"a", "b"}));
  CHECK((names("SELECT COLUMNS((['a'])) FROM sales JOIN products USING (id)") == std::vector<std::string>{"a", "a"}));
  CHECK((names("SELECT COLUMNS('(?i)^(ID|B)$') FROM sales") == std::vector<std::string>{"id", "b"}));
  CHECK((names("SELECT COLUMNS(LOWER('A')) FROM sales") == std::vector<std::string>{"a"}));
  CHECK((names("SELECT COLUMNS('b' || '') FROM sales") == std::vector<std::string>{"b"}));
  CHECK((names("SELECT COLUMNS(s.* EXCLUDE a RENAME (b AS Note)) FROM sales s") ==
         std::vector<std::string>{"id", "Note"}));
  CHECK((names("SELECT q.* FROM (SELECT COLUMNS(['b','a']) AS alias FROM sales) q") ==
         std::vector<std::string>{"alias", "alias_1"}));
  CHECK((names("SELECT COLUMNS(* REPLACE (a+id AS a) RENAME (b AS Note)) AS 'prefix_\\0' FROM sales") ==
         std::vector<std::string>{"prefix_id", "prefix_\\0", "prefix_b"}));
  CHECK((names("SELECT COLUMNS(['a'])+COLUMNS(['a']), COUNT(COLUMNS(['b'])) FROM sales GROUP BY a") ==
         std::vector<std::string>{"a", "b"}));
  CHECK((names("UPDATE sales SET a=5 FROM products p WHERE sales.id=p.id RETURNING COLUMNS(*)") ==
         std::vector<std::string>{"id", "a", "b"}));
  CHECK((names("SELECT id FROM sales WHERE COLUMNS(['id','a']) > 0") == std::vector<std::string>{"id"}));
  CHECK(has(*parse("SELECT COLUMNS(['missing']) FROM sales"), DiagnosticCode::UnknownColumn));
  CHECK(has(*parse("SELECT COLUMNS('^(ID|A)$') FROM sales"), DiagnosticCode::UnknownColumn));
  CHECK(has(*parse("SELECT COLUMNS(s.*)+COLUMNS(S.*) FROM sales s"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*parse("SELECT COLUMNS(['a','id'])+COLUMNS(['id','a']) FROM sales"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*parse("SELECT 1 FROM sales HAVING COLUMNS(['a']) > 1"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*parse("SELECT COLUMNS([]) FROM sales"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*parse("SELECT COLUMNS(['a']) AS 'prefix_\\1' FROM sales"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*parse("SELECT (SELECT COLUMNS(['id','b']) FROM sales)"), DiagnosticCode::InvalidQueryShape));
  const auto opaque = parse("SELECT COLUMNS('(\\w+)(\\w)') AS '\\1' FROM sales");
  success(*opaque);
  CHECK(opaque->queryOutput && !opaque->queryOutput->arityKnown);
  CHECK(!generateSql(opaque->model, dialect).ok());
  const auto structured = parse("SELECT COLUMNS(* EXCLUDE b) FROM sales");
  success(*structured);
  CHECK(dumpAST(*structured).find("\"duckDbColumns\":{\"selection\":\"star\"") != std::string::npos);
  CHECK(dumpModel(*structured).find("\"duckDbColumns\":{\"selection\":\"star\"") != std::string::npos);
  FormatOptions formatting;
  formatting.language = language;
  const auto formatted = formatSql(dialect, "select columns(* exclude b rename(a as amount)) from sales", {}, formatting);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatSql(dialect, formatted.sql, {}, formatting).sql == formatted.sql);
  CHECK((names(formatted.sql) == std::vector<std::string>{"id", "amount"}));
}
void duckDbWildcardModifiers() {
  const auto dialect = Dialect::PostgreSQL;
  LanguageOptions language;
  language.extension = SqlExtension::DuckDb;
  language.describeQueryOutput = true;
  const std::string relations =
      "WITH s AS (SELECT 7 AS a, 1 AS id, 'north' AS b), p AS (SELECT 3 AS a, 1 AS id, 'apple' AS c) ";
  const auto names = [&](const std::string &query) {
    const auto compiled = compile(dialect, query, language);
    success(*compiled);
    CHECK(compiled->queryOutput);
    std::vector<std::string> columns;
    for (const auto &column : compiled->queryOutput->columns) columns.push_back(column.name);
    return columns;
  };
  CHECK((names(relations + "SELECT * EXCLUDE (s.id) FROM s RIGHT JOIN p USING (id);") ==
         std::vector<std::string>{"a", "b", "a", "id", "c"}));
  CHECK((names(relations + "SELECT * REPLACE (9 AS A) FROM s JOIN p USING (id);") ==
         std::vector<std::string>{"A", "id", "b", "c"}));
  CHECK((names(relations + "SELECT * RENAME (s.id AS KeyId) FROM s FULL JOIN p USING (id);") ==
         std::vector<std::string>{"a", "KeyId", "b", "a", "c"}));
  CHECK((names("SELECT * FROM (SELECT 1 AS a, 2 AS A, 3 AS a_1) AS t;") ==
         std::vector<std::string>{"a", "A_1", "a_1_1"}));
  const std::string input = relations + "select s.* exclude id replace (a + 1 as A) rename (b as Area) from s;";
  const auto compiled = compile(dialect, input, language);
  success(*compiled);
  const auto &root = compiled->model.at(compiled->model.roots.front() - 1);
  CHECK(root.projections.front().renames.front().target == "Area");
  CHECK(!generateSql(compiled->model, dialect).ok());
  FormatOptions formatting;
  formatting.language = language;
  const auto formatted = formatSql(dialect, input, {}, formatting);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatted.sql.find("RENAME (b AS Area)") != std::string::npos);
  CHECK(formatSql(dialect, formatted.sql, {}, formatting).sql == formatted.sql);
  CHECK((names(formatted.sql) == std::vector<std::string>{"A", "Area"}));
}
void postgresVirtualGeneratedColumns() {
  constexpr auto pg = Dialect::PostgreSQL;
  LanguageOptions modern, legacy, old;
  modern.postgresMajor = 18;
  legacy.postgresMajor = 17;
  old.postgresMajor = 11;
  const std::string sql =
      "create table readings (reading int not null, "
      "display_value int generated always as (reading + 1), "
      "stored_value int generated always as (reading * 2) stored, "
      "owner oid generated always as (readings.tableoid) virtual, "
      "check (display_value > 0)); "
      "select * from readings;";
  const auto result = compile(pg, sql, modern);
  success(*result);
  const auto &definitions = result->model.front().ddl->definitions;
  CHECK(definitions[1].generated && !definitions[1].stored);
  CHECK(definitions[2].generated && definitions[2].stored);
  CHECK(definitions[3].generated && !definitions[3].stored);
  const auto &selection = result->model.at(result->model.roots.back() - 1);
  CHECK(selection.tables.front().definition->columns[1].postgresGenerated == PostgresGeneratedStorage::Virtual);
  CHECK(selection.tables.front().definition->columns[2].postgresGenerated == PostgresGeneratedStorage::Stored);
  const auto generated = generateSql(result->model, pg);
  CHECK(generated.ok() && generated.sql.find(" VIRTUAL") != std::string::npos &&
        generated.sql.find(" STORED") != std::string::npos);
  success(*compile(pg, generated.sql, modern));
  FormatOptions formatOptions;
  formatOptions.language = modern;
  const auto formatted = formatSql(pg, sql, {}, formatOptions);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("VIRTUAL") != std::string::npos);
  CHECK(formatSql(pg, formatted.sql, {}, formatOptions).sql == formatted.sql);
  success(*compile(pg, formatted.sql, modern));
  CHECK(has(*compile(pg, sql, legacy), DiagnosticCode::UnsupportedVersion));
  const std::string stored = "CREATE TABLE readings(a int, b int GENERATED ALWAYS AS (a + 1) STORED);";
  success(*compile(pg, stored, legacy));
  CHECK(has(*compile(pg, stored, old), DiagnosticCode::UnsupportedVersion));
  ConversionOptions convert;
  convert.language = modern;
  convert.targetLanguage = legacy;
  const auto downgraded = convertSql(pg, pg, sql, convert);
  CHECK(!downgraded.ok() && downgraded.sql.empty() &&
        downgraded.diagnostics.front().code == DiagnosticCode::UnsupportedVersion);
  CHECK(convertSql(pg, pg, stored, convert).ok());
  CHECK(!convertSql(pg, Dialect::MySQL, sql, convert).ok());
  for (const auto *invalid : {
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (b + 1) VIRTUAL);",
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (a + 1), c int GENERATED ALWAYS AS (b + 1) STORED);",
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS ((SELECT a)) VIRTUAL);",
      "CREATE TABLE t(a int, b double precision GENERATED ALWAYS AS (random()) VIRTUAL);",
      "CREATE TABLE t(a int, b timestamp GENERATED ALWAYS AS (CURRENT_TIMESTAMP) STORED);",
      "CREATE TABLE t(a int, b timestamp GENERATED ALWAYS AS (pg_catalog.clock_timestamp()) VIRTUAL);",
      "CREATE TABLE t(a int, b tid GENERATED ALWAYS AS (ctid) VIRTUAL);",
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS ($1) VIRTUAL);",
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (DEFAULT) VIRTUAL);",
      "CREATE TABLE t(a int, b custom.d GENERATED ALWAYS AS (a + 1) VIRTUAL);",
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (custom.convert(a)) VIRTUAL);",
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (CAST(a AS custom.d)) VIRTUAL);",
      "CREATE TABLE t(a int, b int GENERATED BY DEFAULT AS (a + 1));",
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (a + 1) DEFAULT 1);",
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (a + 1) PRIMARY KEY);",
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (a + 1), UNIQUE (b));",
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (a + 1) REFERENCES p(id));",
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (a + 1)); CREATE INDEX ix ON t(a) INCLUDE(b);",
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (a + 1)); CREATE INDEX ix ON t(a) WHERE b>0;",
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (a + 1)); ALTER TABLE t ADD COLUMN c int GENERATED ALWAYS AS (b + 1);"})
    CHECK(!compile(pg, invalid, modern)->ok());
  success(*compile(pg, "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (custom.convert(a)) STORED);", modern));
  success(*compile(pg, "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (abs(a)) VIRTUAL NOT NULL);", modern));
  success(*compile(pg, "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (a + 1) STORED UNIQUE); "
                      "CREATE INDEX ix ON t(b);", modern));
}
void postgresGeneratedWrites() {
  constexpr auto pg = Dialect::PostgreSQL;
  LanguageOptions version;
  version.postgresMajor = 18;
  const std::string ddl = "CREATE TABLE readings(a int PRIMARY KEY, "
      "v int GENERATED ALWAYS AS (a + 1), s int GENERATED ALWAYS AS (a + 2) STORED); ";
  for (const auto *source : {
      "INSERT INTO readings VALUES (1);",
      "INSERT INTO readings(a,v,s) VALUES (1,DEFAULT,DEFAULT),(2,DEFAULT,DEFAULT);",
      "INSERT INTO readings(a) SELECT 3;",
      "INSERT INTO readings DEFAULT VALUES;",
      "UPDATE readings SET v=DEFAULT, s=DEFAULT;",
      "UPDATE readings SET (a,v,s) = (1,DEFAULT,DEFAULT);",
      "INSERT INTO readings(a) VALUES(1) ON CONFLICT(a) DO UPDATE SET s=DEFAULT;",
      "MERGE INTO readings r USING (VALUES(1)) t(id) ON r.a=t.id "
      "WHEN MATCHED THEN UPDATE SET v=DEFAULT "
      "WHEN NOT MATCHED THEN INSERT (a,v) VALUES (t.id,DEFAULT);"})
    success(*compile(pg, ddl + source, version));
  for (const auto *source : {
      "INSERT INTO readings VALUES (1, 9);",
      "INSERT INTO readings(a,v) VALUES (1,DEFAULT),(2,NULL);",
      "INSERT INTO readings OVERRIDING USER VALUE VALUES (1,2,DEFAULT);",
      "INSERT INTO readings(v) SELECT 1;",
      "INSERT INTO readings SELECT 1, 2;",
      "UPDATE readings SET v=NULL;",
      "UPDATE readings SET (a,s) = (1,9);",
      "UPDATE readings SET (a,v) = (SELECT 1,9);",
      "INSERT INTO readings(a) VALUES(1) ON CONFLICT(a) DO UPDATE SET s=99;",
      "MERGE INTO readings r USING (VALUES(1)) t(id) ON r.a=t.id WHEN MATCHED THEN UPDATE SET v=9;",
      "MERGE INTO readings r USING (VALUES(1)) t(id) ON r.a=t.id "
      "WHEN NOT MATCHED THEN INSERT (a,v) VALUES (t.id,9);"})
    CHECK(has(*compile(pg, ddl + source, version), DiagnosticCode::InvalidQueryShape));
  MemoryCatalog catalog;
  TableDefinition partial{"app", "public", "readings", {{"v", ValueType::Integer}}};
  partial.complete = partial.arityKnown = false;
  partial.columns.front().postgresGenerated = PostgresGeneratedStorage::Virtual;
  catalog.tables.push_back(std::move(partial));
  const NameResolutionContext context{"app", "public", pg};
  CHECK(has(*compile(pg, "INSERT INTO readings(v) VALUES (1);", version, &catalog, context),
            DiagnosticCode::InvalidQueryShape));
  success(*compile(pg, "INSERT INTO readings VALUES (1);", version, &catalog, context));
  success(*compile(pg, "UPDATE readings SET v=1;", version)); // No catalog proof.
}
void postgresAlterGenerationExpression() {
  constexpr auto pg = Dialect::PostgreSQL;
  LanguageOptions native;
  native.postgresMajor = 18;
  const std::string table =
      "CREATE TABLE t(a int, s int GENERATED ALWAYS AS (a+1) STORED, v int GENERATED ALWAYS AS (a+2)); ";
  const std::string set = "alter table t alter column s set expression as (a + 3);";
  const std::string drop = "ALTER TABLE t ALTER COLUMN s DROP EXPRESSION IF EXISTS;";
  const auto parsed = compile(pg, table + set + drop + "UPDATE t SET s = 99;", native);
  success(*parsed);
  const auto &action = parsed->model.at(parsed->model.roots[1] - 1).ddl->actions.front();
  CHECK(action.kind == AlterKind::SetGenerationExpression && action.value);
  const auto regenerated = generateSql(parsed->model, pg);
  CHECK(regenerated.ok());
  success(*compile(pg, regenerated.sql, native));
  FormatOptions formatter;
  formatter.language = native;
  const auto formatted = formatSql(pg, set, {}, formatter);
  CHECK(formatted.ok() && formatted.sql.find("SET EXPRESSION AS") != std::string::npos);
  CHECK(formatSql(pg, "select expression from t;", {}, formatter).sql.find("expression") != std::string::npos);
  for (const auto *valid : {
      "ALTER TABLE t ALTER COLUMN a DROP EXPRESSION IF EXISTS;",
      "ALTER TABLE t ALTER COLUMN v SET EXPRESSION AS (a + 4);",
      "ALTER TABLE t ADD COLUMN b int, ALTER COLUMN s SET EXPRESSION AS (b + 3);",
      "ALTER TABLE t ALTER COLUMN s DROP EXPRESSION, ALTER COLUMN v SET EXPRESSION AS (s + 5);",
      "ALTER TABLE t ADD COLUMN z int GENERATED ALWAYS AS (a + 1) STORED, ADD COLUMN later int;"})
    success(*compile(pg, table + valid, native));
  for (const auto *invalid : {
      "ALTER TABLE t ALTER COLUMN a SET EXPRESSION AS (42);",
      "ALTER TABLE t ALTER COLUMN s SET EXPRESSION AS (s + 1);",
      "ALTER TABLE t ALTER COLUMN s SET EXPRESSION AS (v + 1);",
      "ALTER TABLE t ALTER COLUMN v SET EXPRESSION AS (custom.convert(a));",
      "ALTER TABLE t ALTER COLUMN s SET EXPRESSION AS (random());",
      "ALTER TABLE t ALTER COLUMN s SET EXPRESSION AS ((SELECT 1));",
      "ALTER TABLE t ALTER COLUMN s SET EXPRESSION AS (SUM(a));",
      "ALTER TABLE t ALTER COLUMN a DROP EXPRESSION;",
      "ALTER TABLE t ALTER COLUMN s SET DEFAULT 1;",
      "ALTER TABLE t ALTER COLUMN v DROP DEFAULT;",
      "ALTER TABLE t ALTER COLUMN v DROP EXPRESSION IF EXISTS;"})
    CHECK(has(*compile(pg, table + invalid, native), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(pg, table + "ALTER TABLE t ALTER COLUMN missing DROP EXPRESSION IF EXISTS;", native),
            DiagnosticCode::UnknownColumn));
  CHECK(has(*compile(pg, table + "ALTER TABLE t ALTER COLUMN s SET EXPRESSION AS (missing + 1);", native),
            DiagnosticCode::UnknownColumn));
  CHECK(has(*compile(pg, table + "ALTER TABLE t ADD COLUMN z int GENERATED ALWAYS AS (later+1) STORED, ADD COLUMN later int;", native),
            DiagnosticCode::UnknownColumn));
  success(*compile(pg, set, native)); // Offline conversion allows unknown table shape.
  LanguageOptions older = native;
  older.postgresMajor = 16;
  CHECK(has(*compile(pg, set, older), DiagnosticCode::UnsupportedVersion));
  older.postgresMajor = 12;
  CHECK(has(*compile(pg, drop, older), DiagnosticCode::UnsupportedVersion));
  ConversionOptions convert;
  convert.language = native;
  convert.targetLanguage = older;
  CHECK(!convertSql(pg, pg, drop, convert).ok());
  CHECK(!convertSql(pg, Dialect::MySQL, set, convert).ok());
  convert.targetLanguage->postgresMajor = 17;
  CHECK(convertSql(pg, pg, set, convert).ok());
}
void oracleDirectDelete() {
  constexpr auto ora = Dialect::Oracle;
  LanguageOptions modern;
  modern.oracleMajor = 23;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "APP", "ITEMS", {{"ID", ValueType::Integer}, {"STATUS", ValueType::Integer}}});
  catalog.tables.push_back({"app", "APP", "RETIREMENTS", {{"ITEM_ID", ValueType::Integer}}});
  const NameResolutionContext names{"app", "APP", ora};
  const auto lower = [&](std::string sql, LanguageOptions language) {
    return compile(ora, std::move(sql), language, &catalog, names);
  };
  for (const auto *intro : {"FROM", "USING"}) {
    const auto sql = std::string("DELETE FROM ITEMS i ") + intro +
        " RETIREMENTS r WHERE i.ID = r.ITEM_ID AND i.STATUS > 0;";
    const auto parsed = lower(sql, modern);
    success(*parsed);
    const auto &write = parsed->model.front();
    CHECK(write.kind == StatementKind::Delete && write.targetTable == 0 &&
          write.sourceFrom && write.from != write.sourceFrom && write.tables.size() == 2);
    CHECK(write.tables[0].alias == "I" && write.tables[1].alias == "R");
    const auto &clause = write.expressions.at(write.where);
    const auto &match = write.expressions.at(clause.operands.front());
    CHECK(write.expressions.at(match.operands.front()).binding->table == 0);
    CHECK(write.expressions.at(match.operands.back()).binding->table == 1);
    const auto emitted = generateSql(parsed->model, ora);
    CHECK(emitted.ok());
    success(*lower(emitted.sql, modern));
    const auto formatted = formatSql(ora, sql);
    CHECK(formatted.sql.find(std::string("\n") + intro + " RETIREMENTS") != std::string::npos);
    success(*lower(formatted.sql, modern));
    auto legacy = modern;
    legacy.oracleMajor = 19;
    CHECK(has(*lower(sql, legacy), DiagnosticCode::UnsupportedVersion));
  }
  success(*lower("DELETE ITEMS i FROM RETIREMENTS r WHERE i.ID=r.ITEM_ID;", modern));
  CHECK(has(*lower("DELETE FROM ITEMS i USING RETIREMENTS r WHERE r.BAD=i.ID;", modern),
            DiagnosticCode::UnknownColumn));
  CHECK(!lower("DELETE FROM ITEMS AS i USING RETIREMENTS r WHERE r.ITEM_ID=i.ID;", modern)->ok());
  CHECK(!lower("DELETE FROM ITEMS i FROM ;", modern)->ok());
  modern.extension = SqlExtension::OceanBaseOracle;
  CHECK(has(*lower("DELETE FROM ITEMS i USING RETIREMENTS r WHERE r.ITEM_ID=i.ID;", modern),
            DiagnosticCode::UnsupportedSyntax));
}
void versionedSetOperators() {
  constexpr auto ora = Dialect::Oracle, ob = Dialect::OceanBase, ti = Dialect::TiDB, my = Dialect::MySQL;
  LanguageOptions modern;
  modern.oracleMajor = 23;
  const auto a = std::string("SELECT 1 FROM DUAL");
  const auto b = std::string("SELECT 2 FROM DUAL");
  for (const auto *op : {"EXCEPT", "EXCEPT ALL", "EXCEPT DISTINCT", "MINUS ALL", "INTERSECT ALL",
                         "INTERSECT DISTINCT", "UNION DISTINCT"}) {
    const auto query = compile(ora, a + " " + op + " " + b + ";", modern);
    success(*query);
    const auto generated = generateSql(query->model, ora);
    CHECK(generated.ok());
    success(*compile(ora, generated.sql, modern));
    const auto kind = query->model.front().setOperation->kind;
    CHECK((kind == SetKind::Except) == (std::string_view(op).find("EXCEPT") == 0 ||
                                       std::string_view(op).find("MINUS") == 0));
  }
  LanguageOptions older;
  older.oracleMajor = 19;
  success(*compile(ora, a + " MINUS " + b + ";", older));
  CHECK(has(*compile(ora, a + " EXCEPT " + b + ";", older), DiagnosticCode::UnsupportedVersion));
  CHECK(has(*compile(ora, a + " MINUS ALL " + b + ";", older), DiagnosticCode::UnsupportedVersion));
  LanguageOptions obOra = modern;
  obOra.extension = SqlExtension::OceanBaseOracle;
  CHECK(!compile(ora, a + " INTERSECT ALL " + b + ";", obOra)->ok());
  success(*compile(ora, a + " UNION SELECT NULL FROM DUAL;", modern));
  CHECK(has(*compile(ora, a + " MINUS SELECT 'not a number' FROM DUAL;", modern),
            DiagnosticCode::InvalidQueryShape));
  CHECK(!compile(ora, a + " UNION ALL DISTINCT " + b + ";", modern)->ok());
  CHECK(formatSql(ora, a + " minus all " + b).sql.find("MINUS ALL") != std::string::npos);
  for (const auto dialect : {ora, ob, my, ti}) {
    const std::string one = dialect == ora ? a : "SELECT 1";
    const std::string two = dialect == ora ? b : "SELECT 2";
    const auto query = compile(dialect, one + " UNION " + two + " INTERSECT " + two + ";");
    success(*query);
    const auto kind = query->model.front().setOperation->kind;
    CHECK(kind == (dialect == ora || dialect == ob ? SetKind::Intersect : SetKind::Union));
  }
  success(*compile(ob, "SELECT 1 MINUS SELECT 2;"));
  success(*compile(ob, "SELECT 1 UNION DISTINCT SELECT 2;"));
  CHECK(!compile(ob, "SELECT 1 EXCEPT DISTINCT SELECT 2;")->ok());
  CHECK(!compile(ob, "SELECT 1 INTERSECT ALL SELECT 2;")->ok());
  CHECK(!compile(ti, "SELECT 1 EXCEPT ALL SELECT 2;")->ok());
  success(*compile(ti, "SELECT 1 EXCEPT DISTINCT SELECT 2;"));
  LanguageOptions pre;
  pre.mySqlVersion = parseMySqlVersion("8.0.30");
  CHECK(has(*compile(my, "SELECT 1 EXCEPT SELECT 2;", pre), DiagnosticCode::UnsupportedVersion));
  success(*compile(my, "SELECT 1 UNION ALL SELECT 2;", pre));
  pre.mySqlVersion = parseMySqlVersion("8.0.31");
  success(*compile(my, "SELECT 1 INTERSECT ALL SELECT 2;", pre));
}
void db2RoutinePath() {
  constexpr auto db2 = Dialect::Db2;
  struct VerifiedCatalog final : CatalogSnapshot {
    MemoryCatalog entries;
    bool systemComplete = true;
    std::optional<TableDefinition> findTable(const NameResolutionContext &context,
                                             const std::vector<std::string> &name) const override {
      return entries.findTable(context, name);
    }
    std::vector<RoutineDefinition> findRoutines(const NameResolutionContext &context,
                                                 const std::vector<std::string> &name,
                                                 bool procedure) const override {
      return entries.findRoutines(context, name, procedure);
    }
    bool routineLookupComplete(const NameResolutionContext &, const std::vector<std::string> &name,
                               bool) const override {
      return name.size() == 2 && (name.front() != "SYSIBM" || systemComplete);
    }
  } catalog;
  catalog.entries.tables.push_back({"app", "BASE", "ITEM", {{"ID", ValueType::Integer}}});
  catalog.entries.routines.push_back({"app", "SALES", "REPRICE", 1, 1, false, false, ValueType::Decimal, RoutineKind::Scalar});
  catalog.entries.routines.push_back({"app", "LEGACY", "REPRICE", 2, 2, false, false, ValueType::String, RoutineKind::Scalar});
  catalog.entries.routines.push_back({"app", "SYSIBM", "SYSTEM_EXACT", 0, 0, false, false, ValueType::Integer, RoutineKind::Scalar});
  const NameResolutionContext names{"app", "BASE", db2};
  const auto compileHere = [&](const std::string &sql) { return compile(db2, sql, {}, &catalog, names); };
  const std::string sql =
      "set current path = SALES, 'MiXeD ', \"With,Comma\"; "
      "set current_path = current path, LEGACY; "
      "SELECT id, reprice(1), system_exact(), current package path FROM item; "
      "ROLLBACK; VALUES CURRENT PATH;";
  const auto parsed = compileHere(sql);
  success(*parsed);
  const auto &query = parsed->model.at(parsed->model.roots.at(2) - 1);
  const auto &afterRollback = parsed->model.at(parsed->model.roots.back() - 1);
  CHECK(afterRollback.context.db2RoutinePath == query.context.db2RoutinePath);
  CHECK(!afterRollback.catalogChecked);
  CHECK(query.context.schema == "BASE" && query.context.db2RoutinePath);
  CHECK((*query.context.db2RoutinePath == std::vector<std::string>{"SALES", "MiXeD", "With,Comma", "LEGACY"}));
  CHECK(query.expressions.at(query.projections[1].expression).routineSchema == "SALES");
  CHECK(query.expressions.at(query.projections[2].expression).routineSchema == "SYSIBM");
  const auto &packagePath = query.expressions.at(query.projections[3].expression);
  CHECK(packagePath.kind == ExprKind::Db2SpecialRegister && parsed->model.types.get(packagePath.sqlType).length == 4096);
  CHECK(dumpAST(*parsed).find("\"db2SetPath\"") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"db2RoutinePath\"") != std::string::npos);
  const auto output = generateSql(parsed->model, db2);
  CHECK(output.ok() && output.sql.find("SET PATH =") != std::string::npos &&
        output.sql.find("CURRENT PACKAGE PATH") != std::string::npos);
  success(*compileHere(output.sql));
  CHECK(!convertSql(db2, Dialect::PostgreSQL, "SET PATH = sales;").ok());
  CHECK(formatSql(db2, "set current_path = sales, system path;").sql.find("SYSTEM PATH") != std::string::npos);
  const auto runtime = compileHere("SET PATH = sales, USER; SET PATH = :dynamic_schema, CURRENT PACKAGE PATH; "
      "SELECT reprice(1,2,3) FROM item;");
  success(*runtime);
  CHECK(!runtime->model.at(runtime->model.roots.back() - 1).context.db2RoutinePath);
  CHECK(generateSql(runtime->model, db2).sql.find(":dynamic_schema") != std::string::npos);

  for (const auto *invalid : {"SET PATH = sales, SALES;", "SET PATH = a, 'A ';", "SET PATH = SYSPUBLIC;",
                             "SET PATH = SYSTEM PATH, SYSFUN;", "SET PATH = sales; SET PATH = CURRENT_PATH, sales;",
                             "SET PATH = USER, 'ALL', 'ALL';", "SET PATH = '  ';", "SET PATH = '';"} )
    CHECK(has(*compileHere(invalid), DiagnosticCode::InvalidQueryShape));
  std::string wide = "SET PATH = ";
  for (int i = 0; i < 16; ++i) {
    if (i) wide += ", ";
    wide += "'" + std::to_string(i) + std::string(125, 'A') + "'";
  }
  CHECK(has(*compileHere(wide + ";"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compileHere("SET PATH = sales; SELECT reprice(1,2) FROM item;"), DiagnosticCode::RoutineArgumentCount));
  CHECK(has(*compileHere("SET PATH = legacy; SELECT not_on_path() FROM item;"), DiagnosticCode::UnknownRoutine));
  success(*compileHere("SET PATH = sales; SELECT legacy.reprice(1,2), ABS(4) FROM item;"));
  catalog.systemComplete = false;
  success(*compileHere("SET PATH = sales; SELECT reprice(1,2), not_on_path() FROM item;"));
}
void db2SpecialRegisters() {
  constexpr auto d = Dialect::Db2;
  const std::string source =
      "select current schema, current_sqlid_alias.current_schema, current sqlid, "
      "current timestamp(12), CURRENT_TIMESTAMP, CURRENT_TIME, CURRENT DATE, "
      "current function path, current isolation, current server, current member, SESSION_USER "
      "from current_sqlid_alias;";
  const auto parsed = compile(d, source);
  success(*parsed);
  CHECK(projection(*parsed).kind == ExprKind::Db2SpecialRegister && projection(*parsed).value == "CURRENT SCHEMA");
  CHECK(projection(*parsed, 1).kind == ExprKind::Name);
  CHECK(projection(*parsed, 2).value == projection(*parsed).value);
  const auto type = [&](std::size_t index) -> const SqlType & {
    return parsed->model.types.get(projection(*parsed, index).sqlType);
  };
  CHECK(type(0).family == TypeFamily::VarCharacter && type(0).length == 128 &&
        type(0).nullability == Nullability::NotNull);
  CHECK(type(3).family == TypeFamily::Timestamp && type(3).precision == 12 &&
        type(3).timeZone == TimeZoneKind::Without);
  CHECK(type(4).precision == 6 && type(5).family == TypeFamily::Time && type(5).precision == 0);
  CHECK(type(6).family == TypeFamily::Date);
  CHECK(type(7).length == 2048 && type(8).length == 2 && type(8).family == TypeFamily::Character);
  CHECK(type(9).length == 18 && type(10).bits == 32 && type(11).length == 128);
  CHECK(dumpAST(*parsed).find("\"db2SpecialRegister\"") != std::string::npos);
  const auto output = generateSql(parsed->model, d);
  CHECK(output.ok() && output.sql.find("CURRENT TIMESTAMP(12)") != std::string::npos &&
        output.sql.find("CURRENT PATH") != std::string::npos);
  success(*compile(d, output.sql));
  const auto format = formatSql(d, source);
  CHECK(format.ok() && format.syntaxSupported && format.sql.find("CURRENT SERVER") != std::string::npos);
  CHECK(formatSql(d, format.sql).sql == format.sql);
  CHECK(convertSql(d, d, source).ok());
  CHECK(!convertSql(d, Dialect::PostgreSQL, source).ok());
  success(*compile(d, "VALUES CURRENT SCHEMA;"));
  success(*compile(d, "VALUES CURRENT TIMESTAMP(0), CURRENT TIMESTAMP(1);"));
  for (const auto *sql : {"VALUES CURRENT TIMESTAMP(13);", "VALUES CURRENT TIMESTAMP(-1);",
       "VALUES CURRENT TIMESTAMP(1.0);", "VALUES CURRENT TIMESTAMP(?);",
       "VALUES CURRENT TIMESTAMP(1,2);", "VALUES CURRENT DATE();",
       "VALUES CURRENT SCHEMA(1);", "VALUES CURRENT FOO;"})
    CHECK(!compile(d, sql)->ok());
}
void db2SetSchema() {
  constexpr auto d = Dialect::Db2;
  MemoryCatalog catalog;
  catalog.tables = {
      {"APP", "SALES", "ORDERS", {{"SALES_ID", ValueType::Integer}}},
      {"APP", "Audit", "ORDERS", {{"AUDIT_ID", ValueType::String}}}};
  catalog.routines = {{"APP", "SALES", "AMOUNT_OF", 1, 1, false, false, ValueType::Integer}};
  const auto parse = [&](std::string sql) {
    return compile(d, std::move(sql), {}, &catalog, {"APP", "SALES", d});
  };
  const std::string source = R"(set current sqlid = 'Audit';
select audit_id, sales.amount_of(1), amount_of(1) from orders;
commit work;
select audit_id from orders;
rollback;
set schema=sales;
select sales_id from orders;)";
  const auto result = parse(source);
  success(*result);
  const auto root = [&](std::size_t position) -> const ModelStatement & {
    return result->model.at(result->model.roots[position] - 1);
  };
  CHECK(root(0).kind == StatementKind::Db2SetSchema);
  CHECK(root(0).transactionEffect == TransactionEffect::NonTransactionalWithoutCommit);
  CHECK(root(0).db2Schema->kind == Db2SchemaValueKind::String && root(0).db2Schema->value == "Audit");
  CHECK(root(1).context.schema == "Audit" && root(1).expressions[root(1).projections[0].expression].binding);
  CHECK(root(1).expressions[root(1).projections[1].expression].routineResolved);
  CHECK(!root(1).expressions[root(1).projections[2].expression].routineResolved);
  CHECK(root(3).context.schema == "Audit" && root(3).expressions[root(3).projections[0].expression].binding);
  CHECK(root(4).context.schema == "Audit");
  CHECK(root(6).context.schema == "SALES");
  CHECK(dumpAST(*result).find("\"db2Schema\"") != std::string::npos);
  CHECK(dumpModel(*result).find("\"db2Schema\"") != std::string::npos);
  const auto nativeSql = generateSql(result->model, d);
  CHECK(nativeSql.ok() && nativeSql.sql.find("SET SCHEMA = 'Audit'") != std::string::npos);
  success(*parse(nativeSql.sql));
  const auto formatted = formatSql(d, source);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("SET CURRENT SQLID") != std::string::npos);
  CHECK(formatSql(d, formatted.sql).sql == formatted.sql);
  success(*parse(formatted.sql));
  CHECK(convertSql(d, d, source).ok());
  CHECK(!convertSql(d, Dialect::Oracle, source).ok());
  CHECK(has(*parse("SET SCHEMA 'Audit'; SELECT sales_id FROM orders;"), DiagnosticCode::UnknownColumn));
  CHECK(has(*parse("SET SCHEMA USER; SELECT missing FROM sales.orders;"), DiagnosticCode::UnknownColumn));
  const auto unknown = parse("SET SCHEMA :host_schema; SELECT missing FROM orders; "
      "WITH local(id) AS (VALUES 3) SELECT id FROM local;");
  success(*unknown);
  CHECK(unknown->model.at(unknown->model.roots[1] - 1).context.db2SchemaUnknown);
  const auto unknownSql = generateSql(unknown->model, d);
  CHECK(unknownSql.ok() && unknownSql.sql.find("SET SCHEMA = :host_schema") != std::string::npos);
  success(*parse("SET SCHEMA \"Audit\"; SELECT audit_id FROM orders;"));
  success(*parse("SET SCHEMA future_schema;"));
  for (const auto *sql : {"SET SCHEMA '';", "SET SCHEMA 1;", "SET CURRENT SQLID sales.orders;",
       "SET SCHEMA NULL;", "SET SCHEMA CURRENT DATE;", "SET SCHEMA;", "SET CURRENT_SCHEMA SALES;"})
    CHECK(!parse(sql)->ok());
  CHECK(!parse("SET SCHEMA '" + std::string(129, 'x') + "';")->ok());
}
void exasolLocalAliasModel() {
  constexpr auto dialect = Dialect::Exasol;
  const std::string sql =
      "SELECT LOCAL.base_amount * 2 AS net, CAST(3 AS DECIMAL(8,2)) AS base_amount, "
      "LOCAL.net AS final_amount WHERE LOCAL.net > 1 ORDER BY final_amount + 1;";
  const auto verify = [&](const std::string &text) {
    const auto compiled = compile(dialect, text);
    success(*compiled);
    const auto &query = compiled->model.front();
    const auto &first = query.expressions.at(query.projections.front().expression);
    const auto &alias = query.expressions.at(first.operands.front());
    CHECK(alias.exasolLocalAlias && alias.outputColumn == 1);
    CHECK(compiled->source.slice(*alias.exasolLocalAlias) == "base_amount");
    CHECK(!alias.binding);
    const auto &type = compiled->model.types.get(alias.sqlType);
    CHECK(type.family == TypeFamily::Decimal && type.precision == 8 && type.scale == 2);
    const auto &final = query.expressions.at(query.projections.back().expression);
    CHECK(final.outputColumn == 0);
    CHECK(dumpAST(*compiled).find("\"exasolLocalAlias\":") != std::string::npos);
  };
  verify(sql);
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  const auto roundtrip = compile(dialect, formatted.sql);
  success(*roundtrip);
  CHECK(dumpModel(*roundtrip).find("\"exasolLocalAlias\":") != std::string::npos);
  std::string chain = "SELECT 1 AS a0";
  for (int i = 1; i <= 2048; ++i) {
    const auto prior = "LOCAL.a" + std::to_string(i - 1);
    chain += ", " + prior + " + " + prior + " AS a" + std::to_string(i);
  }
  success(*compile(dialect, chain));
}
void exasolHierarchyModel() {
  constexpr auto dialect = Dialect::Exasol;
  const std::string source =
      "select level, connect_by_iscycle, sys_connect_by_path(dummy,'/') as tree_path "
      "from sys.dual start with dummy is null connect by nocycle level < 3";
  const auto compiled = compile(dialect, source);
  success(*compiled);
  const auto &query = compiled->model.at(0);
  CHECK(query.hierarchy && query.hierarchy->startWith && query.hierarchy->connectBy && query.hierarchy->noCycle);
  CHECK(compiled->source.slice(query.hierarchy->connectByRange) == "connect by nocycle level < 3");
  CHECK(query.tables[0].definition && query.tables[0].definition->schema == "SYS");
  const auto &level = query.expressions.at(query.projections[0].expression);
  const auto &path = query.expressions.at(query.projections[2].expression);
  CHECK(level.kind == ExprKind::HierarchyValue && level.type == ValueType::Decimal);
  CHECK(path.type == ValueType::String);
  CHECK(dumpAST(*compiled).find("\"noCycle\":true") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"noCycle\":true") != std::string::npos);
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatted.sql.find("CONNECT BY NOCYCLE") != std::string::npos);
  success(*compile(dialect, formatted.sql));
  CHECK(!generateSql(compiled->model, Dialect::Oracle).ok());
}

void exasolSkylineModel() {
  constexpr auto dialect = Dialect::Exasol;
  const std::string sql =
      "SELECT id FROM funds WHERE active "
      "preferring (low fee plus high score) prior to inverse(label = 'green') "
      "partition by segment ORDER BY id;";
  MemoryCatalog catalog;
  catalog.tables.push_back({"", "", "FUNDS", {{"ID", ValueType::Integer}, {"FEE", ValueType::Decimal},
      {"SCORE", ValueType::Decimal}, {"LABEL", ValueType::String}, {"SEGMENT", ValueType::String},
      {"ACTIVE", ValueType::Boolean}}, true, true});
  const auto compiled = compile(dialect, sql, {}, &catalog);
  success(*compiled);
  const auto &root = compiled->model.at(compiled->model.roots.front() - 1);
  const auto &skyline = *root.exasolSkyline;
  using Kind = ExasolPreferenceKind;
  const auto &priority = skyline.terms.at(skyline.root - 1);
  CHECK(priority.kind == Kind::PriorTo && priority.left && priority.right);
  CHECK(skyline.terms.at(priority.left - 1).kind == Kind::Group);
  CHECK(skyline.terms.at(priority.right - 1).kind == Kind::Inverse);
  for (const auto &term : skyline.terms) {
    if (term.kind == Kind::Low || term.kind == Kind::High)
      CHECK(root.expressions.at(term.expression).binding.has_value());
  }
  CHECK(skyline.partitionBy.size() == 1 && root.expressions.at(skyline.partitionBy.front()).binding.has_value());
  CHECK(compiled->source.slice(skyline.origin) ==
        "preferring (low fee plus high score) prior to inverse(label = 'green') partition by segment");
  CHECK(dumpAST(*compiled).find("\"exasolSkyline\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"prior-to\"") != std::string::npos);
  const auto native = generateSql(compiled->model, dialect);
  if (!native.ok()) throw std::runtime_error(native.diagnostics.front().message);
  CHECK(native.sql.find("PREFERRING") != std::string::npos);
  success(*compile(dialect, native.sql, {}, &catalog));
  CHECK(!generateSql(compiled->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("PREFERRING") != std::string::npos);
  CHECK(formatSql(dialect, formatted.sql).sql == formatted.sql);
  success(*compile(dialect, formatted.sql, {}, &catalog));
  const auto outline = outlineSql(dialect, sql);
  CHECK(outline.roots.size() == 1 && outlineNode(outline.roots.front().children, "PREFERRING"));

  std::string longSeries = "SELECT id FROM funds PREFERRING HIGH score";
  for (int i = 0; i < 140; ++i) longSeries += " PLUS LOW fee";
  longSeries += ';';
  const auto longModel = compile(dialect, longSeries, {}, &catalog);
  success(*longModel);
  CHECK(generateSql(longModel->model, dialect).ok());
}
void derbyCursorClauses() {
  constexpr auto dialect = Dialect::Derby;
  const std::string sql = "SELECT id FROM accounts FOR UPDATE OF balance, note WITH RS;";
  const auto compiled = compile(dialect, sql);
  success(*compiled);
  const auto &cursor = *compiled->model.at(0).derbyCursor;
  CHECK(cursor.mode == DerbyCursorMode::Update && cursor.isolation == Db2Isolation::ReadStability);
  CHECK(cursor.columns.size() == 2 && cursor.columns.front() == "BALANCE");
  CHECK(compiled->source.slice(cursor.origin) == "FOR UPDATE OF balance, note WITH RS");
  CHECK(dumpModel(*compiled).find("\"isolation\":\"RS\"") != std::string::npos);
  CHECK(dumpAST(*compiled).find("\"derbyCursor\"") != std::string::npos);
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compile(dialect, formatted.sql));

  const auto positioned = compile(dialect, "DELETE FROM accounts WHERE CURRENT OF \"active accounts\";");
  success(*positioned);
  const auto &reference = *positioned->model.at(0).currentOf;
  CHECK(reference.name == "active accounts" && reference.kind == CursorReferenceKind::Named);
  CHECK(positioned->source.slice(reference.nameOrigin) == "\"active accounts\"");
}
void derbyMergeModel() {
  constexpr auto dialect = Dialect::Derby;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "APP", "DESTINATION", {{"ID", ValueType::Integer}, {"AMOUNT", ValueType::Integer}}});
  catalog.tables.push_back({"app", "APP", "INCOMING", {{"ID", ValueType::Integer}, {"AMOUNT", ValueType::Integer}}});
  const NameResolutionContext names{"app", "APP", dialect};
  const std::string sql =
      "MERGE INTO destination AS d USING incoming AS s ON d.id = s.id "
      "WHEN MATCHED AND s.amount < 0 THEN DELETE "
      "WHEN MATCHED THEN UPDATE SET s.amount = s.amount "
      "WHEN NOT MATCHED THEN INSERT(id, amount) VALUES(s.id,s.amount);";
  const auto parsed = compile(dialect, sql, {}, &catalog, names);
  success(*parsed);
  const auto &merge = parsed->model.at(0);
  CHECK(merge.kind == StatementKind::Merge && merge.mergeClauses.size() == 3 && merge.targetTable);
  CHECK(merge.mergeClauses[0].action == MergeAction::Delete && merge.mergeClauses[0].condition);
  const auto &update = merge.mergeClauses[1].assignments.at(0);
  const auto &destination = merge.expressions.at(update.targets.at(0));
  CHECK(destination.name.front() == "S" && destination.binding->table == *merge.targetTable);
  CHECK(merge.expressions.at(update.value).binding->table != *merge.targetTable);
  CHECK(merge.mergeClauses[2].action == MergeAction::Insert && merge.mergeClauses[2].values.size() == 2);
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compile(dialect, formatted.sql, {}, &catalog, names));
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());

  const auto function = compile(dialect,
      "MERGE INTO destination d USING TABLE(SYSCS_DIAG.SPACE_TABLE('APP','DESTINATION')) s "
      "ON d.id = s.NUMALLOCATEDPAGES WHEN MATCHED THEN DELETE", {}, &catalog, names);
  success(*function);
  const auto &query = function->model.at(0);
  const auto &source = query.tables.at(1);
  CHECK(source.derbyTableFunction && source.alias == "S" && source.definition && source.definition->arityKnown);
  const auto &call = query.expressions.at(source.derbyTableFunction);
  CHECK(call.kind == ExprKind::Call && call.routineKind == RoutineKind::TableFunction && call.operands.size() == 2);
  CHECK(source.definition->columns.at(2).name == "NUMALLOCATEDPAGES" &&
        source.definition->columns.at(2).sqlType->bits == 64);
  CHECK(dumpAST(*function).find("\"derbyTableFunction\"") != std::string::npos);
  CHECK(dumpModel(*function).find("\"derbyTableFunction\"") != std::string::npos);
  const auto formattedFunction = formatSql(dialect, function->source.text());
  CHECK(formattedFunction.ok() && formattedFunction.syntaxSupported);
  success(*compile(dialect, formattedFunction.sql, {}, &catalog, names));
}

void derbyTriggerScopes() {
  constexpr auto dialect = Dialect::Derby;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "APP", "ACCOUNTS", {{"BALANCE", ValueType::Integer}}, true, true});
  NameResolutionContext names;
  names.database = "app";
  names.schema = "APP";
  const std::string source =
      "CREATE TRIGGER audit AFTER UPDATE OF balance ON accounts "
      "REFERENCING NEW AS shared_row OLD ROW AS shared_row FOR EACH ROW MODE DB2SQL "
      "WHEN (shared_row.balance > 0) VALUES shared_row.balance;";
  const auto compiled = compile(dialect, source, {}, &catalog, names);
  success(*compiled);
  const auto &root = compiled->model.at(compiled->model.roots.front() - 1);
  const auto &trigger = *root.trigger;
  CHECK(trigger.derby->transitions.size() == 2 && trigger.derby->db2SqlMode);
  CHECK(compiled->source.slice(trigger.derby->transitions[1].origin) == "OLD ROW AS shared_row");
  CHECK(root.tables.size() == 1 && root.tables.front().rowVersion == DmlRowVersion::Old);
  CHECK(trigger.body.size() == 1);
  const auto &body = compiled->model.at(trigger.body.front() - 1);
  const auto field = std::find_if(body.expressions.begin(), body.expressions.end(), [](const auto &expression) {
    return expression.binding.has_value();
  });
  CHECK(field != body.expressions.end() && field->binding->scope == root.id);
  CHECK(dumpAST(*compiled).find("\"derby\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"rowVersion\":\"old\"") != std::string::npos);
  const auto nativeSql = generateSql(compiled->model, dialect);
  if (!nativeSql.ok()) throw std::runtime_error(nativeSql.diagnostics.front().message);
  CHECK(nativeSql.sql.find("MODE DB2SQL") != std::string::npos);
  success(*compile(dialect, nativeSql.sql, {}, &catalog, names));
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatSql(dialect, formatted.sql).sql == formatted.sql);
  success(*compile(dialect, formatted.sql, {}, &catalog, names));
}
void trinoRowFields() {
  constexpr auto dialect = Dialect::Trino;
  const std::string source = "WITH t(payload) AS (SELECT CAST(ROW(ROW(20, 'east')) AS "
      "ROW(item ROW(rating INTEGER, label VARCHAR)))) SELECT t.payload.item.rating, "
      "(CAST(ROW(ROW(10)) AS ROW(item ROW(rating BIGINT)))).item.rating, "
      "MAP(ARRAY['east'], ARRAY[ROW(1, TRUE)])['east'][2] FROM t;";
  for (const auto extension : {SqlExtension::None, SqlExtension::PrestoSql}) {
    LanguageOptions options;
    options.extension = extension;
    const auto compiled = compile(dialect, source, options);
    success(*compiled);
    const auto &query = compiled->model.at(compiled->model.roots.back() - 1);
    const auto &qualified = query.expressions.at(query.projections[0].expression);
    CHECK(qualified.binding && qualified.trinoRowColumnParts == 2);
    CHECK(compiled->source.slice(qualified.trinoNameRanges->back()) == "rating");
    CHECK(compiled->model.types.get(qualified.sqlType).bits == 32);
    const auto &direct = query.expressions.at(query.projections[1].expression);
    CHECK(direct.kind == ExprKind::TrinoRowField && compiled->model.types.get(direct.sqlType).bits == 64);
    const auto &indexed = query.expressions.at(query.projections[2].expression);
    CHECK(compiled->model.types.get(indexed.sqlType).family == TypeFamily::Boolean);
    CHECK(dumpAST(*compiled).find("\"trino-row-field\"") != std::string::npos);
    CHECK(dumpModel(*compiled).find("\"trinoRowColumnParts\":2") != std::string::npos);
    FormatOptions format;
    format.language = options;
    const auto formatted = formatSql(dialect, source, {}, format);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    success(*compile(dialect, formatted.sql, options));
    const auto expanded = compile(dialect,
        "WITH records(payload) AS (SELECT CAST(ROW(1,TRUE) AS ROW(item_id BIGINT, ready BOOLEAN))) "
        "SELECT records.payload.* AS (renamed, ready_flag), records.* AS (original) FROM records ORDER BY 2, renamed", options);
    success(*expanded);
    const auto &rowQuery = expanded->model.at(expanded->model.roots.back() - 1);
    CHECK(rowQuery.hasCompositeExpansion && rowQuery.projections.size() == 2);
    const auto &expandedRow = *rowQuery.projections[0].compositeFields;
    CHECK(expandedRow.columns.size() == 2 && expandedRow.columns.front().name == "RENAMED");
    CHECK(expandedRow.columns[0].sqlType->bits == 64 && expandedRow.columns[1].type == ValueType::Boolean);
    const auto &expandedRelation = rowQuery.projections[1];
    CHECK(expandedRelation.trinoWildcardRelations.size() == 1 && expandedRelation.trinoWildcardColumns.size() == 1);
    CHECK(expandedRelation.compositeFields->columns.front().name == "ORIGINAL");
    const auto &ordinal = rowQuery.expressions.at(rowQuery.orderBy.front().expression);
    CHECK(ordinal.outputColumn == 0 && ordinal.expandedOutputField == 2);
    CHECK(expanded->model.types.get(ordinal.sqlType).family == TypeFamily::Boolean);
    const auto &alias = rowQuery.expressions.at(rowQuery.orderBy.back().expression);
    CHECK(alias.outputColumn == 0 && alias.expandedOutputField == 1);
    CHECK(dumpAST(*expanded).find("\"trinoWildcardAliases\"") != std::string::npos);
    CHECK(dumpModel(*expanded).find("\"trino-row-wildcard\"") != std::string::npos);
    CHECK(!generateSql(expanded->model, Dialect::PostgreSQL).ok());
    const auto formattedRow = formatSql(dialect,
        "select cast(row(1,true) as row(a bigint,b boolean)).* as (id,flag)", {}, format);
    CHECK(formattedRow.ok() && formattedRow.syntaxSupported);
    success(*compile(dialect, formattedRow.sql, options));
  }
  const std::string invalid = "SELECT CAST(ROW(1) AS ROW(present BIGINT)).missing;";
  const auto missing = compile(dialect, invalid);
  CHECK(!missing->ok() && has(*missing, DiagnosticCode::UnknownColumn));
  CHECK(missing->source.slice(missing->diagnostics.front().range) == "missing");
}
void db2IsolationSettings() {
  constexpr auto d = Dialect::Db2;
  const std::string sql =
      "set current isolation to read committed; "
      "select id from sales.orders; "
      "insert into sales.orders(id) values (1) with rs; "
      "insert into sales.orders(id) select id from archive.orders with rr; "
      "update sales.orders set id = 4 where id = 1 with ur; "
      "delete from sales.orders where id = 4 with cs; "
      "rollback work; "
      "select id from sales.orders with rr; "
      "set isolation reset; "
      "select id from sales.orders;";
  const auto compiled = compile(d, sql);
  success(*compiled);
  const auto root = [&](std::size_t i) -> const ModelStatement & {
    return compiled->model.at(compiled->model.roots[i] - 1);
  };
  CHECK(root(0).kind == StatementKind::Db2SetIsolation);
  CHECK(root(0).db2SetIsolation->level == Db2Isolation::CursorStability);
  CHECK(root(0).transactionEffect == TransactionEffect::NonTransactionalWithoutCommit);
  CHECK(root(1).context.db2SessionIsolation == Db2Isolation::CursorStability);
  CHECK(root(2).db2WriteIsolation->level == Db2Isolation::ReadStability);
  CHECK(root(3).db2WriteIsolation->level == Db2Isolation::RepeatableRead);
  CHECK(!compiled->model.at(root(3).source - 1).db2Read);
  CHECK(root(4).db2WriteIsolation->level == Db2Isolation::UncommittedRead);
  CHECK(root(5).db2WriteIsolation->level == Db2Isolation::CursorStability);
  CHECK(root(7).db2Read->isolation == Db2Isolation::RepeatableRead);
  CHECK(root(7).context.db2SessionIsolation == Db2Isolation::CursorStability);
  CHECK(root(8).db2SetIsolation && !root(8).db2SetIsolation->level);
  CHECK(!root(9).context.db2SessionIsolation);
  const auto generated = generateSql(compiled->model, d);
  CHECK(generated.ok() && generated.sql.find("SET CURRENT ISOLATION = CS") != std::string::npos &&
        generated.sql.find("SET CURRENT ISOLATION = RESET") != std::string::npos);
  success(*compile(d, generated.sql));
  const auto formatted = formatSql(d, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatSql(d, formatted.sql).sql == formatted.sql);
  success(*compile(d, formatted.sql));
  CHECK(convertSql(d, d, sql).ok());
  CHECK(!convertSql(d, Dialect::PostgreSQL, sql).ok());
  CHECK(!convertSql(d, Dialect::PostgreSQL, "UPDATE sales.orders SET id=9 WITH RR;").ok());
  for (const auto *source : {"SET ISOLATION DIRTY READ;", "SET ISOLATION = READ UNCOMMITTED;",
       "SET CURRENT ISOLATION TO CURSOR STABILITY;", "SET CURRENT ISOLATION REPEATABLE READ;",
       "SET CURRENT ISOLATION SERIALIZABLE;", "SET CURRENT ISOLATION RS;",
       "INSERT INTO SALES.ORDERS (ID) SELECT ID FROM ARCHIVE.ORDERS ORDER BY ID FETCH FIRST ROW ONLY WITH RR;"})
    success(*compile(d, source));
  for (const auto *source : {"SET CURRENT ISOLATION NULL;", "SET CURRENT ISOLATION 'RR';",
       "SET ISOLATION = READ STABILITY;", "SET ISOLATION SNAPSHOT;", "SET ISOLATION RR RESET;",
       "UPDATE sales.orders SET id=9 WITH RESET;", "DELETE FROM orders WITH RS USE AND KEEP UPDATE LOCKS;",
       "SELECT id FROM (SELECT id FROM orders WITH RR) d;"})
    CHECK(!compile(d, source)->syntaxValid);
}
void teradataCtasModel() {
  constexpr auto dialect = Dialect::Teradata;
  const std::string source =
      "create table sales (id int, amount decimal(12,3)); "
      "create multiset volatile table staging (sale_id, total) as (select id, amount from sales) "
      "with no data and statistics primary index (sale_id) on commit preserve rows; "
      "create table sales_copy as sales with data and no statistics; "
      "select total from staging";
  const auto parsed = compile(dialect, source);
  success(*parsed);
  const auto &staging = parsed->model.at(parsed->model.roots.at(1) - 1);
  CHECK(staging.ddl && staging.ddl->teradataCtas && staging.ddl->temporary && !staging.ddl->globalTemporary);
  CHECK(staging.ddl->teradataMultiset == true && staging.ddl->withNoData);
  CHECK(!staging.ddl->teradataCtas->tableSource &&
        staging.ddl->teradataCtas->statistics == TeradataCtasStatistics::EmptyHistograms);
  CHECK(staging.ddl->onCommit == "PRESERVE ROWS" && staging.ddl->mppLayout->distributionColumns.front() == "sale_id");
  CHECK(parsed->source.slice(staging.ddl->teradataCtas->statisticsOrigin) == "and statistics");
  const auto &copy = parsed->model.at(parsed->model.roots.at(2) - 1);
  CHECK(copy.ddl->teradataCtas->tableSource && copy.ddl->teradataCtas->statistics == TeradataCtasStatistics::Omit);
  CHECK(copy.source && parsed->model.at(copy.source - 1).tables.front().definition);
  const auto &read = parsed->model.at(parsed->model.roots.at(3) - 1);
  CHECK(read.tables.front().definition && read.tables.front().definition->columns.back().name == "total");
  const auto &copiedType = read.tables.front().definition->columns.back().sqlType;
  CHECK(copiedType && copiedType->scale == 3);
  CHECK(dumpAST(*parsed).find("\"statistics\":\"empty-histograms\"") != std::string::npos);
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.syntaxSupported && formatted.sql.find("AND STATISTICS") != std::string::npos);
  success(*compile(dialect, formatted.sql));
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
}

void teradataSampleModel() {
  constexpr auto dialect = Dialect::Teradata;
  MemoryCatalog catalog;
  catalog.tables.push_back({"", "sales", "customers",
      {{"id", ValueType::Integer}, {"region", ValueType::String}, {"amount", ValueType::Integer}}});
  const std::string source = "SELECT id, SAMPLEID AS segment FROM sales.customers "
      "SAMPLE WITH REPLACEMENT RANDOMIZED ALLOCATION WHEN region='TX' THEN 2,3 "
      "WHEN amount > 5 THEN .25,.75 ELSE 1 END ORDER BY segment;";
  const auto parsed = compile(dialect, source, {}, &catalog, {"", "sales", dialect});
  success(*parsed);
  const auto &query = parsed->model.at(0);
  const auto &sample = *query.teradataSample;
  CHECK(sample.stratified && sample.withReplacement && sample.randomizedAllocation && sample.groups.size() == 3);
  CHECK(sample.groups[0].kind == TeradataSampleAmountKind::Count && sample.groups[0].amounts.size() == 2);
  CHECK(sample.groups[1].kind == TeradataSampleAmountKind::Fraction && sample.groups[1].amounts.front().spelling == ".25");
  CHECK(!sample.groups[2].predicate && sample.groups[2].amounts.front().spelling == "1");
  CHECK(parsed->source.slice(sample.groups[1].amounts.back().origin) == ".75");
  const auto &predicate = query.expressions.at(sample.groups[1].predicate);
  CHECK(query.expressions.at(predicate.operands.front()).binding);
  CHECK(parsed->model.types.get(projection(*parsed, 1).sqlType).family == TypeFamily::Integer);
  CHECK(dumpAST(*parsed).find("\"teradataSample\"") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"randomizedAllocation\":true") != std::string::npos);
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("SAMPLE") != std::string::npos);
  success(*compile(dialect, formatted.sql, {}, &catalog, {"", "sales", dialect}));
  CHECK(formatSql(dialect, formatted.sql).sql == formatted.sql);
}

void hsqlDbSystemTimeModel() {
  constexpr auto dialect = Dialect::HsqlDb;
  const std::string source = "CREATE TABLE history_rows (id INT, started TIMESTAMP(9) GENERATED ALWAYS AS ROW START,"
      " finished TIMESTAMP(0) GENERATED ALWAYS AS ROW END, PERIOD FOR SYSTEM_TIME(started, finished))"
      " WITH SYSTEM VERSIONING; SELECT h.started FROM history_rows "
      "FOR SYSTEM_TIME FROM DATE '2021-01-01' TO CAST(? AS TIMESTAMP) AS h;";
  const auto parsed = compile(dialect, source);
  success(*parsed);
  const auto &ddl = *parsed->model.at(0).ddl;
  CHECK(ddl.hsqlDbTemporal && ddl.hsqlDbTemporal->versioned && ddl.hsqlDbTemporal->period->start == "STARTED");
  CHECK(ddl.definitions[1].hsqlDbBoundary->role == HsqlDbRowBoundary::Start);
  const auto &read = parsed->model.at(1);
  CHECK(read.tables.size() == 1 && read.tables.front().alias == "H");
  const auto &history = *read.tables.front().hsqlDbHistory;
  CHECK(history.mode == HsqlDbHistoricalReadMode::FromTo);
  CHECK(parsed->source.slice(history.origin) == "FOR SYSTEM_TIME FROM DATE '2021-01-01' TO CAST(? AS TIMESTAMP)");
  const auto &bound = read.expressions.at(history.upper);
  CHECK(bound.kind == ExprKind::Cast);
  CHECK(parsed->model.types.get(read.expressions.at(bound.operands.front()).sqlType).family == TypeFamily::Timestamp);
  const auto &result = read.expressions.at(read.projections.front().expression);
  const auto &type = parsed->model.types.get(result.sqlType);
  CHECK(type.family == TypeFamily::Timestamp && type.timeZone == TimeZoneKind::With && type.precision == 6);
  CHECK(dumpAST(*parsed).find("\"hsqlDbTemporal\"") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"hsqlDbHistory\"") != std::string::npos);
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compile(dialect, formatted.sql));
  const auto standalone = compile(dialect,
      "SELECT h.id FROM history_rows FOR SYSTEM_TIME AS OF CURRENT_TIMESTAMP - 2 DAY AS h");
  success(*standalone);
  const auto generated = generateSql(standalone->model, dialect);
  CHECK(generated.ok() && generated.sql.find("FOR SYSTEM_TIME AS OF") != std::string::npos);
  success(*compile(dialect, generated.sql));
  CHECK(!generateSql(standalone->model, Dialect::PostgreSQL).ok());
}

void hsqlDbPeriodPredicates() {
  constexpr auto dialect = Dialect::HsqlDb;
  const std::string source = "CREATE TABLE bookings(id INTEGER, starts DATE NOT NULL, ends DATE); "
      "SELECT period(b.starts, b.ends) immediately precedes period(b.ends, b.ends + INTERVAL '1' DAY), "
      "(b.starts, INTERVAL '1' DAY) overlaps (b.starts, b.ends), "
      "period(b.starts, b.ends) contains b.starts FROM bookings AS b;";
  const auto compiled = compile(dialect, source);
  success(*compiled);
  const auto &query = compiled->model.at(compiled->model.roots.back() - 1);
  const auto &before = query.expressions.at(query.projections[0].expression);
  CHECK(before.kind == ExprKind::HsqlDbPeriodPredicate && before.value == "IMMEDIATELY PRECEDES");
  CHECK(before.operands.size() == 4);
  CHECK(query.expressions.at(before.operands.front()).binding.has_value());
  CHECK(compiled->model.types.get(before.sqlType).family == TypeFamily::Boolean);
  CHECK(compiled->model.types.get(before.sqlType).nullability == Nullability::Nullable);
  CHECK(query.expressions.at(query.projections[1].expression).kind == ExprKind::HsqlDbRowOverlaps);
  CHECK(query.expressions.at(query.projections[2].expression).operands.size() == 3);
  CHECK(dumpAST(*compiled).find("\"hsqldb-period-predicate\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"hsqldb-row-overlaps\"") != std::string::npos);
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatted.sql.find("IMMEDIATELY PRECEDES") != std::string::npos);
  success(*compile(dialect, formatted.sql));
  CHECK(!generateSql(compiled->model, Dialect::PostgreSQL).ok());
}

void informixDatabaseSessions() {
  constexpr auto dialect = Dialect::Informix;
  const NameResolutionContext names{"app", "public", dialect};
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "public", "ledger", {{"app_id", ValueType::Integer}}});
  catalog.tables.push_back({"archive", "public", "ledger", {{"historic_id", ValueType::Integer}}});
  const auto parsed = compile(dialect,
      "DATABASE archive EXCLUSIVE; SELECT historic_id FROM ledger; "
      "CLOSE DATABASE; DATABASE '//edge/archive'; SELECT remote_id FROM ledger;",
      {}, &catalog, names);
  success(*parsed);
  CHECK(parsed->model.roots.size() == 5);
  const auto root = [&](std::size_t i) -> const ModelStatement & {
    return parsed->model.at(parsed->model.roots.at(i) - 1);
  };
  CHECK(root(0).informixDatabaseSession && root(0).informixDatabaseSession->exclusive);
  CHECK(root(1).context.database == "archive" && root(1).context.informixDatabaseScope == InformixDatabaseScope::Local);
  CHECK(root(1).tables.front().definition->database == "archive");
  CHECK(root(2).informixDatabaseSession && root(2).informixDatabaseSession->close);
  CHECK(root(3).informixDatabaseSession && root(3).informixDatabaseSession->path);
  CHECK(root(4).context.informixDatabaseScope == InformixDatabaseScope::Remote);
  CHECK(!root(4).tables.front().definition && !root(4).catalogChecked);
  CHECK(dumpAST(*parsed).find("\"exclusive\":true") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"action\":\"close\"") != std::string::npos);
  const auto formatted = formatSql(dialect, "database archive@edge exclusive; close database;");
  CHECK(formatted.syntaxSupported && formatted.sql.find("DATABASE archive@edge EXCLUSIVE") != std::string::npos);
  success(*compile(dialect, formatted.sql, {}, &catalog, names));
}

void informixQualifiedRelations() {
  constexpr auto dialect = Dialect::Informix;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "public", "ledger", {{"id", ValueType::Integer}, {"local_balance", ValueType::Integer}}});
  catalog.tables.push_back({"archive", "finance", "ledger", {{"id", ValueType::Integer}, {"archived_balance", ValueType::Integer}}});
  const NameResolutionContext names{"app", "public", dialect};
  const std::string source =
      "select past.archived_balance, remote.remote_balance from archive:finance.ledger past "
      "join app@edge:public.ledger remote on past.id=remote.id";
  const auto parsed = compile(dialect, source, {}, &catalog, names);
  success(*parsed);
  const auto &query = parsed->model.at(0);
  CHECK(query.tables.size() == 2 && !query.catalogChecked);
  const auto &past = query.tables[0];
  CHECK(past.informixLocation && past.informixLocation->database == "archive" && !past.informixLocation->server);
  CHECK(past.definition && past.definition->database == "archive" && past.definition->schema == "finance");
  const auto &remote = query.tables[1];
  CHECK(remote.informixLocation && remote.informixLocation->server == "edge" && !remote.definition);
  CHECK(parsed->source.slice(remote.informixLocation->origin) == "app@edge:public.ledger");
  CHECK(dumpAST(*parsed).find("\"informixLocation\"") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"server\":\"edge\"") != std::string::npos);
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("app@edge:public.ledger") != std::string::npos);
  success(*compile(dialect, formatted.sql, {}, &catalog, names));

  const auto qualified = compile(dialect,
      "SELECT archive:finance.ledger.archived_balance, app:public.ledger.* "
      "FROM archive:finance.ledger JOIN ledger ON archive:finance.ledger.id=app:public.ledger.id",
      {}, &catalog, names);
  success(*qualified);
  const auto &qualifiedQuery = qualified->model.at(0);
  const auto &column = qualifiedQuery.expressions.at(qualifiedQuery.projections.front().expression);
  CHECK(column.informixLocation && column.informixLocation->database == "archive");
  CHECK(column.binding && column.binding->table == 0 && column.binding->column == 1);
  CHECK(qualified->source.slice(column.origin) == "archive:finance.ledger.archived_balance");
  const auto &star = qualifiedQuery.expressions.at(qualifiedQuery.projections.back().expression);
  CHECK(star.kind == ExprKind::Star && star.informixLocation && star.informixLocation->database == "app");

  LanguageOptions gbase;
  gbase.extension = SqlExtension::GBase8s;
  const auto bare = compile(dialect,
      "SELECT ledger.local_balance FROM archive:finance.ledger "
      "JOIN app:public.ledger ON archive:finance.ledger.id=app:public.ledger.id", gbase, &catalog, names);
  success(*bare);
  const auto &bareQuery = bare->model.at(0);
  const auto &bareColumn = bareQuery.expressions.at(bareQuery.projections.front().expression);
  CHECK(bareColumn.binding && bareColumn.binding->table == 1);
  const auto misplaced = compile(dialect, "SELECT ledger.archived_balance FROM archive:finance.ledger",
                                 gbase, &catalog, names);
  CHECK(!misplaced->ok() && has(*misplaced, DiagnosticCode::UnknownColumn));
  const auto duplicate = compile(dialect, "SELECT * FROM ledger CROSS JOIN app:public.ledger",
                                 gbase, &catalog, names);
  CHECK(!duplicate->ok() && has(*duplicate, DiagnosticCode::DuplicateAlias));

  const auto update = compile(dialect, "UPDATE archive:finance.ledger SET archived_balance=? WHERE id=?", {}, &catalog, names);
  success(*update);
  CHECK(update->model.at(0).targetReference->informixLocation->database == "archive");
  const auto wrongColumn = compile(dialect, "UPDATE archive:finance.ledger SET local_balance=10", {}, &catalog, names);
  CHECK(!wrongColumn->ok() && has(*wrongColumn, DiagnosticCode::UnknownColumn));
}

void verticaProjectionModel() {
  constexpr auto dialect = Dialect::Vertica;
  const std::string source = "CREATE TABLE public.base_trade (id INT, city VARCHAR(20), bid INT); "
      "CREATE PROJECTION public.trade_design (GROUPED(city ENCODING RLE, id ACCESSRANK 2), bid) "
      "AS SELECT b.city, b.id AS key_id, b.bid FROM public.base_trade AS b ORDER BY key_id "
      "SEGMENTED BY HASH(key_id) ALL NODES OFFSET 0 KSAFE 1 ON PARTITION RANGE BETWEEN 1 AND 100; "
      "SELECT city FROM public.trade_design;";
  const auto parsed = compile(dialect, source);
  success(*parsed);
  const auto &ddl = parsed->model.at(parsed->model.roots[1] - 1);
  const auto &design = *ddl.ddl->verticaProjection;
  CHECK(ddl.ddl->object == ObjectKind::Projection && design.columns.size() == 3);
  CHECK(design.columns[0].encoding == "RLE" && design.columns[0].storageGroup == 1);
  CHECK(design.columns[1].accessRank == 2 && design.columns[1].storageGroup == 1);
  CHECK(design.segmentation == VerticaSegmentation::Hash && design.offset == 0 && design.ksafe == 1);
  const auto &query = parsed->model.at(ddl.source - 1);
  const auto &hash = query.expressions.at(query.verticaProjectionSegmentation);
  CHECK(hash.name.size() == 1 && hash.operands.size() == 1);
  const auto &argument = query.expressions.at(hash.operands.front());
  CHECK(argument.outputColumn == 1 && argument.name.front() == "key_id");
  CHECK(ddl.expressions.at(design.lower).kind == ExprKind::Number);
  const auto &read = parsed->model.at(parsed->model.roots.back() - 1);
  CHECK(read.tables.front().definition->kind == ObjectKind::Projection);
  CHECK(read.tables.front().definition->columns.front().name == "city");
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compile(dialect, formatted.sql));
  CHECK(dumpAST(*parsed).find("\"verticaProjection\"") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"verticaProjectionSegmentation\"") != std::string::npos);
}

void db2BusinessTimeModel() {
  constexpr auto dialect = Dialect::Db2;
  const std::string sql = "CREATE TABLE policies (id INT, premium INT, first_day DATE NOT NULL, "
      "last_day DATE NOT NULL, PERIOD BUSINESS_TIME(first_day,last_day)); "
      "UPDATE policies FOR PORTION OF BUSINESS_TIME FROM ? TO ? SET premium=240 WHERE id=1;";
  const auto compiled = compile(dialect, sql);
  success(*compiled);
  const auto &ddl = *compiled->model.at(0).ddl;
  CHECK(ddl.db2BusinessPeriod && ddl.db2BusinessPeriod->start == "FIRST_DAY");
  const auto &write = compiled->model.at(1);
  CHECK(write.db2BusinessPortion && write.target->definition->db2BusinessPeriodKnown);
  const auto &portion = *write.db2BusinessPortion;
  CHECK(compiled->source.slice(portion.origin) == "FOR PORTION OF BUSINESS_TIME FROM ? TO ?");
  CHECK(write.expressions.at(portion.from).kind == ExprKind::Parameter);
  CHECK(compiled->model.types.get(write.expressions.at(portion.from).sqlType).family == TypeFamily::Date);
  CHECK(dumpAST(*compiled).find("\"db2BusinessPeriod\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"db2BusinessPortion\"") != std::string::npos);
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compile(dialect, formatted.sql));
  const auto generated = generateSql(compiled->model, dialect);
  CHECK(generated.ok());
  success(*compile(dialect, generated.sql));
  CHECK(!generateSql(compiled->model, Dialect::PostgreSQL).ok());
}

void db2Frontend() {
  const auto d = Dialect::Db2;
  CHECK(parseDialectProfile("Db2")->dialect == d);
  CHECK(std::string_view(dialectName(d)) == "db2");
  MemoryCatalog catalog;
  catalog.tables.push_back({"APP", "SALES", "ORDERS",
                            {{"ID", ValueType::Integer}, {"Mixed", ValueType::String}},
                            true, true});
  const auto parse = [&](std::string sql) {
    return compile(d, std::move(sql), {}, &catalog, {"APP", "SALES", d});
  };
  const std::string lockText = "lock table sales.orders in exclusive mode;";
  const auto locked = parse(lockText);
  success(*locked);
  const auto &lock = locked->model.front();
  CHECK(lock.kind == StatementKind::LockTable && lock.tableLock->mode == TableLockMode::Exclusive);
  CHECK(lock.tableLock->targets.size() == 1 &&
        (lock.tableLock->targets.front().name == std::vector<std::string>{"SALES", "ORDERS"}));
  CHECK(lock.transactionEffect == TransactionEffect::PreservesTransaction);
  const auto regeneratedLock = generateSql(locked->model, d);
  CHECK(regeneratedLock.ok() && regeneratedLock.sql == "LOCK TABLE \"SALES\".\"ORDERS\" IN EXCLUSIVE MODE;");
  success(*parse(regeneratedLock.sql));
  CHECK(formatSql(d, lockText).syntaxSupported);
  CHECK(convertSql(d, d, lockText).ok());
  CHECK(!convertSql(d, Dialect::PostgreSQL, lockText).ok());
  const auto session = parse("SET CURRENT LOCK TIMEOUT = WAIT 60; "
      "LOCK TABLE sales.orders IN SHARE MODE; ROLLBACK; VALUES CURRENT LOCK TIMEOUT; "
      "SET LOCK TIMEOUT NOT WAIT; VALUES CURRENT LOCK TIMEOUT; "
      "SET LOCK TIMEOUT NULL; VALUES CURRENT LOCK TIMEOUT; "
      "SET LOCK TIMEOUT = :timeout; VALUES CURRENT LOCK TIMEOUT;");
  success(*session);
  const auto root = [&](std::size_t index) -> const ModelStatement & {
    return session->model.at(session->model.roots.at(index) - 1);
  };
  CHECK(root(0).db2SetLockTimeout->seconds == 60 &&
        root(0).transactionEffect == TransactionEffect::NonTransactionalWithoutCommit);
  CHECK(root(1).context.db2LockTimeoutSeconds == 60);
  CHECK(root(3).context.db2LockTimeoutSeconds == 60);
  CHECK(root(5).context.db2LockTimeoutSeconds == 0);
  CHECK(!root(7).context.db2LockTimeoutSeconds && !root(9).context.db2LockTimeoutSeconds &&
        root(8).db2SetLockTimeout->hostVariable == ":timeout");
  const auto &reg = root(3).expressions.at(root(3).rows.front().front());
  CHECK(reg.kind == ExprKind::Db2SpecialRegister && reg.value == "CURRENT LOCK TIMEOUT");
  CHECK(session->model.types.get(reg.sqlType).bits == 32);
  const auto sessionSql = generateSql(session->model, d);
  CHECK(sessionSql.ok() && sessionSql.sql.find("LOCK TIMEOUT = WAIT 60") != std::string::npos);
  success(*parse(sessionSql.sql));
  CHECK(!convertSql(d, Dialect::PostgreSQL, "SET LOCK TIMEOUT WAIT 30;").ok());
  const std::string explainText = "explain all with snapshot with reopt once set queryno = 12 "
      "set querytag = 'owner''s plan' for update sales.orders set id = 2 where id = 1 with rs;";
  const auto explained = parse(explainText);
  success(*explained);
  const auto &plan = explained->model.front();
  CHECK(plan.kind == StatementKind::Explain && plan.db2Explain->plan == Db2ExplainPlan::All);
  CHECK(plan.db2Explain->snapshot == Db2ExplainSnapshot::Include && plan.db2Explain->reoptOnce &&
        plan.db2Explain->queryNumber == 12 && plan.db2Explain->queryTag == "owner's plan");
  CHECK(explained->model.at(plan.source - 1).kind == StatementKind::Update);
  CHECK(dumpAST(*explained).find("\"queryNumber\":12") != std::string::npos);
  CHECK(dumpModel(*explained).find("\"reoptOnce\":true") != std::string::npos);
  const auto planSql = generateSql(explained->model, d);
  CHECK(planSql.ok() && planSql.sql.find("'owner''s plan'") != std::string::npos);
  success(*parse(planSql.sql));
  const auto prettyExplain = formatSql(d, explainText);
  CHECK(prettyExplain.ok() && prettyExplain.syntaxSupported &&
        prettyExplain.sql.find("WITH SNAPSHOT WITH REOPT ONCE SET QUERYNO") != std::string::npos);
  success(*parse(prettyExplain.sql));
  CHECK(formatSql(d, prettyExplain.sql).sql == prettyExplain.sql);
  CHECK(convertSql(d, d, explainText).ok());
  CHECK(!convertSql(d, Dialect::PostgreSQL, explainText).ok());
  const std::string input = R"(select id, "Mixed" from orders order by id
offset 3 rows fetch next 4 rows only for fetch only optimize for 1 row
with rs use and keep share locks;)";
  const auto compiled = parse(input);
  success(*compiled);
  const auto &q = compiled->model.front();
  CHECK(q.tables.front().name.front() == "ORDERS");
  CHECK(projection(*compiled).binding);
  CHECK(projection(*compiled, 1).name.front() == "Mixed");
  CHECK(q.limit && q.offset && q.db2Read && q.db2Read->readOnly);
  CHECK(q.db2Read->optimizeForRows == 1);
  CHECK(q.db2Read->isolation == Db2Isolation::ReadStability);
  CHECK(q.db2Read->keepLocks == Db2KeepLocks::Share);
  CHECK(dumpAST(*compiled).find("\"isolation\":\"RS\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"keepLocks\":\"SHARE\"") != std::string::npos);

  const auto generated = generateSql(compiled->model, d);
  CHECK(generated.ok());
  CHECK(generated.sql.find("FOR READ ONLY OPTIMIZE FOR 1 ROW WITH RS USE AND KEEP SHARE LOCKS") != std::string::npos);
  success(*parse(generated.sql));
  const auto native = convertSql(d, d, input);
  CHECK(native.ok() && native.sql.find("WITH RS USE AND KEEP SHARE LOCKS") != std::string::npos);
  const auto foreign = convertSql(d, Dialect::PostgreSQL, input);
  CHECK(!foreign.ok() && foreign.sql.empty());
  CHECK(!generateSql(compiled->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(d, input);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatted.sql.find("WITH RS USE AND KEEP SHARE LOCKS") != std::string::npos);
  CHECK(formatSql(d, formatted.sql).sql == formatted.sql);
  success(*parse(formatted.sql));

  for (auto sql : {
      "SELECT id FROM orders WITH UR;",
      "SELECT id FROM orders WITH CS;",
      "SELECT id FROM orders LIMIT 1, 4 WITH UR;",
      "SELECT id FROM orders LIMIT 4 OFFSET 1;",
      "SELECT id FROM orders WITH RR USE AND KEEP UPDATE LOCKS;",
      "SELECT id FROM orders UNION ALL SELECT id FROM orders FETCH FIRST ROW ONLY WITH RR;",
      "SELECT d.id FROM (VALUES 1, 2, 3) AS d(id);",
      "WITH d(id) AS (VALUES (1), (2)) SELECT id FROM d;",
      "INSERT INTO orders(id) VALUES (1), (2);",
      "UPDATE orders SET id=3 WHERE id=2;",
      "DELETE FROM orders WHERE id=3;"}) {
    const auto query = parse(sql);
    success(*query);
    const auto output = generateSql(query->model, d);
    CHECK(output.ok());
    success(*parse(output.sql));
  }
  const auto compound = parse("SELECT id FROM orders UNION ALL SELECT id FROM orders WITH RR;");
  success(*compound);
  const auto compoundSql = generateSql(compound->model, d);
  CHECK(compoundSql.ok() && compoundSql.sql.find("WITH RR") != std::string::npos);
  CHECK(!generateSql(compound->model, Dialect::PostgreSQL).ok());
  const auto typedValues = parse("VALUES 1, 2, 3;");
  success(*typedValues);
  CHECK(typedValues->model.front().rows.size() == 3);
  CHECK(has(*parse("SELECT missing FROM orders WITH UR"), DiagnosticCode::UnknownColumn));
  CHECK(has(*parse("SELECT id FROM missing WITH UR"), DiagnosticCode::UnknownTable));
  CHECK(has(*parse("SELECT mixed FROM orders WITH UR"), DiagnosticCode::UnknownColumn));

  for (auto sql : {"SELECT 1;", "SELECT id FROM orders LIMIT ALL;",
       "SELECT id FROM orders FETCH FIRST 2 ROWS WITH TIES;",
       "SELECT id FROM orders OPTIMIZE FOR 0 ROWS;",
       "SELECT id FROM orders OPTIMIZE FOR 2147483648 ROWS;",
       "SELECT id FROM orders WITH CS USE AND KEEP UPDATE LOCKS;",
       "SELECT id FROM orders WITH READ COMMITTED;",
       "SELECT id FROM (SELECT id FROM orders FOR READ ONLY) d;",
       "INSERT INTO orders(id) SELECT id FROM orders OPTIMIZE FOR 2 ROWS;",
       "SELECT id FROM orders WITH UR OPTIMIZE FOR 1 ROW;"})
    CHECK(!parse(sql)->syntaxValid);

  const auto simple = convertSql(d, Dialect::PostgreSQL, "SELECT id FROM orders FETCH FIRST 3 ROWS ONLY;");
  CHECK(simple.ok() && simple.sql.find("LIMIT 3") != std::string::npos);
  const auto toDb2 = convertSql(Dialect::PostgreSQL, d, "SELECT id FROM orders LIMIT 3;");
  CHECK(toDb2.ok() && toDb2.sql.find("FETCH FIRST 3 ROWS ONLY") != std::string::npos);
  success(*compile(d, toDb2.sql));
  CHECK(!convertSql(Dialect::PostgreSQL, d, "SELECT 1;").ok());
  CHECK(!convertSql(d, Dialect::PostgreSQL, "SELECT id FROM orders ORDER BY id;").ok());
  const auto explicitNulls = convertSql(d, Dialect::PostgreSQL,
      "SELECT id FROM orders ORDER BY id NULLS LAST;");
  CHECK(explicitNulls.ok() && explicitNulls.sql.find("NULLS LAST") != std::string::npos);
  const auto defaultNulls = convertSql(Dialect::PostgreSQL, d, "SELECT id FROM orders ORDER BY id;");
  CHECK(defaultNulls.ok() && defaultNulls.sql.find("NULLS LAST") != std::string::npos);
  const auto concat = compile(d, "VALUES 1 + 2 CONCAT '3';");
  success(*concat);
  const auto &value = concat->statements.front().rows.front().front();
  const auto &plus = concat->ast.expression(value);
  CHECK(plus.value == "+" && concat->ast.expression(plus.operands.back()).value == "CONCAT");
  CHECK(!convertSql(d, Dialect::PostgreSQL, "VALUES 1 CONCAT '3';").ok());
}
void formattingConfiguration() {
  for(auto preset:{"Readable","Compact","Expanded"}){
    const auto style=formatPreset(preset);const auto text=dumpFormatStyle(style);
    CHECK(dumpFormatStyle(parseFormatStyle(text))==text);
  }
  auto style=parseFormatStyle("BasedOnStyle: Expanded\nIndentWidth: 3\nKeywordCase: Lower\nColumnLimit: 0\n");
  CHECK(style.indentWidth==3);CHECK(style.keywordCase==KeywordCase::Lower);CHECK(style.columnLimit==0);
  for(auto bad:{"IndentWidth: 0","ColumnLimit: 30","Unknown: true","UseTabs: yes","IndentWidth: 2\nIndentWidth: 4","SelectList: Wrong","BasedOnStyle: Other"}){
    bool threw=false;try{parseFormatStyle(bad);}catch(const std::exception&){threw=true;}CHECK(threw);
  }
}
void formattingOceanBaseDdlOptions() {
  using namespace std::string_literals;
  const auto dialect = Dialect::OceanBase;
  const auto options = "DEFAULT CHARSET = utf8mb4 ROW_FORMAT = DYNAMIC COMPRESSION = 'zstd_1.3.8' "
      "REPLICA_NUM = 1 BLOCK_SIZE = 16384 USE_BLOOM_FILTER = FALSE "
      "ENABLE_MACRO_BLOCK_BLOOM_FILTER = FALSE TABLET_SIZE = 134217728 PCTFREE = "s;
  const auto source = "CREATE TABLE `__mv_container` (`id` int(11) DEFAULT NULL) " + options + "10;\n" +
      "CREATE TABLE `绿码的` (`id` int(11) NOT NULL, PRIMARY KEY (`id`)) ORGANIZATION INDEX " + options + "0;";
  const auto parsed = compile(dialect, source);
  success(*parsed);
  CHECK(parsed->statements[0].ddl->mysqlStorageOptions.size() == 8);
  CHECK(parsed->statements[1].ddl->mysqlStorageOptions.size() == 9);
  CHECK(generateSql(parsed->model, dialect).ok());
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());

  auto style = parseFormatStyle("ColumnLimit: 52\nDdlOptions: Fit\nAssignmentAlignment: None");
  const auto fit = formatSql(dialect, source, style);
  CHECK(fit.ok() && fit.syntaxSupported);
  CHECK(fit.sql.find("\n  ORGANIZATION INDEX\n  DEFAULT CHARSET = utf8mb4\n  ROW_FORMAT = DYNAMIC") != std::string::npos);
  CHECK(fit.sql.find("TABLET_SIZE = 134217728\n  PCTFREE = 0;") != std::string::npos);
  CHECK(formatSql(dialect, fit.sql, style).sql == fit.sql);
  CHECK(compile(dialect, fit.sql)->ok());
  for (auto limit : {0u, 240u}) {
    style.columnLimit = limit;
    style.ddlOptions = ListLayout::Inline;
    CHECK(formatSql(dialect, source, style).sql.find(") ORGANIZATION INDEX DEFAULT CHARSET") != std::string::npos);
  }
  style.ddlOptions = ListLayout::Vertical;
  CHECK(formatSql(dialect, "CREATE SEQUENCE seq START WITH 1 INCREMENT BY 2;", style)
      .sql.find("\n  START WITH 1\n  INCREMENT BY 2;") != std::string::npos);

  const auto alignment = "UPDATE t SET a = 1, aaaaaaa = 2, bbb = 334;";
  style.assignmentAlignment = AssignmentAlignment::None;
  CHECK(formatSql(Dialect::MySQL, alignment, style).sql.find("  a = 1,\n  aaaaaaa = 2,\n  bbb = 334") != std::string::npos);
  style.assignmentAlignment = AssignmentAlignment::Equals;
  CHECK(formatSql(Dialect::MySQL, alignment, style).sql.find("  a       = 1,\n  aaaaaaa = 2,\n  bbb     = 334") != std::string::npos);
  style.assignmentAlignment = AssignmentAlignment::EqualsAndValues;
  const auto aligned = formatSql(Dialect::MySQL, alignment, style);
  CHECK(aligned.sql.find("  a       =   1,\n  aaaaaaa =   2,\n  bbb     = 334") != std::string::npos);
  CHECK(formatSql(Dialect::MySQL, aligned.sql, style).sql == aligned.sql);
  style.blankLinesBetweenStatements = 0;
  const auto setters = formatSql(Dialect::MySQL, "SET @a = 1; SET @aaaaaaa = 2; SET @bbb = 334;", style);
  CHECK(setters.ok() && setters.syntaxSupported);
  CHECK(setters.sql == "SET @a       =   1;\nSET @aaaaaaa =   2;\nSET @bbb     = 334;");
  CHECK(parseFormatStyle("AlignAssignments: false").assignmentAlignment == AssignmentAlignment::None);
  CHECK(parseFormatStyle("AssignmentAlignment: EqualsAndValues\nAlignAssignments: false").assignmentAlignment ==
      AssignmentAlignment::EqualsAndValues);
}
void formattingTypeModifiers() {
  const std::string alter =
      "ALTER TABLE `ai_video_saas`.`测试` CHANGE COLUMN `column_10` `column_te` datetime NULL, "
      "CHANGE COLUMN `column_12` `column_234` varchar (\n256\n) COLLATE `utf8mb4_unicode_ci` NULL, "
      "MODIFY COLUMN long_decimal_column_name decimal(18,4) NOT NULL;";
  for (const auto preset : {"Readable", "Compact", "Expanded"}) {
    auto style = formatPreset(preset);
    style.columnLimit = 40;
    style.functionArguments = ListLayout::Vertical;
    const auto formatted = formatSql(Dialect::MySQL, alter, style);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    CHECK(formatted.sql.find("varchar(256) COLLATE") != std::string::npos);
    CHECK(formatted.sql.find("decimal(18, 4)") != std::string::npos);
    CHECK(formatted.sql.find("datetime NULL,\n") != std::string::npos);
    CHECK(checkSqlScript(Dialect::MySQL, formatted.sql).ok());
    CHECK(formatSql(Dialect::MySQL, formatted.sql, style).sql == formatted.sql);
  }

  const auto pg = formatSql(Dialect::PostgreSQL,
      "ALTER TABLE t ALTER COLUMN label TYPE varchar(256);");
  CHECK(pg.ok() && pg.syntaxSupported && pg.sql.find("varchar(256)") != std::string::npos);
  const auto sqlServer = formatSql(Dialect::SQLServer,
      "ALTER TABLE t ALTER COLUMN label varchar(MAX) NOT NULL;");
  CHECK(sqlServer.ok() && sqlServer.syntaxSupported && sqlServer.sql.find("varchar(MAX)") != std::string::npos);
  const auto oracle = formatSql(Dialect::Oracle,
      "ALTER TABLE t MODIFY (label varchar2(256 CHAR), amount number(18,-2));");
  CHECK(oracle.ok() && oracle.syntaxSupported && oracle.sql.find("varchar2(256 CHAR)") != std::string::npos);

  const auto create = formatSql(Dialect::MySQL,
      "CREATE TABLE t (label varchar(256), amount decimal(18,4));");
  CHECK(create.ok() && create.sql.find("varchar(256),\n") != std::string::npos);
  auto style = FormatStyle{};
  style.functionArguments = ListLayout::Vertical;
  const auto query = formatSql(Dialect::MySQL, "SELECT ROUND(amount, 2) FROM t;", style);
  CHECK(query.ok() && query.sql.find("ROUND(\n") != std::string::npos);
}
} // namespace
void mysqlVersionedRowLocks() {
  const auto dialect = Dialect::MySQL;
  LanguageOptions language;
  language.mySqlVersion = parseMySqlVersion("5.7.44");
  success(*compile(dialect, "SELECT id FROM jobs FOR UPDATE;", language));
  success(*compile(dialect, "SELECT id FROM jobs LOCK IN SHARE MODE;", language));
  for (const auto *clause : {"FOR SHARE", "FOR UPDATE OF jobs", "FOR UPDATE NOWAIT", "FOR UPDATE SKIP LOCKED"})
    CHECK(has(*compile(dialect, std::string("SELECT id FROM jobs ") + clause, language),
              DiagnosticCode::UnsupportedVersion));
  language.mySqlVersion = parseMySqlVersion("8.0.1");
  success(*compile(dialect, "SELECT id FROM jobs FOR SHARE OF jobs NOWAIT;", language));
}

void oceanBaseTableGroupContext() {
  for (const auto dialect : {Dialect::OceanBase, Dialect::Oracle}) {
    LanguageOptions language;
    if (dialect == Dialect::Oracle) language.extension = SqlExtension::OceanBaseOracle;
    language.oceanBaseVersion = parseEngineVersion("4.3.5.5");
    const std::string create = "CREATE TABLEGROUP billing_group SHARDING='NONE'; ";
    const std::string drop = "DROP TABLEGROUP billing_group; ";
    const std::string alter = "ALTER TABLEGROUP billing_group SHARDING='ADAPTIVE'; ";
    CHECK(checkSqlScript(dialect, create + alter + drop + create, language).ok());
    CHECK(checkSqlScript(dialect, alter, language).ok());
    CHECK(!checkSqlScript(dialect, create + drop + alter, language).ok());
    CHECK(!checkSqlScript(dialect, create + create, language).ok());
    language.oceanBaseVersion = parseEngineVersion("4.1.0");
    CHECK(has(*compile(dialect, create, language), DiagnosticCode::UnsupportedVersion));
    success(*compile(dialect, "CREATE TABLEGROUP billing_group;", language));
  }
  CHECK(checkSqlScript(Dialect::OceanBase,
      "CREATE TABLEGROUP GroupA; CREATE TABLEGROUP groupa; "
      "DROP TABLEGROUP GroupA; ALTER TABLEGROUP groupa SHARDING='NONE';").ok());
}

void invisibleColumnOrdinals() {
  for (const auto dialect : {Dialect::Oracle, Dialect::MySQL}) {
    const bool oracle = dialect == Dialect::Oracle;
    const std::string declarations = oracle ?
        "CREATE TABLE records (a NUMBER, b VARCHAR2(10) INVISIBLE, c NUMBER); "
        "ALTER TABLE records MODIFY (b VISIBLE); SELECT * FROM records;" :
        "CREATE TABLE records (a INT, b VARCHAR(10) INVISIBLE, c INT); "
        "ALTER TABLE records ALTER COLUMN b SET VISIBLE; SELECT * FROM records;";
    const auto compiled = compile(dialect, declarations);
    success(*compiled);
    const auto &query = compiled->model.queries.at(compiled->model.roots.back() - 1);
    const auto &columns = query.tables.at(0).definition->columns;
    CHECK(columns.size() == 3);
    CHECK(columns.at(0).name == (oracle ? "A" : "a"));
    CHECK(columns.at(1).name == (oracle ? "C" : "b"));
    CHECK(columns.at(2).name == (oracle ? "B" : "c"));
    CHECK(!columns.at(oracle ? 2 : 1).hidden);
    const auto generated = generateSql(compiled->model, dialect);
    CHECK(generated.ok());
    success(*compile(dialect, generated.sql));
  }
}
int main() {
  const std::vector<std::pair<const char *, std::function<void()>>> tests = {
      {"dialects", dialects},
      {"Spark and GoogleSQL preserve native query semantics in IR", warehouseSqlFrontends},
      {"Spark lateral views bind generated columns with scoped types", sparkGenerators},
      {"Spark typed literals preserve widths, precision and source ranges", sparkTypedLiterals},
      {"Spark tuple generators retain typed and nullable columns", sparkTupleGenerators},
      {"Spark FROM functions bind explicit LATERAL inputs and ON conditions", sparkTableFunctions},
      {"Athena CTAS binds storage properties and preserves result schema", athenaCtas},
      {"Athena UNLOAD preserves a bound source query and storage properties", athenaUnload},
      {"Athena external tables preserve Hive types, storage and lexer mode", athenaExternalTables},
      {"Athena partition maintenance preserves operations and known keys", athenaPartitionMaintenance},
      {"Aurora DSQL indexes retain job output and optimistic row-read semantics", auroraDsqlIndexesAndReads},
      {"Aurora DSQL columns retain storage mode and physical numeric facets", auroraDsqlColumnStorageAndFacets},
      {"Aurora DSQL sequences and identity retain cache and ownership", auroraDsqlSequenceOptionsAndIdentity},
      {"Aurora DSQL constraint jobs retain pending validation in the catalog", auroraDsqlConstraintValidationJobs},
      {"Aurora DSQL scripts model snapshot timing and rejected transaction boundaries", auroraDsqlTransactionState},
      {"Couchbase SQL++ preserves JSON access, missing values and raw projections", couchbaseSqlJsonAndProjection},
      {"Couchbase SQL++ binds case-sensitive document paths and lateral inputs", couchbaseSqlDocumentScope},
      {"Couchbase SQL++ stages row and group variable scopes", couchbaseSqlGroupingScope},
      {"Couchbase SQL++ binds document insert expressions to their source row", couchbaseDocumentInserts},
      {"Couchbase SQL++ binds update iteration variables per assignment", couchbaseDocumentUpdates},
      {"Couchbase SQL++ scopes and collections overlay the script catalog", couchbaseCollectionCatalog},
      {"Couchbase SQL++ binds index keys, hints and collection-local identity", couchbaseIndexCatalog},
      {"Vitess preserves shard targets, query offsets and list binds", vitessRoutingAndBindParameters},
      {"Vitess VSchema keeps routing declarations and binds known columns", vitessVSchemaLifecycle},
      {"Vitess inspection output and VEXPLAIN modes preserve native behavior", vitessInspectionAndExplain},
      {"Vitess sequence allocation binds counts, placement and registered table type", vitessSequenceAllocation},
      {"Db2 for i binds SQL and system identifiers to the same script objects", db2iSystemAndSqlNames},
      {"Db2 for i binds relative record numbers and ordered library lookup", db2iRecordNumbersAndLibraryList},
      {"Db2 for i LABEL preserves heading and text bindings", db2iLabelMetadata},
      {"Db2 for z/OS physical storage structure and canonical names", db2zStorageProfile},
      {"Db2 for z/OS table space allocation and range partitions", db2zTableSpaceProfile},
      {"Db2 for z/OS table placement is separate from SQL schema binding", db2zTablePlacement},
      {"MariaDB Oracle mode lexical and set operator semantics", mariaDbOracleQueryProfile},
      {"MariaDB Oracle mode declares native storage types", mariaDbOracleDeclaredTypes},
      {"Babelfish preserves percent row limits and native plan settings", babelfishQueryProfile},
      {"Babelfish applies rowversion configuration at native batch boundaries", babelfishBatchContext},
      {"SAP ASE preserves quote modes, pagination, isolation and table locking", sapAseProfile},
      {"SAP ASE SELECT INTO binds native types in the script catalog", sapAseSelectIntoAndTypes},
      {"SAP IQ preserves native type facets, dbspaces and cardinality", sapIqTypesAndStorage},
      {"SAP IQ indexes bind keys and preserve method-specific options", sapIqIndexDescriptor},
      {"Yellowbrick CTAS binds distribution, storage types and advisory constraints", yellowbrickTableLayout},
      {"Yellowbrick partition AST and IR retain temporal ranges and hash buckets", yellowbrickPartitionLayout},
      {"GoogleSQL UNNEST preserves value bindings and zero-based offsets", googleSqlValueSources},
      {"Spanner, Redshift and Snowflake preserve native syntax in IR", cloudSqlFrontends},
      {"Snowflake time travel and clones preserve snapshots and bound result shape", snowflakeTimeTravelModel},
      {"Impala, Dremio and Databend preserve storage layout and expression binding", lakehouseSqlFrontends},
      {"Kylin, SAP HANA and Phoenix preserve pagination, mutations and storage in IR", enterpriseSqlFrontends},
      {"Informix, Vertica, Teradata and Exasol preserve pagination and tables in IR", mppAndInformixFrontends},
      {"QuestDB, InfluxDB 3 and CnosDB preserve time and schema semantics in IR", timeSeriesSqlFrontends},
      {"CnosDB database options and altered schema survive lowering", cnosDbDatabaseAndSchemaModel},
      {"CnosDB inspection binds targets and native result columns", cnosDbInspectionModel},
      {"QuestDB temporal joins preserve timestamp overrides, typed keys and tolerance", questDbTimeJoinModel},
      {"TDengine and IoTDB preserve windows, table roles and TTL in IR", telemetrySqlFrontends},
      {"Cloudberry, RisingWave and Materialize retain DDL semantics in IR", streamingSqlFrontends},
      {"Greenplum CTAS and append-optimized storage preserve physical and catalog semantics", greenplumPhysicalTableModel},
      {"Ignite 2 cache options and Ignite 3 keys lower to IR", igniteSqlFrontends},
      {"Access and InterSystems preserve native query semantics in IR", accessAndInterSystemsFrontends},
      {"HSQLDB and Derby preserve column types, identity and CTAS mode in IR", embeddedJavaFrontends},
      {"YashanDB storage and KWDB time-series layout survive AST lowering", domesticSqlFrontends},
      {"Distributed table placement and partition rules survive lowering", shardSqlFrontends},
      {"SingleStore physical keys and series time survive lowering", singleStoreSqlFrontend},
      {"Hologres table properties retain typed column modes", hologresTableOptions},
      {"MonetDB merge table keys and partition bounds survive lowering", monetDbMergeTableModel},
      {"MonetDB schema selection survives transaction rollback and binds tables", monetDbSchemaSelection},
      {"MonetDB index kind, uniqueness spelling and table access reach the model", monetDbIndexAndAccessModel},
      {"MonetDB Unicode values and quoted names retain their source and bindings", monetDbUnicodeTokens},
      {"Firebolt table layout, index lifecycles and cloning are modeled", fireboltPhysicalTableModel},
      {"Firebolt Core preserves advisory keys and CTAS projection names", fireboltCoreCatalogModel},
      {"Synapse physical layout and informational keys are modeled", synapseDedicatedTableModel},
      {"Fabric Warehouse storage, desugared DDL and collation stay in its profile", fabricWarehouseStorageModel},
      {"Fabric Warehouse query order and QUALIFY aliases retain source and IR binding", fabricWarehouseQueryModel},
      {"EDB settings are transactional and change native types and null behavior", edbCompatibilityModel},
      {"EDB exponent range, identifier and routine parameters remain bound", edbLexicalRoutineModel},
      {"EDB binds transactional synonyms and redacts database link credentials", edbSynonymAndDatabaseLinkModel},
      {"EDB binds hierarchy parent, root and level expressions within each query", edbHierarchicalQueryModel},
      {"H2 compatibility modes preserve literal, temporal and sequence semantics", h2CompatibilityModel},
      {"MySQL NDB binds engine options and distinguishes physical index prefixes", mysqlNdbStorageModel},
      {"Drill workspace scopes, file names and metadata filters are modeled", drillWorkspaceAndFilesModel},
      {"Drill quote options affect script lexing, formatting and resumed sessions", drillQuoteModesFollowTheScript},
      {"Drill file macro schema types and source ranges reach the model", drillFileTableRetainsInlineTypes},
      {"CrateDB sharding, object paths and index options are modeled", crateDbTableModel},
      {"CrateDB object fields, projected arrays and the effective key policy reach the model", crateDbObjectExpressionModel},
      {"YDB parameters and table layout retain their types", ydbTableAndParameterModel},
      {"YDB secondary indexes and view hints persist across DDL", ydbIndexesThroughScriptContext},
      {"GBase table placement, logging and fragment predicates survive lowering", gBaseSqlFrontends},
      {"IoTDB tree paths, aligned schema and script types survive lowering", ioTDbTreeFrontend},
      {"XuguDB and GBase 8c preserve partition and distribution clauses", xuguAndGBase8cFrontends},
      {"GoldenDB and Manticore retain global indexes and full-text options", goldenDbAndManticoreFrontends},
      {"Transwarp table storage, secondary indexes and partition types survive lowering", transwarpSqlFrontends},
      {"Doltgres history and IvorySQL session modes survive lowering", doltgresAndIvorySqlFrontends},
      {"SUNDB placement and OSCAR tablespace settings survive lowering", sunDbAndOscarFrontends},
      {"Vastbase typed columns and HighGo schema selection survive lowering", vastbaseAndHighGoFrontends},
      {"HighGo binds TEXT array parameters and checks legacy DDL", highGoLegacyCompatibility},
      {"Flink streaming table attributes survive lowering", flinkFrontend},
      {"Cassandra and Scylla preserve CQL primary keys, TTL and read controls", cqlFrontends},
      {"CQL keyspace state shadows stale catalog relations and resolves USE", cqlKeyspaceCatalogModel},
      {"Pinot query settings apply to one request and reach the model", pinotRequestOptionsModel},
      {"Pinot table types, column roles and physical table names are modeled", pinotTableModel},
      {"SQL Anywhere paging keeps one-based positions, scoped types and cursor intent", sqlAnywherePagingAndScopeModel},
      {"ksqlDB retains Kafka source columns and window timing in the IR", ksqlStreamWindowModel},
      {"CUBRID serial values, paging and query hints reach the model", cubridSerialAndQueryModel},
      {"CUBRID collection types, comparison and query constructors reach the model", cubridCollectionModel},
      {"Druid ingestion retains overwrite intervals and script datasource columns", druidIngestionModel},
      {"CQL secondary index IR preserves selectors and Scylla local partition keys", cqlIndexModel},
      {"SQL Server hierarchyid methods parse, retain exact types and emit natively", sqlServerHierarchyId},
      {"SQL Server XML scalar methods retain XQuery literals and precise result types", sqlServerXmlScalars},
      {"SQL Server typed XML retains its collection and document facet", sqlServerTypedXml},
      {"SQL Server XML nodes exposes a context column to correlated methods", sqlServerXmlNodes},
      {"SQL Server XML mutations preserve the writable target and DML literal", sqlServerXmlMutations},
      {"MariaDB sequence expressions retain names, result types and evaluation order", mariaDbSequenceValues},
      {"MariaDB sequence DDL preserves typed bounds, storage and restart", mariaDbSequenceDdl},
      {"MariaDB anchored routine types keep native record scope and invisible fields", mariaDbRoutineAnchors},
      {"MariaDB Oracle-mode routines lower scoped cursor rows and conditions", mariaDbOracleRoutineScope},
      {"MySQL-family routine SET preserves ordered local assignments and native defaults", mySqlOrderedRoutineSet},
      {"Datetime zone operators preserve dialect precedence, result type and generation", timeZoneOperators},
      {"openGauss time-zone operators follow native compatibility mode and coercions", openGaussTimeZones},
      {"H2 time-zone operators preserve full zone operands, precision and version semantics", h2TimeZones},
      {"MySQL UTC casts preserve literal offsets, precision and TIMESTAMP operands", mySqlUtcCast},
      {"DuckDB and YugabyteDB time zone expressions keep native overload differences", compatibleTimeZones},
      {"Routine statement binding shares immutable scopes without changing local resolution", sharedRoutineBindings},
      {"Routine scope lookup preserves shadowing, batch declarations and implicit variables", routineScopeLookupPrecedence},
      {"MariaDB explicit row definitions expose field types and round trip", mariaDbExplicitRowShapes},
      {"Embedded SQL local bindings survive temporary macro scopes", embeddedSqlLocalBindingsSurviveMacroScope},
      {"MariaDB sequence storage facts follow declaration scope and conditional DDL", mariaDbSequenceContextTypes},
      {"visible columns follow each dialect's ordering rules", invisibleColumnOrdinals},
      {"Db2 frontend preserves native identifiers and read semantics", db2Frontend},
      {"Teradata SAMPLE binds strata and preserves SAMPLEID output type", teradataSampleModel},
      {"Teradata CTAS retains its source, columns, indexes and statistics policy", teradataCtasModel},
      {"HyperSQL preserves system-time periods, history bounds and parameter types", hsqlDbSystemTimeModel},
      {"Vertica projection DDL binds storage properties and the anchor scope", verticaProjectionModel},
      {"Db2 BUSINESS_TIME retains period columns and infers typed write bounds", db2BusinessTimeModel},
      {"PostgreSQL generated columns preserve storage and expression constraints", postgresVirtualGeneratedColumns},
      {"PostgreSQL only permits DEFAULT writes into verified generated columns", postgresGeneratedWrites},
      {"PostgreSQL ALTER generation expressions bind against the updated table", postgresAlterGenerationExpression},
      {"Db2 special registers retain session and datetime types", db2SpecialRegisters},
      {"Db2 session schema writes update only the relation namespace", db2SetSchema},
      {"Db2 SQL paths remain independent of the table namespace", db2RoutinePath},
      {"Oracle direct DELETE binds the target and read source separately", oracleDirectDelete},
      {"Set operators enforce engine versions, typing and precedence", versionedSetOperators},
      {"Db2 isolation tracks requested statement and session scopes", db2IsolationSettings},
      {"Derby MERGE binds write targets and table function source columns", derbyMergeModel},
      {"Derby triggers bind transition rows and preserve native definitions", derbyTriggerScopes},
      {"Informix preserves database and server qualifiers without local catalog contamination", informixQualifiedRelations},
      {"Informix database selection changes verified script scope", informixDatabaseSessions},
      {"Exasol preference terms bind to row sources and retain native order", exasolSkylineModel},
      {"Exasol hierarchy keeps native query ranges, cycle mode and bound output", exasolHierarchyModel},
      {"Exasol LOCAL aliases stay scoped, keep types and resolve forward references", exasolLocalAliasModel},
      {"Trino and PrestoSQL preserve row field names, positions and type facets", trinoRowFields},
      {"HyperSQL period predicates preserve operand shape, types and origin", hsqlDbPeriodPredicates},
      {"Derby cursor read modes and isolation retain a typed source clause", derbyCursorClauses},
      {"MariaDB RETURNING binds the write target and respects version limits", mariaDbReturning},
      {"H2 EXPLAIN retains the planned statement and execution mode", h2Explain},
      {"YugabyteDB table primary key and split bound metadata", yugabyteTableLayout},
      {"YugabyteDB EXPLAIN preserves distributed options and native plan identifiers", yugabyteExplainProfiles},
      {"YugabyteDB row locks retain alias and conflict policies", yugabyteRowLockProfiles},
      {"YugabyteDB builtin output descriptors follow the selected server release", yugabyteBuiltinRowTypes},
      {"PostgreSQL composite field selection preserves column and record scope", postgresCompositeFields},
      {"PostgreSQL user types participate in field analysis, enum checks and savepoint scope", postgresDeclaredTypeContext},
      {"H2 range and unnest row sources retain native column types and scope", h2RowFunctions},
      {"H2 typed tables expose declared column types", h2TypedTableSources},
      {"Doris wildcard replacements retain new output types and names", dorisWildcardReplacement},
      {"SQL Server full-text predicate targets, diagnostics and round trips", sqlServerFullTextPredicates},
      {"SQL Server statistics maintenance uses typed options and regenerates", sqlServerUpdateStatistics},
      {"SQL Server statistics DDL and filtered columns", sqlServerStatisticsDdl},
      {"PostgreSQL extended statistics syntax and IR round-trip", postgresStatistics},
      {"precedence", precedence},
      {"mysql", mysql},
      {"MySQL binary, introduced literals and JSON path operators", mySqlLiteralsAndJsonPaths},
      {"MySQL VALUES ROW and bounded recursive CTEs", mySqlValuesRowAndRecursiveLimit},
      {"MySQL JSON_VALUE return types and fallback policies", mysqlJsonValue},
      {"Oracle UPDATE qualifiers and explicit transactions", oracleQualifiedUpdateAndTransactions},
      {"Oracle session settings and schema resolution", oracleSessionSettings},
      {"Oracle flashback snapshots and version columns are typed", oracleFlashbackQueries},
      {"Oracle guarded DDL checks release updates and keeps guard semantics", oracleExistenceGuards},
      {"Oracle routine existence guards preserve signatures and implicit commits", oracleRoutineExistenceGuards},
      {"Oracle routine compilation preserves settings and invalidates affected signatures", oracleRoutineCompilation},
      {"MySQL index access classes preserve FULLTEXT parsers and spatial key constraints", mySqlSpecialIndexes},
      {"MySQL and MariaDB ALTER TABLE algorithms and locks retain effective native controls", mysqlOnlineAlterDirectives},
      {"TiDB version policy validates online ALTER algorithms as native assertions", tiDbOnlineAlterAssertions},
      {"TiDB partial indexes retain predicates, table scope and release boundaries", tiDbPartialIndexes},
      {"TiDB TTL preserves typed table retention and runtime effects", tiDbTableTtl},
      {"TiDB index options and native catalog output retain comments and visibility", tiDbIndexCatalogOptions},
      {"MySQL-family index changes preserve keys, guards, and each engine's input shape", mysqlFamilyAlterIndexes},
      {"MySQL-family script indexes follow scoped DDL and preserve guarded definitions", mysqlIndexScriptContext},
      {"MySQL-family functional index keys preserve syntax, binding, and native conversion", mysqlFunctionalIndexKeys},
      {"MySQL-family index visibility carries native spelling and version policy", mysqlIndexVisibility},
      {"MySQL and MariaDB MATCH AGAINST preserves native search modes and validates known columns", mySqlFullTextSearches},
      {"TiDB historical reads keep their own timestamp and catalog context", tiDbHistoricalQueries},
      {"TiDB EXPLAIN retains format, execution and connection semantics", tiDbExplainQueries},
      {"TiDB index advisor preserves its native options and embedded SQL", tiDbIndexAdvisorCommands},
      {"Oracle 23ai grouping aliases preserve input-column precedence and legacy conversion", oracleGroupingAliases},
      {"Oracle 26ai grouping positions respect session state and preserve grouping constants", oracleGroupingPositions},
      {"Oracle GROUP BY ALL derives whole eligible SELECT expressions", oracleGroupingAll},
      {"Oracle grouped wildcards expand verified slots without adding invisible fields", oracleGroupedWildcards},
      {"SQL Server STRING_AGG keeps ordering and bounded Unicode return type", sqlServerOrderedStringAgg},
      {"SQL Server analytic percentiles bind ordered values and window partitions", sqlServerExactPercentiles},
      {"SQL Server approximate percentiles bind fractions, ordering and versioned return types", sqlServerApproximatePercentiles},
      {"TiDB historical transaction scope tracks script and physical reads", tiDbHistoricalTransactions},
      {"SQL Server ranked full-text row sources expose KEY and RANK", sqlServerRankedFullTextRows},
      {"MySQL and TiDB JSON membership preserves predicate precedence", mysqlJsonMembership},
      {"PostgreSQL SQL/JSON queries bind PASSING and infer the result", postgresSqlJsonQuery},
      {"PostgreSQL IS JSON predicate and version", postgresJsonPredicates},
      {"PostgreSQL JSON operators retain overloads, precedence and bind types", postgresJsonOperators},
      {"PostgreSQL JSON_TABLE handles lateral type and column scope", postgresJsonTableSources},
      {"MySQL locking read AST, model, formatting and printing", mysqlLockingReads},
      {"PostgreSQL locking read AST, model, formatting and printing", postgresLockingReads},
      {"Oracle pagination count and percentage preserve expression scope", oraclePaginationExpressions},
      {"Oracle locking read AST, model, formatting and printing", oracleLockingReads},
      {"Oracle hierarchical queries preserve clause order, bindings and pseudocolumns", oracleHierarchyQueries},
      {"SQLite UPSERT branches preserve order, index targets and excluded row scopes", sqliteUpsertArms},
      {"SQLite join precedence, CROSS order, and USING columns follow native semantics", sqliteNativeJoinPrecedence},
      {"MariaDB, TiDB and OceanBase locking read round trips", mysqlCompatibleLockingReads},
      {"OceanBase table groups track case, versions and script declarations", oceanBaseTableGroupContext},
      {"MySQL row-lock clauses follow the exact server version", mysqlVersionedRowLocks},
      {"PostgreSQL DISTINCT ON keys, alias binding and generation", postgresDistinctOn},
      {"PostgreSQL RETURNING row aliases retain types, nullability, and whole rows", postgresReturningRows},
      {"PostgreSQL identity overrides and conflict operator classes round-trip", postgresIdentityOverridesAndInference},
      {"MySQL partition definitions retain tuple bounds and comments", mysqlPartitionLayouts},
      {"SQL Server table-valued functions and APPLY", sqlServerTableFunctions},
      {"SQL Server FOR JSON and XML preserve serialized output shape", sqlServerSerializedOutput},
      {"postgresql", postgres},
      {"oracle", oracle},
      {"sqlserver", sqlserver},
      {"sqlite", sqlite},
      {"scope and catalog", scopes},
      {"vendor profiles carry native syntax and resolved types into IR", compatibleProductFrontends},
      {"TiDB native grammar, escape bytes and default expressions",tidbNativeGrammarEdges},
      {"TiDB historical DDL recovery is separate from live table binding", tiDbRecovery},
      {"MySQL-family native function spacing and IGNORE_SPACE",mysqlNativeFunctionSpacing},
      {"ALL quantifier normalization and native aggregate signatures",explicitFunctionAll},
      {"Oracle anonymous inline view binding and generation",oracleAnonymousInlineViews},
      {"SQLite predicate precedence and asymmetric BETWEEN bounds",sqlitePredicatePrecedence},
      {"SQL Server DDL grammar and generation boundaries",sqlServerDdlBoundaries},
      {"SQL Server filtered-index shapes and DISTINCT predicate",sqlServerFilteredIndexes},
      {"SQL Server 2025 JSON grouping aggregates", sqlServerJsonAggregates},
      {"Dialect feature policies and owning model profile", dialectFeatureProfiles},
      {"openGauss mode preserves native arithmetic and empty-string semantics", openGaussProfileAndCompatibility},
      {"openGauss upsert binds incoming values and guards mode and version", openGaussUpsert},
      {"Oracle SQL macros bind table and column-name descriptors", oracleSqlMacroDescriptors},
      {"CTE lexical scopes resolve shadowing within each dialect", cteLexicalScopes},
      {"long CTE chains reuse types bound by earlier queries", longCteTypeDependencies},
      {"MySQL expanded SELECT depth only counts referenced query blocks", mySqlExpandedSelectNesting},
      {"openGauss JSON operators preserve the available native overloads", openGaussJsonOperatorCapabilities},
      {"Oracle package specifications publish table and scalar SQL macros", oraclePackageSqlMacros},
      {"CockroachDB UPSERT retains primary-key and result-set semantics", cockroachNativeUpsert},
      {"CockroachDB historical reads inherit a statement-wide timestamp and defer current metadata", cockroachHistoricalReads},
      {"CockroachDB historical transaction modes bind the script snapshot until the transaction ends", cockroachSnapshotTransactions},
      {"CockroachDB EXPLAIN modes carry an exact executable plan description", cockroachExplainModes},
      {"native builtin variants follow the product, catalog schema and operand types", cockroachNativeBuiltinProfiles},
      {"openGauss database creation carries a typed compatibility option", openGaussDatabaseProperties},
      {"SQL Server structured JSON constructors and result types",sqlServerJsonConstructors},
      {"SQL Server structured CONVERT/TRY conversions and type binding",sqlServerConversions},
      {"PostgreSQL bare projection keywords and named-type literals",postgresProjectionKeywords},
      {"PostgreSQL column, function, type and relation name contexts",postgresIdentifierContexts},
      {"PostgreSQL pagination expressions, binding and primary grammar",postgresPaginationExpressions},
      {"SQLite pagination expressions, comma order and isolated scope",sqlitePaginationExpressions},
      {"PostgreSQL 16+ anonymous derived-table binding and generation",postgresAnonymousDerivedTables},
      {"PostgreSQL non-associative operators and restricted BETWEEN bounds",postgresNonAssociativeExpressions},
      {"Oracle 19c literal/arithmetic row limiting and explicit scope",oraclePaginationLiterals},
      {"SQL Server assignment/string aliases and boolean-word identifiers",sqlServerProjectionAliases},
      {"SQL Server arithmetic row limits and TOP token boundaries",sqlServerPaginationExpressions},
      {"SQLite GLOB predicates, nullability and target boundaries",sqliteGlobPredicates},
      {"TiDB closed column types, constraints and generated-column rules",tidbDdlProductionBoundaries},
      {"SQL Server keyword roles, value keywords and batch boundaries",sqlServerKeywordContexts},
      {"PostgreSQL zero-column tables and server-chosen index names",postgresqlOptionalDdlNames},
      {"MySQL-family regex predicate structure and boundaries",mysqlRegexpGrammar},
      {"MySQL-family DELETE targets, aliases and modifier productions",mysqlDeleteProductions},
      {"MySQL-family window argument productions and routine-local binding",mysqlWindowArgumentProductions},
      {"MySQL-family temporal grammar and intrinsic types",mysqlTemporalGrammar},
      {"upstream grammar rejection and dialect boundaries",upstreamGrammarBoundaries},
      {"explicit LIKE ESCAPE syntax and generation",explicitLikeEscape},
      {"sqlite empty IN and compact null predicates", sqliteEmptyInAndNullTests},
      {"source and recovery", sourceAndRecovery},
      {"limits and long chains", limits},
      {"ownership and parallelism", ownershipAndParallelism},
      {"nested queries and CASE", nestedQueriesAndCases},
      {"correlated scope and model ownership", correlatedScopeAndOwnership},
      {"inferred shape budgets", inferredShapeBudgets},
      {"DML statements and ownership", dmlStatementsAndOwnership},
      {"DML dialect extensions", dmlDialectExtensions},
      {"DML binding and errors", dmlBindingAndErrors},
      {"JOIN trees and merged columns", joinTreesAndMergedColumns},
      {"subquery predicates and limits", subqueryPredicatesAndLimits},
      {"routine calls and catalog validation",
       routineCallsAndCatalogValidation},
      {"DDL core and owning model", ddlCoreAndOwningModel},
      {"DDL dialect cases", ddlDialectCases},
      {"DDL boundaries and transaction effects", ddlBoundariesAndEffects},
      {"DDL validation and literal modes", ddlValidationAndLiteralModes},
      {"canonical SQL round trips", canonicalSqlRoundTrips},
      {"generation safety and budgets", generationSafetyAndBudgets},
      {"set operations and output scopes",setOperationsAndOutputScopes},
      {"duplicate assignments",duplicateAssignmentsRespectDialectRules},
      {"NULL-safe and pattern predicates",nullSafeAndPatternPredicates},
      {"positional and DISTINCT order scopes",positionalAndDistinctOrderScopes},
      {"grouped column semantics",groupedColumnSemantics},
      {"PostgreSQL source structure",postgresqlSourceStructure},
      {"named windows and semantic rules",namedWindowsAndSemanticRules},
      {"SQL Server 2022 named windows resolve components and inline for older targets", sqlServerNamedWindows},
      {"windows and dialect diagnostics",windowsAndDialectDiagnostics},
      {"cross-dialect clause semantics", crossDialectClauseSemantics},
      {"window exclusions and typed frames",windowExclusionsAndTypedFrames},
      {"source-preserving formatting",sourcePreservingFormatting},
      {"MERGE statements and branch scopes",mergeStatementsAndBranchScopes},
      {"script declaration context",scriptDeclarationContexts},
      {"PostgreSQL ordered transactional search_path", postgresSearchPathContexts},
      {"filtered aggregate semantics",filteredAggregates},
      {"predicate/scalar environments",predicateAndScalarEnvironments},
      {"condition types and quoted routines",conditionTypesAndQuotedRoutines},
      {"output aliases and clause scopes",outputAliasScopes},
      {"operator catalog and resolved routine facts",operatorCatalogAndRoutineFacts},
      {"MySQL typed inspection statements",mysqlInspectionStatements},
      {"PostgreSQL and Oracle table lock model",tableLockStatements},
      {"PostgreSQL row security flags and transaction scope",rowSecurityFlagsStayInTheScriptTransaction},
      {"grouping sets and bounded expansion",groupingSetsAndBoundedExpansion},
      {"PostgreSQL grouping quantifiers normalize bound duplicates and support safe downgrade", postgresGroupingQuantifier},
      {"PostgreSQL 19 conflict selection binds incoming rows and preserves row locks", postgresConflictSelect},
      {"Spanner change stream readers preserve parameter types and native row shapes", spannerChangeReadModel},
      {"Spanner PostgreSQL change streams preserve tracking modes and typed options", spannerChangeStreamModel},
      {"PostgreSQL 19 window NULL treatment preserves named frames and checks target versions", postgresWindowNullTreatments},
      {"PostgreSQL 19 COPY JSON retains stream options and gates target versions", postgresCopyJson},
      {"Oracle, MySQL and SQL Server window modifiers use their own syntax and version policy", dialectWindowModifiers},
      {"ClickHouse time-series fill and interpolation preserve AST, model and format", clickHouseTimeSeriesFill},
      {"H2 keyed MERGE lowering and native generation", h2KeyedMerge},
      {"DuckDB COLUMNS selectors expand known fields with native ordering", duckDbColumnsSelectors},
      {"DuckDB list lambdas bind case-sensitive lexical parameters", duckDbListLambdas},
      {"DuckDB wildcard modifiers preserve expansion and binding order",duckDbWildcardModifiers},
      {"formatting configuration",formattingConfiguration},
      {"OceanBase table options and configurable alignment",formattingOceanBaseDdlOptions},
      {"Spanner views preserve declared security modes and source ranges", spannerViewSecurityModel},
      {"Spanner views retain binding-based dependencies across catalog layers", spannerViewDependencyModel},
      {"formatting keeps column length and precision with their type", formattingTypeModifiers},
      {"Redshift SUPER row sources retain correlation and typed outputs", redshiftSuperRowSourceModel},
      {"Redshift SUPER settings preserve attribute spelling and transaction scope", redshiftSuperSessionSettings},
      {"SQL outline and original source ranges",sourceOutlineNavigatesNestedSql},
      {"EDB public package types bind to external routine records and cursors", edbPublicPackageTypeBindings},
      {"SQLite JSON row sources bind visible and hidden fields", sqliteJsonRowSources},
      {"malformed inputs", malformedInputs}};
  int failed = 0;
  for (const auto &test : tests) {
    try {
      test.second();
      std::cout << "PASS " << test.first << '\n';
    } catch (const std::exception &error) {
      ++failed;
      std::cerr << "FAIL " << test.first << ": " << error.what() << '\n';
    }
  }
  return failed ? 1 : 0;
}
