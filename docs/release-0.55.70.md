# Quesail 0.55.70

## English

- TiDB 8.5.7 and later can parse and regenerate partial index predicates in CREATE INDEX, CREATE TABLE and ALTER TABLE ADD INDEX. Completion offers fields from the indexed table and checks known versions and incompatible literal types.
- Comparison and NULL-test predicates retain their source ranges, visibility and uniqueness. Physical index conversion to another engine requires an explicit mapping.
- Local optimization reads the predicate from TiDB's index catalog. Partial keys are excluded from unconditional access paths, uniqueness and full-column distinct-value estimates.

## 简体中文

- TiDB 8.5.7 起支持 `CREATE INDEX`、表内索引和 `ALTER TABLE ADD INDEX` 的条件索引。补全使用目标表字段，并检查已知版本和不兼容的字面量类型。
- 比较和 NULL 判断保留源位置、索引可见性和唯一性。跨数据库转换条件索引需要显式的物理索引映射。
- 本地优化读取 TiDB 目录中的索引谓词，避免把条件索引用作全表访问路径、唯一性保证或整列基数估计。

[TiDB partial indexes](https://docs.pingcap.com/tidb/stable/sql-statement-create-index/#partial-indexes)
