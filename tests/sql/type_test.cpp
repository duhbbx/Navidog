#include "navidog/sql/compiler/compiler.hpp"
#include "navidog/sql/compiler/conversion.hpp"
#include "navidog/sql/compiler/formatter.hpp"
#include "navidog/sql/compiler/script_context.hpp"
#include <future>
#include <iostream>
#include <stdexcept>
using namespace navidog::sql::compiler;
void check(bool yes,const char *text){if(!yes)throw std::runtime_error(text);}
std::unique_ptr<Compilation> parse(Dialect d,const std::string &sql,const CatalogSnapshot *catalog=nullptr,NameResolutionContext names={}) {
  auto c=compile(d,sql,{},catalog,std::move(names));
  if(!c->ok())throw std::runtime_error(c->diagnostics.empty()?"no model":c->diagnostics.front().message+" in "+sql);
  return c;
}
SqlType declared(Dialect d,const std::string &text) {
  auto c=parse(d,"CREATE TABLE t(c "+text+");");
  auto type=resolveDeclaredType(c->model[0].ddl->definitions[0].type,d);
  check(type.error.empty(),"type resolution failed");return type.type;
}
const SqlType &projected(const Compilation &c,std::size_t column=0) {
  const auto &q=c.model.front();return c.model.types.get(q.expressions.at(q.projections.at(column).expression).sqlType);
}
void h2PostgresTypeAndCatalogModes() {
  const auto compiled = parse(Dialect::H2,
      "SET MODE PostgreSQL; CREATE TABLE ledger (value_num NUMERIC); "
      "SELECT value_num, CAST(1 AS MONEY), CAST(1 AS OID), GREATEST(NULL, 12), "
      "LOG(100), EXTRACT(DOW FROM DATE '2026-12-06'), ARRAY_SLICE(ARRAY[1,2,3], 0, 5) FROM ledger; "
      "SET MODE REGULAR; SELECT value_num, CAST(1 AS NUMERIC) FROM ledger;");
  const auto &model = compiled->model;
  const auto type = [&](const ModelStatement &query, std::size_t projection) -> const SqlType & {
    return model.types.get(query.expressions.at(query.projections.at(projection).expression).sqlType);
  };
  const auto &pg = model.at(model.roots.at(2) - 1);
  const auto &regular = model.at(model.roots.at(4) - 1);
  check(pg.h2ActiveMode == SqlExtension::H2Postgres && regular.h2ActiveMode == SqlExtension::None,
        "H2 IR lost the effective per-statement mode");
  check(type(pg, 0).flavor == "decfloat" && type(pg, 0).precision == 100000,
        "H2 PostgreSQL unsized NUMERIC must be a 100000-digit decimal float");
  check(type(pg, 1).family == TypeFamily::Decimal && type(pg, 1).precision == 19 && type(pg, 1).scale == 2,
        "H2 PostgreSQL MONEY lost its fixed decimal domain");
  check(type(pg, 2).family == TypeFamily::Integer && type(pg, 2).bits == 32,
        "H2 PostgreSQL OID lost its integer representation");
  check(type(pg, 3).family == TypeFamily::Integer && type(pg, 3).nullability == Nullability::NotNull,
        "H2 PostgreSQL GREATEST must ignore a NULL alongside a known non-NULL value");
  check(type(pg, 4).family == TypeFamily::Floating && type(pg, 4).bits == 64,
        "H2 LOG lost its double result");
  check(type(pg, 5).family == TypeFamily::Integer && type(pg, 5).bits == 32,
        "H2 EXTRACT except EPOCH must produce INTEGER");
  check(type(pg, 6).arrayDimensions == 1 && type(pg, 6).family == TypeFamily::Integer,
        "H2 ARRAY_SLICE lost its input's array type");
  check(type(regular, 0) == type(pg, 0) && type(regular, 1).flavor != "decfloat",
        "H2 SET MODE reinterpreted an existing field or failed to change a new cast");
}
void h2MsSqlServerModeTypes() {
  const auto compilation = parse(Dialect::H2,
      "SET MODE MSSQLServer; SELECT 'east' + 'west', '5' + 4, 0xFE00, "
      "CAST(NULL AS SMALLMONEY), CAST(NULL AS DATETIME2), CAST(NULL AS DATETIMEOFFSET(6)), "
      "CAST(NULL AS SMALLDATETIME), CAST(NULL AS UNIQUEIDENTIFIER);");
  const auto &model = compilation->model;
  const auto &query = model.at(model.roots.at(1) - 1);
  const auto type = [&](std::size_t index) -> const SqlType & {
    return model.types.get(query.expressions.at(query.projections.at(index).expression).sqlType);
  };
  check(query.h2ActiveMode == SqlExtension::H2MsSqlServer && valueCategory(type(0)) == ValueType::String &&
        type(1).family == TypeFamily::Integer && type(2).length == 2,
        "H2 MSSQLServer lost concatenation, numeric coercion, or hexadecimal binary width");
  check(type(3).family == TypeFamily::Decimal && type(3).precision == 10 && type(3).scale == 4 &&
        type(4).family == TypeFamily::Timestamp && type(4).precision == 7 &&
        type(5).family == TypeFamily::Timestamp && type(5).timeZone == TimeZoneKind::With &&
        type(5).precision == 6 && type(6).precision == 0,
        "H2 MSSQLServer lost the native dimensions of a compatibility type");
  check(type(7).opaqueName == std::vector<std::string>{"UUID"}, "H2 MSSQLServer UNIQUEIDENTIFIER did not resolve to UUID");
}
void h2MySqlModeTypes() {
  const auto compilation = parse(Dialect::H2,
      "SELECT 0xFF; SET MODE MySQL; "
      "CREATE TABLE ledger (entered DATETIME(3), fiscal_year YEAR(4)); "
      "SELECT 0xFF, 0x, entered, fiscal_year FROM ledger; "
      "SET MODE MariaDB; SELECT 0x0102; SET MODE REGULAR; SELECT 0xFF;");
  const auto &program = compilation->model;
  const auto projection = [&](std::size_t statement, std::size_t column) -> const SqlType & {
    const auto &query = program.at(program.roots.at(statement) - 1);
    return program.types.get(query.expressions.at(query.projections.at(column).expression).sqlType);
  };
  check(projection(0, 0).family == TypeFamily::Integer && projection(7, 0).family == TypeFamily::Integer,
        "H2 Regular lost its hexadecimal integer type around mode changes");
  check(projection(3, 0).family == TypeFamily::VarBinary && projection(3, 0).length == 1 &&
        projection(3, 1).family == TypeFamily::VarBinary && projection(3, 1).length == 0 &&
        projection(5, 0).family == TypeFamily::VarBinary && projection(5, 0).length == 2,
        "H2 MySQL-family hexadecimal data must retain binary width, including zero bytes");
  check(projection(3, 2).family == TypeFamily::Timestamp && projection(3, 2).precision == 3 &&
        projection(3, 3).family == TypeFamily::Integer && projection(3, 3).bits == 16,
        "H2 MySQL-family DATETIME and YEAR must use H2 storage types");
}
void firebirdExtendedTypes() {
  constexpr auto fb = Dialect::Firebird;
  const auto wide = declared(fb, "INT128");
  check(wide.family == TypeFamily::Integer && wide.bits == 128 && wide.unsignedInteger == false,
        "Firebird INT128 lost its signed range");
  const auto decimal = declared(fb, "DECIMAL");
  const auto numeric = declared(fb, "NUMERIC(4,2)");
  check(decimal.precision == 9 && decimal.bits == 32 && numeric.bits == 16 && numeric.scale == 2,
        "Firebird fixed-point declarations use different physical domains");
  const auto decfloat = catalogTypeFromText(fb, "decfloat(16)");
  const auto zoned = catalogTypeFromText(fb, "timestamp with time zone");
  check(decfloat && decfloat->precision == 16 && decfloat->flavor == "firebird-decfloat",
        "Firebird decimal floating-point catalog type was confused with binary FLOAT");
  check(zoned && zoned->family == TypeFamily::Timestamp && zoned->timeZone == TimeZoneKind::With &&
        zoned->precision == 4, "Firebird zoned time lost its fractional precision or zone");

  const std::string source = "SELECT 2147483648, -2147483648, 9223372036854775808, -9223372036854775808, "
      "170141183460469231731687303715884105727, -170141183460469231731687303715884105728, "
      "170141183460469231731687303715884105728, 92233720368547758.08, "
      "CAST(1 AS INT128) * 3.14, CAST(1 AS BIGINT) / 2, "
      "CAST(1 AS DECFLOAT(16)) + CAST(2 AS DECFLOAT(16)), CAST(1 AS DECFLOAT(16)) * 2, "
      "CAST(1 AS FLOAT(24)), CAST(1 AS FLOAT(25)) FROM RDB$DATABASE;";
  const auto values = parse(fb, source);
  check(projected(*values, 0).bits == 64 && projected(*values, 1).bits == 32 &&
        projected(*values, 2).bits == 128 && projected(*values, 3).bits == 64,
        "Firebird integer literals lost asymmetric signed boundaries");
  check(projected(*values, 4).bits == 128 && projected(*values, 5).bits == 128 &&
        projected(*values, 6).family == TypeFamily::Floating && projected(*values, 6).precision == 34,
        "Firebird literal overflow must promote only past the signed 128-bit boundary");
  check(projected(*values, 7).bits == 128 && projected(*values, 7).scale == 2 &&
        projected(*values, 8).family == TypeFamily::Decimal && projected(*values, 8).scale == 2 &&
        projected(*values, 9).family == TypeFamily::Integer && projected(*values, 9).bits == 128,
        "Firebird exact numeric arithmetic changed width or scale");
  check(projected(*values, 10).precision == 16 && projected(*values, 11).precision == 34 &&
        projected(*values, 12).bits == 32 && projected(*values, 13).bits == 64,
        "Firebird arithmetic or FLOAT precision lost the decimal and binary distinction");
  const auto generated = generateSql(values->model, fb);
  check(generated.ok() && generated.sql.find("AS INT128") != std::string::npos &&
        generated.sql.find("AS DECFLOAT(16)") != std::string::npos, "Firebird built-in type names were quoted as domains");
  const auto replay = parse(fb, generated.sql);
  for (std::size_t i = 0; i < 14; ++i)
    check(projected(*replay, i) == projected(*values, i), "Firebird generated SQL changed a result type");
  const auto aggregates = parse(fb, "SELECT SUM(CAST(1 AS BIGINT)), AVG(CAST(1 AS BIGINT)), "
      "SUM(CAST(1 AS DECFLOAT(16))), AVG(CAST(1 AS DECFLOAT(16))), "
      "MIN(CAST(1 AS NUMERIC(10,3))) FROM RDB$DATABASE;");
  check(projected(*aggregates, 0).bits == 128 && projected(*aggregates, 1).bits == 64 &&
        projected(*aggregates, 2).precision == 34 && projected(*aggregates, 3).precision == 16 &&
        projected(*aggregates, 4).scale == 3 && projected(*aggregates, 0).nullability == Nullability::Nullable,
        "Firebird aggregate promotions or NULL handling do not match the native result");
  const auto ddl = convertSql(fb, Dialect::PostgreSQL, "CREATE TABLE t (x DECIMAL(19,0));");
  check(!ddl.ok() && ddl.sql.empty(), "Firebird physical decimal range was silently narrowed");

  const auto nullArithmetic = parse(fb, "SELECT CAST(1 AS REAL)+NULL, CAST(1 AS NUMERIC(9,2))*NULL, "
      "NULL / CAST(1 AS BIGINT), CAST(1 AS DECFLOAT(16))/NULL FROM RDB$DATABASE;");
  check(projected(*nullArithmetic, 0).bits == 64 && projected(*nullArithmetic, 1).scale == 4 &&
        projected(*nullArithmetic, 2).bits == 128 && projected(*nullArithmetic, 3).precision == 16 &&
        projected(*nullArithmetic, 2).nullability == Nullability::Nullable,
        "Firebird untyped NULL did not participate in native arithmetic promotion");
  const auto hex = parse(fb, "SELECT 0xffffffff, 0x000000001, 0x80000000000000000000000000000000 FROM RDB$DATABASE;");
  check(projected(*hex, 0).bits == 32 && projected(*hex, 1).bits == 64 && projected(*hex, 2).bits == 128 &&
        projected(*hex, 2).unsignedInteger == false, "Firebird hexadecimal literal lost its signed width");
  const auto hexReplay = generateSql(hex->model, fb);
  check(hexReplay.ok() && hexReplay.sql.find("0x80000000000000000000000000000000") != std::string::npos,
        "Firebird hexadecimal literal failed to round trip");

  LanguageOptions legacy;
  legacy.nativeProductVersion = parseEngineVersion("3.0.13");
  const std::string legacySql = "SELECT CAST(1 AS FLOAT(7)), CAST(1 AS FLOAT(8)), CAST(5 AS BIGINT)/2 FROM RDB$DATABASE;";
  const auto old = compile(fb, legacySql, legacy);
  check(old->ok() && projected(*old, 0).bits == 32 && projected(*old, 1).bits == 64 && projected(*old, 2).bits == 64,
        "Firebird 3 used Firebird 4 floating-point precision or integer arithmetic");
  const auto converted = generateSql(old->model, fb);
  check(converted.ok() && converted.sql.find("DOUBLE PRECISION") != std::string::npos,
        "Firebird FLOAT regeneration lost precision across server versions");
  check(projected(*parse(fb, converted.sql), 1).bits == 64,
        "regenerated Firebird 3 FLOAT changed storage width on Firebird 4 or newer");
}
void firebirdDecimalSessionContext() {
  constexpr auto fb = Dialect::Firebird;
  const auto session = parse(fb, "SET DECFLOAT ROUND HALF_EVEN; SET DECFLOAT TRAPS TO OVERFLOW; "
      "SAVEPOINT checkpoint; SET DECFLOAT ROUND FLOOR; SET DECFLOAT TRAPS TO; "
      "ROLLBACK TO SAVEPOINT checkpoint; SELECT 1 FROM RDB$DATABASE; COMMIT; "
      "ALTER SESSION RESET; SELECT 2 FROM RDB$DATABASE;");
  const auto root = [&](std::size_t index) -> const ModelStatement & {
    return session->model.at(session->model.roots.at(index) - 1);
  };
  check(root(0).firebirdSession && root(0).transactionEffect == TransactionEffect::NonTransactionalWithoutCommit,
        "Firebird DECFLOAT setting was treated as transactional");
  check(root(3).context.firebirdDecFloat.rounding == FirebirdDecFloatRounding::HalfEven &&
        root(6).context.firebirdDecFloat.rounding == FirebirdDecFloatRounding::Floor &&
        root(6).context.firebirdDecFloat.traps && root(6).context.firebirdDecFloat.traps->mask == 0,
        "Firebird rollback restored the DECFLOAT session settings or lost explicit empty traps");
  check(root(8).transactionEffect == TransactionEffect::Dynamic &&
        !root(9).context.firebirdDecFloat.rounding && !root(9).context.firebirdDecFloat.traps,
        "Firebird reset guessed the connection's initial DECFLOAT settings");
  check(dumpAST(*session).find("\"traps\":[\"OVERFLOW\"]") != std::string::npos &&
        dumpModel(*session).find("\"firebirdDecFloatRounding\":\"FLOOR\"") != std::string::npos,
        "Firebird session settings or their effective context were omitted from the compiler output");
}
void firebirdTimeZoneExpressions() {
  constexpr auto fb = Dialect::Firebird;
  const auto session = parse(fb, "SET TIME ZONE '+05:30'; SET DECFLOAT ROUND FLOOR; SAVEPOINT mark; "
      "SET TIME ZONE '-03:45'; ROLLBACK TO SAVEPOINT mark; "
      "SELECT TIME '12:00:00' AT LOCAL, TIMESTAMP '2026-12-04 12:00:00' AT TIME ZONE NULL, "
      "EXTRACT(TIMEZONE_MINUTE FROM CURRENT_TIME), EXTRACT(SECOND FROM CURRENT_TIME) FROM RDB$DATABASE; "
      "SET TIME ZONE LOCAL; SELECT 1 FROM RDB$DATABASE; SET TIME ZONE 'UTC'; COMMIT; "
      "ALTER SESSION RESET; SELECT 2 FROM RDB$DATABASE;");
  const auto root = [&](std::size_t index) -> const ModelStatement & {
    return session->model.at(session->model.roots.at(index) - 1);
  };
  const auto setting = std::get_if<FirebirdTimeZoneSetting>(&root(0).firebirdSession->action);
  check(setting && setting->zone == "+05:30" && root(0).transactionEffect == TransactionEffect::NonTransactionalWithoutCommit,
        "Firebird SET TIME ZONE did not lower as attachment state");
  check(root(5).context.firebirdTimeZone && *root(5).context.firebirdTimeZone == "-03:45" &&
        root(5).context.firebirdDecFloat.rounding == FirebirdDecFloatRounding::Floor,
        "Firebird rollback or time zone setting changed the attachment settings");
  check(!root(7).context.firebirdTimeZone && root(7).context.firebirdDecFloat.rounding == FirebirdDecFloatRounding::Floor &&
        !root(11).context.firebirdTimeZone && !root(11).context.firebirdDecFloat.rounding,
        "Firebird LOCAL guessed the default zone or reset unrelated state");
  const auto projection = [&](std::size_t index) -> const SqlType & {
    const auto &q = root(5);
    return session->model.types.get(q.expressions.at(q.projections.at(index).expression).sqlType);
  };
  check(projection(0).family == TypeFamily::Time && projection(0).timeZone == TimeZoneKind::With && projection(0).precision == 4 &&
        projection(1).family == TypeFamily::Timestamp && projection(1).timeZone == TimeZoneKind::With &&
        projection(1).nullability == Nullability::Nullable,
        "Firebird AT lost the native result zone, family or NULL propagation");
  check(projection(2).family == TypeFamily::Integer && projection(2).bits == 16 &&
        projection(3).family == TypeFamily::Decimal && projection(3).bits == 32 && projection(3).scale == 4,
        "Firebird EXTRACT changed the native descriptor type");
  check(dumpAST(*session).find("\"timeZone\":\"+05:30\"") != std::string::npos &&
        dumpModel(*session).find("\"firebirdTimeZone\":\"-03:45\"") != std::string::npos,
        "Firebird time zone spelling or effective state was omitted from the compiler output");
  const std::string sql = "SELECT TIME '12:00:00' AT TIME ZONE 'UTC' AT LOCAL FROM RDB$DATABASE;";
  const auto native = convertSql(fb, fb, sql);
  check(native.ok() && projected(*parse(fb, native.sql)).timeZone == TimeZoneKind::With,
        "Firebird AT lost its type after native regeneration");
  check(!convertSql(fb, Dialect::PostgreSQL, sql).ok() &&
        !convertSql(fb, Dialect::PostgreSQL, "SET TIME ZONE LOCAL").ok(),
        "Firebird time zone behavior crossed into a different session model");
  ConversionOptions legacy;
  legacy.targetLanguage.emplace().nativeProductVersion = parseEngineVersion("3.0.13");
  check(!convertSql(fb, fb, sql, legacy).ok() &&
        !convertSql(fb, fb, "SELECT EXTRACT(TIMEZONE_HOUR FROM CURRENT_TIME) FROM RDB$DATABASE;", legacy).ok(),
        "Firebird zone expressions bypassed the target version boundary");
}
void firebirdTemporalLiterals() {
  constexpr auto fb = Dialect::Firebird;
  const std::string sql =
      "SELECT TIME '12:00:00 America/New_York', TIMESTAMP '2026-07-10 12:00:00-04:00', "
      "TIME '02:15.1234', TIMESTAMP '2026-07-10' FROM RDB$DATABASE";
  const auto typed = parse(fb, sql);
  check(projected(*typed, 0).family == TypeFamily::Time && projected(*typed, 0).timeZone == TimeZoneKind::With &&
        projected(*typed, 1).family == TypeFamily::Timestamp && projected(*typed, 1).timeZone == TimeZoneKind::With &&
        projected(*typed, 2).timeZone == TimeZoneKind::Without && projected(*typed, 3).timeZone == TimeZoneKind::Without,
        "Firebird typed literals lost the zone selected by the value");
  const auto emitted = convertSql(fb, fb, sql);
  check(emitted.ok() && emitted.sql.find("TIMESTAMP '2026-07-10 12:00:00-04:00'") != std::string::npos &&
        projected(*parse(fb, emitted.sql), 1) == projected(*typed, 1),
        "Firebird zoned literal spelling or type changed after regeneration");
  const auto diagnostic = compile(fb, "SELECT TIME /* zone */ '12:00:00+14:01' FROM RDB$DATABASE");
  check(!diagnostic->ok() && diagnostic->syntaxValid &&
        diagnostic->source.slice(diagnostic->diagnostics.front().range) == "+14:01",
        "Firebird offset diagnostic did not highlight the written zone");

  ConversionOptions legacyTarget;
  legacyTarget.targetLanguage.emplace().nativeProductVersion = parseEngineVersion("3.0.13");
  check(!convertSql(fb, fb, sql, legacyTarget).ok() &&
        !convertSql(fb, fb, "SELECT TIME '12:34.01' FROM RDB$DATABASE", legacyTarget).ok() &&
        convertSql(fb, fb, "SELECT TIME '12:34:56.1234', DATE '4 DEC 2026' FROM RDB$DATABASE", legacyTarget).ok(),
        "Firebird downgrade emitted a zoned literal or changed the parsed clock value");
  ConversionOptions legacySource;
  legacySource.language.nativeProductVersion = parseEngineVersion("3.0.13");
  legacySource.targetLanguage.emplace().nativeProductVersion = parseEngineVersion("5.0.4");
  check(!convertSql(fb, fb, "SELECT TIME '12:34-14:00' FROM RDB$DATABASE", legacySource).ok() &&
        !convertSql(fb, fb, "SELECT DATE 'TODAY' FROM RDB$DATABASE", legacySource).ok() &&
        convertSql(fb, fb, "SELECT DATE '2026-12-04' FROM RDB$DATABASE", legacySource).ok(),
        "Firebird upgrade changed a legacy date or clock literal");
}
void firebirdStringLiterals() {
  constexpr auto fb = Dialect::Firebird;
  const std::string sql = "SELECT X'55 54' /* bytes */ '43' AS octets, "
      "'a''b' /* text */ 'c' AS text_value, X'' AS empty FROM RDB$DATABASE";
  const auto source = parse(fb, sql);
  const auto &query = source->model.front();
  const auto &bytes = query.expressions.at(query.projections[0].expression);
  const auto &text = query.expressions.at(query.projections[1].expression);
  check(bytes.kind == ExprKind::BinaryLiteral && bytes.value == "555443" &&
        text.kind == ExprKind::String && text.value == "a'bc",
        "Firebird segmented literals did not produce one typed value");
  check(projected(*source).family == TypeFamily::Binary && projected(*source).length == 3 &&
        projected(*source).characterSet == std::vector<std::string>{"OCTETS"} &&
        projected(*source, 2).length == 0,
        "Firebird binary literals lost their fixed byte width or charset");
  const auto formatted = formatSql(fb, sql);
  check(formatted.ok() && formatted.sql.find("/* bytes */") != std::string::npos &&
        formatted.sql.find("/* text */") != std::string::npos && parse(fb, formatted.sql)->ok(),
        "Firebird formatter changed a segmented literal or lost its comments");
  ConversionOptions oldTarget;
  oldTarget.targetLanguage.emplace().nativeProductVersion = parseEngineVersion("3.0.13");
  const auto compact = convertSql(fb, fb, sql, oldTarget);
  check(compact.ok() && compact.sql.find("X'555443'") != std::string::npos &&
        compact.sql.find("'a''bc'") != std::string::npos,
        "Firebird IR emission did not produce a single literal for the older grammar");
  const auto broken = compile(fb, "SELECT TIME '12:00:00' /* input */ '+14:01' FROM RDB$DATABASE");
  check(broken->syntaxValid && !broken->ok() &&
        broken->source.slice(broken->diagnostics.front().range) == "+14:01",
        "Firebird diagnostic did not map a logical zone back across literal segments");
}
void firebirdLiteralCharsets() {
  constexpr auto fb = Dialect::Firebird;
  const std::string sql = "SELECT _UTF8 X'53C3A46765', _OCTETS 'ab', _ASCII X'00', _UTF8 'é' FROM RDB$DATABASE;";
  const auto source = parse(fb, sql);
  check(projected(*source, 0).family == TypeFamily::Character && projected(*source, 0).length == 4 &&
        projected(*source, 0).characterSet == std::vector<std::string>{"UTF8"} &&
        projected(*source, 1).family == TypeFamily::Binary && projected(*source, 1).length == 2 &&
        projected(*source, 2).length == 1 && projected(*source, 3).length == 1,
        "Firebird introduced literals lost their declared encoding or character width");
  const auto emitted = convertSql(fb, fb, sql);
  check(emitted.ok() && emitted.sql.find("_UTF8 X'53C3A46765'") != std::string::npos &&
        emitted.sql.find("_OCTETS 'ab'") != std::string::npos &&
        projected(*parse(fb, emitted.sql)) == projected(*source),
        "Firebird introduced literals changed encoding after regeneration");
  check(dumpAST(*source).find("\"firebirdLiteralCharset\":{\"name\":\"UTF8\"") != std::string::npos &&
        dumpModel(*source).find("\"firebirdLiteralCharset\":{\"name\":\"OCTETS\"") != std::string::npos &&
        !convertSql(fb, Dialect::PostgreSQL, "SELECT _OCTETS 'ab' FROM RDB$DATABASE").ok(),
        "Firebird character set was not retained in the compiler outputs or conversion guard");
  const auto zone = parse(fb, "SET TIME ZONE _ASCII X'2B30313A3032'; SELECT 1 FROM RDB$DATABASE");
  const auto setting = std::get_if<FirebirdTimeZoneSetting>(&zone->model.front().firebirdSession->action);
  const auto &effectiveZone = zone->model.queries.back().context.firebirdTimeZone;
  check(setting && setting->binary && setting->zone == "+01:02" && setting->charset && setting->charset->name == "ASCII" &&
        effectiveZone && *effectiveZone == "+01:02",
        "Firebird encoded time zone literal did not establish the effective zone");
  const auto settingSql = generateSql(zone->model, fb);
  check(settingSql.ok() && settingSql.sql.find("SET TIME ZONE _ASCII X'2B30313A3032'") != std::string::npos,
        "Firebird SET TIME ZONE lost the binary spelling or character set");
}
void duckDbNumericDomains() {
  constexpr auto pg = Dialect::PostgreSQL;
  const DialectProfile duck{pg, SqlExtension::DuckDb};
  const auto decimal = catalogTypeFromText(duck, "DECIMAL");
  check(decimal && decimal->precision == 18 && decimal->scale == 3, "DuckDB decimal default was lost");
  const auto wide = catalogTypeFromText(duck, "UINT128");
  check(wide && wide->bits == 128 && wide->unsignedInteger == true, "DuckDB unsigned integer width was lost");
  check(!catalogTypeFromText(duck, "DECIMAL(39,1)"), "DuckDB accepted an oversized DECIMAL");
  LanguageOptions options;
  options.extension = duck.extension;
  const std::string source = "SELECT 5 / 2, -5 // 2, CAST(5 AS SMALLINT) // 2, CAST(5 AS FLOAT) / 2, 5 // 2.0";
  const auto unknown = compile(pg, source, options);
  check(unknown->ok() && projected(*unknown).family == TypeFamily::Unknown,
        "unknown DuckDB integer division setting produced a definite type");
  options.duckDbIntegerDivision = false;
  const auto floating = compile(pg, source, options);
  check(floating->ok() && projected(*floating).family == TypeFamily::Floating && projected(*floating).bits == 64,
        "DuckDB default integer operand division must return DOUBLE");
  check(projected(*floating, 1).family == TypeFamily::Integer && projected(*floating, 1).bits == 32 &&
        projected(*floating, 2).bits == 16, "DuckDB // did not preserve the signed integer width");
  check(projected(*floating, 3).family == TypeFamily::Floating && projected(*floating, 3).bits == 32 &&
        projected(*floating, 4).bits == 64, "DuckDB floating and decimal division result types differ");
  options.duckDbIntegerDivision = true;
  const auto integer = compile(pg, source, options);
  check(integer->ok() && projected(*integer).family == TypeFamily::Integer,
        "DuckDB integer_division setting did not affect /");
  check(!compile(pg, source)->ok(), "DuckDB integer division was accepted by the native PostgreSQL frontend");
  check(dumpModel(*integer).find("\"dialectProfile\":\"duckdb\"") != std::string::npos,
        "DuckDB model did not expose its actual dialect profile");
}
void canonicalArena() {
  TypeContext arena;check(arena.size()==1,"unknown type sentinel missing");
  SqlType integer;integer.family=TypeFamily::Integer;integer.bits=32;
  auto first=arena.intern(integer);check(first==arena.intern(integer),"types are not canonical");
  auto notNull=arena.withNullability(first,Nullability::NotNull);
  check(first!=notNull && arena.get(first).nullability==Nullability::Unknown,"nullability changed canonical source type");
  auto copy=arena;check(copy.get(notNull)==arena.get(notNull),"copy lost type IDs");
  copy.withNullability(first,Nullability::Nullable);check(copy.size()>arena.size(),"copy shares mutable type state");
  bool limited=false;try{arena.withNullability(first,Nullability::Nullable,arena.size());}catch(const std::length_error&){limited=true;}
  check(limited,"type count limit ignored");
  SqlType opaque;opaque.opaqueName={std::string(65537,'x')};limited=false;
  try{arena.intern(opaque);}catch(const std::length_error&){limited=true;}
  check(limited,"type payload limit ignored");
  check(categoryType(ValueType::Decimal).family==TypeFamily::Numeric,"coarse numeric facts falsely claim exact decimal");
  check(categoryType(ValueType::String).family==TypeFamily::String,"coarse string facts falsely claim a native VARCHAR domain");
}
void declaredDomains() {
  auto my=declared(Dialect::MySQL,"DECIMAL");check(my.precision==10 && my.scale==0,"MySQL decimal defaults");
  auto ms=declared(Dialect::SQLServer,"DECIMAL");check(ms.precision==18 && ms.scale==0,"SQL Server decimal defaults");
  auto pg=declared(Dialect::PostgreSQL,"NUMERIC");check(!pg.precision && !pg.scale,"unconstrained numeric invented typmod");
  auto oracleDecimal=declared(Dialect::Oracle,"DECIMAL");check(oracleDecimal.precision==38 && oracleDecimal.scale==0,"Oracle DECIMAL confused with unconstrained NUMBER");
  auto zeroFill=declared(Dialect::MySQL,"INTEGER ZEROFILL");check(zeroFill.unsignedInteger==true,"ZEROFILL unsigned domain lost");
  auto ora=declared(Dialect::Oracle,"NUMBER");check(!ora.precision && !ora.scale,"unconstrained NUMBER invented scale");
  for(const auto &test:std::vector<std::pair<Dialect,std::string>>{{Dialect::MySQL,"DECIMAL(65,30)"},{Dialect::MariaDB,"DECIMAL(65,38)"},
      {Dialect::PostgreSQL,"NUMERIC(4,-2)"},{Dialect::PostgreSQL,"NUMERIC(2,3)"},{Dialect::Oracle,"NUMBER(38,-84)"},{Dialect::SQLServer,"DECIMAL(38,38)"}})
    check(declared(test.first,test.second).family==TypeFamily::Decimal,"decimal declaration not preserved");
  for(const auto &test:std::vector<std::pair<Dialect,std::string>>{{Dialect::MySQL,"DECIMAL(66,2)"},{Dialect::MySQL,"DECIMAL(4,5)"},
      {Dialect::PostgreSQL,"NUMERIC(1001,2)"},{Dialect::PostgreSQL,"NUMERIC(2,-1001)"},{Dialect::Oracle,"NUMBER(0)"},
      {Dialect::Oracle,"NUMBER(2,-85)"},{Dialect::SQLServer,"DECIMAL(2,3)"},{Dialect::SQLServer,"VARCHAR(0)"},
      {Dialect::PostgreSQL,"VARCHAR(MAX)"},{Dialect::PostgreSQL,"TEXT(2)"}})
    check(!compile(test.first,"CREATE TABLE t(c "+test.second+");")->ok(),"invalid type accepted");
  check(declared(Dialect::PostgreSQL,"DOUBLE PRECISION").bits==64,"double precision width lost");
  check(declared(Dialect::SQLServer,"FLOAT(24)").bits==32,"FLOAT(24) width lost");
  check(declared(Dialect::SQLServer,"FLOAT(53)").bits==64,"FLOAT(53) width lost");
  check(declared(Dialect::Oracle,"FLOAT(63)").family==TypeFamily::Decimal,"Oracle FLOAT incorrectly IEEE");
  check(declared(Dialect::SQLite,"DECIMAL(4,2)").family==TypeFamily::Unknown,"SQLite affinity treated as exact decimal domain");
  check(declared(Dialect::PostgreSQL,"VARCHAR(30)").lengthUnit==LengthUnit::Characters,"PostgreSQL length not characters");
  check(declared(Dialect::SQLServer,"VARCHAR(30)").lengthUnit==LengthUnit::Bytes,"SQL Server VARCHAR length not bytes");
  check(declared(Dialect::SQLServer,"NVARCHAR(30)").lengthUnit==LengthUnit::Utf16CodeUnits,"SQL Server NVARCHAR length not code units");
  check(declared(Dialect::Oracle,"VARCHAR2(30 CHAR)").lengthUnit==LengthUnit::Characters,"Oracle explicit CHAR length lost");
  check(declared(Dialect::Oracle,"VARCHAR2(30)").lengthUnit==LengthUnit::Unknown,"Oracle unknown NLS length semantics invented");
  check(declared(Dialect::PostgreSQL,"VARCHAR(10485760)").length==10485760,"valid large PostgreSQL type length rejected");
  for(const auto &test:std::vector<std::pair<Dialect,std::string>>{{Dialect::PostgreSQL,"VARCHAR(10485761)"},{Dialect::SQLServer,"VARCHAR(8001)"},{Dialect::SQLServer,"NVARCHAR(4001)"},{Dialect::MySQL,"CHAR(256)"}})
    check(!compile(test.first,"CREATE TABLE t(c "+test.second+");")->ok(),"known type length limit ignored");
  auto mysqlCast=parse(Dialect::MySQL,"SELECT CAST('a' AS CHAR(1000));");
  check(projected(*mysqlCast).family==TypeFamily::VarCharacter,"MySQL CHAR cast confused with fixed CHAR column");
  auto sqlite=declared(Dialect::SQLite,"DECIMAL(4,2)");check(sqlite.sqliteAffinity && !sqlite.precision,"SQLite declared precision became enforced precision");
}
void damengNumericDomains() {
  const DialectProfile dm{Dialect::Oracle, SqlExtension::Dameng};
  const auto integer = catalogTypeFromText(dm, "INTEGER");
  const auto bigint = catalogTypeFromText(dm, "BIGINT");
  const auto bit = catalogTypeFromText(dm, "BIT");
  const auto decimal = catalogTypeFromText(dm, "DECIMAL");
  check(integer && integer->family == TypeFamily::Integer && integer->bits == 32 &&
        integer->unsignedInteger == false, "DM8 INTEGER is signed 32-bit");
  check(bigint && bigint->bits == 64 && bigint->unsignedInteger == false, "DM8 BIGINT is signed 64-bit");
  check(bit && bit->bits == 1 && bit->unsignedInteger == true, "DM8 BIT stores zero or one");
  check(decimal && decimal->family == TypeFamily::Decimal && decimal->precision == 38 &&
        !decimal->scale, "DM8 unconstrained decimal preserves input scale");
  check(!catalogTypeFromText(dm, "INTEGER(3)"), "DM8 integer does not take precision");
}

