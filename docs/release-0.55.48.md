# Quesail 0.55.48

## English

- MySQL and MariaDB recognize full-text and spatial indexes added with ALTER TABLE. The editor offers index keywords and column names, and SQL generation preserves the index class and optional parser plugin.
- Index keys in a combined ALTER TABLE bind against the resulting table definition. The editor can offer a new column even when the ADD INDEX clause appears first. Semantic checks use the final column type and nullability.
- Index-only changes keep the script's existing primary-key facts. Conversion reports when a different engine needs an explicit index and parser mapping.

## 简体中文

- MySQL 和 MariaDB 的 ALTER TABLE 可以新增全文和空间索引。编辑器提供索引关键字和字段补全。SQL 生成保留索引类别及可选的全文分析器。
- 同一条 ALTER TABLE 中，索引字段按变更完成后的表结构绑定。即使新增字段写在索引之后，编辑器也能补全该字段，并按其最终类型和可空性校验。
- 仅添加这两类索引时，脚本分析保留已有主键信息。目标引擎需要单独映射索引或分析器时，SQL 转换会给出诊断。

[MySQL ALTER TABLE](https://dev.mysql.com/doc/refman/8.4/en/alter-table.html)
