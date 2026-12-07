# Quesail 0.55.95

## English

- Preserve PostgreSQL stored and virtual generated-column metadata in the local catalog. Column completion displays the generation mode.
- Diagnose explicit writes to generated columns in INSERT, INSERT SELECT, UPDATE, ON CONFLICT and MERGE. DEFAULT remains valid. The optimizer keeps virtual expressions in their original evaluation context.

## 简体中文

- 在本地目录中保存 PostgreSQL 存储和虚拟生成列的元数据，列名补全显示生成方式。
- 检查 INSERT、INSERT SELECT、UPDATE、ON CONFLICT 和 MERGE 对生成列的显式写入，保留 DEFAULT 的合法用法。优化器保留虚拟表达式原有的求值上下文。
