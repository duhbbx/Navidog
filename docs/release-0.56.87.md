# Quesail 0.56.87

## 中文

- 数据库命令行根据目录元数据补全数据库、表、视图、字段和其他受支持的对象。MySQL 系列和 SQL Server 命令行在执行 `USE` 后跟随会话当前数据库。
- 移除输入提示符，查询输出按实际列宽对齐，宽结果可以横向滚动。
- 在「首选项 → 数据库命令行」分别调整输入和输出字号，并设置最大输入行数、结果行数和输出保留行数。

- 在 Redis 或 Valkey 连接菜单选择「浏览 Redis 键」，或双击导航树里的「键」。工作台支持按模式扫描、续扫、停止和前缀树。列表保留二进制键的原始标识。连接恢复时保留匹配模式和视图，可手动发起扫描。
- 键详情按 String、Hash、List、Set、ZSet、Stream 展示字段和 TTL。支持 JSON 格式化、标准 Base64 查看、分页、Score 区间与顺序，以及 Stream 消费者组。
- 连接表单可导入 redis:// 和 rediss:// 地址。TLS 校验证书链与服务器身份，支持自选 CA，并可与 SSH 隧道组合。连接、写入和读取超时可分别设置。
- Redis 连接支持应用侧只读。生产分组的命令会话应用只读规则，浏览器突出显示环境。驱动拦截 KEYS、FLUSHDB 和 FLUSHALL，读取仍受服务器 ACL 控制。

[Redis 工作台路线图](redis-roadmap.md)

## English

- The database command console completes databases, tables, views, columns, and other supported objects from catalog metadata. On the MySQL family and SQL Server, completion follows the current database after `USE`.
- The input prompt is removed. Query results align by rendered column width and scroll horizontally when needed.
- Preferences → Database Command Console provides independent input and output font sizes, a command line limit, a query result row limit, and an output retention limit.
