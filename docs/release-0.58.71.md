# Navidog 0.58.71

- Custom JDBC and JDBCX support materialized view creation, definition editing, and restrictive deletion on PostgreSQL 12+. Definition editing uses the PostgreSQL transaction workflow that verifies the original definition, dependencies, indexes, owner, and grants.
- Restored custom JDBC table drafts keep the original field metadata and SQL dialect. Saving still verifies the server definition.

## 中文

- 自定义 JDBC 和 JDBCX 支持在 PostgreSQL 12+ 中新建、编辑定义并限制删除物化视图。编辑复用 PostgreSQL 的事务工作流，核对原定义、依赖、索引、所有者和授权。
- 恢复自定义 JDBC 表设计草稿时保留原字段信息与 SQL 方言，保存时仍会重新核对服务器定义。
