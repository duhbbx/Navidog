# Quesail 0.56.3

## 中文

- 支持 Oracle 23ai 联表 DELETE 的 FROM 和 USING 写法。编译器区分删除目标与匹配来源，编辑器支持子句、表和列补全，格式化单独排版来源子句。
- 支持 PostgreSQL 和 Oracle 联表 DELETE 之间的转换，以及转换为 MySQL、SQL Server 的单目标 JOIN DELETE。转换报告说明目标与来源的改写。返回行、显式继承和需要额外改写的查询会给出诊断。

## English

- Support FROM and USING in Oracle 23ai direct-join DELETE. The compiler binds the writable target separately from read sources. The editor completes clauses, tables, and columns, and formatting moves the source clause onto its own line.
- Translate supported joined DELETE statements between PostgreSQL and Oracle or into single-target JOIN DELETE on MySQL and SQL Server. The conversion report describes the target/source rewrite. Returning rows, explicit inheritance, and queries that require additional rewrites produce diagnostics.
