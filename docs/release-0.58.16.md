# Navidog 0.58.16

## 中文

- Firebird 新增主键目录与数据库属性，补齐普通持久表查询结果的编辑、缓存筛选和 SQL 导出。
- 支持重新编译 Firebird 的函数、存储过程、DML 触发器、包头与包体，并增加函数与程序包的执行授权项。
- Firebird 数据库可导出结构和普通持久表数据。导出采用只读快照，在外键与触发器建立前写入记录，并记录序列和标识列的恢复值。
- KWDB 的缓存结果支持离线 WHERE 筛选。

## English

- Add the Firebird primary-key catalog and database properties, along with cached-row editing, filtering, and SQL export for ordinary persistent tables.
- Recompile stored functions, procedures, DML triggers, package headers, and package bodies. Manage executable privileges on functions and packages.
- Export Firebird database structure and ordinary persistent records from a read-only snapshot. Restore rows before foreign keys and triggers, with recovery values for sequences and identity columns.
- Enable offline WHERE filtering for cached KWDB results.
