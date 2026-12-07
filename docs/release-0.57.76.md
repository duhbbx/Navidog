# Quesail 0.57.76

- Spanner GoogleSQL and PostgreSQL recognize their change stream reader functions, validate standalone query shape and arguments, bind named parameters, and expose the correct result types in local analysis and completion. GoogleSQL preserves nested change-record types and PostgreSQL exposes the function's named JSONB result column.
- Trino and PrestoSQL preserve ROW types through CTEs, derived tables and UNNEST. The binder resolves qualified row members, validates constant one-based positions, and provides member completion and diagnostics after ARRAY or MAP access.
- Adds 108 SQL fixtures. The dialect matrix contains 13,494 cases. Native behavior was checked on the official Spanner emulator 1.5.59, Trino 484, and PrestoSQL 350.

Spanner streaming execution through the query editor and Trino ROW wildcard expansion are pending.

## 数据库方言

- Spanner 两种模式支持在本地编辑器中检查变更流读取语句、绑定命名参数、识别返回列类型，并按模式提供补全。通过官方模拟器验证。
- Trino 和 PrestoSQL 支持 ROW 的命名成员和从 1 开始的常量下标。经过 CTE、派生表、UNNEST 或数组和映射访问后，仍可检查并补全成员。
- 本版新增 108 条 SQL 用例，累计 13,494 条。查询编辑器的 Spanner 流式执行与 Trino 的 ROW 通配符投影仍待接入。

- Databricks SQL 按 Catalog、Schema 和对象展示目录。查询和命令列支持独立作用域及 SQL 脚本块。结构搜索沿用元数据缓存和分批结果发布。
- 表设计支持 Delta 表、主键、外键和检查约束。数据页和单表查询结果通过 JDBC 事务提交修改，提交前核对原始行与目标表身份。
- 表操作包括原生复制、批量操作、CSV 导入、SQL 与 CSV 导出、测试数据生成、权限、数据字典和关系模型。Delta 数据导出读取同一个表版本。
- 普通视图通过 ALTER VIEW 更新查询，物化视图支持新建、替换、刷新和删除。Unity Catalog 下的函数和存储过程支持定义查看、编辑、删除和调用。
- 账号工作台支持查看用户和组、修改 Unity Catalog 授权及管理工作区本地组。表数据事务需要启用 Catalog commits，并使用支持事务的 JDBC 驱动。真实服务验收待核。
