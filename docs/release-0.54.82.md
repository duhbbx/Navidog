# Quesail 0.54.82

- PostgreSQL, SQLite, MySQL, MariaDB and SQL Server parse expression-level `COLLATE` into a dedicated SQL AST and IR node. The formatter and same-dialect generator preserve its operand, order and identifier spelling.
- Completion offers `COLLATE` after an eligible expression. At the name slot it suggests built-in collation names. Columns, table references and functions remain available in their surrounding scopes, including routine bodies.
- PostgreSQL resolves the default output name of a collated column or function for use by derived queries. PostgreSQL and SQL Server report provably incompatible operand types. SQLite and MySQL-family expressions retain their native value type.
- Cross-dialect conversion reports when explicit collation semantics need a target policy.
- Verified original, formatted and generated SQL with PostgreSQL, SQLite, MySQL, MariaDB and Microsoft ScriptDOM. SQL Server validation covered grammar.

## 中文

- PostgreSQL、SQLite、MySQL、MariaDB 和 SQL Server 支持表达式级别的 `COLLATE`，并在 AST、统一 IR、格式化与同方言 SQL 生成中保留显式排序规则。
- 在可添加排序规则的表达式后提示 `COLLATE`，在名称位置提示内置排序规则。语句与过程体中的表名、字段名和函数提示继续按各自上下文显示。
- PostgreSQL 保留排序规则表达式对应的派生列名。PostgreSQL 和 SQL Server 能提示已知不兼容的操作数。跨方言转换会说明需要确认目标排序规则。
