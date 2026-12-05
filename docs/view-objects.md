# 数据库视图

## 入口和操作

1. 展开连接和数据库 / Schema，在左侧「视图」目录右键选择「新建视图」。也可以从 Schema 的「新建对象 → 视图」或视图对象列表的新建按钮进入。
2. 填写名称，在「定义」中编辑完整 CREATE VIEW SQL，然后保存。名称框修改会同步更新定义的目标名，SQL 主体由用户编辑。
3. 已有视图右键「设计 / 编辑定义」，修改查询、列别名或数据库允许的视图选项并保存。「重新读取」可以放弃本地修改，载入服务器定义。
4. 双击视图或选择「查看数据」打开数据页；「查询视图」和视图右键「新建查询」打开 SELECT 草稿，可自行增加 WHERE、ORDER BY、连接和聚合，再执行查询。查询结果沿用工作区的行数和内存限制。
5. 右键菜单还提供属性、定义、刷新、复制名称、删除，以及数据库支持的重命名 / 编译 / 级联删除。修改定义中的目标名称不能代替重命名。

保存成功会刷新视图目录。已经打开的数据页需要刷新以读取新列结构；未保存的定义草稿随工作区恢复。修改中的草稿可通过「查询视图」查询服务器已保存的版本，「查看数据」在草稿保存后可用。

## 普通视图编辑范围

| 数据库 | 定义来源与编辑方式 |
| --- | --- |
| SQLite | schema 中的完整 CREATE VIEW；在事务内删除重建并恢复视图触发器 |
| MySQL、MariaDB、TiDB、OceanBase MySQL、PolarDB MySQL | SHOW CREATE VIEW；修改使用 CREATE OR REPLACE VIEW |
| PostgreSQL、PolarDB PostgreSQL、TimescaleDB、YugabyteDB、KingbaseES、UXDB、GaussDB、openGauss | 查询定义、列名和视图选项；修改使用 CREATE OR REPLACE VIEW |
| CockroachDB | SHOW CREATE VIEW 的完整定义；修改使用 CREATE OR REPLACE VIEW |
| Oracle、OceanBase Oracle、达梦 | DBMS_METADATA.GET_DDL；修改使用 CREATE OR REPLACE VIEW |
| SQL Server | OBJECT_DEFINITION 和定义会话设置；修改使用 ALTER VIEW |
| H2 | INFORMATION_SCHEMA 中的查询定义和列名；修改使用 CREATE OR REPLACE VIEW |
| DuckDB | duckdb_views() 中的完整定义；修改使用 CREATE OR REPLACE VIEW |
| Db2 LUW | SYSCAT.VIEWS 中的完整定义；修改使用 CREATE OR REPLACE VIEW |

驱动必须在当前安装中可用，账号需要相应的目录读取和 DDL 权限。数据库兼容模式和服务器版本可能限制语法。不在此表中的连接沿用其已有浏览能力；协议相同的其他连接类型不自动开放编辑。普通视图操作不自动用于物化视图、连续聚合或其他特殊视图。

只读连接可以查看定义和查询，保存、新建、删除不可用。HTTP 隧道沿用定义读取能力，写入对象需要直连或 SSH 连接。结果数据页沿用视图只读规则；需要通过可更新视图写入时，使用查询编辑器编写数据库支持的 DML。

## 保存校验

保存前重新读取定义，检测到其他会话的修改时要求重新核对。目标必须与当前对象名称、Schema 和类型一致，一次只保存一个对象定义；新建会移除 OR REPLACE 的替换语义，IF NOT EXISTS 需要用户删除，以保证名称冲突被明确报告。

目录截断、定义不可见、加密定义、无法保留的视图选项会阻止载入完整定义。H2 的普通删除使用 RESTRICT，存在依赖视图时会返回数据库错误，保留相关对象。支持事务的编辑路径在失败时回滚；自动提交 DDL 的引擎按照服务器语义执行，操作中断后按界面提示重新读取核对。

## SQL 参考

- [H2 CREATE / DROP VIEW](https://www.h2database.com/html/commands.html#create_view) 和 [INFORMATION_SCHEMA](https://www.h2database.com/html/systemtables.html#views)
- [DuckDB CREATE VIEW](https://duckdb.org/docs/stable/sql/statements/create_view)
- [PostgreSQL CREATE VIEW](https://www.postgresql.org/docs/current/sql-createview.html)
- [Db2 CREATE VIEW](https://www.ibm.com/docs/en/db2/11.5.x?topic=statements-create-view) 和 [SYSCAT.VIEWS](https://www.ibm.com/docs/en/db2/11.1.0?topic=views-syscatviews)
- [达梦视图](https://eco.dameng.com/document/dm/zh-cn/pm/view) 和 [DBMS_METADATA](https://eco.dameng.com/document/dm/zh-cn/pm/dbms_metadata-package)
