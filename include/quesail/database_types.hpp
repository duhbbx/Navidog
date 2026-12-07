#pragma once
#include <QMetaType>
#include <QString>
#include <QVector>
#include <optional>
#include <utility>
namespace quesail {
enum class DatabaseKind { Unknown, SQLite, MySQL, PostgreSQL, Oracle, OceanBase, SQLServer, MariaDB, TiDB, OceanBaseOracle, Dameng, H2, Kingbase, UxDb, Redis, PolarDbMySql, PolarDbPostgres, GaussDb, Db2, DuckDb, ClickHouse, OpenGauss, MongoDb, Doris, StarRocks, CockroachDb, YugabyteDb, Firebird, RabbitMq, Etcd, EtcdV2, Trino, PrestoSql, Databend, Kafka, ZooKeeper, CnosDb, Access, Tdengine, Ignite2, Ignite3, Hive, SparkSql, Cassandra, IoTDb, Neo4j, Iris, Cache, RocketMq, Spanner, SpannerPostgres, BigQuery, NebulaGraph, Rqlite, Qdrant, Weaviate, ChromaDb, CouchDb, Meilisearch,
    CustomJdbc, JdbcX, H2Legacy, Informix, DatabricksSql, SapHana, Teradata, Vertica, Exasol, Snowflake, Redshift,
    Kylin, Kyuubi, Impala, Dremio, Phoenix, GBase8a, GBase8s, YashanDb, SunDb, Oscar, XuguDb, Inceptor, ArgoDb,
    CustomMySql, Dolt, GoldenDb, TdSql, GreatSql, SelectDb, ManticoreSearch, CustomPostgres,
    Cloudberry, OpenTenBase, GBase8c, KwDb, HighGo, Vastbase, QuestDb,
    Elasticsearch, Easysearch, Solr, HBase, Milvus, Pulsar, Consul, VictoriaMetrics, Nacos, InfluxDb, InfluxDb3,
    Turso, CloudflareD1, DynamoDb, Salesforce, Mqtt, Valkey, OpenSearch, Nats, Couchbase, Firestore, DocumentDb, ScyllaDb, CosmosDb, RavenDb, TimescaleDb, RisingWave, Materialize, Artemis, Sqs, ServiceBus, PubSub, Ssh, PolarDbX, Doltgres, IvorySql, MogDb, PolarDbXStandard, HsqlDb, Derby, SingleStore, Hologres };
constexpr bool usesStandardMySqlDialect(DatabaseKind kind) {
    return kind == DatabaseKind::MySQL || kind == DatabaseKind::CustomMySql;
}
constexpr bool usesTranswarpWarehouse(DatabaseKind kind) {
    return kind==DatabaseKind::Inceptor || kind==DatabaseKind::ArgoDb;
}
constexpr bool isMySqlFamily(DatabaseKind kind){return usesStandardMySqlDialect(kind) || kind==DatabaseKind::OceanBase || kind==DatabaseKind::MariaDB || kind==DatabaseKind::TiDB || kind==DatabaseKind::PolarDbMySql || kind==DatabaseKind::PolarDbX || kind==DatabaseKind::PolarDbXStandard || kind==DatabaseKind::GreatSql || kind==DatabaseKind::Dolt || kind==DatabaseKind::TdSql || kind==DatabaseKind::GoldenDb;}
constexpr bool usesDorisOlapSql(DatabaseKind kind) {
    return kind==DatabaseKind::Doris || kind==DatabaseKind::SelectDb;
}
constexpr bool isAnalyticalMySql(DatabaseKind kind) {
    return usesDorisOlapSql(kind) || kind == DatabaseKind::StarRocks;
}
constexpr bool isDistributedPostgres(DatabaseKind kind) {
    return kind == DatabaseKind::CockroachDb || kind == DatabaseKind::YugabyteDb;
}
constexpr bool isFileDatabase(DatabaseKind kind) {
    return kind == DatabaseKind::SQLite || kind == DatabaseKind::DuckDb || kind == DatabaseKind::Access;
}
constexpr bool isEtcd(DatabaseKind kind) {
    return kind == DatabaseKind::Etcd || kind == DatabaseKind::EtcdV2;
}
constexpr bool isGraphDatabase(DatabaseKind kind) {
    return kind == DatabaseKind::Neo4j || kind == DatabaseKind::NebulaGraph;
}
constexpr bool isSearchService(DatabaseKind kind) {
    return kind == DatabaseKind::Elasticsearch || kind == DatabaseKind::Easysearch || kind == DatabaseKind::OpenSearch;
}
constexpr bool isHttpMessageBrowser(DatabaseKind kind) {
    return kind == DatabaseKind::Artemis || kind == DatabaseKind::Sqs ||
        kind == DatabaseKind::ServiceBus || kind == DatabaseKind::PubSub;
}
constexpr bool isHttpMetadataService(DatabaseKind kind) {
    return isHttpMessageBrowser(kind) || kind == DatabaseKind::Rqlite || kind == DatabaseKind::Qdrant || kind == DatabaseKind::Weaviate ||
        kind == DatabaseKind::ChromaDb || kind == DatabaseKind::CouchDb || kind == DatabaseKind::Meilisearch ||
        isSearchService(kind) || kind == DatabaseKind::Couchbase || kind == DatabaseKind::Firestore ||
        kind == DatabaseKind::CosmosDb || kind == DatabaseKind::RavenDb || kind == DatabaseKind::Solr ||
        kind == DatabaseKind::HBase || kind == DatabaseKind::Milvus || kind == DatabaseKind::Pulsar ||
        kind == DatabaseKind::Consul || kind == DatabaseKind::VictoriaMetrics || kind == DatabaseKind::Nacos ||
        kind == DatabaseKind::InfluxDb || kind == DatabaseKind::InfluxDb3 || kind == DatabaseKind::Turso ||
        kind == DatabaseKind::CloudflareD1 || kind == DatabaseKind::DynamoDb || kind == DatabaseKind::Salesforce;
}
constexpr bool isRedisFamily(DatabaseKind kind) {
    return kind == DatabaseKind::Redis || kind == DatabaseKind::Valkey;
}
constexpr bool isMongoFamily(DatabaseKind kind) {
    return kind == DatabaseKind::MongoDb || kind == DatabaseKind::DocumentDb;
}
constexpr bool isCqlFamily(DatabaseKind kind) {
    return kind == DatabaseKind::Cassandra || kind == DatabaseKind::ScyllaDb;
}
constexpr bool usesRemoteSqliteDialect(DatabaseKind kind) {
    return kind == DatabaseKind::Rqlite || kind == DatabaseKind::Turso || kind == DatabaseKind::CloudflareD1;
}
constexpr bool isCommandDatabase(DatabaseKind kind) {
    return isRedisFamily(kind) || isMongoFamily(kind) || kind == DatabaseKind::RabbitMq || kind == DatabaseKind::Kafka || kind == DatabaseKind::Nats ||
        kind == DatabaseKind::ZooKeeper || kind == DatabaseKind::RocketMq || isGraphDatabase(kind) || isEtcd(kind) || (isHttpMetadataService(kind) && !usesRemoteSqliteDialect(kind)) || kind == DatabaseKind::Mqtt;
}
constexpr bool usesExtendedCatalog(DatabaseKind kind) {
    return isAnalyticalMySql(kind) || isDistributedPostgres(kind) ||
        kind == DatabaseKind::DuckDb || kind == DatabaseKind::ClickHouse || kind == DatabaseKind::Firebird;
}
constexpr bool isOceanBase(DatabaseKind kind) {
    return kind == DatabaseKind::OceanBase || kind == DatabaseKind::OceanBaseOracle;
}
constexpr bool usesOracleSql(DatabaseKind kind) {
    return kind == DatabaseKind::Oracle || kind == DatabaseKind::OceanBaseOracle;
}
constexpr bool isStreamingSql(DatabaseKind kind) {
    return kind == DatabaseKind::RisingWave || kind == DatabaseKind::Materialize;
}
constexpr bool usesUpstreamPostgres(DatabaseKind kind) {
    return kind == DatabaseKind::PostgreSQL || kind == DatabaseKind::CustomPostgres || kind == DatabaseKind::TimescaleDb;
}
// These wire drivers expose cluster metadata through a PostgreSQL coordinator.
constexpr bool usesPostgresCoordinator(DatabaseKind kind) {
    return kind == DatabaseKind::OpenTenBase || kind == DatabaseKind::Cloudberry;
}
constexpr bool usesGaussWireCatalog(DatabaseKind kind) {
    return kind == DatabaseKind::Vastbase || kind == DatabaseKind::GBase8c;
}
constexpr bool usesPostgresCatalogDdl(DatabaseKind kind) {
    return usesUpstreamPostgres(kind) || kind == DatabaseKind::PolarDbPostgres || kind == DatabaseKind::IvorySql ||
           kind == DatabaseKind::HighGo || usesGaussWireCatalog(kind) || usesPostgresCoordinator(kind);
}
constexpr bool usesTypedPgwireValues(DatabaseKind kind) {
    return usesPostgresCatalogDdl(kind) || isDistributedPostgres(kind) || kind == DatabaseKind::Doltgres;
}
constexpr bool usesGaussJdbc(DatabaseKind kind) {
    return kind == DatabaseKind::OpenGauss || kind == DatabaseKind::MogDb || kind == DatabaseKind::GaussDb;
}
constexpr bool usesGaussCatalog(DatabaseKind kind) {
    return usesGaussJdbc(kind) || usesGaussWireCatalog(kind);
}
constexpr bool hasGaussDatabaseNode(DatabaseKind kind) {
    return kind == DatabaseKind::MogDb || kind == DatabaseKind::GaussDb;
}
constexpr bool usesRenamedPostgresCatalog(DatabaseKind kind) {
    return kind == DatabaseKind::Kingbase || kind == DatabaseKind::UxDb;
}
constexpr bool usesPostgresDatabaseCatalogJdbc(DatabaseKind kind) {
    return kind == DatabaseKind::GaussDb || usesRenamedPostgresCatalog(kind);
}
constexpr bool usesPostgresJdbcBindings(DatabaseKind kind) {
    return usesGaussJdbc(kind) || usesRenamedPostgresCatalog(kind);
}
constexpr bool usesPostgresResultValues(DatabaseKind kind) {
    return usesTypedPgwireValues(kind) || usesPostgresJdbcBindings(kind);
}
constexpr bool usesNativePostgres(DatabaseKind kind) {
    return usesTypedPgwireValues(kind);
}
constexpr bool usesPostgresCompatibleSql(DatabaseKind kind) {
    return usesNativePostgres(kind) || kind == DatabaseKind::Kingbase ||
           kind == DatabaseKind::UxDb || usesGaussJdbc(kind);
}
constexpr bool usesPostgresTableDesignJdbc(DatabaseKind kind) {
    return kind == DatabaseKind::Kingbase || kind == DatabaseKind::UxDb || kind == DatabaseKind::GaussDb;
}
constexpr bool isH2Family(DatabaseKind kind) {
    return kind==DatabaseKind::H2 || kind==DatabaseKind::H2Legacy;
}
constexpr bool hasJdbcTableObjects(DatabaseKind kind) {
    return usesPostgresTableDesignJdbc(kind) || kind == DatabaseKind::Db2 ||
           isH2Family(kind) || kind == DatabaseKind::HsqlDb || kind == DatabaseKind::Derby || usesGaussJdbc(kind);
}
constexpr bool hasExtendedTableDesigner(DatabaseKind kind) {
    return kind == DatabaseKind::DuckDb || kind == DatabaseKind::Firebird || kind == DatabaseKind::ClickHouse || kind==DatabaseKind::IoTDb ||
           usesGaussJdbc(kind) || isDistributedPostgres(kind);
}
constexpr bool isInterSystems(DatabaseKind kind) {
    return kind == DatabaseKind::Iris || kind == DatabaseKind::Cache;
}
constexpr bool isSpanner(DatabaseKind kind) {
    return kind == DatabaseKind::Spanner || kind == DatabaseKind::SpannerPostgres;
}
constexpr bool usesJdbcCatalog(DatabaseKind kind) {
    return isH2Family(kind) || kind == DatabaseKind::HsqlDb || kind == DatabaseKind::Derby || kind == DatabaseKind::Kingbase ||
           kind == DatabaseKind::UxDb || kind == DatabaseKind::Db2 || usesGaussJdbc(kind) ||
           kind == DatabaseKind::Ignite2 || isInterSystems(kind) || isSpanner(kind);
}
constexpr bool isTrinoFamily(DatabaseKind kind) {
    return kind == DatabaseKind::Trino || kind == DatabaseKind::PrestoSql;
}
constexpr bool usesSparkObjectDialect(DatabaseKind kind) {
    return kind==DatabaseKind::SparkSql || kind==DatabaseKind::Kyuubi;
}

constexpr bool isHiveThrift(DatabaseKind kind) {
    return kind == DatabaseKind::Hive || kind == DatabaseKind::SparkSql;
}
constexpr bool isGenericJdbc(DatabaseKind kind) {
    return kind == DatabaseKind::CustomJdbc || kind == DatabaseKind::JdbcX;
}
constexpr bool isManualJdbc(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::CustomJdbc:
    case DatabaseKind::JdbcX:
    case DatabaseKind::H2Legacy:
    case DatabaseKind::MogDb:
    case DatabaseKind::HsqlDb:
    case DatabaseKind::Derby:
    case DatabaseKind::Informix:
    case DatabaseKind::DatabricksSql:
    case DatabaseKind::SapHana:
    case DatabaseKind::Teradata:
    case DatabaseKind::Vertica:
    case DatabaseKind::Exasol:
    case DatabaseKind::Snowflake:
    case DatabaseKind::Redshift:
    case DatabaseKind::Kylin:
    case DatabaseKind::Kyuubi:
    case DatabaseKind::Impala:
    case DatabaseKind::Dremio:
    case DatabaseKind::Phoenix:
    case DatabaseKind::GBase8a:
    case DatabaseKind::GBase8s:
    case DatabaseKind::YashanDb:
    case DatabaseKind::SunDb:
    case DatabaseKind::Oscar:
    case DatabaseKind::XuguDb:
    case DatabaseKind::Inceptor:
    case DatabaseKind::ArgoDb:
        return true;
    default:
        return false;
    }
}
constexpr bool usesJdbcDriver(DatabaseKind kind) {
    return isManualJdbc(kind) || usesJdbcCatalog(kind) || kind == DatabaseKind::Dameng || isTrinoFamily(kind) || isHiveThrift(kind) || kind == DatabaseKind::Access || kind == DatabaseKind::Neo4j;
}
constexpr bool usesSchemaOnlyJdbc(DatabaseKind kind) {
    return kind == DatabaseKind::Dameng || kind == DatabaseKind::YashanDb;
}
constexpr bool usesSchemaAtConnection(DatabaseKind kind) {
    if (isInterSystems(kind)) return false;
    return usesOracleSql(kind) || usesSchemaOnlyJdbc(kind) || kind==DatabaseKind::Dremio || kind==DatabaseKind::SunDb || kind==DatabaseKind::Oscar || kind==DatabaseKind::SapHana ||
           (usesJdbcCatalog(kind) && !usesPostgresDatabaseCatalogJdbc(kind)) || kind == DatabaseKind::Ignite3 || isHiveThrift(kind) || isCqlFamily(kind) || kind == DatabaseKind::BigQuery;
}
// Version families are stable identifiers. Exact patch/build stays in serverVersion.
enum class DatabaseVersion {
    Auto, Unknown, SQLite3,
    MySQL5_7, MySQL8_0, MySQL8_4, MySQL9,
    PostgreSQL12, PostgreSQL13, PostgreSQL14, PostgreSQL15, PostgreSQL16, PostgreSQL17, PostgreSQL18,
    Oracle11, Oracle12, Oracle18, Oracle19, Oracle21, Oracle23, Oracle26,
    OceanBase3, OceanBase4,
    SQLServer2008, SQLServer2012, SQLServer2014, SQLServer2016, SQLServer2017, SQLServer2019, SQLServer2022, SQLServer2025,
    MariaDB10_6, MariaDB10_11, MariaDB11_4, MariaDB11_8, MariaDB12,
    TiDB6, TiDB7, TiDB8, TiDB9, OceanBase5, Dameng8, H2_2, Kingbase8, Kingbase9, UxDb2, Redis6, Redis7, Redis8,
    PolarMySql5, PolarMySql8, PolarPostgres11, PolarPostgres14, PolarPostgres15, PolarPostgres16, PolarPostgres17,
    GaussDb2, Db2_11, Db2_12, DuckDb1, DuckDb2, ClickHouse25, ClickHouse26, OpenGauss5, OpenGauss6, OpenGauss7,
    MongoDb7, MongoDb8, Doris2, Doris3, Doris4, StarRocks3, StarRocks4, Cockroach24, Cockroach25, Cockroach26, Yugabyte2, YugabyteCalendar, MariaDB13, PostgreSQL19, Firebird5, RabbitMq4, Etcd3, Etcd2, TrinoModern, PrestoSql350, Databend1, CnosDb2, AccessMdb, AccessAccdb, Tdengine3, Ignite2_17, Ignite3_1, Hive4, Spark3_5, Cassandra4, IoTDb2, Neo4j5, Iris2026, Cache2018, RocketMq5, NebulaGraph3_8
};
enum class CredentialSource { Prompt, LocalDocker, Passwordless, SystemStore, LocalEncrypted };
struct VersionInfo { DatabaseVersion version; DatabaseKind kind; const char* key; const char* name; };
QString databaseKindKey(DatabaseKind);
QString databaseKindName(DatabaseKind);
DatabaseKind databaseKindFromKey(const QString&);
QString versionKey(DatabaseVersion);
QString versionName(DatabaseVersion);
DatabaseVersion versionFromKey(const QString&);
DatabaseVersion detectVersion(DatabaseKind,const QString& raw);
std::optional<std::pair<int, int>> mariaDbVersionNumbers(const QString& raw);
QString distributedMySqlVersionNumber(DatabaseKind kind, const QString &raw);
QString openGaussVersionNumber(const QString &raw);
QString cockroachVersionNumber(const QString &raw);
QString yugabyteVersionNumber(const QString &raw);
QVector<VersionInfo> versionsFor(DatabaseKind);
bool versionBelongsTo(DatabaseVersion,DatabaseKind);
}
Q_DECLARE_METATYPE(quesail::DatabaseKind)
Q_DECLARE_METATYPE(quesail::DatabaseVersion)
