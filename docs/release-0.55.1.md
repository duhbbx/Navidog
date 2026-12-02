# Navidog 0.55.1

- Routine debugging connects to PostgreSQL `pldbgapi`, Oracle `DBMS_DEBUG` and openGauss `DBE_PLDEBUGGER`. The editor checks server prerequisites and supports breakpoints, stepping, variables, watches and call frames.
- Assisted debugging includes generated output statements, trace tables with run filters and execution of selected SQL. SQL Server offers assisted tools and invocation SQL for external debugging.

## 简体中文

数据库例程新增按数据库类型分级的调试工作流。详细功能、适用级别与接口边界见 [数据库调试说明](design/database-debugger.md)。

- L1 / L2：接入 PostgreSQL `pldbgapi`、Oracle `DBMS_DEBUG`、openGauss `DBE_PLDEBUGGER` 三套协议；先检查组件、对象身份与权限，再启用交互执行控制。
- 例程菜单 / 定义页进入调试，独立源码与可调整辅助面板显示断点、变量、参数、监视、调用栈、环境清单和输出。支持条件与第 N 次命中、断点批量管理、直接调用与上下文附加、复制上下文、三步引导及两套快捷键。
- L3：非阻断能力提示，勾选变量生成输出语句、按 Schema 生成日志表及写入、按执行批次筛选有序轨迹、预览执行选区。MySQL 函数明确使用日志替代返回 SELECT 结果集。
- SQL Server 的 Windows/DCOM 调试协议未通过跨平台 ODBC 实现；提供外部调用 SQL 与辅助调试。Azure SQL 按 L3 呈现。PostgreSQL record 字段与目标会话表达式上下文限制明确展示。
- Oracle 和 openGauss 的 SQL 函数调用按目标会话的实际结果结束，即使服务端没有发出最后的调试事件。
- 所有数据库通信在工作线程执行，直接目标连接与普通查询连接隔离；停止后不可继续，错误 / 运行期间旧变量标为未更新。恢复草稿只恢复配置，不保存参数 / 变量快照或恢复活动会话。
