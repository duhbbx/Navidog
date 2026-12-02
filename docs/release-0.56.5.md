# Navidog 0.56.5

## 中文

- PostgreSQL 的「计划 SQL」预览和命令行优先使用能够生成 SQL 的代价优选逻辑根。单列极值选择有序取首行时，可在预览中看到对应的排序与行数限制。
- 无法生成该等价计划的 SQL 时继续显示规则改写的结果。索引和其他物理执行方式由数据库服务器选择。

## English

- PostgreSQL plan previews and the CLI prefer the cost-selected logical root when it can be serialized. Ordered scalar extrema show the corresponding sort and row limit in the preview.
- The existing heuristic preview remains available when serialization of the selected alternative is unsupported. The database server chooses indexes and other physical execution methods.
