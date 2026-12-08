# Quesail 0.59.18

The AI conversation keeps visible text from the model before each tool call in a collapsible Model progress section. When encrypted conversation history is enabled, the section remains available after reopening the conversation.

The desktop Agent can use the database error to correct and retry SQL once after a confirmed rollback. The corrected batch goes through the usual authorization and execution checks.

## 中文

AI 对话会在「模型进度」中保留模型调用工具前公开输出的文字。开启加密问答历史后，重新打开对话仍可展开查看。

数据库确认事务回滚后，桌面 Agent 可根据报错修正 SQL，并按现有授权和执行规则重试一次。
