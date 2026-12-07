# Quesail 0.55.53

## English

- Oracle NTH_VALUE FROM LAST can now be converted to PostgreSQL when an explicit ROWS frame and a verified primary key give the window a total order.
- Conversion reverses the window's sort direction, NULL placement and frame bounds. The outer query's order and partition keys are preserved. Explicit IGNORE NULLS still requires PostgreSQL 19.
- The conversion report records the frame rewrite. Queries with an unverified order, joined inputs or incompatible frames receive a diagnostic.

## 简体中文

- Oracle 的 NTH_VALUE FROM LAST 可转换为 PostgreSQL。转换要求显式 ROWS 帧，并能通过已校验的主键确认排序顺序。
- 转换反转窗口内排序方向、空值位置和帧边界，保留分区键与外层查询顺序。显式 IGNORE NULLS 仍要求 PostgreSQL 19。
- 转换明细记录窗口帧改写。排序无法验证、输入包含连接或窗口帧不兼容时会给出诊断。

[Oracle NTH_VALUE](https://docs.oracle.com/en/database/oracle/oracle-database/23/sqlrf/NTH_VALUE.html) · [PostgreSQL 19 window functions](https://www.postgresql.org/docs/19/functions-window.html)
