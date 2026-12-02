# Navidog 0.55.22

- Parse MySQL `JSON_VALUE` with typed returns, character sets, literal paths, and distinct `ON EMPTY` and `ON ERROR` policies. Preserve those clauses when formatting or regenerating SQL.
- Diagnose invalid document and path literals and check provable fallback range, scale, and character length mismatches. Complete supported return types and clause keywords by MySQL version.
- Compare 86 accept or reject cases and 98 formatter/generated statement replays on MySQL 8.4.11. MariaDB keeps its separate two-argument syntax and behavior.

## 中文

- 支持 MySQL `JSON_VALUE` 的返回类型、字符集、字面量路径及 `ON EMPTY`、`ON ERROR`。格式化和生成原生 SQL 时保留这些语义。
- 检查非法 JSON 文档及路径字面量，并校验可确定的默认值范围、小数位数及字符长度。根据 MySQL 版本补全类型和子句。
- 在 MySQL 8.4.11 上验证 86 个正反例及 98 次格式化与生成语句的对照执行。MariaDB 保留独立的双参数语法和行为。
