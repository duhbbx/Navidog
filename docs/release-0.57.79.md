# Navidog 0.57.79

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
