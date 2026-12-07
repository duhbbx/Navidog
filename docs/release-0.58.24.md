# Quesail 0.58.24

## 中文

- PrestoSQL 350 的表数据页支持分页、字段条件、排序和缓存导出。可写表支持逐行新增并支持从 Hive ACID 表按原值和文件校验后删除。
- 接入 Catalog 与 Schema 目录、表工具、原生视图和 Iceberg 物化视图管理、内置函数签名和调用 SQL、Catalog 角色及授权。建表与数据转储保留三段式名称和可导出的标量类型。
- PrestoSQL 350 没有通用 UPDATE、用户自定义函数与存储过程 DDL。物化视图的逻辑定义可导出，替换定义需核对存储属性和原授权。

## English

- PrestoSQL 350 data pages support pagination, typed filters, sorting, and cached exports. Writable tables support single row inserts and Hive ACID tables support deletion guarded by the original row and file.
- The workbench adds catalog and schema operations, table tools, views and Iceberg materializations, built-in function signatures and call SQL, and catalog roles and privileges.
- The 350 protocol has no general UPDATE or user-defined routine DDL. Materialized view export captures the logical query. Replacing a materialization requires preserving its storage properties and grants.
