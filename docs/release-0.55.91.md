# Quesail 0.55.91

## English

- Added Db2 LUW SET CURRENT ISOLATION, including RESET and documented long forms. The IR carries session isolation across COMMIT and ROLLBACK and keeps an explicit statement clause separate.
- Support WITH UR, CS, RS and RR on INSERT, UPDATE and DELETE, including INSERT SELECT. Added contextual completion, formatting and native round-trips. The local planner defers isolation-sensitive work to Db2.
- Use SET SCHEMA or SET CURRENT SCHEMA for assignments. CURRENT_SCHEMA remains usable as an expression register.

## 简体中文

- 支持 Db2 LUW 的 SET CURRENT ISOLATION、RESET 和官方长写法。脚本上下文在 COMMIT 和 ROLLBACK 后仍保留会话设置，语句级覆盖会单独记录。
- INSERT、UPDATE、DELETE 和 INSERT SELECT 支持 WITH UR、CS、RS、RR，并提供语法补全、格式化及原生回写。涉及隔离级别的计划由 Db2 处理。
- 写入当前 schema 使用 SET SCHEMA 或 SET CURRENT SCHEMA。CURRENT_SCHEMA 可在表达式中读取。
