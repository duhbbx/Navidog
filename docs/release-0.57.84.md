# Quesail 0.57.84

- Apache Drill applies session and system quoting settings to subsequent statements, including resumed editor snapshots. The lexer and formatter support backtick, double-quote, and bracket modes.
- Drill file table macros retain options and inline schema definitions in the model. The analyzer binds declared columns and defers other file columns to the engine.
- Adds 56 SQL fixtures for 14,192 total. Native replay used Drill 1.22.0.

## 数据库方言

- Apache Drill 支持会话和系统引号设置，以及跨语句的词法切换。重置会话设置后恢复系统模式。
- 支持文件表函数、内联字段类型和属性。内联结构的诊断映射到原 SQL 的字节范围。外部结构路径由服务端读取。

## Redis

- 逻辑库右键菜单提供键搜索、属性和导出。属性显示所选库的键数及连接模式，集群按主分片汇总。
- 搜索按 SCAN 分页返回结果，可从命中项直接打开对应键的类型化详情。
- 命令台提供带类型和空值的结果表、多命令结果切换、字段筛选、列跳转、复制及 CSV、JSON 导出。可设置行数上限，或重跑最近的读取命令。
- 逻辑库导出保留键的字节、原生序列化值和绝对过期时间。快照读取使用 Redis 7 及以上接口，单次最多 200 个键和 8 MiB。
- 使用构建与离线检查验证开发结果。实际 Redis 版本、权限和部署方式待核。

## References

- [Redis SELECT](https://redis.io/docs/latest/commands/select/)
- [Redis SCAN](https://redis.io/docs/latest/commands/scan/)
- [Redis DBSIZE](https://redis.io/docs/latest/commands/dbsize/)
- [Redis DUMP](https://redis.io/docs/latest/commands/dump/)
