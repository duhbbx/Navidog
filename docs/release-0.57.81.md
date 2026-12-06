# Navidog 0.57.81

- Exasol parses hierarchical queries with CONNECT BY, START WITH, NOCYCLE, PRIOR, LEVEL, root values and path functions. Local analysis binds names in each query block and checks the version of FROM-less queries.
- Informix and GBase 8s track DATABASE, CLOSE DATABASE and BEGIN WORK in scripts. Name resolution follows the selected database and keeps explicitly remote metadata separate.
- Derby JDBC metadata now distinguishes generated expressions, always-generated identities and default-generated identities. The SQLite catalog preserves these facts for write validation.
- Adds 84 SQL fixtures for 13,956 total cases. GBase 8s 8.8 and Derby 10.17.1.0 supply native reference behavior. Exasol and Informix server validation remain pending.

## 数据库方言

- Exasol 支持层次查询、父级和根节点引用、循环标记、路径函数、字段绑定和编辑器补全。
- Informix 与 GBase 8s 支持脚本切库和关闭数据库。语义分析检查事务限界，并隔离远端目录。
- Derby 的 JDBC 字段元数据区分生成表达式与两种自增模式，刷新后可参与 INSERT、UPDATE 和 MERGE 检查。
