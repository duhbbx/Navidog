# Quesail 0.58.99

When the AI assistant cannot execute SQL due to missing permissions, **Configure connection authorization** opens MCP preferences at the connection used by the request. For drivers with per-database permissions, the database scope dialog pre-fills the request’s database. Changes take effect when you save preferences.

Fixed missing actions for opening SQL drafts and copying Markdown after a reply.

HighGo’s bundled Oracle and MySQL compatibility schemas follow the Show System Objects preference in the navigation tree and schema picker. The public schema and custom schemas with similar names remain visible.

## 中文

AI 助手因授权不足无法直接执行 SQL 时，可点击「配置连接授权」，在 MCP 首选项中定位到本次请求使用的连接。支持按库授权的驱动会在「数据库范围」中预填目标库名。授权修改在保存首选项后生效。

修复回复结束后「打开 SQL 草稿」和「复制 Markdown」操作可能未显示的问题。

瀚高自带的 Oracle 和 MySQL 兼容模式会随「显示系统对象」设置显示或隐藏，适用于导航树和模式下拉。public 和名称相似的自建模式仍然可见。
