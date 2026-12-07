# Quesail 0.58.89

## AI conversation panel

- A compact toolbar and bottom composer leave more room for replies. The composer includes the current query scope, model and provider switcher, Ask and read-only Agent modes, SQL operations, and a context menu for attachments and request preview.
- Assistant replies render Markdown headings, emphasis, lists, tables, and fenced code blocks. Copy and export preserve the original Markdown. SQL drafts stay bound to the original request scope. Preferences can open a new tab or append to a matching query editor.
- Type `@` to find tables and views from the current query scope's loaded metadata. Choosing a suggestion explicitly attaches the matching structure.

## AI providers

- Preferences → AI has one provider dropdown for hosted API presets, compatible endpoints, Ollama, Codex CLI, and Claude Code. Choosing a preset fills in the protocol, endpoint, and authentication mode. Endpoint and model fields remain editable.

## AI preferences

- Set whether to include a preview of the first five query rows by default, choose the destination editor for SQL drafts, and configure automatic Skill use and an additional local Skill directory.
- Set a global API retry limit or use each model’s limit. Global instructions apply to every request, and one or more saved prompt templates can be selected in the composer.

## 中文

- 右侧 AI 面板改用紧凑工具栏和底部输入区。可就地切换模型、Ask 与只读 Agent，并从附件菜单选择请求上下文。
- 回复支持 Markdown 标题、强调、列表、表格和代码块，复制和导出保留原文。打开 SQL 草稿仍使用发起请求时的连接。
- 输入 `@` 可从当前范围已加载的表和视图中选择对象，并附带对应结构。
- 首选项 → AI 统一提供商下拉，覆盖云端接口、兼容接口、本机 Ollama 及已接入的 CLI，选择预设后自动填写对应字段。
- 可设置默认附带前 5 行查询结果、草稿目标编辑器、自定义 Skill 目录、Agent 自动使用 Skill、全局 API 重试次数，以及全局指令和可多选的场景 Prompt 模板。
