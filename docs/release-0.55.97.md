# Navidog 0.55.97

## English

- Parse and format TiDB table TTL, including rules written in TiDB feature comments, TTL_ENABLE, TTL_JOB_INTERVAL, and REMOVE TTL. Completion offers temporal columns, interval units, and available options.
- Track the TTL column across schema changes. Report known incompatible column types and refuse conversion to engines without a verified retention policy. TiDB 8.5.7 verification covered nine native emit/format round-trips and 16 matching rejections.
- Verify PostgreSQL generated-column metadata and cache persistence using the driver's native error reporting behavior.

## 简体中文

- 支持 TiDB 表 TTL 的解析与格式化，覆盖特性注释、TTL_ENABLE、TTL_JOB_INTERVAL 和 REMOVE TTL。按上下文补全日期时间列、时间单位及可用选项。
- 跟踪表结构变更后的 TTL 列，检查已知不兼容的字段类型，缺少等价清理策略时停止跨库转换。在 TiDB 8.5.7 实库验证了 9 个回写及格式化往返用例和 16 个拒绝用例。
- PostgreSQL 元数据测试按驱动的实际错误返回方式检查生成列写入和缓存回读。
