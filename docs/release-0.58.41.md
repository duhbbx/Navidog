# Navidog 0.58.41

## 中文

- Spanner PostgreSQL 连接支持按 Schema 浏览、搜索和导出结构，新增和删除用户 Schema。
- 表数据页支持分页、筛选、排序、提交及回滚。编辑完整的单表查询结果时会保留主键核对。
- 表设计、普通视图、索引与缓存 SQL 导出使用 Spanner PostgreSQL 方言。角色通过数据库角色目录管理。
- Schema、视图、序列操作遵循 Spanner 的对象依赖限制。云身份仍由 IAM 管理。

## English

- Browse and search Spanner PostgreSQL objects by schema. Export schema structure and create or drop user schemas.
- Page, filter, sort, and edit table data with transactional submission and rollback. Cached single-table result editing checks primary keys.
- Use Spanner PostgreSQL syntax for table design, views, indexes, and cached SQL export. Manage database roles from the account workspace.
- Schema, view, and sequence operations follow Spanner dependency rules. Google Cloud IAM manages cloud identities.
