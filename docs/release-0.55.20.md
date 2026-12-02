# Navidog 0.55.20

- Parse Oracle OFFSET/FETCH scalar expressions and preserve the PERCENT unit and WITH TIES in the AST, model, and generated Oracle SQL.
- Bind pagination expressions without current or outer row columns. Allow independent scalar subqueries, CTEs, and bind values. Complete pagination keywords and numeric functions in the editor.
- Check Oracle 12c availability and known incompatible result types. Apply detailed SQL Server full-text target type checks after type inference.
- Re-run 29 Oracle statements before and after formatting and canonical SQL generation on Oracle 26ai Free. Cross-dialect conversion and local plans retain a boundary for Oracle-specific percentage semantics.

## 中文

- 支持 Oracle OFFSET/FETCH 的标量表达式，在语法树、模型及生成的 Oracle SQL 中保留 PERCENT 和 WITH TIES。
- 分页表达式支持绑定值、独立标量子查询和 CTE，并隔离当前及外层行字段。编辑器按各个子句补全关键字和数值函数。
- 检查 Oracle 12c 版本要求及已知的不兼容类型。SQL Server 全文搜索可在类型推导后检查目标列。
- 在 Oracle 26ai Free 上对照 29 条语句格式化和生成 SQL 前后的运行结果。跨方言转换及本地执行计划保留百分比分页的语义限制。
