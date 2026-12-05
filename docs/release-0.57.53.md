# Navidog 0.57.53

## SQL Server

- 数据库、Schema 和单表支持结构及可选数据 SQL 转储。数据使用快照或 Serializable 隔离读取，在触发器和外键之前恢复。保留标识值，计算列和 rowversion 由目标数据库生成。
- 同一 Schema 内支持复制表结构与数据，原样保留标识值并重建索引、约束。
- 表、序列和 Schema 支持带依赖检查的级联删除。识别到范围外模块依赖时停止。删除数据库会移除该数据库中的对象。
- 索引视图在目录中单独分组，可查看索引定义、编辑和重命名。编辑时在同一事务中复核层级和重建常规索引。
- 函数、存储过程和触发器可标记为下次执行时重新编译。例程调用支持绑定参数、返回值和多个结果集。断点调试通过 Windows 上的 Visual Studio SSDT 和生成的调用脚本进行。
- 表数据页可打开导入和数据工具。适用的单表查询可修改缓存结果，提交时复核源表及原值。缓存支持离线 WHERE 和保留精确类型的 SQL INSERT 导出。

本版使用构建及离线模拟验证。实库行为待核。转储范围受原生对象类型、目录权限和文件大小限制。

参考 [SQL Server 索引视图](https://learn.microsoft.com/en-us/sql/relational-databases/views/create-indexed-views) 和 [T-SQL 调试器](https://learn.microsoft.com/en-us/sql/ssdt/debugger/transact-sql-debugger)。
