# Quesail 0.55.99

## English

- Convert standalone CREATE SEQUENCE between PostgreSQL, Oracle and SQL Server when start, increment, minimum and maximum fit signed 64-bit bounds and sequence allocation is configured one value at a time. Preserve cycle policy and describe the translated cache clause. SQL Server 2008 and engine-specific cache defaults are rejected.
- Sequence completion offers clauses valid for the current dialect. SQL formatting capitalizes contextual sequence keywords.
- PostgreSQL 18 and Oracle 23 matched eight directional tests for ascending and descending sequences, cycling and exhaustion. SQL Server was checked against its syntax and conversion tests.

## 简体中文

- 支持 PostgreSQL、Oracle 和 SQL Server 之间转换独立的 CREATE SEQUENCE。起始值、步长和边界须在有符号 64 位范围内，并采用单值分配。保留循环策略并列出缓存选项变更，拒绝 SQL Server 2008 和含义随引擎变化的默认缓存。
- 按方言补全序列选项，格式化识别序列专用关键字。
- PostgreSQL 18 与 Oracle 23 的 8 组双向实库对照覆盖递增、递减、循环和耗尽。SQL Server 通过语法及转换测试。
