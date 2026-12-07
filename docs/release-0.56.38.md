# Quesail 0.56.38

- 新增 Apache RocketMQ 原生只读连接。填写 NameServer 地址，在导航树查看 Broker、Topic、队列、消费组和位点。
- 查询编辑器支持用 `{"op":"messages","topic":"orders","key":"order-42"}` 按 Key 查询消息。表格显示队列位点、时间、标签和消息体，查询不会提交消费位点。
- 已验证 RocketMQ 5.3.2 NameServer / Broker Remoting。Proxy 的管理能力、ACL 和 TLS 单独验收。
