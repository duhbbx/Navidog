# Navidog 0.56.39

- 新增 Cloud Spanner 的 GoogleSQL 和 PostgreSQL 两种连接配置，使用托管的 Google 官方 JDBC 2.50.0。
- 连接使用完整数据库资源路径。云端使用 TLS 和 Google 应用默认凭据。本机模拟器连接时填写 gRPC 端口，并在 SSL 页取消使用 TLS。
- 官方 Emulator 1.5.59 已验证两种方言的识别、目录、参数、主键、结果限制及事务回滚。
