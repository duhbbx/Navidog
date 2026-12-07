# Quesail 0.57.89

- QuestDB `SAMPLE BY` recognizes explicit timestamp designation and diagnoses proven missing or descending timestamps in derived inputs.
- The analyzer checks `FILL(NONE)` combinations and counts a lower bound of distinct aggregate fill slots. `PREV(...)` retains its source argument in the AST and IR.
- Adds 20 SQL fixtures for 14,486 total. Native behavior was checked against QuestDB 9.1.0.

## 数据库方言

- QuestDB 检查采样的时间戳指定、已知排序和补点参数数量。
- `PREV(...)` 的参数进入 AST 和 IR。QuestDB 9.1.0 实库仍取当前聚合列的上一值。

## SQLite

- 查询结果可用 WHERE 筛选缓存中的数据，此功能使用隔离的内存结构。筛选保留 SQLite 字段亲和性及 NULL、空字符串和二进制值。
- 满足完整字段与主键条件的单表结果可进入结果编辑。提交时复核文件路径、目录版本、表定义和原值。
- 缓存 INSERT 保留整数、实数、文本中的空字符、空 BLOB 和 NULL，并检查重复列名与截断数据。数据工具位于结果区域。
- main 中无视图或触发器依赖的视图可在事务中重命名，保留显式字段列表与查询定义。函数目录按连接实际注册的名称和参数列出 SQLite 函数。

构建和离线检查通过后，对象操作矩阵标记为待核。实际数据库验收仍待执行。
