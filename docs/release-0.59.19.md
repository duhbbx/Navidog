# Quesail 0.59.19

- Recognize `STRICT` and other null-input attributes on PostgreSQL-style functions and preserve variadic parameters in their signatures.
- Bind routine parameters passed to `unnest` as typed `text[]` inputs and infer scalar `text` output columns.
- Use the HighGo server's detected PostgreSQL 9.5 compatibility version to diagnose typed sequences and identity columns before execution. The sequence designer uses the built-in bigint sequence type on those connections.

## 中文

- 解析 PostgreSQL 风格函数中的 `STRICT` 等空值处理属性，并在函数签名中保留 `VARIADIC` 参数。
- 将 `unnest` 接收的 `text[]` 引用绑定到函数参数，并推导输出列为 `text`。
- 连接报告 PostgreSQL 9.5 兼容版本时，编辑器会提示带类型的序列定义和身份列不兼容。序列设计器使用服务器默认的 bigint 类型。
