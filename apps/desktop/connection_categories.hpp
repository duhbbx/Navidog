#pragma once

#include "quesail/database_types.hpp"
#include <utility>

namespace quesail::ui {

enum class ConnectionCategory {
    All,
    Relational,
    Analytics,
    Domestic,
    Lightweight,
    Document,
    Graph,
    TimeSeries,
    Messaging,
    Configuration,
    Remote,
    Custom
};

inline constexpr std::pair<ConnectionCategory, const char *> connectionCategories[]{
    {ConnectionCategory::All, "全部"},
    {ConnectionCategory::Relational, "关系型数据库"},
    {ConnectionCategory::Analytics, "数仓与分析"},
    {ConnectionCategory::Domestic, "国产数据库"},
    {ConnectionCategory::Lightweight, "轻量数据库"},
    {ConnectionCategory::Document, "文档、缓存与检索"},
    {ConnectionCategory::Graph, "图与向量"},
    {ConnectionCategory::TimeSeries, "时序数据库"},
    {ConnectionCategory::Messaging, "消息队列"},
    {ConnectionCategory::Configuration, "注册与配置"},
    {ConnectionCategory::Remote, "远程连接"},
    {ConnectionCategory::Custom, "自定义连接"}};

inline ConnectionCategory connectionCategory(DatabaseKind kind) {
    using K = DatabaseKind;
    using C = ConnectionCategory;
    switch (kind) {
    case K::Ssh:
        return C::Remote;
    case K::RisingWave:
    case K::Materialize:
    case K::Cloudberry:
    case K::ClickHouse:
    case K::Databend:
    case K::DatabricksSql:
    case K::SapHana:
    case K::Teradata:
    case K::Vertica:
    case K::Exasol:
    case K::Doris:
    case K::SelectDb:
    case K::StarRocks:
    case K::Redshift:
    case K::Snowflake:
    case K::Trino:
    case K::PrestoSql:
    case K::Hive:
    case K::Kyuubi:
    case K::Impala:
    case K::SparkSql:
    case K::Dremio:
    case K::BigQuery:
    case K::Kylin:
    case K::SingleStore:
    case K::Ignite2:
    case K::Ignite3:
    case K::Salesforce:
    case K::Phoenix:
        return C::Analytics;
    case K::OpenTenBase:
    case K::TiDB:
    case K::OceanBase:
    case K::OceanBaseOracle:
    case K::GoldenDb:
    case K::TdSql:
    case K::PolarDbMySql:
    case K::PolarDbPostgres:
    case K::GreatSql:
    case K::GBase8a:
    case K::GBase8s:
    case K::GBase8c:
    case K::IvorySql:
    case K::MogDb:
    case K::OpenGauss:
    case K::GaussDb:
    case K::KwDb:
    case K::Kingbase:
    case K::HighGo:
    case K::UxDb:
    case K::YashanDb:
    case K::Vastbase:
    case K::Dameng:
    case K::Inceptor:
    case K::ArgoDb:
    case K::Hologres:
    case K::SunDb:
    case K::Oscar:
    case K::XuguDb:
        return C::Domestic;
    case K::SQLite:
    case K::Rqlite:
    case K::Turso:
    case K::CloudflareD1:
    case K::DuckDb:
    case K::Access:
    case K::H2:
    case K::H2Legacy:
        return C::Lightweight;
    case K::Redis:
    case K::Valkey:
    case K::DocumentDb:
    case K::MongoDb:
    case K::DynamoDb:
    case K::Elasticsearch:
    case K::Easysearch:
    case K::OpenSearch:
    case K::Solr:
    case K::Couchbase:
    case K::Firestore:
    case K::CosmosDb:
    case K::RavenDb:
    case K::CouchDb:
    case K::Meilisearch:
    case K::HBase:
    case K::ManticoreSearch:
    case K::ScyllaDb:
    case K::Cassandra:
        return C::Document;
    case K::Qdrant:
    case K::Milvus:
    case K::Weaviate:
    case K::ChromaDb:
    case K::Neo4j:
    case K::NebulaGraph:
        return C::Graph;
    case K::TimescaleDb:
    case K::QuestDb:
    case K::Tdengine:
    case K::CnosDb:
    case K::IoTDb:
    case K::InfluxDb:
    case K::InfluxDb3:
    case K::VictoriaMetrics:
        return C::TimeSeries;
    case K::Pulsar:
    case K::Kafka:
    case K::RocketMq:
    case K::RabbitMq:
    case K::Mqtt:
    case K::Nats:
    case K::Artemis:
    case K::Sqs:
    case K::ServiceBus:
    case K::PubSub:
        return C::Messaging;
    case K::Etcd:
    case K::EtcdV2:
    case K::ZooKeeper:
    case K::Nacos:
    case K::Consul:
        return C::Configuration;
    case K::CustomJdbc:
    case K::JdbcX:
    case K::CustomMySql:
    case K::CustomPostgres:
        return C::Custom;
    default:
        return C::Relational;
    }
}

} // namespace quesail::ui
