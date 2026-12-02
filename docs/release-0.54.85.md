# Navidog 0.54.85

- PostgreSQL aggregate argument lists support `ORDER BY` with multiple expressions, directions, explicit NULL placement and collations. The compiler distinguishes actual arguments from ordering expressions for binding and type inference.
- Order expressions use the aggregate input scope for column, table and function completion, including nested subqueries, filters and PL/pgSQL array iteration.
- Validation covers known scalar and window incompatibilities, aggregate arity, and mismatched `DISTINCT` ordering expressions. Native ordered aggregate semantics are preserved in same-dialect output.
- The local optimizer delegates these ordered aggregates to PostgreSQL. Conversion to another database requires equivalent ordering semantics.
- Nine native PostgreSQL queries and one routine produced the same results before formatting, after formatting and after regeneration.

## 中文

- PostgreSQL 普通聚合函数内部支持 `ORDER BY` 多键、排序方向、空值顺序和排序规则。实际函数参数和排序表达式分别参与绑定与类型推导。
- 聚合排序键、嵌套子查询、`FILTER` 和过程体表达式按各自作用域提示表、字段和函数。
- 检查聚合参数数量、`DISTINCT` 排序键约束和窗口搭配。格式化与同方言生成保留聚合输入顺序。
