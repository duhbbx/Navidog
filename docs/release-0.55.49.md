# Quesail 0.55.49

## English

- MySQL and MariaDB now parse MATCH AGAINST as a full-text relevance expression. AST, bound IR, formatting and SQL generation retain the natural-language, boolean and query-expansion modes.
- Completion offers the search syntax and text columns. When the first column resolves to a single table, additional column suggestions come from that table. Semantic checks flag incompatible column types, columns from different table sources and search expressions that depend on the current row.
- Local planning directs full-text queries to native EXPLAIN for index selection and relevance estimates. Cross-dialect conversion identifies the need for an explicit mapping for tokenization, index coverage and scoring.

## 简体中文

- MySQL 和 MariaDB 支持解析 MATCH AGAINST 全文相关度表达式。AST、绑定后的 IR、格式化和 SQL 生成保留自然语言、布尔和查询扩展模式。
- 编辑器补全检索语法和文本字段。首个字段可定位到唯一表时，其余候选字段来自同一张表。语义检查能指出字段类型不兼容、字段跨表和检索词依赖当前行的问题。
- 本地分析引导使用数据库原生 EXPLAIN 查看全文索引和相关度估算。跨方言转换提示需要显式映射分词、索引覆盖和评分语义。

[MySQL full-text search](https://dev.mysql.com/doc/refman/8.4/en/fulltext-search.html) · [MariaDB MATCH AGAINST](https://mariadb.com/docs/server/reference/sql-functions/string-functions/match-against)
