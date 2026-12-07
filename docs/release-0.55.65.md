# Quesail 0.55.65

## English

- Parse, format and report index visibility in MySQL 8.0+, TiDB and OceanBase MySQL mode. MariaDB 10.6+ uses the native `IGNORED` and `NOT IGNORED` forms, including guarded `ALTER KEY`.
- The editor completes index names and state keywords. AST and IR preserve visibility on inline, standalone and supported ALTER index definitions, with ranges for diagnostics.
- OceanBase's `ADD INDEX … INVISIBLE` leaves the index visible on the tested server. Quesail points to a subsequent `ALTER INDEX` statement for an effective visibility change.

## 简体中文

- 支持 MySQL 8.0+、TiDB 和 OceanBase MySQL 模式的索引可见性语法，以及 MariaDB 10.6+ 的 `IGNORED`、`NOT IGNORED` 和带保护的 `ALTER KEY`。
- 编辑器补全索引名与状态关键字，AST 和 IR 保留建表、独立建索引和修改索引上的可见性及对应文本范围。
- OceanBase 实测执行 `ADD INDEX … INVISIBLE` 后索引仍然可见。Quesail 提示在创建后用 `ALTER INDEX` 修改状态。

[MySQL invisible indexes](https://dev.mysql.com/doc/refman/8.0/en/invisible-indexes.html) · [MariaDB ignored indexes](https://mariadb.com/docs/server/ha-and-performance/optimization-and-tuning/optimization-and-indexes/ignored-indexes) · [TiDB ALTER INDEX](https://docs.pingcap.com/tidb/stable/sql-statement-alter-index/)
