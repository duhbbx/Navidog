# Quesail 0.54.95

- Parse SQL Server `ALTER INDEX` with rebuild, reorganize, disable, configuration and resumable operations. Preserve partition selectors, compression ranges and low-priority lock waits in the AST and SQL model.
- Complete index names for the target table or view, schema-qualified relations after `ON`, supported actions and options, and tables, columns and functions inside scalar partition subqueries.
- Diagnose missing target relations when the catalog is current and complete, invalid option values and incompatible resumable rebuild options. Formatting and same-dialect generation preserve the operation. Fifteen valid statements passed Microsoft ScriptDom checks for source, formatted and regenerated SQL.

## 简体中文

- 支持 SQL Server `ALTER INDEX` 的重建、重组、禁用、设置及可恢复操作，并在 AST 与统一模型中保留分区、压缩范围和低优先级锁等待参数。
- 按目标表或视图补全索引，按架构补全关系名称，按操作补全选项。分区子查询中可补全表名、字段与函数。
- 当前元数据完整时可检查目标关系是否存在，并诊断选项值与组合错误。15 个正例的原始、格式化和同方言生成 SQL 通过 Microsoft ScriptDom 校验。
