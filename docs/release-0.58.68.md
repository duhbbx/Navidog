# Quesail 0.58.68

- Custom JDBC and JDBCX can export cached table pages and query results as INSERT scripts for PostgreSQL, SQL Server, H2, HyperSQL and Derby. The JDBC session supplies the product identity when it returns each result.
- Table-page exports omit generated fields and preserve supported identity values. CSV and JSON are available for other products.

## 中文

- 自定义 JDBC 和 JDBCX 可以将 PostgreSQL、SQL Server、H2、HyperSQL 和 Derby 的表数据页及查询结果缓存导出为 INSERT 脚本。生成语句时使用返回该结果的 JDBC 会话所报告的数据库产品。
- 表数据页导出会跳过生成字段，并保留支持显式写入的标识值。其他产品可以导出 CSV 和 JSON。
