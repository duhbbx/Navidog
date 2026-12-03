# Navidog 0.55.45

## English

- PostgreSQL 19 is available in connection version selection and automatic version detection. The SQL CLI accepts `--postgres-major` for version-specific validation.
- PostgreSQL 19 `ON CONFLICT DO SELECT` has a typed conflict action. The editor suggests the action, its four row lock strengths, and `WHERE` and `RETURNING` clauses. The binder checks the required conflict target and the visibility of the existing row, `EXCLUDED`, and `OLD`/`NEW`.
- Formatting keeps `DO SELECT` and its optional lock together. PostgreSQL generation retains the atomic insert-or-select operation. Conversion reports when a target lacks the required concurrency semantics, and optimization uses the PostgreSQL planner for this operation.

## 简体中文

- 连接设置可选择或自动检测 PostgreSQL 19。SQL 命令行增加 `--postgres-major`，可按指定服务器版本校验。
- 为 `ON CONFLICT DO SELECT` 增加类型化的冲突动作。编辑器补全四种行锁、`WHERE` 和 `RETURNING`，语义分析检查冲突目标与 `EXCLUDED`、`OLD`、`NEW` 的可见范围。
- 格式化保留同一行的 `DO SELECT` 和行锁子句。SQL 生成保留原子的插入或返回行为。转换会提示目标服务器所需的并发语义，本地优化交由 PostgreSQL 原生计划处理。

[PostgreSQL 19 INSERT](https://www.postgresql.org/docs/19/sql-insert.html#SQL-ON-CONFLICT)
