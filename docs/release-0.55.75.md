# Quesail 0.55.75

## English

- PostgreSQL UNION ALL preaggregation supports COUNT(*) and COUNT on signed integer columns alongside MIN and MAX. It adds the branch counts exactly and converts the result back to bigint.
- Seven additional PostgreSQL comparisons matched the result multiset, column names, and types. They cover duplicates, NULLs, empty branches, and empty grouped and ungrouped results. In the serial mixed-aggregate benchmark, Append emitted 120 rows down from 600,000. Estimated total cost fell from 19,748.00 to 16,756.44.

## 简体中文

- PostgreSQL 的 UNION ALL 分支预聚合增加 COUNT(*) 和有符号整数字段的 COUNT，可与 MIN、MAX 一起计算。各分支计数精确相加，最终恢复为 bigint。
- 七组 PostgreSQL 实库对照的结果、列名和列类型一致，覆盖重复行、NULL、空分支以及有分组和无分组的空输入。串行混合聚合测试中，Append 输出从 60 万行降至 120 行，估计总成本从 19,748.00 降至 16,756.44。
