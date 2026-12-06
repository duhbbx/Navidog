# Navidog 0.57.80

## Apache Kyuubi

- 识别 Kyuubi 的 Spark SQL 会话并接入 Spark Catalog、Schema、对象浏览、搜索及原生定义。其他引擎继续使用通用 JDBC 目录与查询。
- 支持 Spark 原生表与视图设计、SQL UDF、分区、表维护、DDL 与数据导出、CSV 导入和数据生成。
- Delta 与 Iceberg 操作根据表的实际存储能力开放。原生 Spark 写入在连接初始阶段确认后端能力。
- 离线用例覆盖 JDBC 引擎设置、目录隔离、对象菜单和 SQL 生成。后端与存储插件组合等待联机验收。

## References

- [Kyuubi engine settings](https://kyuubi.readthedocs.io/en/v1.10.1/configuration/settings.html)
- [Spark SQL reference](https://spark.apache.org/docs/3.5.8/sql-ref.html)
