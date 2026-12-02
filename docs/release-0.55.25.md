# Navidog 0.55.25

- Add H2 `TABLE`, `TABLE_DISTINCT`, and their standalone `CALL` forms. Keep typed declarations and input expressions in the AST and shared model, including array cardinalities.
- Complete table functions, column declarations and input shapes. Bind output names and declared types. Diagnose duplicate names, invalid alias counts and statically provable literal conversion or length errors.
- Compare 62 cases against H2 2.3.232. All 76 supported regeneration and formatting replays preserve result data and JDBC column metadata. User-defined domain resolution remains with H2 when metadata is unavailable.

## 中文

- 支持 H2 的 `TABLE`、`TABLE_DISTINCT` 及独立 `CALL` 写法。AST 和统一模型保留列类型、输入表达式及数组容量。
- 补全行源函数、列声明和输入表达式，并按声明绑定输出列。检查重名、别名数量和可静态判定的字面量转换及长度错误。
- 与 H2 2.3.232 对照了 62 个案例。76 次格式化和生成 SQL 后的执行结果及 JDBC 列元数据均一致。缺少元数据时，自定义域由 H2 确认。
