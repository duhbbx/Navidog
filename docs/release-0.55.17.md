# Navidog 0.55.17

- Parse H2 `SYSTEM_RANGE`, `GENERATE_SERIES`, and multi-array `UNNEST` with optional ordinality. Resolve their output columns for diagnostics and completion.
- Preserve array constructors, subscripts, row-source arguments, and output aliases during formatting and H2 SQL generation.
- Compare query results and JDBC result metadata on H2 2.3.232.

## 中文

- 支持 H2 的 `SYSTEM_RANGE`、`GENERATE_SERIES` 和多数组 `UNNEST`，包括序号列。编辑器可检查并补全这些行源的输出字段。
- 格式化和生成 H2 SQL 时保留数组构造、数组下标、行源参数和输出别名。
- 使用 H2 2.3.232 对比查询结果和 JDBC 返回的列信息。
