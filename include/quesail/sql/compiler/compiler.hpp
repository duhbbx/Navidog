#pragma once

#include "types.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

namespace quesail::sql::compiler {

enum class Dialect {
  MySQL,
  PostgreSQL,
  Oracle,
  SQLite,
  SQLServer,
  MariaDB,
  OceanBase,
  TiDB,
  H2,
  Db2,
  Firebird,
  Trino,
  SparkSql,
  GoogleSql,
  Snowflake,
  Impala,
  Dremio,
  Databend,
  Kylin,
  SapHana,
  Phoenix,
  Informix,
  Vertica,
  Teradata,
  Exasol,
  QuestDb,
  InfluxDb3,
  CnosDb,
  Tdengine,
  IoTDbTable,
  Ignite2,
  Ignite3,
  Access,
  Iris,
  Cache,
  HsqlDb,
  Derby,
  IoTDbTree,
  Flink,
  Cassandra,
  MonetDb,
  Ydb,
  Drill,
  Druid,
  Pinot,
  Cubrid,
  SqlAnywhere,
  KsqlDb,
  Netezza,
  VoltDb,
  CouchbaseSql,
  Count
};
constexpr bool isEmbeddedJavaSql(Dialect dialect) { return dialect == Dialect::HsqlDb || dialect == Dialect::Derby; }
constexpr bool isInterSystemsSql(Dialect dialect) { return dialect == Dialect::Iris || dialect == Dialect::Cache; }
constexpr bool isIgniteSql(Dialect dialect) { return dialect == Dialect::Ignite2 || dialect == Dialect::Ignite3; }
constexpr bool isMySqlDialect(Dialect dialect) {
  return dialect == Dialect::MySQL || dialect == Dialect::MariaDB ||
         dialect == Dialect::OceanBase || dialect == Dialect::TiDB;
}
constexpr bool isWarehouseSql(Dialect dialect) {
  return dialect == Dialect::SparkSql || dialect == Dialect::GoogleSql || dialect == Dialect::Flink;
}
constexpr bool isLakehouseSql(Dialect dialect) {
  return dialect == Dialect::Impala || dialect == Dialect::Dremio || dialect == Dialect::Databend;
}
const char *dialectName(Dialect dialect);
std::optional<Dialect> parseDialect(std::string_view name);
// Source identifier folding; does not assume a database collation policy.
std::string canonicalIdentifier(Dialect, std::string value, bool quoted);
bool allowsDerivedColumnAliases(Dialect);

struct SourceRange {
  std::size_t begin = 0, end = 0;
};
struct SourcePosition {
  std::size_t line = 1, byteColumn = 1;
};
class SourceBuffer {
public:
  explicit SourceBuffer(std::string text, std::string name = "<input>");
  const std::string &text() const { return text_; }
  const std::string &name() const { return name_; }
  std::string_view slice(SourceRange range) const;
  SourcePosition position(std::size_t offset) const;

private:
  std::string text_, name_;
  std::vector<std::size_t> lines_;
};

// Stable diagnostic codes with half-open UTF-8 byte ranges. The editor adapter
// maps these to UTF-16 positions without coupling the compiler to Qt.
enum class DiagnosticCode {
  InvalidEncoding,
  LexicalError,
  ExpectedToken,
  UnsupportedSyntax,
  ResourceLimit,
  DuplicateAlias,
  UnknownTable,
  UnknownColumn,
  AmbiguousColumn,
  InvalidQueryShape,
  Stopped,
  UnknownRoutine,
  RoutineArgumentCount,
  RoutineArgumentName,
  CursorRuntime, PreparedRuntime, UnsupportedVersion, DynamicSqlRuntime, UnknownParameter
};
struct Diagnostic {
  DiagnosticCode code;
  SourceRange range;
  std::string message;
};
struct Limits {
  std::size_t sourceBytes = 4 * 1024 * 1024, tokens = 250000, nodes = 100000;
  std::size_t nesting = 128, statements = 200, diagnostics = 100;
  std::size_t queries = 1000, columnsPerQuery = 4096, inferredColumns = 32768;
  std::size_t groupingSets=256,groupingReferences=8192,types=8192;
};
enum class SqlExtension {
  None, DuckDb, ClickHouse, CockroachDb, Doris, StarRocks, YugabyteDb, OceanBaseOracle,
  OpenGauss, Dameng, PrestoSql, PolarDbPostgres, Dolt, GreatSql, PolarDbMySql,
  TimescaleDb, SelectDb, Turso, CloudflareD1, Rqlite, Hive, DatabricksSql,
  BigQuery, Spanner, SpannerPostgres, Redshift, Cloudberry, RisingWave, Materialize, YashanDb, KwDb, TdSql, OpenTenBase, PolarDbX, GBase8a, GBase8s, GBase8c, XuguDb, GoldenDb, ManticoreSearch, Inceptor, ArgoDb, Doltgres, IvorySql, SunDb, Oscar, Vastbase, HighGo, HighGoMySql, ScyllaDb, SingleStore, Hologres, CrateDb, SynapseDedicated, Firebolt, Greenplum, FireboltCore, AlloyDb, TimesTen, TimesTenScaleout, Athena, SapAse, Yellowbrick, Babelfish, SapIq, AuroraDsql, Vitess, Db2ForI, Db2ForISystem, Db2ForZos, MariaDbOracle, FabricWarehouse, EdbAdvancedServer, MySqlNdb, H2Oracle, H2Strict, H2Postgres, H2MySql, H2MariaDb, H2MsSqlServer, H2LegacyMode, H2Db2, H2Derby, H2HsqlDb, Count
};
constexpr bool isGreenplumFamily(SqlExtension extension) {
  return extension == SqlExtension::Greenplum || extension == SqlExtension::Cloudberry;
}
constexpr bool isTimesTenFamily(SqlExtension extension) {
  return extension == SqlExtension::TimesTen || extension == SqlExtension::TimesTenScaleout;
}
constexpr bool isFireboltFamily(SqlExtension extension) {
  return extension == SqlExtension::Firebolt || extension == SqlExtension::FireboltCore;
}
constexpr bool isDb2ForI(SqlExtension extension) {
  return extension == SqlExtension::Db2ForI || extension == SqlExtension::Db2ForISystem;
}
constexpr bool h2MySqlFamilyMode(SqlExtension extension) {
  return extension == SqlExtension::H2MySql || extension == SqlExtension::H2MariaDb;
}
enum class H2ModeFeature : std::uint32_t {
  SelectTop = 1u << 0, ModifyTop = 1u << 1, Limit = 1u << 2, Minus = 1u << 3,
  EmptyIn = 1u << 4, AutoIncrement = 1u << 5, IdentityType = 1u << 6, SerialTypes = 1u << 7,
  IdentityClause = 1u << 8, SequencePseudoColumn = 1u << 9, MergeWhere = 1u << 10,
  BitData = 1u << 11, IsolationSuffix = 1u << 12, DummyTable = 1u << 13,
  TextPlus = 1u << 14, IgnoreNullExtremes = 1u << 15, LegacyTimestampTypes = 1u << 16
};
bool supportsH2ModeFeature(SqlExtension extension, H2ModeFeature feature);

constexpr bool usesCoreSqlGrammar(SqlExtension extension) {
  switch (extension) {
  case SqlExtension::None:
  case SqlExtension::PolarDbPostgres:
  case SqlExtension::AuroraDsql:
  case SqlExtension::EdbAdvancedServer:
  case SqlExtension::GreatSql:
  case SqlExtension::MySqlNdb:
  case SqlExtension::Vitess:
  case SqlExtension::PolarDbMySql:
  case SqlExtension::TimescaleDb:
  case SqlExtension::Turso:
  case SqlExtension::CloudflareD1:
  case SqlExtension::Rqlite:
  case SqlExtension::Cloudberry: case SqlExtension::Greenplum:
  case SqlExtension::KwDb:
  case SqlExtension::TdSql:
  case SqlExtension::OpenTenBase:
  case SqlExtension::PolarDbX:
  case SqlExtension::GBase8a:
  case SqlExtension::GBase8c:
  case SqlExtension::GoldenDb:
  case SqlExtension::Doltgres:
  case SqlExtension::IvorySql:
  case SqlExtension::Vastbase:
  case SqlExtension::HighGo:
  case SqlExtension::SingleStore: case SqlExtension::Hologres: case SqlExtension::AlloyDb: return true;
  default: return false;
  }
}
struct DialectProfile {
  Dialect dialect;
  SqlExtension extension = SqlExtension::None;
  bool operator==(const DialectProfile &other) const {
    return dialect == other.dialect && extension == other.extension;
  }
  bool operator!=(const DialectProfile &other) const { return !(*this == other); }
};
constexpr bool isMppSql(Dialect dialect) {
  return dialect == Dialect::Vertica || dialect == Dialect::Teradata || dialect == Dialect::Exasol || dialect == Dialect::Netezza;
}
constexpr bool caseInsensitiveIdentifiers(Dialect dialect) {
  return dialect == Dialect::Vertica || dialect == Dialect::Teradata || dialect == Dialect::QuestDb ||
         dialect == Dialect::Tdengine || dialect == Dialect::IoTDbTable ||
         dialect == Dialect::Access || dialect == Dialect::Cubrid || dialect == Dialect::SqlAnywhere || dialect == Dialect::VoltDb ||
         isInterSystemsSql(dialect);
}
constexpr bool isDataFusionSql(Dialect dialect) {
  return dialect == Dialect::CnosDb || dialect == Dialect::InfluxDb3;
}
constexpr bool analysisOnlyProfile(DialectProfile profile) {
  return isWarehouseSql(profile.dialect) || isLakehouseSql(profile.dialect) || profile.dialect == Dialect::Snowflake ||
         profile.dialect == Dialect::Kylin || profile.dialect == Dialect::SapHana || profile.dialect == Dialect::Phoenix ||
         profile.dialect == Dialect::Informix || isMppSql(profile.dialect) ||
         profile.dialect == Dialect::QuestDb || isDataFusionSql(profile.dialect) ||
         profile.dialect == Dialect::Tdengine || profile.dialect == Dialect::IoTDbTable ||
         profile.dialect == Dialect::IoTDbTree || isIgniteSql(profile.dialect) ||
         profile.extension == SqlExtension::Redshift || profile.extension == SqlExtension::SpannerPostgres ||
         profile.dialect == Dialect::Access || isInterSystemsSql(profile.dialect) || isEmbeddedJavaSql(profile.dialect) ||
         isGreenplumFamily(profile.extension) || profile.extension == SqlExtension::RisingWave ||
         profile.extension == SqlExtension::Materialize || profile.extension == SqlExtension::YashanDb ||
         profile.extension == SqlExtension::KwDb || profile.extension == SqlExtension::TdSql ||
         profile.extension == SqlExtension::OpenTenBase || profile.extension == SqlExtension::PolarDbX ||
         profile.extension == SqlExtension::GBase8a || profile.extension == SqlExtension::GBase8c ||
         profile.extension == SqlExtension::XuguDb || profile.extension == SqlExtension::GoldenDb ||
         profile.extension == SqlExtension::ManticoreSearch ||
         profile.extension == SqlExtension::Doltgres || profile.extension == SqlExtension::IvorySql ||
         profile.extension == SqlExtension::SunDb || profile.extension == SqlExtension::Oscar ||
         profile.extension == SqlExtension::Vastbase || profile.extension == SqlExtension::HighGo ||
         profile.extension == SqlExtension::HighGoMySql || profile.extension == SqlExtension::SingleStore ||
         profile.extension == SqlExtension::Hologres || profile.extension == SqlExtension::CrateDb ||
         profile.dialect == Dialect::Cassandra || profile.dialect == Dialect::MonetDb ||
         profile.dialect == Dialect::Ydb || profile.dialect == Dialect::Drill || profile.dialect == Dialect::Druid ||
         profile.dialect == Dialect::Pinot || profile.dialect == Dialect::Cubrid || profile.dialect == Dialect::SqlAnywhere || profile.dialect == Dialect::KsqlDb || profile.dialect == Dialect::VoltDb ||
         profile.extension == SqlExtension::SynapseDedicated || profile.extension == SqlExtension::AlloyDb ||
         profile.extension == SqlExtension::SapAse || profile.extension == SqlExtension::Yellowbrick ||
         profile.extension == SqlExtension::Babelfish || profile.extension == SqlExtension::AuroraDsql ||
         profile.extension == SqlExtension::Vitess || isDb2ForI(profile.extension) ||
         profile.extension == SqlExtension::Db2ForZos ||
         profile.extension == SqlExtension::MariaDbOracle || profile.extension == SqlExtension::FabricWarehouse ||
         profile.extension == SqlExtension::EdbAdvancedServer || profile.extension == SqlExtension::MySqlNdb ||
         (profile.dialect == Dialect::H2 && profile.extension != SqlExtension::None) ||
         profile.dialect == Dialect::CouchbaseSql ||
         isFireboltFamily(profile.extension) || isTimesTenFamily(profile.extension);
}
std::optional<DialectProfile> parseDialectProfile(std::string_view name);
std::string_view dialectProfileName(DialectProfile profile);
enum class OpenGaussMode { Oracle, MySql, Teradata, PostgreSql };
std::optional<OpenGaussMode> parseOpenGaussMode(std::string_view name);
std::string_view openGaussModeName(OpenGaussMode mode);
constexpr bool supportsQualify(SqlExtension extension) {
  return extension == SqlExtension::DuckDb || extension == SqlExtension::ClickHouse ||
         extension == SqlExtension::StarRocks || extension == SqlExtension::DatabricksSql ||
         extension == SqlExtension::BigQuery || extension == SqlExtension::Redshift ||
         extension == SqlExtension::FabricWarehouse;
}
constexpr bool supportsQualify(Dialect dialect, SqlExtension extension) {
  return dialect == Dialect::H2 || dialect == Dialect::Snowflake || dialect == Dialect::Dremio ||
         dialect == Dialect::Databend || dialect == Dialect::Teradata || dialect == Dialect::Pinot ||
         supportsQualify(extension);
}
constexpr bool isDorisGrammar(SqlExtension extension) {
  return extension == SqlExtension::Doris || extension == SqlExtension::SelectDb;
}
constexpr bool isOlapExtension(SqlExtension extension) {
  return isDorisGrammar(extension) || extension == SqlExtension::StarRocks;
}
struct MySqlVersion {
  int major = 0;
  int minor = 0;
  std::optional<int> patch;
  bool operator==(const MySqlVersion &other) const {
    return major == other.major && minor == other.minor && patch == other.patch;
  }
  bool operator!=(const MySqlVersion &other) const { return !(*this == other); }
};
std::optional<MySqlVersion> parseMySqlVersion(std::string_view version);
struct EngineVersion {
  int major = 0;
  std::optional<int> minor, patch, revision;
  bool operator==(const EngineVersion &) const;
  // A version family can omit the components it does not identify.
  bool couldMeet(int major, int minor = 0, int patch = 0, int revision = 0) const;
};
std::optional<EngineVersion> parseEngineVersion(std::string_view version);
enum class Db2DecimalMode { Default, Dec15, Dec31 };
struct Db2AggregateOptions {
  std::optional<bool> largeAggregation;
  std::optional<Db2DecimalMode> decimalMode;
  bool operator==(const Db2AggregateOptions &other) const {
    return largeAggregation == other.largeAggregation && decimalMode == other.decimalMode;
  }
};
struct ServerVersionOptions {
  bool mysqlLegacyLockPriority = false; // MySQL removed LOW_PRIORITY WRITE table locks in 8.4.
  bool iotdbTable = false;
  std::optional<DialectProfile> queryEngine;
  std::optional<int> postgresMajor, oracleMajor, oracleReleaseUpdate, sqlServerMajor;
  std::optional<int> sqlServerCompatibilityLevel;
  std::optional<bool> synapseMultiColumnDistribution;
  std::optional<bool> sqlServerCaseSensitiveIdentifiers;
  std::optional<std::pair<int, int>> mariaDbVersion;
  std::optional<MySqlVersion> mySqlVersion;
  Db2AggregateOptions db2Aggregates;
  std::optional<EngineVersion> tiDbVersion, oceanBaseVersion;
  std::optional<EngineVersion> openGaussVersion;
  // Native product releases for compatibility profiles, independent of wire versions.
  std::optional<EngineVersion> nativeProductVersion;
  std::optional<OpenGaussMode> openGaussMode;
  bool operator==(const ServerVersionOptions &other) const {
    return postgresMajor == other.postgresMajor && oracleMajor == other.oracleMajor &&
        oracleReleaseUpdate == other.oracleReleaseUpdate && sqlServerMajor == other.sqlServerMajor &&
        sqlServerCompatibilityLevel == other.sqlServerCompatibilityLevel &&
        synapseMultiColumnDistribution == other.synapseMultiColumnDistribution &&
        sqlServerCaseSensitiveIdentifiers == other.sqlServerCaseSensitiveIdentifiers &&
        mySqlVersion == other.mySqlVersion && mariaDbVersion == other.mariaDbVersion &&
        db2Aggregates == other.db2Aggregates &&
        tiDbVersion == other.tiDbVersion && oceanBaseVersion == other.oceanBaseVersion &&
        openGaussVersion == other.openGaussVersion && openGaussMode == other.openGaussMode &&
        nativeProductVersion == other.nativeProductVersion &&
        mysqlLegacyLockPriority == other.mysqlLegacyLockPriority && iotdbTable == other.iotdbTable &&
        queryEngine == other.queryEngine;
  }
  bool operator!=(const ServerVersionOptions &other) const { return !(*this == other); }
};
enum class DrillIdentifierQuote { Backtick, DoubleQuote, Bracket };
struct DrillQuotingChange {
  bool system = false;
  std::optional<DrillIdentifierQuote> value; // No value represents RESET.
  SourceRange origin;
};
struct DrillQuotingState {
  std::optional<DrillIdentifierQuote> system, session;
  DrillIdentifierQuote effective(DrillIdentifierQuote initial) const {
    return session.value_or(system.value_or(initial));
  }
  void apply(const DrillQuotingChange &change) {
    if (change.system) system = change.value.value_or(DrillIdentifierQuote::Backtick);
    else session = change.value;
  }
};
enum class SqlServerResultAnalysis { None, Batch, EmbeddedBatches };
enum class BabelfishRowversionMode { Strict, Ignore, Unknown };
struct LanguageOptions : ServerVersionOptions {
  SqlExtension extension = SqlExtension::None;
  Limits limits;
  bool mysqlAnsiQuotes = false;
  bool mysqlNoBackslashEscapes = false;
  bool mysqlPipesAsConcat = false;
  std::function<bool()> shouldStop;
  // Session values, when available. Missing facts must not be replaced by
  // server defaults, since either option can be overridden on a connection.
  std::optional<int> mysqlDivisionPrecisionIncrement;
  std::optional<bool> mysqlNoUnsignedSubtraction;
  std::optional<bool> duckDbIntegerDivision; // Effective integer_division setting, when known.
  bool calciteExtensions = false;
  bool describeSelectArity = false, describeQueryOutput = false;
  SqlServerResultAnalysis sqlServerResultAnalysis = SqlServerResultAnalysis::None;
  bool checkEmbeddedSql = false; // Runtime advisory on directly quoted SQL text.
  // MySQL/MariaDB/TiDB native function-token lookup skips whitespace in this mode.
  bool mysqlIgnoreSpace = false;
  bool sqlServerQuotedIdentifier = true;
  std::optional<bool> sapAseQuotedIdentifier;
  BabelfishRowversionMode babelfishRowversion = BabelfishRowversionMode::Strict;
  bool tsqlQuotedIdentifier() const {
    return extension == SqlExtension::SapAse ? sapAseQuotedIdentifier.value_or(false) : sqlServerQuotedIdentifier;
  }
  bool ydbAnsiLexer = false;
  bool cubridAnsiQuotes = true;
  bool cubridBackslashEscapes = false;
  bool sqlAnywhereQuotedIdentifier = true;
  bool sqlAnywhereLimitKeyword = false;
  bool sqlAnywhereLimitNonKeyword = false;
  DrillIdentifierQuote drillIdentifierQuote = DrillIdentifierQuote::Backtick;
  DrillQuotingState drillQuotingState;
  // Effective SQL Server ANSI_NULLS mode, when known by the caller or script.
  std::optional<bool> sqlServerAnsiNulls;
  void setServerVersions(const ServerVersionOptions &versions) { ServerVersionOptions::operator=(versions); }
  // SQLite's native major*1000000 + minor*1000 + patch version encoding.
  std::optional<int> sqliteVersionNumber = {};
  // Library builds can omit JSON modules, even when the release number qualifies.
  std::optional<bool> sqliteTextJsonWalk, sqliteBinaryJsonWalk;
  bool mySqlAtLeast(int major, int minor, int patch = 0) const {
    if (!mySqlVersion) return true;
    if (mySqlVersion->major != major) return mySqlVersion->major > major;
    if (mySqlVersion->minor != minor) return mySqlVersion->minor > minor;
    return !mySqlVersion->patch || *mySqlVersion->patch >= patch;
  }
  bool mysqlAnsiIdentifiers() const { return mysqlAnsiQuotes || extension == SqlExtension::MariaDbOracle; }
  bool mariaDbAtLeast(int major, int minor = 0) const {
    if (!mariaDbVersion && extension == SqlExtension::MariaDbOracle && nativeProductVersion)
      return nativeProductVersion->couldMeet(major, minor);
    return mariaDbVersion.value_or(std::pair<int, int>{11, 4}) >= std::pair<int, int>{major, minor};
  }
  bool sqlServerAtLeast(int version) const { return !sqlServerMajor || *sqlServerMajor >= version; }
  bool oracleAtLeast(int version) const { return !oracleMajor || *oracleMajor >= version; }
  bool postgresAtLeast(int version) const { return !postgresMajor || *postgresMajor >= version; }
};
constexpr bool jsonMembershipDialect(Dialect dialect) {
  return dialect == Dialect::MySQL || dialect == Dialect::TiDB;
}
enum class TokenKind {
  Word,
  Identifier,
  Number,
  String,
  BinaryLiteral,
  Parameter,
  Symbol,
  Comment,
  End,
  Variable,
  Window,
  AggregateFilter, // operands: [aggregate call, boolean predicate].
  Duration,
  AccessDateTime,
  IoTDbTreeDateTime,
  CqlUuid,
  YdbNumber,
  Db2zGigabytes
};
struct Token {
  TokenKind kind;
  SourceRange range;
  std::string value;
};

using IdentifierId = std::uint32_t;
using ExprId =
    std::uint32_t; // 0 is invalid; ASTContext owns all expression nodes.
using QueryId = std::uint32_t; // 1-based arena index, 0 means no nested query.
enum class GroupingQuantifier { All, Distinct };
struct GroupingSetQuantifier {
  GroupingQuantifier value;
  SourceRange origin;
};
struct NamePart {
  IdentifierId identifier = 0;
  bool quoted = false;
  SourceRange range;
};
using QualifiedName = std::vector<NamePart>;
enum class ExprKind {
  Name,
  Number,
  String,
  Null,
  Boolean,
  Parameter,
  Star,
  Unary,
  Binary,
  Call,
  NamedArgument,
  OutputArgument,
  BinaryLiteral,
  Cast,
  Between,
  In,
  IsNull,
  Case,
  Subquery,
  Exists,
  Default,
  Row,
  Quantified,
  Variable,
  Window,
  AggregateFilter, // operands: [aggregate call, boolean predicate].
  TypedLiteral, // Structured source type plus decoded literal, no raw SQL.
  Interval,
  Extract,
  TruthTest,
  ArrayConstructor,
  Subscript,
  MergeAction,
  LikeEscape, // operands: [value, pattern, explicit escape expression].
  Convert, // SQL Server CONVERT/TRY_CONVERT/TRY_CAST; value + optional style, castType owns the target.
  HierarchyValue, // Oracle LEVEL, CONNECT_BY_ISLEAF, and CONNECT_BY_ISCYCLE.
  OracleCursorAttribute,
  OracleSequenceValue, // Bound only after checking whether a column or PL/SQL symbol shadows it.
  PostgresMultiUnnest, // A FROM invocation with an output member for each array.
  PostgresSubstring,
  Collate, // one scalar operand and the name of the explicitly selected collation.
  DuckDbLambda,
  PostgresJsonPredicate,
  Db2SpecialRegister,
  SqlTrim, // source, optional trim character/set. Value is BOTH, LEADING or TRAILING.
  PostgresCompositeField, // one composite operand and an unqualified field name
  PostgresCompositeWildcard, // one composite operand expanded by the source server
  SqlServerTypeMethod, // :: includes the type name; . takes a receiver as its first operand.
  SequenceValue,
  AtTimeZone, // Value and written zone, or just value for AT LOCAL.
  MySqlUserVariableAssignment, // Canonical @variable in value and one scalar right-hand operand.
  OracleAssociativeChoice, // Key and value operands in a PL/SQL qualified expression.
  OracleExceptionStatus, // SQLCODE or SQLERRM bound to the implicit STANDARD package.
  OracleRecordField, // One record operand and the selected member name.
  OracleNestedCollectionElement, // A collection-valued expression and one parenthesized index.
  OracleReturningColumn, // One SQL column with an explicit OLD or NEW row version.
  MariaDbTriggerPredicate, // Native INSERTING, UPDATING or DELETING in a trigger body.
  OracleAssociativeIterator,
  OracleIteratorQuery,
  OracleIteratorDynamicQuery, // SQL text followed by positional input binds.
  CouchbaseMissing,
  CouchbaseObject, // Alternating key and value expressions in source order.
  CouchbaseField, // The first operand is the receiver and name is the field.
  CouchbaseSlice, // Receiver and written bounds. The value records which bounds are present.
  CouchbasePresenceTest,
  OracleIteratorCursor,
  VitessOffset,
  VitessSequenceValue,
  Db2iRelativeRecordNumber,
  TrinoRowField, TrinoRowWildcard, TrinoRelationOrRowWildcard,
  HsqlDbPeriodPredicate, // Four bounds, or two bounds and a point for CONTAINS.
  HsqlDbRowOverlaps, // SQL row form also permits an interval as the second value.
  CubridCollection, // Kind in value, plus scalar elements or a query whose cells become elements.
  CubridCollectionPredicate, // Native membership and set comparisons, with two operands.
  CrateObject, // The written keys are names, in the same order as the value operands.
};
// Subscript.value stores one kind per bracket pair. Operands start with the
// base expression, followed by the indices and written slice bounds in order.
enum class SubscriptKind : char { Index='i', Range='b', Lower='l', Upper='u', Full='s' };
// Window operands are [function, partition keys, order keys, frame offsets].
// Counts and bound kinds describe the owning operand vector in AST and IR.
enum class WindowBound {
  None,
  UnboundedPreceding,
  Preceding,
  CurrentRow,
  Following,
  UnboundedFollowing
};
enum class WindowExclusion { None, NoOthers, CurrentRow, Group, Ties };
const char *windowExclusionName(WindowExclusion);
enum class WindowNullTreatment { Respect, Ignore };
struct WindowNullTreatmentSyntax {
  WindowNullTreatment mode;
  SourceRange origin;
};
std::string_view windowNullTreatmentName(WindowNullTreatment);
enum class WindowValuePosition { First, Last };
struct WindowValuePositionSyntax {
  WindowValuePosition direction;
  SourceRange origin;
};
std::string_view windowValuePositionName(WindowValuePosition);
struct WindowOrdering {
  bool descending = false;
  std::string nulls;
  bool explicitAscending = false;
};
enum class AggregateOrderPlacement { ArgumentList, WithinGroup };
struct AggregateInputOrder {
  std::size_t arguments = 0; // Remaining operands are row ordering keys.
  std::vector<WindowOrdering> ordering;
  AggregateOrderPlacement placement = AggregateOrderPlacement::ArgumentList;
};
enum class ListAggOverflow { Default, Error, Truncate };
enum class ListAggOverflowCount { Default, WithCount, WithoutCount };
struct OracleListAgg {
  std::size_t arguments = 1;
  bool indicator = false;
  ListAggOverflow overflow = ListAggOverflow::Default;
  ListAggOverflowCount count = ListAggOverflowCount::Default;
  std::vector<WindowOrdering> ordering;
  SourceRange overflowRange;
};
enum class GroupConcatSeparator { Default, Text, Hexadecimal };
enum class GroupConcatLimit { None, Count, CountOffset, OffsetCount };
struct GroupConcatOrdering {
  bool descending = false;
  bool explicitAscending = false;
  bool parenthesizedLiteral = false;
};
struct MySqlGroupConcat {
  std::size_t arguments = 0;
  std::vector<GroupConcatOrdering> ordering;
  GroupConcatSeparator separator = GroupConcatSeparator::Default;
  std::string hexSeparator;
  SourceRange separatorKeyword;
  GroupConcatLimit limit = GroupConcatLimit::None;
  std::size_t limitOperandCount() const {
    return limit == GroupConcatLimit::None ? 0 : limit == GroupConcatLimit::Count ? 1 : 2;
  }
};
struct WindowSpec {
  std::size_t partitions = 0;
  std::vector<WindowOrdering> ordering;
  std::string frameUnit;
  bool between = false;
  WindowBound start = WindowBound::None, end = WindowBound::None;
  WindowExclusion exclusion = WindowExclusion::None;
};
// Original PostgreSQL spelling, separate from the resolved semantic window.
// Local keys are a suffix of the resolved operands; no borrowed arena IDs.
struct WindowSource {
  std::string reference;
  bool bare = false;
  WindowSpec specification;
  std::size_t keys = 0;
};
struct NamedWindowDefinition {
  NamePart name;
  WindowSpec specification;
  std::vector<ExprId> keys;
  std::optional<WindowSource> source = {};
};
struct IntervalSpec {
  IntervalField leading=IntervalField::None,trailing=IntervalField::None;
  IntervalUnit mysqlUnit=IntervalUnit::None;
  std::optional<int> leadingPrecision,fractionalPrecision;
  bool prefixPrecision=false; // PostgreSQL INTERVAL(p) 'value'.
};
enum class JsonNullPolicy { Default, NullOnNull, AbsentOnNull };
struct JsonConstructorSpec {
  JsonNullPolicy nullPolicy=JsonNullPolicy::Default;
  bool returningJson=false; // SQL Server 2025 RETURNING JSON; otherwise nvarchar(max).
  bool aggregate=false;
  std::shared_ptr<const std::vector<WindowOrdering>> ordering = {};
};
struct FirebirdLiteralCharset {
  std::string name;
  SourceRange origin;
};
enum class SqlServerFullTextTarget { Column, Columns, AllColumns, Property };
struct SqlServerFullTextProperty {
  std::string name;
  SourceRange origin;
  bool unicodeString = false;
};
struct SqlServerFullTextPredicate {
  SqlServerFullTextTarget target = SqlServerFullTextTarget::Column;
  std::optional<SqlServerFullTextProperty> property;
};
std::string validateIntervalSpec(const IntervalSpec &,Dialect);
bool validExtractField(std::string_view,Dialect);
const char *intervalFieldName(IntervalField);
const char *intervalUnitName(IntervalUnit);
template<class Qualified> struct BasicTypeSpec;
struct OracleAssociativeIteration;
struct OracleIteratorCursorBinding;
struct Projection;
struct ModelProjection;
enum class DuckDbColumnSelectionKind { Star, Names, Regex, Computed, Lambda };
struct DuckDbColumnLiteral {
  std::string value;
  SourceRange origin;
};
template<class Wildcard> struct DuckDbColumnSelection {
  DuckDbColumnSelectionKind kind = DuckDbColumnSelectionKind::Star;
  std::vector<DuckDbColumnLiteral> literals;
  std::shared_ptr<const Wildcard> wildcard;
  std::vector<std::string> qualifierSpelling;
};
enum class JsonValueResponse { Unspecified, Null, Error, Default };
struct MySqlJsonValueSpec {
  std::string pathIntroducer;
  std::string characterSet;
  JsonValueResponse onEmpty = JsonValueResponse::Unspecified;
  JsonValueResponse onError = JsonValueResponse::Unspecified;
};
enum class PostgresJsonFunction { Exists, Value, Query };
enum class PostgresJsonPredicateKind { Default, Value, Scalar, Array, Object };
enum class PostgresJsonKeys { Default, WithUnique, WithoutUnique };
struct PostgresJsonPredicate {
  PostgresJsonPredicateKind kind = PostgresJsonPredicateKind::Default;
  PostgresJsonKeys keys = PostgresJsonKeys::Default;
  bool negated = false;
};
std::string_view postgresJsonPredicateKindName(PostgresJsonPredicateKind);
enum class PostgresJsonFormat { Default, Json, JsonUtf8 };
enum class PostgresJsonWrapper { Default, Without, Conditional, Unconditional };
enum class PostgresJsonQuotes { Default, Keep, Omit };
enum class PostgresJsonResponse { Unspecified, Null, Error, Default, True, False, Unknown, EmptyArray, EmptyObject };
template<class Name> struct BasicPostgresJsonArgument {
  Name name;
  PostgresJsonFormat format = PostgresJsonFormat::Default;
};
template<class Name> struct BasicPostgresJsonCall {
  PostgresJsonFunction function = PostgresJsonFunction::Exists;
  PostgresJsonFormat inputFormat = PostgresJsonFormat::Default;
  PostgresJsonFormat outputFormat = PostgresJsonFormat::Default;
  PostgresJsonWrapper wrapper = PostgresJsonWrapper::Default;
  PostgresJsonQuotes quotes = PostgresJsonQuotes::Default;
  PostgresJsonResponse onEmpty = PostgresJsonResponse::Unspecified;
  PostgresJsonResponse onError = PostgresJsonResponse::Unspecified;
  // Operands are context, path, PASSING values, and the explicit DEFAULT values
  // for ON EMPTY and ON ERROR, in that order.
  std::vector<BasicPostgresJsonArgument<Name>> passing;
};
enum class DuckDbLambdaFunction { Transform, Filter, Reduce };
std::optional<DuckDbLambdaFunction> duckDbLambdaFunction(const std::vector<std::string> &);
template<class Name> struct DuckDbLambdaParameter {
  Name name;
  std::uint32_t symbol = 0;
};
enum class MySqlFullTextMode { Default, NaturalLanguage, Boolean, QueryExpansion, NaturalLanguageExpansion };
std::string_view mySqlFullTextModeName(MySqlFullTextMode);

template <class Name> struct BasicInformixRelationLocation {
  std::optional<Name> database, server;
  SourceRange origin;
};

enum class InformixDatabaseScope { Inherited, Local, Remote, Closed };
struct InformixDatabaseSession {
  bool close = false, exclusive = false;
  bool quoted = false, path = false;
  std::string database, server;
  SourceRange origin, nameOrigin;
};

struct Expr {
  ExprKind kind = ExprKind::Null;
  SourceRange range;
  std::string
      value; // Original numeric spelling; decoded string; canonical operator.
  QualifiedName name;
  std::vector<ExprId> operands;
  QueryId query = 0;
  bool distinct = false, explicitElse = false;
  std::optional<WindowSpec> window = {};
  // Belongs to this window invocation, independently of any named window.
  std::optional<WindowNullTreatmentSyntax> windowNullTreatment = {};
  std::optional<WindowValuePositionSyntax> windowValuePosition = {};
  std::shared_ptr<const BasicTypeSpec<QualifiedName>> castType = {};
  std::shared_ptr<const IntervalSpec> interval = {};
  // Last operand is the per-row ordering argument for WITHIN GROUP.
  std::shared_ptr<const WindowOrdering> withinGroup = {};
  // JSON_OBJECT operands alternate key/value; JSON_ARRAY operands are elements.
  // Syntax policy is structured separately from the owning argument expressions.
  std::optional<JsonConstructorSpec> jsonConstructor = {};
  std::optional<WindowSource> windowSource = {};
  std::shared_ptr<const OracleListAgg> oracleListAgg = {};
  std::shared_ptr<const MySqlGroupConcat> mysqlGroupConcat = {};
  std::shared_ptr<const AggregateInputOrder> aggregateInputOrder = {};
  std::shared_ptr<const SqlServerFullTextPredicate> sqlServerFullText = {};
  // MATCH columns followed by the AGAINST search expression.
  std::optional<MySqlFullTextMode> mySqlFullText = {};
  std::shared_ptr<const DuckDbColumnSelection<Projection>> duckDbColumns = {};
  std::shared_ptr<const std::vector<DuckDbLambdaParameter<NamePart>>> duckDbLambda;
  std::uint32_t duckDbLambdaSymbol = 0;
  bool duckDbLambdaBodyName = false;
  std::shared_ptr<const MySqlJsonValueSpec> mySqlJsonValue = {};
  std::shared_ptr<const BasicPostgresJsonCall<NamePart>> postgresJson = {};
  std::optional<PostgresJsonPredicate> postgresJsonPredicate;
  std::string mySqlLiteralIntroducer = {};
  std::shared_ptr<const FirebirdLiteralCharset> firebirdLiteralCharset = {};
  std::shared_ptr<const QualifiedName> oracleSequenceDatabaseLink = {};
  bool openGaussIncomingValue = false;
  bool h2IncomingValue = false;
  std::shared_ptr<const OracleAssociativeIteration> oracleAssociativeIteration = {};
  std::shared_ptr<const OracleIteratorCursorBinding> oracleIteratorCursor = {};
  std::uint32_t oracleIteratorSymbol = 0;
  std::shared_ptr<const BasicInformixRelationLocation<NamePart>> informixLocation;
  std::optional<SourceRange> exasolLocalAlias;
};
template<class Name> struct WildcardReplacement {
  ExprId expression = 0;
  Name target;
  SourceRange targetOrigin;
};
template<class Qualified, class Name> struct WildcardRename {
  Qualified source;
  Name target;
  SourceRange origin;
};
struct SqlServerScalarName {
  std::string name;
  SourceRange origin;
};
enum class SqlServerScalarOperator { Assign, Add, Subtract, Multiply, Divide, Modulo, BitAnd, BitXor, BitOr, XmlModify };
struct SqlServerScalarAssignment {
  SqlServerScalarName variable;
  SqlServerScalarOperator operation = SqlServerScalarOperator::Assign;
};
struct Projection {
  ExprId expression = 0;
  std::optional<NamePart> alias;
  std::vector<QualifiedName> excludedColumns = {};
  SourceRange exclusionKeyword = {};
  std::vector<WildcardReplacement<NamePart>> replacements = {};
  SourceRange replacementKeyword = {};
  std::vector<WildcardRename<QualifiedName, NamePart>> renames = {};
  SourceRange renameKeyword = {};
  std::shared_ptr<const SqlServerScalarAssignment> sqlServerAssignment = {};
  std::vector<NamePart> trinoWildcardAliases;
};
enum class JoinKind { First, Cross, Inner, Left, Right, Full };
enum class SetKind { Union, Intersect, Except };
enum class TableQuerySyntax { None, Table, Only, IncludeDescendants };
using RelationId = std::uint32_t;
struct SetOperation {
  SetKind kind = SetKind::Union;
  QueryId left = 0, right = 0;
  bool all = false;
  SourceRange origin;
  bool recursive = false; // Bound seed/step union; syntax records WITH RECURSIVE separately.
  // These clauses occur after the compound query's order, limit and optional
  // INTO, but bind against the final operand's relations. Count the suffix of
  // that operand's rowLocks owned by this set expression.
  std::size_t mySqlTrailingRowLocks = 0;
  bool mySqlSharedCtes = false;
};
struct MySqlQueryGroup {
  SourceRange origin;
  std::size_t trailingRowLocks = 0;
  bool layeredTail = true;
};
template<class Query> QueryId mySqlRowLockInput(const Query &query) {
  if (query.setOperation) return query.setOperation->right;
  if (query.mySqlQueryGroup && query.tables.size() == 1) return query.tables.front().query;
  return 0;
}
template<class Query> std::size_t mySqlRowLockSuffixCount(const Query &query) {
  if (query.setOperation) return query.setOperation->mySqlTrailingRowLocks;
  return query.mySqlQueryGroup ? query.mySqlQueryGroup->trailingRowLocks : 0;
}
enum class TableInheritance { Default, Only, IncludeDescendants };
template<class Name, class Qualified> struct BasicJsonTable;
using JsonTableSyntax = BasicJsonTable<NamePart, QualifiedName>;
using ModelJsonTable = BasicJsonTable<std::string, std::vector<std::string>>;
template<class Name, class Qualified> struct BasicPostgresJsonTable;
using PostgresJsonTableSyntax = BasicPostgresJsonTable<NamePart, QualifiedName>;
using ModelPostgresJsonTable = BasicPostgresJsonTable<std::string, std::vector<std::string>>;
template<class Name> struct BasicPivotBucket {
  // SQL Server names output columns. Oracle and Calcite bind static values.
  std::optional<Name> name;
  std::vector<ExprId> values;
  SourceRange origin;
};
template<class Name, class QName> struct BasicPivot {
  std::string aggregate;
  QName argument, axes;
  std::optional<Name> aggregateAlias, relationAlias, inputAlias;
  std::vector<BasicPivotBucket<Name>> buckets;
  SourceRange origin, argumentOrigin, axisOrigin;
};
using PivotSyntax = BasicPivot<NamePart, QualifiedName>;
struct ModelPivot : BasicPivot<std::string, std::vector<std::string>> {
  std::optional<std::size_t> argumentOrdinal;
  std::vector<std::size_t> axisOrdinals, groupingOrdinals;
};
template<class Name> struct BasicUnpivot {
  struct Input {
    std::vector<Name> columns;
    std::vector<ExprId> labels;
    SourceRange origin;
  };
  std::vector<Name> measures, descriptors;
  std::optional<Name> inputAlias, relationAlias;
  std::vector<Input> inputs;
  std::optional<bool> includeNulls;
  SourceRange origin;
};
using UnpivotSyntax=BasicUnpivot<NamePart>;
struct ModelUnpivot : BasicUnpivot<std::string> {
  std::vector<std::size_t> retainedOrdinals;
  std::vector<std::vector<std::size_t>> inputOrdinals;
};
std::string unpivotDefaultLabel(const std::vector<std::string> &columns);
enum class TableSamplingMethod { Bernoulli, System };
struct TableSampling {
  static constexpr std::uint32_t full=100000;
  std::uint32_t milliPercent=0;
  std::optional<std::int64_t> repeatable;
  TableSamplingMethod method = TableSamplingMethod::Bernoulli;
};
constexpr const char *tableSamplingMethodName(TableSamplingMethod method) {
  return method == TableSamplingMethod::System ? "system" : "bernoulli";
}
struct ClickHouseSampleRatio {
  std::string numerator, denominator;
  SourceRange origin;
};
struct ClickHouseSampling {
  ClickHouseSampleRatio size;
  std::optional<ClickHouseSampleRatio> offset;
};
std::string tableSamplePercent(std::uint32_t milliPercent);
template<class Name>
struct BasicRowMatch {
  std::optional<Name> partition;
  Name order, measure, variable, testColumn;
  std::string comparison, nullOrdering;
  std::int64_t threshold=0;
  bool descending=false;
  SourceRange origin;
};
using RowMatchSyntax=BasicRowMatch<NamePart>;
using ModelRowMatch=BasicRowMatch<std::string>;
enum class PostgresRowFunction { None, Unnest, GenerateSeries };
enum class SqlServerRowFunction { UserDefined, OpenJson, StringSplit, GenerateSeries, ContainsTable, FreeTextTable, XmlNodes };
std::string_view sqlServerRowFunctionName(SqlServerRowFunction);
constexpr bool sqlServerRankedFullText(SqlServerRowFunction kind) {
  return kind == SqlServerRowFunction::ContainsTable || kind == SqlServerRowFunction::FreeTextTable;
}
struct SqlServerTableFunctionSyntax;
struct PostgresTableFunctionSyntax;
enum class IndexHintKind { IndexedBy, NotIndexed, Use, Force, Ignore };
enum class IndexHintScope { Default, Join, OrderBy, GroupBy };
template<class Name>
struct BasicIndexHint {
  IndexHintKind kind;
  IndexHintScope scope = IndexHintScope::Default;
  std::vector<Name> indexes;
  SourceRange origin;
};
enum class SqlServerTableHintKind {
  NoExpand, Index, ForceSeek, ForceScan, HoldLock, NoLock, NoWait, PageLock,
  ReadCommitted, ReadCommittedLock, ReadPast, ReadUncommitted, RepeatableRead,
  RowLock, Serializable, Snapshot, SpatialWindowMaxCells, TableLock, TableLockX,
  UpdateLock, ExclusiveLock, KeepIdentity, KeepDefaults, IgnoreConstraints, IgnoreTriggers
};
std::string_view sqlServerTableHintName(SqlServerTableHintKind);
template<class Name>
struct BasicSqlServerTableHint {
  SqlServerTableHintKind kind;
  std::vector<std::variant<Name, std::uint32_t>> indexes;
  std::vector<Name> seekColumns;
  std::optional<std::uint32_t> spatialCells;
  SourceRange origin;
};
enum class H2RowFunctionKind { SystemRange, GenerateSeries, Unnest, Table, TableDistinct };
const char *h2RowFunctionName(H2RowFunctionKind);
constexpr bool h2TypedTable(H2RowFunctionKind kind) {
  return kind == H2RowFunctionKind::Table || kind == H2RowFunctionKind::TableDistinct;
}
template<class Name, class Qualified> struct BasicH2TableColumn {
  Name name;
  std::shared_ptr<const BasicTypeSpec<Qualified>> type;
  SourceRange origin;
};
template<class Name, class Qualified> struct BasicH2RowFunction {
  H2RowFunctionKind kind = H2RowFunctionKind::SystemRange;
  std::vector<ExprId> arguments;
  // Typed table sources have one declaration per input argument.
  std::vector<BasicH2TableColumn<Name, Qualified>> columns;
  bool withOrdinality = false;
  std::optional<std::string> rangeSchema = {};
  SourceRange origin;
};
using H2RowFunctionSyntax = BasicH2RowFunction<NamePart, QualifiedName>;
using ModelH2RowFunction = BasicH2RowFunction<std::string, std::vector<std::string>>;
enum class OracleFlashbackUnit { Scn, Timestamp };
struct OracleFlashbackPoint {
  OracleFlashbackUnit unit = OracleFlashbackUnit::Scn;
  ExprId value = 0;
  SourceRange origin;
};
struct OracleVersionRange {
  OracleFlashbackUnit unit = OracleFlashbackUnit::Scn;
  ExprId lower = 0; // Omitted expression represents MINVALUE.
  ExprId upper = 0; // Omitted expression represents MAXVALUE.
  SourceRange origin;
};
enum class NetezzaTimeMode { AsOf, Before, Between, FromTo };
struct NetezzaTimeTravel {
  NetezzaTimeMode mode = NetezzaTimeMode::AsOf;
  ExprId lower = 0, upper = 0;
  bool retentionStart = false;
  SourceRange origin;
};
enum class SnowflakeSnapshotKind { Timestamp, Offset, Statement, VersionTag, VersionReference, Version };
struct SnowflakeTimeTravel {
  SnowflakeSnapshotKind kind = SnowflakeSnapshotKind::Timestamp;
  ExprId value = 0;
  bool before = false;
  SourceRange origin;
};
template<class Qualified> struct BasicSnowflakeClone {
  Qualified source;
  std::optional<SnowflakeTimeTravel> snapshot;
  bool ignoreRetention = false;
  bool ignoreHybridTables = false;
  bool includeInternalStages = false;
  bool copyGrants = false;
  bool copyTags = false;
  bool copyComments = false;
  SourceRange origin;
};

struct TiDbSnapshot {
  ExprId timestamp = 0;
  SourceRange origin;
};
struct OracleFlashback {
  std::optional<OracleFlashbackPoint> asOf;
  std::optional<OracleVersionRange> versions;
  SourceRange origin;
};
enum class SqliteJsonWalkKind { Each, Tree, BinaryEach, BinaryTree };
struct SqliteJsonWalk {
  SqliteJsonWalkKind kind = SqliteJsonWalkKind::Each;
  std::vector<ExprId> arguments;
  bool explicitCall = true;
  SourceRange origin;
};
struct OracleDatabaseLinkReference {
  std::string name;
  SourceRange origin;
};
struct OracleRowSource {
  enum class Form { Function, Collection };
  Form form = Form::Function;
  ExprId value = 0;
  SourceRange origin;
};
struct TrinoUnnest {
  std::vector<ExprId> arguments;
  bool withOrdinality = false;
  SourceRange origin;
};
template<class Name> struct BasicGoogleSqlUnnest {
  ExprId expression = 0;
  bool withOffset = false, implicit = false;
  std::optional<Name> offsetAlias;
  SourceRange origin;
};
enum class SparkGeneratorKind { Custom, Explode, PosExplode, Inline, JsonTuple, Stack, ParseUrlTuple, Range };
enum class SparkGeneratorSite { LateralView, TableReference };
template<class Qualified> struct BasicSparkGenerator {
  Qualified function;
  SparkGeneratorKind kind = SparkGeneratorKind::Custom;
  SparkGeneratorSite site = SparkGeneratorSite::LateralView;
  std::vector<ExprId> arguments;
  bool outer = false, outerFunction = false;
  SourceRange origin;
};
struct FirebirdProcedureSource {
  std::vector<ExprId> arguments;
  SourceRange origin;
};
struct DoltTableRevision {
  ExprId expression = 0;
  SourceRange origin;
  bool ignoredOnCte = false;
  bool explicitSystemTime = false;
};
template <class Name> struct BasicIoTDbPath {
  std::vector<Name> parts;
  std::vector<std::size_t> wildcards; // Part indices, excluding quoted wildcard-shaped names.
};
enum class IoTDbTreeCommandKind { ShowDatabases, ShowDevices, ShowTimeseries, DeleteDatabases, DeleteTimeseries, DeleteData };
template <class Name> struct BasicIoTDbTreeCommand {
  IoTDbTreeCommandKind kind = IoTDbTreeCommandKind::ShowTimeseries;
  std::vector<BasicIoTDbPath<Name>> paths;
  bool withDatabase = false;
};
enum class IoTDbTreeAlignment { Default, Time, Device };
struct IoTDbTreeRead {
  bool last = false;
  IoTDbTreeAlignment alignment = IoTDbTreeAlignment::Default;
  std::optional<std::uint64_t> seriesLimit, seriesOffset;
};
enum class CouchbaseSourceKind { Keyspace, Expression, Unnest };
enum class CouchbaseIndexEngine : std::uint8_t { ImplicitGsi, Gsi, Fts };
template<class Name>
struct BasicCouchbaseIndexHint {
  std::optional<Name> name;
  CouchbaseIndexEngine engine;
  SourceRange origin;
};
template<class Name> struct BasicCouchbaseSource {
  CouchbaseSourceKind kind = CouchbaseSourceKind::Keyspace;
  std::optional<Name> nameSpace;
  ExprId expression = 0, keys = 0;
  bool flatten = false, primaryKeysKeyword = false;
  std::optional<std::vector<BasicCouchbaseIndexHint<Name>>> indexes;
  SourceRange origin;
};

enum class RedshiftSuperSourceKind { Unnest, ArrayPath, ObjectUnpivot };
template<class Name> struct BasicRedshiftSuperSource {
  RedshiftSuperSourceKind kind = RedshiftSuperSourceKind::Unnest;
  ExprId input = 0;
  std::optional<Name> valueName, keyName;
  bool withOffset = false;
  SourceRange origin;
};
struct ModelRedshiftSuperSource {
  BasicRedshiftSuperSource<std::string> syntax;
  std::vector<std::size_t> argumentTables;
};

enum class SnowflakeFlattenMode { Object, Array, Both };
struct SnowflakeFlattenSyntax {
  ExprId input = 0;
  ExprId path = 0;
  std::optional<bool> outer;
  std::optional<bool> recursive;
  std::optional<SnowflakeFlattenMode> mode;
  SourceRange origin;
};
struct ModelSnowflakeFlatten {
  SnowflakeFlattenSyntax syntax;
  std::vector<std::size_t> argumentTables;
};

enum class SpannerReadArgument { StartTimestamp, EndTimestamp, PartitionToken, HeartbeatMilliseconds, ReadOptions };
std::string_view spannerReadArgumentName(SpannerReadArgument);
struct SpannerChangeRead {
  struct Argument {
    SpannerReadArgument slot;
    ExprId expression;
    SourceRange origin;
    std::string association;
  };
  std::string stream;
  std::vector<Argument> arguments;
  SourceRange origin;
  bool streamKnown = false;
};
enum class HsqlDbHistoricalReadMode { AsOf, FromTo, Between };
struct HsqlDbHistoricalRead {
  HsqlDbHistoricalReadMode mode = HsqlDbHistoricalReadMode::AsOf;
  ExprId lower = 0, upper = 0;
  SourceRange origin;
};

struct DrillFileRead {
  enum class SchemaKind { None, Inline, Path };
  struct Option {
    std::string name, value;
    TokenKind kind = TokenKind::String;
    SourceRange origin, valueOrigin;
  };
  struct Field {
    std::string name;
    std::shared_ptr<const BasicTypeSpec<std::vector<std::string>>> type;
    bool notNull = false;
    std::optional<std::string> format, defaultValue;
    std::vector<Option> properties;
    SourceRange origin;
  };
  std::vector<Option> options, schemaProperties;
  SchemaKind schemaKind = SchemaKind::None;
  std::vector<Field> fields;
  bool strict = false;
  SourceRange origin;
};

template <class Name> struct BasicYdbIndexView {
  std::optional<Name> index; // An absent name selects the primary key.
  SourceRange origin, nameOrigin;
};

template<class Name> struct BasicQuestDbTimestampOverride {
  Name column;
  SourceRange origin, columnOrigin;
};

struct TableSource {
  QualifiedName name;
  bool xuguSubpartition = false;
  std::vector<std::size_t> iotDbWildcards;
  bool sqlServerTableVariable = false;
  std::optional<NamePart> alias;
  JoinKind join = JoinKind::First;
  ExprId condition = 0;
  SourceRange range;
  QueryId query = 0;
  RelationId lateralLeft = 0;
  RelationId lateralOuter = 0; // Earlier PostgreSQL FROM list items.
  TableInheritance inheritance = TableInheritance::Default;
  std::optional<TableSampling> sampling = {};
  std::optional<OracleFlashback> oracleFlashback = {};
  std::optional<SqliteJsonWalk> sqliteJsonWalk = {};
  std::optional<TiDbSnapshot> tiDbSnapshot;
  std::optional<NetezzaTimeTravel> netezzaTimeTravel;
  std::shared_ptr<const HsqlDbHistoricalRead> hsqlDbHistory;
  std::optional<SnowflakeTimeTravel> snowflakeTimeTravel;
  std::optional<DoltTableRevision> doltRevision;
  bool finalRead = false;
  std::optional<ClickHouseSampling> clickHouseSampling = {};
  std::shared_ptr<const JsonTableSyntax> jsonTable;
  std::shared_ptr<const PostgresJsonTableSyntax> postgresJsonTable = {};
  std::vector<NamePart> columnAliases = {};
  std::shared_ptr<const PivotSyntax> pivot;
  std::shared_ptr<const UnpivotSyntax> unpivot;
  std::optional<RowMatchSyntax> rowMatch = {};
  PostgresRowFunction postgresFunction=PostgresRowFunction::None;
  std::optional<NamePart> ordinalityColumn = {};
  bool inferredFunctionAlias = false;
  std::size_t functionColumnAliases = 0;
  std::shared_ptr<const SqlServerTableFunctionSyntax> sqlServerFunction;
  std::shared_ptr<const PostgresTableFunctionSyntax> postgresTableFunction;
  std::shared_ptr<const SpannerChangeRead> spannerChangeRead;
  bool sourceLateralKeyword = false;
  std::optional<H2RowFunctionSyntax> h2RowFunction = {};
  std::shared_ptr<const SnowflakeFlattenSyntax> snowflakeFlatten;
  std::shared_ptr<const BasicRedshiftSuperSource<NamePart>> redshiftSuperSource;
  std::vector<NamePart> partitionSelection;
  SourceRange partitionSelectionRange;
  std::vector<BasicIndexHint<NamePart>> indexHints;
  std::vector<BasicSqlServerTableHint<NamePart>> sqlServerHints;
  std::optional<OracleDatabaseLinkReference> oracleDatabaseLink = {};
  std::optional<OracleRowSource> oracleRowSource = {};
  std::optional<TrinoUnnest> trinoUnnest = {};
  std::shared_ptr<const BasicGoogleSqlUnnest<NamePart>> googleSqlUnnest = {};
  std::shared_ptr<const BasicSparkGenerator<QualifiedName>> sparkGenerator = {};
  std::optional<BasicCouchbaseSource<NamePart>> couchbaseSource;
  std::optional<FirebirdProcedureSource> firebirdProcedure = {};
  ExprId derbyTableFunction = 0;
  std::shared_ptr<const DrillFileRead> drillFileRead;
  std::shared_ptr<const BasicInformixRelationLocation<NamePart>> informixLocation;
  std::optional<BasicYdbIndexView<NamePart>> ydbIndexView;
  std::optional<BasicQuestDbTimestampOverride<NamePart>> questDbTimestampOverride;
};
struct ClickHouseOrderFill {
  ExprId from = 0, to = 0, step = 0, staleness = 0;
  SourceRange origin, fillKeyword, fromKeyword, toKeyword, stepKeyword, stalenessKeyword;
};
struct ClickHouseInterpolationItem {
  ExprId target = 0, expression = 0;
  SourceRange origin;
};
struct ClickHouseInterpolation {
  bool explicitList = false;
  std::vector<ClickHouseInterpolationItem> items;
  SourceRange origin;
};
struct OrderItem {
  ExprId expression = 0;
  bool descending = false;
  std::string nulls;
  bool explicitAscending = false;
  std::shared_ptr<const ClickHouseOrderFill> clickHouseFill = {};
};
struct SparkPartitioning {
  std::vector<ExprId> keys;
  std::vector<OrderItem> localOrder;
  bool cluster = false;
  SourceRange origin;
};
struct GroupedRowLimit {
  ExprId count = 0, offset = 0;
  std::vector<ExprId> keys;
  bool all = false;
  std::vector<OrderItem> order;
  SourceRange origin;
};
enum class CouchbaseProjectionMode { Raw, Value, Element };
struct CouchbaseInsert {
  ExprId key = 0, value = 0, options = 0;
  bool upsert = false, primaryKeyword = false, valuesRolesWritten = false, valuesOptionsWritten = false;
  SourceRange origin;
};
enum class CouchbaseUpdateKind : std::uint8_t { Set, Unset, SetExpiration };
struct CouchbaseUpdateIterator {
  std::size_t item;
  std::optional<std::size_t> position;
  ExprId input;
  bool within, startsGroup;
  SourceRange origin;
};
struct CouchbaseUpdateTerm {
  CouchbaseUpdateKind kind;
  ExprId target, value = 0;
  SourceRange origin;
  std::vector<CouchbaseUpdateIterator> iterators;
  ExprId when = 0;
};
enum class CouchbaseBindingKind : std::uint8_t { Let, GroupKey, GroupRows, Letting, IterationItem, IterationPosition };
template<class Name>
struct BasicCouchbaseBinding {
  CouchbaseBindingKind kind;
  Name name;
  ExprId value = 0;
  SourceRange origin;
};
enum class LimitSyntax { None, LimitOffset, CommaLimit, Fetch, Top, FirebirdFirstSkip, FirebirdRows, InformixProjection, HsqlPrefix, SqlAnywhereFirst, SqlAnywhereTop, TimesTenFirst, TimesTenRows, SapAseRows };
struct TdengineDuration {
  std::uint64_t amount;
  char unit;
  SourceRange origin;
};
struct TdengineWindow {
  std::optional<TdengineDuration> interval, offset, sliding;
  std::vector<ExprId> keys, fillValues;
  std::string fillMode;
  SourceRange origin;
};
struct QuestDbLatest {
  ExprId timestamp = 0;
  std::vector<ExprId> keys;
  SourceRange origin;
};
enum class QuestDbFillKind { None, Null, Previous, Linear, Value };
enum class QuestDbSampleAlignment { Calendar, FirstObservation };
struct QuestDbFill {
  QuestDbFillKind kind;
  ExprId value;
  SourceRange origin;
};
struct QuestDbSample {
  std::uint64_t amount = 1;
  char unit = 0;
  std::optional<QuestDbSampleAlignment> alignment;
  std::vector<QuestDbFill> fill;
  SourceRange origin;
};
struct RowNumberRange {
  ExprId first = 0, last = 0;
  SourceRange origin;
};
enum class RowLimitUnit { Rows, Percent };
struct RowLimit {
  ExprId count = 0, offset = 0;
  LimitSyntax syntax = LimitSyntax::None;
  bool withTies = false;
  RowLimitUnit unit = RowLimitUnit::Rows;
  std::optional<RowNumberRange> rowNumberRange;
};
enum class RowLockStrength { Update, Share, NoKeyUpdate, KeyShare };
std::string_view rowLockStrengthName(RowLockStrength);
enum class RowLockWait { Wait, NoWait, SkipLocked, Forever };
std::string_view rowLockWaitName(RowLockWait);
enum class RowLockWaitUnit { Seconds, Milliseconds, Microseconds };
std::string_view rowLockWaitUnitName(RowLockWaitUnit);
struct RowLockDuration {
  std::string interval;
  RowLockWaitUnit unit;
};
template<class Name> struct BasicRowLock {
  RowLockStrength strength = RowLockStrength::Update;
  RowLockWait wait = RowLockWait::Wait;
  std::vector<Name> targets;
  bool legacyShare = false;
  SourceRange origin;
  std::optional<std::string> waitSeconds = {}; // Native numeric spelling, including fractional waits.
  std::optional<RowLockDuration> explicitWait = {};
  bool checkAtCommit = false;
};
using RowLockSyntax = BasicRowLock<QualifiedName>;
using ModelRowLock = BasicRowLock<std::vector<std::string>>;
enum class Db2Isolation { UncommittedRead, CursorStability, ReadStability, RepeatableRead };
enum class Db2KeepLocks { Share, Update, Exclusive };
enum class DerbyCursorMode { ReadOnly, FetchOnly, Update };
template<class Name> struct BasicDerbyCursorClause {
  std::optional<DerbyCursorMode> mode;
  std::optional<Db2Isolation> isolation;
  std::vector<Name> columns;
  SourceRange origin;
};
struct Db2IsolationSetting {
  std::optional<Db2Isolation> level;
  SourceRange origin;
};
struct Db2BusinessPortion {
  ExprId from = 0, to = 0;
  SourceRange origin;
};
template<class Name> struct BasicDb2BusinessPeriod {
  Name start, end;
  SourceRange origin;
};
struct Db2LockTimeoutSetting {
  std::optional<int> seconds; // -1 waits indefinitely, 0 returns immediately.
  std::string hostVariable; // An empty value with no seconds uses the database default.
  SourceRange origin;
};

enum class FirebirdDecFloatRounding { Ceiling, Up, HalfUp, HalfEven, HalfDown, Down, Floor, Reround };
struct FirebirdDecFloatTraps {
  std::uint8_t mask = 0;
};
struct FirebirdSessionReset {};
struct FirebirdTimeZoneSetting {
  std::optional<std::string> zone; // LOCAL restores the attachment's original zone.
  SourceRange origin;
  std::shared_ptr<const FirebirdLiteralCharset> charset;
  bool binary = false;
};
struct FirebirdSessionSyntax {
  std::variant<FirebirdSessionReset, FirebirdDecFloatRounding, FirebirdDecFloatTraps, FirebirdTimeZoneSetting> action;
  SourceRange origin;
};
struct FirebirdDecFloatContext {
  std::optional<FirebirdDecFloatRounding> rounding;
  std::optional<FirebirdDecFloatTraps> traps;
};

struct SapAseIsolation {
  std::uint8_t level = 0;
  bool numeric = false;
  SourceRange origin;
};
enum class SapAseLockScheme { AllPages, DataPages, DataRows };
struct SapAseTableLock {
  SapAseLockScheme scheme;
  SourceRange origin;
};
enum class SapAseDmlLogging { Full, Minimal };
template<class Name> struct BasicSapAseSelectInto {
  std::optional<Name> segment;
  std::optional<SapAseDmlLogging> logging;
  SourceRange origin;
};

struct Db2ReadOptions {
  SourceRange origin;
  std::optional<Db2Isolation> isolation;
  std::optional<Db2KeepLocks> keepLocks;
  std::optional<std::uint32_t> optimizeForRows;
  bool readOnly = false;
};
std::string_view db2IsolationName(Db2Isolation);
std::string_view db2KeepLocksName(Db2KeepLocks);

enum class SqlServerOutputMode { Browse, JsonAuto, JsonPath, XmlRaw, XmlAuto, XmlExplicit, XmlPath };
enum class XmlElementPolicy { None, Default, Absent, XsiNil };
constexpr bool isSqlServerJsonOutput(SqlServerOutputMode mode) {
  return mode == SqlServerOutputMode::JsonAuto || mode == SqlServerOutputMode::JsonPath;
}
std::string_view sqlServerOutputName(SqlServerOutputMode);
enum class ExasolPreferenceKind { Predicate, High, Low, Group, Inverse, Plus, PriorTo };
enum class TeradataSampleAmountKind { Count, Fraction };
struct TeradataSample {
  struct Amount {
    std::string spelling;
    SourceRange origin;
  };
  struct Group {
    ExprId predicate = 0; // Zero identifies an unconditional sample or the ELSE stratum.
    TeradataSampleAmountKind kind = TeradataSampleAmountKind::Count;
    std::vector<Amount> amounts;
    SourceRange origin;
  };
  bool withReplacement = false, randomizedAllocation = false, stratified = false;
  std::vector<Group> groups;
  SourceRange origin;
};

struct ExasolSkyline {
  struct Term {
    ExasolPreferenceKind kind;
    ExprId expression = 0;
    // One-based indices into terms. Children precede the parent.
    std::size_t left = 0, right = 0;
    SourceRange origin;
  };
  std::vector<Term> terms;
  std::vector<ExprId> partitionBy;
  std::size_t root = 0;
  SourceRange origin;
};
struct OracleHierarchy {
  ExprId startWith = 0, connectBy = 0;
  bool noCycle = false;
  SourceRange startWithRange, connectByRange, orderSiblingsRange;
};
struct SqlServerOutput {
  SqlServerOutputMode mode = SqlServerOutputMode::Browse;
  ExprId rowName = 0, rootName = 0, schemaNamespace = 0;
  bool root = false, includeNullValues = false, withoutArrayWrapper = false;
  bool typedXml = false, binaryBase64 = false, xmlData = false, xmlSchema = false;
  XmlElementPolicy elements = XmlElementPolicy::None;
  SourceRange origin;
};
enum class SelectIntoMode { FirstRowOrNull, ExactlyOne, SingleRowOrUnchanged };
struct SelectIntoAssignment {
  SourceRange origin;
  std::vector<std::uint32_t> targets;
  SelectIntoMode mode = SelectIntoMode::FirstRowOrNull;
  bool recordTarget = false;
  struct Field {
    std::size_t target;
    std::vector<std::string> path;
    SourceRange origin;
  };
  std::vector<Field> fields = {};
  bool mariaDbRecordFieldWidth = false; // MariaDB 13.0 checks the parent row width for a sole field destination.
};
enum class CteMaterialization { Default, Materialized, NotMaterialized };
enum class CteSearchOrder { DepthFirst, BreadthFirst };
template<class Name>
struct BasicCteSearch {
  CteSearchOrder order;
  std::vector<Name> keys;
  Name sequenceColumn;
  SourceRange origin;
};
template<class Name>
struct BasicCteCycle {
  std::vector<Name> keys;
  Name markColumn, pathColumn;
  ExprId markValue = 0, defaultValue = 0;
  SourceRange origin;
};
struct CommonTableExpression {
  NamePart name;
  std::vector<NamePart> columns;
  QueryId query = 0;
  SourceRange range;
  CteMaterialization materialization = CteMaterialization::Default;
  std::optional<BasicCteSearch<NamePart>> search;
  std::optional<BasicCteCycle<NamePart>> cycle;
};
enum class VitessDestination : std::uint8_t { Default, Shard, KeyspaceId, KeyRange };
enum class VitessTablet : std::uint8_t { Default, Unknown, Primary, Replica, RdOnly, Spare, Experimental, Backup, Restore, Drained };
struct VitessRoutingTarget {
  std::string written, keyspace;
  VitessDestination destination = VitessDestination::Default;
  std::string shard, keyspaceId, low, high;
  VitessTablet tablet = VitessTablet::Default;
  std::optional<std::string> tabletCell;
  std::uint32_t tabletUid = 0;
  SourceRange origin;
};
enum class VitessVSchemaAction : std::uint8_t {
  CreateVindex, DropVindex, AddTable, DropTable, AddSequence, DropSequence,
  AttachVindex, DetachVindex, AddAutoIncrement, DropAutoIncrement
};
enum class VitessVindexValueKind : std::uint8_t { Identifier, String, Integer };
template<class Name, class Qualified> struct BasicVitessVindexParameter {
  Name name;
  VitessVindexValueKind kind = VitessVindexValueKind::Identifier;
  Qualified identifier;
  std::string literal;
  SourceRange origin;
};
template<class Name, class Qualified> struct BasicVitessVSchema {
  VitessVSchemaAction action = VitessVSchemaAction::AddTable;
  Qualified object, sequence;
  std::optional<Name> indexName, indexType;
  std::vector<std::pair<Name, SourceRange>> columns;
  std::vector<BasicVitessVindexParameter<Name, Qualified>> parameters;
  SourceRange origin;
};
using VitessVSchemaSyntax = BasicVitessVSchema<NamePart, QualifiedName>;
using ModelVitessVSchema = BasicVitessVSchema<std::string, std::vector<std::string>>;
enum class VitessShowKind : std::uint8_t {
  Keyspaces, Shards, Tablets, Target, ReplicationStatus, MetadataVariables,
  VSchemaTables, VSchemaKeyspaces, VSchemaVindexes, Migrations, MigrationLogs,
  ThrottledApps, ThrottlerStatus, GlobalGtid, GlobalVGtid
};
template<class Qualified> struct BasicVitessShow {
  VitessShowKind kind = VitessShowKind::Keyspaces;
  Qualified table;
  std::shared_ptr<const VitessRoutingTarget> route;
  std::optional<std::string> migrationId;
  ExprId pattern = 0, filter = 0;
  bool filterIgnored = false;
  SourceRange origin;
};
using VitessShowSyntax = BasicVitessShow<QualifiedName>;
using ModelVitessShow = BasicVitessShow<std::vector<std::string>>;
enum class VitessExplainMode : std::uint8_t { Plan, Queries, All, Trace, Keys };
struct VitessExplain {
  VitessExplainMode mode = VitessExplainMode::Plan;
  std::optional<SourceRange> executeDmlDirective;
  bool allowDml = false;
  bool executes() const {
    return mode == VitessExplainMode::Queries || mode == VitessExplainMode::All || mode == VitessExplainMode::Trace;
  }
  SourceRange origin;
};
enum class VitessSequenceCache : std::uint8_t { Default, Cache, NoCache };
struct VitessSequenceRead {
  ExprId count = 0;
  VitessSequenceCache cache = VitessSequenceCache::Default;
  bool implicitCount = false, forSpelling = false;
  SourceRange origin;
};
enum class StatementKind {
  Select,
  Insert,
  Update,
  Delete,
  Create,
  Alter,
  Drop,
  Truncate,
  Rename,
  Comment,
  Call,
  Merge,
  Inspect,
  Transaction,
  Prepared,
  Role,
  Pragma,
  Vacuum,
  Trigger,
  TriggerSet,
  Package,
  Copy,
  SqliteMaintenance,
  LockTable,
  RowPolicy,
  Explain,
  Cursor,
  MultiInsert,
  DeclareTableVariable,
  UnlockTables,
  MySqlHandler,
  SqlServerUpdateStatistics,
  PostgresStatistics,
  SqlServerCreateStatistics,
  SqlServerDropStatistics,
  TiDbRecovery,
  OracleSession,
  TiDbIndexAdvisor,
  Db2SetSchema,
  Db2SetIsolation,
  Db2SetPath,
  Db2SetLockTimeout,
  FirebirdSession,
  PostgresSearchPath,
  MySqlSetVariables,
  MySqlSignal,
  RefreshMaterializedView,
  PostgresExtension,
  PostgresRuntimeSetting,
  Grant,
  Revoke,
  PostgresRepack,
  PostgresWalWait,
  Deny,
  SqlServerSet,
  PostgresListen,
  PostgresNotify,
  PostgresUnlisten,
  MySqlLoadData,
  SqlServerDeclareScalar,
  SqlServerAssignScalar,
  PostgresRole,
  OracleSynonym, MySqlAccount, MySqlReplication, OracleStorage, PostgresReindex, PostgresPublication, PostgresSubscription,
  OracleDatabaseLink, PostgresForeignData, PostgresEventTrigger, TrinoSession, DamengIdentityInsert,
  MySqlDo,
  UseSchema,
  YdbDeclare,
  DrillCommand, PinotSetOption, SqlAnywhereSetOption, SqlAnywhereVariable, NetezzaMaintenance, AthenaUnload, AthenaRepairTable, H2SetMode, MySqlNdbStorage,
  SpannerChangeStream, InformixDatabaseSession
};

enum class SqlServerSetOption {
  AnsiDefaults, AnsiNullDfltOff, AnsiNullDfltOn, AnsiNulls, AnsiPadding, AnsiWarnings,
  ArithAbort, ArithIgnore, ConcatNullYieldsNull, CursorCloseOnCommit, FmtOnly, ForcePlan,
  ImplicitTransactions, NoCount, NumericRoundAbort, QuotedIdentifier, RemoteProcTransactions,
  XactAbort, StatisticsIo, StatisticsProfile, StatisticsTime, StatisticsXml,
  BabelfishShowplanAll, BabelfishStatisticsProfile
};
struct SqlServerSet {
  std::vector<SqlServerSetOption> options;
  bool enabled = false;
};

enum class PgWalWaitMode { StandbyReplay, StandbyWrite, StandbyFlush, PrimaryFlush };
std::string_view pgWalWaitModeName(PgWalWaitMode);
struct PgWalWait {
  std::uint64_t lsn = 0;
  SourceRange lsnOrigin;
  std::optional<PgWalWaitMode> mode;
  std::optional<int> timeoutMilliseconds;
  std::optional<bool> noThrow;
};
enum class PgRepackOption { Verbose, Analyze, Concurrently };
std::string_view pgRepackOptionName(PgRepackOption);
struct PgRepackSettings {
  std::optional<bool> verbose, analyze, concurrently;
};
template<class Name, class Qualified> struct BasicPgRepack {
  PgRepackSettings settings;
  Qualified table;
  SourceRange tableOrigin;
  std::vector<Name> columns;
  std::vector<SourceRange> columnOrigins;
  bool usingIndex = false;
  std::optional<Name> index;
  SourceRange indexOrigin;
  bool partitionedTarget = false;
};
using PgRepackSyntax = BasicPgRepack<NamePart, QualifiedName>;
using ModelPgRepack = BasicPgRepack<std::string, std::vector<std::string>>;

enum class PgReindexTarget { Index, Table, Schema, Database, System };
std::string_view pgReindexTargetName(PgReindexTarget);
template<class Name, class Qualified> struct BasicPgReindex {
  PgReindexTarget target = PgReindexTarget::Index;
  Qualified name;
  SourceRange targetOrigin, nameOrigin;
  std::optional<bool> verbose, concurrently;
  std::optional<Name> tablespace;
  bool concurrentlyKeyword = false;
  bool partitionedTarget = false;
  bool usesConcurrentRebuild() const { return concurrentlyKeyword || concurrently.value_or(false); }
};
using PgReindexSyntax = BasicPgReindex<NamePart, QualifiedName>;
using ModelPgReindex = BasicPgReindex<std::string, std::vector<std::string>>;

enum class SqlServerSecurable {
  Implicit, Object, Schema, Database, Type, User, Role, ApplicationRole, Login, ServerRole, Assembly, Endpoint,
  Certificate, AsymmetricKey, SymmetricKey, FullTextCatalog, FullTextStoplist, SearchPropertyList,
  DatabaseScopedCredential, XmlSchemaCollection, MessageType, Contract, Service, RemoteServiceBinding, Route
};
enum class SqlServerPrincipalKind { Named, Public, Null };
template<class Name, class Qualified> struct BasicSqlServerPermissionChange {
  struct Permission {
    std::string name;
    std::vector<Name> columns;
    std::vector<SourceRange> columnOrigins;
    SourceRange origin;
    bool privilegesSpelling = false;
  };
  struct Principal {
    SqlServerPrincipalKind kind = SqlServerPrincipalKind::Named;
    std::optional<Name> name;
    SourceRange origin;
  };
  std::vector<Permission> permissions;
  SqlServerSecurable securable = SqlServerSecurable::Implicit;
  bool explicitSecurable = false;
  Qualified target;
  SourceRange targetOrigin;
  std::vector<Name> targetColumns;
  std::vector<SourceRange> targetColumnOrigins;
  std::vector<Principal> principals;
  std::optional<Name> asPrincipal;
  bool grantOption = false, grantOptionFor = false, cascade = false, revokeTo = false;
};
using SqlServerPermissionSyntax = BasicSqlServerPermissionChange<NamePart, QualifiedName>;
using ModelSqlServerPermission = BasicSqlServerPermissionChange<std::string, std::vector<std::string>>;
enum class MySqlDiagnosticField {
  ClassOrigin, SubclassOrigin, MessageText, ErrorNumber, ConstraintCatalog,
  ConstraintSchema, ConstraintName, CatalogName, SchemaName, TableName, ColumnName, CursorName,
  ReturnedSqlstate, RowNumber, Number, RowCount
};
struct MySqlSignalSpec {
  struct Assignment {
    MySqlDiagnosticField field = MySqlDiagnosticField::MessageText;
    SourceRange origin;
  };
  std::string sqlState;
  std::optional<std::string> conditionName;
  std::vector<Assignment> assignments;
  SourceRange stateOrigin, origin;
  bool resignal = false;
};
enum class MySqlSetTargetKind { UserVariable, SystemVariable, DoubleAtSystemVariable };
enum class MySqlSetScope { Implicit, Session, Global, Persist, PersistOnly };
struct MySqlSetTarget {
  MySqlSetTargetKind kind = MySqlSetTargetKind::SystemVariable;
  MySqlSetScope scope = MySqlSetScope::Implicit;
  std::vector<std::string> name;
  SourceRange origin;
};
enum class MySqlFileDelimiterKind { FieldTerminated, FieldEnclosed, FieldOptionallyEnclosed, FieldEscaped, LineStarting, LineTerminated };
struct MySqlFileDelimiter {
  MySqlFileDelimiterKind kind;
  std::string value;
  SourceRange origin;
};
struct MySqlFileFormat {
  std::optional<std::string> characterSet;
  std::vector<MySqlFileDelimiter> delimiters;
};
enum class MySqlIntoPlacement { Projection, BeforeLock, Trailing };
using MySqlFileOutputPlacement = MySqlIntoPlacement;
struct MySqlFileOutput {
  MySqlFileOutputPlacement placement = MySqlFileOutputPlacement::Trailing;
  bool dumpFile = false;
  std::string filePath;
  MySqlFileFormat format;
  SourceRange origin;
};
struct MySqlSelectInto {
  struct Target {
    std::string name; // Canonical local name or a quoted or unquoted @variable.
    SourceRange origin;
    bool userVariable = false;
    std::uint32_t localSymbol = 0; // Bound by lowering in the enclosing routine.
  };
  MySqlIntoPlacement placement = MySqlIntoPlacement::Trailing;
  std::vector<Target> targets;
  SourceRange origin;
};
struct MySqlExpressionWrite {
  std::string userVariable;
  SourceRange origin;
};
enum class MySqlLoadPriority { Default, Low, Concurrent };
enum class MySqlLoadDuplicates { Default, Replace, Ignore };
struct MySqlLoadField {
  std::optional<std::size_t> column; // Index in the statement's list of target columns.
  std::string userVariable;
};
struct MySqlLoadData {
  MySqlLoadPriority priority = MySqlLoadPriority::Default;
  MySqlLoadDuplicates duplicates = MySqlLoadDuplicates::Default;
  bool local = false;
  std::string filePath;
  SourceRange fileOrigin;
  MySqlFileFormat format;
  std::optional<std::uint64_t> skipRows;
  std::optional<std::vector<MySqlLoadField>> inputFields;
};
enum class PgSearchPathAction { Set, SetLocal, Reset, Show };
struct PgSearchPathEntry {
  std::string name;
  bool numeric = false;
};
struct PgSearchPath {
  PgSearchPathAction action = PgSearchPathAction::Set;
  bool useDefault = false;
  std::vector<PgSearchPathEntry> schemas;
};
enum class IvorySqlMode { PostgreSQL, Oracle };
enum class EdbCompatibilitySetting { Date, Strings, GreatestLeast, DefaultWithRowIds };
struct EdbCompatibility {
  bool dateColumnsTimestamp = false;
  bool concatenateNullAsEmpty = false;
  bool greatestLeastPropagateNull = true;
  bool defaultWithRowIds = false;
  bool &value(EdbCompatibilitySetting setting) {
    switch (setting) {
    case EdbCompatibilitySetting::Date: return dateColumnsTimestamp;
    case EdbCompatibilitySetting::Strings: return concatenateNullAsEmpty;
    case EdbCompatibilitySetting::GreatestLeast: return greatestLeastPropagateNull;
    case EdbCompatibilitySetting::DefaultWithRowIds: return defaultWithRowIds;
    }
    return dateColumnsTimestamp;
  }
};
enum class PgSettingAction { Set, SetLocal, Reset, Show };
enum class PgSettingForm { Parameter, All, TimeZone };
enum class LocalNamePolicy { PreferLocals, PreferColumns, ErrorOnConflict };
enum class PgSettingValueKind { Text, Number, Interval, Default, EmptyList };
enum class PgSettingIntervalFields { Unspecified, Hour, HourToMinute };
struct PgSettingValue {
  PgSettingValueKind kind = PgSettingValueKind::Text;
  std::string value;
  SourceRange origin;
  PgSettingIntervalFields intervalFields = PgSettingIntervalFields::Unspecified;
  std::optional<int> intervalPrecision = {};
};
enum class RedshiftSuperOption { CaseSensitiveAttributes, CaseSensitiveIdentifiers, NullOnNavigationError,
                                 NullOnCastError, NullOnParseError };
struct RedshiftSuperSettings {
  bool caseSensitiveAttributes = false;
  bool caseSensitiveIdentifiers = false;
  bool nullOnNavigationError = true;
  bool nullOnCastError = true;
  bool nullOnParseError = false;
  bool &value(RedshiftSuperOption);
};
struct PgRuntimeSetting {
  struct SystemOptions {
    SourceRange origin;
    std::optional<SourceRange> cluster, reload, force;
  };
  struct RoutineNamePolicy {
    std::optional<LocalNamePolicy> value; // DEFAULT or RESET restores the starting policy.
  };
  struct IvoryCompatibility {
    std::optional<IvorySqlMode> value;
    bool valid = true;
  };
  struct PolarPartitionValidation {
    std::optional<bool> skip; // DEFAULT, RESET and SHOW carry no Boolean assignment.
  };
  struct EdbAssignment {
    EdbCompatibilitySetting setting;
    std::optional<bool> enabled;
  };
  PgSettingAction action = PgSettingAction::Set;
  PgSettingForm form = PgSettingForm::Parameter;
  std::vector<std::string> parameter;
  SourceRange parameterOrigin;
  std::vector<PgSettingValue> values;
  std::optional<RoutineNamePolicy> routineNamePolicy;
  std::optional<PolarPartitionValidation> polarPartitionValidation;
  std::optional<IvoryCompatibility> ivoryCompatibility;
  std::optional<EdbAssignment> edbAssignment;
  struct RedshiftAssignment {
    RedshiftSuperOption option;
    std::optional<bool> enabled;
  };
  std::optional<RedshiftAssignment> redshiftAssignment;
  struct CrateObjectKeyPolicy { std::optional<bool> errorOnUnknownKey; };
  std::optional<CrateObjectKeyPolicy> crateObjectKeyPolicy;
  std::optional<SystemOptions> system;
};
template <class Name> struct BasicPgNotification {
  std::optional<Name> channel; // Absent for UNLISTEN *.
  std::optional<std::string> payload;
  SourceRange payloadOrigin;
};
struct Db2zIdentifier {
  std::string name;
  SourceRange origin;
};
enum class Db2zEncoding : std::uint8_t { Ascii, Ebcdic, Unicode };
struct Db2zEncodingClause {
  Db2zEncoding scheme;
  SourceRange origin;
};
struct Db2zCodePage {
  std::uint64_t number;
  SourceRange origin;
};
struct Db2zDatabaseOptions {
  std::optional<Db2zIdentifier> storageGroup, bufferPool, indexBufferPool, member;
  std::optional<Db2zEncodingClause> encoding;
  std::optional<Db2zCodePage> ccsid;
  std::optional<SourceRange> workFile;
};
struct Db2zStorageGroupOptions {
  std::vector<Db2zIdentifier> volumes, addVolumes, removeVolumes;
  std::optional<Db2zIdentifier> catalog, dataClass, managementClass, storageClass;
  // An empty identifier name represents explicit NO KEY LABEL.
  std::optional<Db2zIdentifier> keyLabel;
};
template<class T> struct Db2zSpaceValue {
  T value;
  SourceRange origin;
};
enum class Db2zStorageOwner : std::uint8_t { Db2, User };
enum class Db2zSpaceLayout : std::uint8_t { Growth, Range };
enum class Db2zPageNumbering : std::uint8_t { Absolute, Relative };
enum class Db2zCompression : std::uint8_t { None, Default, FixedLength, Huffman };
enum class Db2zGroupCache : std::uint8_t { Changed, All, System, None };
enum class Db2zLockSize : std::uint8_t { Any, Space, Page, Row, Table };
enum class Db2zWorkUse : std::uint8_t { Sort, DeclaredTemporaryTable };
struct Db2zSpaceAllocation {
  Db2zStorageOwner owner;
  Db2zIdentifier target;
};
struct Db2zSpaceTuning {
  std::optional<Db2zSpaceAllocation> allocation;
  std::optional<Db2zSpaceValue<std::int64_t>> primaryKilobytes, secondaryKilobytes, updateFreePercent;
  std::optional<Db2zSpaceValue<std::uint64_t>> dataSetGigabytes, freePage, freePercent;
  std::optional<Db2zSpaceValue<bool>> erase, trackMod;
  std::optional<Db2zSpaceValue<Db2zCompression>> compression;
  std::optional<Db2zSpaceValue<Db2zGroupCache>> groupCache;
};
struct Db2zSpacePartition {
  Db2zSpaceValue<std::uint64_t> number;
  Db2zSpaceTuning tuning;
};
struct Db2zTableSpaceOptions {
  std::optional<Db2zIdentifier> database, bufferPool;
  std::optional<Db2zSpaceLayout> layout;
  std::optional<Db2zSpaceValue<Db2zPageNumbering>> pageNumbering;
  std::optional<Db2zSpaceValue<std::uint64_t>> initialPartitions, maxPartitions, segmentPages, maxRows, insertAlgorithm;
  std::optional<Db2zSpaceValue<std::optional<std::uint64_t>>> lockMax; // Empty value denotes SYSTEM.
  std::optional<Db2zSpaceValue<Db2zLockSize>> lockSize;
  std::optional<Db2zEncodingClause> encoding;
  std::optional<Db2zCodePage> ccsid;
  std::optional<Db2zSpaceValue<bool>> close, define, logged, lockPart;
  std::optional<Db2zSpaceValue<Db2zWorkUse>> workUse;
  std::optional<SourceRange> memberCluster, dropPendingChanges;
  Db2zSpaceTuning tuning;
  std::vector<Db2zSpacePartition> partitions;
};
struct Db2zStorageCommand {
  Db2zIdentifier name;
  std::variant<Db2zDatabaseOptions, Db2zStorageGroupOptions, Db2zTableSpaceOptions> options;
  SourceRange origin;
};
struct Db2zTableLocation {
  enum class Kind : std::uint8_t { Unqualified, Database, TableSpace };
  Kind kind;
  std::optional<Db2zIdentifier> database, target;
  SourceRange origin;
};
enum class Db2zTableAudit : std::uint8_t { None, Changes, All };
struct Db2zEditProcedure {
  Db2zIdentifier program;
  std::optional<Db2zSpaceValue<bool>> rowAttributes;
};
struct Db2zTableOptions {
  std::optional<Db2zTableLocation> location;
  std::optional<Db2zEncodingClause> encoding;
  std::optional<Db2zEditProcedure> editProcedure;
  std::optional<Db2zIdentifier> validationProcedure;
  std::optional<Db2zSpaceValue<std::uint64_t>> obid;
  std::optional<Db2zSpaceValue<Db2zTableAudit>> audit;
  std::optional<Db2zSpaceValue<bool>> restrictOnDrop, dataCapture, logged, volatileTable, append;
};
enum class Db2iLabelStyle : std::uint8_t { ObjectText, ColumnText, ColumnHeading };
template<class Name> struct BasicDb2iLabelEntry {
  std::optional<Name> column, resolvedColumn;
  Db2iLabelStyle style = Db2iLabelStyle::ObjectText;
  std::string text;
  SourceRange columnOrigin, textOrigin;
};
template<class Name, class Qualified> struct BasicDb2iLabel {
  Qualified table;
  std::vector<BasicDb2iLabelEntry<Name>> entries;
  SourceRange origin, tableOrigin;
};
using Db2iLabelSyntax = BasicDb2iLabel<NamePart, QualifiedName>;
using ModelDb2iLabel = BasicDb2iLabel<std::string, std::vector<std::string>>;

enum class Db2SchemaValueKind { Identifier, String, Authorization, HostVariable, Default };
struct Db2SchemaSetting {
  Db2SchemaValueKind kind = Db2SchemaValueKind::Identifier;
  std::string value;
  SourceRange origin;
};
enum class Db2PathTermKind { Identifier, String, HostVariable, SystemPath, CurrentPath, PackagePath, User };
struct Db2PathTerm {
  Db2PathTermKind kind = Db2PathTermKind::Identifier;
  std::string value;
  SourceRange origin;
};
struct Db2PathSetting {
  std::vector<Db2PathTerm> terms;
  SourceRange origin;
};
enum class OracleSessionValueKind { Identifier, String, Keyword, Number };
struct OracleSessionSetting {
  std::string parameter, value;
  OracleSessionValueKind kind = OracleSessionValueKind::String;
  SourceRange origin, valueOrigin;
};
const char *statementKindName(StatementKind);
enum class SqlServerStatisticsOptionKind {
  FullScan, Sample, Resample, All, Columns, Index, NoRecompute, PersistSamplePercent,
  Incremental, MaxDop, AutoDrop
};
std::string_view sqlServerStatisticsOptionName(SqlServerStatisticsOptionKind);
struct SqlServerStatisticsSample {
  std::uint64_t size = 0;
  bool percent = false;
};
using SqlServerStatisticsPartitions = std::vector<std::pair<std::uint64_t, std::optional<std::uint64_t>>>;
struct SqlServerStatisticsOption {
  SqlServerStatisticsOptionKind kind = SqlServerStatisticsOptionKind::FullScan;
  std::variant<std::monostate, SqlServerStatisticsSample, SqlServerStatisticsPartitions, bool, std::uint64_t> value;
  SourceRange origin;
};
template<class Name, class Qualified> struct BasicSqlServerUpdateStatistics {
  Qualified table;
  std::vector<Name> statistics;
  bool parenthesized = false;
  std::vector<SqlServerStatisticsOption> options;
  SourceRange tableOrigin;
};
using SqlServerUpdateStatisticsSyntax = BasicSqlServerUpdateStatistics<NamePart, QualifiedName>;
using ModelSqlServerUpdateStatistics = BasicSqlServerUpdateStatistics<std::string, std::vector<std::string>>;
template<class Name, class Qualified> struct BasicSqlServerCreateStatistics {
  Name name;
  Qualified table;
  SourceRange tableOrigin;
  std::vector<Name> columns;
  ExprId filter = 0;
  std::vector<SqlServerStatisticsOption> options;
};
using SqlServerCreateStatisticsSyntax = BasicSqlServerCreateStatistics<NamePart, QualifiedName>;
using ModelSqlServerCreateStatistics = BasicSqlServerCreateStatistics<std::string, std::vector<std::string>>;
template<class Name, class Qualified> struct BasicSqlServerStatisticsTarget {
  Qualified table;
  Name name;
  SourceRange origin, nameOrigin;
};
using SqlServerStatisticsTarget = BasicSqlServerStatisticsTarget<NamePart, QualifiedName>;
using ModelSqlServerStatisticsTarget = BasicSqlServerStatisticsTarget<std::string, std::vector<std::string>>;
enum class MySqlHandlerAction { Open, Read, Close };
enum class MySqlHandlerAccess { First, Next, Prev, Last, Equal, Less, LessEqual, Greater, GreaterEqual };
const char *mysqlHandlerAccess(MySqlHandlerAccess);
template<class Name, class QualifiedNameT> struct BasicMySqlHandler {
  MySqlHandlerAction action = MySqlHandlerAction::Open;
  QualifiedNameT name;
  std::optional<Name> alias, index;
  MySqlHandlerAccess access = MySqlHandlerAccess::Next;
  SourceRange nameOrigin, indexOrigin;
};
using MySqlHandlerSyntax = BasicMySqlHandler<NamePart, QualifiedName>;
using ModelMySqlHandler = BasicMySqlHandler<std::string, std::vector<std::string>>;
enum class PgExplainOptionKind { Analyze, Verbose, Costs, Settings, GenericPlan, Buffers,
                                 Serialize, Wal, Timing, Summary, Memory, Format, Io,
                                 Dist, Debug, QueryIdentifier, PlanIdentifier };
enum class PgExplainFormat { Text, Xml, Json, Yaml };
enum class PgExplainSerialize { None, Text, Binary };
struct PgExplainOption {
  PgExplainOptionKind kind = PgExplainOptionKind::Analyze;
  std::variant<bool, PgExplainFormat, PgExplainSerialize> value = true;
  SourceRange origin;
};
enum class PgCursorAction { Declare, Fetch, Move, Close };
enum class PgCursorSensitivity { Default, Asensitive, Insensitive };
enum class PgCursorScroll { Default, No, Yes };
enum class PgCursorDirection { Next, Prior, First, Last, Absolute, Relative, Forward, Backward };
const char *pgCursorDirectionName(PgCursorDirection);
template<class Name> struct BasicPgCursor {
  PgCursorAction action = PgCursorAction::Declare;
  Name name = {};
  PgCursorSensitivity sensitivity = PgCursorSensitivity::Default;
  PgCursorScroll scroll = PgCursorScroll::Default;
  PgCursorDirection direction = PgCursorDirection::Next;
  std::optional<bool> hold;
  std::optional<std::int64_t> count;
  bool binary = false, all = false;
};
using PgCursorSyntax = BasicPgCursor<NamePart>;
using ModelPgCursor = BasicPgCursor<std::string>;
enum class CursorReferenceKind { Named, Global, Variable };
enum class SqlServerCursorAction { Declare, DeclareVariable, Assign, Open, Fetch, Close, Deallocate };
enum class SqlServerCursorScope { Default, Local, Global };
enum class SqlServerCursorScroll { Default, ForwardOnly, Scroll };
enum class SqlServerCursorStorage { Default, Static, Keyset, Dynamic, FastForward };
enum class SqlServerCursorAccess { Default, ReadOnly, ScrollLocks, Optimistic };
enum class SqlServerCursorTail { Default, ReadOnly, Update };
template<class Name, class QName> struct BasicSqlServerCursor {
  SqlServerCursorAction action = SqlServerCursorAction::Declare;
  CursorReferenceKind reference = CursorReferenceKind::Named;
  Name name;
  SqlServerCursorScope scope = SqlServerCursorScope::Default;
  SqlServerCursorScroll scroll = SqlServerCursorScroll::Default;
  SqlServerCursorStorage storage = SqlServerCursorStorage::Default;
  SqlServerCursorAccess access = SqlServerCursorAccess::Default;
  SqlServerCursorTail tail = SqlServerCursorTail::Default;
  bool insensitive = false, isoScroll = false, typeWarning = false;
  std::optional<PgCursorDirection> fetch;
  std::optional<std::int64_t> offset;
  std::optional<Name> offsetVariable;
  std::vector<Name> destinations;
  std::vector<QName> updateColumns;
};
using SqlServerCursorSyntax = BasicSqlServerCursor<NamePart, QualifiedName>;
struct ModelSqlServerCursor : BasicSqlServerCursor<std::string, std::vector<std::string>> {
  std::uint32_t localSymbol = 0, offsetSymbol = 0;
  SourceRange nameOrigin, offsetOrigin;
  std::vector<std::uint32_t> destinationSymbols;
  std::vector<SourceRange> destinationOrigins, updateOrigins;
};
template<class Name> struct BasicCurrentOf {
  Name name;
  CursorReferenceKind kind = CursorReferenceKind::Named;
  SourceRange origin, nameOrigin;
};
using CurrentOfSyntax = BasicCurrentOf<NamePart>;
struct ModelCurrentOf : BasicCurrentOf<std::string> {
  std::uint32_t localSymbol = 0;
};

template<class Column, class Name> struct BasicOracleMultiInsert {
  struct Target {
    Name table;
    std::vector<Column> columns;
    std::vector<ExprId> values;
    SourceRange origin, tableOrigin;
  };
  struct Branch {
    ExprId condition = 0;
    bool fallback = false;
    std::vector<Target> targets;
    SourceRange origin;
  };
  bool first = false;
  std::vector<Branch> branches;
};
using OracleMultiInsert = BasicOracleMultiInsert<NamePart, QualifiedName>;
using ModelOracleMultiInsert = BasicOracleMultiInsert<std::string, std::vector<std::string>>;

enum class H2ExplainMode { Plain, PlanFor, Analyze };
std::optional<SqlExtension> h2ModeExtension(std::string_view name);
std::string_view h2ModeName(SqlExtension);
struct H2ModeSetting {
  SqlExtension extension = SqlExtension::None;
  SourceRange origin;
};
enum class Db2ExplainPlan { Selection, All, Plan };
enum class Db2ExplainSnapshot { None, Include, Only };
struct Db2Explain {
  Db2ExplainPlan plan = Db2ExplainPlan::Selection;
  Db2ExplainSnapshot snapshot = Db2ExplainSnapshot::None;
  bool reoptOnce = false;
  std::optional<std::uint32_t> queryNumber;
  std::optional<std::string> queryTag;
  SourceRange origin;
};
enum class MySqlExplainFormat { Traditional, Json, Tree };
std::string_view mySqlExplainFormatName(MySqlExplainFormat);
struct MySqlExplain {
  bool analyze = false;
  std::optional<MySqlExplainFormat> format;
  std::optional<std::uint64_t> connection;
  std::optional<std::string> intoVariable, schema;
  SourceRange origin;
};
enum class TiDbExplainFormat { Row, Brief, Traditional, Verbose, CostTrace, Dot, Hint, Binary, TiDbJson };
std::string_view tiDbExplainFormatName(TiDbExplainFormat);
struct TiDbExplain {
  bool analyze = false;
  std::optional<TiDbExplainFormat> format;
  std::optional<std::uint64_t> connection;
  SourceRange origin;
};
enum class TiDbAdvisorAction { Run, Show, Set };
enum class TiDbAdvisorOptionKind { MaxIndexCount, MaxIndexColumns, MaxQueryCount, Timeout };
std::string_view tiDbAdvisorActionName(TiDbAdvisorAction);
std::string_view tiDbAdvisorOptionName(TiDbAdvisorOptionKind);
struct TiDbAdvisorOption {
  TiDbAdvisorOptionKind kind;
  std::variant<std::uint64_t, std::string> value;
  SourceRange origin;
};
struct TiDbIndexAdvisor {
  TiDbAdvisorAction action = TiDbAdvisorAction::Run;
  ExprId queryText = 0;
  std::vector<TiDbAdvisorOption> options;
};
enum class OceanBaseExplainMode { Default, Basic, Extended, ExtendedNoAddress, Outline, Partitions, Traditional, Json };
enum class OceanBaseExplainPretty { Default, Pretty, Color };
std::string_view oceanBaseExplainModeName(OceanBaseExplainMode);
std::string_view oceanBaseExplainPrettyName(OceanBaseExplainPretty);
template <class Name> struct BasicOceanBaseExplain {
  OceanBaseExplainMode mode = OceanBaseExplainMode::Default;
  OceanBaseExplainPretty pretty = OceanBaseExplainPretty::Default;
  Name into;
  std::optional<std::string> statementId;
  SourceRange origin;
};
template <class Name> struct BasicDamengExplain {
  bool structured = false;
  std::optional<Name> planName;
  SourceRange origin;
};
enum class TrinoExplainType { Logical, Distributed, Validate, Io };
enum class TrinoExplainFormat { Text, Graphviz, Json };
using TrinoExplainOptionValue = std::variant<TrinoExplainType, TrinoExplainFormat>;
struct TrinoExplainOption {
  TrinoExplainOptionValue value;
  SourceRange origin;
};
struct TrinoExplain {
  bool analyze = false;
  bool verbose = false;
  std::vector<TrinoExplainOption> options;
  SourceRange origin;
};
std::string_view trinoExplainOptionName(TrinoExplainOptionValue);
std::string_view trinoExplainError(const TrinoExplain &, SqlExtension = SqlExtension::None);
enum class CockroachExplainMode { Default, Plan, DistSql, Optimizer, Vectorized, Debug, Ddl, Gist, Fingerprint };
enum class CockroachExplainFlag : std::uint16_t {
  Verbose = 1, Types = 2, Environment = 4, Catalog = 8, Json = 16,
  Memo = 32, Shape = 64, Visualize = 128, Redact = 256
};
struct CockroachExplain {
  CockroachExplainMode mode = CockroachExplainMode::Default;
  // A fingerprint is defined by the source statement's syntax and spelling.
  std::shared_ptr<const std::string> fingerprintSource;
  std::uint16_t flags = 0;
  bool analyze = false;
  bool has(CockroachExplainFlag flag) const {
    return (flags & static_cast<std::uint16_t>(flag)) != 0;
  }
};
struct PostgresExplain {
  std::vector<PgExplainOption> options;
  std::shared_ptr<const std::string> sourceForIdentifiers;
  bool enabled(PgExplainOptionKind) const;
  bool analyze() const { return enabled(PgExplainOptionKind::Analyze); }
};
enum class TransactionAction {
  Begin, Commit, Rollback, Savepoint, RollbackTo, Release, NamedRollback, SetSnapshot, OracleSet, SetCharacteristics,
  SetConstraintTiming
};
enum class TransactionStartMode { Default, Deferred, Immediate, Exclusive };
enum class TransactionIsolation { Default, ReadUncommitted, ReadCommitted, RepeatableRead, Serializable, Snapshot };
enum class TransactionAccess { Default, ReadOnly, ReadWrite };
enum class TransactionPriority { Default, Low, Normal, High };
enum class TransactionEndOption { Default, Yes, No };
template<class Name> struct BasicTransaction {
  TransactionAction action = TransactionAction::Begin;
  TransactionStartMode mode = TransactionStartMode::Default;
  TransactionIsolation isolation = TransactionIsolation::Default;
  TransactionAccess access = TransactionAccess::Default;
  TransactionEndOption chain = TransactionEndOption::Default, release = TransactionEndOption::Default;
  std::optional<bool> deferrable;
  std::optional<Name> name;
  bool consistentSnapshot = false;
  bool snapshotAtBegin = false;
  std::optional<bool> constraintsDeferred;
  std::vector<std::vector<Name>> constraintNames;
  std::optional<TiDbSnapshot> tiDbSnapshot;
  bool tiDbExplicitSession = false;
  TransactionPriority cockroachPriority = TransactionPriority::Default;
  ExprId cockroachTimestamp = 0;
  SourceRange cockroachSnapshotOrigin;
  std::optional<Name> oracleRollbackSegment;
  std::optional<std::string> oracleTransactionName;
  bool oracleNationalName = false;
  SourceRange oracleOptionsRange, oracleTransactionNameRange;
};
using TransactionSyntax = BasicTransaction<NamePart>;
using ModelTransaction = BasicTransaction<std::string>;
enum class PreparedAction { Prepare, Execute, Deallocate, DescribeInput, DescribeOutput, ExecuteImmediate };
template<class Name> struct BasicPreparedStatement {
  PreparedAction action = PreparedAction::Prepare;
  Name name;
  ExprId source = 0;
  std::vector<ExprId> arguments;
  std::vector<BasicTypeSpec<std::vector<Name>>> parameterTypes;
  std::optional<std::size_t> parameterCount;
  bool all = false;
};
using PreparedSyntax = BasicPreparedStatement<NamePart>;
struct ModelPrepared : BasicPreparedStatement<std::string> {
  bool preservesHandles = false;
};
enum class RoleScope { Session, AccountDefault };
enum class RoleMode { Default, None, All, AllExcept, Named };
struct RoleAccount {
  std::string name;
  std::optional<std::string> host;
  SourceRange range;
  bool currentUser = false;
};
struct RoleControl {
  RoleScope scope = RoleScope::Session;
  RoleMode mode = RoleMode::Named;
  std::vector<RoleAccount> roles, recipients;
};
enum class MySqlAccountAction { CreateUser, AlterUser, DropUser, RenameUser, CreateRole, DropRole, SetPassword };
enum class MySqlAuthenticationMethod {
  Plugin, Password, RandomPassword, PluginCredential, LegacyHash, DiscardOldPassword, LegacyPasswordFunction
};
struct MySqlAuthentication {
  MySqlAuthenticationMethod method = MySqlAuthenticationMethod::Plugin;
  std::optional<std::string> plugin, credential, priorPassword;
  SourceRange origin, pluginOrigin;
  bool binaryCredential = false, retainPassword = false;
};
enum class MySqlTlsRequirement { None, Ssl, X509, Cipher, Issuer, Subject };
enum class MySqlAccountResource { QueriesPerHour, UpdatesPerHour, ConnectionsPerHour, UserConnections };
enum class MySqlPasswordPolicy { Expire, History, ReuseInterval, RequireCurrent, FailedLoginAttempts, LockTime, AccountLock };
enum class MySqlPolicyValue { Unspecified, Count, Default, Never, Optional, Unbounded, Lock, Unlock };
enum class MySqlFactorAction { Add, Modify, Drop, InitiateRegistration, FinishRegistration, Unregister };
struct MySqlFactorChange {
  MySqlFactorAction action;
  unsigned factor;
  std::optional<MySqlAuthentication> authentication;
  std::optional<std::string> challengeResponse;
  bool binaryChallenge = false;
};
struct MySqlAccountManagement {
  struct Target {
    RoleAccount account;
    std::optional<RoleAccount> renameTo;
    std::vector<MySqlAuthentication> authentication;
    std::optional<MySqlAuthentication> initialAuthentication;
    std::vector<MySqlFactorChange> factorChanges;
    bool currentSessionFunction = false;
  };
  struct TlsRule {
    MySqlTlsRequirement kind;
    std::string value;
  };
  struct ResourceRule {
    MySqlAccountResource kind;
    std::uint64_t count;
  };
  struct PolicyRule {
    MySqlPasswordPolicy kind;
    MySqlPolicyValue value = MySqlPolicyValue::Unspecified;
    std::uint64_t count = 0;
  };
  MySqlAccountAction action = MySqlAccountAction::CreateUser;
  bool guarded = false;
  bool explicitPasswordAccount = false;
  bool atomic = true;
  std::vector<Target> targets;
  std::optional<RoleMode> defaultRoleMode;
  std::vector<RoleAccount> defaultRoles;
  std::vector<TlsRule> tls;
  std::vector<ResourceRule> resources;
  std::vector<PolicyRule> passwordPolicy;
  std::optional<std::string> comment, attribute;
};
enum class MySqlReplicationAction { Start, Stop, Reset, PurgeBinaryLogs, ChangeSource, FlushPrivileges };
enum class MySqlReplicationStopAt { None, SourcePosition, RelayPosition, BeforeGtid, AfterGtid, AfterParallelGaps };
struct MySqlReplicationOption {
  using Value = std::variant<std::monostate, std::string, std::uint64_t, std::vector<std::uint64_t>, RoleAccount>;
  std::string name;
  Value value;
  SourceRange origin;
  bool legacy = false, quotedValue = false;
};
struct MySqlReplication {
  struct Reset {
    bool binaryLogs = false, legacy = false, all = false;
    std::optional<std::uint64_t> nextLogIndex;
    std::optional<std::string> channel;
  };
  MySqlReplicationAction action = MySqlReplicationAction::Start;
  bool legacy = false, ioThread = false, sqlThread = false, local = false;
  MySqlReplicationStopAt until = MySqlReplicationStopAt::None;
  std::vector<Reset> resets;
  std::vector<MySqlReplicationOption> options;
  std::optional<std::string> channel, logFile, gtidSet;
};
enum class MySqlPrivilegeScope { CurrentDatabase, Database, Global, Table, Function, Procedure };
enum class MySqlPrivilegeForm { Objects, Roles, Proxy, RevokeAll };
template <class Name, class Qualified> struct BasicMySqlPrivilegeChange {
  struct Item {
    std::string privilege;
    std::vector<Name> columns;
    std::vector<SourceRange> columnOrigins;
    SourceRange origin;
  };
  MySqlPrivilegeForm form = MySqlPrivilegeForm::Objects;
  MySqlPrivilegeScope scope = MySqlPrivilegeScope::Table;
  Qualified target;
  SourceRange targetOrigin;
  std::vector<Item> items;
  std::vector<RoleAccount> grantees, roles;
  std::optional<RoleAccount> proxyTarget = {}, grantor = {};
  std::optional<RoleMode> grantorRoleMode = {};
  std::vector<RoleAccount> grantorRoles;
  bool ifExists = false, ignoreUnknownUser = false, grantOption = false, adminOption = false;
};
// Administrative inspection is a distinct statement family, not a SELECT over
// a guessed information_schema view. Its output/privilege semantics are vendor-specific.
enum class InspectionKind { Databases, Tables, Columns, Indexes, TableStatus,
                            Variables, Status, ProcessList, CreateDefinition, Describe,
                            TableGroups, DdlStatus, DdlJobs, ReplicaStatus, Replicas,
                            BinaryLogStatus, BinaryLogs, Warnings, Errors,
                            Catalogs, Schemas, Functions, SessionProperties, TableStatistics,
                            Roles, CurrentRoles, RoleGrants, Grants, ManticoreMeta, ManticoreVersion, CnosDbQueries, OceanBaseRecycleBin };
enum class InspectionObject { Table, View, Database, Function, Procedure, Trigger, Event, TableGroup, Sequence,
                              Schema, MaterializedView };
enum class InspectionScope { Default, Session, Global };
enum class PinotTableType { Offline, Realtime };
struct DiagnosticInspectionOptions {
  bool countOnly = false;
  std::optional<std::uint64_t> count, offset;
};
const char *inspectionKindName(InspectionKind);
const char *mysqlReplicationInspectionName(InspectionKind, bool legacy);
const char *inspectionObjectName(InspectionObject);
template<class Name, class QName> struct BasicInspection {
  InspectionKind kind = InspectionKind::Tables;
  InspectionObject object = InspectionObject::Table;
  InspectionScope scope = InspectionScope::Default;
  QName target;
  std::optional<Name> database, column;
  ExprId pattern = 0, escape = 0;
  std::optional<std::uint64_t> jobCount;
  std::optional<DiagnosticInspectionOptions> diagnosticOptions = {};
  std::optional<DoltTableRevision> doltRevision;
  std::optional<PinotTableType> pinotTableType;
  bool full = false, extended = false, ifNotExists = false;
  bool legacyReplicationTerminology = false;
  std::optional<std::string> replicationChannel = {};
};
using InspectionSyntax = BasicInspection<NamePart, QualifiedName>;
using ModelInspection = BasicInspection<std::string, std::vector<std::string>>;

template<class QName> struct BasicDamengIdentityInsert {
  QName table;
  bool enabled = false, replaceNull = false;
  SourceRange origin;
};

enum class TrinoSessionAction { Use, SetProperty, ResetProperty, SetPath, SetRole, SetTimeZone };
enum class TrinoRoleSelection { Named, All, None };
std::string_view trinoSessionActionName(TrinoSessionAction);
template<class QName> struct BasicTrinoSession {
  TrinoSessionAction action = TrinoSessionAction::Use;
  QName name;
  ExprId value = 0;
  SourceRange origin;
  std::vector<QName> path;
  QName roleCatalog;
  TrinoRoleSelection role = TrinoRoleSelection::Named;
};

// SQLite's optional PRAGMA argument is a signed number or a name/string.
// Argument spelling alone does not establish whether the command is read-only.
enum class PragmaArgumentStyle { None, Assignment, Parenthesized };
template<class QName> struct BasicPragma {
  QName name;
  PragmaArgumentStyle style = PragmaArgumentStyle::None;
  ExprId argument = 0;
};
using PragmaSyntax = BasicPragma<QualifiedName>;
using ModelPragma = BasicPragma<std::vector<std::string>>;

enum class SqliteMaintenanceAction { Vacuum, Analyze, Reindex };
const char *sqliteMaintenanceName(SqliteMaintenanceAction);
template<class QName> struct BasicSqliteMaintenance {
  SqliteMaintenanceAction action = SqliteMaintenanceAction::Vacuum;
  QName target;
  ExprId filename = 0;
  SourceRange targetRange;
};
using SqliteMaintenanceSyntax = BasicSqliteMaintenance<QualifiedName>;
using ModelSqliteMaintenance = BasicSqliteMaintenance<std::vector<std::string>>;

enum class VacuumOptionKind { Full, Freeze, Verbose, Analyze, DisablePageSkipping,
                              SkipLocked, IndexCleanup, ProcessToast, Truncate, Parallel };
enum class VacuumIndexCleanup { Auto, Enabled, Disabled };
const char *vacuumOptionName(VacuumOptionKind);
const char *vacuumIndexCleanupName(VacuumIndexCleanup);
struct VacuumOption {
  VacuumOptionKind kind;
  std::variant<std::monostate, bool, VacuumIndexCleanup, int> argument;
  SourceRange origin;
};
template<class Name, class QName> struct BasicVacuumTarget {
  QName name;
  std::vector<Name> columns;
  SourceRange origin;
};
template<class Name, class QName> struct BasicVacuum {
  std::vector<VacuumOption> options;
  std::vector<BasicVacuumTarget<Name, QName>> targets;
};
using VacuumSyntax = BasicVacuum<NamePart, QualifiedName>;
using ModelVacuum = BasicVacuum<std::string, std::vector<std::string>>;

enum class TableLockMode {
  AccessShare, RowShare, RowExclusive, ShareUpdateExclusive, Share,
  ShareRowExclusive, Exclusive, AccessExclusive, ShareUpdate,
  Read, ReadLocal, Write, LowPriorityWrite, WriteConcurrent
};
std::string_view tableLockModeName(TableLockMode);
template<class Name, class QName> struct BasicTableLockTarget {
  QName name;
  std::optional<Name> partition;
  TableInheritance inheritance = TableInheritance::Default;
  bool subpartition = false;
  SourceRange origin;
  std::optional<Name> alias;
  std::optional<TableLockMode> sessionMode;
};
template<class Name, class QName> struct BasicTableLock {
  std::vector<BasicTableLockTarget<Name, QName>> targets;
  std::optional<TableLockMode> mode;
  std::optional<std::uint64_t> waitSeconds;
  bool nowait = false;
  std::optional<std::string> decimalWaitSeconds;
};
using TableLockSyntax = BasicTableLock<NamePart, QualifiedName>;
using ModelTableLock = BasicTableLock<std::string, std::vector<std::string>>;

enum class TriggerEvent { Insert, Update, Delete, Truncate };
constexpr unsigned triggerEventBit(TriggerEvent event) { return 1u << static_cast<unsigned>(event); }
enum class TriggerTiming { Default, Before, After, InsteadOf };
enum class TriggerOrder { None, Follows, Precedes };
struct TriggerDefiner {
  bool currentUser=false;
  std::string user, host;
};
const char *triggerEventName(TriggerEvent);
std::string_view mariaDbTriggerPredicateName(TriggerEvent);
const char *triggerTimingName(TriggerTiming);
template<class Name, class QName> struct BasicPostgresTrigger {
  struct Transition {
    bool oldRow = false;
    Name name;
  };
  std::vector<TriggerEvent> events;
  QName function, referencedTable;
  SourceRange functionOrigin, referencedTableOrigin;
  std::vector<std::string> arguments;
  std::vector<Transition> transitionTables;
  bool replace = false, constraint = false, useProcedureKeyword = false;
  std::optional<bool> deferrable, initiallyDeferred, cascade;
};
template<class Name> struct BasicDerbyTrigger {
  struct Transition {
    Name name;
    bool oldValue = false, table = false;
    SourceRange origin;
  };
  std::vector<Transition> transitions;
  bool explicitStatement = false, db2SqlMode = false;
};
template<class Name, class QName> struct BasicTrigger {
  QName name, target;
  SourceRange targetOrigin;
  TriggerEvent event = TriggerEvent::Insert;
  TriggerTiming timing = TriggerTiming::Default;
  bool drop = false, temporary = false, ifGuard = false, explicitRow = false;
  bool compound = false;
  std::optional<TriggerDefiner> definer;
  TriggerOrder order = TriggerOrder::None;
  std::optional<Name> relativeTrigger;
  std::vector<Name> updateColumns;
  ExprId when = 0;
  std::vector<QueryId> body;
  std::shared_ptr<const BasicPostgresTrigger<Name, QName>> postgres;
  std::shared_ptr<const BasicDerbyTrigger<Name>> derby;
  std::vector<TriggerEvent> additionalEvents; // MariaDB's additional event arms, in source order.

  unsigned eventMask() const {
    auto mask = triggerEventBit(event);
    for (const auto additional : additionalEvents) mask |= triggerEventBit(additional);
    return mask;
  }
};
using TriggerSyntax = BasicTrigger<NamePart, QualifiedName>;
using ModelTrigger = BasicTrigger<std::string, std::vector<std::string>>;

enum class CopyDirection { From, To };
enum class CopyFormat { Text, Csv, Binary, Json };
enum class CopyHeader { Disabled, Enabled, Match };
const char *copyFormatName(CopyFormat);
const char *copyHeaderName(CopyHeader);
struct CopyOptions {
  CopyDirection direction = CopyDirection::From;
  std::optional<CopyFormat> format;
  std::optional<CopyHeader> header;
  std::optional<bool> freeze, forceArray;
  std::optional<std::string> delimiter, nullMarker, quote, escape, encoding;
  bool forceQuoteAll = false;
  SourceRange formatOrigin, forceArrayOrigin;
};
template<class Name> struct BasicCopy : CopyOptions {
  std::vector<Name> columns, forceQuote, forceNotNull, forceNull;
};
using CopySyntax = BasicCopy<NamePart>;
using ModelCopy = BasicCopy<std::string>;

struct Assignment {
  std::vector<ExprId> targets;
  ExprId value = 0;
  // With a column target, this variable receives the assigned column value.
  // With no column target, the operation assigns the variable itself.
  ExprId sqlServerVariable = 0;
  SqlServerScalarOperator sqlServerOperation = SqlServerScalarOperator::Assign;
};
enum class MergeMatch { Matched, NotMatchedTarget, NotMatchedSource };
enum class MergeAction { Update, Delete, Insert, Nothing, Signal };
enum class IdentityOverride { None, System, User };
struct Db2MergeSignal {
  std::string sqlState;
  SourceRange stateOrigin;
  ExprId message = 0;
};
template <class Name> struct BasicFirebirdUpsert {
  std::vector<Name> matching;
  SourceRange origin, matchingOrigin;
};
template<class Name>struct BasicMergeClause {
  MergeMatch match=MergeMatch::Matched;
  MergeAction action=MergeAction::Nothing;
  ExprId condition=0,deleteWhere=0; // Oracle deleteWhere runs after UPDATE.
  std::vector<Assignment> assignments;
  std::vector<Name> columns;
  std::vector<ExprId> values;
  bool defaultValues=false;
  IdentityOverride identityOverride = IdentityOverride::None;
  std::optional<Db2MergeSignal> db2Signal;
  std::optional<Db2BusinessPortion> db2BusinessPortion;
  SourceRange origin;
};
using MergeClause=BasicMergeClause<NamePart>;
using ModelMergeClause=BasicMergeClause<std::string>;
enum class InsertSource { None, Values, Query, DefaultValues, Assignments };
enum class ConflictSort { Unspecified, Ascending, Descending };
template<class Name> struct ConflictTarget {
  struct Option { Name name; Token argument; };
  ExprId expression = 0;
  Name collation;
  ConflictSort sort = ConflictSort::Unspecified;
  bool parenthesized = false;
  Name operatorClass;
  std::vector<Option> operatorClassOptions;
};
enum class NativeUpsertMode { Hana, HanaPrimaryKey, HanaPredicate, Phoenix, YdbUpsert, YdbReplace };
struct NativeUpsert {
  NativeUpsertMode mode;
  SourceRange origin;
  std::optional<std::uint64_t> partition;
};
struct ConflictClause {
  enum class Action { None, Nothing, Update, DuplicateKey, Select, DuplicateKeyNothing };
  Action action = Action::None;
  std::vector<ConflictTarget<QualifiedName>> targets;
  std::optional<NamePart> constraint;
  ExprId targetWhere = 0, where = 0;
  std::vector<Assignment> assignments;
  std::optional<NamePart> rowAlias; // MySQL VALUES / SET AS new.
  std::vector<NamePart> columnAliases;
  std::optional<RowLockStrength> selectLock;
  SourceRange origin, actionRange;
};
constexpr bool isDuplicateKeyAction(ConflictClause::Action action) {
  return action == ConflictClause::Action::DuplicateKey || action == ConflictClause::Action::DuplicateKeyNothing;
}
// Explicit binary relation tree; table indices refer to the statement's leaf
// pool.
struct KsqlJoinWindow;
enum class QuestDbTimeJoinKind { AsOf, LessThan, Splice };
struct QuestDbJoinTolerance {
  std::uint32_t amount = 0;
  char unit = 0;
  SourceRange origin;
};
template<class Name> struct BasicQuestDbTimeJoin {
  struct Key {
    Name name;
    SourceRange origin;
  };
  QuestDbTimeJoinKind kind = QuestDbTimeJoinKind::AsOf;
  std::vector<Key> sameNameKeys;
  std::optional<QuestDbJoinTolerance> tolerance;
  SourceRange origin;
};
struct Relation {
  RelationId left = 0, right = 0;
  std::size_t table = 0;
  JoinKind join = JoinKind::First;
  ExprId condition = 0;
  bool natural = false;
  bool lateral = false;
  bool implicitLateral = false;
  bool fixedOrder = false;
  std::vector<NamePart> usingColumns;
  SourceRange range;
  bool comma = false;
  bool explicitLateral = false;
  std::shared_ptr<const KsqlJoinWindow> ksqlJoinWindow;
  std::optional<BasicQuestDbTimeJoin<NamePart>> questDbTimeJoin;
};
enum class ObjectKind {
  Table, View, Index, Schema, Database, Sequence, MaterializedView, TableGroup,
  LoadableFunction, Column, Function, Procedure, Routine, Macro, Type, Timeseries, IgniteZone, Projection
};
enum class OracleRoutineObject { Function, Procedure, Package };
enum class OraclePackageCompilePart { Default, Package, Specification, Body };
template<class Qualified> struct BasicOracleRoutineAlter {
  OracleRoutineObject object = OracleRoutineObject::Function;
  Qualified name;
  SourceRange nameOrigin;
  bool ifExists = false, compile = false, debug = false, reuseSettings = false;
  OraclePackageCompilePart part = OraclePackageCompilePart::Default;
  std::optional<bool> editionable;
  std::vector<OracleSessionSetting> settings;
};
using OracleRoutineAlterSyntax = BasicOracleRoutineAlter<QualifiedName>;
using ModelOracleRoutineAlter = BasicOracleRoutineAlter<std::vector<std::string>>;
enum class OracleSynonymAction { Create, Compile, SetEditionable, Drop, SetOwner };
enum class OracleSynonymSharing { Default, Metadata, None };
template<class Qualified> struct BasicOracleSynonym {
  OracleSynonymAction action = OracleSynonymAction::Create;
  Qualified name, target, databaseLink;
  SourceRange nameOrigin, targetOrigin;
  OracleSynonymSharing sharing = OracleSynonymSharing::Default;
  std::optional<bool> editionable;
  bool publicSynonym = false, replace = false, guarded = false, force = false;
  Qualified newOwner;
};
using OracleSynonymSyntax = BasicOracleSynonym<QualifiedName>;
using ModelOracleSynonym = BasicOracleSynonym<std::vector<std::string>>;

enum class OracleDatabaseLinkAction { Create, Alter, Drop };
enum class OracleDatabaseLinkMode { ConnectedUser, CurrentUser, FixedUser, Credential };
enum class EdbDatabaseLinkConnector { Oci, PostgresFdw };
enum class EdbDatabaseLinkOwnerKind { Named, CurrentRole, CurrentUser, SessionUser };
struct OracleDatabaseLinkPassword {
  std::string value;
  bool quoted = false;
  SourceRange origin;
};
template<class Name, class Qualified> struct BasicOracleDatabaseLinkIdentity {
  Name user;
  std::optional<OracleDatabaseLinkPassword> password;
  Qualified credential;
  SourceRange origin;
};
struct OracleDatabaseLinkOptions {
  OracleDatabaseLinkAction action = OracleDatabaseLinkAction::Create;
  OracleDatabaseLinkMode mode = OracleDatabaseLinkMode::ConnectedUser;
  std::string name;
  SourceRange nameOrigin;
  bool shared = false, publicLink = false, guarded = false;
  std::optional<std::string> service;
  std::optional<EdbDatabaseLinkConnector> edbConnector;
};
template<class Name, class Qualified> struct BasicOracleDatabaseLink : OracleDatabaseLinkOptions {
  using Identity = BasicOracleDatabaseLinkIdentity<Name, Qualified>;
  std::optional<Identity> connection, authentication;
  struct Owner {
    EdbDatabaseLinkOwnerKind kind = EdbDatabaseLinkOwnerKind::Named;
    std::optional<Name> name;
    SourceRange origin;
  };
  std::optional<Owner> edbOwner;
};
using OracleDatabaseLinkSyntax = BasicOracleDatabaseLink<NamePart, QualifiedName>;
using ModelOracleDatabaseLink = BasicOracleDatabaseLink<std::string, std::vector<std::string>>;
enum class OracleStorageAction { Create, Drop, AddFile, DropFile, Rename, Resize, Autoextend, Shrink, Coalesce,
                                 Group, Retention, Logging, Status, DatabaseFileResize, DatabaseFileAutoextend,
                                 DefaultPermanent, DefaultTemporary };
enum class OracleStorageKind { Permanent, Temporary, Undo };
enum class OracleExtentManagement { Default, Local, Autoallocate, Uniform, Dictionary };
enum class OracleStorageState { Default, Online, Offline, OfflineNormal, OfflineTemporary, OfflineImmediate,
                                ReadOnly, ReadWrite };
struct OracleStorageSize {
  std::uint64_t amount = 0;
  unsigned unit = 0; // Powers of 1024. Zero denotes bytes.
  std::uint64_t bytes() const { return unit <= 6 ? amount << (10 * unit) : 0; }
};
struct OracleFileAutoextend {
  bool enabled = false, unlimited = false;
  std::optional<OracleStorageSize> next, maximum;
};
struct OracleStorageFile {
  std::optional<std::string> name;
  std::optional<OracleStorageSize> size;
  bool reuse = false;
  std::optional<OracleFileAutoextend> autoextend;
};
using OracleFileReference = std::variant<std::string, std::uint64_t>;
struct OracleStorageOptions {
  OracleStorageAction action = OracleStorageAction::Create;
  OracleStorageKind kind = OracleStorageKind::Permanent;
  OracleExtentManagement extents = OracleExtentManagement::Default;
  OracleStorageState state = OracleStorageState::Default;
  std::optional<bool> bigfile, logging, segmentAuto, flashback, retention, removeFiles;
  bool guarded = false, tempfile = false, clearGroup = false, forceLogging = false;
  bool includingContents = false, cascadeConstraints = false;
  std::vector<OracleStorageFile> files;
  std::optional<OracleFileReference> reference;
  std::optional<OracleStorageSize> size, minimumExtent, uniformSize, blockSize;
  std::optional<OracleFileAutoextend> autoextend;
  SourceRange origin;
};
template<class Name> struct BasicOracleStorage : OracleStorageOptions {
  std::optional<Name> name, rename, group;
};
using OracleStorageSyntax = BasicOracleStorage<NamePart>;
using ModelOracleStorage = BasicOracleStorage<std::string>;
std::string oracleStorageSizeText(const OracleStorageSize &);
std::string_view oracleRoutineObjectName(OracleRoutineObject);
std::string_view oraclePackageCompilePartName(OraclePackageCompilePart);
enum class TransactionEffect {
  PreservesTransaction,
  TransactionalDdl,
  ImplicitCommit,
  NonTransactionalWithoutCommit,
  ForbiddenInTransaction,
  ExplicitControl,
  Dynamic
};
const char *transactionEffectName(TransactionEffect);
const char *objectKindName(ObjectKind);
enum class ConstraintKind { PrimaryKey, Unique, ForeignKey, Check };
enum class PgForeignKeyMatch { Default, Simple, Full };
template<class Name> struct BasicPgConstraintDetails {
  std::optional<SourceRange> withoutOverlaps, period, referencedPeriod;
  std::vector<Name> includedColumns;
  std::optional<bool> nullsNotDistinct;
  PgForeignKeyMatch match = PgForeignKeyMatch::Default;
  bool temporal() const { return withoutOverlaps || period || referencedPeriod; }
};
enum class ReferenceAction {
  None,
  NoAction,
  Restrict,
  Cascade,
  SetNull,
  SetDefault
};
enum class IdentityKind {
  None,
  AutoIncrement,
  Identity,
  GeneratedAlways,
  GeneratedByDefault
};
enum class AlterKind {
  AddColumn,
  DropColumn,
  RenameColumn,
  AlterType,
  SetDefault,
  DropDefault,
  SetNotNull,
  DropNotNull,
  AddConstraint,
  DropConstraint,
  RenameTable,
  ModifyColumn,
  ChangeColumn,
  EnableRowSecurity,
  DisableRowSecurity,
  ForceRowSecurity,
  NoForceRowSecurity,
  AddIndex,
  DropIndex,
  RenameIndex,
  SetIndexVisibility,
  SetGenerationExpression,
  DropGenerationExpression,
  PostgresTriggerMode,
  PostgresRuleMode,
  PostgresReplicaIdentity, PostgresForeignOptions, SetColumnVisibility,
  ValidateConstraint, RenameConstraint, SetConstraintTiming, SetColumnStorage, CnosDbSetCodec
};
enum class PgTableFireMode { Origin, Disabled, Replica, Always };
enum class PgTriggerSelector { Named, All, User };
enum class PgReplicaIdentity { Default, Index, Full, Nothing };
enum class PgAlterTableScope { Implicit, Only, Descendants };
enum class DropBehavior { Default, Cascade, Restrict, CascadeConstraints };
enum class RowPolicyAction { Create, Alter, Rename, Drop };
enum class RowPolicyBehavior { Permissive, Restrictive };
enum class RowPolicyCommand { All, Select, Insert, Update, Delete };
enum class RowPolicyRoleKind { Named, Public, CurrentRole, CurrentUser, SessionUser };
std::string_view rowPolicyCommandName(RowPolicyCommand);
std::string_view rowPolicyRoleName(RowPolicyRoleKind);
template<class Name> struct BasicRowPolicyRole {
  RowPolicyRoleKind kind = RowPolicyRoleKind::Named;
  std::optional<Name> name;
};
template<class Name> struct BasicRowPolicy {
  RowPolicyAction action = RowPolicyAction::Create;
  Name name;
  std::optional<Name> newName;
  std::optional<RowPolicyBehavior> behavior;
  std::optional<RowPolicyCommand> command;
  std::vector<BasicRowPolicyRole<Name>> roles;
  bool ifExists = false;
  DropBehavior dropBehavior = DropBehavior::Default;
  ExprId check = 0;
};
using RowPolicySyntax = BasicRowPolicy<NamePart>;
using ModelRowPolicy = BasicRowPolicy<std::string>;
enum class PostgresStatisticsAction { Create, Target, Rename, SetSchema, Owner, Drop };
enum class PostgresStatisticsKind { Distinct, Dependencies, MostCommonValues };
std::string_view postgresStatisticsKindName(PostgresStatisticsKind);
struct PostgresStatisticsElement {
  ExprId expression = 0;
  bool parenthesized = false;
  SourceRange origin;
};
template<class Name, class Qualified> struct BasicPostgresStatistics {
  PostgresStatisticsAction action = PostgresStatisticsAction::Create;
  std::vector<Qualified> names;
  std::vector<PostgresStatisticsKind> kinds;
  std::vector<PostgresStatisticsElement> elements;
  std::optional<Name> newName, relationAlias;
  BasicRowPolicyRole<Name> owner;
  std::optional<int> target;
  bool ifExists = false, ifNotExists = false;
  DropBehavior dropBehavior = DropBehavior::Default;
  SourceRange targetOrigin;
};
using PostgresStatisticsSyntax = BasicPostgresStatistics<NamePart, QualifiedName>;
using ModelPostgresStatistics = BasicPostgresStatistics<std::string, std::vector<std::string>>;
enum class SequenceOptionKind {
  Start,
  Increment,
  Minimum,
  Maximum,
  Cache,
  Cycle,
  NoMinimum,
  NoMaximum,
  NoCache,
  NoCycle,
  Restart,
  Order,
  NoOrder
};
using SequenceOptions = std::vector<std::pair<SequenceOptionKind, ExprId>>;

template <class Qualified> struct BasicAuroraDsqlSequence {
  std::optional<SourceRange> explicitBigint;
  // An empty name denotes OWNED BY NONE. Disengaged means no owner option.
  std::optional<Qualified> ownedBy;
  Qualified identitySequenceName;
  SequenceOptions identityOptions;
  SourceRange origin;
};

struct TypeArgument {
  TokenKind kind = TokenKind::Number;
  std::string value;
};
enum class TypeAnchor { None, Type, RowType };
enum class SqlServerXmlMode { DefaultContent, Content, Document };
template <class Qualified> struct BasicSqlServerXmlType {
  SqlServerXmlMode mode = SqlServerXmlMode::DefaultContent;
  Qualified collection;
};
template <class Qualified> struct BasicTypeSpec {
  Qualified name;
  std::vector<bool> nameQuoted;
  std::vector<TypeArgument> arguments;
  std::vector<std::string> modifiers;
  std::optional<std::string> lengthSemantics;
  std::shared_ptr<const IntervalSpec> intervalType = {};
  int arrayDimensions = 0;
  std::vector<std::optional<std::uint64_t>> h2ArrayCardinalities = {};
  std::vector<std::pair<std::int32_t, std::int32_t>> firebirdArrayBounds = {};
  SourceRange origin;
  TypeAnchor anchor = TypeAnchor::None;
  std::shared_ptr<const BasicSqlServerXmlType<Qualified>> sqlServerXml = {};
  struct Structured {
    StructuredTypeKind kind;
    std::vector<Qualified> names;
    std::vector<BasicTypeSpec<Qualified>> fields;
  };
  std::shared_ptr<const Structured> structured = {};
  // Firebird 3 measures FLOAT(p) in decimal digits, Firebird 4 in binary digits.
  bool firebirdLegacyFloatPrecision = false;
};
enum class OracleIteratorAssociation { IterandIndex, ExplicitIndex, Sequence };
enum class OracleIteratorSource { Scalar, Values, Indices, Pairs };
struct OracleAssociativeIteration {
  struct Iterand {
    std::uint32_t symbol = 0;
    std::string name;
    SourceRange origin;
    std::optional<bool> writable;
    std::shared_ptr<const BasicTypeSpec<std::vector<std::string>>> declaredType = {};
  };
  struct Control {
    OracleIteratorSource source = OracleIteratorSource::Scalar;
    std::size_t first = 0; // Positions in the choice's operand vector.
    std::optional<std::size_t> upper, step, stoppingPredicate, filter;
    bool reverse = false, repeat = false;
  };
  Iterand iterand;
  std::optional<Iterand> valueIterand;
  OracleIteratorAssociation association = OracleIteratorAssociation::IterandIndex;
  std::vector<Control> controls;
  std::optional<std::size_t> index;
};
struct SqlServerLocalScalar {
  SqlServerScalarName variable;
  std::shared_ptr<const SqlType> type;
};
struct SqlServerScalarDeclaration {
  SqlServerScalarName variable;
  BasicTypeSpec<QualifiedName> type;
};
struct TableDefinition;
struct ModelSqlServerScalarDeclaration {
  SqlServerLocalScalar binding;
  BasicTypeSpec<std::vector<std::string>> type;
  std::shared_ptr<const TableDefinition> tableType = {};
};
template<class Name, class Qualified> struct BasicPostgresTableFunction {
  struct Column {
    Name name;
    BasicTypeSpec<Qualified> type;
    SourceRange origin;
  };
  struct Member {
    ExprId call = 0;
    std::vector<Column> columns;
  };
  std::vector<Member> members;
  bool rowsFrom = false;
  bool withOrdinality = false;
};
struct PostgresTableFunctionSyntax : BasicPostgresTableFunction<NamePart, QualifiedName> {};
struct ModelPostgresTableFunction : BasicPostgresTableFunction<std::string, std::vector<std::string>> {
  std::vector<std::size_t> argumentTables;
  std::vector<std::pair<std::size_t, ExprId>> arrayOutputArguments;
};
template<class Name, class Qualified> struct BasicSqlServerFullTextTable {
  struct Column {
    Name name;
    SourceRange origin;
  };
  Qualified relation;
  SourceRange relationOrigin;
  SqlServerFullTextPredicate target;
  std::vector<Column> columns;
  bool language = false;
  bool limit = false;
};
template<class Name, class Qualified> struct BasicSqlServerTableFunction {
  struct Column {
    Name name;
    BasicTypeSpec<Qualified> type;
    ExprId path = 0;
    bool asJson = false;
    SourceRange origin;
  };
  SqlServerRowFunction kind = SqlServerRowFunction::UserDefined;
  // Ranked full-text arguments are search, optional LANGUAGE, optional rank limit.
  std::vector<ExprId> arguments;
  std::vector<Column> columns;
  std::optional<BasicSqlServerFullTextTable<Name, Qualified>> fullText;
  ExprId xmlReceiver = 0;
};
struct SqlServerTableFunctionSyntax : BasicSqlServerTableFunction<NamePart, QualifiedName> {};
struct ModelSqlServerTableFunction : BasicSqlServerTableFunction<std::string, std::vector<std::string>> {
  std::vector<std::size_t> argumentTables;
};
enum class ParameterMode { In, Out, InOut };
enum class PackageEdition { Default, Editionable, NonEditionable };
enum class PackageAuth { Default, Definer, CurrentUser };
enum class PackageDeclarationKind { Procedure, Function, Variable, Constant, Exception, RecordType, RefCursorType };
enum class OracleSqlMacroKind { Table, Scalar };
struct OracleSqlMacro {
  OracleSqlMacroKind kind = OracleSqlMacroKind::Table;
  bool explicitKind = false;
  SourceRange origin;
};
template <class Name, class Qualified> struct BasicPackageParameter {
  Name name;
  BasicTypeSpec<Qualified> type;
  ParameterMode mode=ParameterMode::In;
  bool noCopy=false;
  ExprId defaultValue=0;
  SourceRange origin;
};
template <class Name, class Qualified> struct BasicPackageRecordField {
  Name name;
  BasicTypeSpec<Qualified> type;
  ExprId initializer = 0;
  bool notNull = false;
  bool catalogDefault = false; // The initializer belongs to a separate stored package specification.
  SourceRange origin;
};
template <class Name, class Qualified> struct BasicPackageDeclaration {
  PackageDeclarationKind kind=PackageDeclarationKind::Variable;
  Name name;
  BasicTypeSpec<Qualified> type; // Return type for a function.
  std::vector<BasicPackageParameter<Name, Qualified>> parameters;
  ExprId initializer=0;
  bool deterministic=false;
  SourceRange origin;
  std::optional<OracleSqlMacro> oracleSqlMacro;
  std::vector<BasicPackageRecordField<Name, Qualified>> recordFields;
  std::optional<BasicTypeSpec<Qualified>> cursorResult;
};
template<class Name> struct BasicPackageRestriction {
  Name routine;
  std::vector<std::string> flags;
  SourceRange origin;
};
template <class Name, class Qualified> struct BasicPackageSpec {
  Qualified name;
  std::optional<Name> endName;
  std::vector<BasicPackageDeclaration<Name, Qualified>> declarations;
  std::vector<BasicPackageRestriction<Name>> edbRestrictions;
  PackageAuth auth=PackageAuth::Default;
  PackageEdition edition=PackageEdition::Default;
  bool drop=false, replace=false, bodyOnly=false;
};
using PackageSyntax=BasicPackageSpec<NamePart, QualifiedName>;
using ModelPackage=BasicPackageSpec<std::string, std::vector<std::string>>;
using PackageTypeDefinition = BasicPackageDeclaration<std::string, std::vector<std::string>>;
struct PackageVariableDefinition {
  std::string name;
  BasicTypeSpec<std::vector<std::string>> type;
  bool constant = false;
};
// Conservative owning payload accounting for bounded consumers of ModelProgram.
std::size_t typeSyntaxBytes(const BasicTypeSpec<std::vector<std::string>> &);
enum class PrimaryKeyClustering { Unspecified, Clustered, Nonclustered };
enum class IndexScope { Unspecified, Local, Global };
enum class DistributionOptionKind { ShardRowIdBits, PreSplitRegions, AutoRandomBase,
                                    PlacementPolicy, TableGroup, Sharding };
const char *distributionOptionName(DistributionOptionKind);
struct DistributionOption {
  DistributionOptionKind kind;
  std::variant<std::monostate, std::uint64_t, std::string> value;
  SourceRange origin;
};
template<class Name> struct BasicTiDbTtl {
  struct Rule {
    Name column;
    SourceRange columnOrigin;
    ExprId amount = 0;
    IntervalUnit unit = IntervalUnit::None;
  };
  std::optional<Rule> rule;
  std::optional<bool> enabled;
  ExprId jobInterval = 0;
  bool remove = false;
  SourceRange origin;
};
struct AutoRandom {
  std::optional<std::uint64_t> shardBits, rangeBits;
  SourceRange origin;
};
enum class YugabyteIndexOrder { Implicit, Hash, Ascending, Descending };
struct YugabytePrimaryKeyPart {
  YugabyteIndexOrder order = YugabyteIndexOrder::Implicit;
  std::string nulls;
  SourceRange origin;
  std::size_t hashGroupSize = 0;
};
struct SqlServerHashBuckets {
  std::uint64_t count = 0;
  SourceRange origin;
};
enum class IgnitePrimaryIndex { Hash, Sorted };
struct IgnitePrimaryKey {
  IgnitePrimaryIndex method = IgnitePrimaryIndex::Hash;
  std::vector<std::optional<bool>> descending;
  SourceRange origin;
};
template <class Name> struct BasicAuroraDsqlConstraint {
  std::optional<SourceRange> notValid;
  std::optional<Name> usingIndex;
  std::vector<Name> deleteActionColumns;
};

template <class Name, class Qualified> struct BasicConstraint {
  ConstraintKind kind = ConstraintKind::Check;
  std::optional<Name> name;
  std::vector<Name> columns, referencedColumns;
  Qualified referencedTable;
  ExprId check = 0;
  ReferenceAction onDelete = ReferenceAction::None,
                  onUpdate = ReferenceAction::None;
  std::optional<bool> deferrable, initiallyDeferred;
  bool notEnforced = false;
  std::optional<std::size_t> cqlPartitionCount;
  PrimaryKeyClustering clustering = PrimaryKeyClustering::Unspecified;
  SourceRange origin;
  std::vector<YugabytePrimaryKeyPart> yugabyteKeyOrder = {};
  std::shared_ptr<const BasicPgConstraintDetails<Name>> postgres = {};
  std::vector<std::optional<bool>> sqlServerKeyDescending = {};
  std::optional<SqlServerHashBuckets> sqlServerHashBuckets = {};
  std::optional<bool> sqlServerIgnoreDuplicateKeys = {};
  std::optional<IgnitePrimaryKey> ignitePrimaryKey = {};
  bool voltAssumeUnique = false;
  std::shared_ptr<const BasicAuroraDsqlConstraint<Name>> auroraDsql;
  std::vector<std::optional<bool>> spannerKeyDescending = {};
};
enum class JsonTableColumnKind { Path, Exists, Ordinality, Nested };
enum class JsonTableResponseKind { Unspecified, Null, Error, Default };
struct JsonTableResponse {
  JsonTableResponseKind kind = JsonTableResponseKind::Unspecified;
  std::string json;
};
template<class Name, class Qualified> struct BasicJsonTableColumn {
  JsonTableColumnKind kind = JsonTableColumnKind::Path;
  std::optional<Name> name;
  BasicTypeSpec<Qualified> type;
  std::string path;
  JsonTableResponse onEmpty, onError;
  std::vector<BasicJsonTableColumn> children;
  SourceRange origin;
};
template<class Name, class Qualified> struct BasicJsonTable {
  ExprId document = 0;
  std::string path;
  std::vector<std::size_t> documentTables;
  std::vector<BasicJsonTableColumn<Name,Qualified>> columns;
};
struct PostgresJsonBehavior {
  PostgresJsonResponse response = PostgresJsonResponse::Unspecified;
  ExprId fallback = 0;
  SourceRange origin;
};
template<class Name, class Qualified> struct BasicPostgresJsonTableColumn {
  JsonTableColumnKind kind = JsonTableColumnKind::Path;
  std::optional<Name> name;
  std::optional<Name> pathName;
  std::optional<std::string> path;
  BasicTypeSpec<Qualified> type;
  PostgresJsonFormat format = PostgresJsonFormat::Default;
  PostgresJsonWrapper wrapper = PostgresJsonWrapper::Default;
  PostgresJsonQuotes quotes = PostgresJsonQuotes::Default;
  PostgresJsonBehavior onEmpty, onError;
  std::vector<BasicPostgresJsonTableColumn> children;
  SourceRange origin;
};
template<class Name, class Qualified> struct BasicPostgresJsonTable {
  struct Argument {
    BasicPostgresJsonArgument<Name> declaration;
    ExprId value = 0;
  };
  ExprId document = 0;
  PostgresJsonFormat format = PostgresJsonFormat::Default;
  std::string path;
  std::optional<Name> pathName;
  std::vector<Argument> passing;
  std::vector<BasicPostgresJsonTableColumn<Name, Qualified>> columns;
  std::vector<std::size_t> argumentTables;
  PostgresJsonBehavior onError;
};
enum class PgForeignOptionAction { Implicit, Add, Set, Drop };
struct PgForeignOption {
  PgForeignOptionAction action = PgForeignOptionAction::Implicit;
  std::string name;
  std::optional<std::string> value;
  SourceRange origin;
};
struct ColumnVisibility { bool visible; SourceRange origin; };
struct CodecOption { std::string name; SourceRange origin; };
enum class CnosDbColumnRole { Time, Tag, Field };
enum class CnosDbPrecision { Millisecond = 3, Microsecond = 6, Nanosecond = 9 };
enum class CnosDbDatabaseOptionKind {
  Ttl, Shard, VnodeDuration, Replica, Precision, MaxMemcacheSize, MemcachePartitions,
  WalMaxFileSize, WalSync, StrictWrite, MaxCacheReaders
};
struct CnosDbDuration {
  std::uint64_t seconds = 0;
  std::uint32_t nanoseconds = 0;
  bool unlimited = false;
};
struct CnosDbDatabaseOption {
  CnosDbDatabaseOptionKind kind;
  std::variant<CnosDbDuration, std::uint64_t, CnosDbPrecision, bool, std::string> value;
  std::string spelling;
  SourceRange origin, valueOrigin;
};
const char *cnosDbDatabaseOptionName(CnosDbDatabaseOptionKind);
enum class IoTDbColumnRole { Time, Tag, Attribute, Field };
struct ManticoreTextProperties {
  bool indexed = false, stored = false, attribute = false;
};
enum class VastbaseColumnCompression { Delta, Prefix, Dictionary, Numstr, None };
struct FlinkMetadataColumn {
  std::optional<std::string> key;
  bool virtualColumn = false;
};
enum class CrateColumnIndexKind { Off, Plain, FullText };
struct CrateColumnIndex {
  CrateColumnIndexKind kind = CrateColumnIndexKind::Off;
  std::optional<std::string> analyzer;
  SourceRange origin;
};
enum class MppStorageOrientation { Row, Column };
enum class MppCompressionMethod { None, Zlib, Zstd, RunLength };
struct MppColumnEncoding {
  std::optional<MppCompressionMethod> compression;
  std::optional<std::uint32_t> compressionLevel, blockSize;
  SourceRange origin;
};
struct FireboltColumnCompression {
  std::optional<std::string> codec;
  std::optional<std::uint64_t> level;
  SourceRange origin;
};
enum class PinotColumnRole { Dimension, Metric, DateTime };
struct PinotColumnSyntax {
  PinotColumnRole role = PinotColumnRole::Dimension;
  bool explicitRole = false, multiValue = false;
  std::optional<std::string> format, granularity;
  SourceRange origin, formatOrigin, granularityOrigin;
};
enum class KsqlColumnRole { Value, Key, PrimaryKey, Header, Headers };
struct KsqlColumn {
  KsqlColumnRole role = KsqlColumnRole::Value;
  std::string header;
  SourceRange origin;
};

enum class SqlAnywhereNumberingMode { Identity, AutoIncrement, GlobalAutoIncrement };
struct SqlAnywhereNumbering {
  SqlAnywhereNumberingMode mode;
  std::optional<std::uint64_t> partitionSize;
  SourceRange origin;
};
struct SapIqCardinality {
  std::uint64_t distinctValues = 0;
  SourceRange origin;
};

enum class AuroraDsqlStorageMode { Plain, External, Extended, Main, Default };
struct AuroraDsqlColumnStorage {
  AuroraDsqlStorageMode mode;
  SourceRange origin;
};

enum class MySqlNdbPartitionBalance {
  PrimaryByNode, AnyByNode, PrimaryByLdm, AnyByLdm, AnyByLdm2, AnyByLdm3, AnyByLdm4
};
struct MySqlNdbTableOptions {
  std::optional<bool> noLogging, readBackup, fullyReplicated;
  std::optional<MySqlNdbPartitionBalance> partitionBalance;
  SourceRange origin;
  bool deprecatedPartitioning = false;
};
enum class MySqlNdbStorageMedium { Default, Disk, Memory };
std::string_view mySqlNdbStorageMediumName(MySqlNdbStorageMedium);
struct MySqlNdbStorageSelection {
  MySqlNdbStorageMedium medium;
  SourceRange origin;
};
template<class Name> struct BasicMySqlNdbTableStorage {
  std::optional<Name> tablespace;
  std::optional<MySqlNdbStorageSelection> storage;
  SourceRange tablespaceOrigin;
};
enum class MySqlNdbStorageObject { LogfileGroup, Tablespace, UndoFile, DataFile };
enum class MySqlNdbStorageOption { InitialSize, UndoBufferSize, RedoBufferSize, ExtentSize, NodeGroup };
std::string_view mySqlNdbStorageOptionName(MySqlNdbStorageOption);
struct MySqlNdbStorageParameter {
  MySqlNdbStorageOption kind;
  std::uint64_t value;
  SourceRange origin;
};
template<class Name> struct BasicMySqlNdbDiskCommand {
  MySqlNdbStorageObject object = MySqlNdbStorageObject::LogfileGroup;
  StatementKind operation = StatementKind::Create;
  Name name;
  std::optional<Name> logfileGroup;
  std::optional<std::string> file, engine, comment;
  std::vector<MySqlNdbStorageParameter> parameters;
  bool dropFile = false, wait = false;
  SourceRange nameOrigin, fileOrigin, logfileGroupOrigin;
};
struct MySqlNdbBlobOptions {
  std::optional<std::uint32_t> inlineBytes; // Zero selects the column type's native default.
  std::optional<bool> maximumPartSize;
  SourceRange origin;
};

struct Db2iPhysicalName {
  std::string name;
  SourceRange origin;
  bool delimited = false;
};
struct Db2iObjectOptions {
  std::optional<Db2iPhysicalName> systemName, recordFormat;
  std::optional<bool> volatileTable;
};

enum class HsqlDbRowBoundary { Start, End };
struct HsqlDbGeneratedBoundary {
  HsqlDbRowBoundary role;
  SourceRange origin;
};

template <class Name, class Qualified> struct BasicColumnSpec {
  std::optional<SourceRange> singleStoreSeriesTimestamp;
  Name name;
  BasicTypeSpec<Qualified> type;
  std::optional<bool> nullable;
  ExprId defaultValue = 0, generated = 0, identityStart = 0,
         identityIncrement = 0;
  IdentityKind identity = IdentityKind::None;
  std::optional<AutoRandom> autoRandom;
  bool stored = false, defaultParenthesized = false;
  Qualified collation, characterSet;
  std::vector<PgForeignOption> postgresForeignOptions;
  std::optional<std::string> comment;
  std::vector<BasicConstraint<Name, Qualified>> constraints;
  SourceRange origin;
  SourceRange nullabilityOrigin;
  std::optional<ColumnVisibility> visibility = {};
  std::optional<CodecOption> cnosDbCodec;
  std::optional<CnosDbColumnRole> cnosDbRole;
  std::optional<IoTDbColumnRole> iotDbRole;
  std::optional<bool> identityCycle;
  std::optional<ManticoreTextProperties> manticoreText;
  std::optional<VastbaseColumnCompression> vastbaseCompression;
  std::optional<FlinkMetadataColumn> flinkMetadata;
  std::optional<CrateColumnIndex> crateIndex;
  std::optional<PinotColumnSyntax> pinot;
  std::optional<SqlAnywhereNumbering> sqlAnywhereNumbering;
  std::optional<SapIqCardinality> sapIqCardinality;
  std::shared_ptr<const Db2iPhysicalName> db2iSystemColumn = {};
  std::optional<AuroraDsqlColumnStorage> auroraDsqlStorage;
  std::shared_ptr<const BasicAuroraDsqlSequence<Qualified>> auroraDsqlIdentity;
  std::optional<KsqlColumn> ksqlColumn;
  std::optional<MppColumnEncoding> mppEncoding;
  std::optional<FireboltColumnCompression> fireboltCompression;
  bool cqlStatic = false;
  SourceRange commentOrigin;
  std::shared_ptr<const MySqlNdbBlobOptions> mysqlNdbBlob;
  std::optional<MySqlNdbStorageSelection> mysqlNdbStorage;
  std::optional<HsqlDbGeneratedBoundary> hsqlDbBoundary;
};
struct IndexElement {
  ExprId expression = 0, prefixLength = 0;
  bool descending = false;
  std::string nulls;
  bool mysqlExpressionKey = false;
  ExprId mysqlNdbIgnoredPrefix = 0;
};
enum class TableIndexMethod { Default, Btree, Hash };
enum class MySqlIndexKind { FullText, Spatial };
struct MySqlIndexVisibility {
  bool visible;
  SourceRange origin;
};
template <class Name> struct BasicMySqlSpecialIndex {
  MySqlIndexKind kind;
  std::optional<Name> parser;
  SourceRange origin;
};
template <class Name> struct BasicPolarDbXIndex;
template <class Name> struct BasicYdbIndexOptions {
  bool asynchronous = false;
  SourceRange nameOrigin;
  std::vector<Name> keyColumns, coveredColumns;
  std::vector<SourceRange> keyOrigins, coveredOrigins;
};

template <class Name> struct BasicTableIndex {
  std::optional<Name> name;
  std::vector<IndexElement> keys;
  TableIndexMethod method = TableIndexMethod::Default;
  bool unique = false, global = false;
  std::shared_ptr<const BasicPolarDbXIndex<Name>> polarDbX = {};
  std::optional<BasicMySqlSpecialIndex<Name>> mysqlSpecialIndex;
  std::optional<MySqlIndexVisibility> visibility;
  ExprId predicate = 0; // TiDB partial index on CREATE TABLE or ALTER TABLE.
  std::optional<std::string> comment;
  SourceRange origin;
  std::shared_ptr<const BasicYdbIndexOptions<Name>> ydb;
};
template <class Name, class Qualified> struct BasicAlterAction {
  AlterKind kind = AlterKind::AddColumn;
  std::optional<Name> name, newName;
  std::optional<BasicColumnSpec<Name, Qualified>> column;
  std::optional<BasicConstraint<Name, Qualified>> constraint;
  std::optional<BasicTableIndex<Name>> index;
  std::optional<MySqlIndexVisibility> indexVisibility;
  PgTableFireMode fireMode = PgTableFireMode::Origin;
  PgTriggerSelector triggerSelector = PgTriggerSelector::Named;
  PgReplicaIdentity replicaIdentity = PgReplicaIdentity::Default;
  std::vector<PgForeignOption> postgresForeignOptions;
  std::optional<BasicTypeSpec<Qualified>> type;
  ExprId value = 0;
  bool defaultParenthesized = false;
  std::optional<bool> nullable;
  bool ifExists = false, ifNotExists = false;
  bool indexCreationSkipped = false;
  DropBehavior dropBehavior = DropBehavior::Default;
  SourceRange origin;
  std::optional<ColumnVisibility> columnVisibility = {};
  std::optional<AuroraDsqlColumnStorage> auroraDsqlStorage;
  std::optional<bool> auroraDsqlDeferrable, auroraDsqlInitiallyDeferred;
  std::optional<CodecOption> cnosDbCodec;
};
enum class YugabyteSplitBoundKind { Expression, Minimum, Maximum };
struct YugabyteSplitBound {
  YugabyteSplitBoundKind kind = YugabyteSplitBoundKind::Expression;
  ExprId expression = 0;
  SourceRange origin;
};
struct YugabyteSplitPoint {
  std::vector<YugabyteSplitBound> bounds;
  SourceRange origin;
};
// Standalone index keys have optional physical index attributes.
template<class Qualified> struct StandaloneIndexElement : IndexElement {
  Qualified collation, operatorClass;
  std::vector<typename ConflictTarget<Qualified>::Option> operatorClassOptions;
  SourceRange collationOrigin;
  YugabyteIndexOrder yugabyteOrder = YugabyteIndexOrder::Implicit;
  SourceRange yugabyteOrderOrigin;
  std::size_t yugabyteHashGroupSize = 0; // Present on the first key of the group.
};
template <class Qualified> struct BasicTruncateTarget {
  Qualified name;
  bool only = false, descendants = false;
};
enum class PartitionMethod { Hash, Key, Range, List };
struct PartitionValue {
  ExprId expression = 0;
  bool maximum = false;
  SourceRange origin;
};
template <class Name> struct SubpartitionDefinition {
  Name name;
  std::optional<Name> engine;
  std::optional<std::string> comment;
  SourceRange origin;
};
template <class Name> struct BasicSubpartition {
  PartitionMethod method = PartitionMethod::Hash;
  bool linear = false;
  ExprId keyExpression = 0;
  std::vector<Name> columns;
  std::optional<std::uint32_t> count, algorithm;
  SourceRange origin;
};
template <class Name> struct PartitionDefinition {
  Name name;
  std::vector<std::vector<PartitionValue>> values;
  std::optional<Name> engine;
  std::optional<std::string> comment;
  std::vector<SubpartitionDefinition<Name>> subpartitions;
  SourceRange origin;
};
template <class Name> struct BasicTablePartition {
  PartitionMethod method = PartitionMethod::Hash;
  bool linear = false, columnList = false;
  ExprId keyExpression = 0;
  std::vector<Name> columns;
  std::optional<std::uint32_t> count, algorithm;
  std::optional<BasicSubpartition<Name>> subpartition;
  std::vector<PartitionDefinition<Name>> definitions;
  SourceRange origin;
};
enum class PartitionOperationKind {
  Remove, Add, Reorganize, Coalesce, Drop, Truncate, Analyze, Check, Optimize,
  Rebuild, Repair, Exchange, DiscardTablespace, ImportTablespace
};
const char *partitionOperationName(PartitionOperationKind);
template <class Name, class Qualified> struct BasicPartitionOperation {
  PartitionOperationKind kind = PartitionOperationKind::Remove;
  bool all = false;
  std::vector<Name> targets;
  std::optional<std::uint32_t> count;
  std::optional<PartitionMethod> partitionMethod;
  std::vector<PartitionDefinition<Name>> definitions;
  Qualified exchangeTable;
  std::optional<bool> validation;
  SourceRange origin;
};
struct VirtualTableArgument {
  std::string payload;
  SourceRange origin;
};
template <class Name> struct BasicVirtualTable {
  Name module;
  bool argumentList = false;
  std::vector<VirtualTableArgument> arguments;
};
enum class MySqlViewAlgorithm { Unspecified, Undefined, Merge, TempTable };
enum class MySqlViewSecurity { Unspecified, Definer, Invoker };
enum class SqlServerViewAttribute { Encryption, SchemaBinding, ViewMetadata };
const char *sqlServerViewAttributeName(SqlServerViewAttribute);
struct MySqlViewOptions {
  MySqlViewAlgorithm algorithm = MySqlViewAlgorithm::Unspecified;
  MySqlViewSecurity security = MySqlViewSecurity::Unspecified;
  std::optional<TriggerDefiner> definer;
};
const char *mysqlViewAlgorithmName(MySqlViewAlgorithm);
const char *mysqlViewSecurityName(MySqlViewSecurity);
enum class MySqlLoadableResult { String, Integer, Real, Decimal };
struct MySqlLoadableFunction {
  MySqlLoadableResult result=MySqlLoadableResult::String;
  std::string library;
  bool aggregate=false;
};
const char *mysqlLoadableResultName(MySqlLoadableResult);
enum class OlapKeyKind { Unspecified, Duplicate, Aggregate, Unique, Primary };
enum class OlapDistribution { Unspecified, Hash, Random };
template <class Name> struct BasicOlapLayout {
  OlapKeyKind key = OlapKeyKind::Unspecified;
  OlapDistribution distribution = OlapDistribution::Unspecified;
  std::vector<Name> keyColumns, distributionColumns, sortColumns;
  SourceRange keyOrigin, distributionOrigin, sortOrigin;
  std::optional<std::uint32_t> buckets;
  bool automaticBuckets = false;
  std::vector<std::pair<std::string,std::string>> properties;
};
enum class RoutineIdentityMode { Implicit, In, Out, InOut, Variadic };
template <class Name, class Qualified> struct BasicRoutineIdentity {
  struct Argument {
    RoutineIdentityMode mode = RoutineIdentityMode::Implicit;
    std::optional<Name> name;
    BasicTypeSpec<Qualified> type;
  };
  std::vector<Argument> arguments;
};
enum class PgExtensionAction { Create, Drop, Update, SetSchema, AddMember, DropMember };
enum class PgExtensionMemberKind {
  AccessMethod, Cast, Collation, Conversion, Domain, EventTrigger, ForeignDataWrapper, ForeignTable,
  Function, Language, MaterializedView, OperatorClass, OperatorFamily, Procedure, Routine, Schema,
  Sequence, Server, Table, TextSearchConfiguration, TextSearchDictionary, TextSearchParser,
  TextSearchTemplate, Transform, Type, View
};
std::string_view postgresExtensionMemberName(PgExtensionMemberKind);
std::string_view postgresExtensionActionName(PgExtensionAction);
template<class Name, class Qualified> struct BasicPgExtension {
  struct Member {
    PgExtensionMemberKind kind = PgExtensionMemberKind::Table;
    Qualified name;
    std::optional<Name> accessMethod, language;
    std::optional<BasicTypeSpec<Qualified>> sourceType, targetType;
    std::optional<BasicRoutineIdentity<Name, Qualified>> signature;
    SourceRange origin;
  };
  PgExtensionAction action = PgExtensionAction::Create;
  std::vector<Name> names;
  std::optional<Name> schema;
  std::optional<std::string> version;
  std::optional<Member> member;
  DropBehavior dropBehavior = DropBehavior::Default;
  bool hasExistenceGuard = false, cascade = false;
  SourceRange origin;
};
using PgExtensionSyntax = BasicPgExtension<NamePart, QualifiedName>;
using ModelPgExtension = BasicPgExtension<std::string, std::vector<std::string>>;
enum class PgPrivilege { All, Select, Insert, Update, Delete, Truncate, References, Trigger, Maintain,
                         Usage, Create, Connect, Temporary, Execute, Set, AlterSystem };
enum class PgPrivilegeObject { Table, Sequence, Database, Domain, ForeignDataWrapper, ForeignServer,
                               Function, Procedure, Routine, Language, LargeObject, Parameter, Schema,
                               Tablespace, Type };
enum class PgPrivilegeOption { Grant, Admin, Inherit, Set };
enum class PgRoleReferenceKind { Named, Public, CurrentRole, CurrentUser, SessionUser };
template<class Name> struct BasicPgRoleReference {
  PgRoleReferenceKind kind = PgRoleReferenceKind::Named;
  std::optional<Name> name;
  SourceRange origin;
};
enum class PgEventTriggerEvent { DdlStart, DdlEnd, SqlDrop, TableRewrite, Login };
enum class PgEventTriggerAction { Create, Drop, FireMode, Rename, Owner, Comment };
struct PgEventTriggerOptions {
  PgEventTriggerAction action = PgEventTriggerAction::Create;
  PgEventTriggerEvent event = PgEventTriggerEvent::DdlStart;
  PgTableFireMode fireMode = PgTableFireMode::Origin;
  DropBehavior dropBehavior = DropBehavior::Default;
  bool guarded = false, executeProcedure = false;
  std::vector<std::string> tags;
  std::optional<std::string> comment;
  SourceRange functionOrigin;
};
template<class Name, class Qualified> struct BasicPgEventTrigger : PgEventTriggerOptions {
  Name name;
  Qualified function;
  std::optional<Name> rename;
  std::optional<BasicPgRoleReference<Name>> owner;
};
using PgEventTriggerSyntax = BasicPgEventTrigger<NamePart, QualifiedName>;
using ModelPgEventTrigger = BasicPgEventTrigger<std::string, std::vector<std::string>>;
std::string_view postgresEventTriggerEventName(PgEventTriggerEvent);
enum class PgForeignDataAction { Create, Alter, Drop, Import };
enum class PgForeignDataObject { Wrapper, Server, UserMapping, Schema };
enum class PgForeignTableFilter { All, Limit, Exclude };
struct PgForeignDataOptions {
  PgForeignDataAction action = PgForeignDataAction::Create;
  PgForeignDataObject object = PgForeignDataObject::Wrapper;
  bool guarded = false, setVersion = false;
  DropBehavior dropBehavior = DropBehavior::Default;
  PgForeignTableFilter filter = PgForeignTableFilter::All;
  std::optional<std::string> serverType, serverVersion;
  std::vector<PgForeignOption> options;
};
template<class Name, class Qualified> struct BasicPgForeignData : PgForeignDataOptions {
  std::optional<Name> name, server, wrapper, namespaceTarget, rename;
  std::optional<BasicPgRoleReference<Name>> principal, owner;
  std::vector<Name> tables;
  std::optional<Qualified> handler, validator, connection;
};
using PgForeignDataSyntax = BasicPgForeignData<NamePart, QualifiedName>;
using ModelPgForeignData = BasicPgForeignData<std::string, std::vector<std::string>>;
template<class Name, class Qualified> struct BasicPgForeignTable {
  std::optional<Name> server; // DROP FOREIGN TABLE has no server clause.
  std::vector<Qualified> parents;
  std::vector<PgForeignOption> options;
};
enum class PgPublicationAction { Create, Add, SetMembers, Remove, SetOptions, Owner, Rename, Drop };
enum class PgPublicationMemberKind { Table, Schema, CurrentSchema };
enum class PgPublicationGeneratedColumns { None, Stored };
struct PgPublicationOperations {
  bool insert = false, update = false, remove = false, truncate = false;
};
struct PgPublicationOptions {
  std::optional<PgPublicationOperations> publish;
  std::optional<bool> viaPartitionRoot;
  std::optional<PgPublicationGeneratedColumns> generatedColumns;
};
std::string_view pgPublicationActionName(PgPublicationAction);
std::string pgPublicationOperationsText(const PgPublicationOperations &);
struct ModelPgPublicationPredicate {
  QueryId scope = 0;
  ExprId expression = 0;
};
template<class Name, class Qualified, class Predicate> struct BasicPgPublication {
  struct Member {
    PgPublicationMemberKind kind = PgPublicationMemberKind::Table;
    Qualified name;
    std::vector<Name> columns;
    SourceRange origin, nameOrigin;
    std::vector<SourceRange> columnOrigins;
    std::optional<Predicate> filter;
    TableInheritance inheritance = TableInheritance::Default;
  };
  PgPublicationAction action = PgPublicationAction::Create;
  std::vector<Name> names;
  std::vector<SourceRange> nameOrigins;
  std::vector<Member> members, exclusions;
  bool allTables = false, allSequences = false;
  std::optional<PgPublicationOptions> options;
  std::optional<BasicPgRoleReference<Name>> owner;
  std::optional<Name> rename;
  bool ifExists = false;
  DropBehavior dropBehavior = DropBehavior::Default;
  SourceRange origin;
};
using PgPublicationSyntax = BasicPgPublication<NamePart, QualifiedName, ExprId>;
using ModelPgPublication = BasicPgPublication<std::string, std::vector<std::string>, ModelPgPublicationPredicate>;
enum class PgSubscriptionAction {
  Create, Drop, Connection, Server, SetPublications, AddPublications, DropPublications,
  RefreshPublications, RefreshSequences, SetOptions, Enable, Disable, Skip, Owner, Rename
};
enum class PgSubscriptionOption {
  Connect, CreateSlot, Enabled, CopyData, SlotName, SynchronousCommit, Binary, Streaming, TwoPhase,
  DisableOnError, PasswordRequired, RunAsOwner, Origin, Failover, RetainDeadTuples, MaxRetentionDuration,
  WalReceiverTimeout, Refresh
};
struct PgSubscriptionDuration {
  std::string setting;
  std::int32_t milliseconds;
};
struct PgSubscriptionSetting {
  PgSubscriptionOption option;
  std::variant<bool, std::int32_t, std::string, PgSubscriptionDuration> value;
  SourceRange origin;
};
std::string_view pgSubscriptionOptionName(PgSubscriptionOption);
std::string_view pgSubscriptionActionName(PgSubscriptionAction);
template<class Name> struct BasicPgSubscription {
  PgSubscriptionAction action = PgSubscriptionAction::Create;
  Name name;
  SourceRange origin, nameOrigin, connectionOrigin;
  std::optional<Name> server, rename;
  std::optional<std::string> connection; // May contain credentials. AST and IR dumps redact this field.
  std::vector<Name> publications;
  std::vector<SourceRange> publicationOrigins;
  std::vector<PgSubscriptionSetting> settings;
  std::optional<std::uint64_t> skipLsn; // An absent LSN clears the skip position.
  std::optional<BasicPgRoleReference<Name>> owner;
  bool ifExists = false;
  DropBehavior dropBehavior = DropBehavior::Default;
};
using PgSubscriptionSyntax = BasicPgSubscription<NamePart>;
using ModelPgSubscription = BasicPgSubscription<std::string>;
enum class PgRoleAction { Create, Alter, Rename, Drop, Configure, AddMembers, DropMembers };
enum class PgRoleSpelling { Role, User, Group };
enum class PgRoleAttribute { Superuser, CreateDb, CreateRole, Inherit, Login, Replication, BypassRls };
enum class PgRoleMembership { InRole, Members, Administrators };
struct PgRolePassword {
  std::optional<std::string> value; // Disengaged for an explicit PASSWORD NULL.
  bool encrypted = false;
};
struct PgRoleSettingFromCurrent {
  std::vector<std::string> parameter;
};
using PgRoleSetting = std::variant<PgRuntimeSetting, PgSearchPath, PgRoleSettingFromCurrent>;
enum class PgNamespaceAction { Define, Options, Rename, Owner, Tablespace, RefreshCollation, Configure, ForceDrop };
enum class PgDatabaseOptionKind {
  Owner, Template, Encoding, Strategy, Locale, LcCollate, LcCtype, BuiltinLocale,
  IcuLocale, IcuRules, LocaleProvider, CollationVersion, Tablespace, AllowConnections,
  ConnectionLimit, IsTemplate, Oid, OpenGaussCompatibility
};
template<class Name> struct PgDatabaseNameValue { Name name; };
template<class Name> struct BasicPgNamespace {
  struct Option {
    PgDatabaseOptionKind kind;
    std::variant<std::monostate, PgDatabaseNameValue<Name>, std::string, std::int64_t, bool, OpenGaussMode> value;
    SourceRange origin;
  };
  PgNamespaceAction action = PgNamespaceAction::Define;
  std::vector<Option> options;
  std::optional<BasicPgRoleReference<Name>> owner;
  bool inferredSchemaName = false;
  std::optional<Name> newName, tablespace;
  std::optional<PgRoleSetting> setting;
  std::vector<QueryId> elements;
  SourceRange origin;
};
using PgNamespaceSyntax = BasicPgNamespace<NamePart>;
using ModelPgNamespace = BasicPgNamespace<std::string>;

template<class Name> struct BasicPgRole {
  using Reference = BasicPgRoleReference<Name>;
  struct Membership {
    PgRoleMembership kind = PgRoleMembership::InRole;
    std::vector<Reference> roles;
  };
  PgRoleAction action = PgRoleAction::Create;
  PgRoleSpelling spelling = PgRoleSpelling::Role;
  std::vector<Reference> targets, members;
  std::vector<std::pair<PgRoleAttribute, bool>> flags;
  std::vector<Membership> membership;
  std::optional<Name> newName, database;
  std::optional<std::int32_t> connectionLimit, sysid;
  std::optional<PgRolePassword> password;
  std::optional<std::string> validUntil;
  std::optional<PgRoleSetting> setting;
  bool all = false, ifExists = false;
  SourceRange origin;
};
using PgRoleSyntax = BasicPgRole<NamePart>;
using ModelPgRole = BasicPgRole<std::string>;
template <class Name, class Qualified> struct BasicPgPrivilegeChange {
  struct Privilege {
    PgPrivilege kind = PgPrivilege::All;
    std::vector<Name> columns;
    SourceRange origin;
    std::vector<SourceRange> columnOrigins;
  };
  struct Object {
    Qualified name;
    std::optional<std::uint32_t> oid = {};
    std::optional<BasicRoutineIdentity<Name, Qualified>> signature = {};
    SourceRange origin;
  };
  using Principal = BasicPgRoleReference<Name>;
  std::optional<PgPrivilegeObject> objectKind = {};
  bool allInSchema = false;
  std::vector<Privilege> privileges;
  std::vector<Name> roles;
  std::vector<Object> objects;
  std::vector<Principal> grantees;
  std::optional<Principal> grantor = {};
  std::vector<std::pair<PgPrivilegeOption, bool>> options;
  std::optional<PgPrivilegeOption> revokeOption = {};
  DropBehavior behavior = DropBehavior::Default;
};
enum class OraclePrivilegeTarget { Named, Schema, User, Directory, Edition, MiningModel,
                                   JavaSource, JavaResource, TranslationProfile };
enum class OraclePrivilegeDelegation { None, Grant, Admin, Delegate };
enum class OraclePrivilegeContainer { Default, Current, All };
template <class Name, class Qualified> struct BasicOraclePrivilegeChange {
  struct Item {
    std::string keyword;
    std::optional<Name> role = {};
    std::vector<Name> columns;
    std::vector<SourceRange> columnOrigins;
    SourceRange origin;
  };
  struct Grantee {
    std::optional<Name> name = {}; // An absent name represents PUBLIC.
    SourceRange origin;
  };
  std::optional<OraclePrivilegeTarget> targetKind = {};
  Qualified target;
  SourceRange targetOrigin;
  std::vector<Item> items;
  std::vector<Grantee> grantees;
  OraclePrivilegeDelegation delegation = OraclePrivilegeDelegation::None;
  OraclePrivilegeContainer container = OraclePrivilegeContainer::Default;
  bool hierarchy = false, cascadeConstraints = false, force = false;
};
enum class SqlServerIndexAction { Rebuild, Reorganize, Disable, Set, Resume, Pause, Abort };
enum class SqlServerIndexOptionKind {
  PadIndex, FillFactor, SortInTempdb, IgnoreDupKey, StatisticsNoRecompute, StatisticsIncremental,
  Online, Resumable, MaxDuration, AllowRowLocks, AllowPageLocks, MaxDop, DataCompression,
  XmlCompression, LobCompaction, CompressAllRowGroups, OptimizeForSequentialKey, CompressionDelay,
  WaitAtLowPriority
};
enum class SqlServerIndexCompression { None, Row, Page, Columnstore, ColumnstoreArchive };
enum class SqlServerIndexWaitAbort { None, Self, Blockers };
struct SqlServerIndexWait {
  unsigned duration = 0;
  bool minutes = false;
  SqlServerIndexWaitAbort abort = SqlServerIndexWaitAbort::None;
};
struct SqlServerIndexOption {
  SqlServerIndexOptionKind kind = SqlServerIndexOptionKind::PadIndex;
  std::variant<bool, unsigned, SqlServerIndexCompression> value = false;
  bool minutes = false;
  std::optional<SqlServerIndexWait> wait;
  std::vector<std::pair<unsigned, std::optional<unsigned>>> partitions;
  SourceRange origin;
};
struct SqlServerAlterIndex {
  SqlServerIndexAction action = SqlServerIndexAction::Rebuild;
  bool allPartitions = false, resumable = false;
  ExprId partition = 0;
  std::vector<SqlServerIndexOption> options;
  SourceRange origin;
};
enum class MySqlAlterAlgorithm { Default, Copy, Inplace, Instant, Nocopy };
enum class MySqlAlterLock { Default, None, Shared, Exclusive };
struct MySqlAlterDirective {
  std::variant<MySqlAlterAlgorithm, MySqlAlterLock> value;
  SourceRange origin;
};
enum class OracleIndexParallelism { Unspecified, Serial, DefaultDegree, ExplicitDegree };
enum class OracleIndexOperation { Create, Rebuild, Rename, Attributes, Unusable, Coalesce, Monitor, Unmonitor, Enable, Disable, Drop };
enum class OracleIndexOptionKind {
  Tablespace, Reverse, Sort, Parallel, Compression, Logging, Visibility, FullIndexing, Local, Online,
  Unusable, PctFree, IniTrans, ComputeStatistics, Force
};
enum class OracleIndexCompressionMode { Disabled, Prefix, AdvancedDefault, AdvancedLow, AdvancedHigh };
struct OracleIndexCompression {
  OracleIndexCompressionMode mode;
  std::optional<unsigned> prefix;
};
struct OracleIndexParallel {
  OracleIndexParallelism mode;
  unsigned degree = 0;
};
std::string_view oracleIndexOperationName(OracleIndexOperation);
std::string_view oracleIndexOptionName(OracleIndexOptionKind);
std::string_view oracleIndexCompressionName(OracleIndexCompressionMode);
template<class Name> struct BasicOracleIndex {
  struct Option {
    OracleIndexOptionKind kind;
    std::variant<std::monostate, bool, unsigned, Name, OracleIndexParallel, OracleIndexCompression> value;
    SourceRange origin;
  };
  OracleIndexOperation operation = OracleIndexOperation::Create;
  bool bitmap = false, subpartition = false;
  std::optional<Name> partition, rename;
  std::vector<Option> options;
  SourceRange origin;
};
using OracleIndexSyntax = BasicOracleIndex<NamePart>;
using ModelOracleIndex = BasicOracleIndex<std::string>;
enum class OracleViewRestriction { ReadOnly, CheckOption };
enum class OracleViewAction { Definition, Compile, ReadOnly, ReadWrite, ModifyMaterialized, ConsiderFresh, PreserveTable };
enum class OracleMaterializedBuild { Immediate, Deferred, Prebuilt };
enum class OracleMaterializedRefresh { Fast, Complete, Force, Never };
enum class OracleRefreshTiming { Commit, Demand, Statement };
enum class OracleMaterializedIdentity { PrimaryKey, RowId };
std::string_view oracleViewActionName(OracleViewAction);
std::string_view oracleMaterializedBuildName(OracleMaterializedBuild);
std::string_view oracleMaterializedRefreshName(OracleMaterializedRefresh);
std::string_view oracleRefreshTimingName(OracleRefreshTiming);
template<class Name> struct BasicOracleView {
  OracleViewAction action = OracleViewAction::Definition;
  std::optional<bool> force, editionable, bequeathCurrentUser;
  bool editioning = false;
  std::optional<OracleViewRestriction> restriction;
  std::optional<Name> constraint;
  std::optional<OracleMaterializedBuild> build;
  std::optional<Name> tablespace;
  std::optional<bool> reducedPrecision, usingIndex, queryRewrite;
  bool refreshClause = false;
  std::optional<OracleMaterializedRefresh> refresh;
  std::optional<OracleRefreshTiming> timing;
  std::optional<OracleMaterializedIdentity> refreshIdentity;
  // FORCE permits these source-binding failures and creates an invalid view.
  std::vector<Diagnostic> deferredDiagnostics;
  SourceRange origin;
};
using OracleViewSyntax = BasicOracleView<NamePart>;
using ModelOracleView = BasicOracleView<std::string>;

template <class Name, class Qualified> struct BasicOracleDomainIndex {
  struct Partition {
    Name name;
    std::optional<std::string> parameters = {};
    SourceRange origin;
  };
  struct OrderColumn {
    ExprId column = 0;
    bool descending = false;
  };
  Qualified type;
  std::optional<std::string> parameters = {};
  std::vector<Partition> partitions;
  std::vector<ExprId> filterColumns;
  std::vector<OrderColumn> orderColumns;
  OracleIndexParallelism parallelism = OracleIndexParallelism::Unspecified;
  unsigned degree = 0;
  bool local = false, online = false, unusable = false;
  SourceRange origin;
};
enum class OraclePartitionMethod { Range, List, Hash, System, Unpartitioned };
std::string_view oraclePartitionMethodName(OraclePartitionMethod);
struct OraclePartitionBound {
  ExprId expression = 0;
  bool maximum = false;
  SourceRange origin;
};
template<class Name> struct OraclePartitionQuantity {
  std::uint32_t count = 0;
  std::vector<Name> tablespaces;
};
template<class Name> struct OraclePartitionDescriptor {
  std::optional<Name> name, tablespace;
  std::vector<std::vector<OraclePartitionBound>> bounds;
  bool defaultPartition = false, groupedValues = false, rangeUpperBound = false;
  SourceRange origin;
};
template<class Name> struct OracleTablePartitionDescriptor : OraclePartitionDescriptor<Name> {
  std::optional<OraclePartitionQuantity<Name>> subpartitionQuantity;
  std::vector<OraclePartitionDescriptor<Name>> subpartitions;
};
template<class Name> struct OraclePartitionKey {
  OraclePartitionMethod method = OraclePartitionMethod::Range;
  std::vector<Name> columns;
  SourceRange origin;
};
template<class Name> struct BasicOraclePartitionSpec {
  OraclePartitionKey<Name> key;
  std::optional<OraclePartitionKey<Name>> subpartitionKey;
  ExprId interval = 0;
  bool automaticList = false, subpartitionQuantityIsTemplate = false;
  std::vector<Name> tablespaces;
  std::optional<OraclePartitionQuantity<Name>> quantity, subpartitionQuantity;
  std::vector<OraclePartitionDescriptor<Name>> subpartitionTemplate;
  std::vector<OracleTablePartitionDescriptor<Name>> partitions;
  std::optional<bool> rowMovement;
  SourceRange origin;
};
enum class OraclePartitionOperationKind { Add, Drop, Truncate, Exchange, Rename, Move, Split, Merge, Coalesce };
std::string_view oraclePartitionOperationName(OraclePartitionOperationKind);
enum class OraclePartitionStorage { Default, Drop, DropAll, Reuse };
enum class OraclePartitionIndexes { Default, All, Global };
enum class OraclePartitionSplitKind { At, List, Into };
template<class Name> struct OraclePartitionTarget {
  std::optional<Name> name;
  std::vector<OraclePartitionBound> keyValues;
  SourceRange origin;
};
template<class Name, class Qualified> struct BasicOraclePartitionOperation {
  OraclePartitionOperationKind kind = OraclePartitionOperationKind::Drop;
  OraclePartitionStorage storage = OraclePartitionStorage::Default;
  OraclePartitionIndexes indexes = OraclePartitionIndexes::Default;
  OraclePartitionSplitKind splitKind = OraclePartitionSplitKind::At;
  std::optional<OraclePartitionMethod> addMethod;
  std::optional<Name> renamed, tablespace;
  std::optional<bool> includeIndexes, validate;
  std::optional<std::uint32_t> parallel;
  Qualified exchangeTable;
  std::vector<OraclePartitionTarget<Name>> targets;
  std::vector<OraclePartitionDescriptor<Name>> definitions;
  std::vector<std::vector<OraclePartitionBound>> splitValues;
  bool subpartition = false, plural = false, mergeThrough = false, splitGroupedValues = false;
  bool cascade = false, online = false;
  SourceRange origin;
};
struct PgRefreshMaterializedViewOptions {
  bool concurrently = false;
  std::optional<bool> withData;
  SourceRange origin;
};
enum class PgPartitionStrategy { Range, List, Hash, Unpartitioned };
std::string_view pgPartitionStrategyName(PgPartitionStrategy);
template <class Name, class Qualified> struct BasicPgPartitionSpec {
  struct Key {
    std::optional<Name> column;
    ExprId expression = 0;
    Qualified collation, operatorClass;
    SourceRange origin;
  };
  PgPartitionStrategy strategy = PgPartitionStrategy::Range;
  std::vector<Key> keys;
  SourceRange origin;
};
enum class PgPartitionLinkAction { CreateChild, Attach, Detach, DetachConcurrently, FinalizeDetach };
enum class PgPartitionBoundKind { Default, List, Range, Hash };
enum class PgPartitionDatumKind { Expression, Minimum, Maximum };
struct PgPartitionDatum {
  PgPartitionDatumKind kind = PgPartitionDatumKind::Expression;
  ExprId expression = 0;
  SourceRange origin;
};
struct PgPartitionBounds {
  PgPartitionBoundKind kind = PgPartitionBoundKind::Default;
  std::vector<PgPartitionDatum> lower, upper;
  std::uint32_t modulus = 0, remainder = 0;
  SourceRange origin;
};
template<class Qualified> struct BasicPgPartitionLink {
  PgPartitionLinkAction action = PgPartitionLinkAction::CreateChild;
  Qualified relation;
  SourceRange relationOrigin;
  std::optional<PgPartitionBounds> bounds;
  std::optional<SourceRange> polarSkipConstraintValidation;
};
template<class Name, class Qualified> struct BasicDuckDbMacro {
  struct Parameter {
    Name name;
    SourceRange origin;
    std::optional<BasicTypeSpec<Qualified>> type;
    ExprId defaultValue = 0;
  };
  std::vector<Parameter> parameters;
  bool table = false;
  bool functionKeyword = false;
};
struct PostgresEnumLabel {
  std::string value;
  SourceRange origin;
};
enum class PgTypeAttributeAction { Add, Drop, Retype, Rename };
template<class Name, class Qualified> struct BasicPgTypeAttributeAlter {
  PgTypeAttributeAction action;
  Name attribute;
  std::optional<Name> newName;
  std::optional<BasicTypeSpec<Qualified>> type;
  Qualified collation;
  DropBehavior behavior = DropBehavior::Default;
  bool ifExists = false;
  SourceRange origin, attributeOrigin;
};
enum class PgEnumValueAction { Append, InsertBefore, InsertAfter, Rename };
struct PgEnumAlter {
  PgEnumValueAction action;
  PostgresEnumLabel label; // New label.
  std::optional<PostgresEnumLabel> existing;
  bool ifNotExists = false;
};
template<class Name> struct PgTypeRename { Name newName; };
template<class Name> struct PgTypeSetSchema { Name schema; };
template<class Name, class Qualified>
using BasicPgTypeAlter = std::variant<PgTypeRename<Name>, PgTypeSetSchema<Name>,
    BasicPgRoleReference<Name>, std::vector<BasicPgTypeAttributeAlter<Name, Qualified>>, PgEnumAlter>;
enum class TrinoPrincipalKind { Unspecified, User, Role };
enum class TrinoViewSecurity { Definer, Invoker };
enum class TrinoStaleViewAction { Inline, Fail };
template<class Name> struct BasicTrinoProperty {
  Name name;
  ExprId value = 0; // DEFAULT when no expression is written.
  SourceRange origin;
};
template<class Name> struct BasicAthenaUnload {
  std::string destination;
  SourceRange destinationOrigin, origin;
  std::vector<BasicTrinoProperty<Name>> properties;
};
struct AthenaTextProperty {
  std::string key, value;
  SourceRange origin, valueOrigin;
};
enum class AthenaRowFormat { Default, Delimited, Serde };
enum class AthenaTransformKind { Identity, Year, Month, Day, Hour, Bucket, Truncate };
template<class Name> struct BasicAthenaTable {
  struct Partition {
    Name column;
    AthenaTransformKind transform = AthenaTransformKind::Identity;
    std::optional<std::uint32_t> width;
    SourceRange origin;
  };
  bool external = false;
  std::size_t dataColumns = 0;
  std::vector<Partition> partitions;
  std::vector<Name> bucketColumns;
  std::optional<std::uint32_t> bucketCount;
  AthenaRowFormat rowFormat = AthenaRowFormat::Default;
  std::optional<std::string> serde, storageFormat, inputFormat, outputFormat, location;
  std::vector<AthenaTextProperty> delimiters, serdeProperties, tableProperties;
  SourceRange origin, locationOrigin;
};
enum class AthenaPartitionAction { Add, Drop, Repair };
template<class Name> struct BasicAthenaPartitionChange {
  struct Key {
    Name column;
    ExprId value = 0;
    SourceRange origin;
  };
  struct Partition {
    std::vector<Key> keys;
    std::optional<std::string> location;
    SourceRange origin, locationOrigin;
  };
  AthenaPartitionAction action = AthenaPartitionAction::Add;
  bool guarded = false;
  std::vector<Partition> partitions;
  SourceRange origin;
};
struct AthenaCatalogLayout {
  bool iceberg = false;
  std::vector<std::string> partitionColumns;
};
template<class Qualified> struct BasicTrinoTableLike {
  Qualified table;
  std::size_t beforeColumn = 0;
  std::optional<bool> including;
  SourceRange origin;
};
template<class Name, class Qualified> struct BasicTrinoDdl {
  struct Principal {
    TrinoPrincipalKind kind = TrinoPrincipalKind::Unspecified;
    Name name;
  };
  std::optional<Principal> authorization;
  std::optional<TrinoViewSecurity> viewSecurity;
  ExprId gracePeriod = 0;
  std::optional<TrinoStaleViewAction> whenStale;
  std::optional<bool> withData;
  std::vector<BasicTrinoProperty<Name>> properties;
  std::vector<std::pair<std::size_t, std::vector<BasicTrinoProperty<Name>>>> columnProperties;
  std::vector<BasicTrinoTableLike<Qualified>> likes;
};
template <class Qualified> struct BasicTableGroupMember {
  Qualified table;
  SourceRange origin;
};
template <class Name> struct BasicSqlServerLocalIndex {
  struct Column {
    Name name;
    std::optional<bool> descending;
    SourceRange origin;
  };
  Name name;
  PrimaryKeyClustering clustering = PrimaryKeyClustering::Unspecified;
  bool unique = false, explicitKeys = true;
  std::optional<std::size_t> inlineColumn; // Ordinal in the owning table definition.
  std::vector<Column> keys, included;
  std::optional<SqlServerHashBuckets> hashBuckets = {};
  SourceRange origin, nameOrigin;
};
struct SqlServerMemoryOptimization {
  bool enabled = false;
  SourceRange origin;
};
struct TimescaleContinuousAggregate {
  std::optional<bool> materializedOnly;
  std::optional<bool> createGroupIndexes;
  SourceRange origin;
};
enum class RedshiftDistribution { Auto, Even, Key, All };
enum class RedshiftSortStyle { Auto, Compound, Interleaved };
template <class Name> struct BasicRedshiftLayout {
  std::optional<RedshiftDistribution> distribution;
  std::optional<RedshiftSortStyle> sortStyle;
  std::optional<Name> distributionKey;
  std::vector<Name> sortKeys;
  std::optional<bool> backup;
  bool automaticEncoding = false;
  SourceRange origin;
};
template <class Qualified> struct BasicSpannerInterleave {
  Qualified parent;
  bool enforceParent = false;
  std::optional<ReferenceAction> onDelete;
  SourceRange origin;
};
enum class SpannerTtlAction { Create, Add, Alter, Drop };
enum class SpannerStreamAction { Create, Drop, SetTracking, DropTracking, SetOptions, ResetOptions };
enum class SpannerStreamTracking { None, All, Tables };
enum class SpannerStreamOptionKind {
  RetentionPeriod, ValueCaptureType, ExcludeTtlDeletes, ExcludeInsert, ExcludeUpdate, ExcludeDelete, AllowTxnExclusion
};
enum class SpannerStreamCapture { OldAndNewValues, NewRow, NewValues, NewRowAndOldValues };
struct SpannerStreamDuration {
  std::string spelling;
  std::uint32_t seconds = 0;
};
struct SpannerStreamOption {
  SpannerStreamOptionKind kind = SpannerStreamOptionKind::RetentionPeriod;
  std::variant<std::monostate, SpannerStreamDuration, SpannerStreamCapture, bool> value;
  SourceRange origin;
};
template<class Name, class Qualified> struct BasicSpannerStream {
  struct Target {
    Qualified table;
    std::optional<std::vector<Name>> columns;
    SourceRange origin;
  };
  SpannerStreamAction action = SpannerStreamAction::Create;
  SpannerStreamTracking tracking = SpannerStreamTracking::None;
  Qualified name;
  std::vector<Target> targets;
  std::vector<SpannerStreamOption> options;
  bool guarded = false;
  SourceRange origin;
};
using SpannerStreamSyntax = BasicSpannerStream<NamePart, QualifiedName>;
using ModelSpannerStream = BasicSpannerStream<std::string, std::vector<std::string>>;
struct SpannerViewReference {
  std::string database, schema, relation;
  std::vector<std::string> columns, projectedColumns;
  SourceRange origin;
};
enum class SpannerViewSecurityMode { Invoker, Definer };
struct SpannerViewSecurity {
  SpannerViewSecurityMode mode = SpannerViewSecurityMode::Invoker;
  bool explicitClause = false;
  std::optional<bool> postgresInvokerOption;
  SourceRange origin;
};
template<class Name> struct BasicSpannerTtl {
  SpannerTtlAction action = SpannerTtlAction::Create;
  std::optional<Name> column;
  std::string interval;
  std::optional<std::int64_t> days;
  SourceRange origin, columnOrigin, intervalOrigin;
};
enum class LakehouseTransform { Identity, Year, Month, Day, Hour, Bucket, Truncate };
enum class LakehouseClustering { Linear, Hilbert };
template <class Name> struct BasicLakehousePartition {
  Name column;
  LakehouseTransform transform = LakehouseTransform::Identity;
  std::optional<std::uint32_t> size;
  SourceRange origin;
};
template <class Name> struct BasicLakehouseLayout {
  std::vector<BasicLakehousePartition<Name>> partitions;
  std::vector<Name> localSort;
  std::vector<ExprId> clustering, partitionExpressions;
  std::optional<LakehouseClustering> clusteringMethod;
  std::string fileFormat;
  std::optional<std::string> location;
  SourceRange origin;
};
enum class HanaTableStore { Row, Column };
enum class HanaLoadUnit { Default, Column, Page };
struct HanaTableStorage {
  std::optional<HanaTableStore> store;
  std::optional<HanaLoadUnit> loadUnit;
};
struct PhoenixTableLayout {
  std::optional<std::uint64_t> saltBuckets;
  std::optional<bool> immutableRows;
  std::vector<ExprId> splitPoints;
  SourceRange origin;
};
enum class QuestDbPartition { None, Hour, Day, Week, Month, Year };
template <class Name> struct BasicQuestDbTable {
  std::optional<Name> timestamp;
  std::optional<QuestDbPartition> partition;
  SourceRange partitionRange;
};
enum class TeradataPrimaryIndex { None, NonUnique, Unique };
enum class MppPlacement { Hash, Random, Replicated, Modulo };
template<class Name> struct BasicYellowbrickLayout {
  struct Partition {
    Name column;
    std::optional<std::uint64_t> buckets;
    ExprId start = 0, end = 0, step = 0;
    bool outside = false, nulls = false;
    SourceRange origin;
  };
  std::optional<MppPlacement> placement;
  std::optional<Name> distributionColumn;
  std::vector<Name> orderColumns;
  bool clustered = false;
  std::optional<bool> withData;
  std::vector<Partition> partitions;
  SourceRange distributionOrigin, orderOrigin, partitionOrigin;
};
enum class RisingWaveEmit { OnUpdate, OnWindowClose };
template <class Name> struct BasicRisingWaveWatermark {
  Name column;
  ExprId expression = 0;
  bool withTtl = false;
  SourceRange columnOrigin, origin;
};
template <class Name> struct BasicMaterializeView {
  std::optional<Name> cluster;
  struct Column {
    Name name;
    SourceRange origin;
  };
  std::vector<Column> assertNotNull, partitionBy;
};
template <class Name, class Qualified> struct BasicMppTableStorage {
  struct ColumnEncoding { Name column; MppColumnEncoding encoding; };
  Qualified accessMethod;
  std::optional<MppStorageOrientation> orientation;
  std::optional<bool> appendOptimized, checksum;
  std::optional<MppColumnEncoding> encoding;
  std::vector<ColumnEncoding> columnEncodings;
  std::vector<typename ConflictTarget<Qualified>::Option> relOptions;
  SourceRange origin;
};
enum class TeradataCtasStatistics { Default, Omit, Copy, EmptyHistograms };
struct TeradataCtas {
  bool tableSource = false;
  TeradataCtasStatistics statistics = TeradataCtasStatistics::Default;
  SourceRange origin, sourceOrigin, dataOrigin, statisticsOrigin;
};
template <class Name> struct BasicMppTableLayout {
  std::vector<Name> distributionColumns, partitionColumns, sortColumns;
  ExprId segmentation = 0;
  bool replicated = false;
  std::optional<TeradataPrimaryIndex> primaryIndex;
  std::optional<MppPlacement> placement;
  std::optional<Name> targetGroup;
  std::vector<Name> targetNodes;
  std::vector<std::vector<Name>> distributionOperatorClasses;
  std::optional<Name> primaryIndexName;
  SourceRange origin;
};
template <class Name> struct BasicTdengineSubtable {
  std::vector<Name> columns;
  std::vector<ExprId> values;
  SourceRange origin;
};
enum class IoTDbTtlKind { Default, Milliseconds };
struct IoTDbTtl {
  IoTDbTtlKind kind = IoTDbTtlKind::Default;
  std::uint64_t milliseconds = 0;
  SourceRange origin;
};
struct IgniteCacheOption {
  std::string name, value;
  SourceRange origin;
};
template <class Name> struct BasicIgniteTable {
  std::vector<IgniteCacheOption> cacheOptions;
  std::vector<Name> colocation;
  std::vector<SourceRange> colocationOrigins;
  std::optional<Name> zone;
  std::optional<std::string> storageProfile;
};
enum class IgniteSecondaryIndexKind { Sorted, Hash, Spatial };
struct IgniteSecondaryIndex {
  IgniteSecondaryIndexKind kind = IgniteSecondaryIndexKind::Sorted;
  std::optional<std::uint32_t> inlineSize, parallel;
  SourceRange origin;
};
enum class IgniteZoneParameter { Partitions, Replicas, NodesFilter, ScaleUp, ScaleDown, Consistency, Quorum };
enum class IgniteZoneKeywordValue { All, Off };
const char *igniteZoneParameterName(IgniteZoneParameter);
struct IgniteZoneOption {
  IgniteZoneParameter kind;
  std::variant<std::int64_t, std::string, IgniteZoneKeywordValue> value;
  SourceRange origin;
};
struct IgniteStorageProfile {
  std::string name;
  SourceRange origin;
};
template <class Name> struct BasicIgniteZone {
  std::vector<IgniteZoneOption> options;
  std::vector<IgniteStorageProfile> storageProfiles;
  std::optional<Name> renameTo;
  bool makeDefault = false, legacySyntax = false;
  SourceRange origin;
};
enum class HsqlTableStorage { Memory, Cached, Text };
struct DerbyTemporaryTable {
  // Both clauses delete rows by default. The optional commit value records an explicit clause.
  std::optional<bool> preserveRowsOnCommit;
  bool explicitRollback = false;
  SourceRange origin;
};
enum class YashanTableOrganization { Heap, Tac, Lsc };
enum class YashanMaintenance { Transform, Compact, BuildAc, Mcol };
struct YashanMaintenanceOption {
  YashanMaintenance action;
  bool enable;
  SourceRange origin;
};
template <class Name> struct BasicYashanTable {
  std::optional<YashanTableOrganization> organization;
  SourceRange organizationOrigin;
  std::vector<Name> sortColumns;
  std::vector<SourceRange> sortColumnOrigins;
  std::optional<bool> sortDescending, sortNullsFirst;
  bool sortScol = false;
  SourceRange sortOrigin;
  std::vector<YashanMaintenanceOption> maintenance;
};
enum class KwDbRetentionUnit { Second, Minute, Hour, Day, Week, Month, Year };
struct KwDbRetention {
  std::uint64_t amount;
  KwDbRetentionUnit unit;
  SourceRange origin;
};
struct KwDbTimeSeriesDatabase {
  std::optional<KwDbRetention> retention, partitionInterval;
  SourceRange origin;
};
template <class Name, class Qualified> struct BasicKwDbTimeSeriesTable {
  std::vector<BasicColumnSpec<Name, Qualified>> tags;
  std::vector<Name> primaryTags;
  std::vector<SourceRange> primaryTagOrigins;
  std::optional<KwDbRetention> retention;
  std::optional<std::uint64_t> hashSize;
  SourceRange origin;
};
enum class ShardPlacement { Default, Hash, Broadcast, Single, Shard };
template <class Name> struct BasicShardLayout {
  ShardPlacement placement = ShardPlacement::Default;
  std::optional<Name> key, group;
  SourceRange origin, keyOrigin;
};
template <class Name> struct BasicDrdsPartitionRule {
  std::string algorithm;
  std::vector<Name> columns;
  std::vector<SourceRange> columnOrigins;
  std::optional<std::uint64_t> argument;
  SourceRange origin;
};
template <class Name> struct BasicDrdsLayout {
  std::optional<BasicDrdsPartitionRule<Name>> database, table;
  std::optional<std::uint64_t> tablePartitions;
  std::optional<std::string> locality;
};
template <class Name> struct BasicSingleStoreKey {
  std::optional<Name> name;
  std::vector<Name> columns;
  std::vector<SourceRange> columnOrigins;
  std::vector<std::optional<bool>> descending;
  std::optional<TableIndexMethod> method;
  bool metadataOnly = false;
  SourceRange origin;
};
enum class SingleStoreTableOptionKind { Cardinality, Histogram, Sampling, SqlMode };
struct SingleStoreTableOption {
  SingleStoreTableOptionKind kind;
  std::string value;
  SourceRange origin;
};
template <class Name> struct BasicSingleStoreLayout {
  bool rowstore = false, reference = false;
  SourceRange prefix;
  std::optional<BasicSingleStoreKey<Name>> shard, sort;
  std::optional<Name> columnGroupName;
  std::optional<SourceRange> columnGroup;
  std::vector<SingleStoreTableOption> options;
};
enum class DrillCommandKind { Use, ShowFiles, ShowTables, ShowSchemas, Quoting };
template <class Qualified> struct BasicDrillCommand {
  DrillCommandKind kind = DrillCommandKind::Use;
  Qualified workspace;
  std::optional<std::string> pattern;
  SourceRange origin;
  std::optional<DrillQuotingChange> quoting;
};
enum class FireboltTableKind { Fact, Dimension };
enum class FireboltPrimaryIndexAction { None, Define, Replace, Drop };
struct FireboltTableOption {
  std::string name;
  ExprId expression = 0;
  SourceRange origin;
};
template <class Name> struct BasicFireboltTable {
  FireboltTableKind kind = FireboltTableKind::Fact;
  std::optional<SourceRange> kindOrigin;
  FireboltPrimaryIndexAction primaryIndexAction = FireboltPrimaryIndexAction::None;
  bool clone = false;
  std::vector<Name> primaryIndex;
  std::vector<SourceRange> primaryOrigins;
  std::vector<ExprId> partitions;
  std::vector<FireboltTableOption> options;
  std::optional<SourceRange> primaryOrigin, partitionOrigin, optionsOrigin;
};
enum class SynapseDistribution { Default, RoundRobin, Hash, Replicate };
enum class SynapseStorage { Default, Heap, ClusteredIndex, Columnstore };
template <class Name> struct BasicSynapseIndexKey {
  Name column;
  std::optional<bool> descending;
  SourceRange origin;
};
template <class Name> struct BasicSynapsePartition {
  Name column;
  bool right = false;
  std::vector<ExprId> boundaries;
  SourceRange columnOrigin, origin;
};
template <class Name> struct BasicSynapseTable {
  SynapseDistribution distribution = SynapseDistribution::Default;
  SynapseStorage storage = SynapseStorage::Default;
  std::vector<Name> distributionKeys;
  std::vector<SourceRange> distributionOrigins;
  std::vector<BasicSynapseIndexKey<Name>> indexKeys;
  std::optional<BasicSynapsePartition<Name>> partition;
  std::optional<std::uint32_t> maxDop;
  std::optional<SourceRange> maxDopOrigin;
  SourceRange origin;
};
enum class FabricWarehouseTableStorage { Warehouse, LocalTemporary, DistributedTemporary };
template<class Name> struct BasicFabricWarehouseTable {
  FabricWarehouseTableStorage storage = FabricWarehouseTableStorage::Warehouse;
  std::vector<Name> clusteringColumns;
  std::vector<SourceRange> clusteringOrigins;
  SourceRange options;
  std::optional<SourceRange> selectInto;
};
enum class SqlServerBulkSource { ServerPath, StorageUri, ExternalDataSource };
enum class SqlServerBulkFormat { Text, Csv, Parquet };
enum class SqlServerBulkOptionKind {
  DataSource, CodePage, DataFileType, RowTerminator, FieldTerminator, Format, FieldQuote,
  FirstRow, LastRow, FormatFile, FormatFileDataSource, MaxErrors, ErrorFile, ErrorFileDataSource,
  KeepIdentity, KeepNulls, FireTriggers, CheckConstraints, TableLock, Order, RowsPerBatch,
  KilobytesPerBatch, BatchSize
};
const char *sqlServerBulkOptionName(SqlServerBulkOptionKind);

template<class Name> struct BasicSqlServerBulkOrder {
  Name column;
  bool descending = false;
  SourceRange origin;
};
template<class Name> struct BasicSqlServerBulkOption {
  SqlServerBulkOptionKind kind;
  std::variant<bool, std::uint64_t, std::string, SqlServerBulkFormat, SourceRange,
               std::vector<BasicSqlServerBulkOrder<Name>>> value;
  bool ignored = false;
  SourceRange origin;
};
template<class Name> struct BasicSqlServerBulkInsert {
  SqlServerBulkSource sourceKind = SqlServerBulkSource::ServerPath;
  SqlServerBulkFormat format = SqlServerBulkFormat::Text;
  SourceRange sourceLocation;
  std::vector<BasicSqlServerBulkOption<Name>> options;
};

enum class FabricCopyFormat { Csv, JsonLines, Parquet };
enum class FabricCopySourceKind { AzureBlob, AzureDataLake, OneLake };
enum class FabricCopyAuthentication { SharedAccessSignature, StorageAccountKey, WorkspaceIdentity };
enum class FabricCopyOptionKind {
  FileType, Credential, ErrorFile, ErrorFileCredential, MaxErrors, Compression,
  FieldQuote, FieldTerminator, RowTerminator, FirstRow, DateFormat, Encoding,
  ParserVersion, MatchColumnCount, IdentityInsert
};
struct FabricCopySource {
  FabricCopySourceKind kind;
  SourceRange origin; // Locations can contain credentials, so the model retains only their ranges.
};
struct FabricCopyOption {
  FabricCopyOptionKind kind;
  std::variant<FabricCopyFormat, FabricCopyAuthentication, std::uint64_t, std::string, bool, SourceRange> value;
  SourceRange origin;
};
const char *fabricCopyOptionName(FabricCopyOptionKind);

template <class Name> struct BasicFabricCopyMapping {
  Name target;
  ExprId defaultValue = 0;
  std::variant<std::monostate, std::uint64_t, std::string> sourceField;
  SourceRange origin;
};
template <class Name> struct BasicFabricCopy {
  FabricCopyFormat format = FabricCopyFormat::Csv;
  std::vector<FabricCopySource> sources;
  std::vector<BasicFabricCopyMapping<Name>> columns;
  std::vector<FabricCopyOption> options;
};

struct FabricWarehouseSnapshot {
  std::string utcTimestamp;
  SourceRange origin, timestampOrigin;
};
struct FabricWarehouseOrderAll {
  std::optional<bool> descending;
  SourceRange origin;
};
struct FabricWarehouseKey {
  ConstraintKind kind;
  std::string name;
  std::vector<std::string> columns, referencedTable, referencedColumns;
};
struct FabricWarehouseTableCatalog {
  BasicFabricWarehouseTable<std::string> layout;
  std::optional<std::string> identity;
  std::vector<FabricWarehouseKey> advisoryKeys;
  bool keysComplete = false;
};
struct SynapseCompatibility {
  std::uint16_t level = 0; // AUTO is stored as zero in the server catalog.
  SourceRange origin;
};
struct PinotTableProperty {
  std::string key, value;
  SourceRange origin, valueOrigin;
};
struct PinotTableSyntax {
  std::optional<PinotTableType> type;
  bool externalOptions = false;
  std::vector<PinotTableProperty> properties;
};
template <class Name> struct BasicDrillTable {
  std::vector<Name> partitions;
  std::vector<SourceRange> partitionOrigins;
};
template <class Qualified> struct BasicYdbDeclaration {
  std::string name;
  BasicTypeSpec<Qualified> type;
  bool optional = false;
  SourceRange origin, nameOrigin;
};
enum class YdbStorage { Row, Column };
enum class YdbTtlUnit { Seconds, Milliseconds, Microseconds, Nanoseconds };
struct YdbTableSetting {
  std::string name, value;
  std::optional<std::uint64_t> integer;
  std::optional<bool> enabled;
  bool reset = false;
  ExprId expression = 0;
  SourceRange origin;
};
template <class Qualified> struct BasicYdbTtlTier {
  std::string duration;
  std::optional<std::uint64_t> microseconds;
  Qualified externalSource;
  SourceRange origin;
};
template <class Name, class Qualified> struct BasicYdbTtl {
  Name column;
  std::vector<BasicYdbTtlTier<Qualified>> tiers;
  std::optional<YdbTtlUnit> unit;
  SourceRange origin, columnOrigin;
};
template <class Name, class Qualified> struct BasicYdbTable {
  std::optional<YdbStorage> storage;
  std::vector<Name> partitions;
  std::vector<SourceRange> partitionOrigins;
  std::vector<YdbTableSetting> settings;
  std::optional<SourceRange> settingsOrigin;
  std::optional<BasicYdbTtl<Name, Qualified>> ttl;
  bool resetTtl = false;
};
template <class Name> struct BasicCrateColumnPath {
  Name column;
  std::vector<std::string> fields;
  SourceRange origin;
};
template <class Name> struct BasicCrateFullText {
  Name name;
  std::vector<BasicCrateColumnPath<Name>> columns;
  std::optional<std::string> analyzer;
  SourceRange nameOrigin, origin;
};
struct CrateTableSetting {
  std::string name;
  ExprId expression = 0;
  bool reset = false;
  SourceRange origin;
};
template <class Name> struct BasicCrateTable {
  std::vector<BasicCrateColumnPath<Name>> partitions;
  std::optional<BasicCrateColumnPath<Name>> routing;
  std::optional<std::uint64_t> shards;
  std::optional<SourceRange> clusterOrigin, settingsOrigin;
  std::vector<BasicCrateFullText<Name>> fullTextIndexes;
  std::vector<CrateTableSetting> settings;
};
enum class MonetDbTableKind { Regular, Merge, Replica };
enum class MonetDbIndexKind { Declared, Imprints, Ordered };
enum class MonetDbAccessMode { ReadWrite, ReadOnly, InsertOnly };
struct MonetDbIndexSyntax {
  MonetDbIndexKind kind = MonetDbIndexKind::Declared;
  // A written UNIQUE marker does not create a SQL uniqueness constraint.
  bool uniqueSpelling = false;
  SourceRange origin, tableOrigin;
};
struct MonetDbTableAccess {
  MonetDbAccessMode mode;
  SourceRange origin;
};
enum class MonetDbPartitionStrategy { None, Range, Values };
enum class MonetDbPartitionBound { None, Range, Values, NullOnly };
enum class MonetDbTableAction { Add, Set, Drop };
struct MonetDbTableLayout {
  MonetDbTableKind kind = MonetDbTableKind::Regular;
  MonetDbPartitionStrategy strategy = MonetDbPartitionStrategy::None;
  ExprId key = 0;
  bool namedColumn = false;
  SourceRange origin;
};
template <class Qualified> struct BasicMonetDbTableLink {
  MonetDbTableAction action = MonetDbTableAction::Add;
  Qualified relation;
  MonetDbPartitionBound bound = MonetDbPartitionBound::None;
  ExprId lower = 0, upper = 0;
  std::vector<ExprId> values;
  bool withNullValues = false, cascade = false, restrict = false;
  SourceRange origin, relationOrigin;
};
enum class HologresPropertyKind {
  Other, Orientation, Distribution, Clustering, EventTime, Bitmap, Dictionary, TableGroup, Ttl, StorageMode
};
enum class HologresColumnMode { Default, Ascending, Descending, On, Off, Auto };
enum class HologresOrientation { Row, Column, Hybrid };
struct HologresPropertyColumn {
  std::string name;
  HologresColumnMode mode = HologresColumnMode::Default;
};
struct HologresProperty {
  HologresPropertyKind kind = HologresPropertyKind::Other;
  std::string name, value;
  SourceRange origin, valueOrigin;
  std::vector<HologresPropertyColumn> columns;
  std::optional<HologresOrientation> orientation;
  std::optional<std::uint64_t> ttlSeconds;
};
enum class PolarDbXDatabaseMode { Auto, Drds };
struct PolarDbXDatabaseOptions {
  std::optional<PolarDbXDatabaseMode> mode;
  std::optional<bool> defaultSingle;
  std::optional<std::string> locality;
  SourceRange modeOrigin, defaultSingleOrigin, localityOrigin;
};
enum class PolarDbXIndexKind { Local, Global, Clustered };
template <class Name> struct BasicPolarDbXIndex {
  PolarDbXIndexKind kind = PolarDbXIndexKind::Local;
  std::vector<Name> coveringColumns;
  std::vector<SourceRange> coveringOrigins;
  std::optional<BasicTablePartition<Name>> partition;
  std::optional<BasicDrdsLayout<Name>> drds;
  SourceRange origin;
};
enum class GBase8sTableKind { Raw, Standard };
enum class GBase8sDatabaseLogging { Unbuffered, Buffered, Ansi };
enum class GBase8sLockMode { Row, Page };
template <class Name> struct BasicGBase8sFragmentEntry {
  std::optional<Name> name;
  Name dbspace;
  ExprId predicate = 0;
  bool remainder = false;
  SourceRange origin;
};
template <class Name> struct BasicGBase8sFragmentation {
  bool roundRobin = false;
  std::vector<BasicGBase8sFragmentEntry<Name>> entries;
  SourceRange origin;
};
template <class Name> struct BasicGBase8sLayout {
  std::optional<GBase8sTableKind> tableKind;
  std::optional<GBase8sDatabaseLogging> logging;
  std::optional<bool> nlsCaseInsensitive;
  std::optional<Name> dbspace;
  std::optional<GBase8sLockMode> lockMode;
  std::optional<BasicGBase8sFragmentation<Name>> fragmentation;
};
template <class Name> struct BasicIoTDbMeasurement {
  Name name;
  std::optional<Name> alias;
  std::string type;
  std::optional<std::string> encoding, compressor;
  std::vector<std::pair<std::string, std::string>> tags, attributes;
  SourceRange origin;
};
template <class Name> struct BasicIoTDbTreeDdl {
  bool aligned = false;
  std::vector<BasicIoTDbMeasurement<Name>> measurements;
};
enum class XuguPartitionBoundary { Values, Maximum, OtherValues };
struct XuguPartitionInterval {
  std::uint64_t amount;
  IntervalUnit unit;
};
template <class Name> struct BasicXuguPartitionEntry {
  std::optional<Name> name;
  XuguPartitionBoundary boundary = XuguPartitionBoundary::Values;
  std::vector<ExprId> values;
  SourceRange origin;
};
template <class Name> struct BasicXuguPartitionLevel {
  PartitionMethod method = PartitionMethod::Hash;
  std::vector<Name> keys;
  std::vector<SourceRange> keyOrigins;
  std::vector<BasicXuguPartitionEntry<Name>> entries;
  std::optional<std::uint64_t> count;
  std::optional<XuguPartitionInterval> interval;
  SourceRange origin;
};
template <class Name> struct BasicXuguPartitionLayout {
  BasicXuguPartitionLevel<Name> primary;
  std::optional<BasicXuguPartitionLevel<Name>> secondary;
};
enum class GBase8cOrientation { Row, Column };
struct GBase8cStorage {
  std::optional<GBase8cOrientation> orientation;
  std::optional<bool> compressed;
  std::optional<std::uint64_t> fillFactor;
  SourceRange origin;
};
template <class Name> struct BasicGoldenShard {
  Name group;
  bool maximum = false;
  std::vector<ExprId> bound;
  SourceRange origin;
};
template <class Name> struct BasicGoldenDistribution {
  bool range = false;
  std::vector<Name> keys;
  std::vector<SourceRange> keyOrigins;
  std::vector<BasicGoldenShard<Name>> shards;
  SourceRange origin;
};
struct ManticoreTableOption {
  std::string name, value;
  SourceRange origin;
};
template <class Name> struct BasicManticoreQueryOption {
  Name name;
  ExprId value = 0;
  std::vector<std::pair<Name, std::uint64_t>> weights;
  SourceRange origin;
};
struct TranswarpTableProperty {
  std::string name, value;
  SourceRange origin;
};
template <class Name> struct BasicTranswarpSort {
  Name column;
  bool descending = false;
  SourceRange origin;
};
template <class Name> struct BasicTranswarpSecondaryIndex {
  Name column;
  bool add = true;
  SourceRange origin;
};
template <class Name, class Qualified> struct BasicTranswarpLayout {
  std::optional<std::string> format, location;
  bool external = false;
  std::optional<std::uint64_t> bucketCount;
  std::vector<Name> bucketColumns;
  std::vector<SourceRange> bucketColumnOrigins;
  std::vector<BasicTranswarpSort<Name>> order;
  std::vector<BasicColumnSpec<Name, Qualified>> partitionColumns;
  std::vector<TranswarpTableProperty> properties;
  std::vector<std::string> rowKey;
  SourceRange origin;
};
enum class SunDbPlacement { Cloned, Hash, Range, List, Rebalance };
enum class SunDbBoundary { Values, Maximum, Default };
template <class Name> struct BasicSunDbShard {
  Name name;
  std::optional<Name> group;
  SunDbBoundary boundary = SunDbBoundary::Values;
  std::vector<ExprId> values;
  SourceRange origin;
};
template <class Name> struct BasicSunDbLayout {
  SunDbPlacement placement = SunDbPlacement::Cloned;
  std::vector<Name> keys, groups;
  std::vector<SourceRange> keyOrigins, groupOrigins;
  std::optional<std::uint64_t> count;
  bool clusterWide = false;
  std::vector<BasicSunDbShard<Name>> shards;
  SourceRange origin;
};

enum class TableStorageOrientation { Row, Column };
struct VastbaseStorageParameter {
  std::string name;
  TokenKind kind;
  std::string value;
  SourceRange origin;
};
template<class Name> struct BasicVastbaseLayout {
  std::optional<TableStorageOrientation> orientation;
  std::optional<bool> compressed;
  std::vector<VastbaseStorageParameter> parameters;
  std::vector<Name> clusterKey;
  std::vector<SourceRange> clusterKeyOrigins;
  SourceRange clusterOrigin;
};
struct FlinkTableOption {
  std::string key, value;
  SourceRange origin;
};
template<class Name> struct BasicFlinkLayout {
  struct Watermark {
    Name column;
    ExprId expression;
    SourceRange columnOrigin;
  };
  std::optional<Watermark> watermark;
  std::vector<Name> partitionColumns;
  std::vector<SourceRange> partitionOrigins;
  std::vector<FlinkTableOption> options;
};
struct CqlOptionEntry {
  std::string name;
  Token value;
  SourceRange origin;
};
enum class CqlReplicationStrategy { Default, Simple, NetworkTopology, Local, Custom };
struct CqlReplicationPolicy {
  CqlReplicationStrategy strategy = CqlReplicationStrategy::Default;
  std::optional<std::string> className;
  std::vector<CqlOptionEntry> options;
  SourceRange origin;
};
struct CqlTabletPolicy {
  std::optional<bool> enabled;
  std::optional<std::int64_t> initial;
  SourceRange origin;
};
struct CqlKeyspaceSpec {
  std::optional<CqlReplicationPolicy> replication;
  std::optional<CqlTabletPolicy> tablets;
  std::optional<bool> durableWrites;
  SourceRange origin;
};
enum class CqlIndexSelector { Column, Keys, Values, Entries, Full };
enum class CqlIndexImplementation { Default, LocalTable, StorageAttached, Custom };
template<class Name> struct BasicCqlIndex {
  struct Target { Name column; CqlIndexSelector selector; SourceRange origin; };
  std::vector<Name> localPartition;
  std::vector<Target> targets;
  std::vector<CqlOptionEntry> options;
  std::optional<std::string> className;
  CqlIndexImplementation implementation = CqlIndexImplementation::Default;
  bool custom = false, optionsSpecified = false;
  SourceRange origin;
};
template<class Name> struct BasicCqlLayout {
  struct OrderColumn {
    Name name;
    bool descending;
    SourceRange origin;
  };
  std::vector<OrderColumn> clusteringOrder;
  std::optional<std::uint64_t> defaultTtl;
  SourceRange origin;
};
struct CqlReadOptions {
  ExprId perPartitionLimit = 0;
  bool allowFiltering = false, bypassCache = false;
};
struct CqlWriteOptions {
  ExprId ttl = 0, timestamp = 0;
  bool ifNotExists = false;
};
enum class VoltExportEvent { Insert, Delete, UpdateOld, UpdateNew };
template <class Name> struct BasicVoltRoute {
  Name target;
  bool migrate = false, topic = false;
  std::vector<VoltExportEvent> events;
  std::vector<Name> key, value;
  SourceRange origin;
};
template <class Name> struct BasicVoltTtl {
  Name column;
  std::uint64_t value = 0;
  IntervalUnit unit = IntervalUnit::Second;
  std::optional<std::uint64_t> batchSize, maxFrequency;
  SourceRange origin;
};
template <class Name> struct BasicVoltTable {
  std::optional<Name> partition;
  std::optional<SourceRange> partitionOrigin;
  std::optional<BasicVoltRoute<Name>> route;
  std::optional<BasicVoltTtl<Name>> ttl;
  bool stream = false, dropTtl = false;
  SourceRange origin;
};
struct VoltDbCatalog {
  struct Key {
    std::vector<std::string> columns;
    bool assumed = false;
  };
  std::vector<Key> keys;
  std::optional<std::string> partition;
  std::optional<bool> ttlPresent;
  bool stream = false;
};

enum class NetezzaBackup { On, Off, DataOff };
enum class NetezzaStorage { Block, Object };
enum class TimesTenDistribution { Hash, Reference, Duplicate };
struct TimesTenAgingPeriod {
  std::uint64_t amount = 0;
  IntervalUnit unit = IntervalUnit::None;
  SourceRange origin;
};
template<class Name> struct BasicTimesTenAging {
  std::optional<Name> column;
  std::optional<TimesTenAgingPeriod> lifetime, cycle;
  bool enabled = true;
};
template<class Name> struct BasicTimesTenTable {
  std::vector<Name> hashColumns, distributionColumns;
  std::optional<std::uint64_t> hashPages;
  std::optional<TimesTenDistribution> distribution;
  std::optional<Name> foreignKey;
  std::optional<BasicTimesTenAging<Name>> aging;
  SourceRange origin;
};
struct NetezzaTableOptions {
  std::optional<NetezzaBackup> backup;
  std::optional<NetezzaStorage> storage;
  std::optional<std::uint64_t> retentionDays;
  bool organizeNone = false, rowSecurity = false;
  SourceRange origin;
};

enum class AlloyDbDistance { L2, DotProduct, Cosine };
enum class AlloyDbScannMode { Auto, Manual };
enum class AlloyDbQuantizer { Flat, Sq8, Ah };
enum class AlloyDbScannOptimization { Balanced, Search };
struct AlloyDbScannIndex {
  std::optional<AlloyDbDistance> distance;
  std::optional<AlloyDbScannMode> mode;
  std::optional<AlloyDbQuantizer> quantizer;
  std::optional<AlloyDbScannOptimization> optimization;
  std::optional<std::uint64_t> dimensions, leaves, levels;
  std::optional<bool> pca, autoMaintenance;
  SourceRange origin;
};

enum class KsqlSourceKind { Stream, Table };
struct KsqlSourceCatalog {
  KsqlSourceKind kind = KsqlSourceKind::Stream;
  bool readOnly = false, derived = false;
};
struct KsqlProperty {
  std::string name;
  TokenKind valueKind;
  std::string value;
  SourceRange origin, valueOrigin;
};
struct KsqlSource : KsqlSourceCatalog {
  bool deleteTopic = false;
  std::vector<KsqlProperty> properties;
  SourceRange origin;
};

enum class SqlAnywhereTemporaryScope { Global, Local, DeclaredLocal, HashLocal };
enum class SqlAnywhereCommitRows { Delete, Preserve, NonTransactional };
struct SqlAnywhereTemporaryTable {
  SqlAnywhereTemporaryScope scope;
  std::optional<SqlAnywhereCommitRows> writtenCommit;
  bool shared = false;
  SourceRange origin;
  bool local() const { return scope != SqlAnywhereTemporaryScope::Global; }
  SqlAnywhereCommitRows commitRows() const {
    return writtenCommit.value_or(scope == SqlAnywhereTemporaryScope::HashLocal
        ? SqlAnywhereCommitRows::Preserve : SqlAnywhereCommitRows::Delete);
  }
};
enum class SapIqIndexKind { Compare, Date, DateTime, HighGroup, HighNonGroup, LowFast, Text, Time, Word };
std::string_view sapIqIndexKindName(SapIqIndexKind);
struct SapIqIndex {
  SapIqIndexKind kind = SapIqIndexKind::HighGroup;
  bool explicitKind = false;
  std::optional<std::uint64_t> notifyRows;
  std::optional<std::string> delimiters;
  std::optional<std::uint16_t> wordLimit;
  SourceRange origin;
};

enum class CouchbaseNamespaceObject : std::uint8_t { Scope, Collection };
enum class CouchbaseExistencePlacement : std::uint8_t { None, Prefix, Suffix };
template<class Name>
struct BasicCouchbaseNamespace {
  CouchbaseNamespaceObject object;
  CouchbaseExistencePlacement guard = CouchbaseExistencePlacement::None;
  std::optional<Name> nameSpace;
  ExprId options = 0;
  SourceRange nameOrigin, origin;
};
enum class CouchbaseIndexAction : std::uint8_t { Create, Build, Drop };
template<class Name>
struct BasicCouchbaseIndexRequest {
  std::variant<Name, ExprId> value;
  SourceRange origin;
};
template<class Name>
struct BasicCouchbaseIndex {
  CouchbaseIndexAction action;
  CouchbaseIndexEngine engine = CouchbaseIndexEngine::ImplicitGsi;
  CouchbaseExistencePlacement guard = CouchbaseExistencePlacement::None;
  bool primary = false, legacyDropTarget = false;
  std::optional<Name> nameSpace;
  ExprId options = 0;
  std::vector<ExprId> hashPartitionKeys;
  std::vector<BasicCouchbaseIndexRequest<Name>> build;
  std::vector<std::pair<std::size_t, SourceRange>> includeMissing;
  SourceRange origin;
};
enum class SnowflakeDynamicAction { Define, Drop, Suspend, Resume, Refresh, Rename, Set };
enum class SnowflakeDynamicRefresh { Auto, Full, Incremental, Adaptive };
enum class SnowflakeDynamicInitialize { OnCreate, OnSchedule };
struct SnowflakeDynamicLag {
  std::optional<std::uint64_t> seconds; // Empty denotes DOWNSTREAM.
  SourceRange origin;
};
template<class Name> struct BasicSnowflakeDynamicTable {
  SnowflakeDynamicAction action = SnowflakeDynamicAction::Define;
  bool transient = false, copySession = false;
  std::optional<SnowflakeDynamicLag> lag;
  std::optional<Name> warehouse, initializationWarehouse;
  std::optional<SnowflakeDynamicRefresh> refresh;
  std::optional<SnowflakeDynamicInitialize> initialize;
  std::optional<bool> schedulerEnabled;
  std::optional<std::uint64_t> retentionDays, extensionDays;
  std::vector<std::optional<std::string>> columnComments;
  SourceRange origin;
};
struct SnowflakeDynamicTableCatalog {
  std::optional<SnowflakeDynamicLag> lag;
  std::optional<std::string> warehouse;
  bool schedulerEnabled = true, suspended = false, transient = false;
};

struct EdbTableRowIds {
  bool enabled;
  std::optional<SourceRange> origin; // Omitted for a session default in the model.
};

enum class HsqlDbTemporalOperation { Define, AddPeriod, DropPeriod, EnableVersioning, DisableVersioning };
template <class Name> struct BasicHsqlDbPeriod {
  Name start, end;
  SourceRange startOrigin, endOrigin, origin;
};
template <class Name> struct BasicHsqlDbTemporal {
  HsqlDbTemporalOperation operation = HsqlDbTemporalOperation::Define;
  std::optional<BasicHsqlDbPeriod<Name>> period;
  bool versioned = false;
  DropBehavior dropBehavior = DropBehavior::Default;
  SourceRange origin, versioningOrigin;
};
struct HsqlDbTemporalCatalog {
  bool periodKnown = false;
  std::optional<BasicHsqlDbPeriod<std::string>> period;
  std::optional<bool> versioned;
};

enum class VerticaProjectionAction { Create, Drop, Rename, Enable, Disable, SetRange, RemoveRange };
enum class VerticaProjectionKind { Standard, LiveAggregate, TopK };
enum class VerticaSegmentation { Default, Hash, Unsegmented };
template<class Name> struct BasicVerticaProjection {
  struct Column {
    Name name;
    std::optional<std::string> encoding;
    std::optional<std::uint64_t> accessRank;
    std::size_t storageGroup = 0;
    SourceRange origin;
  };
  VerticaProjectionAction action = VerticaProjectionAction::Create;
  VerticaProjectionKind kind = VerticaProjectionKind::Standard;
  VerticaSegmentation segmentation = VerticaSegmentation::Default;
  std::vector<Column> columns;
  std::optional<Name> rename;
  std::optional<std::uint64_t> offset, ksafe;
  bool ksafeWritten = false;
  ExprId lower = 0, upper = 0;
  SourceRange origin;
};

struct MySqlTableStorageOption {
  std::string name;
  TokenKind kind;
  std::string value;
};
template <class Name, class Qualified> struct BasicDdl {
  std::shared_ptr<const BasicHsqlDbTemporal<Name>> hsqlDbTemporal;
  std::shared_ptr<const BasicVerticaProjection<Name>> verticaProjection;
  std::optional<EdbTableRowIds> edbTableRowIds;
  std::shared_ptr<const BasicSnowflakeDynamicTable<Name>> snowflakeDynamicTable;
  std::shared_ptr<const BasicSnowflakeClone<Qualified>> snowflakeClone;
  std::shared_ptr<const Db2iObjectOptions> db2iObject = {};
  std::shared_ptr<const Db2zTableOptions> db2zTable = {};
  std::optional<BasicDb2BusinessPeriod<Name>> db2BusinessPeriod;
  std::optional<BasicCouchbaseNamespace<Name>> couchbaseNamespace;
  std::optional<BasicCouchbaseIndex<Name>> couchbaseIndex;
  std::optional<BasicCqlLayout<Name>> cqlLayout;
  std::optional<CqlKeyspaceSpec> cqlKeyspace;
  std::optional<BasicCqlIndex<Name>> cqlIndex;
  std::optional<BasicFlinkLayout<Name>> flinkLayout;
  std::optional<BasicVastbaseLayout<Name>> vastbaseLayout;
  std::optional<BasicSunDbLayout<Name>> sunDbLayout;
  std::optional<BasicTranswarpLayout<Name, Qualified>> transwarpLayout;
  std::optional<BasicTranswarpSecondaryIndex<Name>> transwarpSecondaryIndex;
  std::optional<BasicGoldenDistribution<Name>> goldenDistribution;
  std::vector<ManticoreTableOption> manticoreTableOptions;
  bool globalIndex = false;
  std::optional<BasicXuguPartitionLayout<Name>> xuguPartitions;
  std::optional<GBase8cStorage> gbase8cStorage;
  std::optional<BasicIoTDbTreeDdl<Name>> iotDbTree;
  std::optional<BasicGBase8sLayout<Name>> gbase8sLayout;
  std::optional<BasicShardLayout<Name>> sharding;
  std::optional<BasicDrdsLayout<Name>> drdsLayout;
  std::optional<SourceRange> polarDbXPartitionPrefix;
  std::shared_ptr<const BasicSingleStoreLayout<Name>> singleStoreLayout = {};
  std::shared_ptr<const std::vector<HologresProperty>> hologresProperties = {};
  std::optional<BasicYdbTable<Name, Qualified>> ydbTable;
  std::optional<BasicDrillTable<Name>> drillTable;
  std::shared_ptr<const PinotTableSyntax> pinotTable;
  std::optional<BasicSynapseTable<Name>> synapseTable;
  std::shared_ptr<const BasicFabricWarehouseTable<Name>> fabricWarehouseTable;
  std::optional<BasicFireboltTable<Name>> fireboltTable;
  std::optional<BasicCrateTable<Name>> crateTable;
  std::optional<MonetDbTableLayout> monetDbTable;
  std::optional<MonetDbIndexSyntax> monetDbIndex;
  std::optional<MonetDbTableAccess> monetDbTableAccess;
  std::optional<BasicMonetDbTableLink<Qualified>> monetDbLink;
  std::shared_ptr<const PolarDbXDatabaseOptions> polarDbXDatabase = {};
  std::shared_ptr<const BasicPolarDbXIndex<Name>> polarDbXIndex = {};
  std::optional<BasicYashanTable<Name>> yashanTable;
  std::optional<KwDbTimeSeriesDatabase> kwDbTimeSeriesDatabase;
  std::optional<BasicKwDbTimeSeriesTable<Name, Qualified>> kwDbTimeSeriesTable;
  std::optional<HsqlTableStorage> hsqlTableStorage;
  std::optional<DerbyTemporaryTable> derbyTemporaryTable;
  std::optional<BasicIgniteTable<Name>> igniteTable;
  std::shared_ptr<const BasicIgniteZone<Name>> igniteZone = {};
  std::optional<IgniteSecondaryIndex> igniteIndex;
  bool tdengineSuperTable = false;
  std::vector<BasicColumnSpec<Name, Qualified>> tdengineTags;
  std::optional<BasicTdengineSubtable<Name>> tdengineSubtable;
  std::optional<IoTDbTtl> iotDbTtl;
  std::optional<BasicMppTableLayout<Name>> mppLayout;
  std::optional<BasicMppTableStorage<Name, Qualified>> mppStorage;
  std::optional<BasicRisingWaveWatermark<Name>> risingWaveWatermark;
  std::optional<RisingWaveEmit> risingWaveEmit;
  bool risingWaveAppendOnly = false;
  std::optional<BasicMaterializeView<Name>> materializeView;
  std::optional<BasicQuestDbTable<Name>> questDbTable;
  std::vector<Name> cnosDbTags;
  std::vector<CnosDbDatabaseOption> cnosDbDatabaseOptions;
  std::optional<bool> teradataMultiset;
  std::optional<TeradataCtas> teradataCtas;
  std::optional<SourceRange> informixNoLog;
  std::optional<HanaTableStorage> hanaStorage;
  std::optional<PhoenixTableLayout> phoenixLayout;
  ObjectKind object = ObjectKind::Table;
  Qualified name, indexedTable, likeTable, indexMethod;
  std::vector<Qualified> names;
  std::vector<std::pair<Qualified, Qualified>> renames;
  std::vector<Name> columns, includeColumns;
  std::vector<BasicColumnSpec<Name, Qualified>> definitions;
  std::vector<BasicConstraint<Name, Qualified>> constraints;
  std::vector<BasicAlterAction<Name, Qualified>> actions;
  PgAlterTableScope postgresAlterScope = PgAlterTableScope::Implicit;
  std::vector<MySqlAlterDirective> mysqlAlterDirectives;
  std::vector<StandaloneIndexElement<Qualified>> keys;
  std::vector<typename ConflictTarget<Qualified>::Option> postgresIndexStorage;
  std::optional<bool> postgresIndexNullsDistinct;
  std::shared_ptr<const BasicOracleIndex<Name>> oracleIndex = {};
  std::shared_ptr<const BasicOracleDomainIndex<Name, Qualified>> oracleDomainIndex = {};
  bool postgresIndexConcurrently = false, postgresIndexOnly = false, postgresIndexDescendants = false;
  std::optional<BasicMySqlSpecialIndex<Name>> mysqlSpecialIndex;
  std::optional<MySqlIndexVisibility> mysqlIndexVisibility;
  TableIndexMethod mysqlIndexMethod = TableIndexMethod::Default;
  std::optional<std::string> mysqlIndexComment;
  std::vector<BasicTableIndex<Name>> tableIndexes;
  std::vector<BasicSqlServerLocalIndex<Name>> sqlServerLocalIndexes;
  std::optional<SqlServerMemoryOptimization> sqlServerMemoryOptimization = {};
  std::vector<BasicTruncateTarget<Qualified>> truncateTargets;
  ExprId predicate = 0, commentValue = 0;
  std::optional<Name> commentColumn;
  // One signature slot per DROP target, or one for a routine COMMENT target.
  // A missing signature differs from an explicit empty argument list.
  std::vector<std::optional<BasicRoutineIdentity<Name, Qualified>>> routineIdentities;
  bool ifExists = false, ifNotExists = false, orReplace = false,
       temporary = false, globalTemporary = false, unlogged = false,
       unique = false, withNoData = false;
  bool purge = false, truncateOnly = false, truncateDescendants = false;
  std::optional<bool> restartIdentity, reuseStorage;
  DropBehavior dropBehavior = DropBehavior::Default;
  std::string engine, characterSet, collation, tablespace, onCommit, viewCheck;
  std::optional<MySqlViewOptions> mysqlViewOptions;
  std::shared_ptr<const BasicOracleView<Name>> oracleView;
  std::shared_ptr<const TimescaleContinuousAggregate> timescaleContinuousAggregate;
  std::shared_ptr<const BasicPgNamespace<Name>> postgresNamespace;
  std::shared_ptr<const std::vector<PostgresEnumLabel>> postgresEnumLabels;
  std::shared_ptr<const BasicPgTypeAlter<Name, Qualified>> postgresTypeAlter;
  std::shared_ptr<const BasicPgForeignTable<Name, Qualified>> postgresForeignTable;
  std::vector<SqlServerViewAttribute> sqlServerViewAttributes;
  bool sqlServerCreateOrAlter = false;
  std::optional<MySqlLoadableFunction> mysqlLoadableFunction;
  std::shared_ptr<const BasicDuckDbMacro<Name, Qualified>> duckDbMacro;
  std::vector<MySqlTableStorageOption> mysqlStorageOptions;
  std::optional<std::string> tableComment;
  SourceRange tableCommentOrigin;
  std::shared_ptr<const MySqlNdbTableOptions> mysqlNdbTable;
  std::shared_ptr<const BasicMySqlNdbTableStorage<Name>> mysqlNdbStorage;
  std::optional<std::uint64_t> damengAutoIncrementStart = {};
  std::shared_ptr<const BasicTrinoDdl<Name, Qualified>> trino;
  std::shared_ptr<const BasicAthenaTable<Name>> athenaTable;
  std::shared_ptr<const BasicAthenaPartitionChange<Name>> athenaPartitionChange;
  std::optional<SapAseTableLock> sapAseTableLock;
  std::optional<bool> sapIqRlvStore;
  std::optional<SapIqIndex> sapIqIndex;
  std::optional<SourceRange> auroraDsqlAsync;
  std::optional<BasicSapAseSelectInto<Name>> sapAseSelectInto;
  std::shared_ptr<const BasicYellowbrickLayout<Name>> yellowbrickLayout;
  std::optional<BasicOlapLayout<Name>> olap;
  std::shared_ptr<const BasicRedshiftLayout<Name>> redshiftLayout;
  std::optional<BasicSpannerInterleave<Qualified>> spannerInterleave, spannerIndexInterleave;
  std::optional<BasicSpannerTtl<Name>> spannerTtl;
  std::optional<SpannerViewSecurity> spannerViewSecurity;
  std::optional<BasicLakehouseLayout<Name>> lakehouseLayout;
  std::optional<std::uint32_t> tabletCount;
  std::vector<YugabyteSplitPoint> yugabyteSplitPoints;
  SourceRange yugabyteSplitOrigin;
  bool yugabyteIndexNonconcurrently = false;
  bool yugabyteIndexHasRangePrefix() const {
    return !keys.empty() && (keys.front().yugabyteOrder == YugabyteIndexOrder::Ascending ||
                            keys.front().yugabyteOrder == YugabyteIndexOrder::Descending);
  }
  const BasicConstraint<Name, Qualified> *yugabyteTablePrimaryKey() const {
    for (const auto &constraint : constraints)
      if (constraint.kind == ConstraintKind::PrimaryKey) return &constraint;
    for (const auto &column : definitions)
      for (const auto &constraint : column.constraints)
        if (constraint.kind == ConstraintKind::PrimaryKey) return &constraint;
    return nullptr;
  }
  bool yugabyteTableHasRangePrefix() const {
    const auto *primary = yugabyteTablePrimaryKey();
    if (!primary || primary->yugabyteKeyOrder.empty()) return false;
    const auto first = primary->yugabyteKeyOrder.front().order;
    return first == YugabyteIndexOrder::Ascending || first == YugabyteIndexOrder::Descending;
  }
  std::vector<DistributionOption> distribution;
  std::vector<BasicTableGroupMember<Qualified>> oceanBaseTableGroupMembers;
  std::shared_ptr<const BasicTiDbTtl<Name>> tiDbTtl = {};
  IndexScope indexScope = IndexScope::Unspecified;
  std::optional<BasicTablePartition<Name>> partition;
  std::shared_ptr<const BasicOraclePartitionSpec<Name>> oraclePartition = {};
  std::shared_ptr<const BasicOraclePartitionOperation<Name, Qualified>> oraclePartitionOperation = {};
  std::optional<PgRefreshMaterializedViewOptions> postgresRefresh = {};
  std::shared_ptr<const BasicPgPartitionSpec<Name, Qualified>> postgresPartition = {};
  std::shared_ptr<const BasicPgPartitionLink<Qualified>> postgresPartitionLink = {};
  std::optional<BasicPartitionOperation<Name, Qualified>> partitionOperation;
  std::shared_ptr<const BasicVirtualTable<Name>> virtualTable;
  std::shared_ptr<const SqlServerAlterIndex> sqlServerAlterIndex;
  SequenceOptions sequenceOptions;
  std::string postgresSequenceType;
  std::shared_ptr<const BasicAuroraDsqlSequence<Qualified>> auroraDsqlSequence;
  std::optional<SourceRange> cubridSerial;
  std::optional<Name> cubridSerialOwner;
  std::optional<SqlAnywhereTemporaryTable> sqlAnywhereTemporaryTable;
  std::optional<KsqlSource> ksqlSource;
  std::optional<AlloyDbScannIndex> alloyDbScann;
  std::optional<NetezzaTableOptions> netezzaTable;
  std::optional<BasicTimesTenTable<Name>> timesTenTable;
  std::optional<BasicVoltTable<Name>> voltDbTable;
  std::shared_ptr<const BasicTypeSpec<Qualified>> mariaDbSequenceType = {};
  std::shared_ptr<const BasicTypeSpec<Qualified>> h2SequenceType = {};
};
using DdlSyntax = BasicDdl<NamePart, QualifiedName>;
using ModelDdl = BasicDdl<std::string, std::vector<std::string>>;
enum class TypeUse { Declaration, Cast, Catalog, Signature, Literal };
const std::vector<std::string> &mysqlCastTypeNames();
struct TypeResolution { SqlType type; std::string error; };
std::optional<TypeResolution> resolveIvorySqlType(const BasicTypeSpec<std::vector<std::string>> &,
                                                 IvorySqlMode, TypeUse);
TypeResolution resolveDeclaredType(const BasicTypeSpec<std::vector<std::string>> &, Dialect,
                                   TypeUse = TypeUse::Declaration);
TypeResolution resolveDeclaredType(const BasicTypeSpec<std::vector<std::string>> &, DialectProfile,
                                   TypeUse = TypeUse::Declaration);
std::optional<SqlType> catalogTypeFromText(Dialect,std::string);
std::optional<SqlType> catalogTypeFromText(DialectProfile, std::string);

template<class Qualified,class Column,class OutputProjection> struct BasicOutputInto {
  Qualified table;
  std::string tableVariable;
  std::vector<Column> columns;
  std::vector<OutputProjection> projections;
  SourceRange origin, tableOrigin;
};
enum class DmlRowVersion { Old, New };
template<class Name> struct PostgresReturning {
  struct Alias {
    DmlRowVersion version;
    Name name;
    SourceRange origin;
  };
  std::vector<Alias> aliases;
  SourceRange origin;
};
enum class SqlServerResultSets { Default, None, Undefined, Defined };
struct SqlServerResultColumn {
  std::string name;
  BasicTypeSpec<std::vector<std::string>> type;
  std::optional<std::string> collation;
  std::optional<bool> nullable;
  SourceRange origin;
};
struct SqlServerResultReference {
  enum class Kind { Object, TableType };
  Kind kind = Kind::Object;
  std::vector<std::string> name;
  SourceRange origin;
};
struct SqlServerResultXml {};
struct SqlServerResultDefinition {
  std::variant<std::vector<SqlServerResultColumn>, SqlServerResultReference, SqlServerResultXml> shape;
  SourceRange origin;
};
enum class SqlServerExecutionPrincipal { None, Login, User };
struct SqlServerDynamicExecute {
  std::vector<ExprId> command;
  SqlServerExecutionPrincipal principalKind = SqlServerExecutionPrincipal::None;
  ExprId principal = 0;
  std::optional<std::string> linkedServer;
};
struct SqlServerDynamicParameter {
  std::string name, typeName;
  std::shared_ptr<const SqlType> type;
  bool output = false, readOnly = false, hasDefault = false;
  SourceRange origin;
  std::vector<std::string> typeParts = {};
};
struct SqlServerDynamicBinding {
  std::size_t parameter = 0; // Index into the formal parameter list.
  ExprId value = 0;
  bool output = false;
};
struct SqlServerSpExecuteSql {
  ExprId statement = 0, declarations = 0;
  std::vector<SqlServerDynamicParameter> parameters;
  std::vector<SqlServerDynamicBinding> bindings;
  bool parametersKnown = false;
};
struct SqlServerBatchAnalysis;
struct BabelfishRowversionSetting {
  BabelfishRowversionMode mode;
  bool serverScope = false;
  SourceRange origin;
};
struct SqlServerExecute {
  ExprId returnStatus = 0, moduleVariable = 0;
  std::optional<SqlServerDynamicExecute> dynamic;
  std::optional<SqlServerSpExecuteSql> spExecuteSql;
  std::optional<BabelfishRowversionSetting> babelfishRowversion;
  bool recompile = false;
  SqlServerResultSets resultSets = SqlServerResultSets::Default;
  std::shared_ptr<const std::vector<SqlServerResultDefinition>> resultDefinitions;
  SourceRange resultSetsOrigin;
  std::shared_ptr<const SqlServerBatchAnalysis> embeddedBatch;
};
enum class TiDbRecoveryAction { RecoverTable, RecoverJob, FlashbackTable, FlashbackDatabase };
const char *tiDbRecoveryName(TiDbRecoveryAction);
template<class Names, class Name> struct BasicTiDbRecovery {
  TiDbRecoveryAction action = TiDbRecoveryAction::RecoverTable;
  Names historicalName;
  std::optional<Name> newName;
  std::optional<std::uint64_t> job; // Job ID after BY JOB, or count after a table name.
  SourceRange origin;
};
using TiDbRecoverySyntax = BasicTiDbRecovery<QualifiedName, NamePart>;
using ModelTiDbRecovery = BasicTiDbRecovery<std::vector<std::string>, std::string>;
enum class PinotOptionValue { Boolean, Number, String, Legacy };
struct PinotQueryOption {
  std::string name, value;
  PinotOptionValue kind = PinotOptionValue::String;
  SourceRange origin, valueOrigin;
};
using PinotQueryOptions = std::vector<PinotQueryOption>;
enum class NetezzaGroomMode { Default, RecordsReady, RecordsAll, PagesAll, PagesStart, Versions };
enum class NetezzaReclaimMode { None, Default, Named };
template <class Qualified, class Name> struct BasicNetezzaMaintenance {
  Qualified table;
  std::vector<Name> columns;
  std::optional<NetezzaGroomMode> groom;
  std::optional<NetezzaReclaimMode> reclaim;
  std::string backupSet;
  SourceRange origin;
};

enum class KsqlTimeUnit { Millisecond, Second, Minute, Hour, Day };
struct KsqlDuration {
  std::uint64_t value;
  KsqlTimeUnit unit;
  SourceRange origin;
};
struct KsqlJoinWindow {
  KsqlDuration before, after;
  std::optional<KsqlDuration> grace;
  bool asymmetric = false;
  SourceRange origin;
};
struct KsqlPartition {
  std::vector<ExprId> keys;
  SourceRange origin;
};
enum class KsqlWindowKind { Tumbling, Hopping, Session };
struct KsqlWindow {
  KsqlWindowKind kind;
  std::optional<std::string> name;
  KsqlDuration size;
  std::optional<KsqlDuration> advance, retention, grace;
  SourceRange origin;
};
enum class KsqlEmitMode { Pull, Changes, Final };
struct KsqlQuery {
  std::optional<KsqlWindow> window;
  std::optional<KsqlPartition> partition;
  KsqlEmitMode emission = KsqlEmitMode::Pull;
  SourceRange emitOrigin;
};

enum class SqlAnywhereOptionKind { QuotedIdentifier, ReservedKeywords, NonKeywords };
struct SqlAnywhereSetting {
  SqlAnywhereOptionKind kind;
  bool temporary = false, publicScope = false;
  std::optional<std::string> value;
  SourceRange origin;
};
enum class SqlAnywhereCursorMode { ReadOnly, Update, Lock, Values, Timestamp, Columns };
template<class Name> struct BasicSqlAnywhereCursor {
  SqlAnywhereCursorMode mode;
  std::vector<Name> columns;
  SourceRange origin;
};
enum class SqlAnywhereVariableAction { Create, Drop, Assign };
template<class Qualified> struct BasicSqlAnywhereVariable {
  SqlAnywhereVariableAction action;
  Qualified name;
  std::shared_ptr<const BasicTypeSpec<Qualified>> type;
  bool database = false, replace = false, existenceGuard = false;
  SourceRange origin, nameOrigin;
};
enum class CubridIndexDisposition { Use, Force, Ignore, NoTableIndex };
enum class CubridIndexMode { Named, None, AllExcept };
template<class Qualified> struct BasicCubridIndexHint {
  Qualified name;
  CubridIndexDisposition disposition = CubridIndexDisposition::Use;
  RowLimit keyLimit;
  SourceRange origin;
};
template<class Qualified> struct BasicCubridIndexHints {
  CubridIndexMode mode = CubridIndexMode::Named;
  std::vector<BasicCubridIndexHint<Qualified>> indexes;
  SourceRange origin;
};
enum class DruidOverwriteMode { Append, All, Filter };
enum class DruidGranularitySyntax { Identifier, Literal, Floor, TimeFloor };
struct DruidTimeInterval {
  std::int64_t startMillis, endMillis;
};
struct DruidIngestion {
  DruidOverwriteMode overwrite = DruidOverwriteMode::Append;
  DruidGranularitySyntax granularitySyntax = DruidGranularitySyntax::Identifier;
  std::string granularity;
  ExprId overwriteWhere = 0;
  std::optional<std::vector<DruidTimeInterval>> overwriteIntervals;
  std::vector<OrderItem> clusteredBy;
  SourceRange origin, partitionOrigin, overwriteOrigin, clusterOrigin;
};
enum class GoogleSqlSelectAs { Struct, Value };
struct GoogleSqlValueTableSyntax {
  GoogleSqlSelectAs mode;
  SourceRange origin;
};
struct Statement {
  StatementKind kind = StatementKind::Select;
  std::optional<DdlSyntax> ddl;
  std::optional<InspectionSyntax> inspection;
  std::shared_ptr<const BasicIoTDbTreeCommand<NamePart>> iotDbCommand;
  std::shared_ptr<const std::vector<BasicManticoreQueryOption<NamePart>>> manticoreOptions;
  std::optional<IoTDbTreeRead> iotDbRead;
  bool iotDbAlignedWrite = false;
  std::optional<TiDbRecoverySyntax> tiDbRecovery = {};
  std::optional<PragmaSyntax> pragma;
  std::optional<SqliteMaintenanceSyntax> sqliteMaintenance;
  std::optional<SqlServerUpdateStatisticsSyntax> sqlServerUpdateStatistics;
  std::optional<SqlServerCreateStatisticsSyntax> sqlServerCreateStatistics;
  std::vector<SqlServerStatisticsTarget> sqlServerDropStatistics;
  std::optional<PostgresStatisticsSyntax> postgresStatistics;
  std::shared_ptr<const VacuumSyntax> vacuum;
  std::shared_ptr<const TableLockSyntax> tableLock;
  std::shared_ptr<const MySqlHandlerSyntax> mysqlHandler;
  std::shared_ptr<const RowPolicySyntax> rowPolicy;
  std::optional<H2ExplainMode> h2Explain = {};
  std::optional<H2ModeSetting> h2SetMode;
  std::optional<SourceRange> h2Replace;
  std::optional<SqlExtension> h2ActiveMode;
  std::shared_ptr<const BasicMySqlNdbDiskCommand<NamePart>> mysqlNdbDisk;
  std::optional<Db2Explain> db2Explain;
  std::optional<MySqlExplain> mysqlExplain = {};
  std::optional<TiDbExplain> tiDbExplain;
  std::optional<BasicOceanBaseExplain<QualifiedName>> oceanBaseExplain;
  std::optional<BasicDamengExplain<NamePart>> damengExplain;
  std::optional<TrinoExplain> trinoExplain;
  std::optional<SourceRange> damengReadOnly;
  std::optional<CockroachExplain> cockroachExplain;
  std::shared_ptr<const TiDbIndexAdvisor> tiDbIndexAdvisor;
  bool h2TableCall = false;
  std::shared_ptr<const PostgresExplain> postgresExplain; // source owns the statement being planned.
  std::shared_ptr<const PgCursorSyntax> postgresCursor;
  std::shared_ptr<const SqlServerCursorSyntax> sqlServerCursor;
  std::optional<CurrentOfSyntax> currentOf;
  std::shared_ptr<const OracleMultiInsert> oracleMultiInsert;
  std::optional<DruidIngestion> druidIngestion;
  std::shared_ptr<const PinotQueryOptions> pinotOptions;
  std::shared_ptr<const TriggerSyntax> trigger;
  std::shared_ptr<const PackageSyntax> package;
  std::shared_ptr<const CopySyntax> copy;
  std::shared_ptr<const BasicFabricCopy<NamePart>> fabricCopy;
  std::shared_ptr<const BasicSqlServerBulkInsert<NamePart>> sqlServerBulkInsert;
  std::optional<TransactionSyntax> transaction;
  std::shared_ptr<const std::vector<OracleSessionSetting>> oracleSession;
  std::shared_ptr<const Db2SchemaSetting> db2Schema;
  std::shared_ptr<const Db2zStorageCommand> db2zStorage = {};
  std::shared_ptr<const Db2iLabelSyntax> db2iLabel = {};
  std::optional<BasicTrinoSession<QualifiedName>> trinoSession;
  std::shared_ptr<const BasicAthenaUnload<NamePart>> athenaUnload;
  std::optional<BasicDamengIdentityInsert<QualifiedName>> damengIdentityInsert;
  std::shared_ptr<const PgSearchPath> postgresSearchPath = {};
  std::optional<NamePart> useSchema;
  std::shared_ptr<const InformixDatabaseSession> informixDatabaseSession = {};
  std::shared_ptr<const VitessRoutingTarget> vitessTarget;
  std::shared_ptr<const VitessVSchemaSyntax> vitessVSchema;
  std::shared_ptr<const VitessShowSyntax> vitessShow;
  std::shared_ptr<const VitessExplain> vitessExplain;
  std::shared_ptr<const VitessSequenceRead> vitessSequence;
  ExprId vitessRows = 0;
  std::shared_ptr<const PgRuntimeSetting> postgresRuntimeSetting = {};
  std::shared_ptr<const BasicPgNotification<NamePart>> postgresNotification = {};
  std::shared_ptr<const PgRoleSyntax> postgresRole = {};
  std::shared_ptr<const OracleSynonymSyntax> oracleSynonym = {};
  std::shared_ptr<const OracleDatabaseLinkSyntax> oracleDatabaseLink = {};
  std::shared_ptr<const PgForeignDataSyntax> postgresForeignData = {};
  std::shared_ptr<const PgEventTriggerSyntax> postgresEventTrigger = {};
  std::shared_ptr<const OracleStorageSyntax> oracleStorage = {};
  std::shared_ptr<const PgWalWait> postgresWalWait = {};
  std::shared_ptr<const PgRepackSyntax> postgresRepack = {};
  std::shared_ptr<const PgReindexSyntax> postgresReindex = {};
  std::shared_ptr<const PgPublicationSyntax> postgresPublication = {};
  std::shared_ptr<const SpannerStreamSyntax> spannerChangeStream = {};
  std::shared_ptr<const PgSubscriptionSyntax> postgresSubscription = {};
  std::shared_ptr<const BasicPgPrivilegeChange<NamePart, QualifiedName>> postgresPrivilege = {};
  std::shared_ptr<const BasicOraclePrivilegeChange<NamePart, QualifiedName>> oraclePrivilege = {};
  std::shared_ptr<const BasicMySqlPrivilegeChange<NamePart, QualifiedName>> mySqlPrivilege = {};
  std::shared_ptr<const MySqlAccountManagement> mySqlAccount = {};
  std::shared_ptr<const MySqlReplication> mySqlReplication = {};
  std::shared_ptr<const SqlServerPermissionSyntax> sqlServerPermission = {};
  std::shared_ptr<const SqlServerSet> sqlServerSet = {};
  std::shared_ptr<const std::vector<SqlServerScalarDeclaration>> sqlServerScalarDeclarations = {};
  std::optional<BasicDrillCommand<QualifiedName>> drillCommand;
  std::optional<SynapseCompatibility> synapseCompatibility;
  std::optional<BasicYdbDeclaration<QualifiedName>> ydbDeclaration;
  std::optional<SqlAnywhereSetting> sqlAnywhereSetting;
  std::optional<BasicSqlAnywhereVariable<QualifiedName>> sqlAnywhereVariable;
  std::optional<BasicNetezzaMaintenance<QualifiedName, NamePart>> netezzaMaintenance;
  std::shared_ptr<const SqlServerScalarAssignment> sqlServerScalarAssignment = {};
  std::shared_ptr<const PgExtensionSyntax> postgresExtension = {};
  std::shared_ptr<const MySqlSignalSpec> mysqlSignal = {}; // Values are in arguments.
  std::shared_ptr<const std::vector<MySqlSetTarget>> mysqlSetTargets = {}; // Values are in arguments. Zero means DEFAULT.
  std::shared_ptr<const MySqlLoadData> mysqlLoadData = {};
  std::shared_ptr<const MySqlFileOutput> mysqlFileOutput = {};
  std::shared_ptr<const MySqlSelectInto> mysqlSelectInto = {};
  std::optional<SourceRange> mariaDbDual;
  std::shared_ptr<const Db2PathSetting> db2SetPath = {};
  std::optional<OracleRoutineAlterSyntax> oracleRoutineAlter;
  std::optional<PreparedSyntax> prepared;
  std::optional<RoleControl> role;
  QualifiedName routine;
  std::optional<SqlServerExecute> sqlServerExecute;
  std::vector<ExprId> arguments;
  ExprId mergeOn=0;
  std::vector<MergeClause> mergeClauses;
  std::optional<SourceRange> db2MergeElseIgnore;
  std::optional<std::vector<NamePart>> h2MergeKeys;
  std::optional<TableSource> target;
  bool targetInTables = false;
  std::vector<NamePart> columns;
  InsertSource insertSource = InsertSource::None;
  IdentityOverride identityOverride = IdentityOverride::None;
  bool replaceExisting = false; // MySQL REPLACE applies delete/insert semantics.
  std::optional<BasicFirebirdUpsert<NamePart>> firebirdUpsert = {};
  std::optional<SourceRange> mySqlDelayed = {};
  std::optional<SourceRange> cockroachUpsert = {}, cockroachReturningNothing = {};
  std::optional<NativeUpsert> nativeUpsert;
  std::vector<std::vector<ExprId>> rows;
  std::vector<Assignment> assignments;
  QueryId source = 0;
  std::vector<Projection> returning;
  std::vector<ExprId> returningInto;
  bool oracleBulkReturning = false;
  std::vector<ExprId> oracleBulkSelectInto;
  std::optional<PostgresReturning<NamePart>> postgresReturning;
  std::optional<SourceRange> firebirdReturning;
  std::optional<BasicOutputInto<QualifiedName,NamePart,Projection>> outputInto;
  std::vector<QualifiedName> deleteTargets;
  std::vector<std::string> modifiers;
  std::vector<ConflictClause> conflicts;
  std::vector<Relation> relations;
  RelationId from = 0;

  SourceRange range;
  std::optional<CouchbaseProjectionMode> couchbaseProjection;
  std::vector<BasicCouchbaseBinding<NamePart>> couchbaseBindings;
  std::vector<CouchbaseUpdateTerm> couchbaseUpdates;
  std::optional<CouchbaseInsert> couchbaseInsert;
  std::optional<CouchbaseProjectionMode> couchbaseReturning;
  bool distinct = false;
  std::optional<GoogleSqlValueTableSyntax> googleSqlValueTable;
  bool accessDistinctRow = false;
  std::optional<SourceRange> irisDistinctBy;
  std::optional<SourceRange> irisNoLock;
  std::vector<ExprId> distinctOn;
  bool fixedJoinOrder = false;
  std::vector<Projection> projections;
  std::vector<TableSource> tables;
  ExprId where = 0, having = 0, prewhere = 0, qualify = 0, systemTime = 0;
  std::optional<GroupedRowLimit> limitBy;
  ExprId verticaProjectionSegmentation = 0;
  std::optional<CqlReadOptions> cqlRead;
  std::optional<CqlWriteOptions> cqlWrite;
  std::optional<QuestDbLatest> questDbLatest;
  std::optional<QuestDbSample> questDbSample;
  std::optional<TdengineWindow> tdengineWindow;
  std::optional<SourceRange> fabricWarehouseFromFirst;
  std::optional<FabricWarehouseOrderAll> fabricWarehouseOrderAll;
  std::shared_ptr<const FabricWarehouseSnapshot> fabricWarehouseSnapshot;
  bool groupByAll = false;
  std::optional<GroupingSetQuantifier> groupQuantifier;
  std::vector<ExprId> groupBy;
  // Empty vector: ordinary GROUP BY / no explicit grouping. A member empty
  // vector is the explicit grand-total grouping set; duplicates are retained.
  std::vector<std::vector<ExprId>> groupingSets;
  std::vector<OrderItem> orderBy;
  std::shared_ptr<const ClickHouseInterpolation> clickHouseInterpolation;
  std::shared_ptr<const SparkPartitioning> sparkPartitioning;
  RowLimit limit;
  std::vector<RowLockSyntax> rowLocks;
  ExprId sqlAnywhereStartAt = 0;
  std::optional<BasicSqlAnywhereCursor<NamePart>> sqlAnywhereCursor;
  std::optional<KsqlQuery> ksqlQuery;
  ExprId cubridOrderFilter = 0;
  std::optional<BasicCubridIndexHints<QualifiedName>> cubridIndexHints;
  std::optional<Db2ReadOptions> db2Read;
  std::optional<BasicDerbyCursorClause<NamePart>> derbyCursor;
  std::optional<SapAseIsolation> sapAseIsolation;
  std::optional<Db2IsolationSetting> db2WriteIsolation;
  std::optional<Db2BusinessPortion> db2BusinessPortion;
  std::optional<Db2IsolationSetting> db2SetIsolation;
  std::optional<Db2LockTimeoutSetting> db2SetLockTimeout;
  std::optional<FirebirdSessionSyntax> firebirdSession;
  std::optional<SqlServerOutput> sqlServerOutput;
  std::optional<OracleHierarchy> hierarchy;
  std::shared_ptr<const ExasolSkyline> exasolSkyline;
  std::shared_ptr<const TeradataSample> teradataSample;
  std::vector<CommonTableExpression> ctes;
  bool recursiveWith = false;
  TableQuerySyntax tableQuery = TableQuerySyntax::None;
  bool valuesQuery = false;
  bool sqlServerValueConstructor = false;
  std::vector<NamedWindowDefinition> namedWindows;
  std::optional<SetOperation> setOperation;
  // A separate query tail over the first (derived) table's output.
  std::optional<MySqlQueryGroup> mySqlQueryGroup = {};
};

using SelectStatement =
    Statement; // Source compatibility with the first SELECT-only API.

class ASTContext {
public:
  ASTContext();
  IdentifierId intern(std::string value);
  const std::string &identifier(IdentifierId id) const;
  ExprId add(Expr node);
  const Expr &expression(ExprId id) const;
  QueryId addQuery(SelectStatement query);
  const SelectStatement &query(QueryId id) const;
  std::size_t queryCount() const { return queries_.size(); }
  std::size_t size() const { return expressions_.size() - 1; }

private:
  friend class Parser;
  Expr &mutableExpression(ExprId);
  std::vector<std::string> identifiers_;
  std::unordered_map<std::string, IdentifierId> identifierIds_;
  std::vector<Expr> expressions_;
  std::vector<SelectStatement> queries_;
};

enum class ValueType {
  Unknown,
  Null,
  Boolean,
  Integer,
  Decimal,
  String,
  Binary
};
enum class PostgresGeneratedStorage { Unknown, Stored, Virtual, Ordinary };
constexpr bool postgresGeneratedColumn(PostgresGeneratedStorage storage) {
  return storage == PostgresGeneratedStorage::Stored || storage == PostgresGeneratedStorage::Virtual;
}
struct OracleCollectionBinding;
struct ColumnDefinition {
  std::string name;
  ValueType type = ValueType::Unknown;
  std::shared_ptr<const SqlType> sqlType = {};
  // Explicit immediate schema guarantee, independent of soft inferred types.
  bool nonNullKnown=false;
  bool hidden=false; // Explicitly addressable but absent from wildcard expansion.
  PostgresGeneratedStorage postgresGenerated = PostgresGeneratedStorage::Unknown;
  bool derbyGeneratedExpression = false;
  std::shared_ptr<const OracleCollectionBinding> oracleCollection = {};
  bool writable = true;
  bool cqlStatic = false;
  std::shared_ptr<const Db2iPhysicalName> db2iSystemColumn = {};
  bool mysqlNdbBit = false, mysqlNdbVirtual = false, mysqlNdbExplicitDisk = false;
  bool edbSystemRowId = false;
  std::optional<HsqlDbRowBoundary> hsqlDbBoundary;
  bool derbyIdentityAlways = false;
  std::optional<CnosDbColumnRole> cnosDbRole;
  std::string comment;
};
ColumnDefinition declaredColumn(const BasicColumnSpec<std::string,std::vector<std::string>> &,Dialect);
ColumnDefinition declaredColumn(const BasicColumnSpec<std::string,std::vector<std::string>> &, DialectProfile);
struct PostgresTemporalKeyDefinition {
  std::vector<std::string> columns;
  bool primary = false, deferrable = false;
};
struct DamengGeneratedColumn {
  std::string name;
  IdentityKind kind = IdentityKind::None;
};
struct AuroraDsqlConstraintDefinition {
  std::string name;
  ConstraintKind kind = ConstraintKind::Check;
  bool deferrable = false;
  std::optional<bool> validated;
};

struct TableDefinition {
  std::string database, schema, name;
  std::vector<ColumnDefinition> columns;
  bool complete = true; // false when a derived output includes unresolved '*' /
                        // unnamed expressions.
  bool arityKnown = true;
  ObjectKind kind = ObjectKind::Table;
  // Eligible non-nullable, non-deferrable primary-key knowledge for grouping dependencies.
  // Unknown differs from a known absence of an eligible key.
  bool primaryKeyKnown = false;
  std::vector<std::string> primaryKey;
  std::optional<std::size_t> cqlPartitionKeyCount;
  bool noDescendantsKnown = false; // PostgreSQL table has no inheritance children.
  bool rowSecurityDisabledKnown = false;
  std::vector<std::vector<std::string>> strictUniqueKeys;
  bool sessionTemporary=false;
  std::optional<SqlAnywhereTemporaryTable> sqlAnywhereTemporaryTable;
  std::optional<KsqlSourceCatalog> ksqlSource;
  std::shared_ptr<const VoltDbCatalog> voltDb;
  std::vector<std::string> netezzaDistribution;
  std::optional<std::uint64_t> netezzaRetentionDays;
  // Procedural records may contain record-valued fields. A null entry means
  // the field is a record whose shape is not available at compile time.
  using NestedRecords = std::map<std::string, std::shared_ptr<const TableDefinition>, std::less<>>;
  std::shared_ptr<const NestedRecords> nestedRecords = {};
  // An empty value proves the table has no TTL rule; a disengaged value is unknown.
  std::optional<std::string> tiDbTtlColumn = {};
  // Empty means no policy. A disengaged value means the policy is unknown.
  std::optional<std::string> spannerTtlColumn = {};
  // Bound source columns for Spanner PostgreSQL generated columns defined in the script.
  using SpannerGeneratedDependencies = std::map<std::string, std::vector<std::string>, std::less<>>;
  std::shared_ptr<const SpannerGeneratedDependencies> spannerGeneratedDependencies = {};
  std::shared_ptr<const std::vector<SpannerViewReference>> spannerViewReferences;
  std::optional<OraclePartitionMethod> oraclePartitionMethod = {}, oracleSubpartitionMethod = {};
  std::size_t oraclePartitionArity = 0, oracleSubpartitionArity = 0;
  bool oracleRangeHasUnboundedEnd = false;
  std::optional<bool> oracleEditioningView = {}, oracleViewReadOnly = {};
  std::optional<bool> postgresMaterializedViewPopulated = {};
  std::optional<PgPartitionStrategy> postgresPartitionStrategy = {};
  std::size_t postgresPartitionArity = 0;
  std::shared_ptr<const std::vector<PostgresTemporalKeyDefinition>> postgresTemporalKeys = {};
  bool postgresTemporalKeysComplete = false;
  std::shared_ptr<const std::vector<AuroraDsqlConstraintDefinition>> auroraDsqlConstraints;
  bool auroraDsqlConstraintsComplete = false;
  std::optional<bool> postgresUnlogged, postgresPartitionChild;
  // An empty value identifies a foreign table whose server name is unknown.
  std::optional<std::string> postgresForeignServer;
  // Some servers report materialized views as base tables in the generic catalog.
  bool kindKnown = true;
  // A disengaged value denotes unknown metadata. Kind None proves absence.
  std::optional<DamengGeneratedColumn> damengGeneratedColumn = {};
  // Disengaged means unknown. An empty string means no designated timestamp.
  std::optional<std::string> questDbTimestamp;
  std::optional<std::vector<std::string>> tdengineTagNames;
  // Advisory uniqueness supports foreign-key validation without proving data uniqueness.
  std::optional<std::vector<std::vector<std::string>>> fireboltAdvisoryKeys;
  std::optional<MonetDbTableKind> monetDbTableKind;
  std::optional<MonetDbAccessMode> monetDbAccessMode;
  std::optional<MonetDbPartitionStrategy> monetDbPartitionStrategy;
  // Absent for server metadata without key sort order.
  std::optional<std::vector<bool>> spannerKeyDescending;
  std::shared_ptr<const AthenaCatalogLayout> athenaLayout = {};
  std::optional<SapAseLockScheme> sapAseLockScheme = {};
  std::shared_ptr<const Db2iObjectOptions> db2iObject = {};
  std::shared_ptr<const Db2zTableOptions> db2zTable = {};
  std::shared_ptr<const FabricWarehouseTableCatalog> fabricWarehouse;
  std::shared_ptr<const SnowflakeDynamicTableCatalog> snowflakeDynamicTable;
  std::optional<bool> verticaProjectionEnabled, verticaProjectionHasRange;
  // True for an explicit NDB engine, false for another explicit engine.
  std::optional<bool> mysqlNdbEngine;
  bool db2BusinessPeriodKnown = false;
  std::optional<BasicDb2BusinessPeriod<std::string>> db2BusinessPeriod;
  std::shared_ptr<const HsqlDbTemporalCatalog> hsqlDbTemporal;
  // Null means unknown. A present map records exact index names and their key
  // and covering columns as declared in the script.
  using YdbIndexes = std::map<std::string, std::vector<std::string>, std::less<>>;
  std::shared_ptr<const YdbIndexes> ydbIndexes;
  std::string comment;
};
struct ProceduralRecordField {
  std::shared_ptr<const TableDefinition> owner, nested;
  const ColumnDefinition *column = nullptr;
  bool missing = false, record = false;
};
ProceduralRecordField findProceduralRecordField(std::shared_ptr<const TableDefinition>,
    std::vector<std::string>::const_iterator, std::vector<std::string>::const_iterator,
    bool caseInsensitive = false);
ValueType typeCategory(const std::vector<std::string> &,Dialect);
enum class OracleCollectionKind : std::uint8_t { NestedTable, AssociativeArray, Varray };
enum class OracleCollectionMethod : std::uint8_t { Count, Delete, Exists, Extend, First, Last, Limit, Next, Prior, Trim };
struct OracleCollectionProcedure {
  OracleCollectionMethod method;
  std::uint32_t receiver;
};
struct OracleCollectionBinding {
  SqlType index, element;
  std::shared_ptr<const TableDefinition> elementRecord;
  OracleCollectionKind kind = OracleCollectionKind::NestedTable;
  std::shared_ptr<const OracleCollectionBinding> elementCollection = {};
};
struct ExternalSymbol {
  std::vector<std::string> name;
  std::uint32_t symbol = 0;
  ValueType type = ValueType::Unknown;
  std::shared_ptr<const SqlType> sqlType = {};
  bool record = false;
  std::shared_ptr<const TableDefinition> recordDefinition = {};
  bool preserveUnresolvedSpelling = false;
  bool writable = true;
  std::shared_ptr<const OracleCollectionBinding> oracleCollection = {};
};
enum class RoutineKind { Unknown, Scalar, Aggregate, Window, Procedure, TableFunction, TriggerFunction, EventTriggerFunction };
enum class OracleMacroOperandKind { Scalar, Relation, ColumnNames };
OracleMacroOperandKind oracleMacroOperandKind(const std::vector<std::string> &typeName);
enum class FunctionVolatility { Unknown, Immutable, Stable, Volatile };
struct RoutineFormalParameter {
  std::string name;
  bool hasDefault = false, variadic = false;
  bool defaultKnown = true;
  std::string typeName = {};
  bool outputOnly = false;
  bool notNull = false;
  OracleMacroOperandKind oracleMacroOperand = OracleMacroOperandKind::Scalar;
  bool sqlServerReadOnly = false;
  std::shared_ptr<const TableDefinition> sqlServerTableType = {};
};
struct OracleIteratorCursorBinding {
  std::vector<std::string> name;
  std::uint32_t cursor = 0, variable = 0;
  bool weak = false;
  std::shared_ptr<const TableDefinition> row;
  std::shared_ptr<const std::vector<RoutineFormalParameter>> parameters;
  std::uint32_t recordType = 0;
};
struct RoutineDefinition {
  std::string database, schema, name;
  std::size_t minArguments = 0, maxArguments = 0;
  bool procedure = false, variadic = false;
  ValueType resultType = ValueType::Unknown;
  RoutineKind kind = RoutineKind::Unknown;
  FunctionVolatility volatility = FunctionVolatility::Unknown;
  std::shared_ptr<const SqlType> sqlType = {};
  std::shared_ptr<const TableDefinition> tableResult = {};
  std::shared_ptr<const std::vector<RoutineFormalParameter>> parameters = {};
  std::string packageName;
  std::uint32_t proceduralScope = 0;
  std::uint32_t oracleRecordType = 0;
  std::uint32_t oracleAssociativeType = 0;
  std::shared_ptr<const SqlType> oracleAssociativeIndex = {};
  std::shared_ptr<const OracleCollectionBinding> oracleResultCollection = {};
  std::shared_ptr<const TableDefinition> oracleResultRecord = {};
  std::string proceduralLabel = {};
  bool proceduralUnqualified = true;
  std::optional<OracleSqlMacroKind> oracleSqlMacro;
  std::optional<bool> damengCalculate = {};
  std::string comment;
  std::optional<bool> postgresStrict = {};
};
bool oracleLocalRoutineMatches(const RoutineDefinition &, const std::vector<std::string> &);
enum class SemanticEnvironment { Sql, ProceduralScalar, ProceduralCondition };
enum class TiDbReadContext { Current, InTransaction, NextSnapshot, HistoricalTransaction };
constexpr bool tiDbHistoricalRead(TiDbReadContext state) {
  return state == TiDbReadContext::NextSnapshot || state == TiDbReadContext::HistoricalTransaction;
}
class LocalBindingScope;
enum class DamengTriggerContext { None, Body, Condition };
struct MySqlTriggerRows {
  std::uint32_t oldSymbol = 0, newSymbol = 0;
  std::shared_ptr<const TableDefinition> definition;
  unsigned events = 0;
};
struct NameResolutionContext {
  struct LocalTable {
    std::shared_ptr<const TableDefinition> definition;
    SourceRange origin;
    std::shared_ptr<const TableDefinition> declaredType = {};
    bool readOnly = false;
    std::string variable = {};
    const std::string &name() const { return variable.empty() ? definition->name : variable; }
  };
  using LocalTables = std::vector<LocalTable>;
  std::string database, schema;
  Dialect dialect = Dialect::PostgreSQL;
  std::vector<ExternalSymbol> locals = {}; // Bound by the enclosing procedural scope.
  LocalNamePolicy localPolicy = LocalNamePolicy::PreferLocals;
  std::vector<RoutineDefinition> routines = {};
  std::shared_ptr<const std::vector<OracleIteratorCursorBinding>> oracleIteratorCursors = {};
  SemanticEnvironment environment=SemanticEnvironment::Sql;
  std::shared_ptr<const std::vector<SqlType>> postgresPreparedParameters = {};
  std::shared_ptr<const LocalTables> sqlServerTables = {};
  bool sqlServerTablesComplete = false;
  TiDbReadContext tiDbReadContext = TiDbReadContext::Current;
  std::shared_ptr<const VitessRoutingTarget> vitessTarget = {};
  bool oracleGroupByPositionEnabled = false;
  bool db2SchemaUnknown = false;
  bool derbySchemaUnknown = false;
  InformixDatabaseScope informixDatabaseScope = InformixDatabaseScope::Inherited;
  // In *SYS mode an unset current schema uses the server's ordered library list.
  bool db2iLibraryLookup = false;
  std::shared_ptr<const std::vector<std::string>> db2iLibraryList = {};
  std::optional<std::string> db2iCurrentLibrary = {}, db2iDefaultSchema = {};

  std::optional<Db2Isolation> db2SessionIsolation;
  std::optional<int> db2LockTimeoutSeconds; // Disengaged when effective seconds depend on server settings or a variable.
  FirebirdDecFloatContext firebirdDecFloat;
  std::shared_ptr<const std::string> firebirdTimeZone; // Explicitly established in the current attachment.
  // Written CURRENT PATH entries. SYSIBM is implicit during routine lookup.
  std::shared_ptr<const std::vector<std::string>> db2RoutinePath = {};
  // The written names, excluding PostgreSQL's implicit temporary and system schemas.
  std::shared_ptr<const std::vector<PgSearchPathEntry>> postgresSearchPath = {};
  bool postgresSearchPathUnknown = false;
  std::optional<bool> sqlServerAnsiNulls;
  // An unspecified broker default leaves plan-specific checks provisional.
  std::optional<bool> pinotMultiStage;
  std::shared_ptr<const PinotQueryOptions> pinotRequestOptions;
  // Explicit batch scope. Routine and dynamic SQL entry points have separate scopes.
  std::shared_ptr<const std::vector<SqlServerLocalScalar>> sqlServerScalars = {};
  // Variables follow the instance collation, which can differ from the current database's.
  std::optional<bool> sqlServerScalarCaseSensitive;
  bool sqlServerScalarsComplete = false;
  bool cockroachHistoricalRead = false;
  // A null pointer denotes current data. An empty string denotes a timestamp
  // whose value depends on runtime evaluation.
  std::shared_ptr<const std::string> cockroachTransactionTimestamp = {};
  std::optional<bool> sqlServerQuotedIdentifier;
  std::optional<bool> crateErrorOnUnknownObjectKey;
  // Immutable bindings shared by statements in the same lexical scope.
  std::shared_ptr<const LocalBindingScope> localScope = {};
  bool firebirdPsql = false;
  bool firebirdDmlTrigger = false;
  bool oraclePlSql = false;
  bool edbSpl = false;
  bool edbAutonomous = false;
  bool oracleBulkSelect = false;
  std::optional<bool> synapseMultiColumnDistribution = {};
  std::optional<bool> fabricWarehouseCaseSensitive = {};
  DamengTriggerContext damengTrigger = DamengTriggerContext::None;
  std::shared_ptr<const MySqlTriggerRows> mySqlTriggerRows;
  std::shared_ptr<const std::vector<std::vector<std::string>>> trinoRoutinePath = {};
  // A null pointer means the session setting is unknown.
  std::shared_ptr<const BasicDamengIdentityInsert<std::vector<std::string>>> damengIdentityInsert = {};
  LocalNamePolicy postgresRoutineNamePolicy = LocalNamePolicy::ErrorOnConflict;
  std::optional<bool> polarSkipPartitionValidation;
  IvorySqlMode ivorySqlMode = IvorySqlMode::PostgreSQL;
  std::optional<EdbCompatibility> edbCompatibility;
  std::optional<RedshiftSuperSettings> redshiftSuperSettings;
  bool separateMySqlSchema = false; // A two-part table name selects a schema in the current database.
  const std::vector<ExternalSymbol> &localSymbols() const;
  void clearLocalSymbols();
};
bool oraclePackagedRoutineMatches(const NameResolutionContext &, const RoutineDefinition &,
                                  const std::vector<std::string> &);
// Positive, bounded symbol enumeration; separate from DDL grammar kinds and
// negative existence proofs. Entries do not imply a live server connection.
enum class CatalogObjectKind { Database, Schema, Table, View, MaterializedView,
  Index, Sequence, Trigger, Function, Procedure, Type, Synonym, Package, Event, Statistic, Role, MySqlAccount,
  Publication, Subscription, DatabaseLink, ForeignDataWrapper, ForeignServer, EventTrigger, TableGroup, ChangeStream, Projection };
enum class PgPublicationScope { Empty, Explicit, AllTables, AllSequences, AllTablesAndSequences };
struct PgSubscriptionState {
  std::optional<bool> enabled, hasSlot;
  std::shared_ptr<const std::vector<std::string>> publications;
};
struct OracleSynonymReference {
  std::vector<std::string> target;
  bool remote = false;
};
struct OracleDatabaseLinkState {
  OracleDatabaseLinkMode mode = OracleDatabaseLinkMode::ConnectedUser;
  bool shared = false;
  std::string fixedUser, authenticationUser;
};
struct PostgresTypeDefinition {
  std::shared_ptr<const TableDefinition> composite;
  std::shared_ptr<const std::vector<PostgresEnumLabel>> enumeration;
  std::unordered_set<std::string> enumValues;
};
struct CatalogObjectDefinition {
  CatalogObjectKind kind=CatalogObjectKind::Table;
  std::string database,schema,name,parent,detail;
  std::vector<std::string> indexKeys = {};
  std::shared_ptr<const OracleSynonymReference> oracleSynonym = {};
  std::optional<PgPublicationScope> postgresPublicationScope = {};
  std::shared_ptr<const ModelSpannerStream> spannerChangeStream = {};
  std::shared_ptr<const PgSubscriptionState> postgresSubscriptionState = {};
  std::shared_ptr<const OracleDatabaseLinkState> oracleDatabaseLinkState = {};
  std::shared_ptr<const PostgresTypeDefinition> postgresType = {};
  std::shared_ptr<const TableDefinition> sqlServerTableType = {};
  std::shared_ptr<const SqlType> h2SequenceType = {};
  std::shared_ptr<const std::vector<CnosDbDatabaseOption>> cnosDbDatabaseOptions;
  std::string comment;
};
// Providers receive dialect-normalized names. Database-specific catalogue
// matching (e.g. MySQL lower_case_table_names) belongs to the snapshot
// provider.

using RelationNameFilter = std::function<bool(const std::string &database, const std::string &schema,
                                              const std::string &name, ObjectKind kind)>;
using RoutineNameFilter = std::function<bool(const std::string &database, const std::string &schema,
                                            const std::string &packageName, const std::string &name)>;
class CatalogSnapshot {
public:
  // Completion enumeration is bounded and must never perform network I/O.
  virtual std::vector<TableDefinition> listRelations(const NameResolutionContext&,std::size_t) const {return {};}
  virtual std::vector<RoutineDefinition> listRoutines(const NameResolutionContext&,bool,std::size_t) const {return {};}
  // These overloads can push an in-memory completion predicate ahead of the result cap.
  virtual std::vector<TableDefinition> matchingRelations(const NameResolutionContext&,std::size_t,
                                                         const RelationNameFilter &) const;
  virtual std::vector<RoutineDefinition> matchingRoutines(const NameResolutionContext&,bool,std::size_t,
                                                          const RoutineNameFilter &) const;
  virtual std::vector<PackageVariableDefinition> findEdbPackageVariables(const NameResolutionContext &,
      const std::vector<std::string> &) const { return {}; }
  virtual std::vector<PackageTypeDefinition> findEdbPackageTypes(const NameResolutionContext &,
      const std::vector<std::string> &) const { return {}; }
  virtual std::vector<CatalogObjectDefinition> listObjects(const NameResolutionContext&,CatalogObjectKind,std::size_t) const {return {};}
  virtual bool hasSpannerChangeStream(const NameResolutionContext &, const std::vector<std::string> &) const {
    return false;
  }
  virtual std::optional<bool> spannerChangeStreamPresence(const NameResolutionContext &context,
                                                          const std::vector<std::string> &name) const {
    return hasSpannerChangeStream(context, name) ? std::optional<bool>{true} : std::nullopt;
  }
  // Exact schema-qualified synonym lookup. The entry may omit an unknown target.
  virtual std::optional<CatalogObjectDefinition> findOracleSynonym(const NameResolutionContext &,
      const std::vector<std::string> &) const { return {}; }
  virtual std::optional<CatalogObjectDefinition> findPostgresType(const NameResolutionContext &,
      const std::vector<std::string> &) const { return {}; }
  virtual std::optional<CatalogObjectDefinition> findSqlServerType(const NameResolutionContext &,
      const std::vector<std::string> &) const;
  virtual std::optional<SqlType> findMariaDbSequenceType(const NameResolutionContext &,
      const std::vector<std::string> &) const { return {}; }
  // Positive index names for the resolved table, including schema ownership.
  // A missing entry has no meaning when metadata is partial or stale.
  virtual std::vector<std::string> listTableIndexes(const NameResolutionContext &,
      const std::vector<std::string> &, std::size_t) const { return {}; }
  // Statistics names that can be managed independently of indexes.
  virtual std::vector<std::string> listTableStatistics(const NameResolutionContext &,
      const std::vector<std::string> &, std::size_t) const { return {}; }
  // Empty means the ordered key is unknown. Included columns are not keys.
  virtual std::vector<std::string> tableIndexKeys(const NameResolutionContext &,
      const std::vector<std::string> &, std::string_view) const { return {}; }
  virtual bool current() const {return true;}
  virtual ~CatalogSnapshot() = default;
  virtual std::optional<TableDefinition>
  findTable(const NameResolutionContext &,
            const std::vector<std::string> &name) const = 0;
  virtual bool tableLookupComplete(const NameResolutionContext &,
                                   const std::vector<std::string> &) const {
    return true;
  }
  virtual bool relationNameEquals(std::string_view a,
                                  std::string_view b) const {
    return a == b;
  }
  virtual bool columnNameEquals(std::string_view a, std::string_view b) const {
    return a == b;
  }
  virtual std::vector<RoutineDefinition>
  findRoutines(const NameResolutionContext &, const std::vector<std::string> &,
               bool) const {
    return {};
  }
  virtual bool routineLookupComplete(const NameResolutionContext &,
                                     const std::vector<std::string> &,
                                     bool) const {
    return false;
  }
};
class MemoryCatalog final : public CatalogSnapshot {
public:
  std::vector<CatalogObjectDefinition> objects;
  std::vector<CatalogObjectDefinition> listObjects(const NameResolutionContext&,CatalogObjectKind,std::size_t) const override;
  std::optional<CatalogObjectDefinition> findOracleSynonym(const NameResolutionContext &,
      const std::vector<std::string> &) const override;
  std::optional<SqlType> findMariaDbSequenceType(const NameResolutionContext &,
      const std::vector<std::string> &) const override;
  std::vector<std::string> listTableIndexes(const NameResolutionContext &,
      const std::vector<std::string> &, std::size_t) const override;
  std::vector<std::string> listTableStatistics(const NameResolutionContext &,
      const std::vector<std::string> &, std::size_t) const override;
  std::vector<std::string> tableIndexKeys(const NameResolutionContext &,
      const std::vector<std::string> &, std::string_view) const override;
  std::vector<TableDefinition> listRelations(const NameResolutionContext&,std::size_t) const override;
  std::vector<RoutineDefinition> listRoutines(const NameResolutionContext&,bool,std::size_t) const override;
  std::vector<TableDefinition> matchingRelations(const NameResolutionContext&,std::size_t,
                                                 const RelationNameFilter &) const override;
  std::vector<RoutineDefinition> matchingRoutines(const NameResolutionContext&,bool,std::size_t,
                                                  const RoutineNameFilter &) const override;
  std::vector<TableDefinition> tables;
  std::vector<RoutineDefinition> routines;
  std::vector<RoutineDefinition> findRoutines(const NameResolutionContext &,
                                              const std::vector<std::string> &,
                                              bool) const override;
  std::optional<TableDefinition>
  findTable(const NameResolutionContext &,
            const std::vector<std::string> &name) const override;
};
struct ColumnBinding {
  std::size_t table = 0, column = 0;
  QueryId scope = 0;
};
struct CouchbaseNameBinding {
  enum class Kind : std::uint8_t { Document, Variable };
  std::size_t index, firstField;
  QueryId scope;
  Kind kind;
};
struct RowBinding {
  std::size_t table = 0;
  QueryId scope = 0;
};
// Owning, dialect-neutral model: no references into parser/AST/source storage.
struct OracleMacroOperand {
  OracleMacroOperandKind kind;
  // A descriptor names a catalog relation or CTE independently of SQL column scope.
  std::shared_ptr<const TableDefinition> relation;
};
struct ModelExpression {
  ExprKind kind = ExprKind::Null;
  SourceRange origin;
  std::string value;
  std::vector<std::string> name;
  std::vector<bool> nameQuoted;
  bool unicodeString = false;
  bool unresolvedBooleanName = false; // SQLite TRUE/FALSE may name a column.
  bool expandsComposite = false; // Native wildcard is used as a projection.
  bool postgresCompositeArray = false; // The descriptor represents an array element.
  std::uint32_t localSymbol = 0;
  std::optional<std::size_t> sqlServerScalar; // Index into the statement's batch scope.
  bool localRecordMember = false;
  std::uint32_t oracleRecordConstructor = 0;
  std::uint32_t oracleAssociativeConstructor = 0;
  std::shared_ptr<const SqlType> oracleAssociativeIndex = {};
  bool oracleCollectionSubscript = false;
  std::shared_ptr<const OracleCollectionBinding> oracleSubscriptReceiver = {};
  std::shared_ptr<const OracleCollectionBinding> oracleCollectionValue = {};
  std::shared_ptr<const TableDefinition> oracleIteratorRow = {};
  bool oracleProceduralIndex = false; // A name resolved inside a PL/SQL collection subscript.
  std::optional<OracleCollectionMethod> oracleCollectionMethod;
  bool oracleRecordOthers = false;
  std::uint8_t localRecordMembers = 0; // Trailing name components owned by the record, excluding its qualifier.
  std::shared_ptr<const TableDefinition> localRecord = {}; // Bound record shape for a field or .* expression.
  std::shared_ptr<const TableDefinition> postgresCompositeResult = {};
  std::optional<std::size_t> outputColumn; // Resolved SELECT output alias / positional reference.
  std::uint32_t expandedOutputField = 0; // One-based field of an expanded projection.
  std::vector<ExprId> operands;
  ValueType type = ValueType::Unknown;
  TypeId sqlType = 0;
  // Immutable source type for Cast and TypedLiteral. Shared by model copies.
  std::shared_ptr<const BasicTypeSpec<std::vector<std::string>>> castType = {};
  std::shared_ptr<const IntervalSpec> interval = {};
  std::optional<ColumnBinding> binding;
  std::optional<RowBinding> rowBinding;
  std::uint8_t redshiftSuperColumnParts = 0; // Remaining name parts access attributes of the bound SUPER column.
  std::shared_ptr<const std::vector<std::string>> redshiftSourcePath;
  std::uint8_t trinoRowColumnParts = 0; // Longer dotted names can start with a qualified ROW column.
  std::shared_ptr<const std::vector<SourceRange>> trinoNameRanges;
  std::optional<CouchbaseNameBinding> couchbaseName;
  std::vector<ColumnBinding> coalescedBindings;
  QueryId query = 0;
  bool distinct = false;
  std::optional<WindowSpec> window = {};
  // Belongs to this window invocation, independently of any named window.
  std::optional<WindowNullTreatmentSyntax> windowNullTreatment = {};
  std::optional<WindowValuePositionSyntax> windowValuePosition = {};
  // Resolved source routine facts. Unknown is not synonymous with scalar.
  bool routineResolved = false;
  std::optional<OracleSqlMacroKind> oracleMacroExpansion;
  std::shared_ptr<const OracleMacroOperand> oracleMacroOperand;
  std::shared_ptr<const SqlType> routineType = {};
  RoutineKind routineKind = RoutineKind::Unknown;
  FunctionVolatility routineVolatility = FunctionVolatility::Unknown;
  std::string routineSchema;
  std::shared_ptr<const WindowOrdering> withinGroup = {};
  std::optional<JsonConstructorSpec> jsonConstructor = {};
  std::optional<WindowSource> windowSource = {};
  bool implicitCaseElse = false;
  std::shared_ptr<const OracleListAgg> oracleListAgg = {};
  std::shared_ptr<const MySqlGroupConcat> mysqlGroupConcat = {};
  std::shared_ptr<const AggregateInputOrder> aggregateInputOrder = {};
  std::shared_ptr<const SqlServerFullTextPredicate> sqlServerFullText = {};
  // MATCH columns followed by the AGAINST search expression.
  std::optional<MySqlFullTextMode> mySqlFullText = {};
  std::shared_ptr<const DuckDbColumnSelection<ModelProjection>> duckDbColumns = {};
  std::shared_ptr<const std::vector<DuckDbLambdaParameter<std::string>>> duckDbLambda;
  std::uint32_t duckDbLambdaSymbol = 0;
  std::shared_ptr<const MySqlJsonValueSpec> mySqlJsonValue = {};
  std::shared_ptr<const BasicPostgresJsonCall<std::string>> postgresJson = {};
  std::optional<PostgresJsonPredicate> postgresJsonPredicate;
  std::string mySqlLiteralIntroducer = {};
  std::shared_ptr<const FirebirdLiteralCharset> firebirdLiteralCharset = {};
  bool oracleVersionColumn = false;
  std::shared_ptr<const std::vector<std::string>> oracleSequenceDatabaseLink = {};
  bool openGaussIncomingValue = false;
  bool h2IncomingValue = false;
  std::shared_ptr<const OracleAssociativeIteration> oracleAssociativeIteration = {};
  std::shared_ptr<const OracleIteratorCursorBinding> oracleIteratorCursor = {};
  std::uint32_t oracleIteratorSymbol = 0;
  std::size_t argumentCount() const {
    if (mySqlJsonValue || postgresJson) return 2;
    if (jsonConstructor && jsonConstructor->ordering)
      return operands.size() >= jsonConstructor->ordering->size()
          ? operands.size() - jsonConstructor->ordering->size() : 0;
    return aggregateInputOrder ? aggregateInputOrder->arguments : operands.size();
  }
  std::shared_ptr<const BasicInformixRelationLocation<std::string>> informixLocation;
  std::optional<SourceRange> exasolLocalAlias;
};
struct ModelSqlServerScalarAssignment : SqlServerScalarAssignment {
  std::uint32_t localSymbol = 0;
};
struct DistinctSelectionRewrite {
  // ORDER BY output aliases and ordinals are resolved to input expressions.
  std::vector<ExprId> partitionKeys, orderKeys;
};
struct ModelProjection {
  ExprId expression = 0;
  std::string alias;
  bool implicitAlias = false; // Binding/output name inferred without source AS.
  struct ExcludedColumn {
    std::vector<std::string> name;
    SourceRange origin;
  };
  std::vector<ExcludedColumn> excludedColumns = {};
  std::vector<WildcardReplacement<std::string>> replacements = {};
  std::vector<WildcardRename<std::vector<std::string>, std::string>> renames = {};
  std::shared_ptr<const TableDefinition> duckDbExpanded = {};
  std::shared_ptr<const ModelSqlServerScalarAssignment> sqlServerAssignment = {};
  std::vector<std::string> trinoWildcardAliases;
  std::vector<std::size_t> trinoWildcardRelations;
  std::vector<ColumnBinding> trinoWildcardColumns;
  std::shared_ptr<const TableDefinition> compositeFields = {};
};
enum class OracleSynonymResolution { None, Resolved, Provisional, Unresolved, Remote, Broken, Cycle, DepthLimit };
struct ModelIntegerSeries {
  // An absent value denotes a typed NULL argument.
  std::optional<std::int64_t> start, stop, step;
  int bits = 0;
};
struct ModelOracleRowSource {
  OracleRowSource syntax;
  std::vector<std::size_t> argumentTables;
};
struct ModelTrinoUnnest {
  TrinoUnnest syntax;
  std::vector<std::size_t> argumentTables;
  std::vector<std::string> postgresElementTypes; // Present only on a verified lowering to PostgreSQL.
};
struct ModelGoogleSqlUnnest {
  BasicGoogleSqlUnnest<std::string> syntax;
  std::vector<std::size_t> argumentTables;
  std::optional<std::size_t> offsetColumn;
  bool structElement = false;
};
struct ModelSparkGenerator {
  BasicSparkGenerator<std::vector<std::string>> syntax;
  std::vector<std::size_t> argumentTables;
};
struct ModelTable {
  std::vector<std::string> name;
  bool xuguSubpartition = false;
  std::vector<std::size_t> iotDbWildcards;
  std::string alias;
  JoinKind join = JoinKind::First;
  ExprId condition = 0;
  std::shared_ptr<const TableDefinition> definition;
  QueryId query = 0;   // Derived query or CTE definition, if present.
  bool pseudo = false; // excluded / inserted / deleted, not a catalog table.
  bool mysqlDual = false; // DUAL keyword in a MySQL event schedule.
  bool sqlServerTableVariable = false;
  QueryId workingTableOf = 0; // Owning recursive union; query points at the seed for typing.
  CteMaterialization cteMaterialization = CteMaterialization::Default;
  TableInheritance inheritance = TableInheritance::Default;
  std::optional<TableSampling> sampling = {};
  std::optional<OracleFlashback> oracleFlashback = {};
  std::optional<SqliteJsonWalk> sqliteJsonWalk = {};
  std::optional<TiDbSnapshot> tiDbSnapshot;
  std::optional<NetezzaTimeTravel> netezzaTimeTravel;
  std::shared_ptr<const HsqlDbHistoricalRead> hsqlDbHistory;
  std::optional<SnowflakeTimeTravel> snowflakeTimeTravel;
  std::optional<DoltTableRevision> doltRevision;
  bool finalRead = false;
  std::optional<ClickHouseSampling> clickHouseSampling = {};
  std::shared_ptr<const ModelJsonTable> jsonTable;
  std::shared_ptr<const ModelPostgresJsonTable> postgresJsonTable = {};
  std::vector<std::string> columnAliases = {};
  std::shared_ptr<const ModelPivot> pivot;
  std::shared_ptr<const ModelUnpivot> unpivot;
  std::shared_ptr<const TableDefinition> pivotInput, unpivotInput;
  std::optional<ModelRowMatch> rowMatch = {};
  std::shared_ptr<const TableDefinition> matchInput = {};
  PostgresRowFunction postgresFunction=PostgresRowFunction::None;
  std::optional<ModelIntegerSeries> integerSeries; // Explicit arguments proved portable by conversion.
  std::optional<std::string> ordinalityColumn = {};
  SourceRange sourceNameOrigin;
  bool inferredFunctionAlias = false;
  std::optional<std::size_t> sourceFunctionColumnAliases = {};
  std::shared_ptr<const ModelSqlServerTableFunction> sqlServerFunction;
  std::shared_ptr<const ModelPostgresTableFunction> postgresTableFunction;
  std::shared_ptr<const SpannerChangeRead> spannerChangeRead;
  bool sourceLateralKeyword = false;
  std::optional<ModelH2RowFunction> h2RowFunction = {};
  std::shared_ptr<const ModelSnowflakeFlatten> snowflakeFlatten;
  std::shared_ptr<const ModelRedshiftSuperSource> redshiftSuperSource;
  std::optional<DmlRowVersion> rowVersion;
  std::vector<std::string> partitionSelection;
  SourceRange partitionSelectionRange;
  std::vector<BasicIndexHint<std::string>> indexHints;
  std::vector<BasicSqlServerTableHint<std::string>> sqlServerHints;
  OracleSynonymResolution oracleSynonym = OracleSynonymResolution::None;
  std::optional<OracleDatabaseLinkReference> oracleDatabaseLink = {};
  std::shared_ptr<const ModelOracleRowSource> oracleRowSource = {};
  std::shared_ptr<const ModelTrinoUnnest> trinoUnnest = {};
  std::shared_ptr<const ModelGoogleSqlUnnest> googleSqlUnnest = {};
  std::shared_ptr<const ModelSparkGenerator> sparkGenerator = {};
  std::optional<BasicCouchbaseSource<std::string>> couchbaseSource;
  std::optional<FirebirdProcedureSource> firebirdProcedure = {};
  ExprId derbyTableFunction = 0;
  std::shared_ptr<const DrillFileRead> drillFileRead;
  std::shared_ptr<const BasicInformixRelationLocation<std::string>> informixLocation;
  std::optional<BasicYdbIndexView<std::string>> ydbIndexView;
  std::optional<BasicQuestDbTimestampOverride<std::string>> questDbTimestampOverride;
};
struct ScopeSymbol {
  std::string name;
  std::size_t table = 0;
};
struct QueryScope {
  std::optional<std::size_t> parent;
  std::optional<std::vector<std::size_t>> parentTables;
  std::vector<ScopeSymbol> tables;
};
struct ModelQuestDbTimeJoin : BasicQuestDbTimeJoin<std::string> {
  // Each proven key resolves independently on both sides of the temporal join.
  std::vector<std::pair<ColumnBinding, ColumnBinding>> boundKeys;
};
struct ModelRelation {
  RelationId left = 0, right = 0;
  std::size_t table = 0;
  JoinKind join = JoinKind::First;
  ExprId condition = 0;
  bool natural = false;
  bool lateral = false;
  bool implicitLateral = false;
  bool fixedOrder = false;
  std::vector<std::string> usingColumns;
  bool comma = false;
  std::optional<bool> sourceLateralKeyword = {};
  std::optional<JoinKind> sourceJoinKind = {};
  std::shared_ptr<const KsqlJoinWindow> ksqlJoinWindow;
  std::shared_ptr<const ModelQuestDbTimeJoin> questDbTimeJoin;
};
struct ModelConflict {
  ConflictClause::Action action = ConflictClause::Action::None;
  std::vector<ConflictTarget<std::vector<std::string>>> targets;
  std::string constraint;
  ExprId targetWhere = 0, where = 0;
  std::vector<Assignment> assignments;
  std::string rowAlias;
  std::vector<std::string> columnAliases;
  std::optional<std::size_t> incomingTable; // Pseudo relation visible in this UPSERT branch.
  std::optional<RowLockStrength> selectLock;
  SourceRange origin, actionRange;
};
struct ModelGoogleSqlValueTable {
  GoogleSqlValueTableSyntax syntax;
  struct Field {
    std::string name;
    ExprId expression = 0;
    std::vector<ColumnBinding> bindings;
  };
  std::vector<Field> fields;
  TypeId rowType = 0;
  bool arityKnown = true;
};
struct ModelStatement {
  StatementKind kind = StatementKind::Select;
  std::optional<ModelDdl> ddl;
  std::shared_ptr<const TableDefinition> derivedTableDefinition;
  std::shared_ptr<const std::vector<SpannerViewReference>> spannerViewReferences;
  std::optional<ModelInspection> inspection;
  std::shared_ptr<const BasicIoTDbTreeCommand<std::string>> iotDbCommand;
  std::shared_ptr<const std::vector<BasicManticoreQueryOption<std::string>>> manticoreOptions;
  std::optional<IoTDbTreeRead> iotDbRead;
  bool iotDbAlignedWrite = false;
  std::optional<ModelTiDbRecovery> tiDbRecovery = {};
  std::optional<ModelPragma> pragma;
  std::optional<ModelSqliteMaintenance> sqliteMaintenance;
  std::optional<ModelSqlServerUpdateStatistics> sqlServerUpdateStatistics;
  std::optional<ModelSqlServerCreateStatistics> sqlServerCreateStatistics;
  std::vector<ModelSqlServerStatisticsTarget> sqlServerDropStatistics;
  std::optional<ModelPostgresStatistics> postgresStatistics;
  std::shared_ptr<const ModelVacuum> vacuum;
  std::shared_ptr<const ModelTableLock> tableLock;
  std::shared_ptr<const ModelMySqlHandler> mysqlHandler;
  std::shared_ptr<const ModelRowPolicy> rowPolicy;
  std::optional<H2ExplainMode> h2Explain = {};
  std::optional<H2ModeSetting> h2SetMode;
  std::optional<SourceRange> h2Replace;
  std::optional<SqlExtension> h2ActiveMode;
  std::shared_ptr<const BasicMySqlNdbDiskCommand<std::string>> mysqlNdbDisk;
  std::optional<Db2Explain> db2Explain;
  std::optional<MySqlExplain> mysqlExplain = {};
  std::optional<TiDbExplain> tiDbExplain;
  std::optional<BasicOceanBaseExplain<std::vector<std::string>>> oceanBaseExplain;
  std::optional<BasicDamengExplain<std::string>> damengExplain;
  std::optional<TrinoExplain> trinoExplain;
  std::optional<SourceRange> damengReadOnly;
  std::optional<CockroachExplain> cockroachExplain;
  std::shared_ptr<const TiDbIndexAdvisor> tiDbIndexAdvisor;
  bool h2TableCall = false;
  std::shared_ptr<const PostgresExplain> postgresExplain;
  std::shared_ptr<const ModelPgCursor> postgresCursor;
  std::shared_ptr<const ModelSqlServerCursor> sqlServerCursor;
  std::optional<ModelCurrentOf> currentOf;
  std::shared_ptr<const ModelOracleMultiInsert> oracleMultiInsert;
  std::optional<DruidIngestion> druidIngestion;
  std::shared_ptr<const PinotQueryOptions> pinotOptions;
  std::shared_ptr<const PinotQueryOptions> pinotEffectiveOptions;
  std::optional<bool> pinotMultiStage;
  std::shared_ptr<const ModelTrigger> trigger;
  std::shared_ptr<const ModelPackage> package;
  std::shared_ptr<const ModelCopy> copy;
  std::shared_ptr<const BasicFabricCopy<std::string>> fabricCopy;
  std::shared_ptr<const BasicSqlServerBulkInsert<std::string>> sqlServerBulkInsert;
  std::optional<ModelTransaction> transaction;
  std::shared_ptr<const std::vector<OracleSessionSetting>> oracleSession;
  std::shared_ptr<const Db2SchemaSetting> db2Schema;
  std::shared_ptr<const Db2zStorageCommand> db2zStorage = {};
  std::shared_ptr<const ModelDb2iLabel> db2iLabel = {};
  std::optional<BasicTrinoSession<std::vector<std::string>>> trinoSession;
  std::shared_ptr<const BasicAthenaUnload<std::string>> athenaUnload;
  std::optional<BasicDamengIdentityInsert<std::vector<std::string>>> damengIdentityInsert;
  std::shared_ptr<const PgSearchPath> postgresSearchPath = {};
  std::optional<std::string> useSchema;
  std::shared_ptr<const InformixDatabaseSession> informixDatabaseSession = {};
  std::shared_ptr<const VitessRoutingTarget> vitessTarget;
  std::shared_ptr<const ModelVitessVSchema> vitessVSchema;
  std::shared_ptr<const ModelVitessShow> vitessShow;
  std::shared_ptr<const VitessExplain> vitessExplain;
  std::shared_ptr<const VitessSequenceRead> vitessSequence;
  ExprId vitessRows = 0;
  std::shared_ptr<const PgRuntimeSetting> postgresRuntimeSetting = {};
  std::shared_ptr<const BasicPgNotification<std::string>> postgresNotification = {};
  std::shared_ptr<const ModelPgRole> postgresRole = {};
  std::shared_ptr<const ModelOracleSynonym> oracleSynonym = {};
  std::shared_ptr<const ModelOracleDatabaseLink> oracleDatabaseLink = {};
  std::shared_ptr<const ModelPgForeignData> postgresForeignData = {};
  std::shared_ptr<const ModelPgEventTrigger> postgresEventTrigger = {};
  std::shared_ptr<const ModelOracleStorage> oracleStorage = {};
  std::shared_ptr<const PgWalWait> postgresWalWait = {};
  std::shared_ptr<const ModelPgRepack> postgresRepack = {};
  std::shared_ptr<const ModelPgReindex> postgresReindex = {};
  std::shared_ptr<const ModelPgPublication> postgresPublication = {};
  std::shared_ptr<const ModelSpannerStream> spannerChangeStream = {};
  std::shared_ptr<const ModelPgSubscription> postgresSubscription = {};
  std::shared_ptr<const BasicPgPrivilegeChange<std::string, std::vector<std::string>>> postgresPrivilege = {};
  std::shared_ptr<const BasicOraclePrivilegeChange<std::string, std::vector<std::string>>> oraclePrivilege = {};
  std::shared_ptr<const BasicMySqlPrivilegeChange<std::string, std::vector<std::string>>> mySqlPrivilege = {};
  std::shared_ptr<const MySqlAccountManagement> mySqlAccount = {};
  std::shared_ptr<const MySqlReplication> mySqlReplication = {};
  std::shared_ptr<const ModelSqlServerPermission> sqlServerPermission = {};
  std::shared_ptr<const SqlServerSet> sqlServerSet = {};
  std::shared_ptr<const std::vector<ModelSqlServerScalarDeclaration>> sqlServerScalarDeclarations = {};
  std::optional<BasicDrillCommand<std::vector<std::string>>> drillCommand;
  std::optional<SynapseCompatibility> synapseCompatibility;
  std::optional<BasicYdbDeclaration<std::vector<std::string>>> ydbDeclaration;
  std::optional<SqlAnywhereSetting> sqlAnywhereSetting;
  std::optional<BasicSqlAnywhereVariable<std::vector<std::string>>> sqlAnywhereVariable;
  std::optional<BasicNetezzaMaintenance<std::vector<std::string>, std::string>> netezzaMaintenance;
  std::shared_ptr<const ModelSqlServerScalarAssignment> sqlServerScalarAssignment = {};
  std::shared_ptr<const ModelPgExtension> postgresExtension = {};
  std::shared_ptr<const MySqlSignalSpec> mysqlSignal = {}; // Values are in arguments.
  std::shared_ptr<const std::vector<MySqlSetTarget>> mysqlSetTargets = {};
  std::shared_ptr<const MySqlLoadData> mysqlLoadData = {};
  std::shared_ptr<const MySqlFileOutput> mysqlFileOutput = {};
  std::shared_ptr<const MySqlSelectInto> mysqlSelectInto = {};
  std::optional<SourceRange> mariaDbDual;
  std::shared_ptr<const std::vector<MySqlExpressionWrite>> mysqlExpressionWrites = {};
  std::shared_ptr<const Db2PathSetting> db2SetPath = {};
  std::optional<ModelOracleRoutineAlter> oracleRoutineAlter;
  std::optional<ModelPrepared> prepared;
  std::optional<RoleControl> role;
  std::vector<std::string> routine;
  std::optional<OracleCollectionProcedure> oracleCollectionProcedure;
  std::optional<SqlServerExecute> sqlServerExecute;
  std::vector<ExprId> arguments;
  ExprId mergeOn=0;
  std::vector<ModelMergeClause> mergeClauses;
  std::optional<SourceRange> db2MergeElseIgnore;
  std::optional<std::vector<std::string>> h2MergeKeys;
  std::string sourceFile;
  TransactionEffect transactionEffect = TransactionEffect::PreservesTransaction;
  SourceRange origin;
  std::optional<ModelTable> target, targetReference;
  std::optional<std::size_t> targetTable;
  std::vector<std::string> columns, modifiers;
  InsertSource insertSource = InsertSource::None;
  IdentityOverride identityOverride = IdentityOverride::None;
  bool replaceExisting = false;
  std::optional<BasicFirebirdUpsert<std::string>> firebirdUpsert = {};
  std::optional<SourceRange> mySqlDelayed = {};
  std::optional<SourceRange> cockroachUpsert = {}, cockroachReturningNothing = {};
  std::optional<NativeUpsert> nativeUpsert;
  std::vector<std::vector<ExprId>> rows;
  std::vector<Assignment> assignments;
  QueryId source = 0;
  std::vector<ModelProjection> returning;
  std::vector<ExprId> returningInto;
  bool oracleBulkReturning = false;
  std::vector<ExprId> oracleBulkSelectInto;
  std::optional<PostgresReturning<std::string>> postgresReturning;
  std::optional<SourceRange> firebirdReturning;
  std::optional<BasicOutputInto<std::vector<std::string>,std::string,ModelProjection>> outputInto;
  std::vector<std::vector<std::string>> deleteTargets;
  std::vector<ModelConflict> conflicts;
  std::vector<ModelRelation> relations;
  RelationId from = 0, sourceFrom = 0;

  QueryId id = 0;
  NameResolutionContext context;
  std::optional<CouchbaseProjectionMode> couchbaseProjection;
  std::vector<BasicCouchbaseBinding<std::string>> couchbaseBindings;
  std::vector<CouchbaseUpdateTerm> couchbaseUpdates;
  std::optional<CouchbaseInsert> couchbaseInsert;
  std::optional<CouchbaseProjectionMode> couchbaseReturning;
  bool distinct = false;
  std::shared_ptr<const ModelGoogleSqlValueTable> googleSqlValueTable;
  bool accessDistinctRow = false;
  std::optional<SourceRange> irisDistinctBy;
  std::optional<SourceRange> irisNoLock;
  std::vector<ExprId> distinctOn;
  std::shared_ptr<const DistinctSelectionRewrite> distinctSelection;
  bool fixedJoinOrder = false;
  std::vector<ModelExpression> expressions; // ID 0 reserved.
  std::vector<ModelProjection> projections;
  std::vector<ModelTable> tables;
  ExprId where = 0, having = 0, prewhere = 0, qualify = 0, systemTime = 0;
  std::optional<GroupedRowLimit> limitBy;
  ExprId verticaProjectionSegmentation = 0;
  std::optional<CqlReadOptions> cqlRead;
  std::optional<CqlWriteOptions> cqlWrite;
  std::optional<QuestDbLatest> questDbLatest;
  std::optional<QuestDbSample> questDbSample;
  std::optional<TdengineWindow> tdengineWindow;
  std::optional<SourceRange> fabricWarehouseFromFirst;
  std::optional<FabricWarehouseOrderAll> fabricWarehouseOrderAll;
  std::shared_ptr<const FabricWarehouseSnapshot> fabricWarehouseSnapshot;
  bool groupByAll = false;
  std::optional<GroupingSetQuantifier> groupQuantifier;
  bool groupingSetMultiplicityResolved = false;
  bool oracleGroupingKeysResolved = false;
  std::vector<ExprId> groupBy;
  // A member empty vector is the explicit grand-total grouping set.
  // DISTINCT removes duplicate sets when their bound column identities are known.
  std::vector<std::vector<ExprId>> groupingSets;
  std::vector<OrderItem> orderBy;
  std::shared_ptr<const ClickHouseInterpolation> clickHouseInterpolation;
  std::shared_ptr<const SparkPartitioning> sparkPartitioning;
  ExprId limit = 0, offset = 0;
  LimitSyntax limitSyntax = LimitSyntax::None;
  bool limitWithTies = false;
  RowLimitUnit limitUnit = RowLimitUnit::Rows;
  std::optional<RowNumberRange> rowNumberRange;
  std::vector<ModelRowLock> rowLocks;
  ExprId sqlAnywhereStartAt = 0;
  std::optional<BasicSqlAnywhereCursor<std::string>> sqlAnywhereCursor;
  std::optional<KsqlQuery> ksqlQuery;
  ExprId cubridOrderFilter = 0;
  std::optional<BasicCubridIndexHints<std::vector<std::string>>> cubridIndexHints;
  std::optional<Db2ReadOptions> db2Read;
  std::optional<BasicDerbyCursorClause<std::string>> derbyCursor;
  std::optional<SapAseIsolation> sapAseIsolation;
  std::optional<Db2IsolationSetting> db2WriteIsolation;
  std::optional<Db2BusinessPortion> db2BusinessPortion;
  std::optional<Db2IsolationSetting> db2SetIsolation;
  std::optional<Db2LockTimeoutSetting> db2SetLockTimeout;
  std::optional<FirebirdSessionSyntax> firebirdSession;
  std::optional<SqlServerOutput> sqlServerOutput;
  std::optional<OracleHierarchy> hierarchy;
  std::shared_ptr<const ExasolSkyline> exasolSkyline;
  std::shared_ptr<const TeradataSample> teradataSample;
  std::optional<SelectIntoAssignment> selectInto; // Bound routine symbols, never table creation.
  QueryScope scope;
  bool catalogChecked = false;
  bool hasCompositeExpansion = false;
  struct CTE {
    std::string name;
    std::vector<std::string> columns;
    QueryId query = 0;
    std::shared_ptr<const TableDefinition> definition;
    CteMaterialization materialization = CteMaterialization::Default;
    std::optional<BasicCteSearch<std::string>> search;
    std::optional<BasicCteCycle<std::string>> cycle;
  };
  std::vector<CTE> ctes;
  bool recursiveWith = false;
  TableQuerySyntax tableQuery = TableQuerySyntax::None;
  bool valuesQuery = false;
  bool sqlServerValueConstructor = false;
  struct NamedWindow { std::string name; WindowSpec specification; std::vector<ExprId> keys; SourceRange origin; std::optional<WindowSource> source = {}; };
  std::vector<NamedWindow> namedWindows;
  std::optional<SetOperation> setOperation;
  std::optional<MySqlQueryGroup> mySqlQueryGroup = {};
  bool sqlServerAssignsFromSelect() const {
    // The parser requires every item in this SELECT list to be an assignment.
    return kind == StatementKind::Select && !projections.empty() && projections.front().sqlServerAssignment;
  }
};
using ModelSelect = ModelStatement;
struct QueryFeatures {
  bool aggregate=false,window=false;
  bool uncertainRoutine=false,tableFunction=false;
};
// Query-block properties; never descend into a subquery's independent block.
// Nullopt means cancellation, invalid references or the explicit visit cap.
std::optional<QueryFeatures> inspectQueryFeatures(const ModelStatement &,Dialect,
    std::size_t maxVisits=250000,std::function<bool()> shouldStop={});
// A flat owning arena: nested queries/parent scopes refer to 1-based IDs. Copy
// this entire program when retaining nested/correlated queries beyond
// Compilation.
struct ModelProgram {
  static constexpr std::uint32_t formatVersion = 1;
  Dialect sourceDialect = Dialect::PostgreSQL;
  bool mysqlNoBackslashEscapes = false, mysqlPipesAsConcat = false;
  TypeContext types;
  std::vector<ModelSelect> queries;
  std::vector<QueryId> roots;
  SqlExtension sourceExtension = SqlExtension::None;
  DialectProfile sourceProfile() const { return {sourceDialect, sourceExtension}; }
  DialectProfile sourceProfile(const ModelStatement &statement) const {
    return {sourceDialect, statement.h2ActiveMode.value_or(sourceExtension)};
  }
  bool empty() const { return queries.empty(); }
  std::size_t size() const { return queries.size(); }
  const ModelSelect &at(std::size_t i) const { return queries.at(i); }
  const ModelSelect &operator[](std::size_t i) const { return queries[i]; }
  const ModelSelect &front() const { return queries.front(); }
  auto begin() const { return queries.begin(); }
  auto end() const { return queries.end(); }
};
struct SqlServerBatchAnalysis {
  std::vector<std::shared_ptr<const TableDefinition>> resultSets;
  bool resultCountKnown = false;
  std::vector<Diagnostic> advisories;
};
struct Compilation {
  Compilation(Dialect dialect, std::string sql, LanguageOptions options,
              std::string file);
  Dialect dialect;
  LanguageOptions options;
  SourceBuffer source;
  NameResolutionContext names;
  std::vector<Token>
      tokens; // Includes comments for future source-preserving tooling.
  ASTContext ast;
  std::vector<SourceRange>
      identifierRanges; // Source roles for non-destructive formatting.
  std::vector<std::vector<SourceRange>> ddlOptionLists;
  std::vector<SourceRange> ddlOptionKeywords;
  std::vector<SelectStatement> statements;
  ModelProgram model;
  std::vector<Diagnostic> diagnostics;
  std::optional<std::size_t> selectArity;
  std::shared_ptr<const TableDefinition> queryOutput;
  std::shared_ptr<const SqlServerBatchAnalysis> sqlServerBatch;
  bool syntaxValid = false;
  bool ok() const { return syntaxValid && diagnostics.empty(); }
  void report(DiagnosticCode code, SourceRange range, std::string message);
};
std::unique_ptr<Compilation> compile(Dialect dialect, std::string sql,
                                     LanguageOptions options = {},
                                     const CatalogSnapshot *catalog = nullptr,
                                     NameResolutionContext names = {},
                                     std::string file = "<input>");
struct GenerationOptions {
  std::size_t maxBytes = 2 * 1024 * 1024, maxNesting = 128, maxVisits = 250000;
  std::function<bool()> shouldStop;
  struct LocalName {
    std::string scope, name;
    std::size_t positional = 0; // PostgreSQL parameter declared without a name.
  };
  std::vector<LocalName> localNames;
  bool compactExpressions = false;
};
struct GeneratedSql {
  std::string sql;
  std::vector<Diagnostic> diagnostics;
  bool ok() const { return diagnostics.empty(); }
};
// Generates canonical SQL solely from the owning IR. Unsupported constructs or
// unsafe cross-dialect semantics fail atomically with no partial SQL output.
GeneratedSql generateSql(const ModelProgram &, Dialect target,
                         GenerationOptions options = {});
GeneratedSql generateSql(const ModelProgram &, DialectProfile target,
                         GenerationOptions options = {});
// The resolver gets every column name or positional output reference in
// this expression. Returned components are always quoted as identifiers.
using ExpressionColumnResolver = std::function<std::optional<std::vector<std::string>>(QueryId, ExprId)>;
// An optional backend can supply an already rendered nested SELECT, without a semicolon.
using ExpressionQueryResolver = std::function<std::optional<std::string>(QueryId)>;
GeneratedSql generateExpression(const ModelProgram &, QueryId, ExprId, Dialect,
                                GenerationOptions options = {},
                                ExpressionColumnResolver columns = {},
                                ExpressionQueryResolver subqueries = {});
GeneratedSql generateExpression(const ModelProgram &, QueryId, ExprId, DialectProfile,
                                GenerationOptions options = {},
                                ExpressionColumnResolver columns = {},
                                ExpressionQueryResolver subqueries = {});
GeneratedSql generateTypeSql(const BasicTypeSpec<std::vector<std::string>>&,Dialect);
std::string dumpAST(const Compilation &compilation);
std::string dumpModel(const Compilation &compilation,
                      std::size_t maxBytes = 16 * 1024 * 1024);

} // namespace quesail::sql::compiler
