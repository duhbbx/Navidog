# Navidog 0.58.31

## 中文

- Apache Ignite 2.17 接入 Schema 属性、缓存表目录、字段与索引设计、用户视图和原生统计信息维护。索引替换会先建立并核对新索引。
- 数据页支持分页、筛选、CSV 导入导出、测试数据生成和简单查询结果编辑。写入要求 Calcite、启用事务感知的 JDBC 服务端和事务缓存。
- 对象搜索和查询补全读取并缓存对应 Schema 的目录。系统视图仅供查询。

## English

- Add Apache Ignite 2.17 schema properties, cache table metadata, column and index design, user views, and SQL statistics maintenance. Index replacement verifies the new index before removing the old one.
- Add paged data browsing, filtering, CSV transfer, sample data generation, and editing of simple query results. Transactional writes require Calcite, JDBC transaction support on the server, and a transactional cache.
- Object search and query completion use the catalog for the selected schema. System views are available for browsing.
