# Navidog 0.57.85

## Valkey

- 连接配置提供单机、Sentinel 和 Cluster 模式，支持导入 Valkey URI 和配置 TLS。
- Valkey 9.0 及以上的 Cluster 可通过 `cluster-databases` 启用多个逻辑库。连接到种子节点、分片或重定向目标时会选择配置的逻辑库。早期 Cluster 使用 db0。
- 逻辑库目录按版本展示编号，键数和属性可按主分片汇总。逐页查找键，可直接打开数据详情和可恢复的逻辑库快照导出。
- 共用命令行结构化结果、行数上限、停止、复制和只读命令重新运行。
- 开发验证使用构建和离线检查。实际服务器版本、ACL 与拓扑待核。

## References

- [Valkey Cluster specification](https://valkey.io/topics/cluster-spec/)
- [Valkey SELECT](https://valkey.io/commands/select/)
- [Valkey CLI](https://valkey.io/topics/cli/)
- [Valkey DUMP](https://valkey.io/commands/dump/)
