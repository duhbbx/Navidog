# Quesail 0.59.5

Update checks read the redirect from GitHub's public latest-release page. A REST API cooldown from an older build no longer affects the public-page check.

The AI composer has searchable menus for the connection, target database and schema. A chosen target stays with its conversation. The connection menu can return the conversation to the active tab.

macOS packages built with managed hiredis now ship the Redis and Valkey runtime and its license. The driver manager distinguishes a missing release from a GitHub rate limit.

## 中文

更新检查从 GitHub 公开的最新发布页读取正式版本，旧版 REST API 的限流记录不再影响检查。

AI 输入区可直接搜索和切换连接、目标库及模式。选中的目标按对话保留，也可在连接菜单中切回跟随当前标签页。

启用托管 hiredis 的 macOS 安装包内置 Redis 和 Valkey 原生组件及许可证。驱动管理器会分别提示组件未发布和 GitHub 限流。
