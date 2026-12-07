# Quesail 0.55.47

## English

- MySQL and MariaDB `CREATE INDEX` and inline `CREATE TABLE` indexes recognize `FULLTEXT` and `SPATIAL` as distinct access methods. The editor offers their keywords and index columns. The compiler preserves the index kind and an optional full-text parser through formatting and SQL generation.
- Semantic checks use known column types and nullability for text and geometry keys and enforce each engine's key syntax. Conversion reports when a target needs a different index or search configuration.
- Local optimization imports scalar lookup indexes from PostgreSQL and MySQL-family catalogs. Older cached statistics still provide table and column estimates. Their unordered index records require a refresh before they can be used for lookup estimates.

## 简体中文

- MySQL 和 MariaDB 的 `CREATE INDEX` 与 `CREATE TABLE` 可以解析 `FULLTEXT` 和 `SPATIAL` 索引。编辑器补全关键字与索引字段。格式化和 SQL 生成保留索引类别及全文分析器。
- 语义检查利用已知的字段类型和可空性校验全文和空间索引，并按各引擎规则检查索引字段写法。目标方言需要其他索引或检索配置时，转换会给出诊断。
- 本地优化从 PostgreSQL 和 MySQL 系列目录导入可用于普通查找的索引。旧缓存的表和列统计仍可使用，其中未确认访问方式的无序索引需要刷新后才能参与索引估算。

[MySQL CREATE INDEX](https://dev.mysql.com/doc/refman/8.4/en/create-index.html)
