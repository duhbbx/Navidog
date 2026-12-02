# Navidog 0.55.19

- Parse DuckDB `COLUMNS()` with qualified wildcard modifiers, name lists, regular expressions, and constant expressions. Detect missing selected names, incompatible selectors in one expression, and invalid clause placement.
- Preserve native field order, duplicate names, and alias rules when deriving output from known schemas. Offer column-name suggestions inside quoted list items and expose expanded columns to outer queries.
- Compare accepted SQL and formatter results on DuckDB 1.5.4. Complex RE2 patterns and capture aliases keep an unresolved local output shape. Lambda and variadic `UNPACK` expansion still need native scope and type modelling.

## 中文

- 支持 DuckDB 的 `COLUMNS()`，包括带限定符和修饰项的通配符、名称列表、正则及常量表达式。检查缺失字段、同一表达式中的不一致选择器和非法子句位置。
- 按原生顺序推出已知字段，保留重复名称和别名规则。在名称列表的引号内补全字段，并将展开后的字段提供给外层查询。
- 在 DuckDB 1.5.4 上对照语句接受情况及格式化前后的结果。复杂 RE2 正则及捕获组别名的输出形状交由数据库推导。Lambda 及 `UNPACK` 展开仍需实现对应的作用域和类型规则。
