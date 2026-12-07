# Quesail 0.55.69

## English

- The compiler uses the TiDB or OceanBase product version reported by the connection. It preserves release components and keeps unreported components unspecified. The SQL CLI accepts independent source and target versions.
- TiDB `ALTER TABLE` supports native algorithm assertions and preserves `LOCK` clauses. An effective `INSTANT` assertion on an index build produces a diagnostic at that clause.
- In TiDB 8.5.3 and 8.5.7, 16 round trips matched schema, row values and warnings. Six conflicting index assertions were rejected by both the compiler and server.

## 简体中文

- 编译器从连接获取 TiDB 或 OceanBase 的实际产品版本，保留补丁和修订号。缺失的版本分量保持未知。SQL 命令行可分别指定源库与目标库版本。
- TiDB `ALTER TABLE` 支持算法断言并保留 `LOCK` 子句。建索引时若最终指定了 `INSTANT`，诊断会指向该断言。
- TiDB 8.5.3 和 8.5.7 的 16 组往返对照保持了表结构、行值与服务器警告。另有 6 组冲突断言在编译器和数据库中均被拒绝。

[TiDB ALTER TABLE](https://docs.pingcap.com/tidb/stable/sql-statement-alter-table/) · [TiDB 3.0 release notes](https://docs.pingcap.com/tidb/stable/release-3.0-ga/)
