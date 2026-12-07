# Quesail 0.57.79

- Trino and PrestoSQL expand ROW expressions and qualified row columns into typed outputs. The compiler binds relation and field qualifiers, validates alias counts, preserves anonymous fields and resolves expanded output aliases and sort positions.
- HyperSQL parses period containment, equality, overlaps, preceding and succeeding predicates. Syntax analysis and the IR preserve both date bounds and the scalar point form. The editor offers operators and in-scope columns.
- HyperSQL catalog refresh reads system versioning and period boundaries through JDBC, then stores the facts in the local SQLite cache. Historic reads and writes to generated boundary columns use verified metadata.
- Adds 103 SQL fixtures for 13,760 total cases. Native probes use Trino 484, PrestoSQL 350 and HyperSQL 2.7.4. Athena-specific ROW behavior and HyperSQL SQL/PSM remain pending.

## 数据库方言

- Trino、PrestoSQL 支持 ROW 表达式和限定列的星号展开，保留输出名、类型及顺序，诊断别名数量和歧义。
- HyperSQL 支持期间包含、相等、重叠、前接和后接，支持 CONTAINS 的单时间点写法及编辑器补全。
- HyperSQL 从 JDBC 读取系统版本状态和边界列，写入本地 SQLite 缓存。历史查询和边界列写入使用已验证的目录。

## Apache Impala

- 支持 Impala 数据库、表、视图、文件分区及重载函数的目录、属性、搜索和原生定义。
- 新增数据库 DDL、视图与 UDF 编辑、Kudu 主键和文件存储配置。UDF 修改先独立验证新的库与符号，再替换同一签名。
- Iceberg V2 表支持按文件位置及原值校验的原生 MERGE。Kudu 批量导入与生成数据使用所支持的单语句插入事务。
- 表工具接入 Impala 批量维护、CSV 和 SQL 导入导出、表复制、统计、分区恢复及 Iceberg 优化。Ranger 提供角色、组成员与数据库和关系权限。
- 修复 Spark SQL 源码编辑器识别三段式对象名称的问题。
- 离线检查以 Apache Impala SQL 和 Spark 3.5 SQL 为依据。HDFS 存储位置是表元数据。Impala 的普通 JDBC 连接不提供传统表空间、物化视图、存储过程或行级触发器。

## References

- [Impala SQL statements](https://impala.apache.org/docs/build/html/topics/impala_langref_sql.html)
- [Impala Iceberg tables](https://impala.apache.org/docs/build/html/topics/impala_iceberg.html)
- [Impala UDFs](https://impala.apache.org/docs/build/html/topics/impala_create_function.html)
- [Impala Ranger grants](https://impala.apache.org/docs/build/html/topics/impala_grant.html)
