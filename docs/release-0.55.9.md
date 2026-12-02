# Navidog 0.55.9

- Add ClickHouse `ORDER BY … WITH FILL` and `INTERPOLATE` to the SQL parser and model, including multiple sort keys and numeric or temporal bounds.
- Complete fill options and interpolation columns at the cursor. Diagnose invalid ranges, step direction, incompatible `FROM` and `STALENESS`, and repeated or invalid interpolation targets.
- Format the fill and interpolation clauses. Cross-dialect generation and local optimization report unsupported semantics for queries that use them.

## 中文

- ClickHouse SQL 解析器和统一模型支持 `ORDER BY … WITH FILL` 与 `INTERPOLATE`，包括多排序键、数字和日期时间边界。
- 支持光标处的补点选项和插值列补全，检查区间顺序、步长方向、`FROM` 与 `STALENESS` 冲突及重复或无效的插值列。
- 格式化保留补点和插值。跨方言转换与本地优化会提示该语义暂未支持。
