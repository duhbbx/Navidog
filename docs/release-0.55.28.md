# Navidog 0.55.28

SQLite JSON row sources now have parser, model, diagnostics and editor completion support. This covers `json_each`, `json_tree` and the binary variants `jsonb_each` and `jsonb_tree` when the linked SQLite library provides them.

- Completion includes result columns, qualified names, roots and inputs from neighboring row sources. Hidden `json` and `root` inputs and the implicit row ID remain accessible by name while wildcards use the public columns.
- Diagnostics catch excessive arguments, missing or ambiguous fields, invalid constant path prefixes, and table or CTE names that shadow a row function. SQLite evaluates document content and paths whose validity depends on runtime data.
- The formatter and native SQL generator preserve the virtual-table call, argument order, alias, join type and SQLite hexadecimal blob literals. Local planning and cross-dialect generation decline the virtual source when equivalent semantics are unavailable.
- SQLite 3.54.1 was used for 70 comparison cases and 106 matching native-format or generation replays. Three cases deferred runtime path or document evaluation to SQLite.

## 中文

SQLite JSON 行源加入语法解析、统一模型、编辑器诊断和补全。支持 `json_each`、`json_tree`，以及 SQLite 库实际提供的 `jsonb_each`、`jsonb_tree`。

- 补全覆盖结果字段、带别名的字段、根路径及行源参数中的列引用。`json`、`root` 和隐式行号可显式引用，通配符只展开公开字段。
- 检测参数过多、缺失或歧义字段、错误的常量路径开头以及普通表或 CTE 遮蔽行函数。依赖运行时数据的 JSON 路径和文档由 SQLite 检查。
- 格式化和原方言 SQL 生成保留调用、实参顺序、别名、连接类型及十六进制 BLOB 字面量。跨方言转换或本地优化遇到专用虚拟表时会给出说明。
- 使用 SQLite 3.54.1 核对 70 条正反例，106 次格式化或重生成回放结果一致。另有 3 条路径或文档错误交由 SQLite 在运行时检查。
