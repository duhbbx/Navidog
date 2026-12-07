#include "frontends.hpp"
#include <algorithm>
#include <iterator>
#include <stdexcept>

namespace quesail::sql::compiler {
namespace {

template<class Frontend>
std::unique_ptr<Parser> makeParser(Compilation &compilation) {
  return std::make_unique<Frontend>(compilation);
}

struct FrontendRegistration {
  Dialect dialect;
  const char *name;
  std::unique_ptr<Parser> (*create)(Compilation &);
};

constexpr FrontendRegistration frontends[] = {
    {Dialect::MySQL, "mysql", makeParser<MySQLParser>},
    {Dialect::PostgreSQL, "postgresql", makeParser<PostgreSQLParser>},
    {Dialect::Oracle, "oracle", makeParser<OracleParser>},
    {Dialect::SQLite, "sqlite", makeParser<SQLiteParser>},
    {Dialect::SQLServer, "sqlserver", makeParser<SQLServerParser>},
    {Dialect::MariaDB, "mariadb", makeParser<MariaDBParser>},
    {Dialect::OceanBase, "oceanbase", makeParser<OceanBaseParser>},
    {Dialect::TiDB, "tidb", makeParser<TiDBParser>},
    {Dialect::H2, "h2", makeParser<H2Parser>},
    {Dialect::Db2, "db2", makeParser<Db2Parser>},
    {Dialect::Firebird, "firebird", makeParser<FirebirdParser>},
    {Dialect::Trino, "trino", makeParser<TrinoParser>},
    {Dialect::SparkSql, "sparksql", makeParser<SparkSqlParser>},
    {Dialect::GoogleSql, "googlesql", makeParser<GoogleSqlParser>},
    {Dialect::Snowflake, "snowflake", makeParser<SnowflakeParser>},
    {Dialect::Impala, "impala", makeParser<ImpalaParser>},
    {Dialect::Dremio, "dremio", makeParser<DremioParser>},
    {Dialect::Databend, "databend", makeParser<DatabendParser>},
    {Dialect::Kylin, "kylin", makeParser<KylinParser>},
    {Dialect::SapHana, "sap-hana", makeParser<HanaParser>},
    {Dialect::Phoenix, "phoenix", makeParser<PhoenixParser>},
    {Dialect::Informix, "informix", makeParser<InformixParser>},
    {Dialect::Vertica, "vertica", makeParser<VerticaParser>},
    {Dialect::Teradata, "teradata", makeParser<TeradataParser>},
    {Dialect::Exasol, "exasol", makeParser<ExasolParser>},
    {Dialect::QuestDb, "questdb", makeParser<QuestDbParser>},
    {Dialect::InfluxDb3, "influxdb3", makeParser<InfluxDb3Parser>},
    {Dialect::CnosDb, "cnosdb", makeParser<CnosDbParser>},
    {Dialect::Tdengine, "tdengine", makeParser<TdengineParser>},
    {Dialect::IoTDbTable, "iotdb-table", makeParser<IoTDbTableParser>},
    {Dialect::Ignite2, "ignite2", makeParser<Ignite2Parser>},
    {Dialect::Ignite3, "ignite3", makeParser<Ignite3Parser>},
    {Dialect::Access, "access", makeParser<AccessParser>},
    {Dialect::Iris, "iris", makeParser<InterSystemsParser>},
    {Dialect::Cache, "intersystems-cache", makeParser<InterSystemsParser>},
    {Dialect::HsqlDb, "hsqldb", makeParser<HsqlDbParser>},
    {Dialect::Derby, "derby", makeParser<DerbyParser>},
    {Dialect::IoTDbTree, "iotdb-tree", makeParser<IoTDbTreeParser>},
    {Dialect::Flink, "flink", makeParser<FlinkParser>},
    {Dialect::Cassandra, "cassandra", makeParser<CqlParser>},
    {Dialect::MonetDb, "monetdb", makeParser<MonetDbParser>},
    {Dialect::Ydb, "ydb", makeParser<YdbParser>},
    {Dialect::Drill, "drill", makeParser<DrillParser>},
    {Dialect::Druid, "druid", makeParser<DruidParser>},
    {Dialect::Pinot, "pinot", makeParser<PinotParser>},
    {Dialect::Cubrid, "cubrid", makeParser<CubridParser>},
    {Dialect::SqlAnywhere, "sqlanywhere", makeParser<SqlAnywhereParser>},
    {Dialect::KsqlDb, "ksqldb", makeParser<KsqlDbParser>},
    {Dialect::Netezza, "netezza", makeParser<NetezzaParser>},
    {Dialect::VoltDb, "voltdb", makeParser<VoltDbParser>},
    {Dialect::CouchbaseSql, "couchbase", makeParser<CouchbaseSqlParser>}
};

struct NamedProfile {
  std::string_view name;
  DialectProfile profile;
  std::unique_ptr<Parser> (*create)(Compilation &);
};

constexpr NamedProfile compatibleProfiles[] = {
    {"n1ql", {Dialect::CouchbaseSql, SqlExtension::None}, nullptr},
    {"couchbase-sql++", {Dialect::CouchbaseSql, SqlExtension::None}, nullptr},
    {"duckdb", {Dialect::PostgreSQL, SqlExtension::DuckDb}, makeParser<DuckDbParser>},
    {"clickhouse", {Dialect::MySQL, SqlExtension::ClickHouse}, nullptr},
    {"cockroachdb", {Dialect::PostgreSQL, SqlExtension::CockroachDb}, makeParser<CockroachParser>},
    {"doris", {Dialect::MySQL, SqlExtension::Doris}, nullptr},
    {"selectdb", {Dialect::MySQL, SqlExtension::SelectDb}, nullptr},
    {"starrocks", {Dialect::MySQL, SqlExtension::StarRocks}, nullptr},
    {"yugabytedb", {Dialect::PostgreSQL, SqlExtension::YugabyteDb}, makeParser<YugabyteParser>},
    {"oceanbase-mysql", {Dialect::OceanBase, SqlExtension::None}, nullptr},
    {"mariadb-oracle", {Dialect::MariaDB, SqlExtension::MariaDbOracle}, makeParser<MariaDbOracleParser>},
    {"mariadb-oracle-mode", {Dialect::MariaDB, SqlExtension::MariaDbOracle}, makeParser<MariaDbOracleParser>},
    {"oceanbase-oracle", {Dialect::Oracle, SqlExtension::OceanBaseOracle}, makeParser<OceanBaseOracleParser>},
    {"dameng", {Dialect::Oracle, SqlExtension::Dameng}, makeParser<DamengParser>},
    {"prestosql", {Dialect::Trino, SqlExtension::PrestoSql}, makeParser<PrestoSqlParser>},
    {"athena", {Dialect::Trino, SqlExtension::Athena}, makeParser<AthenaParser>},
    {"opengauss", {Dialect::PostgreSQL, SqlExtension::OpenGauss}, makeParser<OpenGaussParser>},
    {"gaussdb", {Dialect::PostgreSQL, SqlExtension::None}, nullptr},
    {"kingbase", {Dialect::PostgreSQL, SqlExtension::None}, nullptr},
    {"uxdb", {Dialect::PostgreSQL, SqlExtension::None}, nullptr},
    {"polardb-postgres", {Dialect::PostgreSQL, SqlExtension::PolarDbPostgres}, makeParser<PostgreSQLParser>},
    {"polardb-mysql", {Dialect::MySQL, SqlExtension::PolarDbMySql}, nullptr},
    {"greatsql", {Dialect::MySQL, SqlExtension::GreatSql}, nullptr},
    {"db2-zos", {Dialect::Db2, SqlExtension::Db2ForZos}, makeParser<Db2zParser>},
    {"db2zos", {Dialect::Db2, SqlExtension::Db2ForZos}, makeParser<Db2zParser>},
    {"db2-for-zos", {Dialect::Db2, SqlExtension::Db2ForZos}, makeParser<Db2zParser>},
    {"db2i", {Dialect::Db2, SqlExtension::Db2ForI}, makeParser<Db2iParser>},
    {"db2-for-i", {Dialect::Db2, SqlExtension::Db2ForI}, makeParser<Db2iParser>},
    {"ibmi", {Dialect::Db2, SqlExtension::Db2ForI}, makeParser<Db2iParser>},
    {"db2i-system", {Dialect::Db2, SqlExtension::Db2ForISystem}, makeParser<Db2iParser>},
    {"db2-for-i-system", {Dialect::Db2, SqlExtension::Db2ForISystem}, makeParser<Db2iParser>},
    {"vitess", {Dialect::MySQL, SqlExtension::Vitess}, makeParser<VitessParser>},
    {"vtgate", {Dialect::MySQL, SqlExtension::Vitess}, makeParser<VitessParser>},
    {"mysql-ndb", {Dialect::MySQL, SqlExtension::MySqlNdb}, makeParser<MySqlNdbParser>},
    {"ndbcluster", {Dialect::MySQL, SqlExtension::MySqlNdb}, makeParser<MySqlNdbParser>},
    {"dolt", {Dialect::MySQL, SqlExtension::Dolt}, makeParser<DoltParser>},
    {"timescaledb", {Dialect::PostgreSQL, SqlExtension::TimescaleDb}, makeParser<TimescaleDbParser>},
    {"turso", {Dialect::SQLite, SqlExtension::Turso}, nullptr},
    {"cloudflare-d1", {Dialect::SQLite, SqlExtension::CloudflareD1}, makeParser<CloudflareD1Parser>},
    {"rqlite", {Dialect::SQLite, SqlExtension::Rqlite}, nullptr},
    {"custom-mysql", {Dialect::MySQL, SqlExtension::None}, nullptr},
    {"custom-postgres", {Dialect::PostgreSQL, SqlExtension::None}, nullptr},
    {"hive", {Dialect::SparkSql, SqlExtension::Hive}, nullptr},
    {"iotdb", {Dialect::IoTDbTree, SqlExtension::None}, nullptr},
    {"databricks-sql", {Dialect::SparkSql, SqlExtension::DatabricksSql}, nullptr},
    {"bigquery", {Dialect::GoogleSql, SqlExtension::BigQuery}, nullptr},
    {"spanner", {Dialect::GoogleSql, SqlExtension::Spanner}, makeParser<SpannerGoogleSqlParser>},
    {"spanner-postgresql", {Dialect::PostgreSQL, SqlExtension::SpannerPostgres}, makeParser<SpannerPostgresParser>},
    {"redshift", {Dialect::PostgreSQL, SqlExtension::Redshift}, makeParser<RedshiftParser>},
    {"yellowbrick", {Dialect::PostgreSQL, SqlExtension::Yellowbrick}, makeParser<YellowbrickParser>},
    {"greenplum", {Dialect::PostgreSQL, SqlExtension::Greenplum}, makeParser<GreenplumParser>},
    {"cloudberry", {Dialect::PostgreSQL, SqlExtension::Cloudberry}, makeParser<CloudberryParser>},
    {"risingwave", {Dialect::PostgreSQL, SqlExtension::RisingWave}, makeParser<RisingWaveParser>},
    {"materialize", {Dialect::PostgreSQL, SqlExtension::Materialize}, makeParser<MaterializeParser>},
    {"kwdb", {Dialect::PostgreSQL, SqlExtension::KwDb}, makeParser<KwDbParser>},
    {"yashandb", {Dialect::Oracle, SqlExtension::YashanDb}, makeParser<YashanParser>},
    {"tdsql", {Dialect::MySQL, SqlExtension::TdSql}, makeParser<TdSqlParser>},
    {"opentenbase", {Dialect::PostgreSQL, SqlExtension::OpenTenBase}, makeParser<OpenTenBaseParser>},
    {"polardbx", {Dialect::MySQL, SqlExtension::PolarDbX}, makeParser<PolarDbXParser>},
    {"singlestore", {Dialect::MySQL, SqlExtension::SingleStore}, makeParser<SingleStoreParser>},
    {"synapse-dedicated", {Dialect::SQLServer, SqlExtension::SynapseDedicated}, makeParser<SynapseParser>},
    {"fabric-warehouse", {Dialect::SQLServer, SqlExtension::FabricWarehouse}, makeParser<FabricWarehouseParser>},
    {"h2-oracle", {Dialect::H2, SqlExtension::H2Oracle}, makeParser<H2Parser>},
    {"h2-strict", {Dialect::H2, SqlExtension::H2Strict}, makeParser<H2Parser>},
    {"h2-postgresql", {Dialect::H2, SqlExtension::H2Postgres}, makeParser<H2Parser>},
    {"h2-postgres", {Dialect::H2, SqlExtension::H2Postgres}, makeParser<H2Parser>},
    {"h2-mysql", {Dialect::H2, SqlExtension::H2MySql}, makeParser<H2Parser>},
    {"h2-mariadb", {Dialect::H2, SqlExtension::H2MariaDb}, makeParser<H2Parser>},
    {"h2-mssqlserver", {Dialect::H2, SqlExtension::H2MsSqlServer}, makeParser<H2Parser>},
    {"h2-sqlserver", {Dialect::H2, SqlExtension::H2MsSqlServer}, makeParser<H2Parser>},
    {"h2-legacy", {Dialect::H2, SqlExtension::H2LegacyMode}, makeParser<H2Parser>},
    {"h2-db2", {Dialect::H2, SqlExtension::H2Db2}, makeParser<H2Parser>},
    {"h2-derby", {Dialect::H2, SqlExtension::H2Derby}, makeParser<H2Parser>},
    {"h2-hsqldb", {Dialect::H2, SqlExtension::H2HsqlDb}, makeParser<H2Parser>},
    {"microsoft-fabric-warehouse", {Dialect::SQLServer, SqlExtension::FabricWarehouse}, makeParser<FabricWarehouseParser>},
    {"babelfish", {Dialect::SQLServer, SqlExtension::Babelfish}, makeParser<BabelfishParser>},
    {"babelfish-tsql", {Dialect::SQLServer, SqlExtension::Babelfish}, makeParser<BabelfishParser>},
    {"sap-iq", {Dialect::SqlAnywhere, SqlExtension::SapIq}, makeParser<SapIqParser>},
    {"sybase-iq", {Dialect::SqlAnywhere, SqlExtension::SapIq}, makeParser<SapIqParser>},
    {"sap-ase", {Dialect::SQLServer, SqlExtension::SapAse}, makeParser<SapAseParser>},
    {"sybase-ase", {Dialect::SQLServer, SqlExtension::SapAse}, makeParser<SapAseParser>},
    {"firebolt", {Dialect::PostgreSQL, SqlExtension::Firebolt}, makeParser<FireboltParser>},
    {"firebolt-core", {Dialect::PostgreSQL, SqlExtension::FireboltCore}, makeParser<FireboltParser>},
    {"aurora-dsql", {Dialect::PostgreSQL, SqlExtension::AuroraDsql}, makeParser<AuroraDsqlParser>},
    {"alloydb", {Dialect::PostgreSQL, SqlExtension::AlloyDb}, makeParser<AlloyDbParser>},
    {"alloydb-omni", {Dialect::PostgreSQL, SqlExtension::AlloyDb}, makeParser<AlloyDbParser>},
    {"timesten", {Dialect::Oracle, SqlExtension::TimesTen}, makeParser<TimesTenParser>},
    {"timesten-classic", {Dialect::Oracle, SqlExtension::TimesTen}, makeParser<TimesTenParser>},
    {"timesten-scaleout", {Dialect::Oracle, SqlExtension::TimesTenScaleout}, makeParser<TimesTenParser>},
    {"cratedb", {Dialect::PostgreSQL, SqlExtension::CrateDb}, makeParser<CrateDbParser>},
    {"hologres", {Dialect::PostgreSQL, SqlExtension::Hologres}, makeParser<HologresParser>},
    {"gbase8a", {Dialect::MySQL, SqlExtension::GBase8a}, makeParser<GBase8aParser>},
    {"gbase8s", {Dialect::Informix, SqlExtension::GBase8s}, makeParser<GBase8sParser>},
    {"gbase8c", {Dialect::PostgreSQL, SqlExtension::GBase8c}, makeParser<GBase8cParser>},
    {"xugudb", {Dialect::Oracle, SqlExtension::XuguDb}, makeParser<XuguParser>},
    {"goldendb", {Dialect::MySQL, SqlExtension::GoldenDb}, makeParser<GoldenDbParser>},
    {"manticoresearch", {Dialect::MySQL, SqlExtension::ManticoreSearch}, makeParser<ManticoreParser>},
    {"inceptor", {Dialect::SparkSql, SqlExtension::Inceptor}, makeParser<TranswarpParser>},
    {"argodb", {Dialect::SparkSql, SqlExtension::ArgoDb}, makeParser<TranswarpParser>},
    {"doltgres", {Dialect::PostgreSQL, SqlExtension::Doltgres}, makeParser<DoltgresParser>},
    {"edb-postgres-advanced", {Dialect::PostgreSQL, SqlExtension::EdbAdvancedServer}, makeParser<EdbAdvancedServerParser>},
    {"epas", {Dialect::PostgreSQL, SqlExtension::EdbAdvancedServer}, makeParser<EdbAdvancedServerParser>},
    {"ivorysql", {Dialect::PostgreSQL, SqlExtension::IvorySql}, makeParser<IvorySqlParser>},
    {"sundb", {Dialect::Oracle, SqlExtension::SunDb}, makeParser<SunDbParser>},
    {"oscar", {Dialect::Oracle, SqlExtension::Oscar}, makeParser<OscarParser>},
    {"vastbase", {Dialect::PostgreSQL, SqlExtension::Vastbase}, makeParser<VastbaseParser>},
    {"highgo", {Dialect::PostgreSQL, SqlExtension::HighGo}, makeParser<PostgreSQLParser>},
    {"highgo-mysql", {Dialect::MySQL, SqlExtension::HighGoMySql}, makeParser<HighGoMySqlParser>},
    {"scylladb", {Dialect::Cassandra, SqlExtension::ScyllaDb}, makeParser<CqlParser>},
};

const FrontendRegistration *findFrontend(Dialect dialect) {
  const auto found = std::find_if(std::begin(frontends), std::end(frontends),
      [dialect](const auto &entry) { return dialect == entry.dialect; });
  return found == std::end(frontends) ? nullptr : found;
}

bool matchesKey(std::string_view input, std::string_view key) {
  return std::equal(input.begin(), input.end(), key.begin(), key.end(), [](char actual, char expected) {
    if (actual >= 'A' && actual <= 'Z') actual += 'a' - 'A';
    return actual == expected;
  });
}
} // namespace

std::unique_ptr<Parser> createParser(Compilation &compilation) {
  if (compilation.options.extension != SqlExtension::None)
    for (const auto &entry : compatibleProfiles)
      if (entry.create && entry.profile.dialect == compilation.dialect &&
          entry.profile.extension == compilation.options.extension)
        return entry.create(compilation);
  if (const auto *frontend = findFrontend(compilation.dialect)) return frontend->create(compilation);
  throw std::invalid_argument("unregistered SQL dialect");
}

std::string_view dialectProfileName(DialectProfile profile) {
  if (profile.extension != SqlExtension::None)
    for (const auto &entry : compatibleProfiles)
      if (entry.profile.dialect == profile.dialect && entry.profile.extension == profile.extension)
        return entry.name;
  return dialectName(profile.dialect);
}

const char *dialectName(Dialect dialect) {
  if (const auto *frontend = findFrontend(dialect)) return frontend->name;
  return "unknown";
}

std::optional<Dialect> parseDialect(std::string_view name) {
  // Older connection profiles use the key "postgres".
  if (matchesKey(name, "postgres")) return Dialect::PostgreSQL;
  for (const auto &entry : frontends)
    if (matchesKey(name, entry.name)) return entry.dialect;
  return {};
}

std::optional<DialectProfile> parseDialectProfile(std::string_view name) {
  for (const auto &entry : compatibleProfiles)
    if (matchesKey(name, entry.name)) return entry.profile;
  if (const auto dialect = parseDialect(name)) return DialectProfile{*dialect};
  return {};
}

std::string_view openGaussModeName(OpenGaussMode mode) {
  switch (mode) {
  case OpenGaussMode::Oracle: return "A";
  case OpenGaussMode::MySql: return "B";
  case OpenGaussMode::Teradata: return "C";
  case OpenGaussMode::PostgreSql: return "PG";
  }
  return {};
}

std::optional<OpenGaussMode> parseOpenGaussMode(std::string_view name) {
  for (const auto mode : {OpenGaussMode::Oracle, OpenGaussMode::MySql,
                          OpenGaussMode::Teradata, OpenGaussMode::PostgreSql}) {
    const auto canonical = openGaussModeName(mode);
    if (std::equal(name.begin(), name.end(), canonical.begin(), canonical.end(),
                   [](char input, char expected) {
                     return (input >= 'a' && input <= 'z' ? input - ('a' - 'A') : input) == expected;
                   })) return mode;
  }
  return {};
}

} // namespace quesail::sql::compiler
