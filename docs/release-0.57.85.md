# Quesail 0.57.85

- The YDB frontend parses synchronous and asynchronous global secondary indexes, uniqueness, key and covering columns, and SELECT index views.
- The compiler tracks indexes across table alterations and reports missing indexes, invalid keys and dependencies on indexed columns.
- Adds 51 SQL fixtures for 14,243 total. Native behavior was checked against YDB 26.2.1.16.

## 数据库方言

- YDB 支持全局二级索引、覆盖列、索引新增及重命名和删除。查询可声明指定索引或主键访问路径。
- 脚本能校验已知索引名、索引列和主键冲突。目录不完整时交给服务器验证。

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
