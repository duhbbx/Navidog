# Quesail 0.56.33

- 新增 Apache Hive 和 Apache Spark SQL 连接，驱动管理提供官方 Hive JDBC standalone JAR。HiveServer2 支持 binary 和自定义路径的 HTTP，Spark Thrift Server 使用独立的连接类型与版本检测。
- 两类连接支持浏览 Schema、表、视图、字段与分区。Spark 会保留当前查询标签内的临时视图，长查询取消后可继续使用同一会话。
- 自建 Hive 4.0.1 和 Spark 3.5.5 验证范围见[原生驱动验收](native-driver-validation.md)。
