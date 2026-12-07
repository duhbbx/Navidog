# Quesail 新连接候选

基线为 0.56.66、本地 `main` 提交 `bd417633`。本次核对了驱动注册表、连接实现、[真实服务验收记录](native-driver-validation.md)、[驱动接入路线图](product-roadmap.md)和[工作台功能路线图](workbench-roadmap.md)。以下范围是候选方案，接入和支持结论以之后的真实服务测试为准。

## 0.56.71 接入与验收

以下首版在驱动目录创建连接后，通过对象导航或查询页执行读取。托管服务使用明确提供的凭据，测试使用独立实例或环回协议夹具。

| 项目 | 首版入口与已验证范围 |
| --- | --- |
| Valkey | 有界键扫描、值预览、TTL 和 ACL。Valkey 8.1.12 自建实例通过产品识别、只读 ACL、拒绝错误密码和拒绝写入。 |
| OpenSearch | OpenSearch 2.19.4 自建实例通过索引、别名、mapping、JSON DSL、排序与 `search_after`。与 Elasticsearch、Easysearch 共用读取路径。 |
| NATS JetStream | 选配 `QUESAIL_NATS_ROOT`，当前本机使用 nats.c 3.15.0。NATS 2.11 自建实例通过 Stream、Consumer、按序号预览及业务 Consumer 状态不变的检查。 |
| Couchbase | 使用官方 SQL++ Query Service，常见 HTTP 端口 8093，HTTPS 常见端口 18093。Couchbase 7.6.2 自建实例通过 bucket、scope、collection、文档、有界读取和错误密码。需要查询及目录权限，浏览全集合需要可用索引。 |
| Cloud Firestore | 填项目 ID 或项目 ID / 数据库 ID。支持顶层集合和分页文档读取。通过环回协议夹具，真实账号和规则待验收。 |
| Amazon DocumentDB | 复用 libmongoc，关闭可重试写入并限制目录与只读查询。已用自建 MongoDB 8.2 验证兼容路径和写操作拦截。Amazon 云端集群、鉴权和副本集拓扑待验收。 |
| Cosmos DB for NoSQL | 使用 Azure OAuth 令牌。浏览数据库、容器和有界文档查询，显示 continuation token。已验证环回协议的认证报文及目录路径，真实账户、分区和限流待验收。 |
| RavenDB | 连接配置填写数据库名称。浏览集合及 RQL 分页，可选 PEM 客户端证书。通过环回协议的目录路径验证，真实 RavenDB 的认证和文档读取待验收。 |
| ScyllaDB | 复用 CQL 驱动。ScyllaDB 6.2.3 自建实例通过产品版本识别和 CQL 读取。分片感知路由、版本和 TLS 矩阵另行验收。 |
| TimescaleDB | 复用 PostgreSQL，识别已安装扩展。TimescaleDB 2.32.2 自建实例通过 hypertable 目录与数据读取。 |
| RisingWave | 通过 libpq，浏览 schema、表、物化视图、source、sink，并运行有界查询。真实服务兼容验收待补。 |
| Materialize | 通过 libpq，浏览 schema、表、物化视图、source 和 sink。首版采用有界查询，SUBSCRIBE 独立会话仍在后续计划。真实服务兼容验收待补。 |
| ActiveMQ Artemis | 连接配置填写 Broker 名称。Artemis 2.43 管理 API 已返回真实队列，环回协议测试覆盖应用到管理 API 的只读路径。 |
| Amazon SQS | 使用 AWS 区域与访问密钥，支持 SigV4 队列列表及属性。环回协议验证请求目标和签名作用域，实际 IAM 与临时会话凭据待验收。 |
| Azure Service Bus | ARM 访问令牌和订阅 ID / 资源组 / 命名空间。支持队列、主题和订阅浏览，环回协议验证队列路径。消息 peek 仍在后续计划。 |
| Google Cloud Pub/Sub | 使用 Google Cloud OAuth 令牌和项目 ID。支持 topic、subscription 和元数据分页，环回协议验证资源路径。真实云账号待验收。 |

16 种连接类型各有一枚 128 × 128 的透明 PNG，连接选择器、驱动管理和导航树使用同一映射。可用品牌图形来自 Valkey 官方素材和 Simple Icons，其余图标采用统一的 Lucide 分类图形。素材归属见[图标说明](../resources/database-icons/NOTICE)。

## 先补已有入口

