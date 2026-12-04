# Navidog 0.56.64

## 简体中文

- 整合主线 SQL 编译器和驱动分支。新增连接类型的驱动、平台和实测版本见[数据库驱动验收](native-driver-validation.md)。

- Firebird 5 有独立的 SQL 前端，支持 `FIRST/SKIP`、`ROWS`、`OFFSET/FETCH`、命名窗口及带 `ORDER BY`、`ROWS`、`RETURNING` 的更新和删除。编辑器使用 Firebird 元数据检查表和列，范围分页保留原始边界表达式。 [Firebird 5 语言参考](https://firebirdsql.org/file/documentation/html/en/refdocs/fblangref50/firebird-50-language-reference.html)

## English

- Integrates the mainline SQL compiler with the expanded database drivers. See the [database driver validation report](native-driver-validation.md) for tested driver versions and platforms.

- Firebird 5 has a dedicated SQL frontend for `FIRST/SKIP`, `ROWS`, `OFFSET/FETCH`, named windows, and update/delete ordering, limits, and returning clauses. The editor uses Firebird catalog metadata to check table and column names and preserves inclusive row-range expressions in the model. [Firebird 5 language reference](https://firebirdsql.org/file/documentation/html/en/refdocs/fblangref50/firebird-50-language-reference.html)
