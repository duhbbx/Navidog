# Navidog 0.58.4

- Manage Teradata databases and export SQL structures in dependency order. Export covers tables, views, SQL routines, triggers, macros and native indexes. External libraries and objects that require a dedicated migration stop the export with a diagnostic.
- Edit ordinary persistent tables with a primary key, including eligible query results. Use JDBC transactions for row edits and test-data writes.
- Edit Teradata columns, standard named secondary indexes, named foreign keys and check constraints. Collect statistics on a selected column or refresh existing table statistics.
- Manage SQL scalar functions, SQL stored procedures, triggers, users, roles and explicit grants. Recompile SQL procedures and enable or disable triggers from the navigator.

## 中文

- 新建、删除和清空 Teradata 数据库，按依赖顺序导出表、视图、SQL 例程、触发器、宏及原生索引的结构。需要专用迁移的外部对象会中止导出并提示原因。
- 可编辑有主键的普通持久表及符合条件的查询结果，数据编辑和测试数据写入使用 JDBC 事务。
- 支持编辑列、命名的标准二级索引、外键及检查约束，可收集指定列的统计信息或重收集已有统计。
- 支持管理 SQL 标量函数、SQL 存储过程、触发器、用户、角色及显式授权。导航支持重新编译 SQL 存储过程和启停触发器。

实库验收待核。优先覆盖 JDBC 事务和回滚、复合主键、统计收集、原生约束、结构导出回放、例程调用与账号授权。
