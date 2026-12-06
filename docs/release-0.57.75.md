# Navidog 0.57.75

- Apache Derby supports parsing, checking and editing CREATE TRIGGER and DROP TRIGGER. Completion uses the subject table and the declared OLD, NEW, OLD_TABLE and NEW_TABLE aliases. Diagnostics cover read-only transition tables, invalid BEFORE actions and SESSION references.
- Exasol parses PREFERRING in SELECT, UPDATE and DELETE. The editor completes preference operators, partition keys and visible columns. AST and IR preserve grouping and the sources of expressions. The compiler observes connection versions for FROM-less SELECT.
- Added 75 SQL fixtures. Representative Derby cases were checked against Derby 10.17.1.0. Exasol coverage follows its language reference, with service verification pending. See the [dialect progress tracker](sql-dialect-progress.md).

- Snowflake 导航按数据库、Schema 和对象分层，接入数据库与 Schema 的原生创建、删除、级联删除与结构转储。
- 表与查询结果接入分页、原生筛选、排序、CSV 和 INSERT 导出。可写数据页核对表身份和已读行，提交采用独立事务，行数或原值变化时回滚。
- 普通表与混合表按 Snowflake 语法生成字段、约束及索引变更。支持原生表复制、数据导入、数据字典、关系模型、视图与物化视图定义管理。
- SQL 函数、表函数与存储过程按参数签名定位，保存替换时保留授权。账号工作台浏览用户和账号角色，支持成员关系及数据库、Schema 和表权限。
- 混合表、物化视图、索引、约束及目录读取权限取决于 Snowflake 账号版本、区域、Edition 和所选角色。真实服务验收待核。
