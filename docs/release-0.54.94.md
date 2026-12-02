# Navidog 0.54.94

- Parse Oracle block-local record constructors with positional or named fields, optional defaults and an `OTHERS` argument. Resolve nested and block-qualified constructor names and diagnose duplicate, unknown or excessive field arguments.
- Complete record constructor names and fields inside PL/SQL. Local types remain scoped to their declaring block. Known Oracle versions control availability of constructors and `OTHERS`.
- Preserve qualified constructors and `OTHERS` through formatting and Oracle SQL generation. Verified eight isolated Oracle scenarios using original, formatted and regenerated SQL.

## 简体中文

- 支持 Oracle 块内记录类型的构造器，包括位置参数、命名字段、默认值、`OTHERS` 和嵌套构造，并检查未知字段、重复赋值和参数数量。
- 在 PL/SQL 编辑器中按作用域补全构造器和字段。根据已知的 Oracle 版本提供补全和诊断。
- 格式化和 Oracle SQL 生成保留块限定名和 `OTHERS`。原始、格式化和重新生成的 SQL 均通过八个 Oracle 实库场景。
