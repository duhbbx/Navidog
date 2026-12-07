# Quesail 0.55.81

## English

- PostgreSQL UNION ALL preaggregation supports SUM(bigint) alongside MIN, MAX, and COUNT. Per-branch sums use the native numeric accumulator and preserve the numeric result type, NULL groups, and empty input.
- Eight live PostgreSQL comparisons matched, including totals outside the bigint range and cancellation across branches. In the serial 600,000-row mixed aggregate benchmark, Append emitted 120 rows and estimated total cost fell from 20,275.64 to 17,279.59.

## 简体中文

- PostgreSQL 的 UNION ALL 分支预聚合增加 SUM(bigint)，可与 MIN、MAX、COUNT 混用。分支和使用原生 numeric 精确累加，保留结果类型、NULL 分组和空输入行为。
- 八组 PostgreSQL 实库对照结果一致，覆盖总和超出 bigint 和正负值跨分支抵消。60 万行的串行混合聚合测试中，Append 输出降到 120 行，估计总成本从 20,275.64 降到 17,279.59。
