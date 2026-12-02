# Navidog 0.54.88

- Parse named weak and strong Oracle REF CURSOR types in PL/SQL declarations. Bind type references, aliases through `%TYPE`, and cursor records through `%ROWTYPE`.
- Complete return-row tables, views, explicit cursors and record variables. Complete scoped cursor types, cursor variables, projected fields and static query objects inside `OPEN FOR`.
- Check known return widths and fetch destinations. Flag a strong cursor opened with dynamic SQL and a weak cursor used as a row type.
- Verified original, formatted and generated SQL on an isolated Oracle server.

## 中文

- 支持 Oracle PL/SQL 的自定义弱类型和强类型 REF CURSOR，识别作用域、`%TYPE` 类型引用和 `%ROWTYPE` 行记录。
- 在返回行声明中补全表、视图、显式游标和记录变量。在 `OPEN FOR` 内补全表、字段和函数，并在过程内补全游标类型、游标变量和记录字段。
- 检查已知的返回列数和 FETCH 目标。提示强类型游标使用动态 SQL，以及弱类型游标用作行类型的问题。
- 在独立 Oracle 实例验证原始、格式化和生成的 SQL。
