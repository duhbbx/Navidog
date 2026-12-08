# Quesail 0.59.13

AI API conversations can submit structured SQL requests for desktop validation and execution. The assistant receives an execution receipt and can summarize the result. The execution trace shows tool steps, outcomes, and token usage.

Enable automatic memory suggestions for a connection, database, and schema from the AI tools menu. Quesail prepares a draft after three completed exchanges in that scope. You can review and edit it before saving it for future conversations. The Agent also preserves compact summaries of older tool results when it trims context.

## 中文

AI API 对话支持通过工具提交 SQL，由桌面端校验并执行。模型可以根据执行回执说明结果，执行过程会显示步骤、工具结果和 Token 用量。

在 AI 工具菜单的「当前范围记忆」中可开启自动整理。同一会话在该连接、数据库和 schema 范围内完成三轮问答后，Quesail 会生成建议。确认保存后，记忆可用于同一范围的后续对话。Agent 裁剪上下文时会保留较早工具结果的摘要。
