# Navidog 0.54.87

- Parse MySQL and MariaDB session table locks with aliases and engine-specific lock modes. Completion suggests tables, views and available lock modes at the cursor.
- Check table references and duplicate aliases when catalog information is available. Preserve locking syntax in formatting and same-dialect generation.
- Use the MySQL connection version when offering or validating `LOW_PRIORITY WRITE`. Preserve MariaDB `WAIT` and `NOWAIT` separately.

## 中文

- 支持解析 MySQL 和 MariaDB 的会话表锁语句。输入时根据位置补全表、视图和锁模式。
- 元数据可用时检查表引用和重复别名。格式化及同方言生成保留锁语义。
- 根据 MySQL 连接版本提示和校验 `LOW_PRIORITY WRITE`，同时支持 MariaDB 的 `WAIT` 和 `NOWAIT`。
