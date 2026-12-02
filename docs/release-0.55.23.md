# Navidog 0.55.23

- Parse and bind PostgreSQL 17 and later `JSON_EXISTS`, `JSON_VALUE`, and `JSON_QUERY`. Preserve ordered `PASSING` arguments, their formats, typed returns, wrapping and quote rules, and separate `ON EMPTY` and `ON ERROR` responses in the AST and shared model.
- Complete expression and clause keywords in context. Check known input and output types, incompatible clauses, and row references in defaults. PostgreSQL evaluates JSON paths and applies the server's runtime error behavior.
- Compared 122 cases against PostgreSQL 18.7 and verified equivalent results for all 136 successful formatted and regenerated statements. PostgreSQL native schema and path evaluation are used where required.

## 中文

- 支持 PostgreSQL 17 及以上的 `JSON_EXISTS`、`JSON_VALUE`、`JSON_QUERY`。AST 和统一模型保留 `PASSING` 的顺序与格式、返回类型、数组包装、引号，以及独立的 `ON EMPTY` 和 `ON ERROR` 策略。
- 按光标位置补全函数与子句，检查可确定的输入输出类型、不兼容的子句和默认值对行字段的引用。JSON 路径求值及运行时错误行为由 PostgreSQL 处理。
- 在 PostgreSQL 18.7 上对照 122 个案例。成功执行的案例中，136 次格式化及原生 SQL 重新生成后的结果均一致。
