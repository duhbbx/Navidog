# Navidog 0.57.82

- Teradata CREATE TABLE AS now binds source tables and queries, retaining projected column names and types, data and statistics copying, primary indexes, and temporary-table commit policy.
- MonetDB supports U& strings, escaped identifiers, UESCAPE, and continued strings. Decoded identifiers participate in catalog lookup, and formatting retains the original source spelling.
- Adds 79 SQL fixtures for 14,035 total. MonetDB 11.55.1 supplied native reference results. Teradata CTAS was checked against its documentation and local tests.

## 数据库方言

- Teradata CTAS 可绑定源表或查询，在脚本后续语句中识别生成的字段，并检查复制统计信息、临时表范围和主索引。
- MonetDB 支持 Unicode 文字、转义后的表名和字段名、自定义转义符以及字符串续段。格式化保留原写法。
