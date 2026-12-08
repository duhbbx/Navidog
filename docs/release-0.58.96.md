# Quesail 0.58.96

SQL review requests appear below the AI reply with the target database, exact script, and controls to approve and execute or reject. The conversation shows execution status. The conversation menu can also display pending external MCP requests.

Select **Agent → Execute SQL directly** to run a displayed script in one click without creating a review request. Data Write allows supported DML. Full Access also permits supported DDL. Execution uses the original database scope, current connection permissions, and the desktop query safety checks.

The same conversation keeps recent turns when its connection, database, or model ID changes within the current provider configuration. Earlier targets and desktop SQL outcomes are included. Long replies are excerpted to fit the request budget, and interrupted turns retain the user’s question. Typing `@` looks up tables and views in the current database and updates the suggestions when metadata arrives.

## 中文

SQL 写入申请显示在对应的 AI 回复下方，可查看目标数据库和完整脚本，在对话内批准执行或拒绝。执行状态也显示在对话中。外部 MCP 的待审核申请可从对话菜单查看。

选择 **Agent → 直接执行 SQL** 后，可在对话里点击执行完整脚本，跳过待审队列。「数据读写」允许受支持的 DML，「完全访问」还允许受支持的 DDL。执行时会校验原数据库范围和当前连接权限，并沿用桌面的 SQL 风险检查。

同一会话切换连接、数据库或当前提供商配置下的模型 ID 后，仍会带上近期问答，同时保存历史目标库和桌面的 SQL 执行状态。长回复按预算节选，中断的轮次也会保留问题供后续追问。输入 `@` 会查找当前库的表和视图，元数据加载后自动更新候选。
