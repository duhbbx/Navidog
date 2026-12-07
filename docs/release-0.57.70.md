# Quesail 0.57.70

- Spanner PostgreSQL supports creating, altering, and dropping change streams. The typed model records tracked relations, key-only tracking, and filter options. Local analysis detects missing tables and columns and rejects changes that would drop a tracked relation or column.
- When editing a Spanner change stream, Quesail suggests tables, eligible columns, existing stream names, and configuration options. Common statements were checked against Spanner Emulator 1.5.59. For retention limits, Quesail follows the managed service range of 24 hours to 30 days. The emulator allows up to 7 days.
- Derby supports `FOR UPDATE OF`, `FOR READ ONLY`, `FOR FETCH ONLY`, and query-level isolation. Analysis checks whether the query shape permits updates and resolves physical column names for completion. Positioned writes retain cursors named through JDBC. Local acceptance and rejection were checked against Derby 10.17.1.0.
- Added 77 SQL fixtures. See the [dialect progress tracker](sql-dialect-progress.md).

- 南大通用 GBase 8c 使用原生连接读取数据库与 Schema 目录、表与字段、例程、视图、物化视图、表空间和账号信息。建库可选择 SQL 兼容模式。普通表支持事务编辑，保存时核对目录身份和原始行。
- 表空间支持相对目录、容量上限和规划器参数。导出可通过 `QUESAIL_GBASE8C_GS_DUMP` 指定与服务端配套的 `gs_dump`。
- 包头和包体通过事务内重放保存定义验证编译，完成验证即回滚。支持查看公开包成员和例程参数。
- 本轮使用编译和离线检查验证，真实数据库验收待核。
