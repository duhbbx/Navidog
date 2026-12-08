# Quesail 0.59.6

Model profiles open in a dedicated editor with explicit Save and Cancel actions. The editor separates connection details, request headers, and generation budgets. API providers can discover models after credentials are configured. Context budgets can use provider metadata or a custom value, and output budgets offer provider defaults, presets, and manual input.

Redis logical databases can be selected per conversation and authorized individually in MCP settings. Chat offers native key and document tasks for Redis and MongoDB, SQL tasks for relational drivers, and client or command examples for message brokers. Scoped MCP clients advertise only supported tools for the active database and access level.

## 中文

模型配置在独立窗口中编辑，通过「保存」或「取消」退出。连接信息、请求头和 Token 预算各自有页签。API 凭据就绪后会自动发现模型。上下文预算可采用接口返回的信息，也可手动设置。输出上限支持接口默认、预设与手填。

Redis 对话可切换逻辑库，并通过 MCP 设置逐库授权。聊天按数据源提供关系库 SQL、Redis 键、MongoDB 文档及消息队列客户端示例等任务。绑定库的 MCP 会话按驱动和权限展示可用工具。
