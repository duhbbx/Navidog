# Navidog 0.58.54

## English

- Publish text, Base64-encoded bytes, and message attributes to existing Google Cloud Pub/Sub topics. View the assigned message ID.
- Read a bounded batch through a pull subscription, or open a temporary subscription to observe new messages on a topic. Temporary subscriptions expire after a day of inactivity if cleanup fails.
- Inspect payloads and attributes, and filter the sampled batch by message ID or ordering key. Pulling from an existing subscription temporarily leases messages. Subscriptions with ordering or dead-letter policies are excluded from existing-subscription preview.

## 简体中文

- 可向现有 Google Cloud Pub/Sub Topic 发布文本、Base64 二进制消息和属性，并查看服务端消息 ID。
- 可在现有 Pull 订阅中读取一批消息，或为 Topic 创建临时订阅观察新消息。清理失败时，临时订阅会在一天不活动后过期。
- 支持查看消息体和属性，按消息 ID 或排序键筛选。读取已有订阅会暂时占用消息。已有订阅启用了消息排序或死信策略时，使用 Topic 的临时订阅检查。
