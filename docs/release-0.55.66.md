# Quesail 0.55.66

## English

- Convert exact signed-integer and NULL comparisons in search conditions between PostgreSQL, the MySQL family, SQLite and supported SQL Server versions. The target uses `<=>`, `IS [NOT] DISTINCT FROM`, or SQLite's equivalent short form without repeating an operand.
- Comparisons of verified integer columns work in filters and join conditions. Literal comparisons work with SQLite. The conversion details identify rewrites, and ambiguous types or scalar Boolean results require a separate mapping.
- SQL Server parsing and completion respect the 2022 introduction of `IS [NOT] DISTINCT FROM`.

## 简体中文

- 支持 PostgreSQL、MySQL 系列、SQLite 和受支持的 SQL Server 之间转换搜索条件中的精确有符号整数和 NULL 比较。生成目标的 `<=>`、`IS [NOT] DISTINCT FROM` 或 SQLite 短写法，每侧表达式只出现一次。
- 有类型依据的整数字段可用于筛选和连接条件。SQLite 路径支持常量。转换明细列出改写，类型不明或需要输出布尔值时要求明确映射。
- SQL Server 解析和补全按版本启用 `IS [NOT] DISTINCT FROM`，该语法从 2022 版起可用。

[PostgreSQL comparison operators](https://www.postgresql.org/docs/current/functions-comparison.html) · [SQL Server NULL-safe predicates](https://learn.microsoft.com/en-us/sql/t-sql/queries/is-distinct-from-transact-sql)
