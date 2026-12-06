# Navidog 0.57.78

- Vertica parses standard, live aggregate and Top-K projection definitions, with column encoding, grouped storage, segmentation, K-safety and partition ranges. The script catalog tracks projection columns, rename, enable, disable and drop. Query diagnostics resolve the anchor table and projection layout references.
- Teradata parses count and fraction sampling, replacement, randomized allocation, and conditional strata. Local checks cover sample limits, exact fraction sums, SAMPLEID scope, and clauses that are incompatible with sampling.
- Adds 99 SQL fixtures for 13,657 total cases. Vertica and Teradata behavior was checked against the official SQL references. Native server integration remains to be verified. Vertica MATCH_COLUMNS, UDTF projections and remote projection discovery are pending.

## 数据库方言

- Vertica 支持标准、实时聚合与 Top-K 投影，解析列编码、存储分组、分段与分区范围。同一脚本中可以追踪投影重命名、启用、停用和删除。
- Teradata 支持按行数或比例抽样、分层条件、放回抽样与随机分配。校验累计比例、SAMPLEID 作用域以及不能和 SAMPLE 共用的查询语法。
- 新增 99 条 SQL 用例，累计 13,657 条。两种方言已按官方参考核对，原生服务器联测待完成。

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
