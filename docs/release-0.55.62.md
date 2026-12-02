# Navidog 0.55.62

## English

- The MySQL, MariaDB, TiDB and OceanBase MySQL script catalogs track named inline indexes and index changes across statements. Rename and drop completion reflect the current table and respect case-insensitive index names.
- Schema information survives changes that leave indexes intact. DDL that can change their dependencies clears unverified index information, and recreating a table starts with its own indexes.
- MariaDB and TiDB accept a single guarded index addition when the named index is already known to exist. The existing definition remains visible and the unused new key list receives no column error.

## 简体中文

- MySQL、MariaDB、TiDB 和 OceanBase MySQL 模式的脚本上下文会跟踪建表声明的索引以及后续增删改。删除和重命名补全按表显示当前索引，索引名匹配不区分大小写。
- 增加普通字段等操作保留已有索引。可能改变索引依赖的 DDL 会清除无法确认的索引信息，重建表采用新定义。
- 对于 MariaDB 和 TiDB 的单条带保护索引新增，已知同名索引存在时保留原定义，并跳过未使用字段的校验。

[MariaDB ALTER TABLE](https://mariadb.com/docs/server/reference/sql-statements/data-definition/alter/alter-table) · [TiDB ADD INDEX](https://docs.pingcap.com/tidb/stable/sql-statement-add-index/)
