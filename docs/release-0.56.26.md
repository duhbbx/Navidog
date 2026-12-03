# Navidog 0.56.26

- Firebird 5 接入官方 fbclient。通过 TCP 连接服务端别名或路径，连接要求 WireCrypt。可浏览表、视图、字段、约束和序列，执行参数化 SQL，使用事务、取消和只读连接。
- DuckDB 驱动按数据块读取结果并应用行数、缓存和单值上限，保留 DECIMAL 精度。“驱动与运行时”显示已链接的 C 库版本。扩展由用户显式加载。
- H2 新增本地 MVStore、独立 TCP 实例及自建副本跨主版本迁移的回归。
- 首批版本和构建说明见 [数据库驱动验收](native-driver-validation.md)。
