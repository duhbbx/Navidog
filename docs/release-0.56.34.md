# Quesail 0.56.34

- 新增 Apache Cassandra 原生 C/C++ 连接。支持 CQL、Keyspace、字段和主键目录、参数绑定、分页和连接级一致性选择，TLS 校验 CA 和服务 IP。
- Hive Kerberos 连接可单独指定 Java 17 和 krb5.conf，连接使用现有 Kerberos 票据。自建 KDC 验证正确服务主体和错误主体拒绝。
- 版本、TLS 和测试范围见[原生驱动验收](native-driver-validation.md)。
