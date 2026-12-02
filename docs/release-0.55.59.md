# Navidog 0.55.59

## English

- MySQL and MariaDB ALTER TABLE model ALGORITHM and LOCK independently of schema changes. SQL generation preserves repeated options in order, and validation uses the final value of each option.
- Completion and validation use the engine and release. MySQL 8.0.12 enables INSTANT. MariaDB supports NOCOPY from the 10.3 series and COPY with LOCK=NONE from 11.2. MySQL INSTANT requires the default lock.
- Formatting keeps the original directive order. Same-dialect conversion validates the target version and preserves the options. Cross-dialect conversion requires an explicit storage and locking policy.

## 简体中文

- MySQL 和 MariaDB 的 ALTER TABLE 保留 ALGORITHM 和 LOCK，并与列、索引和分区变更分别建模。重复选项按原顺序生成，语义校验使用各选项的最后一个值。
- 补全和诊断区分数据库与版本。MySQL 8.0.12 支持 INSTANT，且要求默认锁。MariaDB 10.3 系列支持 NOCOPY，11.2 起支持部分变更使用 COPY 与 LOCK=NONE。
- 格式化保留原选项顺序。同方言转换按目标版本校验。跨方言转换需要明确的存储和锁策略。

[MySQL ALTER TABLE](https://dev.mysql.com/doc/refman/8.4/en/alter-table.html) · [MariaDB ALTER TABLE](https://mariadb.com/docs/server/reference/sql-statements/data-definition/alter/alter-table)
