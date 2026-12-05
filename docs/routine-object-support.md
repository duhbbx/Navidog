# 函数、存储过程与触发器

本页记录 0.57.24 的管理范围和 2026-12-05 的验证结果。服务端版本、连接器和账号权限仍决定对象能否创建或读取；界面只展示对应数据库具有的操作。

## 操作入口

- 连接树和对象工作区提供按数据库、Schema、对象类型划分的目录。函数重载显示完整参数类型；Db2 使用 SPECIFIC NAME，IRIS 保留类和成员身份。
- 对象右键菜单提供新建、编辑定义、删除、属性、刷新和复制。独立编译仅在服务器提供该操作时出现；其他数据库在保存时由服务器解析或编译。
- 定义标签页提供保存、重新读取、参数、生成调用 SQL、属性及适用的编译操作。触发器随数据写入执行，不提供直接调用。
- 只读连接和 HTTP 连接不提供源码写入。缺少完整源码、外部部署内容或必要权限时，拒绝以不完整定义覆盖对象。
- 保存前重新核对服务器定义和对象身份。事务型 DDL 失败会回滚；需要删除重建的数据库会尝试恢复原定义、选项和授权。恢复失败时明确提示重新读取核对。
- 草稿保存参数元数据和对象定位信息。缺少参数元数据的旧草稿须重新读取后才能生成调用 SQL。

## 已用隔离数据库验证

“管理”包括目录、读取、新建、修改和删除。自动化集成测试使用每次新建的临时数据库或容器，不读取和连接已保存的用户数据库。

