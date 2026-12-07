# Quesail 0.58.76

- Trace Redshift SQL functions and stored procedures with bound arguments in an independent JDBC session. The results include the original result or error, query status, server timing, and messages raised by the selected procedure when available.
- The editor supplies `RAISE NOTICE` statements for stored procedure variables. Trace lookup uses the invocation's session, query label, and query ID.

- Edit the Redshift materialized-view refresh interval and restore the cluster-wide default through the native settings panel.

## 中文

- Redshift SQL 函数和存储过程支持在独立 JDBC 会话中绑定参数并跟踪调用。保留原结果或错误，按权限显示本次调用的查询状态、服务器耗时及存储过程消息。
- 存储过程编辑器可以插入变量对应的 `RAISE NOTICE`。读取跟踪时核对调用会话、查询标签与查询 ID。
- Redshift 原生物化视图设置可修改自动刷新间隔或切回集群默认值。
