# Navidog 0.55.7

- PostgreSQL extended statistics support creation, alteration and removal. Statistics definitions retain source columns, expressions and kinds in AST and IR and can generate native SQL.
- The editor completes source relations, columns and option keywords. Diagnostics check the permitted source and dimensions, and PostgreSQL version settings control newer syntax.

## 简体中文

- PostgreSQL 支持扩展统计对象的创建、修改和删除。AST 和 IR 保留来源列、表达式及统计种类，并支持生成原生 SQL。
- 编辑器补全来源表、列和选项关键字，并校验来源类型及统计维度。较新的语法会根据连接的 PostgreSQL 版本检查。
