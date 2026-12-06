# Navidog 0.57.81

- Exasol parses hierarchical queries with CONNECT BY, START WITH, NOCYCLE, PRIOR, LEVEL, root values and path functions. Local analysis binds names in each query block and checks the version of FROM-less queries.
- Informix and GBase 8s track DATABASE, CLOSE DATABASE and BEGIN WORK in scripts. Name resolution follows the selected database and keeps explicitly remote metadata separate.
- Derby JDBC metadata now distinguishes generated expressions, always-generated identities and default-generated identities. The SQLite catalog preserves these facts for write validation.
- Adds 84 SQL fixtures for 13,956 total cases. GBase 8s 8.8 and Derby 10.17.1.0 supply native reference behavior. Exasol and Informix server validation remain pending.

## 数据库方言

- Exasol 支持层次查询、父级和根节点引用、循环标记、路径函数、字段绑定和编辑器补全。
- Informix 与 GBase 8s 支持脚本切库和关闭数据库。语义分析检查事务限界，并隔离远端目录。
- Derby 的 JDBC 字段元数据区分生成表达式与两种自增模式，刷新后可参与 INSERT、UPDATE 和 MERGE 检查。

## Apache Kylin

- 通过 Kylin JDBC 项目连接浏览 Schema、表和字段，支持查询、结果筛选、分页、目录搜索、数据字典与 CSV 导出。
- 使用 Kylin 公共 REST API 管理项目、来源表、逻辑视图、内部表、用户及权限。内部表批量操作先确认对象身份，再逐表重新核对和提交。
- 逻辑视图及内部表功能由服务器配置和权限决定。传统行级 DML、表空间、存储过程及触发器不属于 Kylin JDBC 工作区。
- 构建与离线用例覆盖 JDBC 项目地址、API 请求、响应解析和目录元数据。实际服务端操作待核。

## References

- [Kylin JDBC](https://kylin.apache.org/docs/integration/jdbc/)
- [Kylin REST API](https://kylin.apache.org/docs/restapi/intro/)
- [Kylin logical views](https://kylin.apache.org/docs/datasource/logical_view/)
