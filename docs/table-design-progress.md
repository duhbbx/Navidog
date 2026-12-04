# 表设计接入进度

## 六种数据库的表设计

提交 `66975c12` 接入 KingbaseES、GaussDB、UXDB、Db2 的索引、唯一约束、外键和 CHECK 约束管理，并接入 OceanBase Oracle 模式和 Firebird 的图形化建表、改表。Firebird 同时接入表触发器管理。

| 验收项 | 已验证范围 |
| --- | --- |
| 项目回归 | 本地构建成功，25 个 CTest 测试全部通过 |
| Firebird 5 和 Db2 11.5 | 隔离实例完成建表、改表、删除附属对象、保存后重读和失败回滚 |
| GaussDB | 华为 JDBC 驱动连接 openGauss 5.0.3，完成兼容路径回归。原生华为 GaussDB 实例仍待验证 |
| UXDB | 已在原生实例验证系统目录和索引约束读取。试用实例处于授权降级状态，建表写入待验收 |
| KingbaseES、OceanBase Oracle 模式 | 已有方言、菜单和 SQL 生成回归。原生实例写入待验收 |

## 待接入

- CockroachDB、YugabyteDB 的图形化建表、改表、索引和约束，验证两种数据库的目录差异及多语句 DDL 保存行为。
- ClickHouse、Doris、StarRocks 的原生表引擎、键模型、排序、分区、分布等设计选项。
- Access、Ignite 2/3、IRIS/Caché、Spanner、BigQuery 的图形化表设计。
- 表数据网格写入覆盖继续扩展。达梦、SQL Server、H2、DuckDB、openGauss、Firebird、Db2 等仍待接入。
- 已接入引擎的高级对象继续补齐，包括 Firebird 已有列的自增方式，以及 OceanBase Oracle 模式的分区索引。
