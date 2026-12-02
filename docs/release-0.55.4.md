# Navidog 0.55.4

- The StarRocks parser recognizes `QUALIFY` comparisons, including ranking and aggregate window expressions. Diagnostics check the SELECT list, comparison literal, and columns visible to the predicate and to the following ORDER BY.
- The editor completes `QUALIFY`, ranking functions, window columns, and projected names in the following ORDER BY. Formatting starts QUALIFY on its own clause line in StarRocks, DuckDB, and ClickHouse.

## 简体中文

- StarRocks 支持解析 `QUALIFY` 比较条件，包括排名函数、窗口聚合和普通表达式。检查覆盖 SELECT 列表、比较字面量，以及条件和后续 ORDER BY 各自可见的列。
- 编辑器提供 `QUALIFY`、排名函数、窗口列和后续 ORDER BY 输出列的补全。StarRocks、DuckDB 和 ClickHouse 的格式化会将 QUALIFY 作为独立子句排版。
