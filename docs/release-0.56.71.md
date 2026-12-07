# Quesail 0.56.71

- 新增 Valkey、OpenSearch、NATS JetStream、Couchbase、Cloud Firestore、Amazon DocumentDB、Azure Cosmos DB for NoSQL、RavenDB、ScyllaDB、TimescaleDB、RisingWave、Materialize、Apache ActiveMQ Artemis、Amazon SQS、Azure Service Bus 和 Google Cloud Pub/Sub 的连接与首批读取工作流。
- OpenSearch、Elasticsearch 和 Easysearch 共用索引、别名、映射与有界搜索。Couchbase 通过官方 SQL++ Query Service 浏览对象和文档。消息服务先提供资源浏览，JetStream 可按 Stream 序号预览，SQS 读取队列属性无需接收消息。
- 新连接均使用透明的 128 × 128 图标，由连接选择器、驱动管理和导航树共用。NATS C SDK 通过 `QUESAIL_NATS_ROOT` 选配。
- [接入范围与验收记录](driver-candidate-audit.md)记录首版能力和待验证的服务组合。
