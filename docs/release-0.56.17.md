# Navidog 0.56.17

## 简体中文

- PolarDB MySQL 沿用 MySQL 的触发器设计流程，兼容缺少 ACTION_ORDER 的旧版本元数据。
- 将触发器导航、定义编辑、属性、删除和刷新扩展至 SQLite、PostgreSQL 及兼容数据库、Oracle／OceanBase Oracle／达梦、SQL Server、Db2 和 H2。Schema 和表／视图均可浏览触发器，同名 PostgreSQL 触发器按所属表区分。
- PostgreSQL 新建模板可在同一事务中创建独立触发函数，提供打开触发函数的入口；保存保留普通、禁用、REPLICA、ALWAYS 模式与注释，删除触发器保留共享函数。
- SQL Server 按语句级 DML 触发器处理，使用 ALTER 并保留禁用状态、ANSI_NULLS、QUOTED_IDENTIFIER 及事件的 First／Last 顺序。Oracle 系列读取 PL/SQL 原文和编译诊断，失败时尝试恢复原定义与状态。
- SQLite 使用事务内重建；H2 使用 Java 触发器原文并在失败时尝试恢复。Db2 保留原解析 Schema／SQL path，提示替换可能改变创建时间和执行顺序。仅有原生支持的数据库显示启用／禁用与编译菜单。
- 不为 TiDB、DuckDB、ClickHouse、Doris、StarRocks、Redis 或 MongoDB 添加 SQL 触发器入口；兼容数据库的具体事件和语法以连接服务端版本为准。

## English

- Adds schema and table/view trigger browsing, source editing, properties, deletion and refresh for SQLite, PostgreSQL-compatible databases, Oracle-compatible databases, SQL Server, Db2 and H2.
- PostgreSQL templates can create a new trigger function atomically and expose the referenced function. Trigger activation modes and comments are retained, and deleting a trigger keeps its function.
- Uses engine-specific definition, transaction, compilation and recovery behavior. SQL Server session options and First/Last ordering are retained. SQLite edits are transactional; H2 uses Java trigger definitions. Db2 keeps the resolution schema/path and warns that replacing a trigger can change execution order.
- Activation and compilation menus follow native engine capabilities. SQL trigger controls are omitted for engines without SQL triggers; server versions determine the supported events and syntax.
