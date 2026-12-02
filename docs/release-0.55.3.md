# Navidog 0.55.3

- YugabyteDB index definitions recognize `HASH` key ordering and `SPLIT INTO … TABLETS`. The editor completes and formats the clause, flags incompatible range or GIN indexes, and reports hash keys written after a range key or outside a single hash group.
- StarRocks recognizes `SELECT * EXCLUDE (…)` and its `EXCEPT` spelling. Completion follows the wildcard’s relation and omits columns already selected for exclusion. Catalog-backed diagnostics identify unknown columns and exclusions that remove every column from the wildcard.

## 简体中文

- YugabyteDB 的索引定义支持 `HASH` 键顺序和 `SPLIT INTO … TABLETS`。编辑器提供补全和格式化，并指出范围索引或 GIN 索引错误使用哈希分片、范围键后出现哈希键，以及多个哈希键没有写在同一组等问题。
- StarRocks 支持 `SELECT * EXCLUDE (…)` 及其 `EXCEPT` 写法。补全依据通配符所属关系提供列名，并跳过已经排除的列。元数据齐全时会检查不存在的列，以及排除后通配符没有剩余列的情况。
