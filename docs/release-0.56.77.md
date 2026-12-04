# Navidog 0.56.77

## 简体中文

- 合入 0.56.76 的工作区更新。连接类型的驱动、平台和实测版本见[数据库驱动验收](native-driver-validation.md)。

- Firebird 5 有独立的 SQL 前端，支持 `FIRST/SKIP`、`ROWS`、`OFFSET/FETCH`、命名窗口及带 `ORDER BY`、`ROWS`、`RETURNING` 的更新和删除。编辑器使用 Firebird 元数据检查表和列，范围分页保留原始边界表达式。 [Firebird 5 语言参考](https://firebirdsql.org/file/documentation/html/en/refdocs/fblangref50/firebird-50-language-reference.html)

- 达梦 DM8 使用单独的解析前端处理 `TOP`、`LIMIT`、`OFFSET/FETCH` 和行锁组合，并将 DM8 的整数、BIT 和定点数类型纳入语义检查。存储函数沿用独立的例程作用域，识别参数和局部变量。 [达梦数据查询语句](https://eco.dameng.com/document/dm/zh-cn/pm/check-phrases) · [DMSQL 数据类型](https://eco.dameng.com/document/dm/zh-cn/pm/dm8_sql-data-types-operators)

- Trino 使用独立 SQL 前端识别 Catalog、Schema、命名窗口、数组和 `OFFSET … LIMIT`。编辑器读取所选 Catalog 下的表和列。执行计划使用 Trino 返回的分布式 JSON，显示分片、算子和估算行数。 [Trino 480 SELECT](https://trinodb.github.io/docs.trino.io/480/sql/select.html) · [Trino 480 EXPLAIN](https://trinodb.github.io/docs.trino.io/480/sql/explain.html)

- Firebird 的 `UPDATE OR INSERT` 支持 `MATCHING`、`OLD`、`NEW`、排序和范围限制。编辑器读取主键。运行脚本时支持 Firebird 的 `SET TERM`，执行计划由原生驱动预编译读取。 [Firebird 写入语法](https://firebirdsql.org/file/documentation/chunk/en/refdocs/fblangref50/fblangref50-dml-update-or-insert.html)

- Firebird 过程、函数和匿名块识别参数、局部变量和显式及隐式游标。支持滚动 `FETCH`、`FOR SELECT`、`WHERE CURRENT OF` 和 `RETURNING INTO`。格式化会保留 `SET TERM`、注释和局部变量引用。 [Firebird 过程语句](https://firebirdsql.org/file/documentation/chunk/en/refdocs/fblangref50/fblangref50-psql-coding.html)

- Trino `UNNEST` 分析数组、Map、行类型、左侧作用域和输出别名。编辑器在输入参数及引用展开后的列时提供补全。 [Trino 480 SELECT](https://trinodb.github.io/docs.trino.io/480/sql/select.html#unnest)

- Trino 支持查看 Catalog、Schema、表、字段、函数、对象定义、统计和会话设置。`USE` 会更新同一脚本后续语句的名称解析和补全上下文。 [Trino 480 语法](https://raw.githubusercontent.com/trinodb/trino/480/core/trino-grammar/src/main/antlr4/io/trino/grammar/sql/SqlBase.g4)

- 达梦可以读取 `MERGE` 的服务器估算计划。带参数的达梦和 Firebird 计划会标明使用占位符估算，计划请求只包含 SQL 和占位符。

- OceanBase MySQL 和 Oracle 模式分别解析自身支持的 `EXPLAIN` 语句、目标语句及计划选项。Oracle 模式仍待企业版租户验证。 [OceanBase MySQL 模式 EXPLAIN](https://docs.oceanbase.com/oceanbase-database/V4.2.1-explain-mysql-compatible-mode) · [OceanBase Oracle 模式 EXPLAIN](https://docs.oceanbase.com/oceanbase-database/V4.4.2-explain-oracle-compatible-mode)

## English

- Includes the workspace updates from 0.56.76. See the [database driver validation report](native-driver-validation.md) for tested driver versions and platforms.

- Firebird 5 has a dedicated SQL frontend for `FIRST/SKIP`, `ROWS`, `OFFSET/FETCH`, named windows, and update/delete ordering, limits, and returning clauses. The editor uses Firebird catalog metadata to check table and column names and preserves inclusive row-range expressions in the model. [Firebird 5 language reference](https://firebirdsql.org/file/documentation/html/en/refdocs/fblangref50/firebird-50-language-reference.html)

- The DM8 frontend handles native `TOP`, `LIMIT`, `OFFSET/FETCH`, and row locks. Semantic analysis uses DM8 integer, bit, and decimal domains and resolves function parameters and local variables. [DM8 queries](https://eco.dameng.com/document/dm/zh-cn/pm/check-phrases) · [DMSQL data types](https://eco.dameng.com/document/dm/zh-cn/pm/dm8_sql-data-types-operators)

- Trino has a standalone SQL frontend for catalog- and schema-qualified queries, named windows, arrays, and `OFFSET … LIMIT`. The editor reads table and column metadata from the selected catalog. The plan viewer displays fragments, operators, and estimated rows from the engine's distributed JSON plan. [Trino 480 SELECT](https://trinodb.github.io/docs.trino.io/480/sql/select.html) · [Trino 480 EXPLAIN](https://trinodb.github.io/docs.trino.io/480/sql/explain.html)

- Firebird `UPDATE OR INSERT` preserves `MATCHING`, `OLD`, `NEW`, ordering, and row limits. The editor reads primary keys. The script runner handles Firebird `SET TERM` directives, and the native driver retrieves plans by preparing the statement. [Firebird write syntax](https://firebirdsql.org/file/documentation/chunk/en/refdocs/fblangref50/fblangref50-dml-update-or-insert.html)

- Firebird procedures, functions, and anonymous blocks resolve parameters, locals, and explicit and implicit cursors. They support scrollable `FETCH`, `FOR SELECT`, `WHERE CURRENT OF`, and `RETURNING INTO`. The formatter preserves `SET TERM`, comments, and local variable references. [Firebird procedural statements](https://firebirdsql.org/file/documentation/chunk/en/refdocs/fblangref50/fblangref50-psql-coding.html)

- Trino `UNNEST` resolves arrays, maps, rows, references to left inputs, and output aliases. The editor completes arguments and projected fields in their respective scopes. [Trino 480 SELECT](https://trinodb.github.io/docs.trino.io/480/sql/select.html#unnest)

- Trino supports catalog, schema, table, column, function, definition, statistics, and session inspection. `USE` updates name resolution and completion for subsequent statements in the script. [Trino 480 grammar](https://raw.githubusercontent.com/trinodb/trino/480/core/trino-grammar/src/main/antlr4/io/trino/grammar/sql/SqlBase.g4)

- DM8 returns native estimated plans for `MERGE`. Parameterized DM8 and Firebird plans are labeled as generic estimates and their plan requests contain placeholders.

- OceanBase MySQL and Oracle modes parse their supported `EXPLAIN` targets and plan options. Oracle mode awaits verification on an Enterprise Edition tenant. [OceanBase MySQL mode EXPLAIN](https://docs.oceanbase.com/oceanbase-database/V4.2.1-explain-mysql-compatible-mode) · [OceanBase Oracle mode EXPLAIN](https://docs.oceanbase.com/oceanbase-database/V4.4.2-explain-oracle-compatible-mode)
