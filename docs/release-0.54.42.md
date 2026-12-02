# Navidog 0.54.42

- SQLite supports `INDEXED BY` and `NOT INDEXED` in table sources and eligible write targets. MySQL, MariaDB, TiDB, and OceanBase MySQL mode model `USE INDEX`, `FORCE INDEX`, and `IGNORE INDEX` with each dialect's list, scope, and `DELETE` rules.
- SQL Server supports `WITH` table hints for locking, index selection, seek and scan behavior, and spatial cell limits. The compiler preserves index IDs and ordered `FORCESEEK` columns, checks conflicting hints, and distinguishes legacy single-hint syntax from table-valued function calls.
- PostgreSQL 14 and later support recursive `SEARCH` and `CYCLE`. The generated sequence, mark, and path columns bind in consuming queries and appear in completion. The editor outline navigates to either clause.
- Oracle supports `LISTAGG` overflow policies, truncation indicators and counts, multi-column `WITHIN GROUP` ordering, and partition-only analytic use. Local checks identify row-dependent delimiters and indicators where the grammar requires a constant.
- Index completion uses the hinted table and schema to select names from metadata. Native SQL generation keeps access and traversal directives. Cross-dialect conversion reports directives that have no equivalent mapping. SQL Server impact previews skip table hints that could change locking behavior.

## 中文更新摘要

- SQLite 和 MySQL 系列增加索引提示的语法、诊断和按表补全。SQL Server 增加表锁、索引扫描和查找提示。
- PostgreSQL 14 及以上增加递归 CTE 的 `SEARCH` 和 `CYCLE`。生成列可以引用和补全，SQL 导航可以定位到对应子句。
- Oracle 增加 `LISTAGG` 溢出策略、截断文本、计数选项、多字段排序和分析函数用法。SQL 格式化和同方言生成保留这些选项。
