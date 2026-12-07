# Quesail 0.54.83

- PostgreSQL `CREATE INDEX` preserves concurrent builds, ONLY and explicit descendants, collations, operator classes and their parameters, INCLUDE, null equality, storage parameters, tablespaces and predicates in the AST, IR and generated SQL.
- Completion lists tables and materialized views at the index target. Index key and predicate expressions use the indexed relation's fields. Key slots also offer scalar functions compatible with known index restrictions.
- Current catalog metadata detects a missing index target, a missing included field and an incompatible key collation. Concurrent creation carries the PostgreSQL transaction restriction in the IR.
- Verified seven native PostgreSQL index forms by comparing catalog definitions after running the original, formatted and generated SQL.

## 中文

- PostgreSQL 索引定义支持 `CONCURRENTLY`、`ONLY`、排序规则、操作符类及参数、`INCLUDE`、空值判等、存储参数、表空间和部分索引条件。
- 索引目标位置提示表和物化视图。索引键、附加字段和条件表达式使用目标对象的字段元数据，并按位置提示可用函数。
- 可用元数据参与检查目标对象、附加字段、键的排序规则。并发建索引的事务限制写入统一 IR。
