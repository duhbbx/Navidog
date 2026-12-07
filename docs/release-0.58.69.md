# Navidog 0.58.69

- Custom JDBC and JDBCX table data and navigation can open the table designer for ordinary PostgreSQL 12+, H2 2.x, and HyperSQL 2.7.x tables.
- The designer previews and saves one supported change at a time: append an ordinary field, rename it, set or clear its default, or change nullability. It checks the catalog and columns again before issuing DDL.

## 中文

- 自定义 JDBC 和 JDBCX 可从表数据页或导航菜单打开表结构设计器，适用于 PostgreSQL 12+、H2 2.x 和 HyperSQL 2.7.x 的普通表。
- 设计器一次预览并保存一项受支持的变更，包括追加普通字段、重命名字段、设置或清除默认值，以及修改非空属性。执行 DDL 前会重新核对目录与字段。
