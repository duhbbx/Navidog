# Quesail 0.55.82

## English

- PostgreSQL UNION ALL preaggregation supports AVG(bigint) and shares its SUM and non-NULL COUNT states with other projections. Native numeric division preserves result precision and NULL behavior.
- Nine live comparisons matched values, result types, and numeric scale, including repeating decimals, uneven branches, extreme integers, and empty inputs. In the serial 600,000-row benchmark, Append emitted 120 rows and estimated cost fell from 20,276.14 to 17,281.39.

## 简体中文

- PostgreSQL 的 UNION ALL 分支预聚合增加 AVG(bigint)，并与其他结果列共享 SUM 和非空 COUNT 状态。原生 numeric 除法保留结果精度和 NULL 行为。
- 九组实库对照的数值、类型和小数位数一致，覆盖循环小数、大小不一的分支、极值和空输入。60 万行串行测试中，Append 输出降到 120 行，估计总成本从 20,276.14 降到 17,281.39。
