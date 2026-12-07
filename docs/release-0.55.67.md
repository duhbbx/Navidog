# Quesail 0.55.67

## English

- PostgreSQL local optimization propagates exact integer ranges and constants across up to six verified inner join inputs. It compares keys by their bound relation and column so unrelated fields stay separate.
- The original restrictions and joins remain in place. Added filters preserve duplicate rows, NULL behavior and output fields.
- On three native tables with 200,000 rows each, both plans returned 21 rows. PostgreSQL's estimated total cost fell from 187.37 to 26.10 for the tested query.

## 简体中文

- PostgreSQL 本地优化可沿最多六个已验证的内连接输入传递整数常量与范围条件。推导使用已绑定的表和字段，相互独立的字段保持各自约束。
- 保留原有条件与连接。新增筛选保留重复行、NULL 行为和输出字段。
- 在三个各有 20 万行的 PostgreSQL 表上，两种计划都返回 21 行。该查询的服务器估计总成本从 187.37 降至 26.10。

[Calcite JoinPushTransitivePredicatesRule](https://calcite.apache.org/javadocAggregate/org/apache/calcite/rel/rules/JoinPushTransitivePredicatesRule.html)
