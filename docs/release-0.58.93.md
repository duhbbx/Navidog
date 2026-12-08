# Quesail 0.58.93

- MCP connections can inherit a workspace default or override it. The access page shows each connection's driver icon and effective permission. Switching to this version keeps existing grants and leaves the default off until configured.
- Data Write can propose bounded DML. Full Access can propose supported DML and DDL, including triggers. One proposal can contain up to 12 statements. The desktop shows the complete script before approval and runs it through the regular SQL execution checks.
- Codex and the built-in assistant use Quesail's own MCP database tools. Scoped connection discovery reports the current target. Table catalog tools expose indexes, triggers and constraints where the driver supports them.

## 中文

- MCP 连接可以继承全局默认权限，也可以独立设置。列表显示数据库驱动图标和生效权限。升级保留现有授权，全局默认初始为关闭。
- 数据读写可申请受限 DML，完全访问可申请支持的 DML 和 DDL，包括触发器。每次可提交最多 12 条语句。桌面显示完整脚本，并在批准后通过常规 SQL 执行检查运行。
- Codex 和内置助手共用 Quesail MCP。会话可以确认当前目标库，并通过原生目录读取驱动支持的索引、触发器和约束。
