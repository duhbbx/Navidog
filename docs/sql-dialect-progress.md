# SQL 方言接入进度

2026-12-06 · 0.57.90 累计 14,503 条 SQL 回归用例。0.57.86 至 0.57.90 新增 260 条，覆盖 QuestDB 时间序列连接与采样、Exasol 输出别名、CnosDB 库表管理与元数据查询，以及 MonetDB 索引、事务和模式作用域。各方言的用例数、原生服务端对照和待接入语法见下文。桌面驱动验收另见 [驱动验收记录](native-driver-validation.md)。

## 下次从这里开始

按表中顺序推进。每完成一项，就在此处记录已验收的范围，并写清下一段尚待处理的工作。

扩展方言时先确定实际语法家族和产品模式，再复用该家族的 Lexer 与 Parser。对差异语法使用独立前端或局部解析入口，将源码范围、绑定结果和类型写入 IR。连接协议用于驱动选择，语法覆盖以各产品的回归和实库结果为准。

| 顺序 | 待做项 | 本轮结束时的进度 | 下一步与验收条件 |
| --- | --- | --- | --- |
| 1 | OceanBase Oracle 模式 | 本地阶段通过。59 条独立用例，覆盖表组成员、多列 DDL、序列选项及过程作用域。已验证表组、列 DDL 和序列的同方言 SQL 生成 | 待企业租户验证目录、执行、计划和结果类型。开发可继续下一项。 |
| 2 | 达梦 DM8 与 Db2 LUW | 达梦已验证 `IN` 参数赋值、`OUT IN`、计算函数、过程结果集和行级 DML 触发器。Db2 本地已覆盖查询、表锁、会话锁超时、`EXPLAIN` 以及带条件和 `SIGNAL` 的 `MERGE`，以及 `BUSINESS_TIME` 表与写入范围。 | 待 Db2 LUW 实库验证。后续补时态读取、ALTER 维护、SYSTEM_TIME、可更新游标、SQL PL 和原生计划表读取。达梦继续补事件谓词、触发器顺序和 MPP 触发器。 |
| 3 | MySQL、PostgreSQL、Oracle、SQL Server 的过程语言验收 | Oracle 21c 扩展迭代器、多层集合与记录读写、静态和动态 FORALL、批量返回、`SELECT` 和 `FETCH BULK COLLECT`、状态读取及 23ai 行版本返回，关联数组可从集合、静态和动态 SQL、显式游标与 REF CURSOR 构造。PostgreSQL PL/pgSQL 过程及会话级名称绑定，MySQL `DO`、存储函数结果集限制、`SELECT … INTO`、用户变量表达式赋值、复合触发器和复合查询锁定，MariaDB 复合触发器、多事件触发和更新列过滤，SQL Server `EXEC … WITH RESULT SETS`、`sp_executesql`、表类型目录、表值参数、内联索引、内存优化表类型和动态分支、循环与异常处理的结果描述已接入。 | 后续补 MySQL 外层排序与嵌套 WITH 的版本化绑定、Oracle 复杂锚定类型，以及 T-SQL 运行时调用和影响结果描述的会话状态。 |
| 4 | Firebird、Trino 与 PrestoSQL 的方言前端 | 已验收 Firebird 有序分页到 PostgreSQL、跨版本数值类型、`DECFLOAT` 和时区会话设置，以及时区表达式，以及 Trino / PrestoSQL 的一维布尔、有符号整数、二进制数组及由这些字面量组成的 `ROW` 数组 `UNNEST` 到 PostgreSQL。 | Firebird 后续补科学计数法的类型提升和时区系统目录。Trino / PrestoSQL 待补目录限定名、数组字段的实际维数证明、嵌套复合字段及字符类型。 |
| 5 | KingbaseES、GaussDB、UXDB、PolarDB | PolarDB PostgreSQL 17.12.1.0 已实测分区挂载、会话开关、`ALTER SYSTEM` 的集群与重载选项。其他产品继续使用现有兼容前端。 | 补 PolarDB 15 的实库回归和多节点配置传播验证。其他产品按各自版本和兼容模式验证语法差异。 |
| 6 | GoogleSQL 与 Spark SQL 家族 | BigQuery、Spanner GoogleSQL、Hive、Spark SQL 和 Databricks SQL 已接入本地 Lexer、Parser、目录绑定及 IR。GoogleSQL 字面量、显式数组、结构体元素类型及有符号 INT64 边界已对照两个模拟器。 | GoogleSQL 已覆盖显式和同一 FROM 作用域内的隐式 `UNNEST WITH OFFSET` 以及 `IN UNNEST`。值表投影已覆盖 `AS STRUCT` 与 `AS VALUE`，继续补多层结构体字段路径及集合修饰。Spanner 已覆盖表级主键、交错表、行删除策略、视图安全模式和变更流，继续补列选项、索引和依赖的目录校验。Spark、Hive、Databricks 已覆盖 `LATERAL VIEW` 的 `EXPLODE`、`POSEXPLODE` 与 `INLINE`。已接入 `STACK`、`JSON_TUPLE` 和 Hive 的 `PARSE_URL_TUPLE`，Spark 与 Databricks 已覆盖 FROM 表值函数、显式 LATERAL 与版本边界。继续补命名窗口、分区写入和数据源 DDL。 |
| 7 | Spanner PostgreSQL、Redshift、Snowflake | Spanner PostgreSQL 支持交错表和索引、TTL、UPSERT、生成列、变更流和视图安全模式。Redshift 支持分布和排序键、窗口过滤、SUPER 路径、JSON 函数和 PartiQL 行源。Snowflake 支持标识符大小写、半结构化路径和函数、窗口过滤、动态表、显式事务、FLATTEN、链式 LATERAL、Time Travel 和表／模式／库克隆。 | Spanner 两种模式已解析和绑定变更流读取系统函数。仍需接入执行流式接口，以及补服务器目录中的 TTL、生成列与变更流元数据。Spanner 本地脚本已检查跨视图依赖，现有远程视图还需目录同步。Redshift 补列级编码和云端 SUPER 会话行为的对照。Snowflake 补结构化 ARRAY／MAP 的类型、对象通配符过滤、CHANGES 与 STREAM、其他对象的克隆、Stage、脚本语言和动态表增量定义。三种方言仍需云端对照。 |
| 8 | Impala、Dremio、Databend | 三个本地前端已接入。Impala 支持分区列、排序键、存储子句和 CTAS 分区顺序。Dremio 支持 Iceberg 分区变换及本地排序。Databend 支持两种聚簇策略、限定标识符、美元引号及 `QUALIFY`。 | Impala 补 Kudu、外部表和复杂行源。Dremio 补 Nessie 版本引用、`UNNEST` 及嵌套类型。Databend 补按版本与目录类型识别分区能力、半结构化取值及 Stage。 |
| 9 | Kylin、SAP HANA、Phoenix | 三个前端已接入。Kylin 支持只读查询、分组和窗口。SAP HANA 支持行列存储表、装载粒度及 UPSERT。Phoenix 支持原子 UPSERT、预分区和无符号整型。 | Kylin 待验证 Kylin 服务端及 Kylin 特有函数。HANA 待验证 SQLScript、临时表和实际目录。Phoenix 待验证 HBase 集群的列族和原子写入。 |
| 10 | Informix、Vertica、Teradata、Exasol | 已接入本地前端。Informix 支持前置分页、无日志临时表、跨库或服务器限定名，以及切库和关闭状态。Vertica 支持分区限行、表分段和投影。Teradata 支持 QUALIFY、TOP、主分布索引、SAMPLE 和 CTAS。Exasol 支持表分布、分区键、Skyline 偏好查询、层次查询、LOCAL 输出别名和 QUALIFY。 | 补 Informix SPL、远端服务器元数据、Vertica 投影目录、Teradata CTAS 列属性覆盖、Exasol 脚本与联邦对象。四种数据库的服务端验收待做。 |
| 11 | QuestDB、InfluxDB 3 Core SQL、CnosDB | 已接入前端并对照执行。QuestDB 支持指定时间列、采样和 ASOF、LT、SPLICE 时间序列连接。InfluxDB 支持 SQL 查询、选择器与补点。CnosDB 支持隐式时间列、标签、字段编码、数据库选项、库表结构变更及元数据查询。 | 补 QuestDB 的 WINDOW、HORIZON 连接和显式采样边界，InfluxDB 补点条件推导，以及 CnosDB 的 SHOW SERIES、SHOW TAG VALUES 和流表定义。 |
| 12 | TDengine、IoTDB 表模型 | 已接入前端并对照执行。覆盖 TDengine 超级表和间隔窗口、IoTDB 列角色、隐式时间和 TTL。 | 补 TDengine 会话和状态窗口、IoTDB 表模型设备管理。树模型见第 20 项。 |
| 13 | Cloudberry、RisingWave、Materialize | 已接入 PostgreSQL 家族的独立前端。覆盖表分布策略、水位线与视图发出条件、物化视图集群与输出约束。 | 补 Cloudberry 传统分区、RisingWave 窗口表函数与连接器 DDL、Materialize 历史保留和 SUBSCRIBE。 |
| 14 | Apache Ignite 2／3 | 两个独立前端。按产品版本校验缓存选项、主键、亲和或共置键及分页；Ignite 3 分布区支持创建、修改、重命名、设默认与删除。两代的二级索引均已对照 2.17.0 和 3.1.0。 | 补复杂写入语句、Ignite 3 后续版本的 TREE 索引，以及分布区目录依赖和默认状态。 |
| 15 | Access、InterSystems IRIS／Caché | Access 支持方括号、日期、货币、DISTINCTROW 与 TOP。IRIS 和 Caché 共享 DISTINCT BY、TOP、前缀和包含匹配，IRIS 另外支持现代分页。 | 补 Access TRANSFORM、PARAMETERS 和 ACE 服务端验收，IRIS 箭头连接、隐含行标识和完整类映射，Caché 旧版本服务端验收。 |
| 16 | HSQLDB、Apache Derby | 两个独立前端已对照原生嵌入式数据库。保留表存储、分页、自动编号和 CTAS 输出类型。Derby 支持会话临时表、同名永久表遮蔽、生成列写入检查、SET SCHEMA、锁定读、定位更新、触发器行和表作用域及 SESSION 引用限制，以及带分支的 MERGE。 | HSQLDB 支持系统版本表和历史查询，原生 2.7.4 已对照。待补 HSQLDB 文件源操作与 SQL/PSM，以及 Derby 触发器目录依赖与 JDBC 游标运行时状态。 |
| 17 | 崖山 YashanDB、KWDB | 崖山 Oracle 兼容语法支持 HEAP/TAC/LSC、排序和维护选项，已在 23.4 实测。KWDB 支持时序库、标签、主标签及生命周期和哈希设置。 | KWDB 服务端验收待做。补崖山 MySQL 模式和分区表布局，KWDB 补列压缩选项和时序函数。 |
| 18 | TDSQL MySQL、OpenTenBase、PolarDB-X | 已接入 TDSQL SHARDKEY、OpenTenBase SHARD 和存储组、PolarDB-X AUTO 与 DRDS 两类分布语法、库模式和全局索引。 | 补 TDSQL 一级 Range/List、OpenTenBase 版本化分区、PolarDB-X 新版分区算法与实际库模式识别。三者服务端验收待做。 |
| 19 | GBase 8a、GBase 8s | 独立前端保留 8a 分布键与复制表，以及 8s 日志、表类型、锁和分片谓词。8s 已对照 8.8 实库。 | 对照 8a 实库，补 8s ALTER FRAGMENT、区间分片和 SPL 过程。 |
| 20 | IoTDB 树模型 | 树路径、通配符、测点建模、对齐写入和读取、时间字面量、删除与目录检查。精确设备路径上的测点及别名可在脚本内绑定类型。已对照 2.0.11。 | 补分组窗口、持续查询、设备模板、通配路径目录展开和时间表达式。 |
| 21 | XuguDB、GBase 8c | XuguDB 覆盖两级列表、范围、哈希分区和自动时间分区、分区读、相邻值元组写入。GBase 8c 覆盖 Hash、Modulo、复制策略、节点归属及存储参数。 | 两者的分布式实库验收待做。继续补 XuguDB 分区维护和 GBase 8c 的 LIST/RANGE 分布。 |
| 22 | GoldenDB、Manticore Search | GoldenDB Hash/Range 分片、分片组和全局索引。Manticore 全文 MATCH、排序权重、查询参数、字段属性及 SHOW META。Manticore 已对照 32.1.3。 | GoldenDB 集群验证、复杂分片维护待做。Manticore 后续补向量、分布式表和更多查询控制项。 |
| 23 | Inceptor、ArgoDB | 增加 Holodesk、事务 ORC、分桶、Rowkey、二级索引及 ArgoDB TTL，保留外表位置和分区列类型。 | 补范围分区、Serde、增量提示和集群实库验收。 |
| 24 | Doltgres、IvorySQL | Doltgres 历史表来源、历史 DESCRIBE 和版本控制函数。IvorySQL 会话兼容模式、类型和 DUAL，跟踪事务及脚本作用域。已对照 Doltgres 1.4.0、IvorySQL 5.6。 | 补 Doltgres 后续版本的 SHOW 历史形式与更多版本函数，补 IvorySQL 连接初始模式识别、Oracle 模式的 PL/iSQL 和后续版本语法。 |
| 25 | SUNDB、OSCAR | SUNDB 克隆、Hash、Range、List 及 REBALANCE，保留集群组与分片边界并校验键。OSCAR 支持文档中的创建表空间、数据文件自动扩展、版本函数及索引与目标表同名检查。 | 两者实库验收待做。SUNDB 补分片拆分及合并、跨语句唯一索引验证；OSCAR 补表空间维护和完整模式命名冲突。 |
| 26 | Vastbase G100、HighGo PG / MySQL | Vastbase 保留行列存储、列压缩和局部聚簇键，绑定兼容类型。HighGo 按独立 PG 和 MySQL 配置解析，MySQL 模式的 USE 更新脚本 schema，并检查建表和索引的 9.0.5 版本门槛。 | 补 Vastbase 表空间和兼容模式；补 HighGo Oracle 模式、桌面 MySQL 模式选择、实际连接模式识别与实库验收。 |
| 27 | Apache Flink SQL | 独立词法及大小写敏感绑定，流表的计算列、元数据列、分区、非强制主键、水位线和连接器选项。 | 补窗口表值函数、时态连接、LIKE 和完整类型系统。 |
| 28 | Cassandra CQL、ScyllaDB | 支持 CQL 字面量、带引号的大小写规则、复合分区键、静态列、集合类型、分区限行和插入 TTL。ScyllaDB 保留 `BYPASS CACHE` 及限行边界差异。键空间 DDL 保留副本策略和 Tablets，`USE`、删除与重建影响脚本内表绑定。集合索引、Cassandra 5 SAI、ScyllaDB 本地索引已接入并对照实库。 | 补集合字面量、UPDATE / DELETE 选项、向量索引和基于目录的分区键条件校验。 |
| 29 | Apache Kyuubi | JDBC URL 明确配置引擎时，编辑器与本地执行分析选择对应的 Spark、Hive、Trino、Flink 或 JDBC 数据库前端。 | 补从实际会话确认引擎、识别服务端默认引擎及集群测试。 |
| 30 | SingleStore | 独立前端使用 MySQL 词法和原生协议，保留行存、列存、引用表、分片键和排序键。检查键引用、唯一性约束和时序列类型。 | 补流水线 DDL、向量、旧列存索引语法及实际服务端验收。 |
| 31 | 阿里云 Hologres | PostgreSQL 原生协议和独立方言。支持内联表属性、存储方向、布局键、编码与数据生命周期。已接目录绑定、核心约束与版本检查。 | 补旧版 CALL 的布局语义、动态表、外表和云上验收。 |
| 32 | MonetDB | 独立词法、Parser 和 IR。支持原始与转义字符串、十六进制 BLOB、Unicode 引用与 UESCAPE、合并表、复制表、分区成员、索引、表访问模式和模式切换。 | 补远程表、分区成员生命周期、事务诊断选项和桌面官方驱动。 |
| 33 | YDB / YQL | 独立词法、大小写敏感标识符、ANSI 字符串模式、带类型的参数作用域、行列存储和哈希分区、TTL 与目录绑定。 | 对照 YDB 26.2 验证数值类型后缀、分区主键、TTL、UPSERT 与全局二级索引。下一步补具名表达式、复合参数类型、专用索引及桌面驱动。 |
| 34 | CrateDB | 独立本地前端复用兼容词法，支持嵌套对象类型、分片路由与分区、全文索引、常用建表参数和 SET／RESET，以及对象字面量、数组字段投影和未知键设置。已对照 CrateDB 6.5.1 验证。 | 补 DYNAMIC 对象的运行时字段、单分区操作、刷新语句、更多设置和桌面连接。 |
| 35 | Apache Drill | 独立 Lexer 与 Parser，支持会话及系统引号策略、文件表函数与内联结构、分区 CTAS、工作区、数组与对象下标及元数据查询。对照 Apache Drill 1.22.0 验证。 | 补 LATERAL、运行时提供的外部文件结构及 JDBC 桌面接入。 |
| 36 | Azure Synapse 专用 SQL 池 | T-SQL 词法和独立建表前端，保留分布方式、存储索引、CTAS、范围边界和非强制键。支持数据库级分布开关、CTAS 查询提示和脚本内表重命名。 | 补 COPY INTO 和实际专用 SQL 池验收。 |
| 37 | Firebolt、Firebolt Core | 共享词法与建表前端，Core 提供独立配置。支持主索引、分区、列级压缩、CTAS 部分列改名、外键类型和咨询性唯一约束。Core 已实测。 | 补生成列依赖与写入限制、STRUCT、统计列，托管版和桌面 HTTP 验收。 |
| 38 | Greenplum、Apache Cloudberry | 增加 Greenplum 独立入口，共享分布、追加优化存储、列压缩和 CTAS 规则。绑定分布键并核对唯一约束覆盖，IR 标记不强制执行的外键。 | 补传统分区、更多表级选项和两个集群的直接验收。 |
| 39 | Apache Druid | 独立词法和本地前端。保留摄取语句、时间分区、聚簇项、覆盖条件和对齐的半开时间区间，支持 VALUES 来源并按摄取列名更新脚本目录。已对照 Druid 39.0.0 官方解析器。 | 补 SET 查询上下文、EXTERN 和服务端任务验收。 |
| 40 | Apache Pinot | 独立 MYSQL_ANSI 词法和查询前端。支持 SET、OPTION、EXPLAIN、名称绑定及明确单阶段模式下的查询限制。1.6 列表式建表、表属性、列角色、元数据查询及物理表类型已接入，并对照官方 SQL 编译器。 | 补物化视图、分组集版本门槛、文件摄取、多阶段原生执行和桌面连接。 |
| 41 | CUBRID | 独立词法与查询前端，覆盖三种标识符引号、表达式分页、WITH ROLLUP、FOR UPDATE、ORDER BY FOR、USING INDEX、写语句行数限制、SERIAL 数值界限与归属变更。已对照 11.4.7 官方服务端。 | 补集合类型、GROUP BY 方向、层次查询和 PL/CSQL。 |
| 42 | SAP SQL Anywhere 17 | 独立词法和查询前端。三种引用方式、两种行注释、嵌套注释、转义、动态引号模式、可启用的 LIMIT、FIRST/TOP、带类型的变量与游标并发意图、临时表作用域及提交策略、列自动编号和计算列。 | 补原生表选项及 Watcom SQL；等可用环境后进行服务端校验。 |
| 43 | ksqlDB | 独立词法与流式查询前端。覆盖流表定义、Kafka 主题属性、列角色与复合主键，三种聚合窗口、非对称连接窗口、重分区、ALTER 增列和可写列检查。已对照 0.29.0 官方 ANTLR 语法及 ksqlDB 0.29.0、Confluent Platform 7.4.1 服务端。 | 补元数据命令、复合键连接及生产集群主题配置验证。 |
| 44 | AlloyDB / AlloyDB Omni | PostgreSQL 家族独立配置。接入 VECTOR 维数与字面量、距离操作符及参数类型推断、ScaNN 索引键和版本选项。 | 运行厂商实例验收 ScaNN、目录和扩展版本，补 embedding 与列存管理。 |

| 45 | IBM Netezza Performance Server | 独立前端，覆盖默认大写标识符、分布键、组织键、CTAS 输出别名、备份和保留时间选项、统计和 GROOM 命令、四种基表时态引用及历史列。 | 补查询尾部时态子句、Schema 和数据库层级保留策略、外部表、NZPLSQL 与服务端验收。 |

| 46 | VoltDB / Volt Active Data | 独立前端，覆盖表和流、分区键、分区内唯一约束、TTL、导出和迁移、旧版类型边界。已对照 10.1.1 官方目录编译器。 | 补程序声明、主题对象、索引选项与集群执行。 |
| 47 | Oracle TimesTen Classic／Scaleout | 两种本地配置共用 Oracle 家族词法，以独立解析器覆盖 FIRST 和 ROWS 分页、原生类型、表与全局临时表、哈希索引、Classic 老化策略和 Scaleout 三种分布方案。 | 补缓存组、压缩、独立索引 DDL、跨表共置检查和实库验收。 |

| 48 | Amazon Athena 引擎 SQL | 新增独立本地配置，查询共享 Trino 前端。CTAS 区分 Hive、Iceberg 和显式 S3 Tables 目录，覆盖分区和分桶、S3 位置、压缩属性、版本及结果列绑定。`UNLOAD` 保留查询、目的路径和导出属性。外部表与 Iceberg 建表已覆盖 Hive 类型、分区、文件格式与 SerDe。分区维护支持批量添加、删除与 MSCK 修复，按目录区分 Hive 和 Iceberg。 | 补分区重命名、SHOW PARTITIONS、数据库 DDL 和 AWS 原生会话验收。专属属性按 AWS 文档回归，查询语法在 Trino 484 对照执行。 |

| 49 | SAP Adaptive Server Enterprise（Sybase ASE） | 新增独立 T-SQL 方言配置。覆盖默认字符串双引号、会话引号开关、无符号 TOP、版本化 ROWS 分页、查询隔离级别和表锁布局。SELECT INTO 支持普通表、临时表、集合查询和脚本目录绑定，已接入原生无符号、微秒时间、Unicode 类型。 | 补 CIS 的 SELECT INTO EXISTING TABLE、查询级锁定读、会话 ROWCOUNT、表存储和过程语法，待 ASE 服务端验收。 |

| 50 | Yellowbrick Data Warehouse | 独立 PostgreSQL 家族前端，接入标识符、字节长度与原生类型、CREATE TABLE/CTAS、表分布排序、咨询性键约束、脚本目录及 RANGE/HASH 分区。 | 补 ALTER TABLE、动态时间边界和原生节点验收。 |

| 51 | Babelfish for PostgreSQL（TDS） | 独立 T-SQL 前端，覆盖查询、GO 批次、目录绑定、版本化分页、TOP PERCENT、专属计划设置、GO 边界上的引号和 ROWVERSION 上下文及只读列校验。 | 补产品特有 DDL、过程元数据及更多会话设置。 |

| 52 | SAP IQ（Sybase IQ） | 独立 SQL Anywhere 家族配置。处理标识符、行限制、精确数值和字节类型、临时表、dbspace、RLV、IQ UNIQUE 和原生索引。 | 补分区布局、LOAD TABLE 及服务端验收。 |

| 53 | Amazon Aurora DSQL | 独立 PostgreSQL 家族配置，支持 CREATE INDEX ASYNC、索引键类型和函数校验、异步任务 ID、提交阶段行锁冲突标记、列存储模式、NUMERIC 存储精度、序列、建表标识列、外键、异步约束校验和事务边界。 | 补标识列修改、视图与过程覆盖，待服务端验收。 |

| 54 | Couchbase SQL++ Query Service | 独立 Lexer 和 Parser，支持 JSON 字符与结构、MISSING、字段访问、数组切片、集合谓词、RAW/VALUE/ELEMENT 与分页。集合命名空间、USE KEYS、动态字段绑定、表达式数据源及 UNNEST 已接入。LET、分组键别名、GROUP AS 与 LETTING 有独立绑定和 IR，INSERT 和 UPSERT 接入文档键、写入选项、源查询和 RETURNING。UPDATE、DELETE 接入文档路径、FOR 迭代、USE PRIMARY KEYS 及返回值。SCOPE／COLLECTION 接入建库级对象声明、存在性保护和脚本目录。GSI 接入主索引、表达式索引、延迟构建、删除和 USE INDEX。330 条用例通过 Couchbase Server 7.6.2 对照。 | 补集合推导、MERGE、向量索引与函数管理。 |
| 55 | Vitess VTGate | 独立 MySQL 系前端，接入 USE 的键空间、分片、键空间 ID、键范围和 Tablet 路由，脚本中保留选中的路由与事务状态。IR 区分标量绑定、IN 列表绑定、批量 VALUES 与列偏移。VSchema 支持 Vindex 定义与挂载、表与序列注册及自增映射，分离物理元数据与拓扑。SHOW 接入拓扑、迁移及过滤字段，VEXPLAIN 接入五种模式和执行指令。SELECT NEXT 保留序列、分配数量和参数类型，并校验作用域及脚本中已知的序列状态。196 条用例覆盖 24.0.6 原生组件对照。 | 补表限定路由与在线迁移管理。 |
| 56 | Db2 for i | 独立 db2i 与 db2i-system 配置，支持 SQL 和系统库名限定、FOR SYSTEM NAME、FOR COLUMN、RCDFMT 与 VOLATILE。脚本目录将 SQL 名和物理名绑定到同一对象，跟踪删除与替换。RRN 绑定行源并保留 DECIMAL(15,0)。SET SCHEMA DEFAULT 恢复 SQL 默认模式或系统库列表。LABEL 绑定对象、字段文本和批量列标题。151 条用例依据 IBM i 文档通过本地回归。 | 补成员别名、其他对象标签与 IBM i 实机验收。 |
| 57 | Db2 for z/OS | 独立 db2-zos 前端，识别 z/OS 标识符与 CREATE／ALTER／DROP DATABASE、STOGROUP。AST 和 IR 保留缓冲池、存储类、磁盘卷、加密密钥标签及 CCSID，按脚本中已知的存储对象诊断。表空间支持现代 UTS 的增长和范围分区、页号、分区存储、物理依赖和工作文件用途。支持显式数据库／表空间位置、删除保护、编码、日志与 DATA CAPTURE 校验。285 条文档对照用例。 | 补 CREATE INDEX 的物理布局、非 UTS、未限定位置的目录解析及实机验收。 |
| 58 | MariaDB Oracle 模式 | 独立 mariadb-oracle 配置，覆盖查询、声明类型和 SQL/PL 函数、过程及匿名块。建立参数、局部变量、游标参数、循环记录和异常处理作用域，IR 保留游标实参与行类型、SELECT INTO 和异常条件。 | 继续验证包、触发器和用户定义异常。接入连接模式和脚本 SQL_MODE 切换。 |
| 59 | Microsoft Fabric Warehouse | 独立 fabric-warehouse 配置，已覆盖持久化类型、CTAS、聚簇、两种临时表、标识列、非强制键、ALTER COLUMN 扩宽、FROM-first、QUALIFY、GROUP／ORDER BY ALL、命名窗口和嵌套 CTE。 | 已补 SELECT INTO、查询时间旅行、COPY INTO 和 BULK INSERT。继续补 OPENROWSET 的平台选项、平台函数及云端验收。 |
| 60 | EDB Postgres Advanced Server | 独立 edb-postgres-advanced 配置，覆盖 Oracle 兼容类型和函数、同义词、数据库链接、层级查询及 Redwood 设置。SPL 支持过程、匿名块、显式游标、SELECT INTO、动态 SQL、包作用域、包公开记录和 REF CURSOR 类型及自治事务。已支持 12+ 显式及默认 ROWID。 | 补包公开静态游标、包成员签名校验、SPL 集合、类型与过程的同义词绑定、旧版 OID 兼容、外表 ROWIDS 及实库验收。 |
| 61 | MySQL NDB Cluster | 独立 mysql-ndb 配置。分析显式 NDB 表的表／列注释选项、分区键、索引、缺省值、自动增长和外键操作。 | 已补表空间、磁盘列和 Disk Data 生命周期。补原生集群元数据、磁盘容量和多表重命名。 |
| 62 | H2 2.x Oracle / STRICT | 独立 h2-oracle 和 h2-strict 编译配置。覆盖 H2 原生字面量、Oracle 兼容类型和空字符串语义、序列、当前 schema、DDL 隐式提交、MERGE 分支、ALTER COLUMN 与生成列 VALUES 写入验证。 | H2 Legacy JDBC URL 与脚本可选择 Regular、Oracle 和 STRICT。其余兼容模式已登记在第 63–66 项。补读取普通 H2 连接的实际模式和运行时约束验证。 |
| 63 | H2 2.x PostgreSQL 模式 | 独立 h2-postgresql 配置，支持模式切换、ON CONFLICT DO NOTHING、UPDATE FROM、分组序号和 H2 兼容类型。 | 补基于实际模式和标识符大小写的系统列绑定，其余 PostgreSQL 扩展逐项核对。 |
| 64 | H2 2.x MySQL 和 MariaDB 模式 | 独立 h2-mysql 和 h2-mariadb 配置，脚本和 JDBC URL 可选。覆盖 0x 二进制、INSERT IGNORE、INSERT SET、ON DUPLICATE KEY UPDATE、REPLACE INTO、内联索引、命名唯一约束及数值显示宽度。 | 待补两种模式各自的外键唯一性规则、字符集表选项、TRUNCATE 自增行为和实际列目录大小写。 |
| 65 | H2 2.x SQL Server 模式 | 独立 h2-mssqlserver 配置，覆盖模式切换、方括号标识符、0x 二进制、MONEY 和日期类型、IDENTITY、表提示以及带 TOP 的 UPDATE 和 DELETE。桌面执行、参数识别和检查共用脚本中的模式化分句。 | 继续补原生 LOG 与 CONVERT 参数规则、IDENTITY 序列行为，以及跨独立执行批次的服务端会话模式读取。 |
| 66 | H2 2.x Legacy、DB2、Derby、HSQLDB 模式 | 四套独立编译配置与脚本模式，已对照 51 条 H2 2.5.252 用例。覆盖兼容分页、声明类型、自增列、空 IN、系统虚表、读取隔离子句、序列及字符串拼接。 | 补 DB2 时间格式边界及 HSQLDB 存储选项，核对会话模式切换后的目录大小写与序列行为。 |

