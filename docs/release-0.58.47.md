# Quesail 0.58.47

## English

- Browse Pulsar tenants, namespaces, persistent and non-persistent topics, and partitions. Inspect subscription type, consumer count, and backlog.
- Publish UTF-8 or Base64 payloads to an existing topic. Confirm the complete topic name and inspect the message ID returned by Pulsar.
- Read new or retained messages through a temporary WebSocket reader. A reader can resume after a message ID or filter by message key. The reader uses its own temporary subscription.
- The message panel requires Qt WebSockets and the Pulsar WebSocket service on the configured endpoint. The Admin API remains available in builds without Qt WebSockets.

## 简体中文

- 按 Tenant 和 Namespace 浏览 Pulsar 的持久 Topic、非持久 Topic 和分区，查看订阅类型、消费者数及积压。
- 向已有 Topic 发布 UTF-8 或 Base64 消息，核对完整 Topic 名称并查看 Pulsar 返回的消息 ID。
- 使用临时 WebSocket Reader 查看新消息或保留消息，可从消息 ID 继续读取或按键筛选。Reader 使用独立的临时订阅。
- 消息操作需要 Qt WebSockets，连接所用的 Pulsar 端点也须开启 WebSocket 服务。管理 API 可继续浏览目录。
