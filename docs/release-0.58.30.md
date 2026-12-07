# Navidog 0.58.30

## 中文

- Apache Ignite 3.1 接入用户 Schema、系统视图、表、字段、主键和辅助索引导航。表设计支持原生字段变更、HASH 和 SORTED 索引，以及新表的分布区、存储配置与共置字段。
- 数据工作台支持分页、筛选、排序、CSV、测试数据生成及简单查询结果编辑。写入以原生事务核对表身份和完整行值。
- 对象搜索采用按 Schema 缓存的目录，可选字段和数据搜索。结构预览显示目录能还原的建表与索引 SQL。

## English

- Add Apache Ignite 3.1 schema, system view, table, column, primary key, and index navigation. Table design supports native column changes, HASH and SORTED indexes, and distribution zone, storage profile, and colocation settings at creation.
- Add paged data browsing, filters, sorts, CSV tools, sample data generation, and editing of simple query results. Writes verify the table identity and original row values in a native transaction.
- Object search uses cached catalogs scoped to the schema, with optional column and data search. The structure preview generates table and index SQL from the metadata available to the client.
