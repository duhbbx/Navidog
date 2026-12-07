# Quesail 0.55.92

## English

- PostgreSQL UNION ALL branch aggregation now preserves verified FILTER predicates on MIN, MAX, COUNT, SUM and AVG. Equal predicates share the same partial accumulators, while distinct predicates keep independent states.
- Verified 28 native PostgreSQL 18 cases for nullable predicates, empty and filtered-out groups, numeric scale, NaN and exact result types. In a single-worker 600,000-row benchmark, rows leaving Append dropped from 600,000 to 120 and server estimated cost dropped from 26,274.14 to 23,280.89.

## 简体中文

- PostgreSQL 的 UNION ALL 分支可提前执行带 FILTER 的 MIN、MAX、COUNT、SUM 和 AVG。相同输入和条件复用累加状态，不同条件各自计算。
- PostgreSQL 18 实库验证了 28 个用例，涵盖 NULL、空输入、过滤后为空的小组、NaN、小数结果精度及类型。60 万行单进程样例中，Append 输出从 600,000 行降到 120 行，数据库估计成本从 26,274.14 降到 23,280.89。