| 范围 | 主干已有能力 | 值得优先补齐 |
| --- | --- | --- |
| 文档与搜索 | MongoDB 已有原生驱动。CouchDB、Elasticsearch、Easysearch、Meilisearch 和 Solr 已有 HTTP 接入，当前共用服务信息工作区 | MongoDB 增加副本集与 SRV 配置，并核验 TLS 和 URI 凭据。搜索类先做索引、别名、字段映射和有界查询。CouchDB 先做库、文档和 Mango 游标 |
| 向量 | Qdrant、Weaviate、ChromaDB、Milvus 已有服务探测 | 从已验证的 Qdrant 自建实例开始，交付集合、字段、样本预览和有界 Top-K |
| 消息 | Kafka 已有主题、消费组和独立预览。RabbitMQ 已有管理 API 的资源和指标。RocketMQ 已验证 Broker 路径下的消息查询。Pulsar 已有管理服务探测，MQTT 已验证 3.1.1 连接和 TLS | Pulsar 增加租户、命名空间、主题、订阅和积压。MQTT 增加独立订阅会话、限量缓冲、主动取消，再单独加发布。沿用既有 Kafka、RabbitMQ 和 RocketMQ 工作区 |
| 云与分布式 | DynamoDB、Turso、Cloudflare D1、rqlite 已有连接配置和探测路径，DynamoDB Local 已覆盖签名及 ListTables | DynamoDB 增加表、键架构和分页读取，并验收真实云 IAM。D1 和 rqlite 补齐按各自权限与一致性语义执行的有界查询 |

## 第一批新增

