# Navidog 0.56.92 · Redis 高可用、诊断与数据交换

- **P1 高可用和会话。** Redis 连接可选择单机、Sentinel、Cluster。配置额外种子节点和独立 Sentinel 认证，Cluster 分片分别扫描。通过键浏览器打开的命令台会获得最近扫描的键建议。每个命令标签单独维护 `SELECT` 后的会话库，键浏览器使用打开时选择的库。
- **P1 键维护。** 六种基础数据类型提供编辑入口。TTL 及删除支持单键和完整扫描得到的前缀范围。确认前固定键清单，执行时重新核对内容和过期时间，逐项显示结果。
- **P2 诊断。** Redis 工具可按节点刷新 INFO、查看 Cluster 槽位与复制关系、读取慢日志和客户端列表。内存和 LFU 排行基于有界采样。短时 MONITOR 使用独立连接，仅显示命令名，在只读和生产连接中关闭。
- **P3 数据交换。** JSON 和 CSV 导出保留键、Redis 序列化值和绝对过期时间。JSON 导入可以预览。RDB 分析使用本机 `redis-check-rdb`。仅含 db0 的小型 RDB 可在本机临时 Redis 中预检，确认后再恢复到目标库。恢复跳过已存在和已过期的键。

快照维护和导入预检需要支持 `EVAL_RO` 和 `PEXPIRETIME` 的 Redis 7 或兼容版本。单次维护和数据交换最多 200 个键和 8 MiB 的 Redis 序列化数据。RDB 恢复还需要本机 `redis-server`，macOS 会查找 PATH 及 Homebrew 标准目录。Cluster 使用 db0，跨槽命令遵循 Redis 自身的限制。

[Redis 工作台路线图](redis-roadmap.md)
