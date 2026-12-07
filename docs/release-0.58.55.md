# Quesail 0.58.55

## English

- Publish text or Base64-encoded bytes to a concrete MQTT topic using QoS 1 and view the broker's PUBACK. MQTT 3.1.1 acknowledgements alone do not prove that a subscriber received a message.
- Browse topic names observed in retained messages and open bounded subscriptions by topic or wildcard filter. Inspect payloads, QoS and retain flags, with a separate clean MQTT session.
- Filter sampled results in the grid. Retained topic discovery reflects messages visible to the connection's permissions.

## 简体中文

- 支持通过 QoS 1 向 MQTT Topic 发布文本或 Base64 二进制消息，并显示 Broker 的 PUBACK 确认。订阅者是否收到消息仍需在订阅端核对。
- 支持从保留消息发现 Topic，以独立的清理会话按 Topic 或通配符订阅，查看消息体、QoS 和保留标记。
- 支持在结果表格筛选样本。保留 Topic 发现受当前连接权限限制。
