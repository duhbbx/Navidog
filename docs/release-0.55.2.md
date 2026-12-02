# Navidog 0.55.2

- CockroachDB `CREATE INDEX` recognizes `STORING`, `COVERING`, and `INCLUDE` as aliases for stored columns. The SQL editor formats the clause and completes eligible columns from the indexed table.
- Diagnostics identify unknown columns, repeated stored columns, and entries already present as index or known primary-key columns.

## 简体中文

- CockroachDB 的 `CREATE INDEX` 支持 `STORING`、`COVERING` 和 `INCLUDE`。SQL 编辑器可格式化子句，并按索引目标表补全可存储的列。
- 校验会指出不存在或重复的存储列，并识别已经作为索引键或已知主键的列。
