# Navidog 0.57.87

- Exasol supports `LOCAL` projection aliases and `QUALIFY`, including forward references, type inference, and cycle diagnostics within a query block. Exasol coverage is based on the official grammar and local regression tests.
- CnosDB retains database options and analyzes `ALTER TABLE` against known timestamp, tag, and field definitions. Tested against a scratch CnosDB 2.4.3.4 instance.
- Adds 96 SQL fixtures for 14,392 total.

## 数据库方言

- Exasol 支持 `LOCAL` 输出别名、`QUALIFY`、前向引用、循环检查和当前查询块的别名提示。
- CnosDB 支持数据库保留期、精度、分片、副本和缓存选项，并校验表字段的增删、重命名及压缩编码。

## Apache Cassandra

- 对象搜索支持键空间、表、物化视图、索引及字段，并使用目录缓存。数据匹配按需读取有上限的结果。
- 结果表支持离线筛选，输入的 WHERE 条件会按照 CQL 分区键和聚簇键约束校验。
- CSV 导入和数据生成校验完整主键，并以同分区条件批次写入。结果会报告确认已写入的行数。
- 表菜单新增复制、导入导出、权限和关系模型入口。原生结构可导出为 CQL。普通表的数据转储使用 CQL JSON，保留精确数字。
- 索引对话框提供二级索引以及 Cassandra 5.0 起支持的存储附加索引。缓存 SQL 导出按 CQL 类型生成值。

构建和离线检查通过后，对象操作矩阵标记为待核。实际数据库验收仍待执行。
