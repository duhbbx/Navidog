# Navidog 0.56.64

## 简体中文

- 整合主线 SQL 编译器和驱动分支。新增连接类型的驱动、平台和实测版本见[数据库驱动验收](native-driver-validation.md)。

- Firebird 5 有独立的 SQL 前端，支持 `FIRST/SKIP`、`ROWS`、`OFFSET/FETCH`、命名窗口及带 `ORDER BY`、`ROWS`、`RETURNING` 的更新和删除。编辑器使用 Firebird 元数据检查表和列，范围分页保留原始边界表达式。 [Firebird 5 语言参考](https://firebirdsql.org/file/documentation/html/en/refdocs/fblangref50/firebird-50-language-reference.html)

- 达梦 DM8 使用单独的解析前端处理 `TOP`、`LIMIT`、`OFFSET/FETCH` 和行锁组合，并将 DM8 的整数、BIT 和定点数类型纳入语义检查。存储函数沿用独立的例程作用域，识别参数和局部变量。 [达梦数据查询语句](https://eco.dameng.com/document/dm/zh-cn/pm/check-phrases) · [DMSQL 数据类型](https://eco.dameng.com/document/dm/zh-cn/pm/dm8_sql-data-types-operators)

- Trino 使用独立 SQL 前端识别 Catalog、Schema、命名窗口、数组和 `OFFSET … LIMIT`。编辑器读取所选 Catalog 下的表和列。执行计划使用 Trino 返回的分布式 JSON，显示分片、算子和估算行数。 [Trino 480 SELECT](https://trinodb.github.io/docs.trino.io/480/sql/select.html) · [Trino 480 EXPLAIN](https://trinodb.github.io/docs.trino.io/480/sql/explain.html)

## English

- Integrates the mainline SQL compiler with the expanded database drivers. See the [database driver validation report](native-driver-validation.md) for tested driver versions and platforms.

- Firebird 5 has a dedicated SQL frontend for `FIRST/SKIP`, `ROWS`, `OFFSET/FETCH`, named windows, and update/delete ordering, limits, and returning clauses. The editor uses Firebird catalog metadata to check table and column names and preserves inclusive row-range expressions in the model. [Firebird 5 language reference](https://firebirdsql.org/file/documentation/html/en/refdocs/fblangref50/firebird-50-language-reference.html)

- The DM8 frontend handles native `TOP`, `LIMIT`, `OFFSET/FETCH`, and row locks. Semantic analysis uses DM8 integer, bit, and decimal domains and resolves function parameters and local variables. [DM8 queries](https://eco.dameng.com/document/dm/zh-cn/pm/check-phrases) · [DMSQL data types](https://eco.dameng.com/document/dm/zh-cn/pm/dm8_sql-data-types-operators)

- Trino has a standalone SQL frontend for catalog- and schema-qualified queries, named windows, arrays, and `OFFSET … LIMIT`. The editor reads table and column metadata from the selected catalog. The plan viewer displays fragments, operators, and estimated rows from the engine's distributed JSON plan. [Trino 480 SELECT](https://trinodb.github.io/docs.trino.io/480/sql/select.html) · [Trino 480 EXPLAIN](https://trinodb.github.io/docs.trino.io/480/sql/explain.html)
