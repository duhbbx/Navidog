# Quesail 0.59.23

Agent validation for HighGo and PostgreSQL uses table declarations earlier in the same script to resolve column and routine parameter references.
Functions declared with `RETURNS trigger` go through function analysis.

## 中文

瀚高与 PostgreSQL 的 Agent 执行前校验会利用同一脚本中前面的建表定义，区分函数参数和表字段。
声明 `RETURNS trigger` 的触发器函数会进入函数解析流程。
