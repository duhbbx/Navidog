# 0.57.26 — 对象操作与结果集

- 表数据页新增字段筛选、跳转列、多条件筛选、表头排序、选中行批量删除、自定义 WHERE 和自动刷新。可从表数据页打开结构、属性和数据工具。自动刷新跳过后台标签以及有待提交修改的标签。
- 查询结果支持对已缓存的行筛选和多列排序，复制和导出按当前显示顺序处理。部分单表查询可以从结果打开源表编辑页。打开前检查目标对象和查询范围，数据页仍按主键、权限、事务和并发变更校验提交。
- SQL Server、DuckDB、Firebird、H2、Db2、达梦、openGauss 和 TiDB 扩展普通表的事务编辑。ClickHouse 和 Trino 增加只读表数据页。对象类型、列类型与权限决定可用操作。
- PostgreSQL、TimescaleDB、openGauss、Oracle、MySQL、达梦和 Db2 增加独立表空间操作。表设计器支持选择表空间，表迁移按引擎开放。普通独立索引可在 PostgreSQL 系和 Oracle 上选择或迁移表空间。Oracle 和达梦支持设置在线永久表空间数据文件的自动扩展、步长及上限。PostgreSQL 和 TimescaleDB 支持迁移数据库默认表空间，迁移前须关闭目标数据库会话。Oracle 可将在线永久表空间设为数据库默认。
- openGauss 和 ClickHouse 增加物化视图目录、创建、修改与维护操作。ClickHouse 定时物化视图可请求并等待刷新。PostgreSQL 和 Oracle 增加相应的物化视图属性设置。
- Firebird、Cassandra 和 ScyllaDB 增加原生账号、角色与授权。Cassandra 和 ScyllaDB 增加键空间管理、复制设置和写入提交日志开关，并支持查看、创建和删除表的标准二级索引。Db2、达梦和 H2 增加 Schema 创建、属性和受限删除，达梦与 H2 提供单独的级联删除入口。
- MongoDB 可在导航中通过创建首个集合来建立数据库，并查看数据库统计、确认后删除目标库。系统库受保护。
- Firebird 常规视图可新建、查看、通过原生 ALTER 更新及删除。编辑时读取列别名和已有定义，并校验对象身份与并发修改。
