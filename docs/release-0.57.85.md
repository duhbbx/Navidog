# Navidog 0.57.85

- The YDB frontend parses synchronous and asynchronous global secondary indexes, uniqueness, key and covering columns, and SELECT index views.
- The compiler tracks indexes across table alterations and reports missing indexes, invalid keys and dependencies on indexed columns.
- Adds 51 SQL fixtures for 14,243 total. Native behavior was checked against YDB 26.2.1.16.

## 数据库方言

- YDB 支持全局二级索引、覆盖列、索引新增及重命名和删除。查询可声明指定索引或主键访问路径。
- 脚本能校验已知索引名、索引列和主键冲突。目录不完整时交给服务器验证。
