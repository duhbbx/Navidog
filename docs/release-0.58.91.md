# Quesail 0.58.91

- Ask and Agent show all retained turns in one scrollable conversation. Quesail sends up to eight recent successful turns from the current conversation when the connection, database, schema, and model match. The attachment menu can turn off history for subsequent requests.
- Replies appear as text arrives from streaming Chat Completions, Responses, or Anthropic Messages APIs. Compatible endpoints can return regular JSON. Quesail also displays reply events made available by local CLIs.
- Reply styling adds clearer headings, spacing, tables, and highlighted SQL, JSON, Python, shell, and JavaScript/TypeScript code. Each reply retains its own Markdown copy and SQL draft actions.
- Agent can execute an authorized, restricted read-only SQL statement. SQLite uses the read-only query grant. PostgreSQL, MySQL, and MariaDB require the additional restricted SELECT option. With an API model and write-review authorization, Agent can submit a single DML or supported DDL proposal for manual approval and execution in Quesail.

Protocol references [Chat Completions](https://developers.openai.com/api/reference/resources/chat), [Responses streaming events](https://developers.openai.com/api/reference/resources/responses/streaming-events), and [Messages streaming](https://platform.claude.com/docs/en/build-with-claude/streaming).

## 中文

- 同一个会话按顺序显示多轮问答。默认附带连接、数据库、模式和模型均匹配的最近成功问答，最多八轮，可在附件菜单关闭。
- 支持流式协议的模型边输出边渲染 Markdown。回复优化了标题、段落、表格和代码块，并为 SQL、JSON、Python、Shell 和 JavaScript/TypeScript 提供语法高亮。
- Agent 菜单提供「执行只读 SQL」和「申请写入审核」。SQLite 使用只读查询授权，PostgreSQL、MySQL 和 MariaDB 还需启用受限 SELECT。支持的写入语句可由 API 模型提交，随后在桌面审核并执行。
