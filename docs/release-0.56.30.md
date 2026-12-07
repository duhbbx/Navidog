# Quesail 0.56.30

- SQLite 连接新增 SSH Worker 模式。应用通过 SSH 主机密钥校验启动远端 C++ Worker，直接操作服务器上的 SQLite 文件。
- 支持参数、二进制结果、只读打开、事务、锁竞争、查询取消及断线回滚。
- 远端构建和连接方式见 [SQLite SSH Worker](native-driver-validation.md#sqlite-ssh-worker)。
