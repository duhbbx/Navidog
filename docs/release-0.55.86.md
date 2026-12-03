# Navidog 0.55.86

## English

- Preaggregate PostgreSQL SUM, AVG and COUNT over UNION ALL branches with matching, declared numeric precision and scale. The branch rewrite shares exact numeric SUM and non-null COUNT state between compatible aggregates.
- Output names, types, scales, NULL results and PostgreSQL NaN behavior matched the original query in 28 native PostgreSQL cases. The rule leaves mismatched or unconstrained numeric types and DISTINCT aggregates unchanged.
- On a three-branch, 600,000-row PostgreSQL fixture, the rewrite reduced rows leaving Append to 120. Server estimated total cost changed from 18,774.14 to 15,779.69.

## 简体中文

- PostgreSQL 各 UNION ALL 分支在声明的小数精度和小数位数一致时，可以提前计算 SUM、AVG 和 COUNT，并在分支间复用精确总和与非空计数。
- 28 组 PostgreSQL 实库对照确认输出名称、类型、小数位数、NULL 和 NaN 行为一致。精度不一致、无声明精度或使用 DISTINCT 的情况保留原查询。
- PostgreSQL 三个分支共 60 万行的样例中，Append 输出降到 120 行。数据库估算总成本从 18,774.14 降到 15,779.69。