| 候选 | 估计接入工作量 | 可复用部分与首版验收 |
| --- | --- | --- |
| Valkey | 小 | 复用 Redis 的 hiredis、键工作区和有界 SCAN。新增产品识别和能力矩阵，验收 ACL、键类型、值和 TTL 读取。TLS 随已验证的传输路径开放，首批单节点。集群、代理与 Sentinel 分开验收。[Valkey 迁移文档](https://valkey.io/topics/migration/) |
| OpenSearch | 小至中 | 复用 `HttpJsonTransport` 的认证、TLS、取消和响应大小限制。和 Elasticsearch、Easysearch 共用搜索工作区，分别处理产品识别与版本差异。首版覆盖索引、别名、映射、只读 JSON DSL 和分页，验证权限错误及大响应上限。托管版 IAM 签名单独验收。[CAT Indices API](https://docs.opensearch.org/latest/api-reference/cat/cat-indices/) · [Search API](https://docs.opensearch.org/latest/api-reference/search-apis/search/) |
| NATS JetStream | 中 | 通过官方 `nats.c` 选配组件接入。复用消息资源树和结果模型。首版列出 Stream、Consumer、积压，验证按 Stream 序号读少量已存消息。测试预览前后业务 Consumer 的位点及 pending 不变。Core NATS 的实时订阅另开会话，验收取消和消息缓冲上限。[NATS C 客户端](https://github.com/nats-io/nats.c) · [JetStream API](https://docs.nats.io/reference/jetstream/api/) |
| Couchbase | 中至大 | 评估官方 C++ SDK 的 macOS、Windows 和 Linux 探测与打包。复用文档结果视图，首版浏览 bucket、scope、collection，提供有界 SQL++ 查询或按已知文档键读取。测试无查询权限、缺少索引、TLS、超时和取消。[Couchbase C++ SDK](https://docs.couchbase.com/cxx-sdk/current/hello-world/overview.html) · [SQL++ 查询](https://docs.couchbase.com/cxx-sdk/current/howtos/sqlpp-queries-with-sdk.html) |

**开工顺序。** Valkey 可先验证小范围兼容接入。OpenSearch 适合和 Elasticsearch、Easysearch 的对象目录一起做。NATS JetStream 是消息方向的新增优先项。Couchbase 先验证三平台 SDK 和只读连接，再实现完整文档浏览。

## 第二批候选

### 文档与键值

| 候选 | 接入路径 | 首版与依赖 |
| --- | --- | --- |
| Google Cloud Firestore | Firestore REST | 项目 → 数据库 → 集合 → 文档，支持只读查询、分页及整型、引用、时间戳、嵌套类型。先用 Firebase Emulator Suite，真实服务账号与 OAuth 另行验收。[Firestore REST](https://firebase.google.com/docs/firestore/reference/rest) |
| Amazon DocumentDB | 验证现有 libmongoc 连接代码与厂商兼容矩阵 | 先补 MongoDB 的副本集、TLS 和连接选项。单独测试集群端点、读偏好、重试选项、BSON 和基本过滤，按服务版本记录实际支持范围。[DocumentDB 与 MongoDB 的差异](https://docs.aws.amazon.com/documentdb/latest/devguide/functional-differences.html) |
| Azure Cosmos DB for NoSQL | 官方 Cosmos DB REST | 数据库 → 容器 → 文档，支持显式分区键、有界查询及 continuation token。测试请求速率限制、分页和身份认证。Azure 的 MongoDB 兼容产品按独立连接验收。[Cosmos DB 文档查询 API](https://learn.microsoft.com/en-us/rest/api/documentdb/query-documents) |
| RavenDB | 官方 REST、RQL | 数据库、集合、索引和有界查询。测试证书认证、索引未跟上时的结果提示及分页。[RavenDB 查询 REST API](https://docs.ravendb.net/7.2/client-api/rest-api/queries/query-the-database) |
| ScyllaDB | 用现有 Cassandra CQL 驱动验证兼容范围 | 先做 keyspace、表、主键、有界读取，复用 CQL 类型与分页。Shard-aware 路由、驱动选型及服务端差异独立验收。[ScyllaDB Cassandra 兼容说明](https://docs.scylladb.com/manual/stable/using-scylla/cassandra-compatibility.html) |

### SQL 与时序

| 候选 | 接入路径 | 首版与依赖 |
| --- | --- | --- |
| TimescaleDB | PostgreSQL 连接加产品能力检测 | 从扩展信息视图补 hypertable、chunk 与 continuous aggregate 浏览。用普通 PostgreSQL 回归确认检测与目录互不影响。[TimescaleDB 信息视图](https://www.tigerdata.com/docs/reference/timescaledb/informational-views/hypertables) |
| RisingWave | 验证现有 libpq 与 pgwire 配置 | 独立查询源、汇和物化视图的对象目录。先交付有界 SQL 查询、版本和错误映射，再评估流式衍生功能。[RisingWave 连接示例](https://risingwave.com/blog/risingwave-developer-experience-install-to-first-query/) |
| Materialize | 验证现有 libpq 与其 PostgreSQL 客户端兼容路径 | 首版覆盖集群、源、汇、视图和有界查询。SUBSCRIBE 单独走可取消流式会话，限制缓冲并显示流状态。[Materialize 结果读取](https://materialize.com/docs/serve-results/query-results/) |

### 消息与云队列

| 候选 | 接入路径 | 首版与依赖 |
| --- | --- | --- |
| Apache ActiveMQ Artemis | Jolokia 管理接口，后续评估 AMQP 1.0 | 只读浏览 address、queue、消费者数量及积压。核验管理权限和消息浏览是否影响消费。ActiveMQ Classic 建独立兼容矩阵。[Artemis 管理 API](https://artemis.apache.org/components/artemis/documentation/latest/management.html) |
| Amazon SQS | AWS API 和通用 SigV4 | 首批列队列、属性、积压与死信策略。现有 DynamoDB 签名代码把 POST、根路径和目标头固定在当前服务使用范围，先抽取通用签名或评估官方 SDK，并覆盖临时凭据。ReceiveMessage 会影响消息可见性，放在独立消费功能中。[SQS 队列属性](https://docs.aws.amazon.com/AWSSimpleQueueService/latest/APIReference/API_GetQueueAttributes.html) · [ReceiveMessage](https://docs.aws.amazon.com/AWSSimpleQueueService/latest/APIReference/API_ReceiveMessage.html) |
| Azure Service Bus | 管理接口与 AMQP 1.0 peek | 先做队列、主题、订阅和死信队列。可见的消息浏览用 peek，与会锁定或确认消息的操作分开。验证访问角色、分页与死信子队列。[Service Bus 消息浏览](https://learn.microsoft.com/en-us/azure/service-bus-messaging/message-browsing) |
| Google Cloud Pub/Sub | 官方 API | 首批只读浏览 topic、subscription 和配置。预览需要独立的测试订阅及取消，消费与 ack 另行设计。先用官方仿真器校验资源与消息格式，再验收真实服务身份。[Pub/Sub 仿真器](https://docs.cloud.google.com/pubsub/docs/emulator) |

## 实现与验收

- **兼容配置与独立适配。** Valkey、ScyllaDB 和 TimescaleDB 先复用已有协议工作区，明确连接产品标识与能力差异。Couchbase、NATS 和云消息按独立产品建工作区。以采购、授权和平台依赖为条件的组件先验证可取得的驱动。
- **连接成功后的最小可用范围。** 每项至少交付产品识别、对象目录和一种有边界的读取。对应用实际接入路径测试错误认证、证书与主机名、无访问权限、分页、取消和误连到同协议其他产品。
- **只读消息。** 自建测试队列先填入几条固定消息。浏览前后检查队列状态与既有订阅位点。发布、删除、确认、重入队、重放、改位点分别验收。
- **控制包大小。** OpenSearch 等 HTTP 适配沿用应用网络层。Couchbase 与 NATS 记录各平台客户端依赖、压缩包与安装体积变化，根据构建和验收结果决定内置或分发为选配组件。
