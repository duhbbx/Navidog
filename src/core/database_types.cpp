#include "navidog/database_types.hpp"
#include "navidog/http_services.hpp"
#include "navidog/manual_jdbc_profiles.hpp"
#include "navidog/native_wire_profiles.hpp"
#include <QRegularExpression>
#include <array>
namespace navidog {
namespace {
using K=DatabaseKind; using V=DatabaseVersion;
constexpr VersionInfo versions[]{
    {V::NebulaGraph3_8,K::NebulaGraph,"nebula-3-8","NebulaGraph 3.8"},
    {V::RocketMq5,K::RocketMq,"rocketmq5","Apache RocketMQ 5.x"},
    {V::Iris2026,K::Iris,"iris2026","InterSystems IRIS 2026"},
    {V::Cache2018,K::Cache,"cache2018","InterSystems Caché 2018.1"},
    {V::Neo4j5,K::Neo4j,"neo4j5","Neo4j 5.x"},
    {V::IoTDb2,K::IoTDb,"iotdb2","Apache IoTDB 2.x"},
    {V::Cassandra4,K::Cassandra,"cassandra4","Apache Cassandra 4.x"},
    {V::Hive4,K::Hive,"hive4","Apache Hive 4.x"},
    {V::Spark3_5,K::SparkSql,"spark3-5","Apache Spark SQL 3.5"},
    {V::Ignite3_1,K::Ignite3,"ignite3-1","Apache Ignite 3.1"},
    {V::Ignite2_17,K::Ignite2,"ignite2-17","Apache Ignite 2.17"},
    {V::Tdengine3,K::Tdengine,"tdengine3","TDengine 3.x"},
    {V::AccessMdb,K::Access,"access-mdb","Access MDB"},
    {V::AccessAccdb,K::Access,"access-accdb","Access ACCDB"},
    {V::CnosDb2,K::CnosDb,"cnosdb2","CnosDB 2.x"},
    {V::Databend1,K::Databend,"databend1","Databend 1.x"},
    {V::TrinoModern,K::Trino,"trino-modern","Trino 351+"},
    {V::PrestoSql350,K::PrestoSql,"prestosql350","PrestoSQL 350"},
    {V::Etcd3,K::Etcd,"etcd3","etcd 3.x"},
    {V::Etcd2,K::EtcdV2,"etcd2","etcd 2.x"},
    {V::RabbitMq4,K::RabbitMq,"rabbitmq4","RabbitMQ 4.x"},
    {V::Firebird5,K::Firebird,"firebird5","Firebird 5.x"},
    {V::DuckDb1,K::DuckDb,"duckdb1","DuckDB 1.x"},
    {V::DuckDb2,K::DuckDb,"duckdb2","DuckDB 2.x"},
    {V::ClickHouse25,K::ClickHouse,"clickhouse25","ClickHouse 25.x"},
    {V::ClickHouse26,K::ClickHouse,"clickhouse26","ClickHouse 26.x"},
    {V::OpenGauss5,K::OpenGauss,"opengauss5","openGauss 5.x"},
    {V::OpenGauss6,K::OpenGauss,"opengauss6","openGauss 6.x"},
    {V::OpenGauss7,K::OpenGauss,"opengauss7","openGauss 7.x"},
    {V::MongoDb7,K::MongoDb,"mongodb7","MongoDB 7.x"},
    {V::MongoDb8,K::MongoDb,"mongodb8","MongoDB 8.x"},
    {V::Doris2,K::Doris,"doris2","Apache Doris 2.x"},
    {V::Doris3,K::Doris,"doris3","Apache Doris 3.x"},
    {V::Doris4,K::Doris,"doris4","Apache Doris 4.x"},
    {V::StarRocks3,K::StarRocks,"starrocks3","StarRocks 3.x"},
    {V::StarRocks4,K::StarRocks,"starrocks4","StarRocks 4.x"},
    {V::Cockroach24,K::CockroachDb,"cockroachdb24","CockroachDB 24.x"},
    {V::Cockroach25,K::CockroachDb,"cockroachdb25","CockroachDB 25.x"},
    {V::Cockroach26,K::CockroachDb,"cockroachdb26","CockroachDB 26.x"},
    {V::Yugabyte2,K::YugabyteDb,"yugabytedb2","YugabyteDB YSQL 2.x"},
    {V::YugabyteCalendar,K::YugabyteDb,"yugabytedb2025","YugabyteDB 2024+"},
    {V::H2_2,K::H2,"h2_2","H2 2.x"},
    {V::Kingbase8,K::Kingbase,"kingbase8","KingbaseES V8"},
    {V::Kingbase9,K::Kingbase,"kingbase9","KingbaseES V9"},
    {V::UxDb2,K::UxDb,"uxdb2","优炫 UXDB 2.x"},
    {V::Redis6,K::Redis,"redis6","Redis 6.x"},
    {V::Redis7,K::Redis,"redis7","Redis 7.x"},
    {V::Redis8,K::Redis,"redis8","Redis 8.x"},
    {V::PolarMySql5,K::PolarDbMySql,"polar-mysql57","PolarDB MySQL 5.7"},
    {V::PolarMySql8,K::PolarDbMySql,"polar-mysql80","PolarDB MySQL 8.0"},
    {V::PolarPostgres11,K::PolarDbPostgres,"polar-postgres11","PolarDB PostgreSQL 11"},
    {V::PolarPostgres14,K::PolarDbPostgres,"polar-postgres14","PolarDB PostgreSQL 14"},
    {V::PolarPostgres15,K::PolarDbPostgres,"polar-postgres15","PolarDB PostgreSQL 15"},
    {V::PolarPostgres16,K::PolarDbPostgres,"polar-postgres16","PolarDB PostgreSQL 16"},
    {V::PolarPostgres17,K::PolarDbPostgres,"polar-postgres17","PolarDB PostgreSQL 17"},
    {V::GaussDb2,K::GaussDb,"gaussdb2","GaussDB 2.x"},
    {V::Db2_11,K::Db2,"db2_11","Db2 11.x"},
    {V::Db2_12,K::Db2,"db2_12","Db2 12.x"},

    {V::Dameng8,K::Dameng,"dm8","达梦 DM8"},
    {V::SQLite3,K::SQLite,"sqlite3","SQLite 3"},
    {V::MySQL5_7,K::MySQL,"mysql57","MySQL 5.7"},{V::MySQL8_0,K::MySQL,"mysql80","MySQL 8.0"},
    {V::MySQL8_4,K::MySQL,"mysql84","MySQL 8.4"},{V::MySQL9,K::MySQL,"mysql9","MySQL 9.x"},
    {V::MariaDB10_6,K::MariaDB,"mariadb106","MariaDB 10.6"},{V::MariaDB10_11,K::MariaDB,"mariadb1011","MariaDB 10.11"},
    {V::MariaDB11_4,K::MariaDB,"mariadb114","MariaDB 11.4"},{V::MariaDB11_8,K::MariaDB,"mariadb118","MariaDB 11.8"},{V::MariaDB12,K::MariaDB,"mariadb12","MariaDB 12.x"},
    {V::MariaDB13,K::MariaDB,"mariadb13","MariaDB 13.x"},
    {V::PostgreSQL12,K::PostgreSQL,"postgres12","PostgreSQL 12"},{V::PostgreSQL13,K::PostgreSQL,"postgres13","PostgreSQL 13"},
    {V::PostgreSQL14,K::PostgreSQL,"postgres14","PostgreSQL 14"},{V::PostgreSQL15,K::PostgreSQL,"postgres15","PostgreSQL 15"},
    {V::PostgreSQL16,K::PostgreSQL,"postgres16","PostgreSQL 16"},{V::PostgreSQL17,K::PostgreSQL,"postgres17","PostgreSQL 17"},
    {V::PostgreSQL18,K::PostgreSQL,"postgres18","PostgreSQL 18"},{V::PostgreSQL19,K::PostgreSQL,"postgres19","PostgreSQL 19"},
    {V::Oracle11,K::Oracle,"oracle11","Oracle 11"},{V::Oracle12,K::Oracle,"oracle12","Oracle 12"},
    {V::Oracle18,K::Oracle,"oracle18","Oracle 18"},{V::Oracle19,K::Oracle,"oracle19","Oracle 19"},
    {V::Oracle21,K::Oracle,"oracle21","Oracle 21"},{V::Oracle23,K::Oracle,"oracle23","Oracle 23"},{V::Oracle26,K::Oracle,"oracle26","Oracle 26"},
    {V::TiDB6,K::TiDB,"tidb6","TiDB 6.x"},{V::TiDB7,K::TiDB,"tidb7","TiDB 7.x"},
    {V::TiDB8,K::TiDB,"tidb8","TiDB 8.x"},{V::TiDB9,K::TiDB,"tidb9","TiDB 9.x"},
    {V::OceanBase3,K::OceanBase,"oceanbase3","OceanBase 3.x"},{V::OceanBase4,K::OceanBase,"oceanbase4","OceanBase 4.x"},
    {V::OceanBase5,K::OceanBase,"oceanbase5","OceanBase 5.x"},
    {V::SQLServer2008,K::SQLServer,"sqlserver2008","SQL Server 2008"},{V::SQLServer2012,K::SQLServer,"sqlserver2012","SQL Server 2012"},
    {V::SQLServer2014,K::SQLServer,"sqlserver2014","SQL Server 2014"},{V::SQLServer2016,K::SQLServer,"sqlserver2016","SQL Server 2016"},
    {V::SQLServer2017,K::SQLServer,"sqlserver2017","SQL Server 2017"},{V::SQLServer2019,K::SQLServer,"sqlserver2019","SQL Server 2019"},
    {V::SQLServer2022,K::SQLServer,"sqlserver2022","SQL Server 2022"},{V::SQLServer2025,K::SQLServer,"sqlserver2025","SQL Server 2025"}};
constexpr std::array kinds{K::SQLite,K::MySQL,K::PostgreSQL,K::Oracle,K::OceanBase,K::SQLServer,K::MariaDB,K::TiDB,K::OceanBaseOracle,K::Dameng,K::H2,K::Kingbase,K::UxDb,K::Redis,K::PolarDbMySql,K::PolarDbPostgres,K::GaussDb,K::Db2,K::DuckDb,K::ClickHouse,K::OpenGauss,K::MongoDb,K::Doris,K::StarRocks,K::CockroachDb,K::YugabyteDb,K::Firebird,K::RabbitMq,K::Etcd,K::EtcdV2,K::Trino,K::PrestoSql,K::Databend,K::Kafka,K::ZooKeeper,K::CnosDb,K::Access,K::Tdengine,K::Ignite2,K::Ignite3,K::Hive,K::SparkSql,K::Cassandra,K::IoTDb,K::Neo4j,K::Iris,K::Cache,K::RocketMq,K::Spanner,K::SpannerPostgres,K::BigQuery,K::NebulaGraph,K::Rqlite,K::Qdrant,K::Weaviate,K::ChromaDb,K::CouchDb,K::Meilisearch,K::Mqtt,K::Valkey,K::Nats,K::DocumentDb,K::ScyllaDb,K::Ssh};
}
QString databaseKindKey(K kind) {
    if (const auto service=httpServiceInfo(kind)) return QString::fromLatin1(service->key);
    if (const auto preset=nativeWireProfile(kind)) return QString::fromLatin1(preset->key);
    if (const auto preset=manualJdbcProfile(kind)) return QString::fromLatin1(preset->key);
    switch(kind) {
    case K::Rqlite: case K::Qdrant: case K::Weaviate: case K::ChromaDb: case K::CouchDb: case K::Meilisearch:
        return QString::fromLatin1(httpServiceInfo(kind)->key);
    case K::Mqtt:return "mqtt";
    case K::Ssh:return "ssh";
    case K::Nats:return "nats";
    case K::Databend:return "databend";
    case K::CnosDb:return "cnosdb";
    case K::Access:return "access";
    case K::Tdengine:return "tdengine";
    case K::Iris:return "iris";
    case K::Cache:return "intersystems-cache";
    case K::Neo4j:return "neo4j";
    case K::IoTDb:return "iotdb";
    case K::Cassandra:return "cassandra";
    case K::Hive:return "hive";
    case K::SparkSql:return "sparksql";
    case K::Ignite2:return "ignite2";
    case K::Ignite3:return "ignite3";
    case K::NebulaGraph:return "nebula-graph";
    case K::BigQuery:return "bigquery";
    case K::Spanner:return "spanner";
    case K::SpannerPostgres:return "spanner-postgresql";
    case K::RocketMq:return "rocketmq";
    case K::Kafka:return "kafka";
    case K::ZooKeeper:return "zookeeper";
    case K::Trino:return "trino";
    case K::PrestoSql:return "prestosql";
    case K::Etcd:return "etcd";
    case K::EtcdV2:return "etcd-v2";
    case K::RabbitMq:return "rabbitmq";
    case K::Firebird:return "firebird";
    case K::DuckDb:return "duckdb";
    case K::ClickHouse:return "clickhouse";
    case K::OpenGauss:return "opengauss";
    case K::MongoDb:return "mongodb";
    case K::DocumentDb:return "documentdb";
    case K::ScyllaDb:return "scylladb";
    case K::Doris:return "doris";
    case K::StarRocks:return "starrocks";
    case K::CockroachDb:return "cockroachdb";
    case K::YugabyteDb:return "yugabytedb";
    case K::H2:return "h2";
    case K::Kingbase:return "kingbase";
    case K::UxDb:return "uxdb";
    case K::Redis:return "redis";
    case K::Valkey:return "valkey";
    case K::PolarDbMySql:return "polardb-mysql";
    case K::PolarDbPostgres:return "polardb-postgres";
    case K::GaussDb:return "gaussdb";
    case K::Db2:return "db2";
    case K::SQLite:return "sqlite"; case K::MySQL:return "mysql"; case K::PostgreSQL:return "postgres";
    case K::Oracle:return "oracle"; case K::OceanBase:return "oceanbase"; case K::OceanBaseOracle:return "oceanbase-oracle"; case K::SQLServer:return "sqlserver";
    case K::Dameng:return "dameng"; case K::MariaDB:return "mariadb";case K::TiDB:return "tidb";case K::Unknown:return "unknown";
    default: break;
    }
    return "unknown";
}
QString databaseKindName(K kind) {
    if (const auto service=httpServiceInfo(kind)) return QString::fromLatin1(service->name);
    if (const auto preset=nativeWireProfile(kind)) return QString::fromUtf8(preset->name);
    if (const auto preset=manualJdbcProfile(kind)) return QString::fromUtf8(preset->name);
    switch(kind) {
    case K::Etcd:return "etcd";
    case K::EtcdV2:return "etcd（v2 API）";
    case K::Rqlite: case K::Qdrant: case K::Weaviate: case K::ChromaDb: case K::CouchDb: case K::Meilisearch:
        return QString::fromLatin1(httpServiceInfo(kind)->name);
    case K::Mqtt:return "MQTT";
    case K::Ssh:return "SSH";
    case K::Nats:return "NATS JetStream";
    case K::Databend:return "Databend";
    case K::CnosDb:return "CnosDB";
    case K::Access:return "Microsoft Access";
    case K::Tdengine:return "TDengine";
    case K::Iris:return "InterSystems IRIS";
    case K::Cache:return "InterSystems Caché";
    case K::Neo4j:return "Neo4j";
    case K::IoTDb:return "Apache IoTDB";
    case K::Cassandra:return "Apache Cassandra";
    case K::Hive:return "Apache Hive";
    case K::SparkSql:return "Apache Spark SQL";
    case K::Ignite2:return "Apache Ignite 2";
    case K::Ignite3:return "Apache Ignite 3";
    case K::NebulaGraph:return "NebulaGraph";
    case K::BigQuery:return "Google BigQuery";
    case K::Spanner:return "Google Cloud Spanner（GoogleSQL）";
    case K::SpannerPostgres:return "Google Cloud Spanner（PostgreSQL）";
    case K::RocketMq:return "Apache RocketMQ";
    case K::Kafka:return "Apache Kafka";
    case K::ZooKeeper:return "Apache ZooKeeper";
    case K::Trino:return "Trino";
    case K::PrestoSql:return "PrestoSQL";
    case K::RabbitMq:return "RabbitMQ";
    case K::Firebird:return "Firebird";
    case K::DuckDb:return "DuckDB";
    case K::ClickHouse:return "ClickHouse";
    case K::OpenGauss:return "openGauss";
    case K::MongoDb:return "MongoDB";
    case K::DocumentDb:return "Amazon DocumentDB";
    case K::ScyllaDb:return "ScyllaDB";
    case K::Doris:return "Apache Doris";
    case K::StarRocks:return "StarRocks";
    case K::CockroachDb:return "CockroachDB";
    case K::YugabyteDb:return "YugabyteDB YSQL";
    case K::H2:return "H2";
    case K::Kingbase:return "金仓 KingbaseES";
    case K::UxDb:return "优炫 UXDB";
    case K::Redis:return "Redis";
    case K::Valkey:return "Valkey";
    case K::PolarDbMySql:return "PolarDB MySQL";
    case K::PolarDbPostgres:return "PolarDB PostgreSQL";
    case K::GaussDb:return "华为 GaussDB";
    case K::Db2:return "IBM Db2";
    case K::SQLite:return "SQLite"; case K::MySQL:return "MySQL"; case K::PostgreSQL:return "PostgreSQL";
    case K::Oracle:return "Oracle"; case K::OceanBase:return "OceanBase"; case K::OceanBaseOracle:return "OceanBase（Oracle 模式）"; case K::SQLServer:return "SQL Server";
    case K::Dameng:return "达梦 DM8"; case K::MariaDB:return "MariaDB";case K::TiDB:return "TiDB";case K::Unknown:return "未知数据库";
    default: break;
    }
    return "未知数据库";
}
K databaseKindFromKey(const QString& key) { for(auto k:kinds) if(databaseKindKey(k)==key) return k;
    for(const auto &service:httpServiceInfos()) if(key==QString::fromLatin1(service.key)) return service.kind;
    for(const auto &preset:nativeWireProfiles()) if(key==QString::fromLatin1(preset.key)) return preset.kind;
    for(const auto &preset:manualJdbcProfiles()) if(key==QString::fromLatin1(preset.key)) return preset.kind;
    return K::Unknown; }
QString versionKey(V version) { for(const auto& v:versions) if(v.version==version) return v.key; return version==V::Auto ? "auto" : "unknown"; }
QString versionName(V version) { for(const auto& v:versions) if(v.version==version) return v.name; return version==V::Auto ? "自动检测" : "未知版本"; }
V versionFromKey(const QString& key) { for(const auto& v:versions) if(key==v.key) return v.version; return key=="auto" || key.isEmpty() ? V::Auto : V::Unknown; }
QVector<VersionInfo> versionsFor(K kind) {
    QVector<VersionInfo> out;
    const auto family=isOceanBase(kind)?K::OceanBase:kind;
    for(auto v:versions) if(v.kind==family) {
        v.kind=kind;
        out<<v;
    }
    return out;
}
bool versionBelongsTo(V version,K kind) { if(isOceanBase(kind))kind=K::OceanBase; if(version==V::Auto || version==V::Unknown)return true; for(auto v:versions) if(v.version==version) return v.kind==kind; return false; }
std::optional<std::pair<int, int>> mariaDbVersionNumbers(const QString& raw) {
    static const QRegularExpression tagged(R"((?<!\d)(\d+)\.(\d+)(?:\.\d+)?-MariaDB\b)",
                                            QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression numeric(R"(^v?(\d+)\.(\d+)(?:\.\d+)?$)");
    auto match = tagged.match(raw);
    if (!match.hasMatch()) match = numeric.match(raw.trimmed());
    if (!match.hasMatch()) return {};
    bool majorOk = false, minorOk = false;
    const int major = match.captured(1).toInt(&majorOk);
    const int minor = match.captured(2).toInt(&minorOk);
    if (!majorOk || !minorOk || major <= 0) return {};
    return std::pair<int, int>{major, minor};
}
QString distributedMySqlVersionNumber(K kind, const QString &raw) {
    static const QRegularExpression tidb(
        R"((?:^|[- ])TiDB[- ]+v?([0-9]+\.[0-9]+(?:\.[0-9]+)?)(?:[-+ ].*)?$)",
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression oceanbase(
        R"((?:^|[- ])OceanBase(?:_(?:CE|EE))?[- ]+v?([0-9]+\.[0-9]+(?:\.[0-9]+){0,2})(?:[-+ ].*)?$)",
        QRegularExpression::CaseInsensitiveOption);
    // OB_VERSION reports a bare release. Exclude ambiguous MySQL handshake
    // versions such as 5.7.25 when a proxy strips the product label.
    static const QRegularExpression bareOceanBase(
        R"(^v?([0-9]+\.[0-9]+(?:\.[0-9]+){0,2})(?:[-+ ].*)?$)",
        QRegularExpression::CaseInsensitiveOption);
    const auto source = raw.trimmed();
    if (kind == K::TiDB) return tidb.match(source).captured(1);
    if (!isOceanBase(kind)) return {};
    const auto labelled = oceanbase.match(source);
    if (labelled.hasMatch()) return labelled.captured(1);
    if (source.contains("TiDB", Qt::CaseInsensitive) || source.contains("MariaDB", Qt::CaseInsensitive)) return {};
    const auto bare = bareOceanBase.match(source).captured(1);
    if (bare.count('.') == 3 || bare.startsWith("3.") || bare.startsWith("4.") ||
        bare == "5.0" || bare.startsWith("5.0.")) return bare;
    return {};
}
QString openGaussVersionNumber(const QString &raw) {
    static const QRegularExpression labelled(
        R"((?:^|[^A-Za-z])openGauss(?:-lite)?[ /-]+v?([0-9]+\.[0-9]+(?:\.[0-9]+)?)(?=$|[^.0-9]))",
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression bare(R"(^v?([5-7]\.[0-9]+(?:\.[0-9]+)?)(?:[-+][A-Za-z0-9.-]+)?$)");
    const auto product = labelled.match(raw);
    if (product.hasMatch()) return product.captured(1);
    // The native wire version 9.2.4 is separate from the product release.
    return bare.match(raw.trimmed()).captured(1);
}
QString cockroachVersionNumber(const QString &raw) {
    static const QRegularExpression labelled(
        R"((?:^|[^A-Za-z])CockroachDB(?: CCL| OSS)?(?: version)?[ /-]+v?([0-9]+\.[0-9]+(?:\.[0-9]+)?)(?=$|[^.0-9]))",
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression bare(R"(^v?((?:19|[2-9][0-9])\.[0-9]+(?:\.[0-9]+)?)(?:[-+][A-Za-z0-9.-]+)?$)");
    const auto product = labelled.match(raw);
    return product.hasMatch() ? product.captured(1) : bare.match(raw.trimmed()).captured(1);
}
QString yugabyteVersionNumber(const QString &raw) {
    static const QRegularExpression labelled(
        R"((?:-YB-|(?:^|[^A-Za-z])(?:YugabyteDB|YB)(?: version)?[ /-]+v?)([0-9]+\.[0-9]+(?:\.[0-9]+){0,2})(?=$|[^.0-9]))",
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression bare(
        R"(^v?((?:2|20[2-9][0-9])\.[0-9]+(?:\.[0-9]+){0,2})(?:[-+][A-Za-z0-9.-]+)?$)");
    const auto product = labelled.match(raw);
    return product.hasMatch() ? product.captured(1) : bare.match(raw.trimmed()).captured(1);
}
V detectVersion(K kind,const QString& raw) {
    if (kind == K::Access) {
        if (raw.startsWith("V2007") || raw.startsWith("V201")) return V::AccessAccdb;
        if (raw.startsWith("V199") || raw.startsWith("V2000") || raw.startsWith("V2003") || raw.startsWith("GENERIC_JET"))
            return V::AccessMdb;
        return V::Unknown;
    }
    auto source = raw;
    if (kind == K::MariaDB) {
        const auto version = mariaDbVersionNumbers(raw);
        if (!version) return V::Unknown;
        source = QString::number(version->first) + "." + QString::number(version->second);
    } else if (raw.contains("MariaDB", Qt::CaseInsensitive)) {
        return V::Unknown;
    }
    if (kind == K::CockroachDb) {
        source = cockroachVersionNumber(raw);
        if (source.isEmpty()) return V::Unknown;
    } else if (kind == K::YugabyteDb) {
        source = yugabyteVersionNumber(raw);
        if (source.isEmpty()) return V::Unknown;
    } else if (isAnalyticalMySql(kind)) {
        const QString label = kind==K::SelectDb ? "SelectDB" : kind==K::Doris ? "Doris" : "StarRocks";
        const auto match = QRegularExpression("(?:"+label+")(?: version)?[ /-]*v?(\\d+\\.\\d+)",
                                              QRegularExpression::CaseInsensitiveOption).match(raw);
        if (match.hasMatch()) source=match.captured(1);
        else if (!QRegularExpression("^v?\\d+\\.\\d+(?:\\.\\d+)?$").match(raw.trimmed()).hasMatch()) return V::Unknown;
    }
    if (kind == K::TiDB || isOceanBase(kind)) {
        source = distributedMySqlVersionNumber(kind, raw);
        if (source.isEmpty()) return V::Unknown;
    } else if (raw.contains("-TiDB-", Qt::CaseInsensitive) || raw.contains("OceanBase", Qt::CaseInsensitive))
        return V::Unknown;
    if (kind == K::OpenGauss) source = openGaussVersionNumber(raw);
    auto match=QRegularExpression("(?:^|[^0-9])(\\d+)\\.(\\d+)(?:\\.|$|[^0-9])").match(source);
    if(isTrinoFamily(kind)) {
        const auto release = QRegularExpression(R"(^\s*(\d{3,})(?:[^0-9]|$))").match(raw);
        const auto version = release.captured(1).toInt();
        if (kind == K::Trino) return version >= 351 ? V::TrinoModern : V::Unknown;
        return version == 350 ? V::PrestoSql350 : V::Unknown;
    }
    if(!match.hasMatch()) return V::Unknown;
    int major=match.captured(1).toInt(), minor=match.captured(2).toInt();
    switch(kind) {
    case K::Ignite3:return major==3 && minor==1 ? V::Ignite3_1 : V::Unknown;
    case K::RocketMq:return major==5 ? V::RocketMq5 : V::Unknown;
    case K::Iris:return major==2026 ? V::Iris2026 : V::Unknown;
    case K::Cache:return major==2018 && minor==1 ? V::Cache2018 : V::Unknown;
    case K::NebulaGraph:return major==3 && minor==8 ? V::NebulaGraph3_8 : V::Unknown;
    case K::Neo4j:return major==5 ? V::Neo4j5 : V::Unknown;
    case K::IoTDb:return major==2 ? V::IoTDb2 : V::Unknown;
    case K::Cassandra:return major==4 ? V::Cassandra4 : V::Unknown;
    case K::Hive:return major==4 ? V::Hive4 : V::Unknown;
    case K::SparkSql:return major==3 && minor==5 ? V::Spark3_5 : V::Unknown;
    case K::Ignite2:return major==2 && minor==17 ? V::Ignite2_17 : V::Unknown;
    case K::Tdengine:return major==3 ? V::Tdengine3 : V::Unknown;
    case K::CnosDb:return major==2 ? V::CnosDb2 : V::Unknown;
    case K::Databend:return major==1 ? V::Databend1 : V::Unknown;
    case K::Etcd:return major==3 ? V::Etcd3 : V::Unknown;
    case K::EtcdV2:return major==2 ? V::Etcd2 : V::Unknown;
    case K::RabbitMq:return major==4 ? V::RabbitMq4 : V::Unknown;
    case K::Firebird:return major==5 ? V::Firebird5 : V::Unknown;
    case K::DuckDb:return major==1 ? V::DuckDb1 : major==2 ? V::DuckDb2 : V::Unknown;
    case K::ClickHouse:return major==25 ? V::ClickHouse25 : major==26 ? V::ClickHouse26 : V::Unknown;
    case K::OpenGauss:return major==5 ? V::OpenGauss5 : major==6 ? V::OpenGauss6 : major==7 ? V::OpenGauss7 : V::Unknown;
    case K::MongoDb:return major==7 ? V::MongoDb7 : major==8 ? V::MongoDb8 : V::Unknown;
    case K::Doris:return major==2 ? V::Doris2 : major==3 ? V::Doris3 : major==4 ? V::Doris4 : V::Unknown;
    case K::StarRocks:return major==3 ? V::StarRocks3 : major==4 ? V::StarRocks4 : V::Unknown;
    case K::CockroachDb:return major==24 ? V::Cockroach24 : major==25 ? V::Cockroach25 : major==26 ? V::Cockroach26 : V::Unknown;
    case K::YugabyteDb:return major==2 ? V::Yugabyte2 : major>=2024 ? V::YugabyteCalendar : V::Unknown;
    case K::H2:return major==2 ? V::H2_2 : V::Unknown;
    case K::Kingbase:return major==8 ? V::Kingbase8 : major==9 ? V::Kingbase9 : V::Unknown;
    case K::UxDb:return major==2 ? V::UxDb2 : V::Unknown;
    case K::Redis:return major==6 ? V::Redis6 : major==7 ? V::Redis7 : major==8 ? V::Redis8 : V::Unknown;
    case K::PolarDbMySql:return major==5 && minor==7 ? V::PolarMySql5 : major==8 ? V::PolarMySql8 : V::Unknown;
    case K::PolarDbPostgres:
        for(const auto& version:versionsFor(kind))
            if(QString(version.key)=="polar-postgres"+QString::number(major))return version.version;
        return V::Unknown;
    case K::GaussDb:return major==2 ? V::GaussDb2 : V::Unknown;
    case K::Db2:return major==11 ? V::Db2_11 : major==12 ? V::Db2_12 : V::Unknown;
    case K::Dameng:return major==8 ? V::Dameng8 : V::Unknown;
    case K::SQLite:return major==3 ? V::SQLite3 : V::Unknown;
    case K::CustomMySql:
    case K::MySQL:
        if(major==5 && minor==7)return V::MySQL5_7;
        if(major==8 && minor==0)return V::MySQL8_0;
        if(major==8 && minor==4)return V::MySQL8_4;
        return major==9 ? V::MySQL9 : V::Unknown;
    case K::MariaDB:
        if (major == 10 && minor == 6) return V::MariaDB10_6;
        if (major == 10 && minor == 11) return V::MariaDB10_11;
        if (major == 11 && minor == 4) return V::MariaDB11_4;
        if (major == 11 && minor == 8) return V::MariaDB11_8;
        if (major == 12) return V::MariaDB12;
        if (major == 13) return V::MariaDB13;
        return V::Unknown;
    case K::TiDB:
        for(auto v:versionsFor(kind)) if(QString(v.key)=="tidb"+QString::number(major))return v.version;
        break;
    case K::PostgreSQL:
        for(auto v:versionsFor(kind)) if(QString(v.key)=="postgres"+QString::number(major))return v.version;
        break;
    case K::Oracle:
        for(auto v:versionsFor(kind)) if(QString(v.key)=="oracle"+QString::number(major))return v.version;
        break;
    case K::OceanBase: case K::OceanBaseOracle:
        return major==3 ? V::OceanBase3 : major==4 ? V::OceanBase4 : major==5 ? V::OceanBase5 : V::Unknown;
    case K::SQLServer:
        switch(major) { case 10:return V::SQLServer2008;case 11:return V::SQLServer2012;case 12:return V::SQLServer2014;case 13:return V::SQLServer2016;case 14:return V::SQLServer2017;case 15:return V::SQLServer2019;case 16:return V::SQLServer2022;case 17:return V::SQLServer2025;default:break; }
        break;
    case K::Unknown:break;
    }
    return V::Unknown;
}
}
