# Navidog 0.57.88

- MonetDB supports declared, IMPRINTS, and ORDERED indexes. The analyzer checks known index columns and access restrictions, and tracks index lifecycle and table access across script transactions. Native checks used MonetDB 11.55.1.
- CnosDB `SHOW` and `DESCRIBE` populate the IR with the native inspection result columns. Tested against a scratch CnosDB 2.4.3.4 instance.
- Adds 74 SQL fixtures for 14,466 total.

## 数据库方言

- MonetDB 支持三类索引、`READ ONLY`／`INSERT ONLY`、索引生命周期、事务隔离、保存点和回滚。
- CnosDB 支持表、库和活跃查询的 `SHOW`，以及表和库的 `DESCRIBE`，保留返回列及已知表名的校验。
