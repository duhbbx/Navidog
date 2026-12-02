# Navidog 0.55.57

## English

- PostgreSQL 19 client-stream COPY supports JSON row output, optional array output, and encoding. The AST and IR retain the format, explicit false values, and option locations.
- Completion uses the transfer direction, selected format, and server version. Formatting and SQL generation preserve the transfer format. PostgreSQL 18 conversion removes an explicitly disabled array option when the remaining format is compatible.
- Validation identifies unsupported input transfers and incompatible output settings. Cross-engine conversion requires a matching transfer protocol.

## 简体中文

- PostgreSQL 19 客户端流式 COPY 可解析逐行 JSON、数组输出和编码选项。AST 和 IR 保留格式、显式关闭的选项和源码位置。
- 补全根据传输方向、输出格式和服务器版本提供候选。格式化和 SQL 生成保留传输格式。向 PostgreSQL 18 转换时，兼容的格式可以去掉显式关闭的数组选项。
- 语义分析识别不兼容的传输方向和选项组合。跨数据库转换需要等效的传输协议。

[PostgreSQL 19 COPY](https://www.postgresql.org/docs/19/sql-copy.html)
