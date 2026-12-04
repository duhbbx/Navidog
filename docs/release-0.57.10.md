# Navidog 0.57.10

- Object navigation searches the metadata cache for open and closed connections, retains each result's parent path, and highlights matching text in object names. Navigation preferences control system objects, comments, counts, and asynchronous count prefetch when a parent node opens.
- Database object search can cover every database in a connection. Search scopes include data, names, comments, definitions, and supported routines and views.
- Database menus can clear data or drop all tables after a second confirmation. Clear operations default to `DELETE` and offer `TRUNCATE` where supported. The confirmation shows how foreign-key dependencies affect the operation.
- Sequence catalogs and editors cover additional engines, including Oracle, GreatSQL, PolarDB-X, and DoltgreSQL. Available operations follow each engine's capabilities.
- Redis gains a logical database browser, key previews, bulk key operations, diagnostics, and backup tools. The SSH workspace gains SFTP support and terminal preferences.
- SQL files can run in recoverable background tasks. SQL tooling gains expanded Firebird, Dameng, Trino, and PrestoSQL dialect support.

## 中文

- 对象导航可搜索所有连接的元数据缓存，保留结果的父节点路径并高亮名称命中。对象导航设置支持系统对象、注释、数量和展开父节点时的异步数量预读。
- 数据库对象搜索可覆盖一个连接下的所有库，可搜索数据、名称、注释、定义以及驱动支持的函数、存储过程和视图。
- 数据库菜单支持清空表数据及删除所有表，两项操作均需二次确认。清空默认使用 `DELETE`，后端支持时可选择 `TRUNCATE`。确认界面展示外键依赖及处理方式。
- 扩展 Oracle、GreatSQL、PolarDB-X 和 DoltgreSQL 等数据库的序列目录和编辑能力。可用操作取决于数据库引擎。
- Redis 增加逻辑库浏览、键预览、批量键操作、诊断与备份工具。SSH 工作区增加 SFTP 支持及终端设置。
- SQL 文件支持后台执行和可恢复任务。扩展 Firebird、达梦、Trino 和 PrestoSQL 的方言支持。
