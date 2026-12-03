# Navidog 0.56.2

## 中文

- PostgreSQL 本地优化新增定精度 NUMERIC 单列 MIN/MAX 的有序首行候选，有可用索引时纳入代价比较。
- 生成的 SQL 保留原聚合的输出类型和小数位，以及 NaN、全 NULL 和空表的结果。联邦本地解释器维持原有数值验证策略。

## English

- Add an ordered single-row alternative for PostgreSQL MIN/MAX over a bounded NUMERIC column. The local cost planner considers an eligible ordered index when available.
- Generated SQL preserves the aggregate output type and scale, including results for NaN, all-NULL input, and empty tables. The federated interpreter retains its existing value validation.
