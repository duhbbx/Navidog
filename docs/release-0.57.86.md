# Navidog 0.57.86

- QuestDB parses ASOF, LT, and SPLICE joins, the first source's timestamp designation, same-name column keys, and ASOF/LT tolerance.
- The analyzer checks proven timestamp ordering, bound key types, and tolerance limits for microsecond and nanosecond timestamps. Derived output preserves QuestDB's documented and observed column naming.
- Adds 53 SQL fixtures for 14,296 total. Native behavior was checked against QuestDB 9.1.0.

## 数据库方言

- QuestDB 支持三种时间序列连接、连接键校验、指定时间戳继承与容差边界。
- 派生表可引用 QuestDB 自动生成的重复列后缀。未知元数据交给数据库验证。
