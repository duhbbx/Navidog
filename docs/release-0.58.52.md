# Quesail 0.58.52

## English

- Publish text to an existing Amazon SQS queue, with FIFO group and deduplication IDs when applicable. Verify the acknowledgement and body checksum.
- Receive a bounded preview or use long polling with zero visibility timeout. Filter the received batch by message ID and inspect its sequence and properties.
- Receive increments the delivery count. Queues configured with automatic dead-letter redrive are excluded from the preview.

## 简体中文

- 支持向现有 SQS 队列发布文本。FIFO 队列可填写消息组和去重 ID，结果会验证消息 ID 和正文摘要。
- 可接收预览或长轮询一批消息，使用 0 秒可见性超时，可按消息 ID 过滤并查看序号及属性。
- 接收会增加消息接收次数。启用自动死信转移的源队列无法执行此预览。
