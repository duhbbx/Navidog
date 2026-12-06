# Navidog 0.57.69

- Apache Derby recognizes declared global temporary tables and session schema changes. Local analysis tracks row-retention clauses, resolves qualified temporary tables before same-name physical tables, and restores the physical table binding after the temporary table is dropped.
- Derby analysis checks restrictions on temporary table constraints, generated-column writes, and ALTER TABLE and CREATE INDEX targets. Known schema changes affect later statements and dynamic schema inputs defer unqualified name resolution.
- EDB SPL recognizes autonomous transaction pragmas and transaction control statements. The procedural model and editor outline retain the pragma and its source range, and embedded SQL carries the inherited autonomous scope.
- Added 46 SQL fixtures. Derby behavior was compared with embedded Derby 10.17.1.0. EDB was verified locally against the official grammar. See the [dialect progress tracker](sql-dialect-progress.md).

- Apache Cloudberry 通过协调节点使用数据库与 Schema 目录、搜索、数据页、视图、例程及角色管理。普通堆表的结果编辑经过对象和原始行核对后提交。
- 普通表的定义与复制保留分布策略，物化视图保留增量、日志和分布设置。通过 `NAVIDOG_CLOUDBERRY_PG_DUMP` 配置原生 `pg_dump`，导出使用 `--gp-syntax`。
- 表空间显示各分段目录，创建支持按内容 ID 指定绝对目录。外键页标明 Cloudberry 将外键作为目录声明。
- 调试依赖协调节点上的匹配扩展。各功能经过编译和离线检查，真实数据库验收待核。