void trinoStructuredTypes() {
  const auto text = "ARRAY(ROW(uid BIGINT, attrs MAP(VARCHAR, ARRAY(INTEGER)), \"Detail Name\" VARCHAR))";
  const auto type = catalogTypeFromText(Dialect::Trino, text);
  check(type && type->arrayDimensions == 1 && type->structured, "Trino array of rows lost its shape");
  const auto &row = *type->structured;
  check(row.kind == StructuredTypeKind::Row &&
        row.names == std::vector<std::string>{"uid", "attrs", "Detail Name"},
        "Trino row field names were not preserved");
  check(row.fields.size() == 3 && row.fields[0].bits == 64 && row.fields[1].structured,
        "Trino row field types were not preserved");
  const auto &map = *row.fields[1].structured;
  check(map.kind == StructuredTypeKind::Map && map.fields.size() == 2 &&
        map.fields[0].family == TypeFamily::VarCharacter &&
        map.fields[1].arrayDimensions == 1 && map.fields[1].bits == 32,
        "Trino map key or array-valued map type was lost");
  TypeContext arena;
  const auto first = arena.intern(*type);
  check(first == arena.intern(*catalogTypeFromText(Dialect::Trino, text)), "Trino type interning used object identity");
  const auto source = parse(Dialect::Trino, std::string("SELECT CAST(NULL AS ") + text + ");");
  const auto generated = generateSql(source->model, Dialect::Trino);
  check(generated.ok(), "Trino structured cast did not generate");
  const auto replay = parse(Dialect::Trino, generated.sql);
  check(projected(*replay) == projected(*source), "Trino structured cast changed type on replay");
  check(dumpAST(*source).find("\"kind\":\"map\"") != std::string::npos,
        "Trino AST left structured types untyped");
}

