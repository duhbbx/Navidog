# Navidog 0.58.63

- Qdrant results support editing a point’s payload or vectors and deleting a point. Navidog rechecks the physical collection, shard key and point before writing.
- Writes wait for Qdrant to acknowledge completion and reread the point. Point IDs preserve their full unsigned range.

## 中文

- Qdrant 查询结果可右键编辑点的 Payload、向量，或删除所选点。提交前核对实际集合、分片键和当前记录。
- 写入等待服务端确认并重新读取。点 ID 保留完整的无符号整数范围。
