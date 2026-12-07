# Navidog 0.58.70

- Custom JDBC and JDBCX can create, edit, and drop ordinary views on PostgreSQL 12+, H2 2.x, and HyperSQL 2.7.x. Saving uses the database's native view statement and checks the catalog and current definition before executing it.
- View deletion uses the existing confirmation dialog with a restrictive DROP statement. H2's navigation separates ordinary views from materialized views and hides their backing tables.

## 中文

- 自定义 JDBC 和 JDBCX 可在 PostgreSQL 12+、H2 2.x 和 HyperSQL 2.7.x 中新建、编辑和删除普通视图。保存会检查目录和原定义，并使用该数据库的原生语句。
- 删除视图复用确认窗口和限制删除语句。H2 导航将普通视图与物化视图区分，并隐藏物化视图的内部存储表。
