# Quesail 0.57.82

- Teradata CREATE TABLE AS now binds source tables and queries, retaining projected column names and types, data and statistics copying, primary indexes, and temporary-table commit policy.
- MonetDB supports U& strings, escaped identifiers, UESCAPE, and continued strings. Decoded identifiers participate in catalog lookup, and formatting retains the original source spelling.
- Adds 79 SQL fixtures for 14,035 total. MonetDB 11.55.1 supplied native reference results. Teradata CTAS was checked against its documentation and local tests.

## 数据库方言

- Teradata CTAS 可绑定源表或查询，在脚本后续语句中识别生成的字段，并检查复制统计信息、临时表范围和主索引。
- MonetDB 支持 Unicode 文字、转义后的表名和字段名、自定义转义符以及字符串续段。格式化保留原写法。

## 星环 Inceptor

- 接入数据库、表与字段目录，支持 Inceptor 原生字段与约束语法、TORC 分桶表、查询及表数据工具。
- 支持按存储格式维护字段和管理 Hyperbase、Hyperdrive 全局索引。TORC 表保留原名以保护事务信息。
- 支持事务表批量写入，提交前核对原始记录和表身份。普通文件表仍可读取和导出。
- 接入视图、物化视图及用户角色管理。物化视图可重建，并可设置原生刷新和改写策略。
- 接入 PL/SQL 函数、过程和程序包的源码重编译及对象搜索。数据库结构导出包含例程、序列和程序包原生定义。
- 通过构建与离线检查。实际服务器、权限和表提供方组合待核。

## References

- [Inceptor 表定义](https://www.transwarp.cn/doc/inceptor/9.5/developer-guide--sql-reference--sql-reference-ddl--ddl-tables)
- [Inceptor 视图](https://www.transwarp.cn/doc/inceptor/9.5/developer-guide--sql-reference--sql-reference-ddl--ddl-views)
- [Inceptor 事务控制](https://www.transwarp.cn/doc/inceptor/9.3.3/sql-language-reference--transaction)
- [Inceptor 角色与权限](https://www.transwarp.cn/doc/inceptor/9.5/developer-guide--manage-permission-and-resource--manage-dcl--sql-manage-role-and-permission)
- [Inceptor Oracle 兼容范围](https://www.transwarp.cn/doc/inceptor/9.5/appendix--oracle-compatibility)
- [Inceptor 全局索引语法](https://community.transwarp.cn/article/1122)
