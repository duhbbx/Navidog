# Quesail 0.58.10

- Run instant and range MetricsQL queries on single-node VictoriaMetrics or a cluster tenant.
- Browse time-series samples with metric labels as columns. Apply local WHERE filters to cached results.

## 中文

- 支持在 VictoriaMetrics 单节点或集群租户中执行 MetricsQL 即时查询和范围查询。
- 结果集按列展示采样时间、指标值与标签，可使用本地 WHERE 筛选。非有限值显示在 `non_finite` 列。

直接输入 MetricsQL 执行即时查询。范围查询可以使用以下命令格式。

```json
{"operation":"queryRange","query":"up","start":"-1h","step":"30s"}
```

实库验收待核。覆盖单节点与集群租户、即时查询、范围查询及服务错误。