void catalogTypeParsing() {
  auto decimal=catalogTypeFromText(Dialect::SQLServer,"decimal");check(decimal && !decimal->precision && !decimal->scale,"catalog type invented declaration defaults");
  auto varchar=catalogTypeFromText(Dialect::SQLServer,"nvarchar");check(varchar && !varchar->length,"catalog type invented column length");
  auto known=catalogTypeFromText(Dialect::PostgreSQL,"numeric(12,3)");check(known && known->precision==12 && known->scale==3,"catalog decimal lost typmod");
  auto timestamp=catalogTypeFromText(Dialect::PostgreSQL,"timestamp(3) with time zone");check(timestamp && timestamp->timeZone==TimeZoneKind::With,"catalog timestamp timezone lost");
  for(const auto &text:{"integer); SELECT 1; --","integer, extra integer","integer DEFAULT 1","integer NOT NULL","varchar(30) COLLATE c"})
    check(!catalogTypeFromText(Dialect::PostgreSQL,text),"catalog type wrapper accepted a declaration/statement splice");
  check(!catalogTypeFromText(Dialect::PostgreSQL,std::string(4097,'x')),"catalog type budget ignored");
}
void typedCastsAndOwnership() {
  for(const auto &test:std::vector<std::pair<Dialect,std::string>>{
      {Dialect::PostgreSQL,"SELECT '13'::NUMERIC(6,-2);"},
      {Dialect::PostgreSQL,"SELECT CAST(NULL AS NUMERIC(6,2)[]);"},
      {Dialect::PostgreSQL,"SELECT CAST(NULL AS TIMESTAMP(3) WITH TIME ZONE);"},
      {Dialect::PostgreSQL,"SELECT CAST(1 AS DOUBLE PRECISION);"},
      {Dialect::MySQL,"SELECT CAST(1 AS SIGNED INTEGER);"},
      {Dialect::MySQL,"SELECT CAST(1 AS UNSIGNED);"},
      {Dialect::SQLServer,"SELECT CAST(1 AS VARCHAR(MAX));"}}) {
    auto parsed=parse(test.first,test.second);const auto &q=parsed->model.front();
    const auto &expression=q.expressions.at(q.projections[0].expression);
    check(bool(expression.castType),"CAST type is still hidden in raw text");
    auto generated=generateSql(parsed->model,test.first);
    check(generated.ok(),generated.diagnostics.empty()?"no generated SQL":generated.diagnostics.front().message.c_str());
    auto again=parse(test.first,generated.sql);check(projected(*again)==projected(*parsed),"CAST facts changed on round trip");
    auto model=parsed->model;auto typeId=expression.sqlType;auto type=model.types.get(typeId);parsed.reset();
    check(model.types.get(typeId)==type && !model.queries[0].expressions.empty(),"type facts reference destroyed AST/source");
    check(dumpModel(*again).find("\"types\"")!=std::string::npos,"type pool absent from IR dump");
    check(dumpAST(*again).find("castType")!=std::string::npos,"structured CAST absent from AST dump");
  }
  auto timestamp=parse(Dialect::PostgreSQL,"SELECT CAST(NULL AS TIMESTAMP(3) WITH TIME ZONE);");
  check(projected(*timestamp).timeZone==TimeZoneKind::With && projected(*timestamp).precision==3 && projected(*timestamp).nullability==Nullability::Nullable,"timestamp type facts lost");
  auto mysqlCharacter=parse(Dialect::MySQL,"SELECT CAST('abcd' AS CHAR);");
  check(!projected(*mysqlCharacter).length && projected(*mysqlCharacter).family==TypeFamily::VarCharacter,"MySQL CHAR cast without N invented a one-character limit");
  auto sqlServerCount=parse(Dialect::SQLServer,"SELECT COUNT(*);");
  check(projected(*sqlServerCount).nullability==Nullability::Unknown,"SQL Server arithmetic session settings ignored for COUNT nullability");
  auto varchar=parse(Dialect::SQLServer,"SELECT CAST(1 AS VARCHAR);");check(projected(*varchar).length==30,"CAST default length confused with column default");
  check(declared(Dialect::SQLServer,"VARCHAR").length==1,"column default length confused with CAST default");
  auto conversion=convertSql(Dialect::PostgreSQL,Dialect::SQLServer,"SELECT CAST(1 AS NUMERIC(10,2));");
  check(!conversion.ok() && conversion.sql.empty(),"unproven decimal cast rounding conversion accepted");
}
void qualifiedNativeTypes() {
  auto c=parse(Dialect::PostgreSQL,"SELECT CAST(1 AS pg_catalog.int4),CAST(1 AS pg_catalog.\"int8\"),CAST(NULL AS pg_catalog.numeric(8,3)),CAST(NULL AS pg_catalog.timestamptz),CAST(NULL AS pg_catalog.bpchar),CAST(1 AS float4),CAST(1 AS float8);");
  check(projected(*c).bits==32 && projected(*c,1).bits==64,"qualified native integer types remained opaque");
  check(projected(*c,2).precision==8 && projected(*c,2).scale==3,"qualified numeric typmod lost");
  check(projected(*c,3).timeZone==TimeZoneKind::With,"qualified native timestamp timezone lost");
  check(projected(*c,4).family==TypeFamily::Character && !projected(*c,4).length,"native bpchar without typmod was confused with SQL CHAR(1)");
  check(projected(*c,5).bits==32 && projected(*c,6).bits==64,"PG float4 / float8 aliases unknown");
  auto generated=generateSql(c->model,Dialect::PostgreSQL);check(generated.ok(),"qualified native type generation failed");
  auto again=parse(Dialect::PostgreSQL,generated.sql);for(std::size_t i=0;i<c->model.front().projections.size();++i)check(projected(*c,i)==projected(*again,i),"native qualified type changed on round trip");
  for(const auto &name:{"app.int4","pg_catalog.integer","pg_catalog.\"INT4\"","\"PG_CATALOG\".int4","\"int4\""})
    check(projected(*parse(Dialect::PostgreSQL,std::string("SELECT CAST(NULL AS ")+name+");")).family==TypeFamily::Unknown,"unproved type namespace or quote folded into native type");
  for(const auto &type:{"pg_catalog.bool(1)","pg_catalog.float4(3)","float4(3)","float8(3)"})
    check(!compile(Dialect::PostgreSQL,std::string("SELECT CAST(NULL AS ")+type+");")->ok(),"native catalog type accepted unsupported typmod");
  auto upper=parse(Dialect::PostgreSQL,"SELECT CAST(1 AS PG_CATALOG.INT4);");auto upperSql=generateSql(upper->model,Dialect::PostgreSQL);check(upperSql.ok() && projected(*parse(Dialect::PostgreSQL,upperSql.sql)).bits==32,"unquoted qualified native name acquired case-sensitive quotes");
  auto names=parse(Dialect::PostgreSQL,"SELECT CAST(NULL AS app.MyType),CAST(NULL AS \"app\".\"mytype\"),CAST(NULL AS app.\"MyType\");");
  check(projected(*names,0)==projected(*names,1) && projected(*names,0)!=projected(*names,2),"opaque type identity lost quote / folding semantics");
  auto namesSql=generateSql(names->model,Dialect::PostgreSQL);check(namesSql.ok(),"opaque type generation failed");auto namesAgain=parse(Dialect::PostgreSQL,namesSql.sql);
  for(std::size_t i=0;i<3;++i)check(projected(*names,i)==projected(*namesAgain,i),"opaque type identity changed after generation");
  auto aggregate=parse(Dialect::PostgreSQL,"SELECT SUM(CAST(1 AS pg_catalog.int4));");check(projected(*aggregate).bits==64,"qualified native type not used by aggregate inference");
}
void db2AggregateDomains() {
  constexpr auto dialect = Dialect::Db2;
  constexpr auto query =
      "SELECT COUNT(*), SYSIBM.COUNT_BIG(*), SUM(CAST(n AS SMALLINT)), SUM(CAST(n AS BIGINT)), "
      "AVG(CAST(n AS BIGINT)), SUM(CAST(n AS DECIMAL(8,3))), AVG(CAST(n AS DECIMAL(8,3))), "
      "AVG(CAST(n AS DECIMAL(31,0))), SUM(CAST(n AS REAL)), MIN(CAST(n AS DECIMAL(8,3))), "
      "SUM(CAST(n AS DECFLOAT(16))) FROM (VALUES 1, 2) AS source(n);";
  const auto run = [&](std::optional<bool> large, std::optional<Db2DecimalMode> mode) {
    LanguageOptions language;
    language.db2Aggregates = {large, mode};
    auto compiled = compile(dialect, query, language);
    if (!compiled->ok())
      throw std::runtime_error(compiled->diagnostics.empty() ? "Db2 aggregate compilation failed"
                                                            : compiled->diagnostics.front().message);
    return compiled;
  };
  const auto precisionScale = [&](const Compilation &c, std::size_t i, int precision, int scale) {
    const auto &type = projected(c, i);
    return type.family == TypeFamily::Decimal && type.precision == precision && type.scale == scale;
  };
  const auto defaultMode = run(false, Db2DecimalMode::Default);
  check(projected(*defaultMode).bits == 32 && projected(*defaultMode).nullability == Nullability::NotNull,
        "Db2 default COUNT width or nullability lost");
  check(precisionScale(*defaultMode, 1, 31, 0), "Db2 COUNT_BIG must return DECIMAL(31,0)");
  check(projected(*defaultMode, 2).bits == 32 && projected(*defaultMode, 3).bits == 64 &&
        projected(*defaultMode, 4).bits == 64, "Db2 normal integer aggregation domains lost");
  check(precisionScale(*defaultMode, 5, 31, 3) && precisionScale(*defaultMode, 6, 31, 26) &&
        precisionScale(*defaultMode, 7, 31, 0), "Db2 default decimal aggregation precision or scale");
  check(projected(*defaultMode, 8).family == TypeFamily::Floating && projected(*defaultMode, 8).bits == 64 &&
        precisionScale(*defaultMode, 9, 8, 3), "Db2 REAL SUM and decimal MIN should preserve native domains");
  check(projected(*defaultMode, 10).opaqueName == std::vector<std::string>{"DECFLOAT"} &&
        projected(*defaultMode, 10).opaqueArguments ==
          std::vector<std::string>{std::to_string(int(TokenKind::Number)) + ":34"},
        "Db2 DECFLOAT aggregate changed numeric representation");
  const auto large = run(true, Db2DecimalMode::Dec15);
  check(precisionScale(*large, 0, 31, 0) && projected(*large, 2).bits == 64 &&
        precisionScale(*large, 4, 31, 6) && precisionScale(*large, 5, 15, 3) &&
        precisionScale(*large, 6, 15, 10) && precisionScale(*large, 7, 31, 0),
        "Db2 large aggregation or DEC15 result domain");
  const auto decimal31 = run(false, Db2DecimalMode::Dec31);
  check(precisionScale(*decimal31, 5, 18, 3) && precisionScale(*decimal31, 6, 31, 23),
        "Db2 DEC31 aggregate result domain");
  const auto unknown = run({}, {});
  check(projected(*unknown).family == TypeFamily::Numeric && !projected(*unknown).precision &&
        !projected(*unknown, 2).bits && projected(*unknown, 3).bits == 64 &&
        projected(*unknown, 5).scale == 3 && !projected(*unknown, 5).precision &&
        !projected(*unknown, 6).scale, "Db2 unknown settings manufactured an aggregate result type");
  const auto rank = parse(dialect, "SELECT ROW_NUMBER() OVER(ORDER BY n) FROM (VALUES 1) AS src(n);");
  check(projected(*rank).bits == 64, "Db2 ROW_NUMBER does not return bigint");
  const auto declaration = declared(dialect, "DECIMAL");
  check(declaration.precision == 5 && declaration.scale == 0, "Db2 DECIMAL declaration defaults");
  for (const auto *sql : {"CREATE TABLE t(n DECIMAL(32,2));", "CREATE TABLE t(n DECFLOAT(15));",
       "SELECT SUM(*) FROM t;", "SELECT COUNT(DISTINCT *) FROM t;", "SELECT COUNT_BIG() FROM t;",
       "SELECT AVG(CAST('x' AS VARCHAR(4))) FROM t;", "SELECT id, COUNT(*) FROM t;",
       "SELECT ROW_NUMBER() FROM t;", "SELECT id FROM t WHERE MAX(n) > 1;"})
    check(!compile(dialect, sql)->ok(), "Db2 ignored invalid aggregate or data type");
  check(!convertSql(dialect, Dialect::PostgreSQL, "SELECT COUNT(*) FROM t;").ok(),
        "Db2 count conversion lost result-domain and overflow constraints");
  check(!convertSql(Dialect::PostgreSQL, dialect, "SELECT AVG(n) FROM t;").ok(),
        "Db2 conversion guessed a configuration-dependent aggregate result");
  const auto emitted = generateSql(defaultMode->model, dialect);
  check(emitted.ok() && compile(dialect, emitted.sql, defaultMode->options)->ok(),
        "Db2 aggregate native regeneration lost syntax");
}
void aggregateResultDomains() {
  auto pg=parse(Dialect::PostgreSQL,"SELECT SUM(CAST(1 AS SMALLINT)),SUM(CAST(1 AS INTEGER)),SUM(CAST(1 AS BIGINT)),AVG(CAST(1 AS INTEGER)),AVG(CAST(1 AS REAL)),SUM(CAST(1 AS REAL)),SUM(CAST(1 AS NUMERIC(8,3))),COUNT(*);");
  check(projected(*pg).bits==64 && projected(*pg,1).bits==64,"PG small / integer SUM did not widen to bigint");
  check(projected(*pg,2).family==TypeFamily::Decimal && !projected(*pg,2).precision,"PG bigint SUM is not unconstrained numeric");
  check(projected(*pg,3).family==TypeFamily::Decimal && !projected(*pg,3).scale,"PG integer AVG is not unconstrained numeric");
  check(projected(*pg,4).family==TypeFamily::Floating && projected(*pg,4).bits==64 && projected(*pg,5).bits==32,"PG real SUM / AVG domains collapsed");
  check(projected(*pg,6).family==TypeFamily::Decimal && !projected(*pg,6).precision && !projected(*pg,6).scale,"PG numeric SUM inherited a column typmod");
  check(projected(*pg,7).bits==64 && projected(*pg,7).nullability==Nullability::NotNull,"PG COUNT result lost bigint / non-null fact");
  auto ms=parse(Dialect::SQLServer,"SELECT SUM(CAST(1 AS TINYINT)),SUM(CAST(1 AS BIGINT)),SUM(CAST(1 AS DECIMAL(8,3))),AVG(CAST(1 AS DECIMAL(8,3))),AVG(CAST(1 AS SMALLINT)),SUM(CAST(1 AS REAL)),COUNT(*),COUNT_BIG(*);");
  check(projected(*ms).bits==32 && projected(*ms).unsignedInteger==false && projected(*ms,1).bits==64,"SQL Server integer SUM promotion failed");
  check(projected(*ms,2).precision==38 && projected(*ms,2).scale==3 && projected(*ms,3).precision==38 && projected(*ms,3).scale==6,"SQL Server decimal aggregate result precision / scale wrong");
  check(projected(*ms,4).bits==32 && projected(*ms,5).bits==64,"SQL Server AVG integer / SUM real promotion failed");
  check(projected(*ms,6).bits==32 && projected(*ms,7).bits==64 && projected(*ms,6).nullability==Nullability::Unknown,"SQL Server COUNT session-sensitive nullability or width lost");
  auto my=parse(Dialect::MySQL,"SELECT SUM(CAST(1 AS SIGNED)),AVG(CAST(1 AS DECIMAL(8,3))),SUM(CAST(1 AS DOUBLE));");
  check(projected(*my).family==TypeFamily::Decimal && projected(*my,1).family==TypeFamily::Decimal && !projected(*my,1).scale,"MySQL aggregate guessed session precision / scale");
  check(projected(*my,2).family==TypeFamily::Floating && projected(*my,2).bits==64,"MySQL approximate SUM is not double");
  auto sq=parse(Dialect::SQLite,"SELECT AVG(1),SUM(1),TOTAL(NULL),COUNT(*);");
  check(projected(*sq).family==TypeFamily::Floating && projected(*sq).bits==64 && projected(*sq,1).family==TypeFamily::Numeric,"SQLite SUM runtime result claimed a fixed domain");
  check(projected(*sq,2).bits==64 && projected(*sq,2).nullability==Nullability::NotNull && projected(*sq,3).bits==64,"SQLite TOTAL / COUNT result facts wrong");
  auto interval=parse(Dialect::PostgreSQL,"SELECT SUM(INTERVAL '1' DAY),AVG(INTERVAL '1' DAY);");
  check(projected(*interval).family==TypeFamily::Interval && projected(*interval).intervalLeading==IntervalField::None && !projected(*interval).precision,"PG aggregate retained an interval input typmod");
  auto nested=parse(Dialect::PostgreSQL,"WITH q AS(SELECT SUM(CAST(1 AS INTEGER)) AS n) SELECT n FROM q;");
  check(projected(*nested).bits==64,"aggregate result type lost through CTE");
  auto window=parse(Dialect::PostgreSQL,"SELECT SUM(CAST(1 AS INTEGER)) OVER();");check(projected(*window).bits==64,"aggregate type lost through OVER");
  const auto frameValue=parse(Dialect::PostgreSQL,
      "SELECT NTH_VALUE(CAST(1 AS INT),2) OVER(ORDER BY 1 ROWS CURRENT ROW);");
  check(projected(*frameValue).bits==32 && projected(*frameValue).nullability==Nullability::Nullable,
        "the typed frame position can be missing even for a non-null value input");
  for(const auto &test:std::vector<std::pair<Dialect,std::string>>{
    {Dialect::PostgreSQL,"SELECT SUM(CAST('x' AS TEXT));"},{Dialect::PostgreSQL,"SELECT AVG(DATE '2024-01-01');"},
    {Dialect::PostgreSQL,"SELECT SUM(TRUE);"},{Dialect::PostgreSQL,"SELECT SUM(CAST(NULL AS INTEGER[]));"},
    {Dialect::SQLServer,"SELECT SUM(CAST(1 AS BIT));"},{Dialect::SQLServer,"SELECT AVG(CAST('1' AS VARCHAR(3)));"}})
    check(!compile(test.first,test.second)->ok(),"known unsupported numeric aggregate input accepted");
  auto unknown=parse(Dialect::PostgreSQL,"SELECT SUM(n) FROM future_table;");check(!projected(*unknown).bits,"unknown aggregate input invented a result width");
  MemoryCatalog own;RoutineDefinition f;f.name="sum";f.minArguments=f.maxArguments=1;f.kind=RoutineKind::Scalar;f.resultType=ValueType::String;
  auto text=declared(Dialect::PostgreSQL,"TEXT");f.sqlType=std::make_shared<const SqlType>(text);own.routines.push_back(f);
  auto overload=parse(Dialect::PostgreSQL,"SELECT sum(CAST('x' AS TEXT));",&own);
  check(projected(*overload).family==TypeFamily::VarCharacter,"resolved user overload was treated as native SUM");
}
void postgresNumericResolution() {
  constexpr auto pg=Dialect::PostgreSQL;
  const auto literals=parse(pg,"SELECT 2147483647,2147483648,-2147483648,-(-2147483648),"
      "9223372036854775807,9223372036854775808,-9223372036854775808,1e2,1.25;");
  for (const std::size_t index : {0u,2u})
    check(projected(*literals,index).bits==32, "PostgreSQL int4 literal boundary was lost");
  for (const std::size_t index : {1u,3u,4u,6u})
    check(projected(*literals,index).bits==64, "PostgreSQL int8 literal boundary was lost");
  for (const std::size_t index : {5u,7u,8u})
    check(projected(*literals,index).family==TypeFamily::Decimal &&
          !projected(*literals,index).precision, "PostgreSQL numeric literal received a guessed typmod");
  const auto arithmetic=parse(pg,"SELECT 1+2,CAST(1 AS SMALLINT)/CAST(2 AS SMALLINT),"
      "CAST(1 AS SMALLINT)*CAST(2 AS BIGINT),CAST(3 AS BIGINT)%1;");
  check(projected(*arithmetic).bits==32 && projected(*arithmetic,1).bits==16 &&
        projected(*arithmetic,2).bits==64 && projected(*arithmetic,3).bits==64,
        "PostgreSQL integral arithmetic result widths were not resolved");
  const auto choice=parse(pg,"SELECT CASE WHEN TRUE THEN 1 ELSE 2147483648 END,"
      "COALESCE(NULL,1,2147483648),GREATEST(1,1.25),LEAST(1,CAST(2 AS REAL));");
  check(projected(*choice).bits==64 && projected(*choice,1).bits==64 &&
        projected(*choice,2).family==TypeFamily::Decimal && projected(*choice,3).bits==32 &&
        projected(*choice,3).family==TypeFamily::Floating, "PostgreSQL scalar type selection lost promotion");
  check(projected(*parse(pg,"VALUES (1),(2147483648),(NULL);")).bits==64,
        "PostgreSQL VALUES dropped its wider numeric type");
  check(projected(*parse(pg,"SELECT 1 UNION ALL SELECT 2.5;")).family==TypeFamily::Decimal,
        "PostgreSQL UNION lost its numeric common type");
  const auto contextual=parse(pg,
      "SELECT CASE WHEN TRUE THEN '2' ELSE 1 END,COALESCE(NULL,'value'),"
      "GREATEST('2',1),NULLIF(NULL,1),NULLIF(1,2.2),NULLIF(1,2147483648),"
      "NULLIF(1::REAL,2::DOUBLE PRECISION);");
  check(projected(*contextual,0).bits==32 && projected(*contextual,1).flavor=="TEXT" &&
        projected(*contextual,2).bits==32 && projected(*contextual,3).bits==32 &&
        projected(*contextual,4).family==TypeFamily::Decimal && projected(*contextual,5).bits==32 &&
        projected(*contextual,6).bits==32 && projected(*contextual,6).family==TypeFamily::Floating,
        "PostgreSQL contextual unknown and NULLIF types diverged");
  check(projected(*parse(pg,"VALUES (1),('2'),(NULL);")).bits==32 &&
        projected(*parse(pg,"SELECT NULL UNION ALL SELECT 'value';")).flavor=="TEXT",
        "untyped VALUES or UNION inputs changed the selected PostgreSQL type");
  for (const auto *sql : {
      "SELECT NULL UNION SELECT NULL UNION SELECT 1;",
      "SELECT CASE WHEN TRUE THEN 1 ELSE 'x'::TEXT END;",
      "SELECT COALESCE(1,'x'::TEXT);",
      "SELECT GREATEST(TRUE,1);"}) {
    const auto rejected=compile(pg,sql);
    check(rejected->syntaxValid && !rejected->ok(),
          ("PostgreSQL incompatible result categories accepted: "+std::string(sql)).c_str());
  }
  for (const auto *sql : {
      "WITH RECURSIVE r(n) AS (SELECT 1 UNION ALL SELECT n+2147483648 FROM r WHERE n<2) SELECT n FROM r;",
      "WITH RECURSIVE r(n) AS (VALUES (1) UNION ALL SELECT n+1.5 FROM r WHERE n<2) SELECT n FROM r;",
      "WITH RECURSIVE r(n) AS (SELECT CAST(1 AS NUMERIC(4,1)) UNION ALL SELECT n+1.0 FROM r WHERE n<2) SELECT n FROM r;"}) {
    const auto rejected=compile(pg,sql);
    check(rejected->syntaxValid && !rejected->ok() &&
          rejected->diagnostics.front().message.find("recursive CTE column 1")!=std::string::npos,
          ("recursive common-type mismatch missed for "+std::string(sql)).c_str());
  }
  check(projected(*parse(pg,
      "WITH RECURSIVE r(n) AS (SELECT 2147483648 UNION ALL SELECT 1 FROM r WHERE n>1) SELECT n FROM r;")).bits==64,
      "recursive working-table type did not match a wider seed");
  check(projected(*parse(pg,
      "WITH RECURSIVE r(n) AS (SELECT 9223372036854775808 UNION ALL SELECT 1.5 FROM r WHERE n>2) SELECT n FROM r;")).family==TypeFamily::Decimal,
      "a recursive numeric seed was classified from syntax rather than its type");
  check(projected(*parse(pg,
      "WITH RECURSIVE r(n) AS (SELECT CAST(1 AS NUMERIC(4,1)) UNION ALL SELECT CAST(n+1.0 AS NUMERIC(4,1)) FROM r WHERE n<2) SELECT n FROM r;")).scale==1,
      "recursive CTE lost its agreed numeric typmod");
}
void postgresParameterTypes() {
  constexpr auto pg=Dialect::PostgreSQL;
  const auto source=parse(pg,
      "SELECT $1::BIGINT,COALESCE($2,1),CASE WHEN $3 THEN $2 ELSE 0 END,"
      "(SELECT $1 WHERE $4=2) LIMIT $5;");
  const auto checkParameter=[&](const Compilation &program, std::string_view name,
                                TypeFamily family, std::optional<int> bits, std::size_t expectedUses) {
    std::size_t uses=0;
    for (const auto &query : program.model.queries)
      for (const auto &expression : query.expressions) {
        if (expression.kind!=ExprKind::Parameter || expression.value!=name) continue;
        ++uses;
        const auto &type=program.model.types.get(expression.sqlType);
        check(type.family==family && type.bits==bits && type.nullability==Nullability::Unknown,
              "incorrect prepared-parameter type or nullability");
      }
    check(uses==expectedUses, "prepared-parameter scope lost a reference");
  };
  checkParameter(*source,"$1",TypeFamily::Integer,64,2);
  checkParameter(*source,"$2",TypeFamily::Integer,32,2);
  checkParameter(*source,"$3",TypeFamily::Boolean,{},1);
  checkParameter(*source,"$4",TypeFamily::Integer,32,1);
  checkParameter(*source,"$5",TypeFamily::Integer,64,1);

  LanguageOptions cockroach;
  cockroach.extension = SqlExtension::CockroachDb;
  const auto native = compile(pg, "SELECT with_max_staleness($1, $2), with_min_timestamp($3), hlc_to_timestamp($4);",
                              cockroach);
  check(native->ok(), "CockroachDB native function call did not bind");
  checkParameter(*native, "$1", TypeFamily::Interval, {}, 1);
  checkParameter(*native, "$2", TypeFamily::Boolean, {}, 1);
  checkParameter(*native, "$3", TypeFamily::Timestamp, {}, 1);
  checkParameter(*native, "$4", TypeFamily::Decimal, {}, 1);

  const auto set=parse(pg,"VALUES ($1),(2) UNION ALL SELECT $2;");
  checkParameter(*set,"$1",TypeFamily::Integer,32,1);
  checkParameter(*set,"$2",TypeFamily::Integer,32,1);
  const auto conflicting=parse(pg,"SELECT $1::INTEGER,$1::TEXT;");
  checkParameter(*conflicting,"$1",TypeFamily::Unknown,{},2);
  const auto batch=parse(pg,"SELECT $1::INTEGER; SELECT $1::TEXT;");
  const auto first=batch->model.queries.at(batch->model.roots.at(0)-1);
  const auto second=batch->model.queries.at(batch->model.roots.at(1)-1);
  const auto facts=[&](const ModelStatement &q) {
    const auto &cast=q.expressions.at(q.projections.front().expression);
    return batch->model.types.get(q.expressions.at(cast.operands.front()).sqlType);
  };
  check(facts(first).bits==32 && facts(second).flavor=="TEXT","parameter numbers leaked across statements");

  const auto patterns = parse(pg, "SELECT $1 ~* ANY ($2), 'a_b' SIMILAR TO $3 ESCAPE $4");
  checkParameter(*patterns, "$1", TypeFamily::VarCharacter, {}, 1);
  checkParameter(*patterns, "$2", TypeFamily::VarCharacter, {}, 1);
  checkParameter(*patterns, "$3", TypeFamily::VarCharacter, {}, 1);
  checkParameter(*patterns, "$4", TypeFamily::VarCharacter, {}, 1);
  const auto &patternQuery = patterns->model.at(patterns->model.roots.front() - 1);
  const auto &match = patternQuery.expressions.at(patternQuery.projections.front().expression);
  check(patterns->model.types.get(patternQuery.expressions.at(match.operands.back()).sqlType).arrayDimensions == 1,
        "quantified PostgreSQL regex lost its text array parameter");
  const auto zipped = parse(pg, "SELECT u.item_id, u.code, u.position FROM "
      "UNNEST(ARRAY[1, 2], ARRAY['x']) WITH ORDINALITY AS u(item_id, code, position)");
  check(projected(*zipped, 0).family == TypeFamily::Integer && projected(*zipped, 0).bits == 32 &&
        projected(*zipped, 0).nullability == Nullability::Nullable,
        "multi-array UNNEST must preserve the integer element type and pad NULLs");
  check(valueCategory(projected(*zipped, 1)) == ValueType::String && projected(*zipped, 1).nullability == Nullability::Nullable,
        "multi-array UNNEST must preserve the string element type and pad NULLs");
  check(projected(*zipped, 2).bits == 64 && projected(*zipped, 2).nullability == Nullability::NotNull,
        "multi-array UNNEST must expose non-null bigint ordinality");

  const auto random = parse(pg, "SELECT RANDOM(), RANDOM(1, 2::bigint), RANDOM(1, 2.5), "
      "RANDOM(DATE '2024-01-01', DATE '2024-02-01'), "
      "RANDOM(TIMESTAMP '2024-01-01', TIMESTAMPTZ '2024-02-01 00:00:00+00'), "
      "RANDOM_NORMAL(stddev => 2)");
  check(projected(*random, 0).family == TypeFamily::Floating && projected(*random, 0).bits == 64 &&
        projected(*random, 1).bits == 64 && projected(*random, 2).family == TypeFamily::Decimal,
        "PostgreSQL RANDOM resolves numeric overloads using implicit widening");
  check(projected(*random, 3).family == TypeFamily::Date &&
        projected(*random, 4).family == TypeFamily::Timestamp &&
        projected(*random, 4).timeZone == TimeZoneKind::With && projected(*random, 5).bits == 64,
        "PostgreSQL RANDOM preserves date, timestamp and normal-distribution result types");
  const auto randomParameters = parse(pg, "SELECT RANDOM(1::bigint, max => $1), RANDOM_NORMAL($2)");
  checkParameter(*randomParameters, "$1", TypeFamily::Integer, 64, 1);
  checkParameter(*randomParameters, "$2", TypeFamily::Floating, 64, 1);
  const auto overlap = parse(pg, "SELECT ARRAY[1] && $1, $2 <@ ARRAY['a'], "
      "'cat'::tsquery && 'dog'::tsquery, '[1,4)'::int4range -|- '[4,5)'::int4range");
  checkParameter(*overlap, "$1", TypeFamily::Integer, 32, 1);
  checkParameter(*overlap, "$2", TypeFamily::VarCharacter, {}, 1);
  check(projected(*overlap, 0).family == TypeFamily::Boolean &&
        projected(*overlap, 2).opaqueName == std::vector<std::string>{"tsquery"} &&
        projected(*overlap, 3).family == TypeFamily::Boolean,
        "PostgreSQL overlap must distinguish array, full-text and range result types");
  LanguageOptions noMultiranges;
  noMultiranges.postgresMajor = 13;
  const auto olderRange = compile(pg, "SELECT '[1,4)'::int4range && '{[2,3)}'::int4multirange", noMultiranges);
  check(!olderRange->ok() && olderRange->diagnostics.front().code == DiagnosticCode::UnsupportedVersion,
        "PostgreSQL 13 must report the multirange version boundary");
  for (const auto &[version, sql] : std::vector<std::pair<int, const char *>>{
      {15, "SELECT RANDOM_NORMAL()"}, {16, "SELECT RANDOM(1, 2)"},
      {18, "SELECT RANDOM(DATE '2024-01-01', DATE '2024-02-01')"}}) {
    LanguageOptions old;
    old.postgresMajor = version;
    const auto result = compile(pg, sql, old);
    check(!result->ok() && result->diagnostics.front().code == DiagnosticCode::UnsupportedVersion,
          "PostgreSQL random overload was exposed on an older server version");
  }
}
void castDialectContracts() {
  for(const auto &target:{"INTEGER","INT","BIGINT","SMALLINT","VARCHAR(30)","BOOLEAN","TIMESTAMP","SIGNED(3)","DATE(3)","DOUBLE(3)","CHAR VARYING(20)"})
    check(!compile(Dialect::MySQL,std::string("SELECT CAST(1 AS ")+target+");")->ok(),"MySQL CAST accepted a declaration-only / invalid target");
  for(const auto &target:{"SIGNED","SIGNED INTEGER","UNSIGNED","CHAR(30)","DECIMAL(8,3)","DATETIME(3)","TIME(3)","YEAR","JSON","DOUBLE","FLOAT(24)"}) {
    auto c=parse(Dialect::MySQL,std::string("SELECT CAST(NULL AS ")+target+");");
    auto sql=generateSql(c->model,Dialect::MySQL);check(sql.ok(),"native CAST target cannot be generated");
    check(compile(Dialect::MySQL,sql.sql)->ok(),"native CAST target cannot round trip");
  }
  auto signedCast=parse(Dialect::MySQL,"SELECT CAST(1 AS SIGNED),CAST(1 AS UNSIGNED);");
  check(projected(*signedCast).bits==64 && projected(*signedCast).unsignedInteger==false,"MySQL SIGNED CAST is not a signed 64-bit result");
  check(projected(*signedCast,1).bits==64 && projected(*signedCast,1).unsignedInteger==true,"MySQL UNSIGNED CAST is not a 64-bit result");
  auto forged=signedCast->model;auto &expression=forged.queries.front().expressions.at(forged.front().projections[0].expression);
  auto invalid=*expression.castType;invalid.name={"INTEGER"};expression.castType=std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(invalid);
  check(!generateSql(forged,Dialect::MySQL).ok(),"backend emitted an invalid MySQL CAST from hand-built IR");
}
void typedLiterals() {
  for(const auto &test:std::vector<std::pair<Dialect,std::string>>{
    {Dialect::PostgreSQL,"SELECT DATE '2024-02-29', TIMESTAMP(3) WITH TIME ZONE '2024-02-29 12:34:56.123+08', TIME '12:34:56';"},
    {Dialect::PostgreSQL,"SELECT NUMERIC(6,-2) '12345', DOUBLE PRECISION '1.25', app.opaque_type 'payload', \"Date\" 'text';"},
    {Dialect::PostgreSQL,"SELECT VARCHAR(3) $$abcdef$$, INTERVAL '1 day';"},
    {Dialect::MySQL,"SELECT DATE '2024-02-29', TIME '12:34:56', TIMESTAMP '2024-02-29 12:34:56.123456';"},
    {Dialect::Oracle,"SELECT DATE '2024-02-29',TIMESTAMP '2024-02-29 12:34:56.123456' FROM dual;"}}) {
    auto c=parse(test.first,test.second);auto generated=generateSql(c->model,test.first);
    check(generated.ok(),generated.diagnostics.empty()?"no generated typed literal":generated.diagnostics.front().message.c_str());
    auto again=parse(test.first,generated.sql);
    for(std::size_t i=0;i<c->model.front().projections.size();++i)check(projected(*c,i)==projected(*again,i),"typed literal type changed after canonical generation");
    check(dumpAST(*c).find("literalType")!=std::string::npos && dumpModel(*c).find("typedLiteral")!=std::string::npos,"typed literal missing from AST/IR");
    auto model=c->model;c.reset();check(generateSql(model,test.first).ok(),"typed literal references destroyed source");
  }
  auto my=parse(Dialect::MySQL,"SELECT TIMESTAMP '2024-01-01 12:00:00';");
  check(projected(*my).family==TypeFamily::Timestamp && projected(*my).flavor=="datetime","MySQL timestamp literal confused with TIMESTAMP storage type");
  auto pg=parse(Dialect::PostgreSQL,"SELECT TIMESTAMP WITH TIME ZONE '2024-01-01 12:00:00+08';");
  check(projected(*pg).timeZone==TimeZoneKind::With,"literal timezone lost");
  check(projected(*parse(Dialect::PostgreSQL,"SELECT app.custom 'x';")).family==TypeFamily::Unknown,"custom literal type guessed as builtin");
  for(const auto &test:std::vector<std::pair<Dialect,std::string>>{
    {Dialect::PostgreSQL,"SELECT INTEGER[] '{1,2}';"},
    {Dialect::PostgreSQL,"SELECT DATE(3) '2024-01-01';"},
    {Dialect::PostgreSQL,"SELECT TIMESTAMP WITH LOCAL TIME ZONE '2024-01-01 12:00:00';"},
    {Dialect::Oracle,"CREATE TABLE t(c TIMESTAMP WITHOUT TIME ZONE);"},
    {Dialect::SQLServer,"SELECT DATE '2024-01-01';"},
    {Dialect::SQLite,"SELECT DATE '2024-01-01';"},
    {Dialect::Oracle,"SELECT TIME '12:00:00' FROM dual;"}})
    check(!compile(test.first,test.second)->ok(),"invalid typed literal accepted");
  // A MySQL function call with a string alias must keep its existing meaning.
  auto alias=parse(Dialect::MySQL,"SELECT DATE('2024-01-01') 'label';");
  const auto &q=alias->model.front();check(q.expressions[q.projections[0].expression].kind==ExprKind::Call,"function/string alias reinterpreted as typed literal");
}
void intervalAndExtractContexts() {
  for(const auto &test:std::vector<std::pair<Dialect,std::string>>{
    {Dialect::PostgreSQL,"SELECT INTERVAL '1 day', INTERVAL(3) '1.234567 second', INTERVAL '1-2' YEAR TO MONTH, INTERVAL '2 03:04:05.6789' DAY TO SECOND(3), EXTRACT(YEAR FROM DATE '2024-02-29'), EXTRACT('epoch' FROM TIMESTAMP '2024-02-29 12:00:00');"},
    {Dialect::MySQL,"SELECT DATE '2024-02-29'+INTERVAL 1 DAY, DATE_ADD(DATE '2024-02-29',INTERVAL (1+2) MONTH), EXTRACT(DAY_HOUR FROM TIMESTAMP '2024-02-29 12:00:00'), INTERVAL(23,1,15,17,30);"},
    {Dialect::Oracle,"SELECT INTERVAL '123-2' YEAR(3) TO MONTH,INTERVAL '400 5:12:10.222' DAY(3) TO SECOND(3), INTERVAL '30.12345' SECOND(2,4), EXTRACT(YEAR FROM DATE '2024-02-29') FROM SYS.DUAL;"}}) {
    auto c=parse(test.first,test.second);auto emitted=generateSql(c->model,test.first);
    check(emitted.ok(),emitted.diagnostics.empty()?"no generated temporal SQL":emitted.diagnostics.front().message.c_str());
    auto again=parse(test.first,emitted.sql);
    for(std::size_t i=0;i<c->model.front().projections.size();++i)
      check(projected(*c,i)==projected(*again,i),"interval / EXTRACT type facts changed on round trip");
    check(dumpAST(*c).find("interval")!=std::string::npos && dumpModel(*c).find("extract")!=std::string::npos,"temporal syntax absent from AST/IR");
  }
  auto dateTime=parse(Dialect::PostgreSQL,"SELECT DATE '2024-01-01'+INTERVAL '1 day', NOW(), CURRENT_TIME, DATE '2024-01-02'-DATE '2024-01-01';");
  check(projected(*dateTime).family==TypeFamily::Timestamp && projected(*dateTime).timeZone==TimeZoneKind::Without,"PG date + interval domain lost");
  check(projected(*dateTime,1).family==TypeFamily::Timestamp && projected(*dateTime,1).timeZone==TimeZoneKind::With,"PG NOW timezone lost");
  check(projected(*dateTime,2).family==TypeFamily::Time && projected(*dateTime,2).timeZone==TimeZoneKind::With,"PG CURRENT_TIME timezone lost");
  check(projected(*dateTime,3).family==TypeFamily::Integer,"PG date difference domain lost");
  auto ora=parse(Dialect::Oracle,"SELECT INTERVAL '123-2' YEAR(3) TO MONTH,INTERVAL '1' DAY FROM SYS.DUAL;");
  check(projected(*ora).intervalLeading==IntervalField::Year && projected(*ora).intervalTrailing==IntervalField::Month && projected(*ora).intervalLeadingPrecision==3 && !projected(*ora).scale,"interval leading precision hidden in decimal scale");
  check(projected(*ora,1).intervalLeadingPrecision==2 && projected(*ora,1).precision==6,"Oracle interval defaults lost");
  auto my=parse(Dialect::MySQL,"SELECT DATE '2024-01-01'+INTERVAL 1 DAY,DATE '2024-01-01'+INTERVAL 1 HOUR,NOW();");
  check(projected(*my).family==TypeFamily::Date && projected(*my,1).family==TypeFamily::Timestamp && projected(*my,2).flavor=="datetime","MySQL interval result units ignored");
  for(const auto &test:std::vector<std::pair<Dialect,std::string>>{
    {Dialect::PostgreSQL,"SELECT INTERVAL '1' MONTH TO YEAR;"},
    {Dialect::PostgreSQL,"SELECT INTERVAL '1' YEAR TO DAY;"},
    {Dialect::PostgreSQL,"SELECT INTERVAL '1' DAY(3);"},
    {Dialect::PostgreSQL,"SELECT INTERVAL(7) '1';"},
    {Dialect::PostgreSQL,"SELECT INTERVAL(3) '1' DAY;"},
    {Dialect::PostgreSQL,"SELECT EXTRACT(BOGUS FROM NOW());"},
    {Dialect::Oracle,"SELECT INTERVAL '1' FROM SYS.DUAL;"},
    {Dialect::Oracle,"SELECT INTERVAL '1' DAY(10) FROM SYS.DUAL;"},
    {Dialect::Oracle,"SELECT EXTRACT(HOUR FROM DATE '2024-01-01') FROM SYS.DUAL;"},
    {Dialect::MySQL,"SELECT DATE '2024-01-01'+INTERVAL 1 BOGUS;"},
    {Dialect::MySQL,"SELECT EXTRACT(EPOCH FROM NOW());"},
    {Dialect::MySQL,"SELECT INTERVAL 1 DAY;"},
    {Dialect::MySQL,"SELECT DATE_ADD(CURRENT_DATE,1);"},
    {Dialect::MySQL,"SELECT DATE '2024-01-01'+INTERVAL * DAY;"},
    {Dialect::PostgreSQL,"SELECT EXTRACT(YEAR FROM *);"},
    {Dialect::SQLServer,"SELECT INTERVAL '1' DAY;"},
    {Dialect::SQLite,"SELECT EXTRACT(YEAR FROM CURRENT_TIMESTAMP);"}})
    check(!compile(test.first,test.second)->ok(),"invalid interval / EXTRACT accepted");
  for(auto d:{Dialect::PostgreSQL,Dialect::MySQL,Dialect::Oracle}) {
    std::string sql=d==Dialect::Oracle?"SELECT EXTRACT(YEAR FROM DATE '2024-01-01') FROM SYS.DUAL;":"SELECT EXTRACT(YEAR FROM DATE '2024-01-01');";
    auto converted=convertSql(d,d==Dialect::PostgreSQL?Dialect::MySQL:Dialect::PostgreSQL,sql);
    check(!converted.ok() && converted.sql.empty(),"unproven temporal field conversion accepted");
  }
}
void intervalDeclarationContexts() {
  for(const auto &test:std::vector<std::pair<Dialect,std::string>>{
    {Dialect::PostgreSQL,"CREATE TABLE t(a INTERVAL,b INTERVAL(3),c INTERVAL YEAR TO MONTH,d INTERVAL DAY TO SECOND(3)[]);"},
    {Dialect::PostgreSQL,"SELECT CAST('1 day 12:34:56.1234' AS INTERVAL DAY TO SECOND(3));"},
    {Dialect::Oracle,"CREATE TABLE t(a INTERVAL YEAR(3) TO MONTH,b INTERVAL DAY(4) TO SECOND(0));"},
    {Dialect::Oracle,"SELECT CAST('123-2' AS INTERVAL YEAR(3) TO MONTH) FROM SYS.DUAL;"}}) {
    auto c=parse(test.first,test.second);auto generated=generateSql(c->model,test.first);
    check(generated.ok(),generated.diagnostics.empty()?"interval type generation failed":generated.diagnostics.front().message.c_str());
    auto again=parse(test.first,generated.sql);check(again->ok(),"generated interval type failed to parse");
    if(c->model.front().kind==StatementKind::Select)check(projected(*c)==projected(*again),"interval CAST facts changed on round trip");
    check(dumpAST(*c).find("intervalType")!=std::string::npos,"interval type missing in AST dump");
  }
  auto type=catalogTypeFromText(Dialect::PostgreSQL,"interval day to second(3)");
  check(type && type->family==TypeFamily::Interval && type->intervalLeading==IntervalField::Day && type->intervalTrailing==IntervalField::Second && type->precision==3,"catalog interval typmod lost");
  auto routine=compileRoutine(Dialect::PostgreSQL,"CREATE FUNCTION f(p INTERVAL DAY TO SECOND(3)) RETURNS INTERVAL HOUR TO SECOND(2) LANGUAGE plpgsql AS $$ DECLARE v INTERVAL DAY TO SECOND(1):=p; BEGIN RETURN v; END; $$;");
  check(routine.ok(),routine.diagnostics.empty()?"interval routine failed":routine.diagnostics.front().message.c_str());
  bool parameter=false,variable=false;
  for(const auto &node:routine.model.nodes)for(const auto &q:node.code.queries)for(const auto &e:q.expressions)if(e.localSymbol) {
    const auto &t=node.code.types.get(e.sqlType);
    if(routine.ast.symbols.at(e.localSymbol).name=="p") {check(t.family==TypeFamily::Interval && t.intervalLeading==IntervalField::None && !t.precision,"ignored PG signature interval typmod became a constraint");parameter=true;}
    else if(routine.ast.symbols.at(e.localSymbol).name=="v") {check(t.intervalLeading==IntervalField::Day && t.precision==1,"local interval constraint lost");variable=true;}
  }
  check(parameter && variable,"interval variables absent from local scopes");
  for(const auto &test:std::vector<std::pair<Dialect,std::string>>{
    {Dialect::PostgreSQL,"CREATE TABLE t(a INTERVAL YEAR(3));"},
    {Dialect::PostgreSQL,"CREATE TABLE t(a INTERVAL DAY TO SECOND(7));"},
    {Dialect::PostgreSQL,"CREATE TABLE t(a INTERVAL(3) DAY TO SECOND);"},
    {Dialect::Oracle,"CREATE TABLE t(a INTERVAL HOUR TO SECOND);"},
    {Dialect::Oracle,"CREATE TABLE t(a INTERVAL DAY);"},
    {Dialect::MySQL,"CREATE TABLE t(a INTERVAL);"}})
    check(!compile(test.first,test.second)->ok(),"invalid interval declaration accepted");
  auto mixed=parse(Dialect::PostgreSQL,"SELECT COALESCE(INTERVAL '1' YEAR,INTERVAL '2' DAY);");
  check(projected(*mixed).intervalLeading==IntervalField::None && !projected(*mixed).precision,"mixed interval ranges retained a false subtype constraint");
  auto malformed=parse(Dialect::PostgreSQL,"SELECT INTERVAL '1' DAY;");
  auto &q=malformed->model.queries.front();auto &e=q.expressions[q.projections[0].expression];
  auto invalid=*e.interval;invalid.trailing=IntervalField::Year;e.interval=std::make_shared<const IntervalSpec>(invalid);
  check(!generateSql(malformed->model,Dialect::PostgreSQL).ok(),"backend accepted malformed interval IR");
  auto dateFunctions=parse(Dialect::MySQL,"SELECT DATE('2024-01-01'),TIME('12:34:56'),TIMESTAMP('2024-01-01'),DATE_ADD(DATE('2024-01-01'),INTERVAL 1 HOUR);");
  check(projected(*dateFunctions).family==TypeFamily::Date && projected(*dateFunctions,1).family==TypeFamily::Time && projected(*dateFunctions,3).family==TypeFamily::Timestamp,"date builtin result domain lost");
  auto badPrecision=compile(Dialect::MySQL,"SELECT NOW(9);");check(!badPrecision->ok(),"invalid NOW precision ignored");
  auto now=parse(Dialect::MySQL,"SELECT NOW(3),CURRENT_TIMESTAMP(6);");check(projected(*now).precision==3 && projected(*now,1).precision==6,"temporal intrinsic precision lost");
}
void storedNullabilityConstraints() {
  for(const auto &sql:{"CREATE TABLE t(id TEXT PRIMARY KEY);","CREATE TABLE t(id INT PRIMARY KEY);","CREATE TABLE t(id INTEGER,n INTEGER,PRIMARY KEY(id,n));"}) {
    auto c=parse(Dialect::SQLite,sql);const auto &table=c->model.front().tables.front().definition;
    check(table && table->columns[0].sqlType->nullability!=Nullability::NotNull,"DDL pseudo-table invented SQLite non-null primary key facts");
  }
  auto rowidDeclaration=parse(Dialect::SQLite,"CREATE TABLE t(id INTEGER,PRIMARY KEY(id));");
  check(rowidDeclaration->model.front().tables.front().definition->columns[0].sqlType->nullability==Nullability::NotNull,"table-level rowid alias lost its type fact");

  auto observed=[](Dialect d,const std::string &sql) {
    ScriptContext context(d,nullptr,{});auto c=compile(d,sql,{},&context);check(c->ok(),"constraint definition failed");
    check(!context.observe(c->model,c->model.roots.back()),"constraint context observation failed");
    return context.findTable({"","",d},{"t"});
  };
  for(const auto &sql:{"CREATE TABLE t(id TEXT PRIMARY KEY);","CREATE TABLE t(id INT PRIMARY KEY);"}) {
    auto table=observed(Dialect::SQLite,sql);check(table && table->primaryKey.empty() && !table->columns[0].nonNullKnown,"nullable SQLite primary key became a non-null proof");
    check(table->columns[0].sqlType->nullability!=Nullability::NotNull,"SQLite nullable key has a false inferred non-null type");
  }
  auto rowid=observed(Dialect::SQLite,"CREATE TABLE t(id INTEGER PRIMARY KEY);");check(rowid && rowid->primaryKey==std::vector<std::string>{"id"},"SQLite INTEGER rowid key was lost");
  auto explicitKey=observed(Dialect::SQLite,"CREATE TABLE t(id TEXT PRIMARY KEY NOT NULL);");check(explicitKey && explicitKey->columns[0].nonNullKnown && !explicitKey->primaryKey.empty(),"explicit SQLite NOT NULL key was lost");
  auto ctas=observed(Dialect::PostgreSQL,"CREATE TABLE t AS SELECT 1 AS id;");check(ctas && !ctas->columns[0].nonNullKnown && ctas->columns[0].sqlType->nullability==Nullability::Unknown,"CTAS inherited a runtime NOT NULL proof as a stored constraint");
  ScriptContext altered(Dialect::PostgreSQL,nullptr,{});
  auto apply=[&](const std::string &sql){auto c=compile(Dialect::PostgreSQL,sql,{},&altered);check(c->ok(),"ALTER nullability parse failed");check(!altered.observe(c->model,c->model.roots.back()),"ALTER nullability observation failed");};
  apply("CREATE TABLE t(n INTEGER);");apply("ALTER TABLE t ALTER COLUMN n SET NOT NULL;");
  check(altered.findTable({}, {"t"})->columns[0].nonNullKnown,"SET NOT NULL proof not retained");
  apply("ALTER TABLE t ALTER COLUMN n DROP NOT NULL;");check(!altered.findTable({}, {"t"})->columns[0].nonNullKnown,"DROP NOT NULL retained stale proof");
}
void nullableScopes() {
  MemoryCatalog catalog;TableDefinition table;table.name="a";
  SqlType type;type.family=TypeFamily::Integer;type.bits=32;type.nullability=Nullability::NotNull;
  table.columns={{"id",ValueType::Integer,std::make_shared<const SqlType>(type)}};catalog.tables.push_back(table);table.name="b";catalog.tables.push_back(table);
  auto joined=parse(Dialect::PostgreSQL,"SELECT a.id,b.id FROM a LEFT JOIN b ON a.id=b.id;",&catalog);
  check(projected(*joined,0).nullability==Nullability::NotNull && projected(*joined,1).nullability==Nullability::Nullable,"outer join null extension lost");
  auto nested=parse(Dialect::PostgreSQL,"WITH q AS(SELECT id FROM a) SELECT id FROM q;",&catalog);
  check(projected(*nested).bits==32 && projected(*nested).nullability==Nullability::NotNull,"CTE type propagation failed");
  auto grouped=parse(Dialect::PostgreSQL,"SELECT id,COUNT(*) FROM a GROUP BY ROLLUP(id);",&catalog);
  check(projected(*grouped).nullability==Nullability::Nullable,"subtotal falsely kept NOT NULL");
  check(projected(*grouped,1).nullability==Nullability::NotNull,"COUNT falsely nullable");
  auto scalar=parse(Dialect::PostgreSQL,"SELECT (SELECT id FROM a WHERE id=0);");
  check(projected(*scalar).nullability==Nullability::Nullable,"scalar subquery falsely non-null");
  auto coalesce=parse(Dialect::PostgreSQL,"SELECT COALESCE(NULL,1),CASE WHEN TRUE THEN 1 END,EXISTS(SELECT 1); ");
  check(projected(*coalesce,0).nullability==Nullability::NotNull,"COALESCE guaranteed fallback lost");
  check(projected(*coalesce,1).nullability==Nullability::Nullable,"implicit ELSE NULL lost");
  check(projected(*coalesce,2).nullability==Nullability::NotNull,"EXISTS falsely nullable");
}
void routineTypeContexts() {
  for(const auto &test:std::vector<std::pair<Dialect,std::string>>{
      {Dialect::PostgreSQL,"CREATE FUNCTION typed(p NUMERIC(6,2)) RETURNS NUMERIC(8,3) LANGUAGE plpgsql AS $$ DECLARE v NUMERIC(8,3):=p; BEGIN RETURN v; END; $$;"},
      {Dialect::MySQL,"CREATE FUNCTION typed(p DECIMAL(6,2)) RETURNS DECIMAL(8,3) BEGIN DECLARE v DECIMAL(8,3) DEFAULT p; RETURN v; END;"},
      {Dialect::SQLServer,"CREATE FUNCTION dbo.typed(@p DECIMAL(6,2)) RETURNS DECIMAL(8,3) AS BEGIN DECLARE @v DECIMAL(8,3)=@p; RETURN @v; END;"}}) {
    auto routine=compileRoutine(test.first,test.second);
    check(routine.ok(),routine.diagnostics.empty()?"routine type context missing":routine.diagnostics.front().message.c_str());
    bool parameter=false,variable=false;
    for(const auto &node:routine.model.nodes)for(const auto &query:node.code.queries)for(const auto &e:query.expressions)
      if(e.localSymbol) {
        const auto &type=node.code.types.get(e.sqlType);
        const auto &symbol=routine.ast.symbols.at(e.localSymbol);
        if(symbol.kind==SymbolKind::Parameter){
          if(test.first==Dialect::PostgreSQL)check(!type.precision && !type.scale,"ignored PostgreSQL parameter typmod became a constraint");
          else check(type.precision==6 && type.scale==2,"formal parameter precision lost");
          parameter=true;}
        else {check(type.precision==8 && type.scale==3,"local variable precision lost");variable=true;}
      }
    check(parameter && variable,"routine expression scopes not typed");
  }
  auto multiword=compileRoutine(Dialect::PostgreSQL,"CREATE FUNCTION typed(p CHARACTER VARYING(10)) RETURNS TIMESTAMP(3) WITH TIME ZONE LANGUAGE plpgsql AS $$ DECLARE v INTEGER[]; BEGIN RETURN NULL; END; $$;");
  check(multiword.ok(),multiword.diagnostics.empty()?"shared routine type parser missing":multiword.diagnostics.front().message.c_str());
  check(multiword.ast.symbols.at(1).type.arguments[0].value=="10","multiword parameter type lost length");
  bool array=false;for(const auto &symbol:multiword.ast.symbols)array |= symbol.type.arrayDimensions==1;check(array,"routine local array type not parsed");
  check(!compileRoutine(Dialect::Oracle,"CREATE FUNCTION typed(p IN NUMBER(6,2)) RETURN NUMBER IS BEGIN RETURN p; END;").ok(),"Oracle constrained formal parameter accepted");
  auto ignored=compileRoutine(Dialect::PostgreSQL,"CREATE FUNCTION typed(p NUMERIC(0)) RETURNS NUMERIC(0) LANGUAGE plpgsql AS $$ BEGIN RETURN p; END; $$;");
  check(!ignored.ok(),"invalid PostgreSQL signature type modifier was accepted");
  auto conversion=convertSql(Dialect::PostgreSQL,Dialect::MySQL,"CREATE FUNCTION typed(p NUMERIC(6,2)) RETURNS NUMERIC(8,3) LANGUAGE plpgsql AS $$ BEGIN RETURN p; END; $$;");
  check(!conversion.ok() && conversion.sql.empty(),"ignored source typmod converted into an enforced target constraint");
  MemoryCatalog catalog;RoutineDefinition f;f.name="typed_f";f.minArguments=f.maxArguments=1;
  f.resultType=ValueType::Decimal;f.kind=RoutineKind::Scalar;
  auto decimal=declared(Dialect::PostgreSQL,"NUMERIC(6,2)");f.sqlType=std::make_shared<const SqlType>(decimal);catalog.routines.push_back(f);
  auto call=parse(Dialect::PostgreSQL,"SELECT typed_f(1);",&catalog);
  check(projected(*call).precision==6 && projected(*call).scale==2,"resolved routine result type lost");
  decimal.precision=8;f.sqlType=std::make_shared<const SqlType>(decimal);catalog.routines.push_back(f);
  auto ambiguous=parse(Dialect::PostgreSQL,"SELECT typed_f(1);",&catalog);
  check(!projected(*ambiguous).precision,"overload ambiguity invented an exact return type");
}
void scriptTypesAndLimits() {
  ScriptContext context(Dialect::PostgreSQL,nullptr);
  auto source=parse(Dialect::PostgreSQL,"CREATE TABLE t(id NUMERIC(6,2) NOT NULL);");
  check(!context.observe(source->model,source->model.roots[0]),"script declaration failed");
  auto selected=parse(Dialect::PostgreSQL,"SELECT id FROM t;",&context);
  check(projected(*selected).precision==6 && projected(*selected).scale==2 && projected(*selected).nullability==Nullability::NotNull,"script declaration type facts lost");
  auto alter=parse(Dialect::PostgreSQL,"ALTER TABLE t ALTER COLUMN id TYPE NUMERIC(8,3);",&context);
  check(!context.observe(alter->model,alter->model.roots[0]),"script ALTER failed");
  selected=parse(Dialect::PostgreSQL,"SELECT id FROM t;",&context);check(projected(*selected).precision==8 && projected(*selected).scale==3,"ALTER kept stale type facts");
  auto nullable=parse(Dialect::PostgreSQL,"ALTER TABLE t ALTER COLUMN id DROP NOT NULL;",&context);
  check(!context.observe(nullable->model,nullable->model.roots[0]),"script nullable change failed");
  selected=parse(Dialect::PostgreSQL,"SELECT id FROM t;",&context);check(projected(*selected).nullability==Nullability::Nullable,"ALTER kept stale nullability");
  LanguageOptions limited;limited.limits.types=1;
  auto failed=compile(Dialect::PostgreSQL,"SELECT 1;",limited);check(!failed->ok() && failed->model.empty(),"type limit did not abort atomically");
  auto parallel=[] {auto own=parse(Dialect::PostgreSQL,"SELECT CAST(NULL AS NUMERIC(12,3));");return projected(*own).precision;};
  auto a=std::async(std::launch::async,parallel),b=std::async(std::launch::async,parallel);check(a.get()==12 && b.get()==12,"parallel type contexts failed");
}
void sqlServerNumericArithmetic() {
  constexpr auto ms = Dialect::SQLServer;
  const auto literals = parse(ms,"SELECT 2147483647,2147483648,9223372036854775808,12.345,0.003,1e2,-12.345;");
  check(projected(*literals,0).family==TypeFamily::Integer && projected(*literals,0).bits==32,
        "SQL Server int literal boundary mismatch");
  const auto shape=[](const SqlType &type,int precision,int scale) {
    return type.family==TypeFamily::Decimal && type.precision==precision && type.scale==scale;
  };
  check(shape(projected(*literals,1),10,0) && shape(projected(*literals,2),19,0),
        "SQL Server large literal should use decimal instead of implicit bigint");
  check(shape(projected(*literals,3),5,3) && shape(projected(*literals,4),3,3) && shape(projected(*literals,6),5,3),
        "SQL Server decimal literal precision/scale mismatch");
  check(projected(*literals,5).family==TypeFamily::Floating && projected(*literals,5).bits==64,
        "SQL Server scientific literal should use float");
  const auto arithmetic=parse(ms,
      "SELECT CAST(1 AS decimal(8,3))+CAST(2 AS decimal(5,2)),"
      "CAST(1 AS decimal(8,3))-CAST(2 AS decimal(5,2)),"
      "CAST(1 AS decimal(8,3))*CAST(2 AS decimal(5,2)),"
      "CAST(1 AS decimal(8,3))/CAST(2 AS decimal(5,2)),"
      "CAST(1 AS decimal(8,3))%CAST(2 AS decimal(5,2)),"
      "12.345+CAST(1 AS smallint),"
      "CAST(.0000009000 AS decimal(30,20))*CAST(1 AS decimal(30,20)),"
      "CAST(.0000009000 AS decimal(30,10))*CAST(1 AS decimal(30,10)),"
      "CAST(1 AS decimal(20,2))*CAST(1 AS decimal(20,2)),"
      "CAST(1 AS decimal(8,3))+2,"
      "CAST(1 AS decimal(8,3))+CAST(1 AS real),"
      "CAST(1 AS smallint)+CAST(1 AS bigint),-CAST(3 AS tinyint),2/3;");
  for (std::size_t i=0;i<9;++i) {
    constexpr std::pair<int,int> expected[]={{9,3},{9,3},{14,5},{16,9},{6,3},{9,3},{38,17},{38,6},{38,4}};
    check(shape(projected(*arithmetic,i),expected[i].first,expected[i].second),
          "SQL Server decimal arithmetic lost precision or scale");
  }
  const auto &modeDependent=projected(*arithmetic,9);
  check(modeDependent.family==TypeFamily::Decimal && !modeDependent.precision && !modeDependent.scale,
        "auto-parameterization-dependent precision should remain unknown");
  check(projected(*arithmetic,10).family==TypeFamily::Floating && projected(*arithmetic,10).bits==32 &&
        projected(*arithmetic,11).bits==64 && projected(*arithmetic,12).bits==16 &&
        projected(*arithmetic,12).unsignedInteger==false && projected(*arithmetic,13).bits==32,
        "SQL Server native numeric precedence / unary promotion mismatch");
}
void mysqlNumericArithmetic() {
  constexpr auto mysql = Dialect::MySQL;
  const auto shape=[](const SqlType &type,int precision,int scale) {
    return type.family==TypeFamily::Decimal && type.precision==precision && type.scale==scale;
  };
  const auto signedness=[](const SqlType &type,int bits,bool isUnsigned) {
    return type.family==TypeFamily::Integer && type.bits==bits &&
           type.unsignedInteger==isUnsigned;
  };
  const auto literals=parse(mysql,
      "SELECT 2147483647,2147483648,9223372036854775808,18446744073709551616,"
      "-2147483648,-9223372036854775808,-9223372036854775809,"
      ".05,000.0020,0.00000,-.0020,2.34E0;");
  check(signedness(projected(*literals,0),64,false) && signedness(projected(*literals,1),64,false)
        && signedness(projected(*literals,2),64,true) && shape(projected(*literals,3),20,0),
        "MySQL signed, unsigned and decimal literal boundaries");
  check(signedness(projected(*literals,4),64,false) && signedness(projected(*literals,5),64,false)
        && shape(projected(*literals,6),19,0),"MySQL negative literal boundaries");
  check(shape(projected(*literals,7),2,2) && shape(projected(*literals,8),5,4)
        && shape(projected(*literals,9),6,5) && shape(projected(*literals,10),4,4)
        && projected(*literals,11).family==TypeFamily::Floating && projected(*literals,11).bits==64,
        "MySQL fixed-point and approximate literal metadata");
  constexpr auto sql = "SELECT CAST(1 AS DECIMAL(8,3)) + CAST(2 AS DECIMAL(5,2)),"
      "CAST(1 AS DECIMAL(8,3)) - 000001,"
      "CAST(1 AS DECIMAL(60,30))*CAST(2 AS DECIMAL(60,20)),"
      "CAST(1 AS DECIMAL(8,3))/CAST(2 AS DECIMAL(5,2)),"
      "(CAST(1 AS DECIMAL(8,3))/CAST(2 AS DECIMAL(5,2)))/CAST(3 AS DECIMAL(5,2)),"
      "SUM(CAST(1 AS DECIMAL(8,3))),AVG(CAST(1 AS DECIMAL(8,3))),"
      "9223372036854775808-1;";
  auto unknown=parse(mysql,sql);
  check(!projected(*unknown,3).scale && !projected(*unknown,6).precision
        && !projected(*unknown,7).unsignedInteger,"missing MySQL session settings guessed a default");
  LanguageOptions options;
  options.mysqlDivisionPrecisionIncrement=9;
  options.mysqlNoUnsignedSubtraction=true;
  auto explicitMode=compile(mysql,sql,options);
  check(explicitMode->ok(),"explicit MySQL session options prevented compilation");
  constexpr std::pair<int,int> expected[]={{9,3},{10,3},{65,30},{19,12},{30,21},{30,3},{17,12}};
  for (std::size_t i=0;i<7;++i)
    check(shape(projected(*explicitMode,i),expected[i].first,expected[i].second),
          "MySQL exact arithmetic or aggregation precision and scale");
  check(projected(*explicitMode,3).nullability==Nullability::Nullable
        && projected(*explicitMode,7).unsignedInteger==false,
        "MySQL division nullability or NO_UNSIGNED_SUBTRACTION missing");
  const auto division=parse(mysql,"SELECT 10+15 DIV 2, 21 MOD 4 * 2, 9.9 DIV 2.1;");
  const auto &projection=division->model.front();
  const auto &sum=projection.expressions.at(projection.projections.at(0).expression);
  check(sum.value=="+" && projection.expressions.at(sum.operands.back()).value=="DIV",
        "MySQL DIV precedence differs from multiplication");
  const auto &product=projection.expressions.at(projection.projections.at(1).expression);
  check(product.value=="*" && projection.expressions.at(product.operands.front()).value=="%",
        "MySQL MOD shares multiplicative precedence with percent");
  check(projected(*division,2).family==TypeFamily::Integer && projected(*division,2).bits==64
        && projected(*division,2).nullability==Nullability::Nullable,
        "MySQL DIV did not retain its nullable integer domain");
  const auto cross=convertSql(mysql,Dialect::PostgreSQL,"SELECT 9.9 DIV 2.1;");
  check(!cross.ok(),"cross-dialect integer division guessed rounding or signedness");

}
int main(){try{
  h2PostgresTypeAndCatalogModes();
  h2MySqlModeTypes();
  h2MsSqlServerModeTypes();
  firebirdExtendedTypes();
  firebirdDecimalSessionContext();
  firebirdTimeZoneExpressions();
  firebirdTemporalLiterals();
  firebirdStringLiterals();
  firebirdLiteralCharsets();
  duckDbNumericDomains();
  damengNumericDomains();
  trinoStructuredTypes();
  canonicalArena();declaredDomains();catalogTypeParsing();typedCastsAndOwnership();qualifiedNativeTypes();aggregateResultDomains();db2AggregateDomains();postgresNumericResolution();postgresParameterTypes();sqlServerNumericArithmetic();mysqlNumericArithmetic();castDialectContracts();typedLiterals();intervalAndExtractContexts();intervalDeclarationContexts();storedNullabilityConstraints();nullableScopes();routineTypeContexts();scriptTypesAndLimits();
  std::cout<<"PASS canonical type contexts, declarations, casts, scopes, script updates and budgets\n";return 0;
}catch(const std::exception &e){std::cerr<<"FAIL SQL types: "<<e.what()<<'\n';return 1;}}
