# Navidog 0.55.27

- Add PostgreSQL 17 and later `JSON_TABLE` in SELECT, UPDATE, DELETE and MERGE row sources. Preserve path names, `PASSING`, nested columns, ordinality, wrappers, quotes and error responses.
- Bind document and passing expressions in their lateral scope. Match PostgreSQL's output column order and types, including nested ordinality and partial aliases.
- Complete JSON_TABLE declarations and diagnose duplicate path names, unsupported defaults and incompatible clauses. Against PostgreSQL 18.7, all 73 verdicts and all 84 result replays matched.

## 中文

- 支持 PostgreSQL 17 及以上的 `JSON_TABLE`，可用作 SELECT、UPDATE、DELETE 和 MERGE 的行源。保留路径名称、`PASSING`、嵌套列、行号、包装、引号与错误策略。
- 在横向引用的作用域中绑定文档和参数，按 PostgreSQL 的顺序与类型输出列，保留嵌套行号及部分列别名。
- 补全 JSON_TABLE 子句，诊断重复路径名称、不允许的默认值及不兼容子句。与 PostgreSQL 18.7 的 73 个正反例判定及 84 次结果对照均一致。
