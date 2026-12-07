# Quesail 0.54.89

- Model PL/pgSQL assignment, default, condition and return expressions that include a SELECT tail. Preserve FROM, filters, grouping, windows, ordering, limits and locks in generated PostgreSQL.
- Complete tables, aliases, fields, functions and local variables at their positions inside those expressions. Diagnose a known multi-column result and ambiguous variable / column references.
- Verified matching scalar results, NULL behavior and multi-row errors for original, formatted and generated SQL on PostgreSQL.

## 中文

- 完善 PL/pgSQL 的赋值、默认值、条件和返回表达式。生成 SQL 时保留其中的 FROM、筛选、聚合、窗口、排序、分页和行锁。
- 根据光标位置补全表、别名、字段、函数和局部变量。检查已知的多列结果，以及字段和变量名冲突。
- 在 PostgreSQL 实库对比原始、格式化和生成 SQL 的结果、NULL 行为及多行错误。
