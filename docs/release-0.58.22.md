# Navidog 0.58.22

## 中文

- Amazon Redshift 支持当前数据库中的 Schema 查询、分页、筛选、排序和导入导出。永久表的数据编辑会锁定目标表并逐行核对，遇到重复键或意外行数时回滚整批修改。
- 支持普通视图定义管理，原生物化视图的新建、删除、刷新及自动刷新设置。
- SQL UDF 和 PL/pgSQL 过程支持参数绑定调用。增加用户、角色和对象授权管理。

## English

- Use schema-aware queries, paging, filtering, sorting, import, and export in Amazon Redshift. Edits to eligible permanent tables verify rows under a table lock and roll back the batch on ambiguous matches.
- Manage regular views and create, drop, refresh, or configure automatic refresh for native materialized views.
- Call SQL UDFs and PL/pgSQL procedures with bound parameters. Manage users, roles, and object grants.
