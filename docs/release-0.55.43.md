# Navidog 0.55.43

## English

- PostgreSQL analysis recognizes JSON extraction, key lists, containment, key existence, JSON path matching, and path deletion. It preserves PostgreSQL operator precedence and keeps JSON `?` operators distinct from bind parameters.
- The editor suggests keys, array indices, key arrays, or JSON paths where the operator accepts them. The binder infers JSON, JSONB, text, and boolean results and flags incompatible known operand types. JSON path matching requires PostgreSQL 12 or later.
- Formatting and PostgreSQL SQL generation preserve operator semantics and grouping. Conversion to a different dialect reports when an operator needs a target-specific mapping. Local optimization delegates these overloaded operators to the PostgreSQL planner.

## 简体中文

- PostgreSQL SQL 分析支持 JSON 提取、路径数组、包含关系、键存在检查、JSON Path 匹配和路径删除，按 PostgreSQL 运算符优先级解析。JSON 的 `?` 运算符与绑定参数分开识别。
- 编辑器按运算符提供键名、数组下标、键数组和 JSON Path 的输入模板。语义分析推导 JSON、JSONB、文本和布尔结果，并标出已知的操作数类型错误。JSON Path 匹配要求 PostgreSQL 12 或更新版本。
- 格式化和 PostgreSQL SQL 生成保留运算顺序和括号语义。跨方言转换会指出需要目标方言映射的运算符。本地优化将这些重载运算符交给 PostgreSQL 原生执行计划处理。

[PostgreSQL JSON operators](https://www.postgresql.org/docs/18/functions-json.html)
