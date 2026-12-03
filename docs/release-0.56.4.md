# Navidog 0.56.4

## 中文

- PostgreSQL 的分组键能证明每组只有一行时，本地优化可把定精度 NUMERIC 的 MIN、MAX 和 SUM 改写为标量投影。生成的 SQL 保留聚合结果类型、小数位、NULL 和 NaN。
- Calcite 规则对照工具从构建配置读取 Navidog 版本，清单仍按部分对应实现标注。

## English

- When PostgreSQL grouping keys prove each group contains one row, the optimizer can replace bounded NUMERIC MIN, MAX, and SUM with scalar projections. Generated SQL preserves result types, scale, NULL, and NaN.
- The Calcite rule inventory reads the Navidog version from the build configuration. It continues to report partial native analogues.
