# Quesail 0.57.20

- Clear formatting status after SQL formatting succeeds in all shared SQL previews, query editors, object definition editors and query snippet editors.
- Also clear status when SQL already matches the selected style. Keep progress, failure and stale-result messages, and preserve single-step undo in editable SQL.

## 中文

- 全局移除 SQL 格式化后的成功提示，包括预览中的“SQL 已格式化”和编辑器中的全文、选区格式化提示。
- SQL 已符合当前格式时也不显示完成提示；保留进度、失败和过期结果提示，以及编辑器的一次撤销恢复能力。
