# Quesail 0.57.77

- HyperSQL 2.5 and later support typed system-time periods, generated start and end columns, versioning transitions, and historical reads with AS OF, FROM TO, and BETWEEN.
- The script catalog tracks when versioning becomes available, when a renamed boundary remains part of the period, and when dropping a period removes both columns. Query diagnostics cover invalid temporal bounds, explicit writes to generated period values, and missing casts on historical bind parameters.
- Adds 64 SQL fixtures for 13,558 total cases. Native comparisons used embedded HyperSQL 2.7.4. Server catalog synchronization for existing periods and the remaining temporal predicates are pending.

## HSQLDB 方言

- 支持系统版本表、周期列、启用和取消版本控制，以及三种历史读取形式。诊断覆盖周期列写入、历史查询范围、参数类型和别名位置。
- 同一脚本中修改周期或版本控制后，后续 SQL 会按更新后的目录校验。新增 64 条 SQL 用例，累计 13,558 条，并用原生 HSQLDB 2.7.4 对照关键行为。
- 已有表的时态目录同步与其余期间谓词仍待接入。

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
