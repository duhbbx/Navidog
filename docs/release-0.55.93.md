# Quesail 0.55.93

## English

- Refresh SQL metadata after table design operations and requeue a snapshot discarded by a concurrent schema change. Connection error backoff still applies when a refresh actually fails.
- Trigger and query completion can pick up the refreshed catalog without another edit or a manual refresh.

## 简体中文

- 表结构保存后自动重新校验元数据。被并发结构变更作废的快照会重新排队，连接失败仍按原有的退避策略处理。
- 触发器和查询补全可自动切换到更新后的目录。
