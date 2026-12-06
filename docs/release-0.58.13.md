# 0.58.13 · Apache IoTDB object operations

- Work with both IoTDB 2.x models. Browse tables, devices, measurements, logical views, Java UDFs and tree-model triggers. Manage user databases, table definitions, view definitions, device data, roles and database or object permissions.
- Page, filter and sort native query results. Edit physical records using the original timestamp and device identity. Use the integer timestamp precision returned by the server. Row writes report confirmed progress individually.
- Export SQL structure and data, build SQL drafts, copy tables in the table model, and use CSV import, cached SQL export and object search. Bulk table operations recheck the selected table definitions.
- Existing table-model values cannot be cleared through NULL upserts. Tree-model clearing targets the selected measurement at the original timestamp. An interrupted write may need a refresh to confirm the server outcome.
- Compiled and tested with offline fixtures. Live servers, extension loading, and cancellation during a pending RPC remain to be verified.

## 中文

- 支持 IoTDB 2.x 表模型和树模型。可浏览表、设备、测点、视图、Java UDF 和树模型触发器，管理数据库、表结构、视图、数据、用户和角色。
- 数据页支持分页、筛选、排序及编辑。按原始时间戳和设备标识核对记录，保留服务端整数时间戳精度，逐条报告写入结果。
- 支持 SQL 结构与数据导出、SQL 草稿、表模型复制、CSV 导入、缓存 SQL 导出和对象搜索。批量表操作会重新核对当前目录中的表定义。
- 表模型的 NULL 写入无法覆盖旧值。树模型按原始时间戳清空所选测点。连接中断后可刷新核对服务器状态。
- 已完成编译和离线测试。真实服务端、扩展加载及等待 RPC 时的取消行为待核。

[Apache IoTDB table management](https://iotdb.apache.org/UserGuide/latest-Table/Basic-Concept/Table-Management_apache.html) · [Apache IoTDB table model authorization](https://iotdb.apache.org/UserGuide/latest-Table/User-Manual/Authority-Management_apache.html)
