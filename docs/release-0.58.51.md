# Quesail 0.58.51

## English

- Browse Artemis addresses and queues with pagination, routing type, and consumer status through Jolokia.
- Preview queue messages without consuming them, using an Artemis selector or an exact user message ID.
- Publish text or Base64-encoded bytes to an existing queue or address. The broker returns the message ID.
- Follow new messages on an existing multicast-only address through a temporary STOMP subscription. The console origin must also route /ws to the same broker's STOMP acceptor.

## 简体中文

- 通过 Jolokia 分页浏览 Artemis 地址和队列，查看路由类型和消费者状态。
- 可使用 Artemis Selector 或用户消息 ID 预览队列消息，预览不消费消息。
- 可向现有队列或地址发送文本或 Base64 二进制消息，结果显示 Broker 返回的消息 ID。
- 可通过临时 STOMP 订阅读取现有纯组播地址的新消息。管理端点需将 /ws 转发到同一 Broker 的 STOMP 接入端口。
