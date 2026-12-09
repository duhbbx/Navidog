# Quesail 0.59.24

HighGo routine browsing and source lookup work with both `pg_proc.protype` and `pg_proc.prokind`.
Package browsing and search use the server's package catalogs, including the legacy `ora_package` layout. Package specifications, bodies, and public members are available under the selected schema.

View previews and definitions preserve the exact catalog names in HighGo Oracle mode. Materialized view DDL also loads on HighGo servers without extended statistics.

## 中文

瀚高函数和存储过程的导航与源码读取兼容 `pg_proc.protype` 和 `pg_proc.prokind`。
包导航和搜索按服务器实际目录读取，兼容旧版 `ora_package` 目录，可在所属模式下查看包头、包体和公开成员。
普通视图和物化视图按目录原名读取数据和定义。瀚高缺少扩展统计目录时仍可读取物化视图 DDL。
