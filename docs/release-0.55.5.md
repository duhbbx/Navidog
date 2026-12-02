# Navidog 0.55.5

- Apache Doris supports `SELECT * EXCEPT (…)` with qualified column names. Diagnostics resolve each exclusion against the query’s relations, and completion offers qualifiers for ambiguous names.
- YugabyteDB secondary indexes support composite hash groups, `NONCONCURRENTLY`, and range split points through `SPLIT AT VALUES`. The compiler records split points and special bounds in AST and IR. It checks the index’s sharding mode, split-point width, and explicit null bounds.

## 简体中文

- Apache Doris 支持 `SELECT * EXCEPT (…)` 及带表限定名的排除列。检查会按查询作用域识别未知列和同名歧义，补全会为同名列提供表限定名。
- YugabyteDB 二级索引支持组合哈希键、`NONCONCURRENTLY` 和 `SPLIT AT VALUES` 范围分片。AST 和 IR 会记录分片边界及特殊值，检查覆盖索引分片类型、边界列数和显式 NULL。
