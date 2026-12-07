# Quesail 0.58.23

## 中文

- Trino 新增 Catalog 下的 Schema、表与视图操作，支持导出结构、批量维护表和刷新物化视图。实际 DDL 由目标连接器执行。
- Iceberg 数据页支持逐行增删改。完整且可唯一回读的小型查询结果也能编辑，提交时核对原记录、文件及表快照。
- 支持有界 CSV 导入和导出、带类型的缓存 SQL INSERT、离线结果条件筛选、函数参数绑定与编译校验，以及 Catalog 角色和表授权管理。

## English

- Trino adds catalog-scoped schema, table, view, and materialized view operations, including structure export, bulk table operations, and materialized view refresh. DDL availability depends on the selected connector.
- Iceberg data pages and small, verifiable query results support single-row changes with an original row, file, and snapshot check.
- The workbench adds bounded CSV import and export, typed cached INSERT scripts, offline result filtering, bound function calls, function validation, and catalog role and table privilege management.
