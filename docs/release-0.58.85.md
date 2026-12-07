# Quesail 0.58.85 · AI 助手与本地 Agent 工具

## 桌面 AI 助手

从全局工具栏或 **工具 → AI 助手** 打开。首次在「模型设置」填写支持 Chat Completions 的接口地址和模型名称，可先点「测试模型」。接口支持 HTTPS 和本机回环 HTTP。API 密钥保留在本次应用运行中，也可由启动环境变量 `QUESAIL_AI_API_KEY` 提供。

SQL 问答可生成、解释和审查 SQL。可按需附带当前编辑器选区、已缓存的表结构或同一连接与模型下的上一轮问答。点击「预览发送内容」可查看实际请求。问答记录保留在本次应用运行中。SQL 草稿在发送请求时的连接下打开为新查询页，由用户检查和执行。

## 给本机 Agent 使用

**AI 助手 → 本地工具 → 连接授权** 可以为每个连接选择「关闭」「仅结构」或「只读查询」。授权默认关闭，连接目标变更后需要重新授权。CLI 与 MCP 每次调用读取当时的授权。需要密码的连接使用 Quesail 已保存的加密凭据，或者由用户明确配置无密码认证。

| 授权入口 | 可用能力 |
|---|---|
| 仅结构 | 查看本地 SQLite、MySQL 系、PostgreSQL 系、Oracle / OceanBase Oracle、SQL Server 和达梦的表、视图与列结构。取决于本机驱动和数据库账户权限。 |
| 只读查询 | SQLite 支持单条受限 SELECT / WITH。SQLite、PostgreSQL、MySQL、MariaDB 支持指定列和行数的表采样。 |
| 关闭 | 工具不会发现或打开该连接。 |

远程表采样使用独立连接和服务端只读事务。PostgreSQL 采样限于支持的普通表和字段。MySQL、MariaDB 采样限于 InnoDB 基础表和普通列。可用首批远程驱动以客户端显示的选项为准。HTTP 或 SSH 隧道连接目前在本地 Agent 工具中显示为关闭。

在「本地工具」复制通用 MCP JSON 或 Codex TOML 配置，再加入所用客户端。配置包含可执行文件绝对路径和实际工作区。安装 Agent Skill 会在 `~/.agents/skills/quesail` 写入随应用提供的 Skill。已有不同内容时保留原文件。

`quesail-cli` 是 AI 工具入口，`quesail-sql` 是独立的 SQL 语法工具。以下命令可在包含 CLI 的安装目录运行，也可以把 CLI 所在位置加入 PATH。

```sh
quesail-cli connections
quesail-cli objects --connection <id> --filter orders
quesail-cli describe --connection <id> --schema public --object orders
quesail-cli sample --connection <id> --schema public --object orders --columns id --columns status --limit 10
printf '%s\n' 'SELECT count(*) FROM orders;' | quesail-cli query --connection <sqlite-id>
printf '%s\n' '解释窗口函数 ROW_NUMBER 的用途' | quesail-cli ask --dialect PostgreSQL
quesail-cli config --format codex
quesail-cli agent setup
```

用 `--data-dir` 选择自定义工作区。SQL 与问题从标准输入读取。成功结果默认以 JSON 返回。MCP 通过 stdio 启动，秘密和主机信息不进入连接列表。模型问答走用户配置的模型接口，MCP 则由所用 Agent 客户端启动。

## 参考与兼容取舍

- 采用 dbx 的独立本地工具、显式连接权限和 Skill 发布流程，用同一个工作区配置处理桌面授权、CLI 和 MCP。 [dbx MCP 文档](https://dbxio.com/en/docs/mcp)
- 连接凭据走 Quesail 已有的加密工作区，缺失或不可读时返回明确的修复提示。工具发现使用稳定列表，不受某个连接或插件是否存在的影响。 [dbx SSH 下凭据读取问题](https://github.com/t8y2/dbx/issues/16159) · [dbx MySQL 密码读取问题](https://github.com/t8y2/dbx/issues/13808) · [dbx 桥接启动问题](https://github.com/t8y2/dbx/issues/15386)
- 连接层权限直接显示有效授权，SQL 草稿保留请求时的目标。 [dbx 权限分配问题](https://github.com/t8y2/dbx/issues/16024) · [dbx 草稿标签页问题](https://github.com/t8y2/dbx/issues/15559)
