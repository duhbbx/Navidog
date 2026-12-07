# Quesail 0.55.73

## English

- PostgreSQL local optimization can now compute integer MIN and MAX in up to eight verified UNION ALL branches before combining them. It prunes unused intermediate columns and preserves NULL groups and empty-input results.
- Eight PostgreSQL comparisons matched the original result multisets. In a serial test of three tables with 200,000 rows each, both plans returned 40 rows. Rows leaving Append fell from 600,000 to 120 and the estimated total cost fell from 16,748.00 to 13,754.34.

## 简体中文

- PostgreSQL 本地优化可先在最多八个已验证的 UNION ALL 分支计算整数 MIN 和 MAX，再合并各分支结果。中间计划省去未用字段，并保留 NULL 分组和空输入结果。
- 八组 PostgreSQL 实库对照结果一致。在三个各有 20 万行的表上，两种串行计划均返回 40 行。Append 输出从 60 万行降至 120 行，服务器估计总成本从 16,748.00 降至 13,754.34。

[Calcite AggregateUnionTransposeRule](https://calcite.apache.org/javadocAggregate/org/apache/calcite/rel/rules/AggregateUnionTransposeRule.html)
