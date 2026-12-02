# Navidog 0.54.97

- Complete object names in MySQL, MariaDB, PostgreSQL, Oracle and SQL Server object privileges. Use the privilege and dialect to choose tables, views, functions or procedures. SQL Server `DENY` also uses the privilege context.
- Complete column names from the relation named in the `ON` clause, including a relation typed after the caret. For PostgreSQL grants on several relations, suggest columns common to all selected relations when their metadata is available.
- Keep PostgreSQL function and procedure signatures, namespace targets and SQL Server table-valued functions distinct from ordinary scalar call completion. Permission statements are still validated by the database when executed.

## 简体中文

- MySQL、MariaDB、PostgreSQL、Oracle 和 SQL Server 的对象授权支持按方言和权限类型补全表、视图、函数或存储过程。SQL Server 的 `DENY` 同样可用。
- 根据 `ON` 后的对象补全授权字段，光标位于对象前面时也有效。PostgreSQL 多表授权时使用各目标表共有的字段。
- PostgreSQL 的例程签名和命名空间独立补全，SQL Server 会区分表值函数和普通函数。权限语句执行时仍由数据库校验。
