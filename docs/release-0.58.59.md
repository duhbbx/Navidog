# Quesail 0.58.59

- Added Apache Ignite 2 table structure and SQL data exports. Exports verify the source definition again before saving the file.
- Added copies of SQL-created table structures with independent caches and indexes. Data copying requires the Calcite engine and SQL transaction support in both source and destination caches. A failed data copy preserves the new table for inspection.
- Added schema structure export with tables, indexes and views in dependency order. Configure the schema, referenced objects and cluster storage settings before replay.

## 中文

- Apache Ignite 2 支持导出建表与数据脚本。保存文件前会再次核对源表定义。
- SQL 创建的表可以复制结构、缓存设置和索引。复制数据需要 Calcite 引擎，且源表和目标表都要支持 SQL 事务。复制失败时保留新建表，便于核对。
- Schema 结构导出包含表、索引和按依赖排列的视图。重放前需要准备 Schema、被引用的对象和集群存储设置。
