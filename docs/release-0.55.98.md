# Quesail 0.55.98

## English

- Push PostgreSQL MIN and MAX into UNION ALL branches when their declared NUMERIC precision and scale match. Keep FILTER, NULL, NaN, output types and visible scale intact.
- Skip branch aggregation when every input is proven to have at most one row per group. In PostgreSQL 18 native verification, 28 result/type/scale comparisons matched. On a 600,000-row fixture Append emitted 120 rows after the rewrite, and estimated total cost changed from 23,274.14 to 20,280.29.

## 简体中文

- PostgreSQL 的 UNION ALL 分支在 NUMERIC 精度和小数位一致时可预聚合 MIN 和 MAX。保留 FILTER、NULL、NaN、输出类型和可见小数位。
- 各分支已证实每组至多一行时跳过预聚合。PostgreSQL 18 的 28 组值、类型和精度对照均一致。60 万行样例中，改写后 Append 输出 120 行，服务器估算成本从 23,274.14 降至 20,280.29。
