# 0.58.14 · CnosDB object operations

- Browse CnosDB tenant databases, native time-series tables, stream tables, and exact column types and encodings. Manage native table columns, bulk table actions, tenant roles, and database permissions.
- Page, sort, filter and edit native records. Protect series identity, preserve unsigned 64-bit values and nanosecond timestamps, and show row-by-row write results. Deleting an individual record checks the exact timestamp and every tag.
- Copy native table structures and data, export cached rows and full SQL files, import CSV, generate sample data and search the catalog.
- NULL updates leave stored values intact on CnosDB. Records with missing tag values remain readable and editable through supported operations. Individual deletion requires a complete native deletion key.
- Compiled and checked with offline catalog and SQL fixtures. Live acceptance remains pending.

## 中文

- 浏览租户数据库、时序表、流表、字段类型与编码。支持修改时序表结构、批量表操作、租户角色和数据库权限管理。
- 数据页支持分页、排序、筛选和编辑，保留无符号 64 位整数及纳秒时间戳。逐条报告结果，删除单行时核对时间戳及全部标签。
- 支持表结构与数据复制、缓存及整表导出、CSV 导入、测试数据生成和对象搜索。
- CnosDB 的 NULL 更新保留原值。含空标签的行仍可浏览及修改数据字段，单行删除需要满足原生删除条件。
- 已编译并使用离线夹具检查。真实环境待核。

[CnosDB DML](https://docs.cnosdb.com/en/docs/2.4.x/reference/sql/dml/) · [CnosDB 2.5.0 SQL planner](https://github.com/cnosdb/cnosdb/blob/v2.5.0/query_server/query/src/sql/planner.rs) · [CnosDB authorization](https://docs.cnosdb.com/en/docs/2.4.x/reference/sql/dcl/)
