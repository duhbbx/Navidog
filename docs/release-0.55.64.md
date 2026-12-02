# Navidog 0.55.64

## English

- The local planner reads index visibility and ignored status from MySQL-family system catalogs. Invisible or ignored indexes no longer supply index access candidates or column cardinality.
- Scalar index estimates exclude prefix keys and expression keys. A composite key with such a part is excluded as an access candidate, including OceanBase expression keys represented by hidden columns.
- Older cached MySQL-family snapshots keep table row and width estimates. Their column and index estimates are refreshed before reuse under the new rules.

## 简体中文

- 本地优化器从 MySQL 系列的系统目录读取索引可见性和忽略状态。不使用不可见或已忽略的索引估算访问路径和列基数。
- 前缀键和表达式键不用于普通字段索引估算。复合索引包含此类键时也不作为候选，涵盖 OceanBase 通过隐藏列表示的表达式键。
- 旧版目录缓存仍提供表行数和行宽。列与索引估算按新规则刷新后再使用。

[MySQL invisible indexes](https://dev.mysql.com/doc/refman/8.0/en/invisible-indexes.html) · [MariaDB ignored indexes](https://mariadb.com/docs/server/ha-and-performance/optimization-and-tuning/optimization-and-indexes/ignored-indexes)
