# Quesail 0.58.57

## English

- Custom JDBC and JDBCX now discover the active catalog, schemas, tables, views, columns, keys and available routine parameters through JDBC metadata.
- The data pane supports bounded pages, column filters, WHERE expressions, multi-column sorting, automatic refresh and object properties. Query results can also be filtered locally.
- Export table CSV files and dictionaries. Supported transactional tables also offer CSV import and editing from simple, fully qualified query results.
- For supported transactional products, table edits require a full primary key and supported scalar fields. Quesail rechecks the original record inside a serializable transaction before updating or deleting it.

## 简体中文

- 自定义 JDBC 和 JDBCX 通过驱动元数据读取当前 Catalog、Schema、表、视图、字段、键及例程参数。
- 数据页支持分页、按列筛选、自定义 WHERE、多列排序、定时刷新和对象属性。查询结果也支持离线条件筛选。
- 支持导出表 CSV 和数据字典。支持事务编辑的表也可导入 CSV，并可在简单的全限定名查询结果中编辑记录。
- 对支持事务编辑的数据库，有完整主键和可绑定标量字段的表可以修改。在可串行化事务内核对原记录后再更新或删除。
