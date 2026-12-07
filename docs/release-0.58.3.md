# Quesail 0.58.3

- Edit Vertica table data and simple, schema-qualified query results. Writes require a native table with an enabled primary key and run in one JDBC transaction.
- Manage Vertica SQL functions and PL/vSQL procedures by signature, with definition and invocation actions.
- Browse Vertica users, roles, memberships and grants. Generate test rows using the existing preview and transaction workflow.
- Read Cassandra and Scylla key markers directly from column metadata.

## 中文

- Vertica 表数据和带 Schema 的简单查询结果支持修改。写入前核对表身份、启用的主键和原始值，通过 JDBC 事务提交整批变更。
- 支持按重载签名新建、查看、修改、删除和调用 SQL 函数与 PL/vSQL 存储过程。
- 支持浏览和管理用户、角色、成员关系及授权。测试数据生成沿用现有预览和事务提交流程。
- Cassandra 和 Scylla 的主键图标直接使用字段目录信息，修复加载字段时的递归读取。

实库验收待核。首轮可覆盖具有启用主键的普通持久表、复合主键、事务回滚、例程重载、角色授予与撤销。
