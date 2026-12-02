# Navidog 0.55.12

- Add DuckDB `* REPLACE` and `* RENAME` syntax and expand `* EXCLUDE` to support qualified columns. Keep source and target columns in the SQL tree and model.
- Complete wildcard targets from the relevant relations and detect incompatible modifiers, unknown columns, and grouping errors.
- Preserve column order and names through joins, replacement of repeated column names, and name deduplication in derived tables. Verified against DuckDB 1.5.4 native behavior.

## 中文

- DuckDB 支持 `* REPLACE`、`* RENAME` 和带限定名的 `* EXCLUDE`，在语法树和模型中保留源列与目标列。
- 按作用域补全候选列，检查冲突修饰项、未知列及常见的分组错误。
- 保留连接后的展开顺序、同名列替换结果和派生表去重列名。使用 DuckDB 1.5.4 原生库对照验证。