## 待接入的 SQL 前端

连接入口和 JDBC 预设记录驱动类别。下表按是否已有本地 Lexer、Parser、语义及 IR 路由记录方言进度。

| 状态 | 产品或模式 | 下一步 |
| --- | --- | --- |
| 已接入基础 | BigQuery、Spanner GoogleSQL、Spark SQL、Databricks SQL、Hive | 待覆盖项见上表第 6 项，验收范围见各产品的用例统计和本轮记录。 |
| 已接入基础 | Spanner PostgreSQL、Redshift、Snowflake | 待覆盖项见上表第 7 项，验收范围见各产品的统计和本轮记录。 |
| 已接入基础 | Impala、Dremio、Databend | 待覆盖项见上表第 8 项，验收范围见各产品的统计和本轮记录。 |
| 已接入基础 | Kylin、SAP HANA、Phoenix | 待覆盖项见上表第 9 项，验收范围见各产品的统计和本轮记录。 |
| 已接入基础 | Apache Flink SQL | 覆盖范围见第 27 项和用例统计。 |
| 已接入基础 | Cassandra CQL、ScyllaDB | 覆盖范围见第 28 项和用例统计。 |
| 已接入基础 | SingleStore、阿里云 Hologres | 可使用 MySQL 或 PostgreSQL 原生驱动。差异见第 30、31 项。 |
| 已接入本地编译 | MonetDB、YDB / YQL、CrateDB、Apache Drill、Azure Synapse 专用 SQL 池、Firebolt、Firebolt Core | 语法范围见第 32 至 37 项，桌面连接待接入。 |
| 已接入显式后端 | Kyuubi | JDBC URL 明确配置的引擎映射见第 29 项。 |
| 已接入基础 | Informix、Vertica、Teradata、Exasol | 待覆盖项见第 10 项和各产品的用例统计。 |
| 已接入基础 | Apache Ignite 2／3 | 待覆盖项见第 14 项和各产品的用例统计。 |
| 已接入基础 | Access、InterSystems IRIS／Caché | 待覆盖项见第 15 项和各产品的用例统计。 |
| 已接入基础 | HSQLDB、Apache Derby | 待覆盖项见第 16 项和各产品的用例统计。 |
| 已接入基础 | 崖山 YashanDB Oracle 兼容、KWDB | 待覆盖项见第 17 项和各产品的用例统计。 |
| 已接入基础 | TDSQL MySQL、OpenTenBase、PolarDB-X | 待覆盖项见第 18 项和各产品的用例统计。 |
| 已接入基础 | GBase 8a、GBase 8s | 待覆盖项见第 19 项和各产品用例统计。 |
| 已接入基础 | XuguDB、GBase 8c | 待覆盖项见第 21 项和各产品用例统计。 |
| 已接入基础 | GoldenDB、Manticore Search | 待覆盖项见第 22 项和各产品用例统计。 |
| 已接入基础 | Inceptor、ArgoDB | 待覆盖项见第 23 项和各产品的用例统计。 |
| 已接入基础 | Doltgres、IvorySQL | 待覆盖项见第 24 项和各产品的用例统计。 |
| 已接入基础 | SUNDB、OSCAR | 待覆盖项见第 25 项和各产品的用例统计。 |
| 已接入基础 | Vastbase G100、HighGo PG / MySQL | 待覆盖项见第 26 项和各产品的用例统计。 |
| 已接入基础 | QuestDB、InfluxDB 3 Core SQL、CnosDB | 待覆盖项见第 11 项和各产品的用例统计。 |
| 已接入基础 | TDengine、IoTDB 表模型 | 待覆盖项见第 12 项和各产品的用例统计。 |
| 已接入基础 | IoTDB 树模型 | 待覆盖项见第 20 项，同时保留表模型连接配置。 |
| 已接入本地编译 | Apache Druid | 覆盖范围见第 39 项。桌面连接和任务执行待接入。 |
| 已接入本地编译 | Apache Pinot | 覆盖范围见第 40 项。桌面连接待接入。 |
| 已接入本地编译 | CUBRID | 覆盖范围见第 41 项。桌面连接待接入。 |
| 已接入本地编译 | SAP SQL Anywhere 17 | 覆盖范围见第 42 项。桌面连接待接入。 |
| 已接入本地编译 | ksqlDB | 覆盖范围见第 43 项。桌面连接待接入。 |
| 已接入本地编译 | AlloyDB / AlloyDB Omni | 覆盖范围见第 44 项。桌面连接待接入。 |
| 已接入本地编译 | IBM Netezza Performance Server | 覆盖范围见第 45 项。桌面连接待接入。 |
| 已接入本地编译 | VoltDB / Volt Active Data | 覆盖范围见第 46 项。桌面连接待接入。 |
| 已接入本地编译 | Oracle TimesTen Classic／Scaleout | 覆盖范围见第 47 项。桌面连接待接入。 |
| 已接入本地编译 | Amazon Athena 引擎 SQL | 覆盖范围见第 48 项。AWS 服务端与桌面连接待接入。 |
| 已接入本地编译 | SAP ASE（Sybase ASE） | 覆盖范围见第 49 项。ASE 服务端与桌面连接待接入。 |
| 已接入本地编译 | Yellowbrick Data Warehouse | 覆盖范围见第 50 项。原生节点与桌面连接待接入。 |
| 已接入本地编译 | Babelfish for PostgreSQL（TDS） | 覆盖范围见第 51 项。已在 Babelfish 4.4、5.4 和 6.1 的 TDS 端验证，桌面连接待接入。 |
| 已接入本地编译 | SAP IQ（Sybase IQ） | 覆盖范围见第 52 项。服务端与桌面连接待接入。 |
| 已接入本地编译 | Aurora DSQL | 覆盖范围见第 53 项。服务端与桌面连接待接入。 |
| 已接入本地编译 | Couchbase SQL++ Query Service | 覆盖范围见第 54 项。桌面连接待接入。 |
| 已接入本地编译 | Vitess VTGate | 覆盖范围见第 55 项。桌面连接待接入。 |
| 已接入本地编译 | Db2 for i | 独立于 Db2 LUW 的两种命名配置。桌面连接及 IBM i 实机验证待补。 |
| 已接入本地编译 | Db2 for z/OS | 支持第 57 项列出的存储 DDL。桌面连接与 z/OS 实机验收待补。 |
| 已接入本地编译 | MariaDB Oracle 模式 | 支持第 58 项范围。可显式选择分析配置，连接模式自动绑定待补。 |
| 已接入本地编译 | Microsoft Fabric Warehouse | 支持第 59 项范围。通过官网语法和本地 SQL 夹具验收。云端执行、工作区和驱动仍待验收。 |
| 已接入本地编译 | EDB Postgres Advanced Server | 支持第 60 项范围。使用 EDB 参考与本地回归验收，待商业实例验证。 |
| 已接入本地编译 | MySQL NDB Cluster | 第 61 项的索引、引擎变更及 Disk Data 用例已通过 NDB 8.4.11 原生对照。 |
| 已接入本地编译 | H2 2.x Oracle / STRICT | 第 62 项的 Regular、Oracle、STRICT 新增用例均已在 H2 2.5.252 对照。H2 Legacy JDBC URL 映射到编辑器和执行分析，脚本模式变更按语句生效。 |
| 已接入本地编译 | Greenplum、Cloudberry | 待覆盖项见第 38 项和各产品的用例统计。 |
| 已接入基础 | RisingWave、Materialize | 待覆盖项见第 13 项和各产品的用例统计。 |
| 已有兼容前端 | KingbaseES、GaussDB、UXDB、GreatSQL、H2、PolarDB-X、MogDB | 补各版本的兼容模式和产品特有语法。GreatSQL Oracle 模式以及 H2 Legacy 连接预设单列验收。 |

## 当前覆盖

前端和兼容 profile 以 [注册表](../src/sql/compiler/frontends/registry.cpp) 为准。每组列出已有代表用例，其他回归可在 [语法用例目录](../tests/sql/syntax) 和 [编译器专项测试](../tests/sql/compiler_test.cpp) 中查找。

| 方言或模式 | `.sqltest` 用例 | 已有代表性覆盖 |
| --- | ---: | --- |
| MySQL | 963 | DML、窗口函数、复合查询锁定读、双层排序与分页、括号和集合运算中的 `WITH` 作用域、JSON、分区、复合触发器与 OLD/NEW 字段、事件、过程处理器、`DO`、函数结果集约束、`SELECT … INTO` 和用户变量表达式赋值 |
| Dolt | 10 | MySQL 查询基线、表级 `AS OF` 的分支与时间表达式、同一查询的不同快照、CTE 引用和历史表写入诊断 |
| GreatSQL | 3 | MySQL 模式的带引号标识符、窗口查询、UPSERT 和目录绑定 |
| PolarDB MySQL | 4 | MySQL 基线、参数、库表目录绑定，5.7 和 8.0 的锁定语法边界 |
| PostgreSQL | 1,136 | `RETURNING`、冲突处理、数组、分区、物化视图刷新、触发器、PL/pgSQL 编译指令与会话变量绑定、游标、动态执行、`ALTER SYSTEM` |
| PolarDB PostgreSQL | 36 | PostgreSQL 基线语法继承、分区挂载、`NOCHECK_CONSTRAINT`、会话开关、`ALTER SYSTEM FOR CLUSTER RELOAD FORCE` 及其版本与转换限制 |
| TimescaleDB | 12 | PostgreSQL 基线、连续聚合选项、`WITH NO DATA`、按表达式、别名或列位置分组的语义校验，以及两实参 `time_bucket` 的返回类型推导 |
| Oracle | 987 | `MERGE`、23ai 行版本返回、层次查询、分区维护、包与包体、局部非空约束及 `%TYPE` 继承、记录、游标及限定名 `%ROWTYPE`、游标字段锚定的集合、多层下标与记录字段、方法和键值构造、静态和动态 `FORALL`、批量返回、`SELECT` 和 `FETCH BULK COLLECT`、批量行数与异常状态、21c 扩展迭代器，以及从数值范围、集合、静态和动态查询、显式游标和 REF CURSOR 构造关联数组 |
| SQL Server | 902 | `OUTPUT`、分页、表提示、DDL、JSON/XML、游标、存储过程、带 `GO` 边界的独立控制流批次、`WHILE` 与循环跳转、`EXEC … WITH RESULT SETS`、动态参数绑定与分支、循环和异常处理结果列、表类型目录与表值参数调用校验、表类型和表变量的内联索引、内存优化表类型与哈希索引、BULK INSERT 的选项及版本边界 |
| SQLite | 259 | UPSERT、分页、维护语句、JSON 表值函数、JOIN 及优先级 |
| Turso / libSQL | 4 | SQLite 基线、具名参数、`RETURNING`、向量构造、提取和距离函数的类型 |
| Cloudflare D1 | 8 | SQLite 基线、`?` 和 `?NNN`，按 D1 接口限制诊断具名参数与 SQL 事务控制 |
| rqlite | 3 | SQLite 基线、CTE、参数、`PRAGMA table_info` 和目录绑定 |
| MariaDB | 457 | `RETURNING`、序列、锚定类型、记录类型、事件和处理器、复合触发器、多事件触发及更新列过滤、`DO` 与函数结果集约束 |
| TiDB | 453 | MySQL 兼容查询、分布式 DDL、恢复、历史读、递归 CTE 限制、`DO` 及 `EXPLAIN` |
| OceanBase MySQL | 279 | MySQL 兼容查询、索引提示、锁定读、分布式语法及 `EXPLAIN` |
| OceanBase Oracle | 59 | `EXPLAIN`、表组成员、多列 DDL、序列排序与重启、参数及局部变量、游标与动态 SQL |
| Firebird | 269 | 分页、`UPDATE OR INSERT`、PSQL、游标、触发器、异常、动态 SQL、数组、数值和时区类型、跨版本时间字面量、二进制和分段字符串、字符集引导符、`AT`、`EXTRACT`、时区与 `DECFLOAT` 会话上下文 |
| 达梦 DM8 | 116 | `IDENTITY`、`AUTO_INCREMENT`、分页、`EXPLAIN`、DMSQL 计算函数、过程结果集、行级和语句级 DML 触发器 |
| Trino | 226 | Catalog/Schema、`UNNEST`、有符号整数与数组类型、二进制字面量、DDL、物化视图、预编译与会话语句、ROW 命名成员、位置下标、星号展开与输出列别名 |
| Amazon Athena | 179 | Trino 查询、`UNNEST`、Hive／Iceberg／S3 Tables CTAS、WITH NO DATA、分区和分桶、压缩版本检查、脚本目录、`UNLOAD`、预处理参数、外部表和 Iceberg 的 Hive 建表语法、分区维护与目录绑定 |
| SAP ASE | 92 | T-SQL 基线、默认双引号、GO、TOP、ROWS LIMIT/OFFSET、AT ISOLATION、表锁、SELECT INTO、集合查询输出、原生类型和脚本目录诊断 |
| Yellowbrick | 125 | 标识符、查询绑定、字节长度和 DECIMAL、分布、排序、聚簇、临时表选项、CTAS 列清单、咨询性键约束及 RANGE/HASH 分区 |
| Babelfish | 74 | T-SQL 词法与目录绑定、GO、TOP 百分比、版本化 OFFSET/FETCH、FOR 输出限制、执行计划、ROWVERSION 配置和写入语义 |
| SAP IQ | 83 | 标识符、行限制、无符号整数、原生时间与大字段类型、精确数值、字节长度、dbspace、RLV、IQ UNIQUE、HG/CMP/WD 等索引及列绑定 |
| Aurora DSQL | 194 | 标识符、字符串、CTE、查询绑定、异步索引、索引表达式和类型、提交阶段行锁、列存储模式和类型、序列与标识列 CACHE、外键绑定、约束维护和事务边界 |
| Couchbase SQL++ | 330 | JSON 字符、标识符、参数、MISSING、对象、数组、字段与切片、集合谓词、单值投影、分页、集合路径、UNNEST、LET、GROUP AS、LETTING、文档 INSERT／UPSERT／UPDATE／DELETE 、更新迭代、SCOPE／COLLECTION DDL 和 GSI |
| Vitess VTGate | 196 | USE 路由、绑定变量、列偏移、批量 VALUES、VSchema、Vindex、序列注册与分配、自增映射、拓扑 SHOW 与 VEXPLAIN |
| Spark SQL | 164 | 分区键与分区内排序、空值安全比较、`DIV`、反引号、原始字符串、命名参数、`ARRAY`／`MAP`／`STRUCT`、基础 `INSERT … SELECT`、`LATERAL VIEW` 的展开列与关联绑定、`STACK` 和 `JSON_TUPLE`、FROM 表值函数、显式关联与命名实参、带后缀的数值及十六进制字节 |
| Hive | 51 | `DISTRIBUTE BY` 和 `SORT BY`、复合类型、派生表、插入查询、缺失排序列诊断、Hive 生成列命名与 `LATERAL VIEW` 别名约束，以及 Hive 数字后缀和符号边界、`STACK`、`JSON_TUPLE` 与 `PARSE_URL_TUPLE` |
| Databricks SQL | 38 | `QUALIFY` 的投影别名与窗口要求、命名与位置参数、分区排序、`LATERAL VIEW`、FROM 表值函数与 Databricks Runtime 版本检查、带后缀的数值及十六进制字节 |
| BigQuery | 251 | 带引号的表路径和目录绑定、字符串与 BYTES、参数模式、显式数组与结构体类型、`UNNEST WITH OFFSET`、值表投影、命名窗口和 `QUALIFY`、基础 `UPDATE … FROM` |
| Firebolt | 41 | 标识符及参数、Fact／Dimension、主索引、分区表达式、存储选项、CTAS 前缀别名、CLONE、主索引维护 |
| Firebolt Core | 43 | 运行环境特性、主索引、表与列压缩、CTAS 输出列、外键与咨询性唯一约束的目录绑定 |
| Azure Synapse 专用 SQL 池 | 58 | Hash、Round Robin、Replicate、行存与列存索引、分区常量、CTAS 列绑定和 MAXDOP、非强制主键与唯一键、临时表、数据库兼容级别和 RENAME OBJECT |
| Apache Drill | 105 | 文件路径、三种引号模式及跨语句切换、文件表函数及内联结构、工作区、分区 CTAS、零基下标、元数据行过滤及诊断 |
| Apache Druid | 72 | ANSI 引号与大小写、参数、SELECT 和 VALUES 摄取、时间分区、聚簇列、覆盖谓词、UTC 半开区间及查询目录 |
| Apache Pinot | 102 | ANSI 引号与大小写、分页、CTE、EXPLAIN、SET 和 OPTION 作用域、查询引擎语义、列角色、表属性、两种物理表、SHOW 和 DROP |
| CUBRID | 168 | 标识符和参数、表达式分页、索引提示、SERIAL、集合元素域、构造器、成员关系与运算 |
| SAP SQL Anywhere 17 | 114 | ANSI、方括号和反引号，字符串及变量，FIRST/TOP 和 LIMIT，UPDATE/DELETE 分页，游标并发意图、脚本内变量生命周期、临时表目录遮蔽、自动编号及计算列 |
| ksqlDB | 108 | 流表和消息头、Kafka 主题属性、复合主键、聚合及连接窗口、EMIT、重分区、目录更新和可写列 |
| AlloyDB / AlloyDB Omni | 53 | PostgreSQL 名称与参数、VECTOR 类型和字面量、三种距离操作符、ScaNN 键和选项的类型与版本校验 |
| IBM Netezza Performance Server | 93 | 默认名称规则、布局、CTAS、维护和事务检查、四种时态引用、参数绑定与历史列 |
| VoltDB / Volt Active Data | 57 | 无引号名称和参数、表和流、分区键、ASSUMEUNIQUE、TTL、导出和迁移、目录绑定与版本边界 |
| Oracle TimesTen Classic／Scaleout | 63 | 位置和命名参数、FIRST 和 ROWS、TT 原生类型、CTAS、全局临时表、哈希索引、老化和分布策略 |
| CrateDB | 109 | 参数与标识符、数组与对象、分片路由、全文索引、对象键校验、字段投影与会话设置 |
| YDB / YQL | 131 | 字符串模式、数值字面量、命名参数、行列存储、哈希分区、TTL、UPSERT、REPLACE INTO、二级索引及目录校验 |
| MonetDB | 164 | 字符串、BLOB、Unicode、合并表与分区、CTAS、索引、表访问模式、事务回滚和模式作用域 |
| Hologres | 41 | PostgreSQL 名称和参数、建表属性与版本、分布键和主键约束、存储模式、属性列和原始值、ALTER 目录校验 |
| SingleStore | 34 | 行存和引用表、分片和排序键、列组、时序列与自动统计选项、列绑定和唯一键覆盖 |
| Spanner GoogleSQL | 269 | 命名参数、字节文字、数组和结构体、`UNNEST WITH OFFSET`、值表投影、表级主键及排序、交错表、行删除策略、列类型与长度、派生表列绑定、`QUALIFY` 方言边界、视图安全作用域、视图依赖及变更流定义和读取函数 |
| Spanner PostgreSQL | 239 | 参数和名称解析、UPSERT、交错表和索引、TTL 策略、生成列类型和写入、ALTER 依赖、变更流定义和读取函数、视图安全模式及本地依赖 |
| Redshift | 93 | `QUALIFY`、`TOP`、分布和排序键、`ENCODE AUTO`、`SUPER`／`VARBYTE`、PartiQL 路径、JSON 函数及 `UNNEST`、`UNPIVOT` 行源及会话大小写设置 |
| Snowflake | 156 | 半结构化路径和函数、动态表、窗口、显式事务和 DDL 隐式提交、FLATTEN、链式作用域、Time Travel 和克隆 |
| Impala | 13 | 反引号和名称大小写、字符串列别名、复合列类型、`LIMIT … OFFSET`、分区列、文件格式、存储路径、排序键和 CTAS 分区列顺序 |
| Dremio | 16 | 按路径绑定表、`QUALIFY` 窗口过滤、Iceberg 分区变换和参数类型、`LOCALSORT BY`、CTAS 布局字段 |
| Databend | 19 | 引号和大小写、美元引号字符串、`UINT64`／`VARIANT`、分页和 `QUALIFY`、`LINEAR`／`HILBERT` 聚簇键与 CTAS 字段绑定 |
| Kylin | 15 | 查询与 VALUES、CTE、分组集、命名窗口、动态参数、LIMIT / OFFSET / FETCH、标识符折叠与名称绑定 |
| SAP HANA | 18 | 系统 DUMMY 表、SELECT TOP／LIMIT、行列存储表、LOADABLE、SECONDDATE、UPSERT／REPLACE、分区目标与主键验证 |
| Phoenix | 21 | SELECT 分页、UNSIGNED_LONG、SALT_BUCKETS、IMMUTABLE_ROWS、SPLIT ON、UPSERT VALUES／SELECT、原子更新与版本门槛 |
| Informix | 90 | 前置 SKIP/FIRST/LIMIT、绑定参数、SERIAL8、WITH NO LOG、跨库名称、DML 目标、切库、关闭及事务限界 |
| Vertica | 66 | 大小写不敏感的名称查找、类型转换、LIMIT OVER、表排序与分段、标准／实时聚合／Top-K 投影、编码、分区范围及脚本内投影变化。MATCH_COLUMNS、UDTF 投影和服务端目录同步待接入 |
| Teradata | 97 | 名称查找、QUALIFY、TOP WITH TIES、主索引、SAMPLE、CTAS 源列、统计选项和提交后行策略。服务端对照待补 |
| Exasol | 122 | 模式与字段绑定、分页、分布键、分区键、Skyline、层次查询、父级关系、路径函数、LOCAL 和 QUALIFY |
| QuestDB | 91 | 时间戳、分区、采样及补点校验、ASOF／LT／SPLICE、时间戳继承、TOLERANCE、连接键绑定和 LIMIT |
| InfluxDB 3 Core SQL | 14 | API 具名参数、DataFusion 转换和分桶、补点缺少时间边界、选择器结构及字段绑定 |
| CnosDB | 93 | 隐式 time、TAGS、字段编码、目录绑定、INSERT 和分桶、数据库选项、字段变更、SHOW 和 DESCRIBE |
| TDengine | 19 | 超级表、子表与标签校验、时间窗口及偏移、步长、补点与窗口列类型 |
| IoTDB 表模型 | 20 | 显式和隐式时间列、列角色、注释、TTL、目录绑定和版本约束 |
| IoTDB 树模型 | 50 | 测点和别名、对齐读写、路径通配、时序数据类型、时间条件、删除及脚本内绑定 |
| Greenplum | 44 | PostgreSQL 词法、Hash/随机/复制分布、唯一键覆盖、不强制外键、AO 行列存、列压缩、CTAS 前缀别名、ALTER 分布绑定 |
| Cloudberry | 19 | 分布和操作符类、CTAS、ALTER、AO 列压缩、唯一键覆盖 |
| RisingWave | 14 | APPEND ONLY、水位线、TTL、时间类型与物化视图 EMIT 策略 |
| Materialize | 12 | 物化视图 IN CLUSTER、ASSERT NOT NULL、PARTITION BY 与查询输出校验 |
| Apache Ignite 2 | 38 | JDBC 问号参数、分页、EXPLAIN、缓存与亲和键、二级索引、INLINE_SIZE 及 PARALLEL |
| Apache Ignite 3 | 75 | JDBC 问号参数、分页、EXPLAIN、共置键、排序与散列索引、分布区 DDL、存储配置、复制与 quorum 检查 |
| Microsoft Access | 21 | 方括号名称、日期与时间字面量、货币精度、TOP PERCENT、DISTINCTROW 和 DELETE * |
| InterSystems IRIS | 22 | DISTINCT BY 输入列绑定、TOP、LIMIT/FETCH、%NOLOCK、%STARTSWITH 和包含谓词 |
| InterSystems Caché | 7 | DISTINCT BY、TOP、%NOLOCK、前缀和包含谓词，保留独立连接与编译身份 |
| HSQLDB | 138 | MEMORY/CACHED/TEXT、IDENTITY、SELECT LIMIT/TOP、ANSI 分页、EXPLAIN、CTAS、系统时间周期、版本控制、历史查询、周期列作用域与写入检查、期间谓词及服务器时态元数据 |
| Apache Derby | 189 | ANSI 分页、WITH NO DATA、列名重映射、IDENTITY、生成列、FOR BIT DATA、会话临时表、schema 切换、可更新游标、查询隔离、触发器过渡行和表、MERGE 分支、TABLE 函数源和 JDBC 生成列元数据 |
| 崖山 YashanDB | 17 | Oracle 兼容查询、HEAP/TAC/LSC、LSC 排序、MCOL 和维护操作 |
| KWDB | 24 | 时序库、分区间隔、标签、主标签、表保留期、哈希设置及跨语句字段绑定 |
| TDSQL MySQL | 13 | SHARDKEY、广播表、分片字段类型及主键和唯一键覆盖检查 |
| OpenTenBase | 12 | SHARD、REPLICATION、TO GROUP、分片字段绑定和 RETURNING |
| PolarDB-X | 45 | AUTO 与 DRDS 库模式和分布策略、全局及聚簇索引、覆盖列、索引独立分区，以及基于目录的字段绑定 |
| GBase 8a | 11 | 分布键、复制表、字段绑定、分布键类型 |
| GBase 8s | 46 | 日志、NLS、表空间、锁、RAW、分片、跨库同名表与限定列、切库和关闭数据库 |
| XuguDB | 27 | 两级分区、分区值与界限、自动扩展、分区读和相邻值元组写入 |
| GBase 8c | 20 | 创建和修改分布、CTAS 分布键绑定、节点组和存储参数 |
| GoldenDB | 17 | Hash/Range 分片、分片组、边界及独立和表内全局索引 |
| Manticore Search | 26 | 全文表达式、参数权重、存储字段、隐式文档 ID、元数据查询 |
| Inceptor | 22 | Holodesk 行存、Rowkey、分桶、分区列、事务 ORC 和二级索引 |
| ArgoDB | 18 | Holodesk、外表、TTL、分桶、分区列、字段绑定和二级索引 |
| Doltgres | 24 | 历史读、CTE 优先、DESCRIBE、SHOW 当前对象、内置版本控制函数 |
| IvorySQL | 19 | 会话兼容模式、事务回滚、DUAL、时间伪列和 Oracle 兼容类型 |
| SUNDB | 31 | 四种表放置方式、分片值及组、REBALANCE、列与主键约束 |
| OSCAR | 16 | 表空间、文件大小及自动扩展、版本函数、查询列和索引名称 |
| Cassandra CQL | 112 | 标识符、字面量、复合键、限行、写入选项、键空间、集合索引和版本化 SAI 规则 |
| ScyllaDB | 45 | BYPASS CACHE、限行、写入、Tablets、键空间和本地索引的完整分区键绑定 |
| Apache Flink SQL | 36 | 反引号、精确大小写、流表、水位线、计算列、虚拟元数据列和写入限制 |
| Vastbase G100 | 26 | 行／列存储、列压缩、局部聚簇键、存储参数和兼容类型 |
| HighGo PG | 6 | PostgreSQL 查询、RETURNING、冲突更新、会话设置和方言边界 |
| HighGo MySQL | 18 | USE schema、标识符、建表与索引版本、写入及目录绑定 |
| PrestoSQL | 57 | 旧版查询、`UNNEST`、二进制字面量、DDL、预编译、会话语句和物化视图差异、ROW 命名成员、位置下标和星号展开 |
| H2 Regular | 130 | 查询、行函数、类型化表、二进制和 Unicode 字面量、空 IN、序列和 `SET SCHEMA` |
| H2 Oracle 模式 | 138 | 字面量、兼容类型、时间函数、序列、schema 与事务上下文、MERGE 的更新／删除条件、列变更及类型化行函数 |
| H2 STRICT 模式 | 29 | 禁用兼容式分页、MINUS、空 IN 和旧自增语法，保留 FETCH、标准序列、事务上下文和列类型变更 |
| H2 PostgreSQL 模式 | 37 | 模式切换、兼容类型、EXTRACT、数值推导、分组序号与有限的 upsert、UPDATE FROM |
| H2 MySQL 模式 | 50 | 写入分支、冲突列绑定、二进制字面量、数值及时间类型、索引与唯一约束 |
| H2 MariaDB 模式 | 8 | 写入冲突、类型参数和命名唯一约束 |
| H2 SQL Server 模式 | 28 | 词法模式切换、方括号、二进制、写入 TOP、表提示、类型和标量表达式 |
| H2 Legacy 模式 | 12 | 兼容分页和写入 TOP、旧版 MERGE、IDENTITY 序列与类型边界 |
| H2 DB2 模式 | 15 | 读取隔离后缀、虚表、带模式名的序列、位字符类型和兼容分页 |
| H2 Derby 模式 | 12 | 隔离级别与 JOIN 尾部限制、虚表、标准自增和分页 |
| H2 HSQLDB 模式 | 12 | LIMIT、MINUS、日期函数、文字加法和声明类型 |
| Db2 LUW | 143 | 分页、读写隔离级别、会话路径与锁超时、显式表锁、参数占位符、`EXPLAIN` 计划选项、`MERGE` 和 `BUSINESS_TIME` 写入 |
| Db2 for i | 151 | 系统命名字符、库路径、物理名称、记录格式、VOLATILE、脚本绑定和替换、RRN、SET SCHEMA DEFAULT、库列表、对象和列标签 |
| Db2 for z/OS | 285 | 数据库、缓冲池、CCSID、存储组、卷集合、加密标签、UTS 分区、页号、工作文件、表位置、删除保护、表选项与物理脚本依赖 |
| MariaDB Oracle 模式 | 148 | 引号、DUAL、MINUS、类型重映射、脚本目录、函数、过程、局部作用域、循环、游标及异常处理 |
| Microsoft Fabric Warehouse | 217 | 表与类型、CTAS、聚簇、列扩宽、FROM-first、QUALIFY、窗口、GROUP／ORDER BY ALL、嵌套 CTE、SELECT INTO、时间旅行、COPY INTO 和 BULK INSERT |
| EDB Postgres Advanced Server | 319 | 兼容类型及函数、Redwood 事务作用域、同义词、数据库链接、层级查询、ROWID、SPL 过程与匿名块、游标行类型、包规则、公开记录和 REF CURSOR 及自治事务 |
| MySQL NDB Cluster | 128 | 显式存储引擎、注释、分区、索引、自动增长、外键、加列和默认值、改名、CREATE LIKE、分区 DML 及 Disk Data |
| DuckDB | 98 | 列选择器、Lambda、宏、`FROM` 优先与通配符修饰 |
| ClickHouse | 43 | 查询修饰、采样、通配符排除、`WITH FILL` |
| CockroachDB | 22 | 历史读、索引列、时区与 `EXPLAIN` 指纹 |
| YugabyteDB | 90 | Tablet 布局、行锁、类型变更、系统函数与 `EXPLAIN` |
| openGauss | 12 | 数据库兼容模式与时区表达式 |
| Doris | 33 | OLAP 表布局、通配符排除与替换 |
| SelectDB | 3 | Doris 兼容语法中的分布键、自动分桶、通配符排除和列名绑定 |
| StarRocks | 26 | OLAP 表布局、`QUALIFY`、通配符排除 |
| 自定义 MySQL / PostgreSQL | 2 | 连接预设按显式选择的语法家族提供基础分析 |

