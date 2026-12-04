# Navidog 0.56.92

## 简体中文

- **Firebird 5** 增加独立的 SQL 与 PSQL 前端。支持分页、行锁、`UPDATE OR INSERT`、`SET TERM`、匿名块、函数、存储过程、触发器、异常和滚动游标。过程参数、局部变量、游标及 `OLD`、`NEW` 参与语义检查。可通过 `EXECUTE PROCEDURE` 调用过程，也可在 `FROM` 中查询可选择过程并补全其返回字段。PSQL 支持动态 SQL 的位置参数、命名参数和结果循环，命令字符串里的表及字段也可以补全。支持声明带上下界的多维数组和读取元素，结果表格可预览有界的数值与布尔数组。 [Firebird 5 语言参考](https://firebirdsql.org/file/documentation/html/en/refdocs/fblangref50/firebird-50-language-reference.html)
- **达梦 DM8** 增加本地解析、格式化、AST、语义检查及 SQL 生成。支持 `TOP`、`LIMIT`、`FOR READ ONLY`、`IDENTITY`、`SET IDENTITY_INSERT` 和 `AUTO_INCREMENT`。普通表与分区表的自增方式随元数据保存在本地 SQLite。字段识别使用当前账户可见的目录视图。无字段清单的 INSERT 按各自的自增规则检查列数。 导航树可以打开建表和修改字段工作区，建表 SQL 预览使用达梦的 IDENTITY 写法。 [达梦数据定义语句](https://eco.dameng.com/document/dm/zh-cn/pm/definition-statement.html) · [达梦数据操作语句](https://eco.dameng.com/document/dm/zh-cn/pm/insertion-deletion-modification.html)
- **Trino 与 PrestoSQL** 支持 Catalog、Schema、`UNNEST`、`SHOW`、`DESCRIBE`、命名预编译语句及会话路径。Trino 还支持 `EXECUTE IMMEDIATE`、时区设置与物化视图管理。按目标版本检查语法，并用 Trino 480 Iceberg 和 PrestoSQL 350 独立服务验收。托管 JDBC 升级到 484，并保留已安装的 480 驱动作为回退。484 驱动可读取最多 12 位区间小数秒。 [Trino 480 文档](https://trinodb.github.io/docs.trino.io/480/) · [PrestoSQL 350 语法](https://raw.githubusercontent.com/trinodb/trino/350/presto-parser/src/main/antlr4/io/prestosql/sql/parser/SqlBase.g4)
- **执行计划** Firebird 使用原生预编译计划，达梦读取服务器计划，Trino 与 PrestoSQL 分别验证分布式 JSON 和文本计划。带参数的达梦和 Firebird 估算保留占位符，并在界面标明通用估算。OceanBase MySQL 和 Oracle 模式各自识别原生 `EXPLAIN` 语法。OceanBase CE 返回的多行 JSON 会合并成计划树。OceanBase Oracle 实例的认证、目录与执行计划仍待企业租户验收。 [驱动验收](native-driver-validation.md)
- **跨方言转换** 使用统一 IR 处理有明确对应关系的语法。Firebird 带排序的常量 `ROWS … TO` 范围可转换为 PostgreSQL 的 `LIMIT … OFFSET`，并记录端点换算。Firebird 可查询过程和达梦自增会话规则依赖源数据库行为，缺少目标等价映射时会在转换窗口给出诊断。

- **大型脚本转换** 统一模型报告达到显示上限时，仍可复制和保存已通过目标语法校验的 SQL。命令行只输出 SQL 时跳过模型报告序列化。

## English

- **Firebird 5** has dedicated SQL and PSQL parsing for pagination, locks, `UPDATE OR INSERT`, `SET TERM`, anonymous blocks, routines, triggers, exceptions and scrollable cursors. The editor understands routine scope, trigger rows and selectable-procedure result columns. PSQL dynamic statements support positional and named bindings, result loops, and SQL completion inside literal commands. Array declarations retain explicit bounds, and the result grid can preview bounded numeric and boolean slices.
- **Dameng DM8** recognizes native pagination, `FOR READ ONLY`, `IDENTITY`, `SET IDENTITY_INSERT` and `AUTO_INCREMENT`. The visibility-filtered catalog distinguishes the two generated-key modes for ordinary and partitioned tables, and caches the results in SQLite. The table designer creates native identity columns and edits ordinary columns.
- **Trino and PrestoSQL** support catalog and schema browsing, typed `UNNEST`, inspection statements, named prepared statements and session paths. Trino also supports immediate SQL, time zone settings and materialized-view operations. The feature gates follow the selected server version. The managed 484 JDBC driver preserves parametric interval precision, with fallback to an existing 480 installation.
- **Server plans** use Firebird prepare-time plans, Dameng estimates, Trino distributed JSON and PrestoSQL distributed text. Parameterized estimates identify generic placeholders. OceanBase uses tenant-specific EXPLAIN syntax and reconstructs multi-row CE JSON responses as a plan tree. Oracle-mode live validation requires an Enterprise tenant. [Driver validation](native-driver-validation.md)
- **SQL conversion** maps ordered Firebird SELECT ranges with positive integer bounds to PostgreSQL LIMIT and OFFSET. It reports the source construct when the selected target has no verified equivalent.
- **Large conversions** keep validated SQL available when the model report exceeds its display limit. The command-line tool skips model serialization unless requested.
