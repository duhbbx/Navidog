# Navidog 0.57.84

- Apache Drill applies session and system quoting settings to subsequent statements, including resumed editor snapshots. The lexer and formatter support backtick, double-quote, and bracket modes.
- Drill file table macros retain options and inline schema definitions in the model. The analyzer binds declared columns and defers other file columns to the engine.
- Adds 56 SQL fixtures for 14,192 total. Native replay used Drill 1.22.0.

## 数据库方言

- Apache Drill 支持会话和系统引号设置，以及跨语句的词法切换。重置会话设置后恢复系统模式。
- 支持文件表函数、内联字段类型和属性。内联结构的诊断映射到原 SQL 的字节范围。外部结构路径由服务端读取。
