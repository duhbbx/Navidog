# Navidog 0.58.27

## 中文

- H2 2.1 Legacy 的手工 JDBC 连接接入 Schema、表和字段设计、表数据页、事务编辑、查询结果编辑、普通视图、ALIAS、触发器、序列和账号管理。
- 支持 H2 原生表脚本导出、表复制、CSV 导入导出、统计分析和缓存 WHERE。H2 2.1 的目录按原生能力省略物化视图。
- 两种 H2 连接都可将已存在记录中的字段设为声明的默认值。查询结果编辑在提交前核对目标表目录身份和原记录。

## English

- Enable schema navigation, table design, data grids, transactions, editable query results, views, aliases, triggers, sequences and account management for manual JDBC H2 2.1 Legacy connections.
- Add native table script export, projection copies, CSV tools, analysis and cached WHERE. H2 2.1 has no materialized-view entries.
- Restore declared defaults in either H2 edition. Check the table catalog identity and original row before applying query-result edits.
