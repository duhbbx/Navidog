# Navidog 0.57.43

- TiDB query results can edit eligible cached rows. Navidog checks the cluster, source table, primary key, and original values before writing.
- TiDB table tools use native consistency checks, bound CSV imports, and SQL export that preserves large integers and binary values.
- TiDB supports in-database renames of views and sequences. The table designer reads CHECK enforcement state and uses TiDB DDL for CHECK constraints, foreign keys, and nonclustered primary keys.

This update was built and tested offline. Live verification is pending.

## 简体中文

- TiDB 查询结果支持编辑符合条件的缓存行。提交前核对集群、源表、主键和原始值。
- TiDB 表工具使用原生一致性检查和绑定参数的 CSV 导入，SQL 导出保留大整数和二进制值。
- TiDB 支持同库重命名视图与序列。表设计器读取检查约束的生效状态，并使用 TiDB 原生语句管理检查约束、外键和非聚集主键。

此次更新完成了构建与离线检查，实库验证待核。

[TiDB constraints](https://docs.pingcap.com/tidb/stable/constraints/) · [TiDB table identity](https://docs.pingcap.com/tidb/stable/information-schema-tables/) · [TiDB table integrity checks](https://docs.pingcap.com/tidb/stable/sql-statement-admin-check-table-index/)
