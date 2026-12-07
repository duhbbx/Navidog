# Quesail 0.56.8

## English

- MySQL stored procedures can now run as debug copies in a user-selected test database. Set breakpoints, continue, step through executed statements, inspect parameters and local variables, and stop the run from the routine editor.
- Debug copies use independent sessions and the test connection's permissions. Quesail rolls back uncommitted work and removes its temporary objects at the end of the run. See the [database debugger guide](design/database-debugger.md) for supported syntax and test database requirements.

## 简体中文

- MySQL 存储过程可在选定的测试库中运行调试副本。从例程编辑器设断点、继续、逐语句、查看参数与局部变量，并可停止调试。
- 调试副本使用独立会话和测试连接权限。调试结束时回滚未提交事务并清理临时对象。支持的语句和测试库要求见[数据库调试指南](design/database-debugger.md)。
