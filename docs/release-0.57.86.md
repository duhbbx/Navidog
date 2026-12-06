# Navidog 0.57.86

- QuestDB parses ASOF, LT, and SPLICE joins, the first source's timestamp designation, same-name column keys, and ASOF/LT tolerance.
- The analyzer checks proven timestamp ordering, bound key types, and tolerance limits for microsecond and nanosecond timestamps. Derived output preserves QuestDB's documented and observed column naming.
- Adds 53 SQL fixtures for 14,296 total. Native behavior was checked against QuestDB 9.1.0.

## 数据库方言

- QuestDB 支持三种时间序列连接、连接键校验、指定时间戳继承与容差边界。
- 派生表可引用 QuestDB 自动生成的重复列后缀。未知元数据交给数据库验证。

## IBM Db2 LUW

- Schema 菜单增加命令行入口。表菜单提供数据和结构导出、导入、复制、权限、统计信息收集、重组和关系模型入口。
- 表空间可设置自动增长、增长量、容量上限和预取大小。调整增长前校验存储类型和成员设置。在线迁移可为表指定数据、索引和长数据表空间。
- 函数和存储过程按 `SPECIFIC NAME` 核对身份并重验证，视图和触发器按名称核对。PL/SQL 包使用模块级重验证，诊断来自 `SYSCAT.INVALIDOBJECTS`。包体可按原始编译环境重新编译。
- PL/SQL 包公开成员来自 `SYSCAT.ROUTINES`，函数使用带类型的参数调用，存储过程可返回输出参数和结果集。
- Db2 查询结果支持离线条件筛选。缓存 SQL 导出保留十进制浮点数、布尔值、XML 和二进制值。
- 原生表结构导出使用 Db2 的结构导出过程。带数据的 SQL 脚本适用于可完整重建的普通表。

构建和离线检查通过后，对象操作矩阵标记为待核。实际数据库验收仍待执行。
