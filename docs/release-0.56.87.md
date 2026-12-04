# Navidog 0.56.87

- 在 Redis 或 Valkey 连接菜单选择「浏览 Redis 键」，或双击导航树里的「键」。工作台支持按模式扫描、续扫、停止和前缀树。列表保留二进制键的原始标识。连接恢复时保留匹配模式和视图，可手动发起扫描。
- 键详情按 String、Hash、List、Set、ZSet、Stream 展示字段和 TTL。支持 JSON 格式化、标准 Base64 查看、分页、Score 区间与顺序，以及 Stream 消费者组。
- 连接表单可导入 redis:// 和 rediss:// 地址。TLS 校验证书链与服务器身份，支持自选 CA，并可与 SSH 隧道组合。连接、写入和读取超时可分别设置。
- Redis 连接支持应用侧只读。生产分组的命令会话应用只读规则，浏览器突出显示环境。驱动拦截 KEYS、FLUSHDB 和 FLUSHALL，读取仍受服务器 ACL 控制。

[Redis 工作台路线图](redis-roadmap.md)