## 如何更新

1. 在对应方言的 `.sqltest` 中补正例、反例和有差异的版本或模式。名称绑定问题可用同文件的 `catalog` 块，SQL 内的普通注释可照常书写。
2. 涉及 AST、IR、补全或格式化时，补对应的 C++ 回归。需要验证同方言生成时，检查重新解析后的类型、作用域和关键属性；跨方言转换则记录等价条件与拒绝条件。
3. 跑下面的回归，再更新表中用例数和「下次从这里开始」。有真库结果时记录数据库版本及验证范围；只有本地测试时，实库验收仍保留为待做。

当用例依赖前一条 SQL 的设置、DDL 或事务状态时，在同一个 `<<SQL` 块内放入整段脚本，用 `script-valid` 或 `script-error 诊断代码` 指定结果。块内可直接写普通 SQL 注释，也可包含函数或存储过程。例子见 [PostgreSQL 会话变量绑定用例](../tests/sql/syntax/postgresql/routine-session-policy.sqltest)。

```sh
cmake -S . -B build/compiler -DNAVIDOG_COMPILER_ONLY=ON -DNAVIDOG_BUILD_TESTS=ON
cmake --build build/compiler
ctest --test-dir build/compiler --output-on-failure
```

已有 [ANTLR 差异审计](../scripts/audit-sql-antlr.py) 及 [PostgreSQL](../scripts/sql-grammar/postgresql-native/README.md)、[SQL Server](../scripts/sql-grammar/sqlserver-native/README.md)、[TiDB](../scripts/sql-grammar/tidb-native/README.md) 原生验证流程，可用于定位候选缺口。每条差异仍按目标产品与版本确认。

## 最近完成

