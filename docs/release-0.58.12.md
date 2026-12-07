# Quesail 0.58.12

- Browse TDengine databases, normal tables, subtables, supertables, tags, tag indexes and streams. Edit table structures, apply server-side filters, page and sort data, and use cached result filters.
- Add or edit rows on physical tables and delete records identified by their timestamp. Preserve nanosecond timestamps and unsigned integers in the results and in SQL exports. Writes are reported per row.
- Create and drop databases, copy physical tables, import CSV, generate test rows and export SQL definitions and data. Use Enterprise views, rollup aggregates and role management where the connected edition provides them.
- Choose the official WebSocket client library or the native `libtaos` library. Installing and replacing local UDFs uses the native endpoint.

## 中文

- 浏览 TDengine 数据库、普通表、子表、超级表、标签、标签索引及流。支持表结构编辑、服务端筛选、分页排序和缓存结果筛选。
- 普通表与子表支持新增和修改。时间戳唯一的表支持删除所选记录。查询结果和 SQL 导出保留纳秒时间戳与无符号整数，逐条报告写入结果。
- 支持创建和删除数据库、复制物理表、导入 CSV、生成测试数据及导出 SQL。可使用服务端版本和许可提供的普通视图、物化聚合及角色管理。
- 连接可选择官方 WebSocket 客户端或原生 `libtaos`。安装和替换本地 UDF 文件使用原生连接。

状态为待核。当前阶段使用离线检查。数据库 SQL 导出分批读取，写入中的数据可能在不同分页之间变化。
