# 数据库驱动验收

首批以远程原生客户端优先。完整项目顺序见 [产品路线图](product-roadmap.md)。

| 项目 | 连接路径 | 首批范围 |
| --- | --- | --- |
| Firebird 5 | 官方 fbclient，TCP + WireCrypt | Linux 端服务与 macOS arm64 客户端。使用服务端数据库别名或路径，支持查询、UTF-8、精确数值、BLOB、事务、表、视图、字段、约束和序列。 |
| DuckDB 1.5.4 | 官方 C API | 本地只读文件、运行时库版本、结果上限、单值上限、取消和取消后复用。扩展的自动安装与加载关闭，显式安装和加载仍可用。 |
| H2 | 官方 JDBC | 2.3.232 本地 MVStore、TCP 模式、目录和参数。1.4.200 的自建测试库通过 SQL 导出和导入迁移到 2.3.232 的新文件。 |
| Vastbase 2.2.15 | 候选 pgwire | 测试镜像中的许可已过期，服务未能启动。服务兼容性待验收。 |
| MongoDB Legacy | 现有 libmongoc 2.2.3 | 厂商矩阵覆盖 MongoDB 4.2 至 8.0。4.2.25 在本机自建实例中验证了线协议 8、SCRAM-SHA-1、SCRAM-SHA-256 和基本读写。现有驱动在同进程重连时存在一项错误密码缓存异常，暂未开放独立 Legacy 入口。 [MongoDB C 驱动兼容矩阵](https://www.mongodb.com/docs/drivers/compatibility/?driver-language=c) |

## Firebird 构建与使用

- 将官方客户端 SDK 路径传给 CMake，例如 `-DNAVIDOG_FIREBIRD_ROOT=/path/to/Firebird.framework`。在 macOS 上也可以展开官方安装包并使用 `Firebird.pkg/Payload`。兼容的 CPU 架构由所选 SDK 决定。 [Firebird 5.0.4 官方发布](https://github.com/FirebirdSQL/firebird/releases/tag/v5.0.4)
- 连接页填写主机、端口、服务端别名或路径及凭据。默认端口为 3050。服务端需提供支持 WireCrypt 的认证与加密插件。 [Firebird 配置参考](https://firebirdsql.org/file/documentation/html/en/refdocs/fbconf/firebird-configuration-reference.html)
- macOS 打包只携带远程客户端、SRP 和 ChaCha 插件及相关许可。首批范围为 Firebird 5 远程查询，过程定义、数组结果和二进制参数绑定尚待实现。

## 回归

- `navidog-native-drivers` 的 DuckDB 用例创建临时数据库。Firebird 用例通过 `NAVIDOG_TEST_FIREBIRD_PORT`、`NAVIDOG_TEST_FIREBIRD_DATABASE`、`NAVIDOG_TEST_FIREBIRD_USER` 和 `NAVIDOG_TEST_FIREBIRD_PASSWORD` 连接自建 Firebird 实例。
- `navidog-jdbc` 通过 `NAVIDOG_JDBC_TEST_H2_JAR` 和 `NAVIDOG_JDBC_TEST_H2_1X_JAR` 指定两个 H2 JAR。测试在临时目录内建库和迁移。
- MongoDB 4.2 用例通过 `NAVIDOG_TEST_MONGO_LEGACY_PORT` 和 `NAVIDOG_TEST_MONGO_LEGACY_PASSWORD` 连接启用认证的自建实例，使用账号 `navidog_fixture`。
