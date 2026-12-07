# Quesail 0.58.49

## English

- List RabbitMQ consumers for a virtual host, with queue, channel, prefetch, acknowledgement mode, and activity.
- Publish UTF-8 or Base64 messages to an exchange or through the default exchange to a named queue. Inspect the broker's routing response.
- Inspect a bounded batch on eligible Classic queues with RabbitMQ Management's requeue mode. Filter by routing key. Requeued messages can be flagged as redelivered and can change order.

- Subscribe to existing Stream queues from the next, first, last, or an exact offset through a same-origin Web STOMP /ws endpoint. The bounded reader does not commit offsets. Binary messages require Web STOMP binary frame mode.

## 简体中文

- 按虚拟主机浏览 RabbitMQ 消费者，查看队列、通道、预取数量、确认模式和活动状态。
- 支持向交换机发布 UTF-8 或 Base64 消息，也可通过默认交换机路由到指定队列。结果显示 Broker 确认的路由状态。
- 可在符合条件的 Classic 队列中限量预览并重新入队，也可按路由键筛选。重新入队可能改变消息顺序，并标记为重新投递。
- 现有 Stream 队列支持从新消息、首尾位置或确切位点开始订阅。连接端点需在相同协议、主机和端口提供 Web STOMP 的 /ws。临时订阅不提交位点。读取二进制消息需要服务端配置 Web STOMP 二进制帧模式。
