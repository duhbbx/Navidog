# Navidog 0.55.60

## English

- Local PostgreSQL planning can infer equality and integer range filters on the other input of a verified equijoin. The original conditions and output bindings stay in place.
- Inner joins can infer in both directions. Left and right joins infer toward the null-extended input, preserving unmatched rows and duplicates.
- The rewritten plan joins the baseline in cost selection. The generated SQL exposes the inferred filters for review before execution.

## 简体中文

- PostgreSQL 本地优化可以通过已验证的整数等值连接，在另一输入侧推导等值和范围条件，并保留原条件与输出列绑定。
- 内连接支持双向推导。左、右外连接只向补 NULL 的一侧推导，保留未匹配行和重复行。
- 改写计划和原计划一起参加成本比较。生成的 SQL 显示实际下推的条件，便于执行前检查。

[Apache Calcite JoinPushTransitivePredicatesRule](https://calcite.apache.org/javadocAggregate/org/apache/calcite/rel/rules/JoinPushTransitivePredicatesRule.html)
