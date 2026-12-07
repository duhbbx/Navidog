# Quesail 0.58.15

## 中文

- 接入 KWDB 原生关系库与时序库目录、对象搜索、账户权限、表结构、查询及数据页、批量维护、测试数据、导入导出。
- 关系表的增删改按主键与原始行核对后提交。时序表支持追加写入，支持按表清空数据并保留标签。
- 接入普通视图、物化视图、Lua 函数、存储过程和表触发器。关系物化视图支持暂存定义、切换和刷新。时序 DDL 每次提交一项，保留首个时间戳和主标签。
- 新增离线目录、SQL 生成和安全写入测试。真实数据库验收待进行。

## English

- Add KWDB relational and time-series catalogs, search, account management, table design, query and data views, bulk maintenance, test-data generation, import, and export.
- Verify relational edits against the original row and primary key before commit. Time-series tables support append operations and clearing data while retaining tags.
- Add views, materialized views, Lua functions, procedures, and table triggers. Relational materialized views support staged definition changes, renaming, and refresh. Time-series DDL commits one change at a time and preserves the first timestamp and primary tags.
- Add offline catalog, SQL generation, and write-safety tests. Live acceptance remains pending.
