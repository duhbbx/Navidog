# Navidog 0.55.11

- Add typed SQL Server `CREATE STATISTICS` and `DROP STATISTICS` to the parser and SQL model, with native generation, ordered columns, and filtered statistics.
- Validate sampling options, filter columns and predicates, duplicate names, and drops that target index-owned statistics.
- Complete table and column names during creation, plus cached and script-declared statistics names during update and drop. Metadata reads use the existing bounded background collector.

## 中文

- 支持 SQL Server `CREATE STATISTICS` 与 `DROP STATISTICS` 的解析、统一模型、格式化及原生生成，覆盖列顺序和筛选条件。
- 检查采样选项、筛选表达式、重复名称及误删由索引管理的统计信息。
- 创建时补全目标表和列，更新或删除时补全缓存及当前脚本已声明的统计信息。目录读取由已有的后台元数据任务完成。
