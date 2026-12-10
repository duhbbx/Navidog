# Quesail 0.59.29

Quesail no longer creates a sample database or runs the example query on startup. The upgrade removes the old built-in connection and deletes its database after verifying ownership and checking for other connections using the file. Saved SQL tabs from the sample connection reopen without a connection.

## 简体中文

Quesail 启动时不再创建示例数据库或自动执行示例查询。升级会移除旧的内置连接，并在核实文件归属、确认没有其他连接引用后清理数据库文件。原来绑定示例库的 SQL 标签页会恢复为未绑定状态。
