# Navidog 0.55.26

- Parse and bind SQL Server `CONTAINSTABLE` and `FREETEXTTABLE` in joins and APPLY. Preserve the searched table and columns, property searches, `LANGUAGE`, and optional rank limits.
- Complete target columns from the searched table and expose `KEY` and `RANK` in the result. Diagnose known missing or ineligible columns, linked-server input and oversized hexadecimal LCIDs.
- Compare 103 cases with Microsoft ScriptDOM and verify 80 formatted and generated statements with that parser. Physical full-text index availability and rankings depend on SQL Server.

## 中文

- 支持 SQL Server 的 `CONTAINSTABLE`、`FREETEXTTABLE` 及 JOIN、APPLY 写法。保留目标表和字段、属性搜索、`LANGUAGE` 及结果条数限制。
- 从搜索目标表补全字段，并在结果作用域提供 `KEY` 和 `RANK`。检查已知缺失或不适合全文索引的字段、链接服务器输入及过长的十六进制 LCID。
- 与微软 ScriptDOM 对照 103 个案例，并用它验证了 80 条格式化和生成的语句。实际全文索引和相关度由 SQL Server 决定。
