# Quesail 0.58.11

- Browse QuestDB tables, views, materialized views, columns and indexes. Use native metadata in object search, table properties, the SQL console and the table data workspace.
- Design tables with designated timestamps, partitions, WAL, deduplication keys and SYMBOL bitmap indexes. Create regular views and materialized views, edit regular views and materialized-view refresh settings, and refresh materialized results.
- Page, filter, sort and export data. Insert records into tables with deduplication disabled. Edit one full row from eligible non-WAL tables with a check against the original values and duplicate matches.
- Copy tables, import CSV, export replayable SQL, generate test data and perform bulk truncate or drop. QuestDB Enterprise supports browsing users and groups and managing grants.

## 中文

- 支持浏览 QuestDB 表、视图、物化视图、字段和索引。对象搜索、表属性、SQL 命令行与表数据页接入原生目录。
- 表设计支持指定时间戳、分区、WAL、去重键及 SYMBOL 位图索引。支持创建普通视图和物化视图，修改普通视图及物化视图刷新策略，并刷新物化结果。
- 表数据支持分页、筛选、排序和导出。可向未启用去重的表新增记录。符合条件的非 WAL 表支持单行编辑，提交会核对原始数据和重复记录。
- 支持复制表、导入 CSV、导出可回放 SQL、生成测试数据，以及批量清空或删除表。QuestDB Enterprise 支持查看用户和用户组并管理授权。

验收状态为待核。权限管理需要 Enterprise 及相应权限。不同服务器版本支持的视图、字段类型和索引语法以实际服务器为准。
