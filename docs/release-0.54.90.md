# Navidog 0.54.90

- Parse MySQL and MariaDB HANDLER OPEN, READ and CLOSE, including index order, key lookups, filter expressions and row limits.
- Complete base tables, active handler aliases, index names, filter columns and allowed functions in place. Retain handler scope through transaction boundaries and close affected aliases after table or index DDL.
- Diagnose known closed or duplicate handles, invalid filter columns and index key widths when the catalog supplies the needed facts.
- Verified eight original, formatted and generated scripts on each database.

## 中文

- 支持 MySQL 和 MariaDB 的 HANDLER OPEN、READ 和 CLOSE，包括索引顺序、键值查找、过滤条件和行数限制。
- 按光标位置补全基础表、已打开的别名、索引、字段和可用函数。事务结束后保留已打开的句柄，影响该表的结构修改后更新句柄状态。
- 根据脚本和已知元数据检查重复或关闭的句柄、过滤字段和索引键数量。
- 在两种数据库分别对比八个原始、格式化和生成脚本的执行结果。
