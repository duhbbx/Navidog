# Quesail 0.58.43

## 中文

- Materialize 可按数据库和 Schema 浏览、搜索并预览表、视图、物化视图、索引和流式对象。
- 表数据页与完整的单表查询结果支持新增、编辑和删除。修改、删除都在提交语句中核对原值的唯一性。由来源同步的表只读。
- 可设计普通表的字段、注释和 Arrangement 索引，支持复制表、CSV 导入导出、SQL 转储和测试数据生成。现有字段可编辑注释。
- 视图编辑使用原生替换语法。物化视图在替换对象准备就绪后切换，保留原有对象与依赖。
- 支持 SQL 角色和成员关系管理，以及数据库、Schema 和表授权。登录密码和登录状态管理需要自托管环境。

## English

- Browse, search, and preview Materialize tables, views, materialized views, indexes, and streaming objects by database and schema.
- Insert, edit, and delete rows from table data or complete single-table query results. Updates and deletes check that the original values identify exactly one row. Source-backed tables are read-only.
- Design ordinary table columns, comments, and arrangement indexes. Copy tables, import and export CSV, dump SQL, and generate test data. Edit comments on existing columns.
- Edit ordinary views using native replacement syntax. Materialized views switch to a hydrated replacement while preserving the original object and its dependents.
- Manage SQL roles, memberships, and grants on databases, schemas, and tables. Login and password administration require a self-managed deployment.
