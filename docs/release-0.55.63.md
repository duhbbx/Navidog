# Navidog 0.55.63

## English

- Parse and bind expression index keys in MySQL 8.0.13+, TiDB and OceanBase MySQL mode. The AST and IR distinguish expressions from ordinary columns and preserve sort direction, mixed keys and index ownership.
- Completion offers columns from the indexed table inside nested expressions and suggests supported native functions. MariaDB retains its generated-column indexing syntax.
- Formatting and same-engine SQL generation retain the required parentheses. Conversion diagnoses legacy MySQL targets and requests an explicit mapping for other engines.

## 简体中文

- MySQL 8.0.13+、TiDB 和 OceanBase MySQL 模式支持解析和绑定表达式索引，涵盖建表、独立建索引和修改表。AST 和 IR 保留表达式、普通字段、排序和混合索引键。
- 表达式和嵌套函数内可以补全目标表字段，并提示适用的内置函数。MariaDB 继续使用生成列索引语法。
- 格式化和同方言生成保留必要的括号。转换会提示 MySQL 旧版本限制，跨引擎转换需要明确映射。

[MySQL functional key parts](https://dev.mysql.com/doc/refman/8.4/en/create-index.html) · [TiDB expression indexes](https://docs.pingcap.com/tidb/stable/sql-statement-create-index/)
