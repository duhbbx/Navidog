# Quesail 0.58.7

- Edit mutable Apache Phoenix tables and eligible query results in Omid transactions. Batch changes verify the current row key and original values before applying UPSERT or DELETE.
- Generate test records, copy tables and indexes using native DDL, and export table data or Schema structures as SQL.
- Append nullable Phoenix primary-key columns and add or remove view columns with ALTER VIEW. Replace and call existing Java UDF registrations.
- Browse HBase table permissions with the Phoenix JDBC client and manage grants for HBase users and groups.

## 中文

- 支持在 Omid 事务中编辑 Phoenix 可写基表和符合条件的查询结果。批量提交前会核对行键和原始记录。
- 支持生成测试数据、按原生 DDL 复制表与索引，以及导出表数据或 Schema 结构。
- 支持在主键末尾追加可空字段、通过 ALTER VIEW 增删字段，以及替换和调用已注册的 Java UDF。
- 支持通过 Phoenix JDBC 客户端查看 HBase 表权限，并为 HBase 用户或用户组授予和撤销权限。

实库验收待核。覆盖 Omid 批量回滚、复合行键、不同 Schema 的结构重放、UDF JAR 部署及 HBase ACL。
