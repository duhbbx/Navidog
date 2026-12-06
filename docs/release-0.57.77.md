# Navidog 0.57.77

## Apache Hive

- 使用 HiveServer2 的 HiveQL 会话浏览 Schema、表、分区、视图、物化视图和持久 Java 函数。目录支持对象搜索、缓存和逐批显示。
- 增加 Schema 与表的原生 DDL、ORC 存储配置、主键、唯一约束、外键和检查约束。字段删除按 Hive SerDe 能力限制。物化视图支持创建、重建与查询重写。
- 表数据页支持筛选、分页与缓存导出。托管的未分区完整 ORC ACID 表使用单条 MERGE 提交修改，校验行标识和原值。CSV 导入和测试数据生成使用单条有上限的原子写入。
- 增加表复制、统计、分区目录修复、压缩调度、关系模型、SQL 与 CSV 导出，以及 Hive SQL 标准授权模式的用户授权和角色管理。
- 本次离线检查覆盖 Hive 4 的目录格式与 SQL 生成。持久 Java 函数通过类名和 JAR 注册。HPL/SQL 的过程使用独立会话模式。Hive 4 的 HiveQL 连接不提供传统关系索引、行级触发器或过程断点调试。

## References

- [Hive DDL](https://hive.apache.org/docs/latest/language/languagemanual-ddl/)
- [Hive transactions](https://hive.apache.org/docs/latest/user/hive-transactions/)
- [Hive SQL Standard Authorization](https://hive.apache.org/docs/latest/language/sql-standard-based-hive-authorization/)
- [HPL/SQL JDBC sessions](https://hive.apache.org/docs/latest/language/hplsql/start/)
