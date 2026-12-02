# Navidog 0.55.13

- Parse, bind, format, and regenerate MariaDB write statements with `RETURNING`. Complete the clause and its target columns in place.
- Use the selected version or the detected server version. `INSERT` and `REPLACE` require MariaDB 10.5 or later, aliased single-table `DELETE` requires 11.6 or later, and `UPDATE RETURNING` requires 13.0 or later.
- Add the MariaDB 13 connection version and the CLI option `--mariadb-version 13.0`. Offline analysis defaults to the 11.4 grammar.
- Compare generated SQL and formatted SQL with original statement results on MariaDB 11.4.12 and 13.0.2. Cross-dialect translation of these write result sets requires an explicit semantic mapping.

## 中文

- 支持解析、绑定、格式化和生成 MariaDB 带 `RETURNING` 的写入语句，在编辑时补全该子句及目标表字段。
- 按手动选择或自动检测的版本校验。支持 MariaDB 10.5 起的 `INSERT` 和 `REPLACE`、11.6 起的单表 `DELETE` 别名，以及 13.0 起的 `UPDATE RETURNING`。
- 增加 MariaDB 13 连接版本和命令行参数 `--mariadb-version 13.0`，离线分析默认使用 11.4 语法。
- 在 MariaDB 11.4.12 和 13.0.2 对照验证格式化及重生成 SQL 的结果。跨方言转换这些写入结果集仍需明确的语义映射。
