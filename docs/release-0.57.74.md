# Quesail 0.57.74

- Redshift binds relation identifiers and SUPER attribute paths using the active session configuration. The compiler retains SET, SET LOCAL, RESET, and SHOW settings and tracks setting changes across transactions and savepoints.
- Spanner GoogleSQL and PostgreSQL scripts track dependencies among views, tables, and referenced columns. Diagnostics identify conflicting DROP and RENAME statements, cycles, and incompatible changes to directly projected columns. This release checks definitions available within the script.
- Added 70 SQL fixtures. Spanner behavior was checked against emulator 1.5.59. Redshift coverage follows the AWS language reference, with service verification pending. See the [dialect progress tracker](sql-dialect-progress.md).

- Amazon DocumentDB 接入受支持的数据库、集合、索引和文档操作。创建数据库时创建首个集合，删除操作使用原生 `dropDatabase`。目录可查看集合、主键与索引属性。
- 普通索引可按支持版本修改 TTL 或可见性。数据库和集合的查询、对象搜索、缓存文档筛选及 BSON 归档复用 MongoDB 功能。
- 用户和角色命令使用 `admin`。管理入口使用 Amazon DocumentDB 支持的 BSON 命令和服务端授权。BSON 导出保留 TLS 配置并关闭重试写入。
- 本轮通过构建与离线检查验证。真实集群、TLS、权限与索引选项变更待核。
