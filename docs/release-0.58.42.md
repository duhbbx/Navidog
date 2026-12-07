# Navidog 0.58.42

## 中文

- RisingWave 连接可分数据库和 Schema 浏览对象。表、普通视图、物化视图、来源、输出及函数接入对象目录。
- 表数据页和完整的单表查询结果支持单语句写入。更新和删除按原始记录核对，支持本地放弃草稿。
- 表设计支持普通字段、建表主键和普通索引。接入表导入导出、结构转储、批量操作和测试数据生成。
- 用户和权限工作区支持 RisingWave 本地用户及数据库、Schema 和表授权。
- RisingWave 支持只读事务。表和对象写入按原生语句提交，物化视图定义替换需要满足依赖和授权条件。

## English

- Browse RisingWave databases and schemas, including tables, views, materialized views, sources, sinks, and functions.
- Submit one statement from a table data tab or a complete single-table query result. Updates and deletes compare the original row, and local drafts can be discarded.
- Design ordinary columns, creation-time primary keys, and ordinary indexes. Import and export table data, dump structure, run bulk operations, and generate test rows.
- Manage RisingWave local users and grants for databases, schemas, and tables.
- RisingWave transactions support consistent reads. DDL and DML use native statements, and materialized view replacement checks dependencies and grants.
