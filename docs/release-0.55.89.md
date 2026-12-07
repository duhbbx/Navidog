# Quesail 0.55.89

## English

- Added typed Db2 LUW special registers for statement clocks, current schema and path, isolation, member, server and authorization identifiers. CURRENT TIMESTAMP accepts Db2 precision 0 through 12.
- Added completion and formatting for the supported registers and native generation from the shared IR. Cross-dialect generation reports unresolved clock or session semantics. Verified in compiler tests.

## 简体中文

- 支持 Db2 LUW 的日期时间、当前模式、SQL 路径、隔离级别、成员号、服务器和授权标识等特殊寄存器。CURRENT TIMESTAMP 支持 0 至 12 位小数秒精度。
- 增加补全、格式化、类型推导和原生 SQL 回写。跨方言转换会提示待确认的时钟或会话语义。已通过编译器测试。