| 数据库 / 验证版本 | 函数 | 存储过程 | 触发器 | 说明 |
| --- | --- | --- | --- | --- |
| PostgreSQL 18 / TimescaleDB PG16 | 管理 | 管理 | 管理 | OID 和签名定位；签名变更回滚；触发器函数与触发器分别管理 |
| YugabyteDB 2026.1 | 管理 | 管理 | 管理 | 默认 DDL 自动提交；保持参数签名，可修改默认值；触发器重建失败补偿恢复 |
| CockroachDB 25.2 | 管理 | 管理 | 管理 | 专用完整定义目录；触发器 DDL 自动提交，失败补偿恢复 |
| Doltgres 1.4 | 管理 | 管理 | 管理 | 兼容其参数数组和类型目录；不展示未支持的触发器状态切换 |
| MySQL 8.4 / MariaDB 11.4 / GreatSQL 8.4 | 管理 | 管理 | 管理 | 保留 SQL mode、字符集、排序规则及例程执行授权；失败恢复 |
| OceanBase MySQL 4.3 | 管理 | 管理 | 管理 | 修复例程授权目录排序规则冲突；验证授权和失败恢复 |
| Dolt | 不提供 | 管理 | 管理 | 按引擎实际能力提供菜单 |
| Oracle Free / 达梦 DM8 | 管理、编译 | 管理、编译 | 管理、编译 | 达梦从 GET_DDL 读取完整定义；编译后检查对象状态 |
| openGauss | 管理 | 管理 | 管理 | 适配返回表形式的完整定义；不展示 GaussDB 专有独立编译操作 |
| SQL Server 2022 | 管理 | 管理 | 管理 | 保留 ANSI_NULLS、QUOTED_IDENTIFIER、禁用状态和 First/Last 顺序 |
| Db2 11.5.9 / JCC 12.1.3 | SQL 例程管理 | SQL 例程管理 | 管理 | 保留 SPECIFIC NAME、SQL PATH、创建 Schema；外部语言源码只读 |
| Firebird 3.0.13 / 5.0.4 | PSQL 管理 | PSQL 管理 | PSQL DML 管理 | 保留参数域、默认值、可空性、排序规则、安全模式和触发器状态；可选过程生成 SELECT 调用 |
| OSCAR 7.0.8 | 管理、编译 | 管理、编译 | DML 管理及状态切换 | 原生 OID 与签名定位，保留默认值、AUTHID、OUT / IN OUT 与执行授权；同名重载无独立编译；内部 WHEN 表达式只能读取主体并禁止保存 |
| H2 2.1.214 / 2.3.232 | ALIAS 管理 | 与 ALIAS 共用目录 | 当前及 Legacy 适配器管理 | 同一 Java ALIAS 的重载一起编辑；多个重载时由用户选择调用参数 |
| DuckDB | SQL 宏管理 | 不提供 | 不提供 | 保留表宏、默认参数、类型、注释和全部重载 |
| ClickHouse 25.8 | SQL UDF 管理 | 不提供 | 不提供 | 服务器全局函数目录；外部可执行 UDF 由服务器配置维护 |
| Trino 484 | 管理 | 不提供 | 不提供 | 需要支持存储 UDF 的连接器；按 Catalog、Schema 和签名读取 SHOW CREATE |
| InterSystems IRIS 2026.3 | 管理、编译 | 管理、编译 | 管理、编译 | 官方 JDBC 与原生类 API；现有方法 / 查询 / 触发器仅编辑成员源码，保留参数、属性和授权；编译失败恢复 |
| Spanner GoogleSQL / 官方模拟器 1.5.59 | 管理 | 不提供 | 不提供 | 使用当前 JDBC 连接的官方数据库 DDL API；函数置于命名 Schema；模拟器验证 SQL UDF，远程调用未实测 |
| MogDB 5.0.0 | 管理 | 管理 | 管理 | 使用 Gauss 完整定义目录和 JDBC 事务；原手工驱动及 URL 保留 |
| IvorySQL 5.6 / 内核 18.6 | 管理 | 管理 | 尚未开放 | 按原连接标识符模式转换 SQL 名称；保留物理 OID、签名、大小写和原事务行为 |
| PolarDB-X 标准版 / X-Cluster 8.4.21 | 管理 | 管理 | 已接入兼容入口，本轮未单独复测 | 原生基础镜像 SQL 版本报告 8.0.42-X-Cluster-8.4.21-20260830；完整例程编辑、授权保留及失败恢复实测 |
| GBase 8s 8.8 | SPL / Oracle 模式管理 | SPL / Oracle 模式管理 | 尚未开放 | 原生 PROCID 与类型签名定位；SPL 事务回滚；Oracle DDL 自动提交，失败补偿恢复；保留执行授权及授权选项 |
| 虚谷 / 镜像 12.10.13 | 管理、重新编译 | 管理、重新编译 | 尚未开放 | 官方 JDBC 返回版本 11.0.0；按当前数据库、Schema 和 PROC_ID 读取 DEFINE，重新编译后检查 VALID |
| HyperSQL 2.7.4 | SQL/PSM、Java 绑定管理 | SQL/PSM、Java 绑定管理 | 本轮未适配 | 完整定义及 SPECIFIC NAME；原位 ALTER SPECIFIC ROUTINE 保留声明、授权、依赖；OUT / INOUT 生成会话变量调用 |
| Derby 10.17.1.0 | Java 绑定管理 | Java 绑定管理 | 本轮未适配 | ALIASID 定位；事务内重建并保留执行授权；Java 实现由原外部类或 JAR 维护 |
| Databend 1.2.925-patch-15 | SQL lambda 管理 | SQL 过程管理（多返回列只读） | 不提供 | 租户全局目录；函数 ALTER 更新；过程替换保留签名、授权、所有者及标签；多返回列定义无法无损还原时只读 |
| SQLite | 注册函数只读属性 | 不提供 | 管理 | 函数显示参数个数、编码、类型和标志；注册函数由宿主程序维护，无持久化 CREATE FUNCTION |

Firebird 修改源码前会检查相关查询会话。只有所有会话均可释放时才清理缓存依赖；活动事务、会话设置、用户上下文和 PRESERVE ROWS 临时表会阻止自动释放。测试验证拒绝修改后事务、上下文和临时数据仍保留。

