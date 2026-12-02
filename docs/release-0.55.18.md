# Navidog 0.55.18

- Parse SQL Server `CONTAINS` and `FREETEXT` with column lists, qualified wildcards, document properties, and `LANGUAGE` arguments.
- Bind column targets, check that known columns can share a full-text source, and suggest columns, properties, local variables, and the language clause in context.
- Validate the SQL grammar and generated SQL with Microsoft ScriptDOM. Index membership, deployed property lists, and installed languages are checked by SQL Server when the statement runs.

## 中文

- 支持 SQL Server 的 `CONTAINS` 和 `FREETEXT`，包括列清单、带限定符的通配符、文档属性及 `LANGUAGE` 参数。
- 绑定目标列，检查可确定的字段类型和共同表来源，按上下文补全字段、属性、局部变量及语言子句。
- 使用 Microsoft ScriptDOM 核对语法和生成的 SQL。实际全文索引列、已部署属性及可用语言由 SQL Server 执行时校验。
