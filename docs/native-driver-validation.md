# 数据库驱动验收

接入优先使用远程原生客户端。完整项目顺序见 [产品路线图](product-roadmap.md)。

| 项目 | 连接路径 | 已验证范围 |
| --- | --- | --- |
| Firebird 5 | 官方 fbclient，TCP + WireCrypt | Linux 端服务与 macOS arm64 客户端。使用服务端数据库别名或路径，支持查询、UTF-8、精确数值、BLOB、事务、表、视图、字段、约束和序列。 |
| DuckDB 1.5.4 | 官方 C API | 本地只读文件、运行时库版本、结果上限、单值上限、取消和取消后复用。扩展的自动安装与加载关闭，显式安装和加载仍可用。 |
| H2 | 官方 JDBC | 2.3.232 本地 MVStore、TCP 模式、目录和参数。1.4.200 的自建测试库通过 SQL 导出和导入迁移到 2.3.232 的新文件。 |
| RabbitMQ 4.2.9 | C++ Management HTTP API | macOS arm64 客户端连接独立实例。验证 HTTP、HTTPS 自定义 CA、主机名和凭据错误、虚拟主机、队列、交换机、绑定、就绪消息数量、分页和取消。 [RabbitMQ HTTP API](https://www.rabbitmq.com/docs/http-api-reference) |
| Oracle 23.26.3 | ODPI-C 与 Oracle Instant Client Basic Light 23.26.3 arm64 | 验证服务名、SID、TNS 别名、参数、事务、类型元数据和 OCI 取消。 [Oracle Instant Client](https://www.oracle.com/database/technologies/instant-client/macos-arm64-downloads.html) |
| 达梦 DM8 8.1.3.162 | 官方 JDBC 8.1.3.140 与 Java 25 | 验证 schema、表和字段注释、序列、BLOB、事务、大查询取消及独立会话。双向 TLS 的测试组合在 JDBC 8.1.3.140 和 8.1.5.45 上均返回握手错误 20002，待后续验收。 [达梦 JDBC](https://eco.dameng.com/document/dm/zh-cn/pm/jdbc-rogramming-guide.html) |
| Vastbase 2.2.15 | 候选 pgwire | 测试镜像中的许可已过期，服务未能启动。服务兼容性待验收。 |
| MongoDB Legacy | 现有 libmongoc 2.2.3 | 厂商矩阵覆盖 MongoDB 4.2 至 8.0。4.2.25 在本机自建实例中验证了线协议 8、SCRAM-SHA-1、SCRAM-SHA-256 和基本读写。现有驱动在同进程重连时存在一项错误密码缓存异常，暂未开放独立 Legacy 入口。 [MongoDB C 驱动兼容矩阵](https://www.mongodb.com/docs/drivers/compatibility/?driver-language=c) |

## Firebird 构建与使用

- 将官方客户端 SDK 路径传给 CMake，例如 `-DNAVIDOG_FIREBIRD_ROOT=/path/to/Firebird.framework`。在 macOS 上也可以展开官方安装包并使用 `Firebird.pkg/Payload`。兼容的 CPU 架构由所选 SDK 决定。 [Firebird 5.0.4 官方发布](https://github.com/FirebirdSQL/firebird/releases/tag/v5.0.4)
- 连接页填写主机、端口、服务端别名或路径及凭据。默认端口为 3050。服务端需提供支持 WireCrypt 的认证与加密插件。 [Firebird 配置参考](https://firebirdsql.org/file/documentation/html/en/refdocs/fbconf/firebird-configuration-reference.html)
- macOS 打包只携带远程客户端、SRP 和 ChaCha 插件及相关许可。首批范围为 Firebird 5 远程查询，过程定义、数组结果和二进制参数绑定尚待实现。

## RabbitMQ 使用

- 选择 RabbitMQ 并填写启用了 Management 插件的主机、管理端口和账号。HTTP 默认端口为 15672。HTTPS 请填写实际监听端口，应用验证证书链及主机名，并支持自定义 CA 和服务器名称。
- 展开连接和虚拟主机可查看队列、交换机和绑定。双击集群概览、队列、交换机或绑定显示指标。队列列表分页，虚拟主机列表按响应大小和结果行数限制读取。
- 查询页支持 `{"resource":"overview"}`、`{"resource":"queues","vhost":"/"}`、`{"resource":"exchanges","vhost":"/"}`、`{"resource":"bindings","vhost":"/"}` 或 `{"resource":"vhosts"}`。队列和交换机可附加 `name` 查看单个资源。速率取决于服务端采集数据。
- 当前范围是元数据和指标。消息读取、发布、确认和重入队待后续接入。

## 回归

- `navidog-native-drivers` 的 DuckDB 用例创建临时数据库。Firebird 用例通过 `NAVIDOG_TEST_FIREBIRD_PORT`、`NAVIDOG_TEST_FIREBIRD_DATABASE`、`NAVIDOG_TEST_FIREBIRD_USER` 和 `NAVIDOG_TEST_FIREBIRD_PASSWORD` 连接自建 Firebird 实例。
- `navidog-jdbc` 通过 `NAVIDOG_JDBC_TEST_H2_JAR` 和 `NAVIDOG_JDBC_TEST_H2_1X_JAR` 指定两个 H2 JAR。测试在临时目录内建库和迁移。
- MongoDB 4.2 用例通过 `NAVIDOG_TEST_MONGO_LEGACY_PORT` 和 `NAVIDOG_TEST_MONGO_LEGACY_PASSWORD` 连接启用认证的自建实例，使用账号 `navidog_fixture`。
- RabbitMQ 用例通过 `NAVIDOG_TEST_RABBITMQ_PORT`、`NAVIDOG_TEST_RABBITMQ_TLS_PORT`、`NAVIDOG_TEST_RABBITMQ_CA` 和 `NAVIDOG_TEST_RABBITMQ_PASSWORD` 使用自建实例及 `navidog_monitor` 账号。
