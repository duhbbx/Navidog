# Quesail 0.58.86 · 只读 AI Agent、本机 AI CLI 和 MCP 权限

## 桌面 AI 助手

在 **工具 → AI 助手 → 模型设置** 中，可保存多套模型配置并在面板上切换。API 支持 OpenAI Chat Completions、OpenAI Responses 和 Anthropic Messages，可测试连接和读取接口提供的模型列表。也可选择本机 Codex CLI 或 Claude Code，使用各自已有的登录和订阅。API 密钥与自定义请求头可选择加密保存到本机工作区。

「问答」可生成、解释和审查 SQL。「只读 Agent」可在当前标签绑定的数据库范围内执行多轮查询，面板中展示调用及结果。当前选区、表结构、`@表名`、最近执行的错误和少量结果、SQL 文件、历史问答及 Skill 可按需加入。发送前可预览请求。草稿打开在发起请求时的连接中。问答记录可导出，跨重启保留需要主动开启。

可以保存提示词模板和全局约定，从 `~/.agents/skills` 或用户选择的目录把 Skill 正文附加到请求。使用模型 API 的只读 Agent 还可在本轮按需读取授权目录中的 Skill 及其文本资源。「安装 Agent Skill」将 Quesail 的数据库操作说明安装到通用 Skills 目录，并保留用户自行修改的版本。

## 数据库权限与审计

在 **AI 助手 → 本地工具 → 连接授权** 中为每个连接选择关闭、仅结构或只读查询。授权默认关闭。支持跨数据库的连接可进一步选择哪些数据库可见、哪些允许只读查询。切换连接目标后需要重新授权。

| 入口 | 可用范围 |
|---|---|
| 结构与对象 | SQLite、MySQL 系、PostgreSQL 系、Oracle / OceanBase Oracle、SQL Server、达梦、Db2、KingbaseES、GaussDB、UXDB、DuckDB、Firebird，以及 Redis 和 MongoDB 系的对应目录。实际能力跟随本机驱动、连接模式和账户权限。 |
| 结构化筛选、取样及聚合 | SQLite、PostgreSQL、MySQL、MariaDB 的普通表。支持指定字段、筛选、排序及按时间分组。 |
| 受限 SELECT | SQLite。PostgreSQL、MySQL、MariaDB 在连接授权开启「受限 SELECT」后，可执行受限 JOIN、聚合等读取。 |
| Redis / MongoDB | Redis 键扫描和有界值预览。MongoDB 集合列表、精确等值筛选、指定字段及有界文档读取。 |
| 只读快照 | SQLite、PostgreSQL、MySQL、MariaDB 支持在 MCP 中建立限时只读会话，多次读取可复用同一数据库快照。 |

在支持的连接上可启用「允许申请写入」。外部 Agent 可以送交单条 SQL 与说明。桌面用户从「审核 SQL」查看原文，决定拒绝或通过常规查询流程执行。只读 Agent 和标记为生产环境的连接保持只读。

MCP 支持 stdio 和绑定在 `127.0.0.1` 的 HTTP。HTTP 使用可轮换的 Bearer 令牌，令牌轮换后旧配置须更新。可逐项关闭工具，可选的调用历史保留调用时间、工具、连接、耗时和状态。桌面联动在显式开启后允许外部工具打开已授权的对象或 SQL 草稿。打开草稿不会执行 SQL。

## Agent CLI

`quesail-cli` 提供模型问答和数据库工具，`quesail-sql` 继续提供 SQL 语法工具。可在应用安装目录中找到两者。

```sh
quesail-cli doctor
quesail-cli capabilities
quesail-cli context --connection <id>
quesail-cli ask --profile <模型配置名> --connection <id> --file question.txt
quesail-cli ask --provider codex --connection <id> --file question.txt
quesail-cli select --connection <id> --file select.json --format csv
quesail-cli open --connection <id> --schema main --object orders
quesail-cli open-sql --connection <id> --file draft.sql
quesail-cli config --format codex
quesail-cli agent setup
```

启动 HTTP 可使用桌面「本地工具」，或在终端调用 `quesail-cli serve --port 5225`。MCP 配置可从桌面复制，或以 `quesail-cli config --transport http --port 5225` 获取。安装的外部客户端需要支持对应传输。单独启动的工具使用已保存的加密数据库凭据或显式无密码连接，跳板机的临时认证需从桌面启动只读 Agent。
