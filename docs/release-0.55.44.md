# Quesail 0.55.44

## English

- PostgreSQL 14+ supports explicit `GROUP BY ALL` and `GROUP BY DISTINCT` in the editor, parser, formatter and IR. The editor suggests these keywords only for a matching server version.
- Grouping-set analysis removes redundancies once it can prove column identity, including qualified names, aliases and SELECT ordinals. Explicit `ALL` retains repeated groups. Estimates use the resulting grouping-set multiplicity.
- Conversion can emit the explicit grouping sets for older PostgreSQL versions and compatible SQL Server or Oracle queries. Queries with unresolved grouping expression identities retain their PostgreSQL syntax for server evaluation.

## 简体中文

- PostgreSQL 14 及以上版本支持 `GROUP BY ALL` 和 `GROUP BY DISTINCT` 的解析、补全、格式化和 IR。补全根据所选数据库版本提供对应关键字。
- 语义分析按绑定后的列判定重复分组集合，覆盖限定列名、SELECT 别名和列序号。`ALL` 保留重复分组，本地计划按实际的分组集合数估算行数和成本。
- 可证明等价的查询支持转换为旧版 PostgreSQL 或兼容的 SQL Server、Oracle 分组语法。列身份无法确认的复杂分组继续由 PostgreSQL 服务端处理。

[PostgreSQL GROUP BY semantics](https://www.postgresql.org/docs/18/sql-select.html#SQL-GROUPBY)
