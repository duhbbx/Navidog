# Navidog 0.55.72

## English

- Conversion can generate equivalent NULL-safe integer comparisons for SQL Server versions earlier than 2022. It uses ordinary comparisons and explicit NULL tests in WHERE, JOIN ON, HAVING and searched CASE.
- Literal cases produce shorter predicates. Bound columns and exact, repeatable integer operands preserve truth under NOT and outer joins. The translator checks its expansion budget.
- The SQL Server 2019 grammar accepted all 216 generated cases. The return conversion matched the original result multisets on PostgreSQL, including NULLs and signed 64-bit endpoints.
- TiDB table design builds a replacement index before retiring the original when the table columns are unchanged. This preserves the incumbent index if the replacement conflicts with existing rows.

## 简体中文

- 转换器可为 SQL Server 2022 之前的版本生成等价的整数 NULL 安全条件，覆盖 WHERE、JOIN ON、HAVING 和搜索式 CASE。
- 字面量使用更短的条件。已绑定字段和可重复求值的精确整数操作数在取反及外连接中保留真值。生成过程检查表达式节点上限。
- 216 组输出通过 SQL Server 2019 语法校验，转回 PostgreSQL 后与原查询逐组对照，包含 NULL 和有符号 64 位整数边界。
- TiDB 表设计器在字段结构保持一致时，先创建新索引，再更换旧索引。若现有数据和新约束冲突，旧索引仍然有效。

[SQL Server IS DISTINCT FROM](https://learn.microsoft.com/en-us/sql/t-sql/queries/is-distinct-from-transact-sql)
