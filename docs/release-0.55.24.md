# Navidog 0.55.24

- Support Oracle `AS OF SCN`, `AS OF TIMESTAMP`, and `VERSIONS BETWEEN` in table references, including different snapshots in one join and the combination of a range and a point.
- Complete flashback keywords and snapshot expressions. Bind the six `VERSIONS_*` pseudocolumns only for historical version sources, preserving regular column resolution and wildcard output.
- Diagnose incompatible bounds and write locks. Materialize historical rows through Oracle to preserve snapshot behavior. Replayed 60 formatted and regenerated queries against Oracle AI Database 26ai Free.

## 中文

- 支持 Oracle 表引用的 `AS OF SCN`、`AS OF TIMESTAMP` 和 `VERSIONS BETWEEN`，包括同一连接查询中的多个快照，以及范围和时间点的组合。
- 补全闪回子句和快照表达式。六个 `VERSIONS_*` 伪列只在版本查询来源中生效，保留普通字段的解析和通配符输出。
- 检查不兼容的上下界及写锁。历史数据由 Oracle 按快照读取。在 Oracle AI Database 26ai Free 上对照执行了 60 次格式化和原生 SQL 重新生成结果。
