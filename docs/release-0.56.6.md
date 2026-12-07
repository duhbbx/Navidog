# Quesail 0.56.6

## 中文

- 长脚本的 SQL 补全跳过光标前明显只读的简单 SELECT，避免它们耗尽跨语句上下文分析预算。
- 需要解析的声明、DDL、SELECT INTO、会话指令和函数调用仍按原顺序处理。字节、词法单元、复杂语句数量和取消限制继续生效。

## English

- Completion in long scripts skips preceding plainly read-only SELECT statements so they do not exhaust the script-context analysis budget.
- Declarations, DDL, SELECT INTO, session commands, and callable expressions still use the regular ordered analysis. Byte, token, complex-statement, and cancellation limits remain in force.
