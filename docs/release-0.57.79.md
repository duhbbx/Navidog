# Navidog 0.57.79

- Trino and PrestoSQL expand ROW expressions and qualified row columns into typed outputs. The compiler binds relation and field qualifiers, validates alias counts, preserves anonymous fields and resolves expanded output aliases and sort positions.
- HyperSQL parses period containment, equality, overlaps, preceding and succeeding predicates. Syntax analysis and the IR preserve both date bounds and the scalar point form. The editor offers operators and in-scope columns.
- HyperSQL catalog refresh reads system versioning and period boundaries through JDBC, then stores the facts in the local SQLite cache. Historic reads and writes to generated boundary columns use verified metadata.
- Adds 103 SQL fixtures for 13,760 total cases. Native probes use Trino 484, PrestoSQL 350 and HyperSQL 2.7.4. Athena-specific ROW behavior and HyperSQL SQL/PSM remain pending.

## 数据库方言

- Trino、PrestoSQL 支持 ROW 表达式和限定列的星号展开，保留输出名、类型及顺序，诊断别名数量和歧义。
- HyperSQL 支持期间包含、相等、重叠、前接和后接，支持 CONTAINS 的单时间点写法及编辑器补全。
- HyperSQL 从 JDBC 读取系统版本状态和边界列，写入本地 SQLite 缓存。历史查询和边界列写入使用已验证的目录。
