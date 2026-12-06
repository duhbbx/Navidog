# Navidog 0.57.84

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
