# Quesail 0.55.74

## English

- PostgreSQL UNION ALL preaggregation can compute both MIN and MAX of the same field, including grouping keys. Repeated calls share their per-branch aggregate state while preserving output order, types, NULL handling, and empty-input results.
- Eleven PostgreSQL comparisons matched the original result multisets. The three-branch benchmark still reduced Append output from 600,000 rows to 120.

## 简体中文

- PostgreSQL 的 UNION ALL 分支预聚合支持在同一字段上同时计算 MIN 与 MAX，也支持将分组键用作聚合输入。重复调用共享分支聚合状态，并保留结果列顺序、类型、NULL 和空输入行为。
- 十一组 PostgreSQL 实库对照结果一致。三个分支的基准测试中，Append 输出仍从 60 万行降至 120 行。
