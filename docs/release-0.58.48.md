# Quesail 0.58.48

## English

- Expand a RocketMQ Topic's offsets to browse individual Broker queues. Preview messages by exact queue offset or search by message key.
- Follow a queue for a bounded interval through the Broker's queue index and message lookup APIs. Existing consumer groups keep their offsets.
- Publish UTF-8 or Base64 payloads to an existing regular queue. Use a writable profile, confirm the complete Topic name, and inspect the Broker acknowledgement.

## 简体中文

- 展开 RocketMQ Topic 的位点目录，查看各 Broker 队列。可按精确队列位点预览，也可按消息键查找。
- 使用 Broker 的队列索引和消息查询接口，在指定时间内连续预览队列消息。已有消费组的位点保持原样。
- 可向已有普通队列发布 UTF-8 或 Base64 消息。使用可写连接，核对完整 Topic 名称并查看 Broker 确认结果。
