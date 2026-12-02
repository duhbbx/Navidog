# Navidog 0.54.96

- Parse and complete replacement view definitions in MySQL, MariaDB, OceanBase MySQL mode and SQL Server. Suggestions for the existing target are limited to views. The SELECT body keeps table, alias, column and function scope.
- Preserve MySQL/MariaDB algorithms, definers, security and check options. The formatter retains the account separator in `DEFINER=user@host`. Subsequent statements in a script see the updated view columns.
- Support SQL Server `CREATE OR ALTER VIEW`, `ENCRYPTION`, `SCHEMABINDING` and `VIEW_METADATA`. Schema-bound completion inserts two-part names for catalog relations and checks invalid relation names, wildcards and missing view columns. Native definitions keep their batch boundaries.
- Verified six cases each on isolated MySQL 8.4 and MariaDB 11.4 with original, formatted and regenerated SQL. Four SQL Server definitions passed the same syntax comparison via Microsoft ScriptDom.

## 简体中文

- 支持 MySQL、MariaDB、OceanBase MySQL 模式和 SQL Server 修改视图。目标位置提示视图，查询体根据作用域提示表、别名、字段和函数。
- 保留 MySQL/MariaDB 的算法、定义者、安全选项和检查选项。格式化保持定义者的 `user@host` 写法。同脚本后续语句使用更新后的视图字段。
- 支持 SQL Server 的 `CREATE OR ALTER VIEW`、`ENCRYPTION`、`SCHEMABINDING` 和 `VIEW_METADATA`。绑定架构的视图补全含架构的对象名，并检查不合法的关系引用、通配符和缺少列名的输出。
- MySQL 8.4 和 MariaDB 11.4 各 6 个实库用例通过原始、格式化和重新生成 SQL 比对。SQL Server 4 个定义通过 Microsoft ScriptDom 语法比对。
