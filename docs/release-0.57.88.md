# Navidog 0.57.88

- MonetDB supports declared, IMPRINTS, and ORDERED indexes. The analyzer checks known index columns and access restrictions, and tracks index lifecycle and table access across script transactions. Native checks used MonetDB 11.55.1.
- CnosDB `SHOW` and `DESCRIBE` populate the IR with the native inspection result columns. Tested against a scratch CnosDB 2.4.3.4 instance.
- Adds 74 SQL fixtures for 14,466 total.

## 数据库方言

- MonetDB 支持三类索引、`READ ONLY`／`INSERT ONLY`、索引生命周期、事务隔离、保存点和回滚。
- CnosDB 支持表、库和活跃查询的 `SHOW`，以及表和库的 `DESCRIBE`，保留返回列及已知表名的校验。

## ScyllaDB

- 新建索引支持全局和本地二级索引。系统按目录顺序取得复合分区键，保存前重新核对分区键和目标字段。
- 目录识别 CDC 日志表及二级索引的内部视图。可以读取和导出日志，数据页依据对象类型提供适用操作。
- 表维护菜单提供表目录检查和行数查询。全表导出及跨表数据搜索通过 `BYPASS CACHE` 减少对服务端缓存的影响。
- 继承 CQL 的对象搜索、缓存结果筛选、条件批次导入、数据生成、转储和关系模型。写入反馈区分已确认的行数与未知的提交状态。

构建和离线检查通过后，对象操作矩阵标记为待核。实际数据库验收仍待执行。