- 2026-12-06 · H2 MySQL 和 MariaDB 模式新增 58 条测试，全部与原生 H2 2.5.252 的接受和报错行为对照。整数显示宽度和 UNSIGNED 保留语法来源，存储类型仍使用 H2 的有符号规则。 [H2 兼容模式](https://h2database.com/html/features.html#compatibility)
- 2026-12-06 · EDB SPL 支持 AS 和 IS 原生过程体、引号体的 LANGUAGE edbspl、参数只读和嵌套作用域、显式游标与 SQL 游标属性、精确单行 SELECT INTO、动态 SQL 绑定与权限模式。过程体模型和补全保留 SPL 上下文，新增 28 条用例。EPAS 商业实例验证待做。 [SPL 过程](https://www.enterprisedb.com/docs/epas/17/application_programming/epas_compat_spl/02_spl_programs/04_procedures_overview/01_creating_a_procedure/) [参数模式](https://www.enterprisedb.com/docs/epas/latest/application_programming/epas_compat_spl/02_spl_programs/06_procedure_and_function_parameters/02_parameter_modes/)

- 2026-12-05 · 新增 TDSQL MySQL、OpenTenBase、PolarDB-X DRDS 的本地前端。IR 保留分片键与存储组，以及 DRDS 分库和分表算法各自的参数。TDSQL 按官方规则校验分片字段类型和主键、唯一键覆盖。新增 41 条回归。OpenTenBase 测试镜像启动需要有效许可，TDSQL 与 PolarDB-X DRDS 仍待集群对照。 [TDSQL 建表](https://cloud.tencent.com/document/product/557/8767) [OpenTenBase 分布表](https://docs.opentenbase.org/en/guide/03-basic-use/) [PolarDB-X DRDS 建表](https://doc.polardbx.com/dev-guide/topics/create-table.html)

- 2026-12-05 · 新增崖山 YashanDB 与 KWDB。崖山的 IR 保留三种表存储类型、LSC 排序键、NULLS 顺序、SCOL 与维护选项。崖山 23.4.7.100 对照了表类型、排序字段、COMPACT、MCOL 和不允许的组合。KWDB 的 IR 保留时序数据库、分区间隔、时序标签、主标签、生命周期和哈希大小，主标签校验涉及非空、字段存在与类型。新增 41 条本地回归。KWDB 的验收依据产品文档，容器镜像下载未完成，服务端对照待做。 [YashanDB CREATE TABLE](https://doc.yashandb.com/yashandb/23.4/zh/All-Manuals/Development-Guide/SQL-Reference-Manual/SQL-Statements/CREATE-TABLE.html) [KWDB 时序表](https://doc.kaiwudb.com/template_version/pc/doc/v3.2.1/sql-reference/ddl/ts-db/ts-table.html)

- 2026-12-05 · 新增 HSQLDB 和 Apache Derby。HSQLDB 的表存储模式、前置 LIMIT、分页和 CTAS 数据标志写入 IR。Derby 强制 CTAS 使用 WITH NO DATA，绑定输出列名与宽度，保留 FOR BIT DATA、自动编号的起始值、步长和循环，跨语句保留直接投影的列类型。HSQLDB 2.7.4 和 Derby 10.17.1.0 使用临时嵌入库对照执行了分页、建表、类型和预期失败。新增 47 条本地用例。 [HyperSQL 数据访问](https://hsqldb.org/doc/2.0/guide/dataaccess-chapt.html) [Derby CREATE TABLE](https://db.apache.org/derby/docs/10.17/ref/rrefsqlj24513.html)

- 2026-12-05 · 新增 Access、InterSystems IRIS 与 Caché 的本地 SQL 前端。Access IR 保留 TOP 的百分比、排序时的并列语义和 DISTINCTROW，日期保持原文、货币保持四位小数。UCanAccess 5.2.0 已对照日期、金额、TOP、LIKE 和 DISTINCTROW。ACE 文档所述 TOP PERCENT 与并列语义仍待 Windows 验收，UCanAccess 对这两处行为有差异。IRIS 2026.3.0.212 对照验证了 DISTINCT BY 输入绑定、%NOLOCK、前缀与包含匹配、TOP 及分页。Caché 2018.1 参考产品文档覆盖共享语法，待独立实例验收。新增 50 条本地用例。 [Access 选择谓词](https://learn.microsoft.com/en-us/office/vba/access/concepts/structured-query-language/all-distinct-distinctrow-top-predicates-microsoft-access-sql) [IRIS SELECT](https://docs.intersystems.com/irislatest/csp/docbook/Doc.View.cls?KEY=RSQL_select) [Caché DISTINCT](https://docs.intersystems.com/latest/csp/docbook/DocBook.UI.Page.cls?KEY=RSQL_distinct)

- 2026-12-05 · 新增 Ignite 2 与 Ignite 3 的独立前端。Ignite 2 的缓存选项保留大小写和源码范围，亲和键绑定到主键。Ignite 3 的 IR 保留共置字段、分布区和存储配置，以及主键索引类型和列方向。对照执行了 Ignite 2.17.0 和 Ignite 3.1.0 的分页、建表、主键、选项、EXPLAIN 和代表性错误。新增 47 条本地回归。 [Ignite 2 DDL](https://ignite.apache.org/docs/ignite2/latest/sql-reference/ddl) [Ignite 3 DDL](https://ignite.apache.org/docs/ignite3/latest/sql-reference/ddl)

- 2026-12-05 · 新增 Cloudberry、RisingWave 和 Materialize 的本地编译入口。IR 保留 Cloudberry 的分布策略和操作符类、RisingWave 的水位线表达式与发出策略，以及 Materialize 的物化视图集群、非空断言及分区列。新增 41 条本地用例。三者服务端验收单独记录。 [Cloudberry 建表](https://cloudberry.apache.org/docs/sql-stmts/create-table/) [RisingWave 水位线](https://docs.risingwave.com/sql/commands/sql-create-table) [Materialize 物化视图](https://materialize.com/docs/sql/create-materialized-view/)

- 2026-12-05 · 新增 TDengine 和 IoTDB 表模型。TDengine 的超级表标签、子表标签值、窗口分组、间隔、偏移、步长和补点都有独立 IR 字段。IoTDB 表模型保留列角色、隐式时间列和 TTL，编辑器按保存的连接模式选择前端。TDengine 3.3.6.13 和 IoTDB 2.0.11 对照执行了表结构、查询和代表性错误。新增 39 条用例。 [TDengine 数据建模](https://docs.tdengine.com/quick-start/data-modeling/) [IoTDB 表管理](https://iotdb.apache.org/UserGuide/latest-Table/Basic-Concept/Table-Management_apache.html)

- 2026-12-05 · 新增 QuestDB、InfluxDB 3 Core SQL 和 CnosDB。本地 IR 保存 QuestDB 的 LATEST ON 和 SAMPLE BY 子句、InfluxDB 选择器的时间及值字段，以及 CnosDB 的隐式时间列、标签和字段压缩编码。QuestDB 9.1.0、InfluxDB 3 Core 3.12.3 和 CnosDB 2.4.3（c760943）已用隔离实例对照成功与错误用例。新增 46 条回归。InfluxDB 的验收覆盖 SQL 查询接口，应用连接的执行能力仍按现有驱动支持范围。 [QuestDB SAMPLE BY](https://questdb.com/docs/query/sql/sample-by/) · [InfluxDB 选择器](https://docs.influxdata.com/influxdb3/core/reference/sql/functions/selector/) · [CnosDB DDL](https://docs.cnosdb.com/en/docs/2.4.x/reference/sql/ddl/)

- 2026-12-05 · 新增 Informix、Vertica、Teradata、Exasol 本地前端。统一模型保留了 Informix 分页的计数和偏移、Vertica 分区限行的分组及排序、Teradata 主索引和主键的区别，以及 Exasol 的分布和分区键。新增 46 条本地回归。四种产品仍需服务端验收。 [Informix 分页](https://www.ibm.com/docs/en/informix-servers/14.10.0?topic=clause-restricting-return-values-skip-limit-first-options) · [Vertica LIMIT](https://docs.vertica.com/24.2.x/en/sql-reference/statements/select/limit-clause/) · [Teradata 主索引](https://docs.teradata.com/r/Lake-Working-with-SQL/SQL-Commands/SQL-Data-Definition-Language/Table-Statements/CREATE-TABLE-and-CREATE-TABLE-AS/CREATE-TABLE-Index-Definition-Clause/PRIMARY-KEY-and-UNIQUE-Constraints-or-Primary-Indexes?contentId=Z5ZehAA2s8PqvopByD1wMA) · [Exasol CREATE TABLE](https://docs.exasol.com/db/latest/sql/create_table.htm)

- 2026-12-05 · 新增 Kylin、SAP HANA、Phoenix 本地前端。Kylin 用外部目录绑定只读查询。SAP HANA 在 AST 和 IR 保留表存储、装载方式、UPSERT 的分区与匹配策略。Phoenix 保留分片选项、拆分点和原子写入动作，并检查更新目标和版本。Phoenix 5.2.1 原生解析器对照了 11 条合法语句与 2 条不支持的写入语句。Calcite 1.40.0 对照了 6 条 Kylin 使用的查询形式。三种数据库的完整服务端连接与执行验收待做。 [Kylin SQL](https://kylin.apache.org/docs/query/specification/sql_spec/) · [SAP HANA UPSERT](https://help.sap.com/docs/HANA_CLOUD_DATABASE_CN/e982e0f3783f4c099bb1d97cbe445673/ea8b6773be584203bcd99da76844c5ed.html) · [Phoenix SQL](https://phoenix.apache.org/docs/grammar/)

- 2026-12-05 · Impala、Dremio、Databend 的独立编译入口已接入。统一 IR 保存物理布局及源码范围，列名和表达式根据表定义或 CTAS 的输出绑定。Databend 1.2.925-patch-15 对照了引号、常见字符串转义、`UINT64`、分页、无窗口的 `QUALIFY`、两种聚簇策略、聚簇 CTAS 及错误诊断。该版本的默认目录拒绝 `PARTITION BY`，目录能力仍需根据版本和连接上下文确定。Impala 和 Dremio 已完成本地回归，实库验收待做。 [Impala CREATE TABLE](https://impala.apache.org/docs/build/html/topics/impala_create_table.html) · [Dremio CREATE TABLE](https://docs.dremio.com/current/reference/sql/commands/create-table/) · [Databend CREATE TABLE](https://docs.databend.com/sql/sql-commands/ddl/table/ddl-create-table)

- 2026-12-05 · Spanner PostgreSQL 和 Redshift 复用 PostgreSQL 的基础语法并分别实现产品扩展，Snowflake 使用独立方言。IR 记录 Spanner 的交错父表及删除策略、Redshift 的分布和排序键、Snowflake 的路径运算符和原始对象键大小写。新增 54 条语法及语义用例。Spanner 官方模拟器 1.5.59 对照了两种交错表、主键顺序和类型拒绝、级联删除、位置参数及 `ON CONFLICT … RETURNING`。三个产品的云服务验收待做。 [Spanner PostgreSQL DDL](https://docs.cloud.google.com/spanner/docs/reference/postgresql/data-definition-language) · [Redshift CREATE TABLE](https://docs.aws.amazon.com/redshift/latest/dg/r_CREATE_TABLE_NEW.html) · [Snowflake 半结构化数据查询](https://docs.snowflake.com/en/user-guide/querying-semistructured)

- 2026-12-05 · 新增 Spark SQL、Hive、Databricks SQL、BigQuery 与 Spanner GoogleSQL 的本地编译入口。Spark 家族用独立 IR 保存分区表达式、分区内排序、`CLUSTER BY` 和源码位置。GoogleSQL 保留参数引用、数组元素类型和 BigQuery 限定表路径。Databricks 与 BigQuery 的 `QUALIFY` 按产品启用并校验窗口依赖。Spark 3.5.5 对照执行了分区排序、数值类型和空值安全比较。Hive 4.0.1 对照执行了基础查询，并通过原生 `EXPLAIN` 验证分区键和降序排序。BigQuery 模拟器对照了标量参数、字符串、数组类型和命名窗口。Databricks、Spanner 与 BigQuery 云服务的实库验收待做。 [Spark SQL 查询](https://spark.apache.org/docs/3.5.6/sql-ref-syntax-qry-select.html) · [Databricks SQL 查询](https://docs.databricks.com/aws/en/sql/language-manual/sql-ref-syntax-qry-query) · [BigQuery 词法](https://docs.cloud.google.com/bigquery/docs/reference/standard-sql/lexical) · [Spanner GoogleSQL 查询](https://docs.cloud.google.com/spanner/docs/reference/standard-sql/query-syntax)

- 2026-12-05 · 新增 Dolt、GreatSQL、TimescaleDB、SelectDB、Turso、Cloudflare D1、rqlite 的本地编译入口，并补充 PolarDB MySQL 版本与两个自定义连接预设的路由。Dolt 2.7.9 已实测同一查询读取两个提交、历史列改名、CTE 忽略快照条件和历史目标拒绝写入。TimescaleDB 2.32.2 已实测连续聚合开关、布尔值写法和 `time_bucket` 的时间及整数返回类型。GreatSQL 8.4.4-5 已验证 UPSERT 和窗口排序。rqlite 10.8.1 和 libSQL 已验证各自的参数查询，libSQL 还验证了返回列与向量函数。新增 49 条语法及语义用例。 [Dolt 历史查询](https://www.dolthub.com/docs/sql-reference/version-control/querying-history/) · [TimescaleDB 连续聚合](https://www.tigerdata.com/docs/reference/timescaledb/continuous-aggregates/create_materialized_view) · [D1 参数](https://developers.cloudflare.com/d1/worker-api/prepared-statements/) · [D1 事务](https://developers.cloudflare.com/d1/sql-api/sql-statements/)

- 2026-12-05 · 查询编辑器将有控制流的 T-SQL 作为完整批次处理，`GO` 分隔局部变量作用域。诊断、补全、结构导航、AST 查看和同方言 IR 回写共用批次解析。编译器保留分支、循环、异常、内嵌事务与保存点。执行入口整批交给驱动，保留参数绑定和危险写入确认。批次内写入显示位置及风险，影响行数留给服务器执行路径判定。新增 11 条用例。SQL Server 2022 CU28 的原文、格式化与 IR 回写结果一致，覆盖循环、`GO` 后重新声明、事务保存点，以及回滚后重抛并返回零活动事务。嵌套 IF 回写保留 `ELSE` 归属，超过深度限额时返回诊断。Qt 核心回归覆盖 macOS 查询线程的 DDL 解析栈空间。`GO` 的重复次数及行尾注释暂未接入。

- 2026-12-05 · Oracle 局部变量支持 `NOT NULL`、显式初始化和原生回写。局部变量、记录字段及强 REF CURSOR 的 PL/SQL 记录保留 `%TYPE` 非空继承，表列与 SQL 游标输出的非空性不会成为局部声明约束。校验缺失初始化和直接的 `NULL` 赋值，依赖运行时值的表达式交由 Oracle 判定。新增 13 条用例。Oracle Free 23.26.1 通过 5 组原文、格式化和 IR 回写对照，另对照 6 种原生拒绝情况。 [Oracle %ROWTYPE](https://docs.oracle.com/en/database/oracle/oracle-database/21/lnpls/ROWTYPE-attribute.html)

- 2026-12-05 · Oracle 游标输出可描述嵌套记录和集合元素，字段锚定同时参与集合元素与 `INDEX BY` 的类型检查。游标结果可用后，只按声明顺序更新依赖它的类型，补全和诊断使用实际字段。新增 7 条用例。Oracle Free 23.26.1 对照执行了游标批量读取到记录集合、两个游标提供嵌套记录字段、以及以游标字段锚定元素和索引的三组原文、格式化和 IR 回写。 [Oracle 记录变量](https://docs.oracle.com/en/database/oracle/oracle-database/26/lnpls/record-variables.html)

- 2026-12-05 · Oracle 的 `块标签.游标%ROWTYPE` 绑定到指定作用域，保留强 REF CURSOR 返回记录，回写时随块标签重命名。游标返回的字段类型和精度传给链式 `%TYPE`，补全只显示实际游标字段。新增 7 条用例。Oracle Free 23.26.1 的 3 组原文、格式化和 IR 回写结果一致，另验证了缺失字段、显式游标误用 `%TYPE` 和标量遮蔽三类错误。 [Oracle %ROWTYPE](https://docs.oracle.com/en/database/oracle/oracle-database/21/lnpls/ROWTYPE-attribute.html)

- 2026-12-05 · MySQL 括号与集合运算中的 `WITH` 保留原生绑定。同一查询表达式的后续 `WITH` 替换当前列表，派生表和标量子查询持有各自的作用域，补全按实际可见名称和字段提示。保留同方言回写中的括号、排序与分页，拒绝未验证作用域等价的跨方言转换及本地优化改写。新增 16 条用例。MySQL 8.0.30、8.0.31、8.0.36 和 8.4.11 通过 102 组用例与版本组合的原文、格式化和 IR 回写执行对照。限定列名的外层排序在部分版本有不同的原生绑定，仍需细化版本规则。 [MySQL WITH](https://dev.mysql.com/doc/refman/8.4/en/with.html) · [括号查询表达式](https://dev.mysql.com/doc/refman/8.4/en/parenthesized-query-expressions.html)

- 2026-12-05 · T-SQL 动态字面量的结果描述支持 `TRY/CATCH`、`THROW` 与跨层重抛，保留异常前已知的结果列，并在可能的结果数不一致时降低确定性。错误函数输出保留可空的 `int`、`nvarchar(4000)` 和 `nvarchar(128)`。格式化保留过程 SQL 中的列别名大小写与布局。新增 3 条用例。SQL Server 2022 通过 14 组异常路径的首个结果集对照，原文、格式化和 IR 回写另验证成功和重抛两条执行路径。 [Microsoft TRY/CATCH](https://learn.microsoft.com/en-us/sql/t-sql/language-elements/try-catch-transact-sql) · [首个结果集描述](https://learn.microsoft.com/en-us/sql/relational-databases/system-stored-procedures/sp-describe-first-result-set-transact-sql)

- 2026-12-05 · T-SQL 支持 `BREAK`、`CONTINUE` 和单语句 `WHILE` 的组合，绑定最近一层循环，提供上下文补全，原生回写保留跳转。动态 SQL 结果描述汇总零次迭代、跳出或继续、提前返回以及循环后的路径，忽略跳转后不可达的结果，并在可能重复返回时保留可推导前缀。新增 6 条用例。SQL Server 2022 的 12 组首个结果集描述对照通过，另执行原文、格式化及 IR 回写验证 3 组有限循环结果。 [Microsoft WHILE](https://learn.microsoft.com/en-us/sql/t-sql/language-elements/while-transact-sql) · [首个结果集描述](https://learn.microsoft.com/en-us/sql/relational-databases/system-stored-procedures/sp-describe-first-result-set-transact-sql)

- 2026-12-05 · SQL Server 内存优化表类型支持 `MEMORY_OPTIMIZED` 和非聚集哈希索引，解析、补全和回写保留用户指定的 `BUCKET_COUNT`。检查必须存在索引、索引与存储方式的兼容性，以及版本相关的计算列和索引数量限制。新增 27 条用例。SQL Server 2022 的 7 组原文、格式化与 IR 回写对照通过，包括显式关闭内存优化、列级和表级索引、哈希主键。引擎将指定的 48 个桶按实际目录报告为 64，回写保留原值 48。 [Microsoft CREATE TYPE](https://learn.microsoft.com/en-us/sql/t-sql/statements/create-type-transact-sql) · [内存优化表索引](https://learn.microsoft.com/en-us/sql/relational-databases/in-memory-oltp/indexes-for-memory-optimized-tables)

- 2026-12-05 · SQL Server 的表类型和表变量支持列级及表级 `INDEX`，保留聚集方式、唯一性、字段方向与 `INCLUDE`。检查重复索引或字段、缺失字段及聚集索引冲突，编辑器按当前定义补全索引字段。ScriptDOM 版本对照确定三个边界，内联索引从 2014 支持，`UNIQUE` 从 2016 支持，`INCLUDE` 从 2019 支持。SQL Server 2022 的 9 组原文、格式化和 IR 回写结果一致，校验了实际索引目录与表变量查询结果。[Microsoft CREATE TYPE](https://learn.microsoft.com/en-us/sql/t-sql/statements/create-type-transact-sql)

- 2026-12-05 · SQL Server 动态字面量可分析 `BEGIN/END`、`IF/ELSE`、提前 `RETURN` 及其后的结果。汇总可能路径，保留共同可确定的列类型，合并匿名列、可空性和变长类型宽度，定位结果宽度、数据类型或排序规则冲突。循环、运行时调用及影响后续描述的会话状态仍保守处理。SQL Server 2022 通过 14 组原生结果描述对照。本地专项覆盖多结果集、无 `ELSE`、条件空结果、局部表变量及 24 个连续分支。 [Microsoft 首个结果集描述](https://learn.microsoft.com/en-us/sql/relational-databases/system-stored-procedures/sp-describe-first-result-set-transact-sql)

- 2026-12-05 · T-SQL 过程体支持单语句和块形式的 `IF/ELSE`、嵌套 `ELSE IF`、单语句 `WHILE`。条件中的 `@var = …` 按比较绑定，`CASE … ELSE … END` 和子查询留在所属表达式内。新增 6 条用例，SQL Server 2022 原文、格式化和 IR 回写对照通过，验证三个分支及循环结束值。 [Microsoft IF/ELSE](https://learn.microsoft.com/en-us/sql/t-sql/language-elements/if-else-transact-sql)

- 2026-12-05 · SQL Server 过程与函数调用依据实际声明的表类型检查参数，拒绝字段相同但名称不同的表类型、匿名表变量和标量实参。编辑器在实际参数位置优先补全可传入的表变量，元数据同时提供已部署对象的 `READONLY` 签名。新增 9 条用例，验证过程省略参数、函数显式传 `DEFAULT`、错误类型，以及直接读取表变量为标量的诊断。SQL Server 2022 的原文、格式化与回写结果一致，Qt 测试覆盖目录采集、SQLite 缓存及过期保护。 [Microsoft 表值参数](https://learn.microsoft.com/en-us/sql/relational-databases/tables/use-table-valued-parameters-database-engine)

- 2026-12-05 · T-SQL 过程与标量函数可声明 `READONLY` 表值参数，过程体可读参数、声明具名类型的局部表变量并补全两者字段。检查只读参数被用作 DML 或 `OUTPUT INTO` 的目标、表类型字段缺失，以及参数声明缺少 `READONLY`。回写保留局部表变量名和类型身份。新增 15 条用例，SQL Server 2022 原文、格式化和 IR 回写对照通过，流程覆盖过程输出参数、标量函数以及省略过程表值参数时的空表。 [Microsoft 表值参数](https://learn.microsoft.com/en-us/sql/relational-databases/tables/use-table-valued-parameters-database-engine)

- 2026-12-05 · SQL Server 支持磁盘表类型的 `CREATE TYPE … AS TABLE`、`DROP TYPE`、类型化局部表变量及 `sp_executesql` 表值参数。脚本上下文和后台目录保留字段、类型与可空性，支持字段补全，校验具名类型及只读写入。目录中的字段读取未完成时仍保留类型名，字段校验等待完整元数据。新增 26 条语法与语义用例。SQL Server 2022 CU28 验证带序键、显式传参、空表默认及 `WITH RESULT SETS (AS TYPE …)` 的原文、格式化和 IR 回写。[Microsoft CREATE TYPE](https://learn.microsoft.com/en-us/sql/t-sql/statements/create-type-transact-sql) · [表值参数](https://learn.microsoft.com/en-us/sql/relational-databases/tables/use-table-valued-parameters-database-engine)

- 2026-12-05 · Oracle 21c 扩展迭代器支持强弱 `REF CURSOR`、`(EXECUTE IMMEDIATE … USING …)` 和查询驱动的值与键值迭代。推导强游标记录，检查弱游标和动态首源的类型声明、入绑定模式和标量或记录的可写性。固定动态 SQL 字面量在本地提示占位符数量和已知输出宽度问题。新增 25 条用例。Oracle Free 23.26.1 的原文、格式化和 IR 回写匹配 7 笔输出，验证重复绑定、运行时类型转换以及游标循环结束后仍保持打开。 [Oracle 21c 迭代控制](https://docs.oracle.com/en/database/oracle/oracle-database/21/lnpls/plsql-control-statements.html)

- 2026-12-05 · Oracle 21c 扩展迭代器支持静态 SELECT、显式带参游标、多个游标源，以及查询驱动的 `VALUES OF`、`INDICES OF`、`PAIRS OF`。绑定推导记录、显式记录及游标 `%ROWTYPE`，检查字段名、类型、宽度和可写性，补全 `WHILE`、`WHEN` 及循环体中的字段。新增 28 条用例。Oracle Free 23.26.1 的原文、格式化和 IR 回写匹配 8 笔输出，包括限定游标名、使用上一轮记录的后续查询和具有独立记录类型的迭代器。 [Oracle 21c PL/SQL 控制语句](https://docs.oracle.com/en/database/oracle/oracle-database/21/lnpls/plsql-control-statements.html)

- 2026-12-05 · MySQL 括号查询的外层行锁绑定到真正的 SELECT 输入。IR 保留各层锁与 `INTO` 的位置，支持多层查询与集合运算组合，补全实际锁定别名，语句导航分别定位内外层。新增 17 条用例。MySQL 8.0.31、8.0.36 和 8.4.11 的原文、格式化和 IR 回写分别匹配 51 行查询和锁记录，`DUMPFILE` 字节一致。 [MySQL 锁定读](https://dev.mysql.com/doc/refman/8.4/en/innodb-locking-reads.html)

- 2026-12-05 · MySQL 8.0.31 起为括号查询保留内外层 `ORDER BY`、`LIMIT` 和 `OFFSET`。外层排序仅绑定结果列，校验列位置、歧义和表限定名，补全可用的输出别名。覆盖集合运算、`TABLE`、`VALUES`、标量和派生子查询、`INSERT … SELECT`、`INTO` 与单层 CTE。新增 32 条用例。MySQL 8.0.36 与 8.4.11 的原文、格式化和 IR 回写均匹配 30 行结果。8.0.30 实测部分双层偏移结果有差异，当前版本校验要求 8.0.31 及以上。同一查询表达式的多重 WITH 和优化改写继续单独验证。 [MySQL 括号查询表达式](https://dev.mysql.com/doc/refman/8.0/en/parenthesized-query-expressions.html)

- 2026-12-05 · MySQL 8.0.36、8.4.11 和 MariaDB 11.4.12、12.3.4 的实库回放均允许从 `OLD` 和 `NEW` 读取虚拟及持久生成列。`BEFORE` 触发器内能读取临时赋值，写入后的列值由数据库重新计算。保留对应解析和补全行为，增加 8 条回归。MariaDB `SET NEW.column = DEFAULT` 使用独立的字段补全说明，并通过原文、格式化和回写验证；MySQL 两版原生拒绝此语法。 [MySQL 生成列手册](https://dev.mysql.com/doc/refman/8.4/en/create-table-generated-columns.html) · [MariaDB 生成列](https://mariadb.com/docs/server/reference/sql-statements/data-definition/create/generated-columns)

- 2026-12-05 · MariaDB 11.8 起支持触发器 `UPDATE OF` 列过滤，12.0 起支持多事件与 `INSERTING`、`UPDATING`、`DELETING`。按事件组合和时机绑定行版本、可空性与可写性，保留谓词和局部变量的遮蔽关系，编辑器补全事件、过滤列与正文谓词。新增 20 条用例。MariaDB 11.8.10、12.0.2 和 12.3.4 对照执行原文、格式化和 IR 回写，触发顺序、列过滤和行值一致。 [MariaDB 11.8 发布说明](https://mariadb.com/docs/release-notes/community-server/11.8/what-is-mariadb-118) · [MariaDB CREATE TRIGGER](https://github.com/mariadb-corporation/mariadb-docs/blob/main/server/server-usage/triggers-events/triggers/create-trigger.md)

- 2026-12-05 · MariaDB 复合触发器接入过程语法树和 IR，支持 `OR REPLACE`、`IF NOT EXISTS`、`CURRENT_ROLE` 定义者及触发顺序。绑定和补全 `OLD`、`NEW` 字段，校验时机和可写性。新增 18 条用例。MariaDB 11.4.12 与 12.3.4 的原文、格式化和回写结果一致，覆盖库存写入、异常处理和角色执行环境。 [MariaDB CREATE TRIGGER](https://mariadb.com/docs/server/server-usage/triggers-events/triggers/create-trigger)

- 2026-12-05 · Oracle PL/SQL 支持显式游标、强类型和弱类型 REF CURSOR 的 `FETCH BULK COLLECT INTO … LIMIT`。批量目标复用集合与记录绑定，检查已知输出列数、可写性和数字批量上限。新增 22 条用例，补全目标和关键字，语句导航可定位批量目标和上限。Oracle Free 23.26.1 的原文、格式化和 IR 回写结果一致，覆盖带参游标、多批读取、空批次、动态游标及小数上限的原生舍入。游标开关和非正上限的运行时异常由 Oracle 判定。 [Oracle FETCH](https://docs.oracle.com/en/database/oracle/oracle-database/19/lnpls/FETCH-statement.html)

- 2026-12-05 · Oracle PL/SQL 的 `SELECT … BULK COLLECT INTO` 保留查询和写入集合的绑定，支持标量集合、记录集合、由集合字段组成的记录和多层目标。检查可写性、集合索引和已知输出列数，补全批量关键字和目标。新增 16 条用例。Oracle Free 23.26.1 的原文、格式化和 IR 回写结果一致，验证了 CTE、集合操作、多层目标及空结果清空目标集合。 [Oracle SELECT INTO](https://docs.oracle.com/en/database/oracle/oracle-database/21/lnpls/SELECT-INTO-statement.html)

- 2026-12-05 · Oracle 23ai 支持 `MERGE RETURNING` 及 DML 投影的 `OLD`、`NEW`。编译器保留行版本、列类型与缺失行的可空性，检查 `MERGE` 返回范围和聚合限制，补全带版本限定的真实列。新增 27 条用例。Oracle Free 23.26.1 的原文、格式化和 IR 回写结果一致，覆盖相关子查询、合并更新与插入、批量返回以及插入前和删除后的空值。版本用例验证 21c 的语法边界。 [Oracle 23ai SQL 新功能](https://docs.oracle.com/en/learn/db23ai-sql-features/) · [Oracle RETURNING INTO](https://docs.oracle.com/en/database/oracle/oracle-database/26/lnpls/RETURNING-INTO-clause.html)

- 2026-12-05 · Oracle PL/SQL 支持 `record.items(i)`、`items(i).id` 和 `grid(row_index)(column_index)` 的读写。保留记录字段、集合描述、下标类型和目标的词法绑定，补全可从集合元素取字段并在返回目标中筛选集合。静态和动态 `FORALL` 可以绑定末层下标，语义检查多层路径中索引位置、只读目标和缺失字段。新增 25 条用例。Oracle Free 23.26.1 的原文、格式化与 IR 回写结果一致，覆盖块名限定、复合字段、批量入绑定和批量返回。 [Oracle PL/SQL 集合与记录](https://docs.oracle.com/en/database/oracle/oracle-database/21/lnpls/plsql-collections-and-records.html) · [Oracle FORALL](https://docs.oracle.com/en/database/oracle/oracle-database/19/lnpls/FORALL-statement.html)

- 2026-12-05 · Oracle 静态 DML 的 `RETURNING` 和 `RETURN` 可绑定标量、记录、集合及记录中的集合。解析和 IR 保留 `BULK COLLECT INTO`，补全按目标类型过滤。语义校验目标可写性、已知返回列数、整数集合下标、`FORALL` 索引的写入限制以及聚合规则。新增 30 条用例。Oracle Free 23.26.1 的原文、格式化和 IR 回写结果一致，覆盖静态批量返回、标量和记录目标、集合行数和聚合结果。 [Oracle RETURNING INTO](https://docs.oracle.com/en/database/oracle/oracle-database/19/lnpls/RETURNING-INTO-clause.html) · [Oracle UPDATE](https://docs.oracle.com/en/database/oracle/oracle-database/21/sqlrf/UPDATE.html)

- 2026-12-05 · SQL Server 可分析直接写在 `EXEC` 和 `sp_executesql` 内的本地 SQL 字面量。内层批次独立绑定参数和变量，输出已知结果集的列名、类型、可空性及列数，支持多条顺序查询。编辑器把未声明变量和明确的 `WITH RESULT SETS` 数量冲突标到源码。SQL Server 2022 的原生描述接口与本地结果对照通过 7 组，包含 UTF-16 长度、无名列、空结果及局部标量。不可静态确定的运行时调用、循环和异常路径仍待补。 [Microsoft 首个结果集描述](https://learn.microsoft.com/en-us/sql/relational-databases/system-stored-procedures/sp-describe-first-result-set-transact-sql)

- 2026-12-05 · SQL Server 的 `sp_executesql` 按位置识别命令和签名，再按位置或名称绑定动态批次的值。支持常量默认值、`OUTPUT`、`READONLY` 表值参数及其空表默认行为。IR 保留实际参数的绑定与源码范围，编辑器可按已知签名补全参数名并显示类型及方向。SQL Server 2022 验证了具名参数乱序、默认值与引号、输出变量回填、系统过程别名和空表结果的原文、格式化及 IR 回写。动态结果列推导仍待补。 [Microsoft sp_executesql](https://learn.microsoft.com/en-us/sql/relational-databases/system-stored-procedures/sp-executesql-transact-sql)

- 2026-12-05 · MySQL 的 `UNION`、`INTERSECT` 和 `EXCEPT` 保留结果级 `INTO` 与尾部行锁的顺序。锁定目标在最后一个查询分支内绑定和补全，IR 区分分支内部锁与复合查询尾部锁，支持变量、`OUTFILE`、`DUMPFILE` 及 `TABLE`、`VALUES` 分支。MySQL 8.0.36 与 8.4.11 对照执行了原文、格式化及 IR 回写的 10 组语句，变量值、导出字节和 InnoDB 锁记录一致。 [MySQL SELECT INTO](https://dev.mysql.com/doc/refman/8.4/en/select-into.html) · [括号查询表达式](https://dev.mysql.com/doc/refman/8.4/en/parenthesized-query-expressions.html)

- 2026-12-05 · MySQL 复合触发器接入存储程序语法树和 IR，支持局部变量、标签、分支、处理器和嵌入 DML。按事件和时机校验和补全 `OLD`、`NEW` 字段，保留触发顺序、定义者以及 8.0.29 起的 `IF NOT EXISTS`。MySQL 8.0.36 与 8.4.11 对照执行原文、格式化及 IR 回写，库存改写、异常处理和审计顺序一致。生成列读写已在后续实库回归中验收。 [MySQL CREATE TRIGGER](https://dev.mysql.com/doc/refman/8.4/en/create-trigger.html) · [MySQL 存储程序限制](https://dev.mysql.com/doc/refman/8.4/en/stored-program-restrictions.html)

- 2026-12-05 · Oracle 动态 `FORALL … EXECUTE IMMEDIATE` 复用原生动态 SQL 的调用模型，在 IR 标记由迭代索引驱动的数组入绑定。校验索引位置和直接引用，保留普通标量入绑定与参数顺序；`RETURNING BULK COLLECT INTO` 支持集合、记录的集合字段及由集合组成的记录。Oracle Free 23.26.1 对照了原文、格式化和 IR 回写，覆盖重复占位符、普通及批量绑定混用、返回集合和逐次行数。记录字段输入与静态批量返回仍待补。 [Oracle FORALL](https://docs.oracle.com/en/database/oracle/oracle-database/19/lnpls/FORALL-statement.html) · [Oracle EXECUTE IMMEDIATE](https://docs.oracle.com/en/database/oracle/oracle-database/19/lnpls/EXECUTE-IMMEDIATE-statement.html)

- 2026-12-05 · Oracle PL/SQL 接入 `SQL%BULK_ROWCOUNT(i)`、`SQL%BULK_EXCEPTIONS.COUNT`、`ERROR_INDEX`、`ERROR_CODE`、`SQLCODE` 和 `SQLERRM`。IR 保留状态读取及整数、字符串类型，局部变量和子程序可遮蔽标准包名。编辑器在未写完的赋值、条件和调用中保留 PL/SQL 上下文。Oracle Free 23.26.1 对照执行原文、格式化和 IR 回写，均返回两条重复键明细、逐迭代行数和相同异常码。 [Oracle 批量 SQL](https://docs.oracle.com/en/database/oracle/oracle-database/19/lnpls/bulk-sql-and-bulk-binding.html) · [Oracle SQLERRM](https://docs.oracle.com/en/database/oracle/oracle-database/19/lnpls/SQLERRM-function.html)

- 2026-12-05 · Oracle PL/SQL 静态 `FORALL` 支持数值范围、`INDICES OF … BETWEEN`、`VALUES OF` 和 `SAVE EXCEPTIONS`。隐式索引仅在对应语句内有效，可用于直接集合下标。集合下标里的 PL/SQL 局部名称与普通 SQL 列分开绑定，支持带限定名的外层边界、记录字段集合、`SIMPLE_INTEGER` 和 `%TYPE`。编辑器按位置补全，格式化按 AST 缩进 DML，IR 保留边界和异常模式。Oracle Free 23.26.1 对照执行了原文、格式化和回写，覆盖稀疏键、重复指针、数值舍入、`MERGE` 和批量异常后的行结果。动态批量绑定、`RETURNING BULK COLLECT` 和批量状态读取待补。 [Oracle FORALL](https://docs.oracle.com/en/database/oracle/oracle-database/19/lnpls/FORALL-statement.html)

- 2026-12-05 · Oracle 18c 起的关联数组限定表达式支持 `key => value`、整数下标数组的前置位置项和带限定名的局部类型。键和值均在声明作用域中绑定，编辑器在键后补全 `=>`。Oracle Free 23.26.1 对照验证原文、格式化和 IR 回写，保留求值顺序及重复键覆盖，空键错误可由原生异常处理器捕获。 [Oracle 19c 表达式](https://docs.oracle.com/en/database/oracle/oracle-database/19/lnpls/expression.html)

- 2026-12-05 · Oracle 21c 起的关联数组限定表达式支持范围、单次表达式、`REPEAT` 和连续迭代控制，可按迭代值、显式 `INDEX` 或 `SEQUENCE` 写入。迭代变量独立绑定，筛选、停止条件、索引和元素按所在位置补全。语义检查覆盖布尔谓词、数值范围、步长与键值类型。Oracle Free 23.26.1 对照执行了 14 个原文、格式化和 IR 回写用例。 [Oracle 21c 限定表达式](https://docs.oracle.com/en/database/oracle/oracle-database/21/lnpls/qualified-expression.html)

- 2026-12-05 · 关联数组构造支持 `VALUES OF`、`INDICES OF` 和 `PAIRS OF`。从来源集合推导键、值及记录字段，支持反向、连续迭代、迭代变量与字段补全，以及对临时构造结果直接取下标。Oracle Free 23.26.1 对照执行了 15 种写法，覆盖稀疏键、字符键、空集合、记录、即时下标和系统 VARRAY。 [Oracle 21c Iterator](https://docs.oracle.com/en/database/oracle/oracle-database/21/lnpls/iterator.html)

- 2026-12-05 · 关联数组构造接入静态 `SELECT` 和 `WITH` 迭代，包括按行、按序号及序号与记录配对。绑定查询输出名称与类型，支持显式记录按位置匹配，检查重复投影名、记录宽度、类型和连续查询的字段一致性，编辑器能补全 CTE 和星号展开得到的字段。Oracle Free 23.26.1 的 10 组原文、格式化及 IR 回写结果一致。 [Oracle 21c Iterator](https://docs.oracle.com/en/database/oracle/oracle-database/21/lnpls/iterator.html)

- 2026-12-05 · 关联数组构造支持 `EXECUTE IMMEDIATE … USING`，保留位置绑定和只读输入模式。首项动态查询须声明标量或记录类型，后续动态查询可沿用已知类型。常量 SQL 的占位符数量、结果列数与非查询语句走运行期提示，可确定的源码错误直接定位。Oracle Free 23.26.1 对照执行了 5 组原文、格式化与 IR 回写用例。动态 `INDICES OF` 在该版本存在服务端断言，编辑器会说明范围。 [Oracle 21c 动态迭代控制](https://docs.oracle.com/en/database/oracle/oracle-database/21/lnpls/iterator.html)

- 2026-12-05 · 关联数组构造接入显式游标、强弱 `REF CURSOR` 和游标 `%ROWTYPE`。验证默认、位置与命名实参，按声明作用域绑定记录，并补全游标、参数和字段。Oracle Free 23.26.1 对照执行 12 组原文、格式化和 IR 回写，覆盖同名游标的块限定、强游标键值迭代、弱游标的显式类型与普通 `FOR … IN VALUES OF` 循环。 [Oracle 21c 游标迭代](https://docs.oracle.com/en/database/oracle/oracle-database/21/lnpls/iterator.html)

- 2026-12-05 · Oracle PL/SQL 支持十种集合方法。语义分析区分读取结果和修改集合，保留字符索引与整数计数类型，检查索引、参数数量、只读变量和 SQL 内调用，支持跨块限定和 `%TYPE`。补全按集合类别和调用位置列出可用方法。Oracle Free 23.26.1 的原文、格式化及 IR 回写结果一致，覆盖稀疏键、范围删除、数组扩容、裁剪以及外层集合绑定。 [Oracle 集合方法](https://docs.oracle.com/en/database/oracle/oracle-database/26/lnpls/collection-methods.html)

- 2026-12-05 · PostgreSQL 支持持久化的 `ALTER SYSTEM SET`、`RESET` 和 `RESET ALL`。PolarDB PostgreSQL 15 起接入 `FOR CLUSTER`、`RELOAD`、`FORCE`，保留选项和参数的源码位置，检查事务或过程内的执行限制。PostgreSQL 18.7 与 PolarDB 17.12.1.0 分别验证了原文、格式化和 IR 回写后的设置、重载、会话覆盖和复原。多节点传播仍待实测。 [PostgreSQL ALTER SYSTEM](https://www.postgresql.org/docs/18/sql-altersystem.html) · [PolarDB 15 解析器](https://raw.githubusercontent.com/polardb/PolarDB-for-PostgreSQL/POLARDB_15_STABLE/src/backend/parser/gram.y#L10578-L10617)

- 2026-12-05 · PolarDB 17.12.1.0 对照执行了 `ATTACH PARTITION … NOCHECK_CONSTRAINT` 的原文、格式化与 IR 回写，验证挂载后的行、保存点回滚和事务级设置复原。服务端在开关关闭时拒绝跳过校验，普通挂载仍会拒绝超分区范围的旧行。 [PolarDB 17 分区挂载语法](https://github.com/polardb/PolarDB-for-PostgreSQL/blob/479fdbb0983a8a53bc6c63247d6dfd266c9794db/src/backend/parser/gram.y#L2320-L2347)

- 2026-12-05 · Db2 LUW 接入以表、联接、派生表或 `VALUES` 为来源的 `MERGE`。匹配与未匹配分支分别绑定可见字段，检查列数、重复赋值、`ON` 中的子查询与聚合以及 `SIGNAL` 的 SQLSTATE。分支顺序、`ELSE IGNORE` 和读写隔离设置可格式化、补全、导航、从 IR 回写，也可置于 `EXPLAIN FOR` 内。33 条新增用例通过本地回归，时态更新和实库执行待验证。 [IBM Db2 LUW MERGE](https://www.ibm.com/docs/en/db2/11.5.x?topic=statements-merge) · [IBM Db2 LUW SIGNAL](https://www.ibm.com/docs/en/db2/11.5.x?topic=statements-signal)

- 2026-12-04 · Trino 与 PrestoSQL 的 `ARRAY[ROW(…)]` 可将布尔、有符号整数和二进制字面量按字段展开为 PostgreSQL 的类型化数组。保留整个 `NULL` 记录、字段顺序、多数组补齐和序号。Trino 484、PrestoSQL 350 与 PostgreSQL 18.7 的对照结果一致，覆盖 32/64 位整数混用和空二进制值。动态字段、嵌套记录和字符字段仍有明确诊断。 [Trino UNNEST](https://trino.io/docs/current/sql/select.html#unnest) · [PrestoSQL 350 UNNEST](https://trinodb.github.io/docs.trino.io/350/sql/select.html#unnest)

- 2026-12-04 · Trino 与 PrestoSQL 的一维 `VARBINARY` 字面量数组可转换为 PostgreSQL `BYTEA[]`。保留原始字节、空串、`NULL` 补齐和序号，转换报告记录十六进制解码。Trino 484、PrestoSQL 350 与 PostgreSQL 18.7 对照执行了一维单数组、多数组和外连接。语法检查区分 Trino 377 起可用的 Unicode 空白与早期版本的 ASCII 分隔符，并校验 `VARBINARY` 不支持长度限制。PostgreSQL 的单数组 `UNNEST` 也支持已确认的布尔与 `BYTEA` 类型。 [Trino VARBINARY](https://trino.io/docs/current/language/types.html#varbinary) · [PrestoSQL 350 类型](https://trinodb.github.io/docs.trino.io/350/language/types.html#varbinary) · [PostgreSQL 二进制函数](https://www.postgresql.org/docs/18/functions-binarystring.html)

- 2026-12-04 · Firebird 字符集引导符可用于文本、十六进制字符串及连接时区设置。AST 与 IR 保留字符集和源码位置，补全提供常用引导符，诊断覆盖可确定的 ASCII 与 UTF8 编码错误。Firebird 3.0.13 和 5.0.4 的字节、文本及包含 NUL 的字符长度在原文、格式化和回写后三者一致。Firebird 5.0.4 另对照验证十六进制时区设置。跨方言转换需证明目标编码等价。 [Firebird 字符串与字符集引导符](https://firebirdsql.org/file/documentation/chunk/en/refdocs/fblangref50/fblangref50-commons.html)

- 2026-12-04 · Firebird 的 `X'…'` 字面量保留固定长度与 OCTETS 字符集，并和 `0x…` 整数区分。Firebird 5 的普通字符串与十六进制字符串可以跨空白或注释拼接，格式化保留注释，诊断可映射到其中一段。Firebird 5.0.4 对照验证原文、格式化与 IR 回写，生成的单段字面量在 Firebird 3.0.13 上得到相同字节和文本。 [Firebird 5 字符串更新](https://firebirdsql.org/file/documentation/release_notes/html/en/5_0/rlsnotes50.html)

- 2026-12-04 · Firebird 日期与时间字面量按 Firebird 3 和 4+ 各自的分隔符、精度、短年份及显式时区规则解析。带时区的值保留原类型，偏移错误定位到书写位置。跨版本转换对可能改变时钟值的拼法给出诊断。Firebird 3.0.13 和 5.0.4 分别对照了 331 种写法，其中 329 项可在编译期确定并与实库一致，另外 2 项由服务端按省略的年份解析。两版各自的原文、格式化及 IR 回写结果一致。 [Firebird 3 日期字面量规则](https://github.com/FirebirdSQL/firebird/blob/v3.0.13/src/common/cvt.cpp) · [Firebird 5 日期与时间字面量](https://firebirdsql.org/file/documentation/html/en/refdocs/fblangref50/firebird-50-language-reference.html#fblangref50-datatypes-datetime)

- 2026-12-04 · Firebird 4 起支持 `AT TIME ZONE`、`AT LOCAL`、时区字段提取和连接级 `SET TIME ZONE`。语义分析区分 TIME 与 TIMESTAMP，保留带时区的结果类型，校验可静态确定的偏移。Firebird 5.0.4 上，原文、格式化与 IR 回写一致，覆盖命名时区、夏令时、保存点回滚、匿名块和重置。Firebird 3.0.13 验证了普通 EXTRACT 字段与新版时区语法的边界。命名时区由服务端时区库确定。 [Firebird 时间类型与会话时区](https://firebirdsql.org/file/documentation/html/en/refdocs/fblangref50/firebird-50-language-reference.html#fblangref50-datatypes-datetime)

- 2026-12-04 · MySQL `@变量 := 表达式` 在独立表达式与嵌入查询中生成带来源位置的节点。保留赋值优先级、链式赋值和会话作用域，脚本补全包含可能写入的变量，校验不可用作表达式目标的位置及持久化定义。MySQL 8.0.36 和 8.4.11 的原文、格式化及 IR 回写结果一致，包含普通 EXPLAIN 无写入与事务回滚后变量仍存在的对照。跨方言转换和本地优化在依赖原生求值顺序的位置给出诊断。 [MySQL 用户变量](https://dev.mysql.com/doc/refman/8.4/en/user-variables.html) · [MySQL 赋值运算符](https://dev.mysql.com/doc/refman/8.4/en/assignment-operators.html)

- 2026-12-04 · Oracle 集合下标在过程表达式和嵌入 SQL 中绑定到已声明的集合变量。读写支持稀疏索引、VARRAY、外层块限定名及 `%TYPE` 的类型继承。校验下标数量、类型和只读集合，保持同方言 IR 回写。Oracle 23.26.1 上，原文、格式化和回写结果均为 `dog:3`、`fox:8`、`owl:9`、`red!`。 [Oracle 集合与记录](https://docs.oracle.com/en/database/oracle/oracle-database/21/lnpls/plsql-collections-and-records.html)

- 2026-12-04 · Oracle 局部集合类型支持 `VARRAY`、嵌套表、`INDEX BY` 及索引和元素的 `%TYPE` 引用。集合声明、构造器和迭代变量按词法作用域绑定，校验声明容量、索引类型与集合类型身份。Oracle 23.26.1 中，采用空关联数组、定点 VARRAY 和记录嵌套表的脚本经原文、格式化与 IR 回写执行后均返回 88。带键的构造表达式待补。 [Oracle 局部集合类型](https://docs.oracle.com/en/database/oracle/oracle-database/21/lnpls/collection-variable.html)

- 2026-12-04 · Oracle 21c 接入 `VALUES OF`、`INDICES OF`、`PAIRS OF`、反向与成链迭代。为常用 `SYS.ODCI…LIST` 集合推导键和值的类型，校验配对、可变性及作用域，在编辑器提供对应候选。Oracle 23.26.1 上，原文、格式化和 IR 回写均验证了空集合、整数索引、字符串值与相邻控制的执行顺序。局部集合类型以及游标、查询作为集合源待补。 [Oracle 21c 集合迭代](https://docs.oracle.com/en/database/oracle/oracle-database/21/lnpls/iterator.html)

- 2026-12-04 · Oracle 21c 接入单值、`REPEAT`、显式迭代类型，以及与数值范围混用的有序迭代。检查步长和布尔谓词，区分已声明游标与普通表达式，并为迭代值、`REPEAT` 和谓词建立源码导航节点。Oracle 23.26.1 上，原文、格式化与 IR 回写均返回 `147123:redblue`。向 Oracle 19c 转换会在扩展语法处报错。 [Oracle 21c 迭代语法](https://docs.oracle.com/en/database/oracle/oracle-database/21/lnpls/iterator.html)

- 2026-12-04 · MySQL `SELECT … INTO` 支持同一句中的局部变量和用户变量，保留出参的顺序与作用域，检查已知结果列数，并为后续语句提供候选。MySQL 8.0.36 与 8.4.11 验证了 `SELECT`、`TABLE`、`VALUES` 的赋值，8.4.11 对照了锁定读、集合运算、空结果保留变量值、回滚与遮蔽变量。含行锁的集合查询在 `INTO` 紧接于行锁之前时仍有生成限制，会定位到该子句。 [MySQL SELECT INTO](https://dev.mysql.com/doc/refman/8.4/en/select-into.html) · [MySQL TABLE](https://dev.mysql.com/doc/refman/8.0/en/table.html)

- 2026-12-04 · PolarDB PostgreSQL 使用独立 profile 继承核心 PostgreSQL 语法，并保留选中的 PostgreSQL 主版本。与普通 PostgreSQL 共享的 1,135 条用例在该 profile 下全部通过。`ATTACH PARTITION … NOCHECK_CONSTRAINT` 经格式化和 IR 回写后保留校验策略。脚本语义分析跟踪显式的 `SET`、`SET LOCAL`、事务、保存点与 `RESET`，关闭跳过校验时在原选项处报错。转换到普通 PostgreSQL 会在专用选项或设置处给出诊断。 [PolarDB 17 解析器源码](https://github.com/polardb/PolarDB-for-PostgreSQL/blob/479fdbb0983a8a53bc6c63247d6dfd266c9794db/src/backend/parser/gram.y#L2320-L2347) · [PolarDB 17 参数定义](https://github.com/polardb/PolarDB-for-PostgreSQL/blob/479fdbb0983a8a53bc6c63247d6dfd266c9794db/src/backend/utils/misc/guc_tables.c#L1665-L1674)
- 2026-12-04 · Firebird 4 起支持 `SET DECFLOAT` 舍入和陷阱选项、`ALTER SESSION RESET`，可在脚本和 PSQL 中解析、补全及回写。Firebird 5.0.4 上，原文、格式化与 IR 回写均重现保存点回滚后的设置、空陷阱下的无穷大、连接重置和匿名块的会话副作用。Firebird 3 与 4 的高位定点乘除及 `SUM` 存在结果宽度差异，转换在原表达式位置提示。 [Firebird 4 会话管理](https://firebirdsql.org/file/documentation/release_notes/html/en/4_0/rlsnotes40.html#rnfb40-mgmt) · [Firebird 5 DECFLOAT](https://firebirdsql.org/file/documentation/html/en/refdocs/fblangref50/firebird-50-language-reference.html#fblangref50-management-setdecfloat)
- 2026-12-04 · Firebird 接入 `INT128`、`DECFLOAT`、定点数存储宽度、有符号十六进制字面量及时区类型。`FLOAT(p)` 根据服务端版本解析精度单位，生成 SQL 时保留原存储宽度。Firebird 5.0.4 对照验证了数值、聚合及时间类型的原文、格式化和 IR 回写。Firebird 3.0.13 与 5.0.4 对照验证了 `FLOAT(p)` 和常用十六进制值。带时区字面量的值校验与时区会话选项待补。 [Firebird 4 类型文档](https://firebirdsql.org/file/documentation/chunk/en/refdocs/fblangref40/fblangref40-datatypes-floattypes.html) · [Firebird 5 语言参考](https://firebirdsql.org/file/documentation/html/en/refdocs/fblangref50/firebird-50-language-reference.html)
- 2026-12-04 · Trino 484、PrestoSQL 350 和 PostgreSQL 18.7 对照验证一维布尔、16/32/64 位有符号整数 `UNNEST` 转换。多数组按位置补 `NULL`，并保留从 1 开始的序号及关联行源。转换报告记录行源改写。当前需要显式输出列名及可证明维度的数组构造或类型化空值，复合元素和数组字段暂保留原位置诊断。 [Trino UNNEST](https://trino.io/docs/current/sql/select.html#unnest) · [PrestoSQL 350 UNNEST](https://trinodb.github.io/docs.trino.io/350/sql/select.html#unnest) · [PostgreSQL 表函数](https://www.postgresql.org/docs/18/queries-table-expressions.html#QUERIES-TABLEFUNCTIONS)
- 2026-12-04 · SQL Server 2012 及更高版本的 `WITH RESULT SETS` 支持多结果集、列名、类型、可空性、排序规则，以及 `AS OBJECT`、`AS TYPE`、`AS FOR XML`。SQL Server 2022 16.0.4325.4 只读验收确认了多结果集列形状、对象引用和 XML，原文、格式化与 IR 回写的结果一致。表类型引用通过 ScriptDOM 语法验证，同一版本也验证了数据类型转换和返回列名。 [Microsoft EXECUTE](https://learn.microsoft.com/en-us/sql/t-sql/language-elements/execute-transact-sql?view=sql-server-ver16)
- 2026-12-04 · MySQL、MariaDB 和 TiDB 接入 `DO` 表达式执行；MySQL、MariaDB 本地校验存储函数直接返回结果集及部分禁用语句。MySQL 8.4.11 在独立实例执行了原文、格式化和 IR 生成的脚本，验证了普通 `DO`、存储函数与触发器各自的副作用。嵌入表达式的用户变量赋值待补。 [MySQL DO](https://dev.mysql.com/doc/refman/8.4/en/do.html) · [存储程序限制](https://dev.mysql.com/doc/refman/8.4/en/stored-program-restrictions.html)
- 2026-12-04 · PostgreSQL 的 `plpgsql.variable_conflict` 设置参与后续过程的名称绑定。PostgreSQL 18.7 验证了 `SET`、`SET LOCAL`、提交、回滚、保存点和 `RESET`；过程级指令仍优先。同一个 `.sqltest` 块可检查整段脚本的上下文。 [PostgreSQL SET](https://www.postgresql.org/docs/18/sql-set.html) · [变量绑定](https://www.postgresql.org/docs/18/plpgsql-implementation.html)
- 2026-12-04 · PostgreSQL 接入 PL/pgSQL 的 `#variable_conflict`、`#print_strict_params` 和 `#option dump`。过程和匿名块保留指令的顺序与范围，按最终设置绑定同名变量与列。PostgreSQL 18.7 上，原文、格式化和 IR 回写均验证了同名绑定及严格查询的参数详情。 [PostgreSQL 变量绑定](https://www.postgresql.org/docs/18/plpgsql-implementation.html) · [严格查询诊断](https://www.postgresql.org/docs/18/plpgsql-statements.html)
- 2026-12-04 · Oracle 数值 `FOR` 接入 21c 的步长、显式数值类型、可写索引、连续范围及 `WHILE` / `WHEN`。语义分析区分旧版范围中的索引读取规则与 21c 的作用域。Oracle 23.26.1 上，原文、格式化版本和 IR 回写版本均返回 1398。集合和单表达式迭代器待补。 [Oracle PL/SQL 循环文档](https://docs.oracle.com/en/database/oracle/oracle-database/21/lnpls/plsql-control-statements.html)
- 2026-12-04 · Db2 LUW 的锁超时会话状态跨提交及回滚保留，支持读取寄存器及参数。原生 `EXPLAIN` 支持快照、重优化、查询编号和标签，内部 SQL 经过语义检查。计划表读取和服务端验证待补。 [IBM 锁超时文档](https://www.ibm.com/docs/en/db2/11.5.x?topic=statements-set-current-lock-timeout) · [IBM EXPLAIN 文档](https://www.ibm.com/docs/en/db2/11.5.x?topic=statements-explain)
- 2026-12-04 · Db2 LUW 增加 45 条独立回归用例。显式表锁支持 `SHARE`、`EXCLUSIVE`、目标表补全及校验、同方言生成。Db2 服务端执行待验证。 [IBM Db2 LUW 表锁文档](https://www.ibm.com/docs/en/db2/11.5.x?topic=statements-lock-table)
- 2026-12-04 · 达梦 DML 触发器接入行记录作用域、`UPDATE OF`、`REFERENCING`、`WHEN`、字段诊断和补全。加密触发器在独立 DM8 8.1.3.162 执行通过，分别验证了条件成立和跳过触发时的更新结果。 [达梦触发器手册](https://eco.dameng.com/document/dm/zh-cn/pm/trigger)
- 2026-12-04 · 达梦支持 `FOR CALCULATE`、过程结果集与 `DUAL.DUMMY` 的语义绑定。独立 DM8 8.1.3.162 执行了两种由 IR 生成的定义，计算函数返回 5，过程返回结果集中的值 12。 [达梦 DMSQL SQL 语句](https://eco.dameng.com/document/dm/zh-cn/pm/dm8_sql-sql-statement.html)
- 2026-12-04 · 达梦 DMSQL 为 `IN` 参数提供写入检查和补全，支持 `OUT IN`、`IF NOT EXISTS` 和 `WITH ENCRYPTION`。独立 DM8 8.1.3.162 成功执行了 Navidog 生成的加密函数，并返回预期结果。 [达梦 DMSQL 程序定义手册](https://eco.dameng.com/document/dm/zh-cn/pm/dm8_sql-definition-deletion.html)
- 2026-12-04 · OceanBase Oracle 增加表组添加与移除成员、成组删除列、序列 `ORDER` / `NOORDER` 与 `RESTART`。增加 43 条版本化语法或语义用例，以及编辑器候选、IR 生成和重新解析回归。企业租户仍待实测。 [OceanBase ALTER TABLEGROUP](https://en.oceanbase.com/docs/common-oceanbase-database-10000000001975107) · [OceanBase ALTER SEQUENCE](https://www.oceanbase.com/docs/common-oceanbase-database-cn-1000000002017445)
- 2026-12-04 · MySQL `ALTER TABLE … CHANGE/MODIFY COLUMN` 的长度和精度参数保持同行。回归覆盖已拆行的 `varchar(256)`、窄列宽下的 `decimal(18, 4)`、三个格式预设，以及 PostgreSQL、Oracle、SQL Server 的类型写法。
- 2026-12-04 · Firebird 5 增加过程作用域、动态 SQL、数组及分页转换。达梦区分两类自增列。Trino、PrestoSQL 和 OceanBase MySQL 模式通过本轮服务端计划验收。详见 [0.56.92 数据库预览版更新说明](release-0.56.92-database-preview.md)。

- 2026-12-05 · 新增 GBase 8a 和 8s 前端与 36 条回归。8a 分布字段及时间类型限制对照厂商文档。8s 已用 8.8 3633x21 对照表达式分片、轮转分片、带日志建库和非法键约束。 [GBase 8a 性能指南](https://www.gbase.cn/en/news/3570) [GBase 8s 建库选项](https://www.gbase.cn/en/news/3791)

- 2026-12-05 · IoTDB 树模型使用独立解析入口。IR 区分路径通配符和同形引用标识符，并保留测点编码、压缩、标签、读写对齐和时间字面量。精确路径可使用脚本内创建的测点和别名，未知测点保持为服务端查询未匹配。新增 50 条回归，与 IoTDB 2.0.11 对照。 [IoTDB 树模型 SQL 手册](https://iotdb.apache.org/UserGuide/latest/SQL-Manual/SQL-Manual_apache)

- 2026-12-05 · 新增 XuguDB 与 GBase 8c 方言前端及 47 条回归。XuguDB 保留两级分区策略和读分区标记，校验分区键、范围顺序和自动时间分区。GBase 8c 保留分布键、指定节点和存储配置。两者按官方手册验证本地语法，XuguDB 测试镜像的 JDBC 登录返回 E50027，GBase 8c 的集群执行仍待验证。 [XuguDB 分区表](https://help.xugudb.com/content/reference/object/table/partition) [GBase 8c SQL 参考](https://www.gbase.cn/docs/gbase-8c/04%20%E5%8F%82%E8%80%83%E6%89%8B%E5%86%8C/02%20SQL%E5%8F%82%E8%80%83/SQL%E8%AF%AD%E6%B3%95/)

- 2026-12-05 · GoldenDB 与 Manticore 增加 43 条回归。GoldenDB 的 Hash/Range 分片及全局索引用法对照 V6 厂商报告中的 SQL 示例，新增分片组和全局索引作用域的 IR 字段。Manticore 32.1.3 对照执行字段属性、MATCH、评分选项及 SHOW META，脚本上下文保留隐式文档 ID。 [GoldenDB V6 白皮书](https://www.zte.com.cn/content/dam/zte-site/res-www-zte-com-cn/goldendb/251212-%E5%86%85%E5%AE%B9%E6%9B%B4%E6%96%B0%E7%B4%A0%E6%9D%90/%E4%B8%AD%E5%85%B4%E9%80%9A%E8%AE%AFGoldenDB%E6%95%B0%E6%8D%AE%E5%BA%93V6%E6%8A%80%E6%9C%AF%E7%99%BD%E7%9A%AE%E4%B9%A6.pdf#page=111) [Manticore 查询手册](https://manual.manticoresearch.com/querying)

- 2026-12-05 · Inceptor 与 ArgoDB 新增 40 条回归，两种产品以独立配置注册并复用同族解析器。保留表格式、分桶与排序键、二级索引、外表路径及属性，并在脚本上下文中解析分区列的类型。实库执行待验证。 [Inceptor 行存表](https://www.transwarp.cn/doc/inceptor/9.5/developer-guide--advanced-features--row-store-table) [ArgoDB Rowkey](https://www.transwarp.cn/doc/argodb/6.0/developer-guide--advanced-features--rowkey-table) [ArgoDB 表格式](https://www.transwarp.cn/doc/argodb/6.1/appendix--table-stored-format)

- 2026-12-05 · Doltgres 1.4.0 实库对照了提交前后的值、跨版本连接、历史 DESCRIBE，以及当前版本 SHOW TABLES 和 SHOW CREATE TABLE。厂商文档另列有历史 SHOW 形式，1.4.0 基线实测拒绝，单独记录为版本覆盖缺口。IvorySQL 5.6 实库对照会话模式切换及回滚、DUAL、SYSDATE/SYSTIMESTAMP 和跨模式的限定类型名。NUMBER 在该版本采用 PostgreSQL 的精度上限。 [Doltgres 历史查询](https://www.doltgres.com/docs/reference/version-control/querying-history/) [IvorySQL 5.6 发行说明](https://docs.ivorysql.org/en/ivorysql-doc/v5.6/1)

- 2026-12-05 · 科蓝 SUNDB V5.0 按厂商手册覆盖克隆、哈希、范围和列表分片，校验分片键存在、主键及唯一约束包含分片键，以及重复命名和边界形状。神通 OSCAR 依据厂商入门指南覆盖 CREATE TABLESPACE 的数据文件、大小和自动扩展，按模式检查索引与其目标表的名称，识别 `version()`。两者共新增 47 条本地用例，实库对照待做。 [SUNDB V5.0 入门指南](https://www.sundb.com.cn/docs/01-SUNDB%E6%95%B0%E6%8D%AE%E5%BA%93%E7%AE%A1%E7%90%86%E7%B3%BB%E7%BB%9FV5.0-%E5%85%A5%E9%97%A8%E6%8C%87%E5%8D%97.pdf#page=107) [OSCAR 入门指南](https://mkp-res.hc-cdn.com/marketplace/public/app/attachment/20210810/72013327-3397-4781-abd3-7e6bf73b3a4a/2108100339196979.pdf#page=25)

- 2026-12-05 · Vastbase G100 按厂商资料实现行／列存储、列压缩、局部聚簇键、NUMBER、VARCHAR2、NVARCHAR2、CLOB 和字节长度。瀚高桌面连接沿用 PG 模式配置，MySQL 模式可通过 `navidog-sql --dialect highgo-mysql` 选择，`USE` 只切换 schema 并保留当前数据库。两者新增 50 条本地用例。Vastbase 镜像许可过期，HighGo V9 服务暂无可用测试实例，因此均待实库验收。 [Vastbase G100 SQL 参考](https://mkp-res.hc-cdn.com/marketplace/public/app/attachment/80E/2E3/E57/000000000080E2E3E57.20241016090900.46461646773718889648065420517317.pdf#page=28) [HighGo V9 MySQL 兼容语法](https://www.highgo.com/document/v9/zh-cn/compatibility/compMySql3.html)

- 2026-12-05 · Apache Flink SQL 独立前端增加 36 条用例。覆盖流表计算列、连接器元数据列、水位线、NOT ENFORCED 主键与分区布置，并按读写方向区分虚拟列。用原生 Flink 2.2.0 TableEnvironment 对照了 11 个场景，包括大小写敏感、毫秒水位线精度、非强制主键、计算列写入限制和重复连接器选项。 [Flink 2.2 流表语法](https://nightlies.apache.org/flink/flink-docs-release-2.2/docs/dev/table/sql/create/)

- 2026-12-05 · Cassandra 4.1.9 和 ScyllaDB 6.2.3 实库对照了复合分区键、静态列、UUID、Blob、美元字符串、TTL、条件写入和查询限行。在这些版本中 Cassandra 拒绝非正限行值，ScyllaDB 接受 `LIMIT 0` 和负值以及 `PER PARTITION LIMIT 0`。`BYPASS CACHE` 在 ScyllaDB 可用。两种模式新增 40 条本地用例。 [Cassandra CQL 查询与写入](https://cassandra.apache.org/doc/stable/cassandra/developing/cql/dml.html)

- 2026-12-05 · Kyuubi 增加显式会话引擎识别，覆盖 Spark SQL、Hive SQL、Flink SQL、Trino 和指定数据库类型的 JDBC 引擎。配置缺失或未知时，本地诊断报告引擎未知。Qt 回归验证配置隔离、查询分析选用 Flink 前端和统一 IR。实际集群的默认引擎及会话复用待验收。 [Kyuubi Hive JDBC URL](https://kyuubi.readthedocs.io/en/v1.8.3/client/jdbc/hive_jdbc.html)

- 2026-12-05 · PolarDB-X 补建库 AUTO / DRDS、按主键自动分区、全局和聚簇索引，IR 分开保留主表分区与索引分区。检查覆盖字段及索引分区键，同时保留 MySQL 的唯一键分区规则。新增 29 条 PolarDB-X 用例及 1 条 MySQL 隔离用例。用 PolarDB-X 5.4.19 官方解析器对照语法，语义规则参考产品文档，待 CN 集群执行对照。 [AUTO 建表](https://doc.polardbx.com/en/dev-guide/topics/create-table2.html) [创建索引](https://doc.polardbx.com/en/dev-guide/topics/create-index2.html) [索引诊断](https://doc.polardbx.com/en/dev-guide/topics/error-code.html#pxc-5316-err_global_secondary_index_index_and_sharding_columns_not_match)

- 2026-12-05 · Ignite 3 新增分布区 DDL，用类型化 IR 表示节点过滤、分区数、副本、quorum、自动伸缩与存储配置。保留 3.1.0 同时支持的赋值语法和新版参数列表，验证了分区数不可更新、复制与 quorum 约束、配置值大小写、重命名和默认分布区。新增 37 条本地回归，临时 Ignite 3.1.0 实例对照。实际存储配置和表依赖由集群目录校验。 [Ignite 3 分布区语法](https://ignite.apache.org/docs/ignite3/latest/sql-reference/distribution-zones)

- 2026-12-05 · Ignite 2 与 3 二级索引新增 29 条回归。Ignite 2 保留匿名索引、INLINE_SIZE、PARALLEL，Ignite 3.1 保留 SORTED / HASH 和排序索引的空值次序。校验重名索引键和缺失字段。用临时 2.17.0 和 3.1.0 实例对照了 35 条语句。空间索引的语法可识别，其执行依赖 Ignite 2 的地理索引模块。 [Ignite 2 索引语法](https://ignite.apache.org/docs/ignite2/latest/sql-reference/ddl#create-index) [Ignite 3 索引语法](https://ignite.apache.org/docs/ignite3/latest/sql-reference/ddl#create-index)

- 2026-12-05 · Spanner PostgreSQL 新增 TTL 创建、添加、修改和删除的类型化 IR。检查目标列类型、整日时长及脚本中已有策略。交错索引使用父表主键检查前缀宽度、类型、排序和空值约束，允许列名不同。新增 49 条回归。71 个建表 TTL 场景的接受与拒绝结果与官方 1.5.59 模拟器一致，另外对照执行了交错索引和 ALTER TTL。云端目录同步及 TTL 后台清理未验收。 [Spanner PostgreSQL DDL](https://docs.cloud.google.com/spanner/docs/reference/postgresql/data-definition-language) [TTL](https://docs.cloud.google.com/spanner/docs/ttl/working-with-ttl)

- 2026-12-05 · SingleStore 增加 34 条本地用例，覆盖行存和引用表、表级分片键、排序方向、列组、时序列与自动统计选项。按官方语法检查主键和唯一键是否覆盖分片键。桌面使用 libmysqlclient，实际服务端待验收。 [SingleStore 9.0 CREATE TABLE](https://docs.singlestore.com/db/v9.0/reference/sql-reference/data-definition-language-ddl/create-table/)

- 2026-12-05 · Hologres 增加 41 条本地用例。支持 V2.1 起的内联表属性，保留存储模式、分布键、聚簇键、事件时间列、位图、字典编码、TTL 和分层存储。校验双引号名称、主键包含关系、非法类型、修改位置和已有列。旧版 CALL 可按 PostgreSQL 过程调用解析，其表属性尚未专门绑定。运行限制受云服务和会话参数影响，实际实例待验收。 [Hologres CREATE TABLE](https://www.alibabacloud.com/help/en/hologres/developer-reference/create-tables) [ALTER TABLE](https://www.alibabacloud.com/help/en/hologres/developer-reference/alter-table)

- 2026-12-05 · MonetDB 增加 49 条用例。原生 11.55.1 对照了合并表、复制表、分区成员、WITH NULL VALUES、区间边界及原始字符串和 BLOB。按实库行为允许分区成员的列名不同，检查已知布局的列类型和顺序，保留 CTAS 的输出列绑定。已接入本地编译器，桌面驱动、跨语句成员关系和重叠分区检查待补。 [MonetDB 合并表](https://www.monetdb.org/documentation-Dec2025/user-guide/sql-manual/data-definition/merge-tables/) [SQL 词法](https://www.monetdb.org/documentation-Sep2022/user-guide/sql-manual/lexical-structure/)

- 2026-12-05 · YDB 增加 59 条本地用例，覆盖双引号、反引号、ANSI 词法、长字符串、内联字符串类型、基本类型参数声明及跨语句绑定。IR 保留行列存储、哈希键、TTL 多层策略、时长和单位。校验主键、分区列、TTL 列以及已有列。复合参数、SQL 写入差异、桌面驱动和实库对照待补。 [YQL 词法](https://ydb.tech/docs/en/yql/reference/syntax/lexer) [CREATE TABLE](https://ydb.tech/docs/en/yql/reference/syntax/create_table/?version=v26.2) [TTL](https://ydb.tech/docs/en/concepts/ttl)

- 2026-12-05 · YDB 追加 21 条用例，对照 26.2.1.16 验证十六进制与有符号后缀、声明顺序、重复声明的类型绑定、行存分区键、扩展时间类型及 `UPSERT`、`REPLACE INTO`。重复声明沿用第一次的类型。目录预载与脚本声明顺序独立。 [YQL 词法](https://ydb.tech/docs/en/yql/reference/syntax/lexer) [TTL](https://ydb.tech/docs/en/yql/reference/syntax/create_table/?version=v26.2)

- 2026-12-05 · CrateDB 新增 60 条用例，涵盖 `?` 与 `$n` 参数、带引号的标识符、数组与对象类型、分区及路由的列绑定、全文索引源字段、分片倍数和副本范围。通过 6.5.1 临时实例验证了原生接受及拒绝场景。IR 保留布局、对象路径、索引方式及表设置表达式和源码范围。 [CREATE TABLE](https://docs.cratedb.com/projects/crate-reference/en/6.5/sql/statements/create-table.html) [ALTER TABLE](https://docs.cratedb.com/projects/crate-reference/en/6.5/sql/statements/alter-table.html)

- 2026-12-05 · Apache Drill 新增 49 条用例，对照 Apache Drill 1.22.0 的 HTTP 与 JDBC SQLLine。编译器保留文件路径大小写，按插件及工作区管理 `USE`，按 CTAS 输出名称绑定分区列，并为元数据过滤提供列范围。独立验证了三种引号模式，查询内切换仍待对接。1.22.0 实例的 `SHOW FILES` 接受工作区，拒绝 `LIKE` 和 `WHERE`。 [词法](https://drill.apache.org/docs/lexical-structure/) [CTAS](https://drill.apache.org/docs/create-table-as-ctas/) [SHOW FILES](https://drill.apache.org/docs/show-files/)

- 2026-12-05 · Azure Synapse 专用 SQL 池新增 43 条用例，覆盖 T-SQL 标识符、分布和存储选项、CTAS 输出列和作用域、范围分区以及 `NOT ENFORCED` 键。目录保留键声明的语义，`NOT ENFORCED` 键不作唯一性保证。专用池实库验收待做。 [CREATE TABLE](https://learn.microsoft.com/en-us/sql/t-sql/statements/create-table-azure-sql-data-warehouse?view=azure-sqldw-latest) [CTAS](https://learn.microsoft.com/en-us/sql/t-sql/statements/create-table-as-select-azure-sql-data-warehouse?view=azure-sqldw-latest) [约束](https://learn.microsoft.com/en-us/azure/synapse-analytics/sql-data-warehouse/sql-data-warehouse-table-constraints)

- 2026-12-05 · Firebolt 增加 40 条用例。主索引和分区列绑定到建表或 CTAS 的输出，检查粒度范围、压缩依赖及索引变更。CLONE 与稀疏主索引保存在 IR。原生实例待验证。 [词法](https://docs.firebolt.io/reference-sql/lexical-structure.md) [CREATE TABLE](https://docs.firebolt.io/reference-sql/commands/data-definition/create-fact-dimension-table.md) [主索引](https://docs.firebolt.io/performance-and-observability/storage-and-indexing/primary-index.md)

- 2026-12-05 · Synapse 新增 15 条用例。数据库级分布开关跨 GO 生效，CTAS 保存 MAXDOP，表重命名更新脚本目录。Microsoft ScriptDom 170.191.0 核对了 20 条语法探针。专用池的执行级验收待做。 [兼容级别](https://learn.microsoft.com/en-us/sql/t-sql/statements/alter-database-scoped-configuration-transact-sql?view=azure-sqldw-latest) [RENAME OBJECT](https://learn.microsoft.com/en-us/sql/t-sql/statements/rename-transact-sql?view=azure-sqldw-latest) [ScriptDom](https://www.nuget.org/packages/Microsoft.SqlServer.TransactSql.ScriptDom/170.191.0)

- 2026-12-05 · Greenplum 新增 44 条，Cloudberry 新增 4 条。IR 保存表存储、分布和列压缩，CTAS 允许只覆盖前缀列名并保留其余输出。规则核对了产品文档和 Cloudberry 的 CTAS 实现。两个分布式集群的执行级验收待做。 [Greenplum 建表](https://github.com/greenplum-db/gpdb-archive/blob/main/gpdb-doc/markdown/ref_guide/sql_commands/CREATE_TABLE.html.md) [Cloudberry 建表](https://cloudberry.apache.org/docs/sql-stmts/create-table/) [Cloudberry CTAS 实现](https://github.com/apache/cloudberry/blob/main/src/backend/commands/createas.c)

- 2026-12-05 · 新增 Firebolt Core 的 43 条用例，并调整托管版用例。Core 开发镜像 `5.0.0-pre.0.20261204195308.339d4b6ef942` 上有 41 条用例通过执行结果对照。其余两条覆盖未加载目录的本地推导和参数词法。脚本目录把咨询性唯一键用于外键声明校验，同时保留其不强制执行的语义。托管版实库验收待做。 [Core](https://get-core.firebolt.io/) [建表](https://docs.firebolt.io/reference-sql/commands/data-definition/create-fact-dimension-table) [压缩](https://docs.firebolt.io/performance-and-observability/storage-and-indexing/table-and-column-compression)

- 2026-12-05 · Cassandra 新增 42 条，ScyllaDB 新增 18 条。词法支持键空间属性映射，IR 保留副本策略、配置与 Tablets。脚本跟踪 `USE`，删除键空间会隐藏目录快照里的旧表，重建后可继续声明新表。对照 Cassandra 4.1.9 和 ScyllaDB 6.2.3 验证常用场景。ScyllaDB 2026.4 的默认副本配置按官方文档加本地回归。 [Cassandra CQL DDL](https://cassandra.apache.org/doc/4.1/cassandra/cql/ddl.html) [ScyllaDB CQL DDL](https://docs.scylladb.com/manual/stable/cql/ddl.html)

- 2026-12-05 · Cassandra 新增 39 条，ScyllaDB 新增 18 条。集合索引保留 `KEYS`、`VALUES`、`ENTRIES`、`FULL`。ScyllaDB 本地二级索引匹配完整分区键和顺序。Cassandra SAI 检查版本和文本选项的目标类型。原生对照 Cassandra 4.1.9、5.0.9 和 ScyllaDB 6.2.3。 [Cassandra 二级索引](https://cassandra.apache.org/doc/latest/cassandra/developing/cql/indexes.html) [ScyllaDB 本地二级索引](https://docs.scylladb.com/manual/stable/features/local-secondary-indexes.html)

- 2026-12-05 · Apache Druid 新增 46 条。支持数据源摄取、时间分区、按名称绑定的聚簇列、`REPLACE OVERWRITE` 和 `EXPLAIN PLAN FOR`，保留源码范围和脚本目录。对照 Druid 39.0.0 的 SQL 解析器及独立区间验证入口。全服务端任务、区间对齐和扩展行源待补。 [SQL 摄取语法](https://druid.apache.org/docs/latest/multi-stage-query/reference/) [Druid 39](https://druid.apache.org/downloads/)

- 2026-12-05 · Apache Druid 再增 26 条，验证 VALUES 行源和 UTC 分区区间。毫秒精度的开闭条件归一化为半开区间，重叠或相邻区间先合并再核对时间桶边界。对照 Druid 39.0.0 的解析器和区间校验，包括中缀 NOT BETWEEN 按 BETWEEN 处理的行为。MSQ 任务运行和非 UTC 查询上下文待验收。 [DruidSqlParserUtils 39.0.0](https://github.com/apache/druid/blob/39.0.0/sql/src/main/java/org/apache/druid/sql/calcite/parser/DruidSqlParserUtils.java)

- 2026-12-05 · 新增 Apache Pinot 前端和 45 条用例。SET 仅作用于编辑脚本中的下一条可执行语句，并优先于旧式 OPTION。编译检查会标出单阶段模式下的 JOIN、窗口、集合运算、CTE 和子查询。核对了 1.6.0 的官方解析器、单阶段编译及 Broker 验证源码。未提供服务器默认引擎信息时，静态校验不判定多阶段语法不合法。 [SQL 参考](https://docs.pinot.apache.org/build-with-pinot/querying-and-sql/sql-syntax/sql-reference) [Pinot 1.6.0](https://pinot.apache.org/download/)

- 2026-12-05 · Apache Pinot 再增 57 条。1.6 的表管理语法支持离线和实时表、DIMENSION ARRAY、METRIC、DATETIME、主键声明以及表属性。脚本目录区分逻辑表和物理版本，带 TYPE 的删除只影响指定版本。对照 1.6.0 官方 DDL 编译器校验角色、默认值、时间格式和属性，物理表生命周期仍待运行集群直接验收。 [Pinot 1.6.0 发布说明](https://pinot.apache.org/download/)

- 2026-12-05 · 新增 CUBRID 前端和 57 条用例。复用共享查询结构，保留 CUBRID 的 DISTINCTROW 与 UNIQUE 语义、LIMIT 两种偏移形式、WITH ROLLUP、FOR UPDATE、索引选择以及 SERIAL 的 38 位数值类型。首次实现对照了 11.4.7 正式源码。下一轮服务端实测随后修正了部分标识符和 SERIAL 边界。 [CUBRID 11.4.7 语法源码](https://github.com/CUBRID/cubrid/blob/v11.4.7/src/parser/csql_grammar.y) [SERIAL 手册](https://github.com/CUBRID/cubrid-manual/blob/develop/en/sql/schema/serial_stmt.rst)

- 2026-12-05 · CUBRID 表达式分页、UPDATE 和 DELETE 行数限制、ORDER BY FOR 和索引提示新增 59 条用例。11.4.7 原生服务端对照覆盖语句级分页与 KEYLIMIT，区分可忽略的未知索引与非法提示组合。SERIAL 按 38 位十进制值做范围和缓存校验，支持默认计数、引号成员及跨所有者移动。CSQL 单机批处理无法为占位符传参，相关场景只通过本地测试。 [查询语法](https://github.com/CUBRID/cubrid-manual/blob/develop/en/sql/query/select.rst) [SERIAL 运行时实现](https://github.com/CUBRID/cubrid/blob/v11.4.7/src/query/execute_statement.c)

- 2026-12-05 · SAP SQL Anywhere 17 新增独立前端与 69 条用例。按会话选项切换引号和 LIMIT 关键字的解释，保留分页原式并将 START AT 降级为零基偏移。连接变量和数据库变量进入独立的脚本作用域，游标并发模式保留在 IR 中。本批依据 17.0 SP01 官方参考验证本地用例，尚未接入服务端。 [分页规则](https://help.sap.com/docs/SAP_SQL_Anywhere/e38b2f6217f24bdb90a3ff8ae57b1dd5/81866acf6ce2101481bee48a07967c87.html) [变量定义](https://help.sap.com/docs/SAP_SQL_Anywhere/93079d4ba8e44920ae63ffb4def91f5b/816d2ee66ce2101495f2da956754df03.html)

- 2026-12-05 · SQL Anywhere 新增 45 条临时表和列定义用例。区分共享的全局定义、连接级本地定义和井号临时表，保存提交时的行策略。脚本上下文在删除同名临时表后恢复持久表可见性，并解析 LIKE 来源与 COMPUTE 列表达式。

- 2026-12-05 · ksqlDB 新增 57 条用例。识别 Kafka 消息键和值的列角色，把多个列上的 PRIMARY KEY 合为复合主键。流式查询保存窗口种类、大小、步长、保留期和迟到宽限期，支持已定义流表和元数据列的类型绑定。0.29.0 官方词法和语法用于对照，暂未将这一结果计为集群执行验收。 [官方语法](https://github.com/confluentinc/ksql/blob/v0.29.0/ksqldb-parser/src/main/antlr4/io/confluent/ksql/parser/SqlBase.g4) [流定义](https://docs.ksqldb.io/en/latest/developer-guide/ksqldb-reference/create-stream/)

- 2026-12-05 · AlloyDB 新增 53 条用例。沿用 PostgreSQL 词法，按产品配置识别三种向量距离运算符。对文本向量验证数值和维数，向参数绑定传递向量类型。ScaNN 在 IR 中保存距离类型、键维数、树参数与调优模式。17.x 和较新版本按各自用例校验。覆盖范围以官方文档与本地回归为准，服务端验收待做。 [Omni 17.7](https://docs.cloud.google.com/alloydb/omni/containers/17.7.0/docs/ai/store-index-query-vectors) [ScaNN 选项](https://docs.cloud.google.com/alloydb/docs/reference/ai/scann-index-reference)

- 2026-12-05 · IBM Netezza 新增 54 条用例。分布键按真实表列和 CTAS 输出列绑定，重命名后继续保护分布键。主键、唯一键和外键保留咨询性约束语义。GENERATE STATISTICS 和 GROOM 在 IR 中区分对象和操作参数，并检查事务限制。本批依据 IBM 文档进行本地验收。 [分布键](https://www.ibm.com/docs/en/netezza?topic=databases-distribution-keys) [CTAS](https://www.ibm.com/docs/en/netezza?topic=nscr-create-table-as) [GROOM](https://www.ibm.com/docs/en/netezza?topic=npsscr-groom-table-1)

- 2026-12-05 · VoltDB 新增 57 条用例。以官方 10.1.1 VoltCompiler 对照表、流、键和 TTL，在 Linux x86-64 环境生成目录。保留 VARBINARY 与 VARCHAR 字节长度、固定 DECIMAL 存储类型、分区内唯一性以及咨询性 CHECK。10.1 允许整数 TTL 列，较新版本按 TIMESTAMP 规则检查。主题子句按新版资料验收，本批尚未运行 VoltDB 集群。 [10.x 建表说明](https://docs.voltdb.com/v10docs/UsingVoltDB/ddlref_createtable.php) [官方编译器包](https://central.sonatype.com/artifact/org.voltdb/voltdb)

- 2026-12-05 · ksqlDB 又增加 46 条用例。连接窗口在 IR 中保留前后时长与宽限期，重分区键绑定输入列。新增流表的 ALTER 增列、流表连接限制、右表单列主键以及 INSERT VALUES 的消息头和元数据列检查。与 0.29.0 官方 ANTLR 语法及查询分析器源码对照。 [流与表连接](https://docs.ksqldb.io/en/latest/developer-guide/joins/join-streams-and-tables/) [查询分析器](https://github.com/confluentinc/ksql/blob/v0.29.0/ksqldb-engine/src/main/java/io/confluent/ksql/analyzer/Analyzer.java) [INSERT VALUES](https://docs.ksqldb.io/en/latest/developer-guide/ksqldb-reference/insert-values/)

- 2026-12-05 · IBM Netezza 又增加 39 条用例。基表支持 FOR SYSTEM_TIME AS OF、BEFORE、BETWEEN 和 FROM TO，IR 保留边界类型、表达式与保留期起点，时间占位符推导为 TIMESTAMP。脚本中的保留期变化即时生效，历史列可显式读取并且不会进入通配投影。 [语法和时间戳](https://cloud.ibm.com/docs/netezza?topic=netezza-runningqueries_tt) [时态对象](https://cloud.ibm.com/docs/netezza?topic=netezza-enablingdisabling_tt)

- 2026-12-05 · TimesTen Classic 和 Scaleout 新增 63 条本地用例。支持位置和命名参数，将分页参数推导为 32 位整数，保留 TT 原生类型、哈希页数、老化周期和分布方式。可检查主键与哈希索引、老化列的类型与非空约束、分布外键及 CTAS 输出宽度。依据 TimesTen 22.1 官方语法，服务端验收待做。 [查询](https://docs.oracle.com/en/database/other-databases/timesten/22.1/sql-reference/select.html) [建表](https://docs.oracle.com/en/database/other-databases/timesten/22.1/sql-reference/create-table.html) [数据类型](https://docs.oracle.com/en/database/other-databases/timesten/22.1/sql-reference/type-specifications.html)

- 2026-12-05 · 在隔离的 Kafka 实例上运行 ksqlDB 0.29.0 和 Confluent Platform 7.4.1 服务端。核对流与表的建连、消息时间写入、两种连接窗口、重分区和 ALTER，新增 5 条回归，涵盖以外键连接两张表时禁止 FULL OUTER JOIN。对照结果允许零长度的流连接窗口，拒绝空重分区键列表及为无键的 PARTITION BY NULL 指定有键格式。 [版本对应关系](https://docs.confluent.io/platform/8.0/ksqldb/operate-and-deploy/installation/legacy-documentation.html) [重分区和连接](https://docs.ksqldb.io/en/latest/developer-guide/joins/partition-data/)

- 2026-12-05 · GoogleSQL 增加 51 条词法和字面量用例。对照 Spanner 官方模拟器及 goccy BigQuery 模拟器，支持原始、多行及普通 BYTES、精确宽度的八进制和十六进制转义、Unicode 标量检查和带类型的日期时间文字分段。IR 使用十六进制保存字节值，保留完整源码范围。BigQuery 的普通字面量分段按云端文档实现，当前 goccy 模拟器对该项有限制。Spanner 允许日期等带类型文字分段，普通字符串和字节的相邻拼接按模拟器结果诊断。 [BigQuery 词法](https://docs.cloud.google.com/bigquery/docs/reference/standard-sql/lexical) [Spanner 词法](https://docs.cloud.google.com/spanner/docs/reference/standard-sql/lexical)

- 2026-12-05 · BigQuery 与 Spanner GoogleSQL 新增 64 条数组、结构体和类型语义用例。统一 IR 保留显式元素类型、结构体字段和构造式源码范围。支持空数组、单列子查询构造、具名或匿名字段，并检查多列子查询、直接嵌套数组及不兼容的字段类型。日期与时间的明显非法值在本地报告。数值字面量的精确舍入边界和时间戳时区解析待继续验证。与 Spanner 官方模拟器和 goccy BigQuery 模拟器对照。 [BigQuery 数据类型](https://docs.cloud.google.com/bigquery/docs/reference/standard-sql/data-types) [Spanner 类型转换](https://docs.cloud.google.com/spanner/docs/reference/standard-sql/conversion_rules)

- 2026-12-05 · Spanner GoogleSQL 新增 48 条建表与目录绑定用例。保留零列、单列和复合主键的结构、列顺序和 ASC／DESC。在目录提供相应信息时，检查交错表引用、主键前缀、顺序、类型、长度和可空性。可空主键保留原可空性。官方模拟器允许省略主键并生成隐藏标识列，本地分析暂将省略的键标识记录为未知。 [Spanner GoogleSQL DDL](https://docs.cloud.google.com/spanner/docs/reference/standard-sql/data-definition-language)

- 2026-12-05 · BigQuery 与 Spanner GoogleSQL 新增 30 条整数词法及边界用例。十六进制数字按 INT64 进入 IR，保留原始拼写；直接负号可构成最小值，普通减法、间隔括号和显式转换按各自语义校验。Spanner 的 STRING／BYTES 声明也支持十六进制长度。用两个模拟器验证了有效整数、溢出、非法后缀和截断字面量。 [BigQuery 词法](https://docs.cloud.google.com/bigquery/docs/reference/standard-sql/lexical#integer_literals) [Spanner 词法](https://docs.cloud.google.com/spanner/docs/reference/standard-sql/lexical#integer_literals)

- 2026-12-05 · Spanner GoogleSQL 新增 33 条行删除策略用例。共用 Spanner TTL IR，保留策略动作、列、整数天数和源码范围，覆盖 CREATE TABLE 与 ALTER TABLE 的 ADD／REPLACE／DROP，检查重复、缺失、目标列类型及同一脚本中的策略状态。官方模拟器接受负数和十六进制天数，本地保留有符号 INT64。模拟器对产生环绕的超界值也会接受，本地报告越界。跨表的删除传播约束仍需目录依赖数据。 [Spanner GoogleSQL DDL](https://docs.cloud.google.com/spanner/docs/reference/standard-sql/data-definition-language)

- 2026-12-05 · BigQuery 与 Spanner GoogleSQL 新增 48 条显式 UNNEST 用例。IR 保留数组表达式、元素别名、WITH OFFSET、关联作用域和源码范围。支持结构体字段、整行值、零起点偏移列、左连接补空与基于目录的参数类型检查。禁止 RIGHT／FULL JOIN 的左侧关联，包括藏在子查询中的关联。用两个模拟器对照了输入类型、行集形态、别名和关联边界。无法从语法和目录提前确定形状的数组暂保留待解析类型。 [BigQuery UNNEST](https://docs.cloud.google.com/bigquery/docs/reference/standard-sql/query-syntax#unnest_operator) [Spanner UNNEST](https://docs.cloud.google.com/spanner/docs/reference/standard-sql/query-syntax#unnest_operator)

- 2026-12-06 · BigQuery 与 Spanner GoogleSQL 新增 52 条隐式数组行源及 IN UNNEST 用例。隐式行源解析同一 FROM 作用域的已声明别名，保留数组路径、关联与偏移信息。IN UNNEST 按数组元素类型检查左操作数，覆盖空数组、带类型的 NULL、结构体比较和不允许的类型缩窄。两个模拟器对照了作用域、空值与类型规则，Qt 核心通过截至显式 UNNEST 检查点的构建与回归。跨子查询作用域的隐式数组路径及多层结构体字段路径仍待覆盖。 [BigQuery UNNEST](https://docs.cloud.google.com/bigquery/docs/reference/standard-sql/query-syntax#unnest_operator) [Spanner UNNEST](https://docs.cloud.google.com/spanner/docs/reference/standard-sql/query-syntax#unnest_operator)

- 2026-12-06 · BigQuery 与 Spanner GoogleSQL 新增 52 条值表投影用例。SELECT AS STRUCT 与 SELECT AS VALUE 在 AST 和 IR 中保留投影策略、字段绑定、行类型和源码范围。支持星号展开、整行别名、数组与标量子查询，检查单列约束及集合操作的类型兼容。两个模拟器对照了典型行结构和错误边界。另为 UNNEST 保留关系层的原始 JOIN ON 条件。 [BigQuery 值表](https://docs.cloud.google.com/bigquery/docs/reference/standard-sql/query-syntax#value_tables) [Spanner SELECT](https://docs.cloud.google.com/spanner/docs/reference/standard-sql/query-syntax)

- 2026-12-06 · Spark SQL、Hive 与 Databricks 新增 57 条 `LATERAL VIEW` 用例。IR 保留生成函数及实参、左侧作用域、默认列与重命名、OUTER 补空行为及源码位置。对照 Spark 3.5.5 和 Hive 4.0.1 验证数组、映射、结构体、别名和生成列类型。Databricks 依文档覆盖旧式调用，尚未连接 Databricks Runtime。 [Spark LATERAL VIEW](https://spark.apache.org/docs/3.5.6/sql-ref-syntax-qry-select-lateral-view.html) [Hive LATERAL VIEW](https://hive.apache.org/docs/latest/language/languagemanual-lateralview/) [Databricks LATERAL VIEW](https://docs.databricks.com/aws/en/sql/language-manual/sql-ref-syntax-qry-select-lateral-view)

- 2026-12-06 · Spark、Hive、Databricks 新增 51 条字面量用例。保留邻接后缀与前导数字标识符的词法区别，解析定宽整数、浮点数、指数与 DECIMAL 精度，诊断整数和显式数值越界。Spark 和 Databricks 支持十六进制字节及负数最小值，Hive 将负号保留为一元运算。对照 Spark 3.5.5、Hive 4.0.1 及 Databricks 文档。 [Spark 字面量](https://spark.apache.org/docs/3.5.6/sql-ref-literals.html) [Hive 类型](https://hive.apache.org/docs/latest/language/languagemanual-types/) [Databricks DECIMAL](https://docs.databricks.com/aws/en/sql/language-manual/data-types/decimal-type)

- 2026-12-06 · Spark 家族新增 58 条元组生成用例。对照 Spark 3.5.5 与 Hive 4.0.1 验证 `STACK` 的行数类型、输出宽度、同列类型和补空，以及 `JSON_TUPLE`、Hive `PARSE_URL_TUPLE` 的字符串输入与默认输出名。Spark 的列引用行数会报错，Hive 可以从部分派生表常量折叠，未证明时保留待定宽度。大行数只计算输出列宽。 [Spark 内置函数](https://spark.apache.org/docs/3.5.9/sql-ref-functions-builtin.html) [Hive UDTF](https://hive.apache.org/docs/latest/language/languagemanual-udf/) [Databricks STACK](https://docs.databricks.com/aws/en/sql/language-manual/functions/stack)

- 2026-12-06 · Spark、Databricks 新增 63 条 FROM 表值函数用例。覆盖生成函数的列别名、显式 LATERAL 及 JOIN ON、命名实参、Spark 3.4／3.5 与 Databricks 12.2／13.3／16.1 的版本差异，以及 `RANGE` 的参数和 BIGINT 输出。对照 Spark 3.5.5 和 Databricks 文档。生成函数直接作为 SELECT 投影、LATERAL 派生查询和 Databricks 云端验收待做。 [Spark 3.4 发行说明](https://spark.apache.org/releases/spark-release-3-4-0.html) [Spark 3.5 发行说明](https://spark.apache.org/releases/spark-release-3-5-0.html) [Databricks 表值函数](https://docs.databricks.com/aws/en/sql/language-manual/functions/explode_outer)

- 2026-12-06 · 新增 Amazon Athena 本地方言与 54 条用例。保留 CTAS 的数据选项与属性表达式，并将输出列绑定到后续语句。Hive 分区必须位于投影末尾，Iceberg 验证隐藏分区变换和存储位置。显式 S3 Tables 目录采用托管 Iceberg 规则。对照 Trino 484 执行共有的查询与 CTAS 语法，AWS 专属约束依官方文档验证。 [Athena CTAS](https://docs.aws.amazon.com/athena/latest/ug/create-table-as.html) [S3 Tables CTAS](https://docs.aws.amazon.com/athena/latest/ug/gdc-register-s3-table-bucket-cat.html) [ZSTD 压缩级别](https://docs.aws.amazon.com/athena/latest/ug/compression-support-zstd-levels.html)

- 2026-12-06 · Athena 新增 35 条 `UNLOAD` 用例，覆盖嵌套查询与目录绑定、S3 目标、五类文件格式、ZSTD 等级和引擎版本检查、分区列尾部顺序，以及预处理中的查询参数。AST 和 IR 保存来源查询、目标字符串、属性与源码范围。AWS 云端执行待验收。 [Athena UNLOAD](https://docs.aws.amazon.com/athena/latest/ug/unload.html) [ZSTD 压缩等级](https://docs.aws.amazon.com/athena/latest/ug/compression-support-zstd-levels.html)

- 2026-12-06 · Athena 新增 48 条直接建表用例。Lexer 区分 Hive DDL 与 Trino 查询里的引号和转义。外部表保留嵌套类型、分区列、分桶、SerDe、文件格式和 S3 位置。Iceberg 建表检查隐藏分区变换的列与参数，并处理显式 S3 Tables 目录。Hive 4.0.1 对照了共享外部表语法和目录类型，Iceberg 与 S3 专属规则按 AWS 文档验收。 [Athena 外部表](https://docs.aws.amazon.com/athena/latest/ug/create-table.html) [Athena Iceberg 建表](https://docs.aws.amazon.com/athena/latest/ug/querying-iceberg-creating-tables.html) [Athena 标识符规则](https://docs.aws.amazon.com/athena/latest/ug/reserved-words.html)

- 2026-12-06 · Athena 增加 `ALTER TABLE ADD/DROP PARTITION` 和 `MSCK REPAIR TABLE`。AST 和 IR 保留批量分区、修饰符、键值、S3 位置和源码范围。在脚本目录里识别 Hive 与 Iceberg、绑定分区列名并检查可判定的整型值错误。以 Hive 4.0.1 对照键顺序、重复键、字符串转整数和部分键删除，以 AWS 文档约束删除语法。新增 42 条用例，共 10,005 条。 [添加分区](https://docs.aws.amazon.com/athena/latest/ug/alter-table-add-partition.html) · [删除分区](https://docs.aws.amazon.com/athena/latest/ug/alter-table-drop-partition.html) · [修复分区目录](https://docs.aws.amazon.com/athena/latest/ug/msck-repair-table.html)

- 2026-12-06 · 新增 SAP ASE（`sap-ase` / `sybase-ase`）本地编译配置。保留 32 位无符号 TOP、ROWS 分页、查询隔离和表级锁方案，绑定命名列、缺失表和会话引号开关。分页按 16.0 SP02 PL05 判定，版本信息缺少补丁级别时保留语法候选。新增 51 条回归，共 10,056 条。 [命令参考](https://infocenter.sybase.com/help/topic/com.sybase.infocenter.dc36272.1600/doc/pdf/ase_ref_commands.pdf) · [分页语法](https://help.sap.com/docs/SAP_ASE/e0d4539d39c34f52ae9ef822c2060077/26d84b4ddae94fed89d4e7c88bc8d1e6.html) · [引号模式](https://help.sap.com/docs/SAP_ASE/b65d6a040c4a4709afd93068071b2a76/aa166a8ebc2b10148147ff2bc7ac9dce.html)

- 2026-12-06 · SAP ASE 的 `SELECT INTO` 将建表目标和查询来源分别保留在 AST 与 IR。检查列名、重复目标、嵌套位置和目录中的列，支持锁粒度、段名及 DML 日志选项。补 UNSIGNED SMALLINT/INTEGER/BIGINT、BIGDATETIME/BIGTIME 与 Unicode 类型；锁方案变更保留已有主键，后续语句可绑定新表类型。新增 41 条用例，共 10,097 条。 [SELECT INTO](https://help.sap.com/docs/SAP_ASE/e0d4539d39c34f52ae9ef822c2060077/ab3ec670bc2b10149782c181dd2fc3e5.html) · [原生类型](https://help.sap.com/docs/SAP_ASE/b65d6a040c4a4709afd93068071b2a76/aa351f76bc2b1014ab5ac21dae4e7dcd.html)

- 2026-12-06 · 新增 Yellowbrick 本地配置。按产品限制处理 ASCII 非引号标识符、128 字节截断、字节字符类型与 DECIMAL 精度。CTAS 随查询保留分布、排序和聚簇选项，并将绑定后的输出列写入脚本目录。主键、唯一键及外键在 IR 中标为咨询性约束。共享查询、字符串及 CTAS 列类型用 PostgreSQL 18 对照，专属 DDL 按 Yellowbrick 7.4.5 文档验证。新增 72 条用例，共 10,169 条。 [建表](https://docs.yellowbrick.com/7.4.5/ybd_sqlref/create_table.html) · [CTAS](https://docs.yellowbrick.com/7.4.5/ybd_sqlref/create_table_as.html) · [数据类型](https://docs.yellowbrick.com/7.4.5/ybd_sqlref/data_types_intro.html)

- 2026-12-06 · Yellowbrick 接入 HASH/RANGE 分区，建表及 CTAS 保存分区键、边界、步长和空值选项。脚本目录绑定分区键，检查类型、空值、边界和已知容量，并计入 NULL 与 OUTSIDE RANGE 分区。时间戳及依赖日历的可变步长保留在 IR 中，完整容量留给服务器确认。新增 53 条用例，共 10,222 条。 [分区规则](https://docs.yellowbrick.com/7.4.5/ybd_sqlref/partitioning_options.html)

- 2026-12-06 · Babelfish TDS 增加独立配置。`TOP PERCENT` 在 4.8、5.4 各自的发布线开始支持，百分比单位保留在 AST 和 IR 中。Babelfish 5.4 和 6.1 实测字面量超过 100 报错，动态表达式可以得到超过 100 的值。使用 Babelfish 4.4、5.4 与 6.1 验证了引号、分页、查询计划设置和限制。新增 46 条用例，共 10,268 条。 [上游版本说明](https://github.com/babelfish-for-postgresql/babelfish-for-postgresql/releases) · [执行计划语法](https://docs.aws.amazon.com/AmazonRDS/latest/AuroraUserGuide/working-with-babelfish-usage-notes-features.using.explain.html)

- 2026-12-06 · Babelfish 的引号与 ROWVERSION 设置按 GO 边界生效。`sp_babelfish_configure` 的位置或命名实参可更新脚本上下文，IR 保留配置范围与值区间。`TIMESTAMP`、`ROWVERSION` 和 `sys.rowversion` 降级为同一种 8 字节类型，检查列默认值、重复列及显式写入。估算计划模式不写入脚本目录。已用 Babelfish 4.4、5.4 和 6.1 验证相关行为。新增 28 条用例，共 10,296 条。 [兼容设置](https://babelfishpg.org/docs/usage/escape_hatches/) · [类型及限制](https://docs.aws.amazon.com/AmazonRDS/latest/AuroraUserGuide/babelfish-compatibility.tsql.limited-implementation.html)

- 2026-12-06 · SAP IQ 接入独立的 SQL Anywhere 家族配置，保留双引号和方括号词法、分页及 LIMIT 会话选项，绑定查询列和脚本目录。原生类型支持微秒时间、无符号整型、最长 32767 字节的有界字符及二进制类型、精度 126 的 DECIMAL。建表 IR 保留 dbspace、RLV 选项与 IQ UNIQUE 基数。基于 SAP IQ 16.2 参考验证 45 条新增用例，共 10,341 条。 [SAP IQ SQL 参考](https://help.sap.com/doc/a8a09d8584f210159116cca5d43a8400/16.2.0/en-US/SAP_IQ_SQL_Reference_en.pdf)

- 2026-12-06 · SAP IQ 新增原生索引。默认为 HG，可解析 CMP、DATE、DTTM、HNG、TEXT、TIME、WD，并按产品版本识别旧版 LF。索引 IR 保留 dbspace、通知频率、分隔符和词长。目录绑定检查目标对象、重复键、CMP 类型匹配、临时表存储类型和 WD/HG 特有限制。新增 38 条用例，共 10,379 条。 [SAP IQ CREATE INDEX](https://help.sap.com/docs/r/a898e08b84f21015969fa437e89860c8/16.2.0/en-US/a617ca4484f21015b2cdfdebbf4a5eee.html)

- 2026-12-06 · Aurora DSQL 接入独立配置，沿用 PostgreSQL 家族的标识符、字符串和表达式。异步索引 IR 保留源码位置及字符串 job_id 输出，检查索引键类型和表达式。FOR UPDATE、FOR KEY SHARE 记录提交时冲突。共享查询行为用 PostgreSQL 18 对照，专属语法依据 AWS SQL 参考。新增 52 条用例，共 10,431 条。 [CREATE INDEX ASYNC](https://docs.aws.amazon.com/aurora-dsql/latest/userguide/create-index-syntax-support.html) · [并发控制](https://docs.aws.amazon.com/aurora-dsql/latest/userguide/working-with-concurrency-control.html)

- 2026-12-06 · Aurora DSQL 建表和加列 IR 保存 STORAGE 模式及位置。在列声明中校验运行时专用数组和 inet，区分定长与可压缩类型，对未指定精度的存储列应用 NUMERIC(18,6)。表达式转换和函数结果保留查询运行时类型。新增 20 条用例，共 10,451 条。 [类型参考](https://docs.aws.amazon.com/aurora-dsql/latest/userguide/working-with-postgresql-compatibility-supported-data-types.html) · [列存储模式](https://docs.aws.amazon.com/aurora-dsql/latest/userguide/create-table-syntax-support.html)

- 2026-12-06 · Aurora DSQL 增加 CREATE/ALTER SEQUENCE 选项和建表标识列，IR 保留启始值、步长、边界、缓存、所属列和命名序列。语义检查 BIGINT 范围、CACHE、显式边界和已知目录中的所属列。新增 41 条用例，共 10,492 条。 [CREATE SEQUENCE](https://docs.aws.amazon.com/aurora-dsql/latest/userguide/create-sequence-syntax-support.html) · [ALTER SEQUENCE](https://docs.aws.amazon.com/aurora-dsql/latest/userguide/alter-sequence-syntax-support.html) · [标识列](https://docs.aws.amazon.com/aurora-dsql/latest/userguide/sequences-identity-columns-overview.html)

- 2026-12-06 · Aurora DSQL 增加约束 NOT VALID、异步 VALIDATE CONSTRAINT、约束重命名及外键时机。脚本目录绑定外键的本地列和已知目标列，提交校验任务时只记录待确认的状态。列 STORAGE 修改会验证已知定长类型。新增 48 条用例，共 10,540 条。 [ALTER TABLE](https://docs.aws.amazon.com/aurora-dsql/latest/userguide/alter-table-syntax-support.html) · [外键定义](https://docs.aws.amazon.com/aurora-dsql/latest/userguide/create-table-syntax-support.html#foreign-key-constraints)

- 2026-12-06 · Aurora DSQL 的事务 IR 保留开始时固定快照与 SET CONSTRAINTS 时机。脚本上下文检查同一事务内的 DDL 数量、DDL 与写语句混用及只读写入，识别写入 CTE 和 EXPLAIN ANALYZE。SET CONSTRAINTS 对目录已知的目标检查可延迟外键，未取得的元数据保留给服务器确认。新增 33 条用例，共 10,573 条。 [事务语法](https://docs.aws.amazon.com/aurora-dsql/latest/userguide/working-with-postgresql-compatibility-supported-sql-features.html#transaction-control-language-tcl) · [约束时机](https://docs.aws.amazon.com/aurora-dsql/latest/userguide/set-constraints-syntax-support.html) · [DDL 事务](https://docs.aws.amazon.com/aurora-dsql/latest/userguide/working-with-ddl.html)

- 2026-12-06 · Couchbase SQL++ Query Service 接入独立前端，配置名为 couchbase，支持 n1ql 和 couchbase-sql++ 别名。字符串按原生作用域识别转义，JSON 构造、MISSING、数组切片与单值投影写入 AST/IR，分页检查可静态确定的非法值。新增 78 条用例，共 10,651 条。已通过 Couchbase Community 7.6.2 核对，参数用例绑定实际数据后执行。 [字面量](https://docs.couchbase.com/server/7.6/n1ql/n1ql-language-reference/literals.html) · [投影](https://docs.couchbase.com/server/7.6/n1ql/n1ql-language-reference/selectclause.html) · [运算符](https://docs.couchbase.com/server/7.6/n1ql/n1ql-language-reference/operators.html)

- 2026-12-06 · Couchbase SQL++ 支持默认与系统命名空间、USE KEYS、表达式源及关联 UNNEST/FLATTEN，IR 记录文档字段路径绑定和左侧输入。在单文档源下，目录采样缺失的字段仍按 MISSING 语义处理，多源未限定访问报告歧义。新增 38 条实库对照用例，共 10,689 条。 [UNNEST](https://docs.couchbase.com/server/current/n1ql/n1ql-language-reference/unnest.html) · [标识符作用域](https://docs.couchbase.com/server/current/n1ql/n1ql-language-reference/identifiers.html)

- 2026-12-06 · Couchbase SQL++ 接入 LET、分组键别名、GROUP AS 和 LETTING。变量按查询阶段进入作用域，IR 保留定义、引用和源码区间。校验重复声明、分组前后变量可见性、分组后的文档路径以及聚合位置。子查询保留多字段 JSON 结果数组。新增 42 条实库对照用例，共 10,731 条。 [LET](https://docs.couchbase.com/server/7.6/n1ql/n1ql-language-reference/let.html) · [GROUP BY](https://docs.couchbase.com/server/7.6/n1ql/n1ql-language-reference/groupby.html)

- 2026-12-06 · Couchbase SQL++ 支持 INSERT 和 UPSERT 的 VALUES 与 SELECT 两种写入。校验确定的非字符串键、空键、重复键和无效选项。IR 保留 KEY、VALUE、OPTIONS 的源查询绑定，以及 RETURNING 的对象或单值投影。新增 40 条实库对照用例，共 10,771 条。桌面核心 CTest 也已通过此前的查询作用域版本。 [INSERT](https://docs.couchbase.com/server/7.6/n1ql/n1ql-language-reference/insert.html) · [UPSERT](https://docs.couchbase.com/server/7.6/n1ql/n1ql-language-reference/upsert.html)

- 2026-12-06 · Couchbase SQL++ 支持 UPDATE、DELETE、USE PRIMARY KEYS、文档路径 SET 与 UNSET、元数据 expiration、嵌套 IN／WITHIN 迭代、位置变量和 WHEN。IR 保留每条操作的目标、值、迭代范围和绑定，LIMIT/OFFSET 只读外层变量。新增 48 条实库对照用例，共 10,819 条。 [UPDATE](https://docs.couchbase.com/server/7.6/n1ql/n1ql-language-reference/update.html) · [DELETE](https://docs.couchbase.com/server/7.6/n1ql/n1ql-language-reference/delete.html)

- 2026-12-06 · Couchbase SQL++ 支持 CREATE／DROP SCOPE 与 COLLECTION，保留存在性保护位置和 WITH 参数。脚本目录按 bucket 和 scope 绑定，删除后重建作用域会隔离旧集合；需要查询上下文的短名使用连接提供的 bucket 和 scope。校验 maxTTL 静态表达式和区间。新增 42 条实库对照用例，共 10,861 条。正 maxTTL 与 -1 的实际设置需要企业版。 [CREATE SCOPE](https://docs.couchbase.com/server/7.6/n1ql/n1ql-language-reference/createscope.html) · [CREATE COLLECTION](https://docs.couchbase.com/server/7.6/n1ql/n1ql-language-reference/createcollection.html)

- 2026-12-06 · Couchbase SQL++ 支持 GSI 主索引和二级索引、WHERE、INCLUDE MISSING、WITH 选项、BUILD／DROP 与 USE INDEX。表达式绑定集合文档，并校验索引键和谓词的稳定性。脚本内索引按集合区分，集合重建后可重新使用同名索引。新增 42 条社区版 7.6.2 实库对照用例，共 10,903 条。企业版 HASH 分区做了本地 IR 验证。 [CREATE INDEX](https://docs.couchbase.com/server/7.6/n1ql/n1ql-language-reference/createindex.html) · [BUILD INDEX](https://docs.couchbase.com/server/7.6/n1ql/n1ql-language-reference/build-index.html) · [USE INDEX](https://docs.couchbase.com/server/7.6/n1ql/n1ql-language-reference/hints.html)

- 2026-12-06 · Vitess 接入 vitess、vtgate 配置名和手写递归下降前端。USE 路由影响后续表绑定，事务内限制切换 Tablet，绑定形状在语句范围内检查。新增 40 条用例，共 10,943 条。路由与语法对照 Vitess 24.0.6 上游组件。 [语法](https://github.com/vitessio/vitess/blob/v0.24.6/go/vt/sqlparser/sql.y) · [MySQL 兼容性](https://vitess.io/docs/24.0/reference/compatibility/mysql-compatibility/)

- 2026-12-06 · Vitess 接入 10 种 ALTER VSCHEMA 动作。AST 和 IR 保留 Vindex 参数类型、列顺序及跨键空间的序列引用。根据脚本已知状态检查重复定义、挂载依赖、主 Vindex 的唯一性和所有权，并依据完整的物理字段目录定位列名错误。新增 50 条用例，共 10,993 条。通过 24.0.6 的 ParseStrictDDL、ApplyVSchemaDDL 和 BuildVSchema 对照，使用内存拓扑。 [VSchema DDL](https://vitess.io/docs/24.0/user-guides/vschema-guide/vschema-ddl/) · [Vindex](https://vitess.io/docs/24.0/reference/features/vindexes/)

- 2026-12-06 · Vitess 接入拓扑、VSchema、迁移和 GTID 查询。SHOW 的 IR 保留结果形状及过滤条件，按 24.0 的行为区分被忽略的 WHERE 与迁移字段绑定。VEXPLAIN 保留五种模式、源语句及执行指令位置。新增 62 条用例，共 11,055 条。语法使用原生解析器对照，17 项 VEXPLAIN 规划决策通过 VTExplain 模拟器对照。ALL 模式的实库计划输出仍待验证。 [SHOW 扩展](https://vitess.io/docs/24.0/reference/features/show/) · [VEXPLAIN](https://vitess.io/docs/24.0/user-guides/sql/vexplain/)

- 2026-12-06 · Vitess 接入 SELECT NEXT VALUE 和 NEXT n VALUES，支持常量、标量参数、FOR／FROM 及缓存选项。根据原生行为检查有符号 64 位正增量、子查询位置和序列目标。脚本记录序列注册、删除和分片约束，IR 保留分配数量与结果类型。新增 44 条用例，共 11,099 条。语法通过原生解析器对照，主要语义通过 VTExplain 模拟器及内存拓扑验证。 [Vitess 序列](https://vitess.io/docs/24.0/user-guides/vschema-guide/sequences/)

- 2026-12-06 · Db2 for i 新增 SQL 命名和系统命名配置。系统名字规则区分普通与定界标识符，脚本目录按库维护 SQL 名、系统名及物理字段别名。替换按已知系统名定位对象。新增 65 条用例，共 11,164 条。已按 IBM i 7.5 文档核对，实机执行待验证。 [CREATE TABLE](https://www.ibm.com/docs/en/i/7.5.0?topic=statements-create-table) · [系统标识符](https://www.ibm.com/docs/en/i/7.5.0?topic=identifiers-system) · [命名约定](https://www.ibm.com/docs/en/i/7.5.0?topic=elements-naming-conventions)

- 2026-12-06 · Db2 for i 的 RRN 将参数绑定到可见行源，检查分组、去重、集合运算和行源来源，且返回可空 DECIMAL(15,0)。SET SCHEMA DEFAULT 恢复相应命名模式的默认行为。目录可接收有序库列表和当前库，遇到不完整的前序库时保留未确定状态。新增 44 条用例，共 11,208 条。 [RRN](https://www.ibm.com/docs/en/i/7.5.0?topic=functions-rrn) · [SET SCHEMA](https://www.ibm.com/docs/en/i/7.5.0?topic=statements-set-schema)

- 2026-12-06 · Db2 for i 增加表和视图文本、字段文本、字段标题及批量 LABEL。AST 和 IR 区分三种文本类型，保留字段和字符串区间，目录已知时将物理字段名绑定到 SQL 列。对可确定的超长标签、重复标签、丢失字段及已删除表给出诊断。新增 42 条用例，共 11,250 条。 [LABEL](https://www.ibm.com/docs/en/i/7.4.0?topic=statements-label) · [批量列标题](https://www.ibm.com/docs/en/i/7.4.0?topic=table-using-label-statement)

- 2026-12-06 · Db2 for z/OS 新增独立语法配置。按对象分开记录数据库和存储组命名，校验工作文件库、缓冲池、CCSID 转换对及卷集合，区分脚本已知与外部未知状态。新增 88 条用例，共 11,338 条。 [CREATE DATABASE](https://www.ibm.com/docs/en/db2-for-zos/13.0.0?topic=statements-create-database) · [ALTER DATABASE](https://www.ibm.com/docs/en/db2-for-zos/13.0.0?topic=statements-alter-database) · [CREATE STOGROUP](https://www.ibm.com/docs/en/db2-for-zos/13.0.0?topic=statements-create-stogroup) · [ALTER STOGROUP](https://www.ibm.com/docs/en/db2-for-zos/13.0.0?topic=statements-alter-stogroup)

- 2026-12-06 · Db2 for z/OS 增加 CREATE／ALTER／DROP TABLESPACE。词法区分紧贴数字的 G 单位。AST 和 IR 保留增长和范围布局、页号、分区覆盖项、Db2／用户管理分配、空间配额与工作文件用途。脚本目录按物理数据库绑定表空间，检查页大小与分区容量、缺失存储组和仍在使用的存储组。覆盖现代 UTS，早期 APPLCOMPAT 的非 UTS 和实机验收待补。新增 131 条用例，共 11,469 条。 [CREATE TABLESPACE](https://www.ibm.com/docs/en/db2-for-zos/13.0.0?topic=statements-create-tablespace) · [ALTER TABLESPACE](https://www.ibm.com/docs/en/db2-for-zos/13.0.0?topic=statements-alter-tablespace)

- 2026-12-06 · Db2 for z/OS 的表定义保留物理位置、CCSID、EDITPROC、VALIDPROC、AUDIT 与 DATA CAPTURE。脚本按物理库和表空间追踪已知表，识别单表 UTS 冲突及删除保护。删除物理库或表空间后，对显式绑定的已知表清除目录声明。未限定位置保留为待目录解析的目标。新增 66 条用例，共 11,535 条。 [CREATE TABLE](https://www.ibm.com/docs/en/db2-for-zos/13.0.0?topic=statements-create-table) · [ALTER TABLE](https://www.ibm.com/docs/en/db2-for-zos/13.0.0?topic=statements-alter-table) · [EDITPROC](https://www.ibm.com/docs/en/db2-for-zos/13.0.0?topic=routines-edit-procedures)

- 2026-12-06 · MariaDB 新增 Oracle 模式查询配置。MINUS 自 10.6 启用，集合运算同优先级，竖线拼接与加减同级并忽略个别 NULL。NUMBER 的缺省形式为 DOUBLE，有精度则为 DECIMAL，声明 DATE 映射到 DATETIME，CAST AS DATE 保留日期。按照单独启用 ORACLE 的模式建模，额外 STRICT 模式及运行时模式切换待补。新增 84 条用例，其中 83 条在 MariaDB 11.8.10 对照通过，另有一条本地旧版本门槛。全库 11,619 条。 [Oracle 模式](https://github.com/mariadb-corporation/mariadb-docs/blob/main/release-notes/community-server/about/compatibility-and-differences/sql_modeoracle.md) · [NUMBER](https://mariadb.com/docs/server/reference/data-types/numeric-data-types/number) · [运算符](https://mariadb.com/docs/server/reference/sql-structure/operators/operator-precedence)

- 2026-12-06 · MariaDB Oracle 模式加入 SQL/PL 函数、过程、匿名块、参数默认值、局部与表列锚定类型、分支、循环、游标和异常处理。按模式独立检查游标参数和记录字段、异常处理器重复及未声明条件。新增 69 条用例，其中 68 条与 MariaDB 11.8.10 的接受或拒绝结果一致，另一条验证 11.7 参数默认值门槛。C++ 用例验证了游标与结果列的 IR 绑定和错误位置。全库 11,688 条。 [MariaDB 例程相关变更](https://mariadb.com/docs/release-notes/community-server/changelogs/changelogs-mariadb-10-3-series/mariadb-1030-changelog) · [游标声明](https://mariadb.com/docs/server/reference/sql-statements/programmatic-compound-statements/programmatic-compound-statements-cursors/declare-cursor) · [声明异常条件](https://mariadb.com/docs/server/reference/sql-statements/programmatic-compound-statements/declare-condition)

- 2026-12-06 · Microsoft Fabric Warehouse 接入首批 86 条用例。复用 T-SQL 词法和基础解析，独立约束持久化列类型、两种临时表、聚簇、BIGINT IDENTITY、CTAS 源结果和 ALTER COLUMN 扩宽。IR 记录物理布局和 NOT ENFORCED，脚本目录不把仅声明键当作行唯一性的保证。默认按大小写敏感的工作区排序规则绑定，保留显式大小写配置。根据 Microsoft 文档本地验证，尚无云环境执行结果。全库 11,774 条。 [数据类型](https://learn.microsoft.com/en-us/fabric/data-warehouse/data-types) · [键约束](https://learn.microsoft.com/en-us/fabric/data-warehouse/table-constraints) · [聚簇](https://learn.microsoft.com/en-us/fabric/data-warehouse/data-clustering) · [列修改](https://learn.microsoft.com/en-us/sql/t-sql/statements/alter-table-transact-sql?view=fabric)

- 2026-12-06 · Fabric Warehouse 查询支持 FROM-first 和缺省星号、命名窗口、QUALIFY 的窗口别名和输入列冲突、GROUP BY ALL、ORDER BY ALL 与 OFFSET／FETCH、嵌套 CTE 和 FOR JSON 的位置限制。AST 和 IR 保留 FROM-first 与排序方向的源码位置。新增 51 条用例，全库 11,825 条。 [FROM-first](https://learn.microsoft.com/en-us/sql/t-sql/queries/from-select-transact-sql?view=fabric) · [QUALIFY](https://learn.microsoft.com/en-us/sql/t-sql/queries/select-qualify-clause-transact-sql?view=fabric) · [嵌套 CTE](https://learn.microsoft.com/en-us/sql/t-sql/queries/nested-common-table-expression?view=fabric)

- 2026-12-06 · 新增 EDB Postgres Advanced Server（`edb-postgres-advanced` / `epas`）本地前端。保留 Oracle 兼容类型的源码及 PostgreSQL 原生类型，检查集合操作优先级。脚本的 `SET`、`SET LOCAL`、`RESET`、保存点和回滚更新 `DATE` 列声明、文本拼接及 `GREATEST`／`LEAST` 的类型和空值信息。初始开关取文档默认值，可通过语言选项传入实际连接配置。新增 40 条用例，全库 11,865 条。 [兼容选项](https://www.enterprisedb.com/docs/epas/latest/database_administration/01_configuration_parameters/03_configuration_parameters_by_functionality/11_compatibility_options/) · [数据类型](https://www.enterprisedb.com/docs/epas/14/epas_compat_reference/02_the_sql_language/02_data_types/) · [SELECT](https://www.enterprisedb.com/docs/epas/latest/reference/oracle_compatibility_reference/epas_compat_sql/71_select/)

- 2026-12-06 · EDB 词法区分标识符内的 `#` 与独立 JSON 运算符，语法处理裸 `FINAL` 投影别名、指数 `**`／`^` 和 SQL 中误用的隐式游标属性。函数签名支持 `RETURN` 和 `RETURNS`，SQL 与 PL/pgSQL 过程模型保留参数绑定及兼容返回类型。EDB 专用 SPL 函数体另行验收。新增 32 条用例，全库 11,897 条。 [EPAS 与 PostgreSQL 的差异](https://www.enterprisedb.com/docs/epas/latest/planning/planning_prerequisites/epas_known_differences/) · [数学运算](https://www.enterprisedb.com/docs/epas/latest/reference/sql_reference/03_functions_and_operators/03_mathematical_functions_and_operators/)

- 2026-12-06 · EDB 同义词加入脚本目录，支持替换、所有者语法、删除、事务回滚和保存点，按搜索路径解析查询和 DML 中的表别名并诊断已知失效或循环引用。数据库链接解析 OCI／postgres_fdw、认证和所有者语法，保留远端引用和源码位置。AST 和 IR 导出隐藏连接凭据。新增 60 条用例，全库 11,957 条。 [同义词](https://www.enterprisedb.com/docs/epas/latest/fundamentals/sql_fundamentals/03_advanced_concepts/04_synonyms/) · [创建链接](https://www.enterprisedb.com/docs/epas/latest/reference/oracle_compatibility_reference/epas_compat_sql/21_create_public_database_link/) · [修改链接](https://www.enterprisedb.com/docs/epas/latest/reference/oracle_compatibility_reference/epas_compat_sql/05a_alter_public_database_link/)

- 2026-12-06 · EDB 层级查询支持 START WITH、CONNECT BY、ORDER SIBLINGS BY、LEVEL、PRIOR、CONNECT_BY_ROOT 和 SYS_CONNECT_BY_PATH。按 14.1 发布说明校验复合连接条件、可选 PRIOR 和父值投影。IR 保留条件、排序和父子列的绑定，嵌套查询各自管理层级作用域。新增 44 条用例，全库 12,001 条。 [层级查询](https://www.enterprisedb.com/docs/epas/latest/fundamentals/sql_fundamentals/03_advanced_concepts/05_hierarchical_queries/) · [14.1 发布说明](https://www.enterprisedb.com/docs/epas/14/epas_rel_notes/20_epas14_rel_notes/) · [根节点](https://www.enterprisedb.com/docs/epas/latest/fundamentals/sql_fundamentals/03_advanced_concepts/05_hierarchical_queries/06_retrieving_the_root_node_with_connect_by_root/)

- 2026-12-06 · MySQL NDB Cluster（`mysql-ndb` / `ndbcluster`）首批 60 条用例通过隔离的 8.4.11 原生服务器对照。AST 保留索引前缀和 COMMENT 原文，IR 记录生效的存储选项、整列索引及已弃用的非 KEY 分区。原生实例默认引擎为 InnoDB。`SET DEFAULT` 可写入外键定义，实际父键的更新和删除仍由服务器拒绝。全库 12,061 条。 [NDB 语法差异](https://dev.mysql.com/doc/refman/8.4/en/mysql-cluster-limitations-syntax.html) · [注释选项](https://dev.mysql.com/doc/refman/8.4/en/create-table-ndb-comment-options.html) · [索引差异](https://dev.mysql.com/doc/refman/8.4/en/mysql-cluster-limitations-unsupported.html)

- 2026-12-06 · MySQL NDB Cluster 新增 40 条脚本用例，全部通过 NDB 8.4.11 原生对照。脚本目录跟随 `ALTER TABLE … ENGINE`、`CREATE TABLE … LIKE` 和单表改名，绑定独立索引与 `ALTER TABLE`，在已知 NDB 表上诊断显式分区选择。列属性和前缀来自定义，缺少引擎信息时沿用 MySQL 基础规则。全库 12,101 条。 [SQL 语法差异](https://dev.mysql.com/doc/refman/8.4/en/mysql-cluster-limitations-syntax.html)

- 2026-12-06 · H2 2.x 新增 `h2-oracle`、`h2-strict`，补齐 Regular 的相关基础语法。138 条新增用例通过 H2 2.5.252 原生对照。AST 保留字面量和类型的原始写法，IR 区分 Oracle 模式的空字符串、`DATE` 列类型、时间函数及序列值。脚本目录支持 `SET SCHEMA`、DROP SCHEMA 和 DDL 隐式提交。全库 12,239 条。 [兼容模式](https://h2database.com/html/features.html#compatibility) · [H2 命令](https://h2database.com/html/commands.html)

- 2026-12-06 · H2 增加 34 条原生对照用例。Oracle 模式在匹配的 MERGE 更新或删除分支上支持动作后的 `WHERE`，条件在匹配分支的表作用域内解析。ALTER COLUMN 支持类型和 USING、空值约束、重命名与存在性保护。普通表、类型化 TABLE 源共用兼容类型解析。全库 12,273 条。 [MERGE 和 ALTER 参考](https://h2database.com/html/commands.html#merge_using)

- 2026-12-06 · H2 生成列新增 9 条 H2 2.5.252 原生对照用例。直接 VALUES 与旧式 MERGE VALUES 要为生成列传入 DEFAULT。无列名清单时根据完整物理列序检查宽度，DROP EXPRESSION 后恢复该列的可写性。INSERT SELECT 和条件分支沿用依赖实际行的服务器校验。全库 12,282 条。 [生成列与 INSERT](https://h2database.com/html/commands.html#create_table)

- 2026-12-06 · H2 Regular、Oracle 和 STRICT 的 `ROWNUM` 与 `ROWNUM()` 均绑定为 BIGINT 行号表达式。5 条用例通过 H2 2.5.252 原生对照，涵盖非法参数、筛选及加引号的同名列。全库 12,287 条。 [ROWNUM](https://h2database.com/html/functions.html#rownum)

- 2026-12-06 · H2 的 Regular、Oracle、STRICT 模式接入脚本上下文。AST 和 IR 记录模式及源码范围，切换后解析和推导使用新的模式，已声明的列保留原有类型。H2 Legacy JDBC URL 的 `MODE` 与编辑器和执行分析共用方言选择。16 条用例经 H2 2.5.252 逐条执行对照，验证了 `SET MODE` 的隐式提交。全库 12,303 条。 [H2 模式选项](https://h2database.com/html/features.html#compatibility) · [SET MODE](https://h2database.com/html/commands.html#set_mode)

- 2026-12-06 · H2 使用独立的分句词法。分号只在引号和注释之外结束语句，识别双美元字符串、反引号标识符、嵌套块注释与 `//` 行注释。执行参数识别 `?N`、`$N` 和匿名参数，重复编号在同一个语句中共用输入值。11 条新增用例与 H2 2.5.252 的 prepare 行为一致。全库 12,314 条。 [H2 词法实现](https://github.com/h2database/h2database/blob/version-2.5.252/h2/src/main/org/h2/command/Tokenizer.java)

- 2026-12-06 · MySQL NDB 新增日志文件组、表空间、撤销文件和数据文件的语法与 IR，并跟踪脚本内名称、所属关系和删除顺序。显式磁盘列不能建索引，继承表存储的列仍可建索引。28 条本地用例涵盖大小后缀和 8.0／8.4 的 `DROP TABLESPACE` 差异，其中 25 条通过 8.4.11 临时集群对照。 [Disk Data 对象](https://dev.mysql.com/doc/refman/8.4/en/mysql-cluster-disk-data-objects.html) · [8.4 DROP TABLESPACE](https://dev.mysql.com/doc/refman/8.4/en/drop-tablespace.html)

- 2026-12-06 · H2 新增 PostgreSQL 兼容模式。AST 保留类型原文和模式切换，IR 按 H2 实际语义推导 MONEY、JSONB、OID、无精度 NUMERIC 及部分函数。37 条用例通过 H2 2.5.252 原生对照。全库 12,379 条。 [兼容模式](https://h2database.com/html/features.html#compatibility) · [模式定义](https://github.com/h2database/h2database/blob/version-2.5.252/h2/src/main/org/h2/engine/Mode.java)

- 2026-12-06 · Microsoft Fabric Warehouse 支持 SELECT INTO 建表及后续脚本对象解析。集合查询中的唯一 INTO 接收整个结果，列名沿用首个分支。查询尾部解析 FOR TIMESTAMP AS OF，检查 UTC 时间字面量和允许出现的语句位置，AST 与 IR 保留时间与源码范围。新增 34 条用例，依据 Microsoft 文档完成本地验收。 [SELECT INTO](https://learn.microsoft.com/en-us/fabric/data-warehouse/ingest-data-tsql) · [集合运算](https://learn.microsoft.com/en-us/sql/t-sql/language-elements/set-operators-union-transact-sql) · [时间旅行](https://learn.microsoft.com/en-us/fabric/data-warehouse/how-to-query-using-time-travel)

- 2026-12-06 · EDB Postgres Advanced Server 12+ 支持 WITH (ROWIDS) 与 default_with_rowids 会话设置，包括事务内 SET LOCAL、保存点回滚和 RESET。脚本元数据绑定隐藏的 ROWID 域列，星号展开跳过系统列，显式投影可以在视图中使用。新增 28 条本地用例，尚待商业实例对照。 [CREATE TABLE](https://www.enterprisedb.com/docs/epas/latest/reference/oracle_compatibility_reference/epas_compat_sql/36_create_table/) · [兼容配置](https://www.enterprisedb.com/docs/epas/latest/database_administration/01_configuration_parameters/03_configuration_parameters_by_functionality/11_compatibility_options/)

- 2026-12-06 · Fabric Warehouse COPY INTO 支持 CSV、JSONL、Parquet、Azure Storage 与 OneLake。解析字段序号、JSON 路径、默认值、凭据类型与装载选项，校验目标字段和 IDENTITY 映射。凭据文本和带签名的存储路径只保留源码范围，AST 和 IR 导出时隐藏。新增 31 条本地用例，云端执行待验收。 [Fabric COPY INTO](https://learn.microsoft.com/en-us/sql/t-sql/statements/copy-into-transact-sql?preserve-view=true&view=fabric)

- 2026-12-06 · H2 增加 Legacy、DB2、Derby、HSQLDB 模式，按同一能力表分派各模式语法和类型。DB2／Derby 兼容读取后缀保留在 AST 和 IR 中，其中锁选项由 H2 接受并忽略。51 条用例全部对照 H2 2.5.252；本地 SQL 用例累计 12,702 条。 [H2 兼容模式](https://h2database.com/html/features.html#compatibility)

- 2026-12-06 · Snowflake 半结构化 FLATTEN 接入语法、AST/IR、参数、六列输出、链式 LATERAL 的绑定和补全。增加 23 条本地用例。结构化 ARRAY／MAP 的输出类型、云端行为仍待验证。 [FLATTEN](https://docs.snowflake.com/en/sql-reference/functions/flatten) · [LATERAL](https://docs.snowflake.com/en/sql-reference/constructs/join-lateral)

- 2026-12-06 · SQL Server 与 Fabric Warehouse 共用 BULK INSERT 语法入口，按产品和版本分析来源、文件格式、错误文件和 ORDER 等选项。AST/IR 保留源位置并隐藏文件和存储地址的文本。Fabric 接受但不执行的选项标记为忽略。新增 33 条本地用例及选项补全，待实库导入对照。 [BULK INSERT](https://learn.microsoft.com/en-us/sql/t-sql/statements/bulk-insert-transact-sql)

- 2026-12-06 · EDB SPL 支持 CREATE PACKAGE、CREATE PACKAGE BODY、DROP PACKAGE 及脚本中的事务作用域。包体绑定规范中的公开变量和常量，保留成员和初始化的语句层级，并为变量提供补全。新增 32 条用例，EPAS 商业实例待验证。 [CREATE PACKAGE](https://www.enterprisedb.com/docs/epas/latest/reference/oracle_compatibility_reference/epas_compat_sql/26_create_package/) · [CREATE PACKAGE BODY](https://www.enterprisedb.com/docs/epas/latest/reference/oracle_compatibility_reference/epas_compat_sql/27_create_package_body/)

- 2026-12-06 · Spanner PostgreSQL 新增 STORED、VIRTUAL、HIDDEN 及生成列写入约束。检查虚拟列主键和空值约束、生成列之间的引用、易变函数和提交时间戳引用。新增 23 条用例，其中关键 DDL 和 DML 行为通过官方 1.5.59 模拟器对照。 [Spanner PostgreSQL DDL](https://docs.cloud.google.com/spanner/docs/reference/postgresql/data-definition-language) · [生成列](https://docs.cloud.google.com/spanner/docs/generated-column/how-to)

- 2026-12-06 · Spanner PostgreSQL 保留脚本中生成列的依赖，检查 ALTER TABLE 对被引用列的删除和类型变更，允许同一底层类型的改动。支持同一列在改类型后接着修改空值约束。新增 28 条用例，关键行为经官方模拟器对照。 [Spanner PostgreSQL DDL](https://docs.cloud.google.com/spanner/docs/reference/postgresql/data-definition-language)

- 2026-12-06 · Snowflake 新增 JSON 解析、ARRAY／OBJECT 构造、GET／GET_PATH、类型识别和补全。检查参数数量、对象键值对和提取参数。新增 21 条用例。 [PARSE_JSON](https://docs.snowflake.com/en/sql-reference/functions/parse_json) · [GET](https://docs.snowflake.com/en/sql-reference/functions/get)

- 2026-12-06 · Redshift 新增 SUPER 和 VARBYTE 类型，支持对象和数组的混合 PartiQL 路径、JSON 解析及序列化。IR 保留路径根列和完整路径，CTE 保留 SUPER 类型。新增 23 条本地用例。 [SUPER 路径](https://docs.aws.amazon.com/redshift/latest/dg/query-super.html) · [JSON 函数](https://docs.aws.amazon.com/redshift/latest/dg/json-functions.html)

- 2026-12-06 · Derby 接入 DECLARE GLOBAL TEMPORARY TABLE 和 SET SCHEMA，区分 SESSION 临时表与同名永久表，记录提交和回滚时的行处理选项。生成列表达式允许使用，显式写入需要 DEFAULT。新增 35 条用例，关键行为对照 Derby 10.17.1.0。 [临时表](https://db.apache.org/derby/docs/10.17/ref/rrefdeclaretemptable.html)

- 2026-12-06 · EDB SPL 接入 PRAGMA AUTONOMOUS_TRANSACTION 和块内 COMMIT、ROLLBACK、SAVEPOINT。类型化过程模型、嵌入 SQL 和导航保留自治事务的词法作用域。新增 11 条用例与编辑器补全，商业实例待验收。 [自治事务](https://www.enterprisedb.com/docs/epas/latest/application_programming/epas_compat_spl/06_transaction_control/03_pragma_autonomous_transaction/)

- 2026-12-06 · Spanner PostgreSQL 增加变更流声明、修改和删除。AST 与 IR 保留追踪范围、空列列表、选项类型和源码范围。编辑器按已知元数据补表、列与配置项，检查主键自动追踪、生成列限制和脚本中的删除依赖。38 条用例中，共享行为对照 Spanner 模拟器 1.5.59，保留期上限按托管服务文档采用 30 天。模拟器上限为 7 天。
  [Spanner PostgreSQL DDL](https://docs.cloud.google.com/spanner/docs/reference/postgresql/data-definition-language) · [变更流管理](https://docs.cloud.google.com/spanner/docs/change-streams/manage)
- 2026-12-06 · Apache Derby 增加可更新游标、只读游标、单语句隔离级别以及定位更新和删除。校验 `FOR UPDATE OF` 的物理列名，识别哪些查询形状可更新，编辑器可补全目标列。39 条用例按 Derby 10.17.1.0 的内存库行为核对。定位更新可以引用 JDBC 创建的游标，游标是否打开由服务器判断。
  [Derby SELECT](https://db.apache.org/derby/docs/10.17/ref/rrefsqlj41360.html) · [Derby FOR UPDATE](https://db.apache.org/derby/docs/10.17/ref/rrefsqlj31783.html)

- 2026-12-06 · Spanner PostgreSQL 与 GoogleSQL 新增视图安全模式和源码范围。GoogleSQL 检查查询参数、未命名输出列、通配符及无前缀的已绑定字段。PostgreSQL 保留兼容的 `security_invoker` 选项，检查重复的输出列名。53 条回归覆盖语法和脚本目录，多种接受与拒绝行为对照模拟器 1.5.59。跨视图依赖和云端权限待验收。
  [Spanner PostgreSQL 视图 DDL](https://docs.cloud.google.com/spanner/docs/reference/postgresql/data-definition-language#view_statements) · [Spanner GoogleSQL 视图 DDL](https://docs.cloud.google.com/spanner/docs/reference/standard-sql/data-definition-language#view-statements)
- 2026-12-06 · Redshift 新增 `UNNEST WITH OFFSET`、PartiQL 数组遍历及对象 `UNPIVOT … AT`。AST 和 IR 保留输入表达式、可见行源、输出别名与原始范围。补全包括结果字段与位置列。31 条用例按 AWS 参考本地验证，待 Redshift 实例对照。
  [Redshift FROM 语法](https://docs.aws.amazon.com/redshift/latest/dg/r_FROM_clause30.html) · [SUPER 行源](https://docs.aws.amazon.com/redshift/latest/dg/query-super.html)


- 2026-12-06 · Spanner GoogleSQL 增加变更流的 CREATE、ALTER、DROP、OPTIONS 和依赖检查。追踪关系和字段按服务器规则匹配大小写，补全跳过已选字段与自动追踪的主键。两种方言的条件建流可从脚本目录确认已有定义。41 条用例包含模拟器实测行为，托管服务的保留期上限和 DROP IF EXISTS 按官方文档覆盖。 [Spanner GoogleSQL DDL](https://docs.cloud.google.com/spanner/docs/reference/standard-sql/data-definition-language#change_stream_statements)
- 2026-12-06 · EDB 包规范支持公开记录类型、弱类型及强类型 REF CURSOR。源码、AST、IR 和脚本目录保留字段类型、默认值、锚定类型和游标结果类型，包体及外部块共享类型解析与补全。25 条用例通过本地回归，公开静态游标、包体签名匹配和 EPAS 商业实例待验证。 [EDB 自定义包类型](https://www.enterprisedb.com/docs/epas/latest/application_programming/02_packages/04_using_packages_with_user_defined_types/)


- 2026-12-06 · Snowflake 接入 AT／BEFORE、Iceberg 快照引用与表、模式、数据库的 CLONE。AST 与 IR 保留历史定位表达式和克隆选项。语义检查识别 CTE 引用、非独立时间表达式和明确的类型错误。脚本目录保留普通表克隆的字段，历史克隆的字段交由服务器确认。新增 47 条本地用例，待云实例对照。 [历史读取](https://docs.snowflake.com/en/sql-reference/constructs/at-before) [克隆](https://docs.snowflake.com/en/sql-reference/sql/create-clone)
- 2026-12-06 · Db2 LUW 接入 PERIOD BUSINESS_TIME 和 UPDATE、DELETE、MERGE 的时态范围。检查已知的边界列类型、空值声明、被引用列和目标表，按同脚本的时间列推导参数类型。新增 36 条本地用例，待 Db2 LUW 实库对照。 [创建应用时态表](https://www.ibm.com/docs/en/db2/11.5.x?topic=aptt-creating) [MERGE](https://www.ibm.com/docs/en/db2/11.5.x?topic=statements-merge)

- 2026-12-06 · Redshift 新增 23 条 SUPER 会话设置用例。编译会话保留标识符和半结构化属性的大小写选项，以及三项解析、转换和访问配置。目录解析结合有效会话状态，覆盖事务、保存点和 SET LOCAL 的作用域。按 AWS 官方文档覆盖，云端执行待对照。 [会话设置](https://docs.aws.amazon.com/redshift/latest/dg/r_SET.html) · [SUPER 配置](https://docs.aws.amazon.com/redshift/latest/dg/super-configurations.html)
- 2026-12-06 · Spanner GoogleSQL 与 PostgreSQL 新增 47 条视图依赖用例。脚本目录保留读取关系、引用列、直接投影列和源码位置。检查删除、重命名、直接投影列类型变更及循环依赖，允许移除未使用的输出列。两种方言的代表场景均与官方模拟器 1.5.59 对照。远程视图依赖目录及复杂计算列的类型传播待扩展。 [GoogleSQL DDL](https://docs.cloud.google.com/spanner/docs/reference/standard-sql/data-definition-language#view-statements) · [PostgreSQL DDL](https://docs.cloud.google.com/spanner/docs/reference/postgresql/data-definition-language#view_statements)

- 2026-12-06 · Derby 新增 37 条触发器用例。支持事件与受影响列、行级 OLD／NEW、语句级 OLD_TABLE／NEW_TABLE 和 WHEN。AST 和 IR 保留原始位置与行版本，编辑器补全相关字段。SESSION 关系限制、BEFORE 触发器、别名优先级等行为对照 Derby 10.17.1.0。 [Derby CREATE TRIGGER](https://db.apache.org/derby/docs/10.17/ref/rrefsqlj43125.html)
- 2026-12-06 · Exasol 新增 38 条 Skyline 用例。SELECT、UPDATE 和 DELETE 保留 PREFERRING 的优先级、括号和分区表达式，校验列解析和已知类型。编辑器提供关键字和列提示，原方言输出保留筛选语义。根据 Exasol 官方语法及发布说明实现，服务端执行待对照。 [Skyline](https://docs.exasol.com/db/latest/advanced_analytics/skyline.htm) · [无 FROM 查询版本](https://docs.exasol.com/db/latest/changelogs/16196.htm)

- 2026-12-06 · Trino 与 PrestoSQL 新增 53 条 ROW 展开用例。保存输出别名、列序及类型，校验参数宽度、重名引用和排序位置。Trino 484 与 PrestoSQL 350 对照验证了带限定名的 ROW 字段、表达式和表别名展开。 [Trino SELECT](https://trino.io/docs/current/sql/select.html#select-expressions) · [PrestoSQL SELECT](https://trinodb.github.io/docs.trino.io/350/sql/select.html)
- 2026-12-06 · HyperSQL 新增 50 条期间谓词用例，覆盖期间和单时间点谓词、普通 OVERLAPS、空值语义、列绑定与补全。以 HyperSQL 2.7.4 对照执行。JDBC 读取系统版本标记与边界列，并纳入本地 SQLite 元数据缓存。 [HyperSQL 数据访问](https://hsqldb.org/doc/guide/dataaccess-chapt.html)

- 2026-12-06 · Apache Derby 增加 55 条 MERGE 用例。支持匹配时更新或删除、未匹配时插入、条件分支和 TABLE 函数源。IR 保留赋值目标与源表作用域，语义检查生成列和输出列数。代表用例在 Derby 10.17.1.0 临时库执行。 [Derby MERGE](https://db.apache.org/derby/docs/10.17/ref/rrefsqljmerge.html)
- 2026-12-06 · Informix 与 GBase 8s 增加 57 条限定名用例。支持跨库、服务器及所有者限定的表、列、星号和 DML 目标。编辑器复用同一连接中已验证的其他数据库缓存。GBase 8s 8.8 原生确认 `@` 的空格与大小写规则、跨库同名表、别名和完整列限定。Informix 原生服务器和远端服务器元数据待验收。 [Informix 对象限定](https://help.hcl-software.com/hclinformix/1410/sqs/ids_sqs_1649.html) · [GBase 8s 数据库表限定](https://www.gbase.cn/news/3701)

- 2026-12-06 · Exasol 层次查询新增 42 条用例。支持两种 CONNECT BY 与 START WITH 顺序、NOCYCLE、PRIOR、LEVEL、根值、叶子和路径函数。按查询块绑定字段，并按版本区分无 FROM 写法。依据 Exasol 文档并通过本地回归，服务端仍待对照。 [Exasol SELECT](https://docs.exasol.com/db/latest/sql/select.htm) · [无 FROM 版本范围](https://docs.exasol.com/db/latest/changelogs/16196.htm)
- 2026-12-06 · Informix 与 GBase 8s 新增 42 条切库和关闭数据库用例。脚本语义使用有效数据库目录，拒绝已关闭会话的读写与事务中切库，隔离明确指定的服务器。GBase 8s 8.8 临时实例核对切库、路径、EXCLUSIVE 和关闭行为。 [DATABASE](https://help.hcl-software.com/hclinformix/1410/sqs/ids_sqs_0652.html) · [CLOSE DATABASE](https://help.hcl-software.com/hclinformix/15.0/sqs/ids_sqs_0339.html)
- 2026-12-06 · Derby JDBC 识别生成表达式、ALWAYS 自增、BY DEFAULT 自增和非空字段，保留已验证的记录供本地 DML 语义校验。目录更新和 SQLite 缓存替换使用同一套字段键。 [Derby 生成字段](https://db.apache.org/derby/docs/10.16/ref/rrefsqlj37836.html)

- 2026-12-06 · Teradata 新增 39 条 CTAS 用例。IR 保留源表或 SELECT、数据复制、统计信息模式、SET／MULTISET、临时表范围和主索引。输出列名及类型参与脚本内后续绑定。列属性覆盖和服务端验收待补。 [CTAS 语法](https://docs.teradata.com/r/Enterprise_IntelliFlex_VMware/SQL-Data-Definition-Language-Syntax-and-Examples/Table-Statements/CREATE-TABLE-and-CREATE-TABLE-AS/CREATE-TABLE-AS-Syntax)
- 2026-12-06 · MonetDB 新增 40 条 Unicode 用例。词法支持 U& 字符串、标识符、UESCAPE 及同一个 Unicode 字符串的相邻续段。保留源码范围和语义绑定，经 11.55.1 临时实例核对四位及六位转义、非法代理码位、空字符、注释和带引号的列名。连续多个独立 U& 字符串的隐式拼接仍待覆盖。 [MonetDB 11.33 发布说明](https://www.monetdb.org/release-notes/apr2019/)

- 2026-12-06 · CUBRID 新增 52 条用例。SET、MULTISET、LIST／SEQUENCE 支持多种元素域、字面量、多列查询构造、集合运算和成员关系。IR 保留集合类别及元素域。检查已知标量的错误赋值、转换和算术，未扩展隐式元素转换。已通过 CUBRID 11.4.7 临时实例核对。 [CUBRID 11.4.7 语法源码](https://github.com/CUBRID/cubrid/blob/v11.4.7/src/parser/csql_grammar.y)
- 2026-12-06 · CrateDB 新增 49 条用例。对象字面量及字段选取支持嵌套、数组投影、带引号键和精确类型。SET error_on_unknown_object_key 追踪会话状态；STRICT 字段始终检查，DYNAMIC 列中运行时新增键保留未知。已在 CrateDB 6.5.1 对照。 [对象和数组](https://docs.cratedb.com/projects/crate-reference/en/latest/general/ddl/data-types.html#objects) [会话设置](https://docs.cratedb.com/projects/crate-reference/en/latest/config/session.html#error-on-unknown-object-key)

- 2026-12-06 · Apache Drill 增加 56 条用例。系统和会话的引号设置依优先级生效，重置会话设置后恢复系统模式。文件表参数、内联字段及属性进入 AST 和 IR，已声明的列能绑定，未知文件列交给服务端解析。已对照 Drill 1.22.0，外部文件结构保留路径供后续解析。 [引号选项](https://drill.apache.org/docs/lexical-structure/) · [文件表](https://drill.apache.org/docs/plugin-configuration-basics/)

- 2026-12-06 · YDB 增加 51 条二级索引用例，对照 26.2.1.16。AST 与 IR 保留同步、异步、唯一、索引键和覆盖列。脚本上下文跟踪新增、重命名和删除，按大小写检查索引名及 VIEW 访问路径。LOCAL、向量、全文索引、专用参数与桌面驱动待补。 [CREATE TABLE](https://ydb.tech/docs/en/yql/reference/syntax/create_table/?version=v26.2) · [ALTER TABLE](https://ydb.tech/docs/en/yql/reference/syntax/alter_table/indexes?version=v26.2)

- 2026-12-06 · QuestDB 新增 53 条时间序列连接用例，对照 9.1.0。AST 和 IR 保留 ASOF、LT、SPLICE、同名列键和容差。语义验证连接键类型、指定时间戳与升序、不同时间戳精度的容差上限，并处理派生表重复列名。后续版本的引号容差、WINDOW JOIN 和 HORIZON JOIN 待接入。 [JOIN](https://questdb.com/docs/query/sql/join/) · [ASOF](https://questdb.com/docs/query/sql/asof-join/)

- 2026-12-06 · Exasol 新增 33 条用例。`LOCAL` 引用限定在当前投影，支持前向引用、类型推导、循环与歧义检查。`QUALIFY` 可以绑定投影别名。按官方文档及本地用例验证，服务端对照待补。 [Exasol SELECT](https://docs.exasol.com/db/latest/sql/select.htm)
- 2026-12-06 · CnosDB 新增 63 条用例。AST 和 IR 保存保留期、时间精度、分片、副本和缓存选项。脚本上下文跟踪 `time`、标签和字段，并验证 `ALTER TABLE` 的重命名、DROP 和编码规则。已与 2.4.3.4 隔离服务对照。 [CnosDB DDL](https://docs.cnosdb.com/en/docs/2.4.x/reference/sql/ddl/)

- 2026-12-06 · MonetDB 新增 58 条用例，覆盖普通、IMPRINTS、ORDERED 索引、列绑定、存在性保护、表读写模式、事务隔离、保存点和回滚。11.55.1 服务端对照确认 `CREATE UNIQUE INDEX` 只保留写法，唯一性应由独立约束保证。字符串 IMPRINTS 的最小行数由实库检查。 [MonetDB 索引](https://www.monetdb.org/documentation-Dec2025/user-guide/sql-manual/data-definition/index-definitions/) · [事务](https://www.monetdb.org/documentation-Dec2025/user-guide/sql-manual/transactions/)
- 2026-12-06 · CnosDB 新增 16 条元数据语句用例，支持 `SHOW TABLES`、`SHOW DATABASES`、`SHOW QUERIES`、`DESCRIBE TABLE` 和 `DESCRIBE DATABASE`。返回列与 2.4.3.4 隔离实例对照，目录范围明确时检查表名。 [CnosDB 查询语法](https://docs.cnosdb.com/en/docs/reference/sql/dql/)

- 2026-12-06 · QuestDB 新增 20 条 `SAMPLE BY` 用例，核对 9.1.0 的时间戳指定、派生表排序、连接输入、`FILL(NONE)` 和已知聚合的补点数量下界。AST 和 IR 保留 `PREV(...)` 参数及范围。9.1.0 实测该参数仍采用当前聚合列的前值。按版本绑定其他列以及带边界和时区的采样仍待覆盖。 [QuestDB SAMPLE BY](https://questdb.com/docs/query/sql/sample-by/)

- 2026-12-06 · MonetDB 新增 17 条模式用例。`SET SCHEMA` 与 `SET CURRENT_SCHEMA` 更新脚本的当前模式，作用于后续未限定的对象；`CURRENT_SCHEMA` 具有字符串类型。实库 11.55.1 的事务与保存点回滚均保留模式切换。当前模式的删除会被诊断。未知模式的存在性仍由服务器校验。 [MonetDB SET](https://www.monetdb.org/documentation-Dec2025/user-guide/sql-manual/data-manipulation/set-statement/)

- 2026-12-06 · Exasol 的同一查询块复用 SELECT 投影语义检查结果，避免反复访问共同的 `LOCAL` 依赖。本地 C++ 回归覆盖 2,048 层别名链。
