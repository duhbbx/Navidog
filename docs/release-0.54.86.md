# Navidog 0.54.86

- PL/pgSQL supports native `RAISE` severities, percent-format arguments, named conditions, SQLSTATE values, and diagnostic fields, including `USING`-only statements. The procedural IR preserves their expressions and scope.
- `ASSERT` supports a PostgreSQL conditional expression and an optional lazily evaluated message. Round-tripping preserves embedded queries in the condition and message.
- Routine completion covers severity, eligible diagnostic fields, and tables, columns, functions and locals in the supplied expressions. Checks cover placeholder counts, invalid SQLSTATE spelling, duplicate options and provable assertion coercion errors.
- Seven native PostgreSQL routine scenarios matched returned values, notices and handled errors across original, formatted and regenerated SQL.

## 中文

- PL/pgSQL 的 `RAISE` 和 `ASSERT` 进入过程语法树和 IR，保留消息级别、SQLSTATE、格式参数、详情选项和断言表达式。
- 消息、异常详情和断言里嵌入的查询按自己的作用域提示表、字段、函数和变量。补充格式参数数量、重复选项及可确定的类型错误检查。
