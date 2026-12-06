# Navidog 0.58.18

## 中文

- GBase 8s 数据页支持原生目录、分页、筛选和排序。当前库的普通日志事务主键表支持批量修改、回滚、CSV 导入和缓存 SQL 导出。
- GBase 8s 支持视图、物化视图和触发器管理。Oracle 兼容功能使用专用会话。物化视图编辑会先预建副本验证，并核对原定义和依赖。
- GBase 8s 的程序包支持公开成员目录和调用，以及按现有源码重新编译。数据库权限界面支持外部认证用户的访问权限、角色和表授权。

## English

- Browse GBase 8s relations with native paging, filtering, and sorting. Use transactional editing, rollback, CSV import, and cached SQL export for eligible logged tables.
- Manage views, materialized views, and triggers with mode-specific sessions. Materialized-view changes validate a staged definition and check dependencies before replacement.
- Browse public package members, generate calls, and recompile existing package source. Manage database access, role membership, and relation grants.
