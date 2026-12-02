# Navidog 0.55.14

- Parse and complete H2 EXPLAIN, EXPLAIN PLAN FOR, and EXPLAIN ANALYZE, including the wrapped query or DML statement. Preserve the execution mode in the SQL tree, model, outline, and regenerated SQL.
- Include H2 EXPLAIN ANALYZE writes in the existing query safety review. The Explain action requests an estimated plan without running the wrapped write.
- Show the native H2 plan text in the plan viewer and export it as a text file. Verified on H2 2.3.232.

## 中文

- 支持 H2 的 EXPLAIN、EXPLAIN PLAN FOR 和 EXPLAIN ANALYZE 及内部查询或写入语句的解析和补全。语法树、模型、结构导航及重生成 SQL 均保留执行方式。
- EXPLAIN ANALYZE 中的写入纳入查询安全检查。工具栏的「解释」请求估计计划，原写入语句不会实际执行。
- 在计划视图展示 H2 原生文本，支持导出为文本文件。已在 H2 2.3.232 验证。
