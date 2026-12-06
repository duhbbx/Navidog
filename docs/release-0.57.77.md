# Navidog 0.57.77

- HyperSQL 2.5 and later support typed system-time periods, generated start and end columns, versioning transitions, and historical reads with AS OF, FROM TO, and BETWEEN.
- The script catalog tracks when versioning becomes available, when a renamed boundary remains part of the period, and when dropping a period removes both columns. Query diagnostics cover invalid temporal bounds, explicit writes to generated period values, and missing casts on historical bind parameters.
- Adds 64 SQL fixtures for 13,558 total cases. Native comparisons used embedded HyperSQL 2.7.4. Server catalog synchronization for existing periods and the remaining temporal predicates are pending.

## HSQLDB 方言

- 支持系统版本表、周期列、启用和取消版本控制，以及三种历史读取形式。诊断覆盖周期列写入、历史查询范围、参数类型和别名位置。
- 同一脚本中修改周期或版本控制后，后续 SQL 会按更新后的目录校验。新增 64 条 SQL 用例，累计 13,558 条，并用原生 HSQLDB 2.7.4 对照关键行为。
- 已有表的时态目录同步与其余期间谓词仍待接入。
