# Quesail 0.58.94

- The AI sidebar can follow the active query, table or object tab. A request carries the known connection scope and active object, and an in-flight request stays bound to its original target.
- Use the context button above the prompt to pin a connection, database and schema for the current conversation or resume following the active tab. The selector uses workspace catalogs and existing connection scopes. Saved conversations retain their pinned target.
- The attachment menu can include the SQL at the cursor. AI preferences can enable that attachment by default. Query-result previews still use their own setting.

## 中文

- AI 侧栏可以跟随当前查询、表数据或对象标签页，发送时带上已知的连接范围和对象。请求发出后固定在原目标。
- 输入框上方的上下文按钮可为当前对话指定连接、数据库和模式，也可以切回跟随标签页。选择器会显示工作区已知的库和授权范围。保存的对话会保留指定目标。
- 附件菜单可附带光标所在的 SQL。AI 首选项可设置默认附带。查询结果预览仍由单独开关控制。
