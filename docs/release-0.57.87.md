# Navidog 0.57.87

- Exasol supports `LOCAL` projection aliases and `QUALIFY`, including forward references, type inference, and cycle diagnostics within a query block. Exasol coverage is based on the official grammar and local regression tests.
- CnosDB retains database options and analyzes `ALTER TABLE` against known timestamp, tag, and field definitions. Tested against a scratch CnosDB 2.4.3.4 instance.
- Adds 96 SQL fixtures for 14,392 total.

## 数据库方言

- Exasol 支持 `LOCAL` 输出别名、`QUALIFY`、前向引用、循环检查和当前查询块的别名提示。
- CnosDB 支持数据库保留期、精度、分片、副本和缓存选项，并校验表字段的增删、重命名及压缩编码。
