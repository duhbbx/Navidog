# Navidog 0.56.28

- 新增 Trino 和 PrestoSQL 独立连接。导航按 Catalog 和 Schema 展开，支持表预览、执行 SQL 和取消查询。
- 新增 Databend 官方 HTTP 查询连接，支持数据库、表、视图、结果分页和查询取消。
- 新增 etcd v3 和 etcd v2 两种只读连接，支持键导航、前缀查询和 watch。v3 支持二进制键和指定 revision。
- 新增 Apache Kafka 管理浏览，通过 librdkafka 查询 Broker、Topic、Partition、消费组和积压，并按位点预览消息。
- 新增 Apache ZooKeeper 只读连接，通过官方 C 客户端浏览 znode、读取数据和 ACL，并支持可取消的 watch。
- 真实服务版本和各连接路径的覆盖范围见 [数据库驱动验收](native-driver-validation.md)。
