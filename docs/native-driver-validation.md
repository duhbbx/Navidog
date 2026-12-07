# 数据库驱动验收

接入优先使用远程原生客户端。完整项目顺序见 [产品路线图](product-roadmap.md)。

| 项目 | 连接路径 | 已验证范围 |
| --- | --- | --- |
| MQTT | C++ MQTT 3.1.1 TCP / TLS | 自建 Mosquitto 2.1.4 验证 CONNECT、CONNACK、PING、受信 CA 和错误服务器名称拒绝。发布、订阅和 MQTT 5 待接入。 |
| Solr、Consul、VictoriaMetrics、InfluxDB、DynamoDB | C++ HTTP(S) | 自建 Solr 9.10.0、Consul 1.20.6、VictoriaMetrics 1.120.0、InfluxDB 2.7.12 和 DynamoDB Local 验证连接及服务探测。InfluxDB 验证令牌和错误令牌拒绝。DynamoDB Local 覆盖 ListTables 及签名请求格式，真实 AWS IAM 与 STS 待验收。 |
| Elasticsearch、Easysearch、HBase REST、Milvus、Pulsar Admin、Nacos、InfluxDB 3.x、Turso、Cloudflare D1、Salesforce | C++ HTTP(S) | 自建协议夹具验证请求地址、产品识别、凭据、应用连接测试和服务信息。使用真实厂商实例的兼容性、对象目录和数据操作另行验收。 |
| MySQL / PostgreSQL 协议兼容配置 | 原生 libmysqlclient、libpq | 自建 MySQL 8.4.11 验证自定义配置与受信 CA 加密连接，自建 PostgreSQL 18、QuestDB 9.1.0、Dolt 2.7.9 与 Manticore Search 分别验证连接和基本查询。其余厂商的目标版本、TLS 及专用目录待实测。 |
| 自定义 JDBC、JDBCX、H2 2.1 Legacy 和厂商 JDBC 配置 | 自选 JAR、驱动类及 URL，独立 Java 进程 | 自建 H2 2.3.232 和 2.1.214 验证驱动加载、查询、登录失败、URL 凭据拒绝、配置往返和桌面连接测试。厂商配置共享此通路，仍需分别验证真实服务、TLS 组合与目录细节。 |
| rqlite、Qdrant、Weaviate、ChromaDB、Apache CouchDB、Meilisearch | C++ HTTP(S) | 自建实例全部通过连接、服务版本与服务信息预览。测试服务为 rqlite 10.8.1、Qdrant 1.15.4、Weaviate 1.33.0、ChromaDB API 返回 1.0.0（镜像 1.3.5）、CouchDB 3.5.0、Meilisearch 1.18.0。CouchDB Basic 与 Meilisearch Bearer 分别验证了错误凭据拒绝。各自的数据目录、搜索、写入及云端认证方式待验收。 |
| NebulaGraph 3.8.0 | 官方 Go SDK 3.8.0 生成的 GraphService 客户端 | 自建三服务集群验证认证、图空间、标签、边类型、属性、Unicode、精确 INT64、节点、边、路径及结果上限。自建 TLS Graph Service 验证 CA、错误主机名拒绝。延迟响应测试中停止会关闭客户端连接，服务端查询终止待验收。官方 C++ SDK 的 3.8.0 构建目前面向 Linux。 [NebulaGraph SDK](https://github.com/vesoft-inc/nebula-go/tree/v3.8.0) |
| Google BigQuery | C++ Jobs REST API | 自建协议服务验证数据集、表与视图、参数、精确数值、字节、分页、结果限制、作业区域、扫描预算传递和取消请求。项目自建 BigQuery Emulator 0.8.1 另行验证表与列目录、SQL 作业、NUMERIC、BYTES、Unicode 和结果上限。真实云端 OAuth、计费限制与 JDBC 路径待验收。 [BigQuery Jobs API](https://cloud.google.com/bigquery/docs/reference/rest/v2/jobs) [BigQuery Emulator](https://github.com/goccy/bigquery-emulator/tree/v0.8.1) |
| SQL Server ODBC 17 / 18 显式选择 | Microsoft ODBC 17.12.1.1 与 18.7.2.1，macOS arm64 | 同一个自建 SQL Server 2022 实例分别验证两条驱动路径、未被信任的证书拒绝、测试用加密会话和选项往返保存。SQL Server 2008 至 2016、Windows 旧版本及旧 TLS 矩阵待验收。 [Microsoft ODBC 版本差异](https://learn.microsoft.com/sql/connect/odbc/major-version-differences) |
| Google Cloud Spanner | 官方 JDBC 2.50.0，GoogleSQL 和 PostgreSQL 两种连接配置 | 官方 Emulator 1.5.59 上分别验证方言识别、互选时拒绝、Schema、表、主键、参数、NUMERIC、二进制、Unicode、结果限制和事务回滚。1.5.6 的 GoogleSQL 可查询，现代 JDBC 所需的 `IS_IDENTITY` 字段不可用。真实云端 TLS 和 IAM 待验收。 [Spanner JDBC](https://docs.cloud.google.com/spanner/docs/use-oss-jdbc) |
| Apache RocketMQ 5.3.2 | C++ NameServer / Broker Remoting | 自建实例验证 Broker、Topic、队列、消费组、积压、按 Key 查询、UTF-8 消息体、结果上限及查询前后消费位点一致。查询返回压缩消息体时保留原始字节并标注编码。独立探测 Proxy Remoting 8080，服务明确拒绝 NameServer 的 Topic 列表请求。Proxy SDK 路径、ACL 和 TLS 待验收。 [RocketMQ 管理操作](https://rocketmq.apache.org/docs/cli-admin-tool/) |
| InterSystems IRIS 2026.3.0.212 Community | 官方 JDBC 3.11.0 和 Java 25 | 自建实例验证 Namespace、Schema、表、字段与主键、限定名称预览、19 位有效数字、二进制、Unicode、绑定、回滚和只读账号。最小权限账号可读取获授权对象，删除被服务器拒绝。直连 TLS 待验收。 [InterSystems JDBC](https://docs.intersystems.com/components/csp/docbook/DocBook.UI.Page.cls?KEY=GDRIVE_iris) |
| InterSystems Caché | 独立连接配置，匹配服务器的 `cachejdbc.jar` 与可选 Java 17 | 已验证 IRIS JAR 不可用于该配置。真实 Caché 的旧驱动、协议、Namespace 与编码仍需对应服务器验证。 [Caché JDBC](https://docs.intersystems.com/latest/csp/docbook/DocBook.UI.Page.cls?KEY=BGJD_connecting) |
| Neo4j 5.26.34 Community | Neo4j 官方 JDBC Full Bundle 6.9.1，经 Bolt | 自建实例验证认证、Cypher、数据库、节点标签、关系类型、路径、精确整数、有界结果和只读路由拒绝写入。表格保留原始图结构，图页显示节点和关系。TLS 与企业集群路由待验收。 [Neo4j JDBC](https://neo4j.com/docs/jdbc-manual/current/) |
| OceanBase CE 4.3.5.5 MySQL 模式 | libmysqlclient；官方 Connector/C 单独验证租户识别 | 自建实例用 `root@test` 通过查询、表与列目录、表组和本地索引验证。多行 JSON 执行计划可显示多节点计划树，REPLACE 估算不写入数据。Oracle 模式识别后明确拒绝 MySQL 租户。Oracle 模式实际租户认证、目录和长字段仍需要企业实例。 |
| Apache IoTDB 2.0.11 | 官方 C++ Session SDK 2.0.11 | 自建 IoTDB 独立会话验证树模型数据库、设备、带空格的路径、测点，以及表模型初始数据库、字段类别、DDL 和 BLOB。两种模型验证时间窗、精确 INT64 和行上限。时间戳保留服务端整数刻度。RPC 仍在等待时的主动取消与直连 TLS 待验收。 [IoTDB C++ Session](https://iotdb.apache.org/UserGuide/latest-Table/API/Programming-Cpp-Native-API_apache.html) |
| Apache Cassandra 4.1.9 | Apache Cassandra C/C++ 2.17.1 | 自建实例验证 CQL、Keyspace、表、分区键/聚簇键、绑定、DECIMAL、VARINT、BLOB、一致性级别和两页结果。独立 TLS 实例验证 CA、IP 身份、账号鉴权以及错误 CA 和密码拒绝。客户端停止等待可以取消，服务端已接收的 CQL 仍可能执行。 [Apache Cassandra C/C++](https://github.com/apache/cassandra-cpp-driver) |
| Apache Hive 4.0.1 | 官方 HiveServer2 JDBC standalone 4.0.1 | 自建 binary 和 HTTP 服务分别验证独立会话、Schema、表、视图、字段、真实分区、参数、精确 DECIMAL、二进制及单元格上限。独立 KDC 验证 Java 17 客户端票据、服务主体、真实登录用户名和错主体拒绝。Java 25 继续用于非 Kerberos 连接。 [HiveServer2 JDBC](https://hive.apache.org/docs/latest/user/hiveserver2-clients/) |
| Apache Spark 3.5.5 | Spark Thrift Server，复用 Hive JDBC 4.0.1 | 独立 Spark 实例验证 `spark_catalog`、Schema、表和分区、临时视图会话隔离、精确 DECIMAL、二进制及取消后复用。导航读取当前 Catalog 的 Schema。插件 Catalog 和 HTTP 服务模式待验证。 [Spark Thrift Server](https://spark.apache.org/docs/3.5.6/sql-distributed-sql-engine.html) |
| Apache Ignite 2.17.0 | 官方 JDBC Thin 2.17.0 与独立 Java 25 会话 | 自建实例验证 schema、表、主键、DECIMAL、二进制及 Unicode 参数。TLS 和其他 2.x 版本待验收。 [Ignite 2 JDBC](https://ignite.apache.org/docs/ignite2/latest/SQL/JDBC/jdbc-driver) |
| Apache Ignite 3.1.0 | 官方 C++ SDK 3.1.0 | 独立集群验证 schema、表、字段和主键、参数、分页、精确小数、二进制、时间字段、事务回滚与查询取消。直连 TLS 待验收。 [Ignite 3 安装与客户端](https://ignite.apache.org/docs/ignite3/latest/quick-start/getting-started-guide) |
| TDengine 3.3.6.13 | 3.3.7.5 客户端包中的官方 libtaosws 0.2.1 | 验证 macOS arm64 正常连接、超级表、子表、普通表、标签、纳秒时间、无符号 BIGINT、NCHAR 和时间窗口。WSS 与等待首个响应期间的取消待验收。 [TDengine C/C++ 客户端](https://docs.tdengine.com/developer-guide/connectors-reference/cpp/) |
| SQLite SSH Worker | C++ Worker、libssh2 与 SQLite C API | macOS arm64 Worker 与临时 SSH 服务验证主机密钥、远端路径和目录限制、参数与 BLOB、只读、写锁竞争、取消、会话继续使用和断线事务回滚。 |
| CnosDB 2.4.3.4、2.5.0 | C++ HTTP SQL API | 两个独立实例验证数据库和列目录、时序表、纳秒时间戳、精确 BIGINT 和错误响应。流式分段、引号和结果上限使用本地协议夹具覆盖。经本机 HTTPS 反向代理验证自定义 CA 和主机名拒绝。服务端取消待验收。 [CnosDB REST API](https://docs.cnosdb.com/en/docs/reference/rest_api/) |
| Microsoft Access | UCanAccess 5.2.0 与 Java 25 | 在自建 Access 2000 MDB 和 Access 2010 ACCDB 上验证表和字段、货币、日期、参数和只读约束。回归校验执行后文件字节一致。Windows ACE ODBC、Access 锁竞争和副本写入仍待验收。 [UCanAccess](https://github.com/spannm/ucanaccess) |
| Trino 480 | 官方 JDBC 480 与 Java 25 | 独立 480 服务验证 Catalog、Schema、复杂类型、有界查询、取消和分布式执行计划。Iceberg 测试库覆盖物化视图的创建、刷新、重命名、目录分类和定义读取。 [Trino JDBC](https://trino.io/docs/current/client/jdbc.html) |
| Trino 484 | 官方 JDBC 484 与 Java 25 | 区间类型带字段精度与最多 12 位小数秒。旧 JDBC 协议返回毫秒，托管驱动使用 484 以保留小数位。 [Trino 484 变更](https://trino.io/docs/current/release/release-484.html) |
| PrestoSQL 350 | 官方旧版 JDBC 350 与 Java 25 | 独立 350 服务使用专用 JDBC 类和 URL，验证目录、结果类型、取消、命名预编译语句、会话路径和分布式文本计划。 [迁移说明](https://trino.io/blog/2021/01/04/migrating-from-prestosql-to-trino) |
| Databend v1.2.925-patch-15 | C++ HTTP Query API | 验证独立实例的版本、会话数据库、表和视图目录、分页、结果上限、精确数值与取消。Warehouse 和 HTTPS 配置仍待真实环境验收。 [HTTP API](https://docs.databend.com/developer/apis/http) |
| etcd 3.6.5 | C++ HTTP(S) v3 gRPC Gateway | 独立服务验证自定义 CA、用户名密码登录及权限隔离、二进制键值、前缀、历史 revision 和 watch 取消。 [etcd Gateway](https://etcd.io/docs/v3.6/dev-guide/api_grpc_gateway/) |
| etcd 2.3.8 | C++ HTTP v2 API | 使用旧版独立实例验证层级键、键值读取和 watch 取消。 [etcd v2 API](https://etcd.io/docs/v2.3/api/) |
| Apache Kafka 4.1.1 | librdkafka 2.12.1 | 验证 TCP 下的 Broker、Topic、Partition、消费组、积压、有界预览，预览前后现有消费组位点一致。TLS 和 SASL 组合待另行验收。 [librdkafka](https://github.com/confluentinc/librdkafka) |
| Apache ZooKeeper 3.9.4 | 官方 C 客户端 3.9.4 | 验证 TCP 节点树、Digest ACL、权限拒绝、二进制值、有界读取、watch 事件和取消后重读。首批支持普通 TCP 和复用 SSH 隧道。 [ZooKeeper C API](https://zookeeper.apache.org/doc/r3.9.4/zookeeperProgrammers.html) |
| Firebird 5 | 官方 fbclient，TCP + WireCrypt | Linux 端服务与 macOS arm64 客户端。使用服务端数据库别名或路径，支持 UTF-8、精确数值、BLOB、事务和对象目录。Firebird 5.0.4 环回实例覆盖 PSQL、滚动游标、匿名块、触发器、可查询存储过程、单行返回的 EXECUTE PROCEDURE、动态 SQL 的位置和命名绑定，以及原生估算计划。 |
| DuckDB 1.5.4 | 官方 C API | 本地只读文件、运行时库版本、结果上限、单值上限、取消和取消后复用。扩展的自动安装与加载关闭，显式安装和加载仍可用。 |
| H2 | 官方 JDBC | 2.3.232 本地 MVStore、TCP 模式、目录和参数。1.4.200 的自建测试库通过 SQL 导出和导入迁移到 2.3.232 的新文件。 |
| RabbitMQ 4.2.9 | C++ Management HTTP API | macOS arm64 客户端连接独立实例。验证 HTTP、HTTPS 自定义 CA、主机名和凭据错误、虚拟主机、队列、交换机、绑定、就绪消息数量、分页和取消。 [RabbitMQ HTTP API](https://www.rabbitmq.com/docs/http-api-reference) |
| Oracle 23.26.3 | ODPI-C 与 Oracle Instant Client Basic Light 23.26.3 arm64 | 验证服务名、SID、TNS 别名、参数、事务、类型元数据和 OCI 取消。 [Oracle Instant Client](https://www.oracle.com/database/technologies/instant-client/macos-arm64-downloads.html) |
| 达梦 DM8 8.1.3.162 | 官方 JDBC 8.1.3.140 与 Java 25 | 验证 Schema、注释、序列、BLOB、事务、取消、IDENTITY 和 AUTO_INCREMENT，以及 MERGE 的服务端估算计划。普通账号通过权限过滤的目录区分普通表和分区表的自增类型。双向 TLS 的测试组合在 JDBC 8.1.3.140 和 8.1.5.45 上均返回握手错误 20002，待后续验收。 [达梦 JDBC](https://eco.dameng.com/document/dm/zh-cn/pm/jdbc-rogramming-guide.html) |
| Vastbase 2.2.15 | 候选 pgwire | 测试镜像中的许可已过期，服务未能启动。服务兼容性待验收。 |
| MongoDB Legacy | 现有 libmongoc 2.2.3 | 厂商矩阵覆盖 MongoDB 4.2 至 8.0。4.2.25 在本机自建实例中验证了线协议 8、SCRAM-SHA-1、SCRAM-SHA-256 和基本读写。重新用强制认证的独立 4.2.25 实例验证正常凭据、同进程错误密码拒绝及读写。4.2.25 可沿用当前 MongoDB 入口，低于 4.2 的版本仍待验收。 [MongoDB C 驱动兼容矩阵](https://www.mongodb.com/docs/drivers/compatibility/?driver-language=c) |

## Firebird 构建与使用

- 将官方客户端 SDK 路径传给 CMake，例如 `-DNAVIDOG_FIREBIRD_ROOT=/path/to/Firebird.framework`。在 macOS 上也可以展开官方安装包并使用 `Firebird.pkg/Payload`。兼容的 CPU 架构由所选 SDK 决定。 [Firebird 5.0.4 官方发布](https://github.com/FirebirdSQL/firebird/releases/tag/v5.0.4)
- 连接页填写主机、端口、服务端别名或路径及凭据。默认端口为 3050。服务端需提供支持 WireCrypt 的认证与加密插件。 [Firebird 配置参考](https://firebirdsql.org/file/documentation/html/en/refdocs/fbconf/firebird-configuration-reference.html)
- macOS 打包只携带远程客户端、SRP 和 ChaCha 插件及相关许可。通过远程连接验证了过程定义、字符和整数参数、输出参数及返回行。Firebird ARRAY 支持带边界和多维下标的 SQL。结果预览验证了整数、精确 DECIMAL、布尔、NULL 和截断状态。字符数组、较新的元素类型以及超过原生客户端描述范围的数组仍可在 SQL 中按下标读取。

## RabbitMQ 使用

- 选择 RabbitMQ 并填写启用了 Management 插件的主机、管理端口和账号。HTTP 默认端口为 15672。HTTPS 请填写实际监听端口，应用验证证书链及主机名，并支持自定义 CA 和服务器名称。
- 展开连接和虚拟主机可查看队列、交换机和绑定。双击集群概览、队列、交换机或绑定显示指标。队列列表分页，虚拟主机列表按响应大小和结果行数限制读取。
- 查询页支持 `{"resource":"overview"}`、`{"resource":"queues","vhost":"/"}`、`{"resource":"exchanges","vhost":"/"}`、`{"resource":"bindings","vhost":"/"}` 或 `{"resource":"vhosts"}`。队列和交换机可附加 `name` 查看单个资源。速率取决于服务端采集数据。
- 可浏览消费者、向交换机发布，或使用 Classic 队列的限量读取与重入队。新版消息操作待真实环境验收。

## 回归

- `navidog-native-drivers` 的 DuckDB 用例创建临时数据库。Firebird 用例通过 `NAVIDOG_TEST_FIREBIRD_PORT`、`NAVIDOG_TEST_FIREBIRD_DATABASE`、`NAVIDOG_TEST_FIREBIRD_USER` 和 `NAVIDOG_TEST_FIREBIRD_PASSWORD` 连接自建 Firebird 实例。
- `navidog-jdbc` 通过 `NAVIDOG_JDBC_TEST_H2_JAR` 和 `NAVIDOG_JDBC_TEST_H2_1X_JAR` 指定两个 H2 JAR。测试在临时目录内建库和迁移。
- MongoDB 4.2 用例通过 `NAVIDOG_TEST_MONGO_LEGACY_PORT` 和 `NAVIDOG_TEST_MONGO_LEGACY_PASSWORD` 连接启用认证的自建实例，使用账号 `navidog_fixture`。
- RabbitMQ 用例通过 `NAVIDOG_TEST_RABBITMQ_PORT`、`NAVIDOG_TEST_RABBITMQ_TLS_PORT`、`NAVIDOG_TEST_RABBITMQ_CA` 和 `NAVIDOG_TEST_RABBITMQ_PASSWORD` 使用自建实例及 `navidog_monitor` 账号。

## Kafka 与 ZooKeeper

- Kafka SDK 通过 `-DNAVIDOG_RDKAFKA_ROOT=/path/to/sdk` 指定。连接地址填写可访问的 Broker 公告地址。查询 `{"operation":"preview","topic":"events","partition":0,"offset":"0"}` 从指定分区和位点读取。预览使用独立会话，关闭自动提交与自动储存位点。
- ZooKeeper SDK 通过 `-DNAVIDOG_ZOOKEEPER_ROOT=/path/to/sdk` 指定。SDK 提供 `include/zookeeper/zookeeper.h` 及多线程 `libzookeeper_mt`。上游 CMake 构建的静态 SDK 还需提供同版本 `libhashtable`。填写起始路径后，可运行 `{"operation":"get","path":"/example"}`，并使用 `children`、`stat`、`acl` 与 `watch`。

## SQLite SSH Worker

- 在远端使用 Qt 6 Core、SQLite 3.37 或更高版本及 C++20 构建工具。只构建 Worker 时使用 `cmake -S . -B build-worker -DNAVIDOG_SQLITE_WORKER_ONLY=ON`，随后运行 `cmake --build build-worker` 和 `cmake --install build-worker --prefix <安装目录>`。
- 确保 SSH 非交互会话可从 PATH 找到 `navidog-sqlite-worker`，或将该程序作为专用 SSH 密钥的固定命令，并附加 `--stdio-v1`。可在服务器配置 `NAVIDOG_SQLITE_ROOT` 限制文件访问目录。
- 在 Navidog 新建 SQLite 连接并启用 SSH，填写远端数据库文件的绝对路径。Worker 直接执行读写，保留 SQLite 的文件锁和事务。勾选只读后，Worker 以 SQLite 的只读标志打开文件。
- Worker 通过标准输入输出交换查询与结果。结果行、单元格和单次缓存均有上限，查询取消会发送给远端进程。SSH 断开时会话关闭，未提交的事务由 SQLite 回滚。

## TDengine

- 构建时使用 `-DNAVIDOG_TDENGINE_ROOT=/path/to/sdk`，SDK 目录需包含 `include/taosws.h`。应用在运行时使用连接配置指定的厂家 `libtaosws` 动态库。
- 常规设置填写 taosAdapter 主机和 WebSocket 端口，默认 6041。高级设置选择客户端动态库。展开数据库后可分别浏览超级表、子表和普通表。

## Apache Ignite

- Ignite 2 使用 2.17.0 官方 JDBC Thin。安装托管 JAR 后，填写客户端监听主机、端口和初始 Schema。Java 模块兼容选项限于这个驱动的独立桥接进程。
- 构建 Ignite 3 适配器时设置 `-DNAVIDOG_IGNITE3_ROOT=/path/to/sdk`。若 SDK 安装没有完整的头文件，可用 `-DNAVIDOG_IGNITE3_HEADERS=/path/to/ignite-3/modules/platforms/cpp` 指向匹配版本源码。SDK 路径下的 `share/licenses/ignite3` 可放入上游 LICENSE 和 NOTICE 供打包。

- `navidog-jdbc hiveThriftOwnedFixture` 读取 `NAVIDOG_TEST_HIVE_JAR`、`NAVIDOG_TEST_HIVE_PORT`、`NAVIDOG_TEST_HIVE_HTTP_PORT` 和 `NAVIDOG_TEST_SPARK_THRIFT_PORT`。HTTP 测试配置路径为 `navidog/hive`，每次运行在环回测试服务中创建独立 Schema。

- `navidog-native-driver-tests cassandraOwnedFixture cassandraOwnedTlsAndAuthentication` 使用环回 Cassandra。选配 SDK 前缀 `NAVIDOG_CASSANDRA_ROOT`。本机 ARM 构建使用 Apache C/C++ 2.17.1，构建其 SDK 时适配了 AppleClang 识别和新 OpenSSL 头文件的 const 类型。
- `navidog-jdbc hiveKerberosOwnedFixture` 另外使用 `NAVIDOG_TEST_HIVE_KRB_PORT`、`NAVIDOG_TEST_HIVE_KRB_JAVA`、`NAVIDOG_TEST_HIVE_KRB_CONFIG` 和 `KRB5CCNAME`。客户端使用已取得的票据，服务主体、Java 与 krb5.conf 在连接的高级配置中设置。

- `navidog-native-driver-tests iotDbOwnedModels` 使用 `NAVIDOG_TEST_IOTDB_PORT` 与环回测试账号，覆盖同一 2.0.11 实例中的树与表两种模型。选配 `NAVIDOG_IOTDB_ROOT` 指向官方 SDK 安装目录。

- `navidog-jdbc neo4jOwnedFixture` 使用 `NAVIDOG_TEST_NEO4J_PORT`、`NAVIDOG_TEST_NEO4J_JAR` 和自建实例账号。图结果 UI 由 `navidog-ui-tests graphResultsAppearOnlyForGraphColumns` 验证。
- `navidog-native-driver-tests nebulaOwnedGraph nebulaOwnedTlsAndCancellation` 使用 `NAVIDOG_TEST_NEBULA_PORT`、`NAVIDOG_TEST_NEBULA_TLS_PORT`、`NAVIDOG_TEST_NEBULA_CA`、`NAVIDOG_TEST_NEBULA_BLOCKED_PORT` 和自建实例账号。构建客户端组件需要 Go 1.21 或更高版本。
