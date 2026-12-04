# Navidog 0.56.26

## 简体中文

- SQL 编辑器按数据库、版本和兼容模式选择语法及补全规则。此次扩展涵盖 OceanBase、openGauss、CockroachDB、YugabyteDB、DuckDB、H2 等方言，以及 Oracle SQL 宏、SQL Server XML 和 MariaDB 记录、游标及序列。
- 存储程序复用稳定作用域的符号索引。深层表达式继续应用解析预算，转换遇到无法保留的语义时会返回诊断。已知类型的 PostgreSQL 时间戳可将 `AT LOCAL` 降级为旧版本支持的等价转换。
- PostgreSQL 本地优化扩展了集合运算的过滤、投影和分页下推，在验证通过的场景保留重复行、NULL、输出列名和类型。
- 驱动与运行时管理可在工作区标签打开。MySQL 系列查询片段可在标签页中创建和编辑，未保存的草稿可随工作区恢复。

## English

- SQL parsing and completion use the selected database, server version, and compatibility mode. This release extends support for OceanBase, openGauss, CockroachDB, YugabyteDB, DuckDB, and H2. It also adds coverage for Oracle SQL macros, SQL Server XML, and MariaDB records, cursors, and sequences.
- Stored routines reuse symbol indexes for stable scopes. Complex expressions remain subject to parser limits, and SQL conversion reports semantics it cannot preserve. PostgreSQL timestamp expressions with known types can lower `AT LOCAL` to an equivalent cast for older releases.
- PostgreSQL local optimization expands filter, projection, and pagination pushdown across set operations while preserving duplicate rows, NULLs, output names, and types in verified cases.
- Drivers & Runtime opens in a workspace tab. MySQL-family query snippets can be created and edited in tabs, and unsaved drafts are restored with the workspace.
