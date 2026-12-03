# Navidog 驱动接入路线图

原 P0–P4 清单覆盖 57 项连接或兼容需求。DBX 截图提供另一套按连接入口统计的清单，覆盖 102 个可见入口。表中的接入方式按厂商文档、可取得的驱动和目标服务版本验证。Navidog 的驱动目录从自身适配器、托管包和本机环境读取状态。

## DBX 截图中的连接入口

以下基线为 Navidog 0.56.42。**现有路径**表示有连接配置与适配器，验收范围见[数据库驱动验收](native-driver-validation.md)。**待接入**统计截图里尚无独立路径的入口，包含三种通用连接配置。多模式产品按截图卡片统计，GBase 的 8a、8s、8c 等分支继续按 P0–P4 单独验收。

DBX 官方仓库的 [配置目录](https://github.com/t8y2/dbx/blob/b465329dbad4a8b39a695902fca12b881db7cd04/plugins/connection-types/profiles/catalog.yaml) 有 111 条配置。0.56.42 对应其中 56 条连接路径，另有 55 条待接入。该目录独立列出 MongoDB Legacy、GBase 变体、H2 2.1 Legacy、Ignite 3、etcd v2、InfluxDB 3.x 等配置。截图底部的 Apache 卡片由仓库素材确认为 Apache Phoenix，继续保留在 P2 验收范围内。

| 截图分类 | 可见入口 | 现有路径 | 待接入 | 待接入入口 |
| --- | ---: | ---: | ---: | --- |
| 关系型 | 16 | 11 | 5 | Informix、Dolt、自定义 JDBC（JDBCX）、自定义 MySQL、自定义 PostgreSQL |
| 数仓分析 | 25 | 10 | 15 | Apache Cloudberry、Databricks SQL、SAP HANA、Teradata、Vertica、Exasol、SelectDB、Redshift、Snowflake、Apache Kyuubi、Apache Impala、Dremio、Apache Kylin、Salesforce、Apache Phoenix |
| 国产数据库 | 22 | 8 | 14 | OpenTenBase、GoldenDB、TDSQL、GreatSQL、GBase、KWDB、HighGo、YashanDB、Vastbase、Inceptor、ArgoDB、SUNDB、OSCAR、XuguDB |
| 轻量数据库 | 7 | 5 | 2 | Turso、Cloudflare D1 |
| 文档、缓存与搜索 | 11 | 5 | 6 | Amazon DynamoDB、Elasticsearch、Easysearch、Apache Solr、Apache HBase、Manticore Search |
| 图谱与向量 | 6 | 5 | 1 | Milvus |
| 时序数据库 | 6 | 3 | 3 | QuestDB、InfluxDB、VictoriaMetrics |
| 消息队列 | 5 | 3 | 2 | Apache Pulsar、MQTT |
| 注册与配置 | 4 | 2 | 2 | Nacos、Consul |
| 合计 | 102 | 52 | 50 | 47 个产品或协议入口，3 个通用配置入口 |

第一轮交付各连接的必填配置、凭据处理和连通性测试。目录、执行和编辑能力按产品逐项补齐。底部被裁切的名称按截图可识别的文字与图标记录。

## 交付顺序

| 阶段 | 项数 | 首批交付 | 完成条件 |
| --- | ---: | --- | --- |
| P0 · 现有驱动与兼容组件 | 11 | 驱动目录、JDBC 与 Java、存储页面。随后验证 DM8、KingbaseES、H2、Oracle 及其余已有驱动 | 现有连接可打开，包版本与状态可追溯。兼容组件分别有自己的版本矩阵和回归 |
| P1 · 关系型与国产数据库 | 15 | HighGo、Vastbase、GoldenDB、Firebird。同期收集 GBase 三个系列的 SDK 与测试环境 | 从连接、目录、查询到类型映射形成闭环，通过后再开放编辑与表设计 |
| P2 · 数仓与分析 | 19 | Trino、Hive、Spark、Databend，随后 Databricks、Snowflake、BigQuery | catalog/schema 浏览、鉴权、分页、限量读取、取消及结果导出可验证 |
| P3 · 图、时序与键值 | 9 | Neo4j、NebulaGraph、TDengine、etcd v3，随后其余产品 | 各类连接有合适的对象树、查询输入和结果视图 |
| P4 · 消息系统 | 3 | Kafka、RabbitMQ、RocketMQ | 浏览资源与消费状态有界。预览、发布和消费管理有各自明确的行为 |

先完成每一阶段的首批闭环。拿到正式驱动、代表性测试服务和授权条款后再排定后续项的交付版本。消息系统的只读资源视图可以与 P3 并行，不依赖图或时序适配。

## P0 · 现有驱动与兼容组件

| 项目 | 仓库基线 | 交付验收 |
| --- | --- | --- |
| 达梦 DM8 | 厂商 JDBC，托管 JAR | 核验服务版本、TLS、schema、注释、序列和事务，覆盖 BLOB 与大结果取消 |
| 金仓 KingbaseES | 厂商 JDBC，托管 JAR | 拆分已验证的服务版本与兼容模式，覆盖类型、元数据和主键 |
| 优炫 UXDB | 厂商 JDBC，连接指定 JAR | 验证厂商 JAR 选择、Java 兼容性、模式目录和未安装提示 |
| OceanBase Oracle Mode | 官方 Connector/C；MySQL 模式使用 libmysqlclient，已验证 CE 4.3.5.5 | MySQL 模式连接与目录、Oracle 模式拒绝 MySQL 租户已验证。Oracle 租户身份、对象目录、NUMBER 与长字段待验证 |
| Oracle | ODPI-C / OCI | 验证服务名、SID、TNS、Instant Client 与平台架构检测。按需求评估 JDBC 连接路径 |
| H2 | 厂商 JDBC，托管 JAR | 覆盖本地 MVStore 和 TCP。校验文件与 JAR 主版本，并在项目自建副本上测试升级 |
| IBM Db2 | JCC Type 4 JDBC，托管 JAR | 先支持 LUW 版本矩阵，验证 schema、DECIMAL、LOB、事务与权限错误 |
| DuckDB | 官方 C API | 核验应用构建包含的库版本、只读文件、扩展依赖、结果上限和查询取消 |
| MongoDB (Legacy) | 当前 libmongoc，已验证 4.2.25 | 线协议 8、SCRAM、读写和错误密码拒绝通过。低于 4.2 的服务器待单独验证 |
| SQL Server legacy compatibility component | 可显式选择 Microsoft ODBC 18 / 17 | 两条路径在 macOS arm64 与 SQL Server 2022 上完成 TLS 回归。旧服务器、OS、驱动与 TLS 组合待验收 |
| SQLite SSH Worker | C++ Worker、libssh2 与 SQLite C API | 设计远端文件 worker，通过 SSH 启动受控的 worker 并走标准输入输出。验证主机密钥、路径、只读、锁竞争、断线和取消，避免用文件下载模拟在线编辑 |

## P1 · 关系型与国产数据库

| 项目 | 拟验证的第一条连接路径 | 交付验收 |
| --- | --- | --- |
| 瀚高 HighGo | 优先验证 PostgreSQL 协议，厂商 JDBC 备用 | 角色、schema、函数、身份认证和厂商扩展 |
| 海量 Vastbase | 厂商 JDBC，验证 pgwire 兼容范围 | 实例版本、大小写、catalog、列类型和兼容模式 |
| 金篆 GoldenDB | 验证 MySQL 协议，厂商 JDBC 备用 | 集群入口、分片对象、DDL 能力和分页 |
| 南大通用 GBase 8a | 对照厂商 SDK 评估 JDBC 与 MySQL 协议 | 按分析集群验证库、列、分布式表和 SQL 差异 |
| 南大通用 GBase 8s | 厂商 JDBC | 服务器名、编码、系统目录和 Informix 兼容类型 |
| 南大通用 GBase 8c | 验证 pgwire，厂商 JDBC 备用 | 节点、schema、对象目录和兼容模式 |
| 科蓝 SUNDB | 厂商 JDBC | URL、认证、数据库元数据和类型 |
| 神通 OSCAR | 厂商 JDBC | URL、标识符大小写、LOB 和对象定义 |
| 崖山 YashanDB | 厂商 JDBC | 服务、schema、NUMBER、LOB 和 Oracle 兼容 SQL |
| 虚谷 XuguDB | 厂商 JDBC | URL、分页、对象目录和驱动授权 |
| Firebird | 官方 fbclient，远程 TCP 与 WireCrypt | 服务端别名或路径、UTF-8、生成器、事务、参数、BLOB 与取消 |
| Microsoft Access | UCanAccess 只读；后续评估 Windows ACE ODBC | MDB/ACCDB 文件、只读浏览、日期/货币字段和锁。写入在副本上单独验收 |
| IBM Informix | 厂商 JDBC | 实例名、DB_LOCALE、系统目录、SERIAL 与事务 |
| InterSystems IRIS | 官方 JDBC 3.11.0，已验证 Community 2026.3.0.212 | Namespace、Schema、精确数值、二进制、Unicode、主键和权限已验证 |
| InterSystems Caché | 独立配置选择匹配服务器的 `cachejdbc.jar`，可选 Java 17 | 旧服务器、JAR、Namespace 与编码待实例验证 |

## P2 · 数仓与分析

| 项目 | 拟验证的第一条连接路径 | 交付验收 |
| --- | --- | --- |
| Databend | 官方 HTTP Query API | session、分页、warehouse、取消和对象目录 |
| Databricks SQL | 官方 JDBC | HTTP path、catalog、schema、OAuth/PAT 和长查询取消 |
| SAP HANA | SAP JDBC | 数据库租户、TLS、schema、列存对象和系统权限 |
| Teradata | 官方 JDBC | 登录机制、会话模式、database 与大结果分页 |
| Vertica | 官方 JDBC | projection 和外表目录、列类型、导出 |
| Exasol | 官方 JDBC | schema 目录、证书校验、并发与取消 |
| Snowflake | 官方 JDBC | account、role、warehouse、OAuth/密钥对和结果分页 |
| Trino | 官方 JDBC，后续评估 HTTP Client Protocol | catalog/schema、身份认证、取消、大结果与复杂类型。[Trino JDBC](https://trino.io/docs/current/client/jdbc.html) |
| Apache Hive | 官方 HiveServer2 JDBC，已验证 4.0.1 binary 与 HTTP | schema、表、视图、分区、有界结果和独立 KDC 的 Kerberos 已验证 |
| Apache Spark | Spark Thrift Server JDBC，已验证 3.5.5 binary | 复用 HiveServer2 传输，独立验证 Spark SQL、spark_catalog、临时视图和取消后复用 |
| Google BigQuery | C++ Jobs REST API | 项目、数据集、区域、分页、作业取消及预算已通过协议测试。真实云端 OAuth 与计费限制待验收。[BigQuery Jobs API](https://cloud.google.com/bigquery/docs/reference/rest/v2/jobs) |
| Google Cloud Spanner | 官方 JDBC 2.50.0，已验证 Emulator 1.5.59 | 两种方言的数据库资源、目录、类型与事务已验证。真实云端 IAM 待验收 |
| Apache Kylin | 官方 JDBC / API，按服务版本验证 | project、模型、对象目录与分析查询 |
| Apache Ignite | Ignite 2.17 官方 JDBC Thin | cache 与 SQL schema、节点发现与类型 |
| Apache Ignite 3 | 官方 C++ 客户端 | 独立的驱动与服务器版本，通过表、tuple、事务和 SQL 验收 |
| 星环 Argo | 先确认版本、官方驱动和传输协议 | 获取测试实例，完成连接、对象目录和基本查询后确定语法范围 |
| 星环 Inceptor | 厂商 JDBC，验证实际 SQL 服务协议 | 认证、catalog、分页和方言差异 |
| PrestoSQL | 为 350 系列验证 PrestoSQL JDBC | 覆盖旧驱动类、URL、认证和分页。Trino 从 351 起更名，将两个范围分别纳入兼容矩阵。[迁移说明](https://trino.io/blog/2021/01/04/migrating-from-prestosql-to-trino) |
| Apache Phoenix JDBC | 先验证 Query Server thin JDBC，评估直连 HBase | namespace、表与索引、复合主键和批量写入 |

## P3 · 图、时序与键值

| 项目 | 拟验证的第一条连接路径 | 交付验收 |
| --- | --- | --- |
| Neo4j | Neo4j 官方 JDBC 和 Bolt，已验证 5.26.34 | Cypher 编辑器、节点/关系/路径、表格与图视图、只读路由。[Neo4j Drivers](https://neo4j.com/docs/bolt/current/neo4j-drivers/) |
| NebulaGraph | 官方 Go SDK 3.8.0，已验证 Community 3.8.0 | 图空间、标签、边类型、nGQL、图结果映射、TLS 及客户端取消。[Nebula Go 客户端](https://github.com/vesoft-inc/nebula-go/tree/v3.8.0) |
| Apache Cassandra | Apache Cassandra C/C++ 与 CQL，已验证 4.1.9 | keyspace、分区键与聚簇键、分页令牌、一致性级别、TLS 与鉴权 |
| TDengine | 官方 WebSocket C 客户端 | 超级表、子表、时间戳精度和时间窗 |
| Apache IoTDB | 官方 C++ Session，已验证 2.0.11 | 树模型路径与测点、表模型目录与类型、时间窗和有界查询已验证 |
| CnosDB | 官方 HTTP SQL API | tenant/database、时间列、TLS 和流式数据类型 |
| etcd | 官方 v3 gRPC Gateway，通过 HTTP(S) 访问 | 前缀、revision、只读查询和可取消 watch |
| etcd 2.x (v2 API) | 旧版 HTTP v2 API，独立配置 | 旧版测试集群、层级 key 和 watch。仅在服务端开启 v2 时可用 |
| Apache ZooKeeper | 官方 C 客户端 | znode 树、ACL、数据字节和 watch 断开清理 |

## P4 · 消息系统

| 项目 | 拟验证的第一条连接路径 | 交付验收 |
| --- | --- | --- |
| Apache Kafka | librdkafka Admin/Consumer | 列出 topic、partition、group 和 lag。用独立预览会话按 offset 读取，关闭业务组 offset 自动提交 |
| Apache RocketMQ | C++ NameServer / Broker Remoting，已验证 5.3.2 | 已验证 Topic、队列、消费组、积压及按 Key 查询消息。单独验证 Proxy 端口拒绝 NameServer 目录请求。Proxy SDK、ACL 和 TLS 待验收 |
| RabbitMQ | Management HTTP API 浏览，AMQP 用于发布和消费 | vhost、queue、exchange、binding 和速率。首批交付元数据和指标，读取消息之前单独定义 ack 与 requeue 行为。[RabbitMQ HTTP API](https://www.rabbitmq.com/docs/http-api-reference) |

## 共用能力与验收

- **驱动与运行时。** 复用仓库的驱动注册表、校验下载和 JDBC Bridge。Bridge 使用 Navidog 当前的 Java 25 构建，后续按厂商验证 JDK 范围。扩展包清单以便记录发行方、许可证、依赖、平台、服务端范围和 SHA-256。后续增加多 JAR 隔离、离线包、下载源配置、存储迁移及运行时进程统计。厂商限制再分发的组件使用官网下载和连接级 JAR。
- **SQL 驱动。** 先跑通显式连接测试、catalog/schema、列和索引、参数化查询、有界分页、取消、导出。再按能力开放写入、事务、DDL、ER 比对、格式化和补全。SQL 方言单独记录支持范围，每项新增语法配成功及失败回归。复用同协议连接代码时保留各产品的元数据和方言差异。
- **专用工作区。** 图数据库补图结果，键值和注册服务提供键或路径树，时序数据库保留时间类型和精度，消息队列使用资源树、指标和预览。首批以浏览为主。写入、消费确认、重置位点与管理操作使用独立权限和明确入口。
- **发布门槛。** 每项记录验证过的客户端、服务器和 OS/架构组合。使用临时服务、官方模拟器或项目专用测试实例，覆盖认证失败、TLS、超时、取消、断线与超大单元格。涉及不兼容的旧服务、云权限、计费或厂商授权时，在该项的测试矩阵内单独记录。