YugabyteDB 的事务块内 DDL 回滚是默认关闭的服务端功能，参见[官方事务型 DDL 说明](https://docs.yugabyte.com/stable/architecture/transactions/transactional-ddl/)。客户端不自动改变该配置；使用自动提交和提交前参数声明核对，避免保存意外创建新重载后误报回滚。触发器失败恢复单独验证。

OSCAR 7.0.8 的 `ALL_SOURCE` 不保留重载 OID，`ALL_TRIGGERS.WHEN_CLAUSE` 可能返回内部节点树。适配器使用原生目录区分函数重载；无法还原为 SQL 的条件触发器显示只读主体与原因，仍可查看属性、启用、禁用和删除。不会把内部节点树作为 DDL 回写。过程按名称删除，同名过程重载存在时禁止单独删除。

GBase 8s / Informix 模板沿用原 JDBC URL 的 SQLMODE，不自动切换方言。带引号名称需要连接启用 `DELIMIDENT=y`。写操作限当前所属用户，避免无 Schema DDL 操作其他用户同名例程；目录中的不可还原系统源码不会阻止其他对象显示。外部 C / Java 实现或含无法还原的 ALTER 修改器时只读。SPL 的 OUT / INOUT 参数须使用 JDBC CallableStatement 或厂商支持的 SLV 调用。

HyperSQL 已有例程只编辑主体或 Java 方法绑定；改变参数和声明属性需要新建例程。Derby 需要把相同官方版本的 `derby.jar`、`derbyshared.jar`、`derbytools.jar` 放在所选客户端 JAR 旁，供完整绑定目录反序列化；OUT / INOUT 必须通过 JDBC CallableStatement 注册参数，SQL 文本不能代替该调用接口。两者均未提供独立编译按钮，保存由数据库检查定义。

Databend 使用支持 `$$`、反引号及双引号名称的专用词法方言。目录中的名称可能含引号本身，适配器保持原始身份。过程编辑需要可完整读取 `SHOW GRANTS ON PROCEDURE` 和 `TAG_REFERENCES`；缺少权限或旧服务端缺少接口时在修改前拒绝替换。服务端仅保存过程主体，执行时校验不等同于独立编译；不为验证源码自动调用过程。多返回列的完整列声明不在 DESC 中保留，相关定义只读。参见官方 [DESC PROCEDURE](https://docs.databend.com/sql/sql-commands/ddl/procedure/desc-procedure)、[SHOW GRANTS](https://docs.databend.com/sql/sql-commands/ddl/user/show-grants) 和 [TAG_REFERENCES](https://docs.databend.com/sql/sql-functions/table-functions/tag-references)。

## 已实现，尚无真实服务端验证

| 数据库 | 实现范围 | 当前验证边界 |
| --- | --- | --- |
| IBM Informix | SPL 函数、过程完整源码、PROCID、签名、事务重建和授权保留 | 元数据契约验证；兼容 SPL 路径另经 GBase 8s 实测，尚无 IBM 原生服务验证 |
| SUNDB | 函数、过程及独立编译；完整定义来自 INFORMATION_SCHEMA.ROUTINES | SQL 与元数据契约测试，未连接真实服务 |
| Inceptor / ArgoDB | 函数、过程；完整源码来自 system.functions_v / procedures_v，重载按类型签名读取 | SQL 与元数据契约测试；按名称删除不支持单独删除当前重载，存在同名重载时隐藏删除入口 |
| Snowflake | 函数、存储过程；精确签名 GET_DDL，替换时 COPY GRANTS | SQL 与元数据契约测试，未连接云端账号 |
| SAP HANA | SQLScript 函数、存储过程及触发器；例程 ALTER 原位更新，过程独立编译；触发器保留状态 | SQL 与元数据契约测试，未连接真实服务 |
| BigQuery | GoogleSQL 函数、表函数、存储过程；完整 DDL 和数据集位置 | SQL 与元数据契约测试，未执行云端作业 |
| Redshift | SQL UDF 和 PL/pgSQL 过程；完整签名和事务保护；Python 定义只读 | SQL 与元数据契约测试；外部 Lambda 部署定义不由此编辑器管理 |
| Vastbase | openGauss 兼容例程和触发器 | 本地测试镜像许可证已过期，无法启动；未绕过许可证 |
| GaussDB、GBase 8c、Kingbase、HighGo、UxDB、Cloudberry、OpenTenBase、自定义 PostgreSQL | PostgreSQL / Gauss 兼容目录和源码操作 | 能力与 SQL 契约验证，未逐一连接真实服务 |
| YashanDB、OceanBase Oracle | Oracle 兼容源码和编译 | 能力与 SQL 契约验证，未逐一连接真实服务 |
| PolarDB MySQL / PostgreSQL、GoldenDB、自定义 MySQL | 对应兼容家族的源码操作 | 能力与 SQL 契约验证，未逐一连接真实服务 |
| PolarDB-X | MySQL 兼容例程 | 不提供触发器设计入口；未连接真实服务 |

Databricks SQL、Dremio、Teradata、Vertica、Exasol、Cache 等连接仍使用通用例程元数据入口，尚未接入本页的专用完整定义编辑器。Hive / Spark、Impala、Phoenix、Doris / StarRocks 等外部函数绑定也不在本轮新增管理范围内。

TiDB、分布式 MySQL 模式的 TDSQL、Spanner PostgreSQL 方言及旧 PrestoSQL 不提供尚未具备的持久化例程设计入口。其他仅接入 JDBC 通用元数据的引擎可查看服务器返回的例程属性和参数，不把通用元数据当作完整可编辑源码。NoSQL 连接不提供 SQL 例程菜单。

## 包内成员

Oracle 和 Firebird 的包容器下列出公开函数和过程。Oracle 使用 SUBPROGRAM_ID 区分重载，并显示输入类型；参数目录按成员身份读取。成员的调用 SQL 分别限定 Schema、包和成员名，Oracle 重载输入使用显式类型转换。

从成员入口打开的定义页编辑完整包体，编译也作用于完整包体。成员菜单不提供独立新建、删除、重命名或调试；成员增删须同时维护包规范和包体。保存成员前同时核对包规范指纹及包体定义。包规范、包体本身的跨数据库操作见[程序包功能说明](package-objects.md)。

SUNDB、Inceptor、ArgoDB 未开放未经确认的触发器设计入口，不把其他产品的触发器语法套用到这些连接。

## 重现验证

```sh
cmake --build build --parallel 6
ctest --test-dir build --output-on-failure
python3 scripts/test-routine-objects.py --build-dir build \
  --engines postgres mysql mariadb firebird firebird3
```

其他引擎可通过 `--engines` 选择。JDBC 引擎需要显式传入官方驱动路径，例如 `--dameng-jar`、`--db2-jar`、`--trino-jar`、`--iris-jar`；Spanner 还需要 `--spanner-jar` 和官方 `--spanner-emulator-dir`。H2 临时文件测试通过 `NAVIDOG_ROUTINE_H2_JAR`、`NAVIDOG_ROUTINE_H2_LEGACY_JAR` 指定驱动。脚本生成一次性测试凭据，默认清理自己创建的容器和卷，不复用已有容器。

本轮新增的隔离验证入口：

```sh
python3 scripts/test-standard-routines.py --build-dir build \
  --java /path/to/jdk/bin/java --hsql-jar /path/to/hsqldb.jar \
  --derby-dir /path/to/derby/lib
python3 scripts/test-package-objects.py gbase8s --build build \
  --gbase8s-jar /path/to/gbase8s-jdbc.jar --routine-binary build/navidog-routine-tests
python3 scripts/test-package-objects.py gbase8s --build build --routine-sqlmode spl \
  --gbase8s-jar /path/to/gbase8s-jdbc.jar --routine-binary build/navidog-routine-tests
python3 scripts/test-sequence-objects.py --build-dir build \
  --engines databend polardbx-standard --routine-binary build/navidog-routine-tests
```

MogDB、IvorySQL、虚谷使用 `test-package-objects.py` 对应引擎加 `--routine-binary`；MogDB 和虚谷须提供各自官方 JAR。全部连接均由脚本新建，不使用已保存连接。
