# Navidog 0.58.53

## English

- Preview Service Bus queue and subscription messages by exact starting sequence with the Azure AMQP SDK. Follow subsequent sequences or filter the bounded result by message ID.
- Publish text or Base64 messages to an existing queue or topic. Session ID, correlation ID, subject and message ID are optional.
- The connection's ARM token opens the catalog. Configure a separate Service Bus data-plane token in Advanced. Data operations require direct TLS access to the Azure namespace and the optional Go AMQP client.

## 简体中文

- 使用 Azure AMQP SDK 按起始序号预览队列和订阅消息，支持继续跟踪后续序号或按消息 ID 筛选。
- 可向现有队列或主题发布文本和 Base64 消息，支持指定会话、关联 ID、主题标记和消息 ID。
- 连接使用 ARM 令牌读取目录。在「高级」中可另填 Service Bus 数据令牌。数据操作需要通过 TLS 直连 Azure 命名空间，并包含 Go AMQP 客户端组件。
