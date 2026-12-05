# Navidog 0.57.55

## TimescaleDB

- 左侧目录单独浏览超表、分块和连续聚合。超表可通过表设计器选择时间字段、分块间隔和表空间。复制超表保留分区维度和附加表空间。
- 连续聚合支持新建、查看定义和数据、删除、全范围刷新以及切换实时聚合。普通物化视图可在事务内重建。
- 通过 pg_dump 转储数据库、Schema 或表。整库转储保留 TimescaleDB 的扩展元数据，使用相同扩展版本和原生恢复流程。Schema 与单表转储使用同一快照，连续聚合在目标库重建定义，历史物化结果和策略可通过整库转储恢复。
- 表空间可查看关联文件、大小并迁移普通表和索引。关联多个表空间的超表按各自空间和分块管理。
- 表数据页提供结构、属性和数据工具。符合条件的单表查询支持编辑缓存、离线 WHERE 和 SQL INSERT 导出。
- 使用 PostgreSQL 原生例程签名完成参数调用和定义校验。PL/pgSQL 断点调试依赖目标数据库安装 pldbgapi。

本版使用构建及离线模拟验证。服务端行为、不同 TimescaleDB 版本和实库恢复待核。

参考 [TimescaleDB 超表](https://www.tigerdata.com/docs/learn/hypertables/creating-and-configuring-hypertables) 和 [原生恢复流程](https://www.tigerdata.com/docs/reference/timescaledb/administration)。
