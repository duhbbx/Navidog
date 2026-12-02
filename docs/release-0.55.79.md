# Navidog 0.55.79

## English

- Oracle 26ai supports GROUP BY ALL in SQL parsing, formatting, completion, and semantic checks. The compiler derives whole eligible SELECT expressions and preserves the difference between literals, computed group keys, aggregates, and analytic expressions.
- Conversion expands proven keys for older Oracle versions and PostgreSQL. Twelve live comparisons matched Oracle results, including empty input, NULL groups, repeated expressions, and analytic projections.

## 简体中文

- Oracle 26ai 增加 GROUP BY ALL 的解析、格式化、补全和语义检查。编译器按完整 SELECT 表达式推导分组键，区分字面量、计算表达式、聚合和分析函数。
- 转换到旧版 Oracle 或 PostgreSQL 时会展开已验证的分组键。十二组实库对照结果与 Oracle 一致，覆盖空输入、NULL 分组、重复表达式和分析函数。

[Oracle SELECT and GROUP BY ALL](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/SELECT.html)
