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

## CockroachDB 和 YugabyteDB

新增图形化建表、改表、普通索引、唯一约束、外键和 CHECK 约束。对象目录可进入对应的编辑页，保存后重新读取服务端结构。保留 CockroachDB 的隐式主键处理和 YugabyteDB 的现有主键存储布局。

两种引擎的保存按独立语句执行。单独替换索引或约束时，先创建并验证替代对象，再切换名称。部分 DDL 已提交时，设计器会标记需要重新读取，并刷新对象目录。CockroachDB 的唯一索引删除在单独事务内核对外键依赖。

CockroachDB 的部分高级属性和 YugabyteDB 的范围分片索引保留原定义。表的节点布局、分片和现有 YugabyteDB 主键重建仍通过 SQL 管理。

| 实例 | 已验证范围 |
| --- | --- |
| CockroachDB 25.2.3 | 建表、主键录入、普通索引与约束修改和删除、失败后保留原索引、部分提交后重读、保留含存储列的高级索引。另验证隐式主键转换为显式主键时保留原数据 |
| YugabyteDB YSQL 2026.1.3.0 | 建表、普通索引与约束修改和删除、失败后保留原索引、部分提交后重读、保护已有的范围分片索引 |

本地构建成功。并行 CTest 中 24 项通过，UI 套件触及 120 秒上限。UI 单独复跑用时 90.39 秒并通过。另验证 CockroachDB 会阻止删除已被外键引用的唯一约束。

[CockroachDB 在线结构修改](https://www.cockroachlabs.com/docs/stable/online-schema-changes) · [YugabyteDB 事务化 DDL](https://docs.yugabyte.com/stable/explore/transactions/transactional-ddl/)

## 待接入
- ClickHouse、Doris、StarRocks 的原生表引擎、键模型、排序、分区、分布等设计选项。
- Access、Ignite 2/3、IRIS/Caché、Spanner、BigQuery 的图形化表设计。
- 表数据网格写入覆盖继续扩展。达梦、SQL Server、H2、DuckDB、openGauss、Firebird、Db2 等仍待接入。
- 已接入引擎的高级对象继续补齐，包括 Firebird 已有列的自增方式，以及 OceanBase Oracle 模式的分区索引。
