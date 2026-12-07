# Quesail 0.57.71

- Spanner views retain `SQL SECURITY INVOKER` or `DEFINER` in the AST and typed model. The editor suggests view security keywords. PostgreSQL profiles retain the legacy `security_invoker` option and GoogleSQL profiles apply stricter column qualification and output naming rules.
- Redshift supports `UNNEST WITH OFFSET`, PartiQL array iteration, and object `UNPIVOT … AT`. The compiler binds the row sources to their preceding inputs and exposes their typed outputs in editor completion.
- Added 84 SQL fixtures. Spanner view behavior was checked against Emulator 1.5.59. Redshift work was validated locally against the AWS syntax reference. See the [dialect progress tracker](sql-dialect-progress.md).

- DoltgreSQL 接入数据库、Schema、表、视图、例程、触发器、序列和账号目录。表浏览、条件筛选、分页、列操作、CSV 导入导出和 SQL 转储使用 PostgreSQL wire 连接。
- 表页与适用的单表查询结果可以事务编辑。提交验证当前分支、工作区版本、字段及原始行。失败会回滚，SQL 提交只更新工作区。序列的所属字段可从当前 Schema 下拉选择。
- 普通视图支持原位替换。例程和触发函数可以在回滚事务中验证保存定义。批量操作按外键顺序执行，清空和删除使用逐表语句。
- 限制按上游实际能力显示。表空间、物化视图、服务器调试、触发器状态切换及序列数值参数修改暂不可用。真实数据库验收待核。
