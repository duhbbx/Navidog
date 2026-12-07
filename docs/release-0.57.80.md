# Quesail 0.57.80

- Derby supports MERGE UPDATE, DELETE and INSERT branches, including TABLE function sources, target assignments and generated-column checks.
- Informix and GBase 8s preserve database, server and owner qualifiers in relation and column references. Local diagnostics and completion use verified cache entries from the same connection. Remote-server references retain their source scope.
- Adds 112 SQL fixtures for 13,872 total cases. Representative cases ran on Derby 10.17.1.0 and GBase 8s 8.8. Informix server validation and metadata for explicitly remote servers remain pending.

## 数据库方言

- Derby 支持 MERGE 的更新、删除、插入和条件分支。TABLE 函数源参与列绑定，并检查生成列写入规则。
- Informix 与 GBase 8s 支持跨库和跨服务器的表、列、星号及 DML 目标。诊断与补全使用同一连接的已验证缓存，AST 和 IR 保留原始名称及位置。

## Apache Kyuubi

- 识别 Kyuubi 的 Spark SQL 会话并接入 Spark Catalog、Schema、对象浏览、搜索及原生定义。其他引擎继续使用通用 JDBC 目录与查询。
- 支持 Spark 原生表与视图设计、SQL UDF、分区、表维护、DDL 与数据导出、CSV 导入和数据生成。
- Delta 与 Iceberg 操作根据表的实际存储能力开放。原生 Spark 写入在连接初始阶段确认后端能力。
- 离线用例覆盖 JDBC 引擎设置、目录隔离、对象菜单和 SQL 生成。后端与存储插件组合等待联机验收。

## References

- [Kyuubi engine settings](https://kyuubi.readthedocs.io/en/v1.10.1/configuration/settings.html)
- [Spark SQL reference](https://spark.apache.org/docs/3.5.8/sql-ref.html)
