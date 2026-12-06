# Navidog 0.57.78

## Apache Spark SQL

- Spark Thrift Server 支持 Catalog 和 Schema 目录、原生关系描述、分区预览、对象搜索、查询工作区及命令列上下文。原始连接 Schema 用于 HiveServer2 JDBC 登录。
- 添加 Schema 和表的原生 DDL、视图管理、永久 Java 函数注册与调用。表设计按存储提供方使用原生语法，Delta 支持 CHECK 约束。
- 数据页支持分页、筛选和缓存导出。启用行跟踪的 Delta 表使用行 ID、提交版本及原值检查，单条 MERGE 提交待保存修改。
- 表工具支持复制、批量维护、CSV 导入及导出、SQL 脚本、关系模型和测试数据生成。Schema 导出记录无法从 Spark 目录还原的外部函数资源。
- 离线检查以 Spark 3.5 SQL 为基线。Delta 和 Iceberg 功能由服务端配置提供。Spark 自带 SQL 工作台没有用户角色授权、传统关系键、物化视图、触发器或持久过程管理接口。

## References

- [Spark 3.5 SQL reference](https://spark.apache.org/docs/3.5.8/sql-ref.html)
- [Spark ALTER TABLE](https://spark.apache.org/docs/3.5.8/sql-ref-syntax-ddl-alter-table.html)
- [Spark CREATE FUNCTION](https://spark.apache.org/docs/3.5.8/sql-ref-syntax-ddl-create-function.html)
- [Delta Lake row tracking](https://docs.delta.io/delta-row-tracking/)
