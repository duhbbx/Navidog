# Navidog 0.55.6

- SQL Server `UPDATE STATISTICS` has a typed AST and IR for sampling, partition ranges, recomputation and update options. Formatting and native SQL generation preserve the target and the written options.
- The editor completes target relations, known index names and clause options. Diagnostics identify unavailable targets, conflicting modes, out-of-range sample percentages and invalid partition ranges.

## 简体中文

- SQL Server 的 `UPDATE STATISTICS` 支持结构化解析，覆盖采样、分区范围、重新计算和更新选项。格式化及原生 SQL 生成会保留目标对象和已有选项。
- 编辑器可补全目标表、已知索引名称和语法选项，并检查目标不存在、模式冲突、采样比例越界及分区范围无效等问题。
