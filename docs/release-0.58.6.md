# Navidog 0.58.6

- Edit GBase 8a EXPRESS table data and eligible query results with an enforced global HASH primary key and standard cluster transactions.
- Manage primary keys and generate test records using native GBase 8a DDL and transactions.
- Manage logins, roles, memberships, and direct table grants. Create, edit, enable, disable, and drop scheduled events.
- Browse trigger metadata when the server exposes definitions in its catalog.
- Export GBase 8a database structures as SQL. Restore scheduled events disabled for review.

## 中文

- 按 GBase 8a 原生全局 HASH 主键和标准事务配置开放 EXPRESS 表及查询结果的数据编辑。
- 支持新建、替换、删除主键和生成测试数据。
- 支持用户、用户组、成员资格及表的直接授权，支持新建、编辑、启停和删除调度事件。
- 服务端目录返回触发器后，可查看触发器元数据和定义。
- 支持导出数据库结构 SQL。调度事件以停用状态恢复，核对计划后可启用。

实库验收待核。重点覆盖不同集群事务配置、主键替换恢复、定时事件的所有者和运行计划、表空间路径及 SQL 重放。
