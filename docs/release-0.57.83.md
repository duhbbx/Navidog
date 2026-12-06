# Navidog 0.57.83

- CUBRID models SET, MULTISET, LIST, and SEQUENCE declarations, brace literals, and collection constructors backed by queries. It binds collection predicates and reports invalid arithmetic, casts, and scalar writes.
- CrateDB parses object literals, binds nested object keys and array projections, and follows the session option for missing dynamic object keys. STRICT fields are checked independently.
- Adds 101 SQL fixtures for 14,136 total. Native behavior was checked against CUBRID 11.4.7 and CrateDB 6.5.1.

## 数据库方言

- CUBRID 支持集合类型、多域、集合字面量、多列查询构造器、成员关系和集合算术。
- CrateDB 支持对象字面量、数组对象字段投影、严格字段诊断和未知键会话选项。

## 星环 ArgoDB

- 支持 JDBC 数据库目录、查询和命令行、对象搜索、结构导出及角色授权。共享星环目录读取和 PL/SQL 对象入口。
- 接入 Holodesk 表与 Rowkey。写入按存储选择事务管理器，批量清空要求存储类型一致。行提交前核对表身份及原值。
- 支持细粒度索引目录、创建、按字段替换和删除，以及表和字段的原生结构变更。
- 支持普通视图管理及物化视图 2.0 的创建、查看、重建、刷新时机及删除。
- 开发验证使用构建和离线检查。不同服务器版本、权限与存储模式待核。

## References

- [ArgoDB JDBC 开发](https://www.transwarp.cn/doc/argodb/5.2/developer-guide--application-development--development-jdbc)
- [ArgoDB 数据库定义](https://www.transwarp.cn/doc/argodb/6.0/developer-guide--sql-reference--sql-reference-ddl--ddl-databases)
- [ArgoDB Rowkey 表](https://www.transwarp.cn/doc/argodb/6.0/developer-guide--advanced-features--rowkey-table)
- [ArgoDB 事务控制](https://www.transwarp.cn/doc/argodb/6.1/developer-guide--advanced-features--transaction)
- [ArgoDB 细粒度索引](https://community.transwarp.cn/article/1165)
- [ArgoDB 物化视图 2.0](https://www.transwarp.cn/doc/argodb/6.0/developer-guide--advanced-features--view-materialized-v2)
