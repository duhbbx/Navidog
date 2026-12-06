# Navidog 0.58.8

- Run read-only InfluxQL against InfluxDB 1.x and Flux against InfluxDB 2.x in the query workspace. Set the initial database or default organization on the connection. For Flux you can also pass `org` or `orgID` in a query command.
- Browse typed annotated CSV results, retain nanosecond timestamps and unsigned integers, and filter cached rows using a local WHERE expression.

## 中文

- 查询工作区支持 InfluxDB 1.x 只读 InfluxQL 和 2.x Flux。可在连接中设置默认数据库或组织，Flux 查询也可提供 `org` 或 `orgID`。
- 支持解析带类型注解的 CSV 结果，保留纳秒时间和无符号整数，并通过本地 WHERE 条件筛选缓存行。

实库验收待核。覆盖组织权限、空结果、多表结果和服务端错误。
