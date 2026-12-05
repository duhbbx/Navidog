# Navidog 0.57.54

## PostgreSQL

- 用户数据库的级联删除使用 PostgreSQL 原生 DROP DATABASE。确认后可删除数据库及其中的对象，服务器处理仍在使用的连接。
- 表空间属性显示总占用、当前数据库关联对象的主文件路径及主存储大小。普通索引可迁移到有权限的表空间。
- 物化视图可查看创建脚本、索引、注释及授权。符合条件的视图可在事务内重建，保留索引存储位置、授权、所有者和注释。存在外部依赖时回滚。
- SQL 和 PL/pgSQL 的函数、存储过程及触发函数可以调用服务器校验器验证定义。例程调用及辅助调试使用带精确参数类型的 SQL，断点调试依赖 pldbgapi 和 PL/pgSQL。
- 表数据页提供结果区数据工具及带标识列的 SQL 导出。适用的单表查询支持编辑缓存行、离线 WHERE 和带来源会话日期设置的精确类型 INSERT。

本版使用构建及离线模拟验证。不同服务器版本、角色权限、扩展行为和实库重建待核。

参考 [PostgreSQL 物化视图](https://www.postgresql.org/docs/current/rules-materializedviews.html) 和 [PL/pgSQL 调试扩展](https://github.com/EnterpriseDB/pldebugger)。
