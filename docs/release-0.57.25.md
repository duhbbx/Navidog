# 0.57.25 — 扩展视图管理与物化视图刷新

- 普通视图编辑从 22 种连接扩展到 45 种：补齐 MySQL / PostgreSQL 兼容连接，以及 ClickHouse、Doris、StarRocks、SelectDB、Trino、PrestoSQL、Databend。新建、编辑、删除、查询、属性和视图目录复用完整工作区流程。
- SQL 兼容映射只影响视图 SQL；实际连接保留原驱动和传输设置。原有列别名、视图选项、完整目录名称、MySQL 创建字符集和排序规则随定义保留。
- Doris / StarRocks / SelectDB 使用 ALTER VIEW 修改查询，避免删除重建。列注释保留；视图级注释和 SECURITY 需保持原值，单独修改请使用专用 SQL。
- Databend 从 SHOW CREATE TABLE 的 Create Table 字段读取视图 DDL，并从 DESCRIBE 补回服务器单独保存的列别名，校验返回类型后开放编辑。
- Trino / PrestoSQL 支持 catalog.schema.view 三段名称，保存前校验目标目录。新建移除替换语义，拒绝 IF NOT EXISTS；保存沿用并发冲突检测和失败处理。
- PostgreSQL、PolarDB PostgreSQL、TimescaleDB、Oracle、Trino 提供「刷新物化视图数据」，区别于刷新目录。刷新在后台执行，保留打开标签，并使旧数据页等待重新读取。
- TimescaleDB 普通物化视图新增新建、属性和删除。连续聚合、ClickHouse 特殊视图和已有物化视图的定义迁移不套用普通视图保存方式。

验证包括 45 种连接的能力菜单、定义读取和截断检查、引号与三段目标校验、特殊视图保护、控件和草稿恢复，以及自建临时 PostgreSQL 集群中的兼容驱动保存、授权保留、并发冲突、回滚、物化视图数据刷新。兼容驱动测试使用自建 PostgreSQL 验证共用协议和 SQL 路径，不代表已连接每一种商业服务器进行实测。

完整支持范围和尚未接入专用编辑器的连接见 [视图指南](view-objects.md)。

发布配置构建完成，26 组 CTest 回归全部通过；H2 测试使用自建临时文件库，PostgreSQL 测试使用独立临时集群，SQLite / DuckDB 测试使用临时文件。未连接用户数据库。
