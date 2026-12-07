# Quesail 0.54.84

- PL/pgSQL `FOREACH` has typed element and slice iteration in the routine AST and IR. It preserves scalar, record, record-field and composite-list targets, loop labels and exits, and the full array source expression including PostgreSQL SELECT clauses.
- Completion suggests writable destinations, loop keywords and labels. Array sources and loop bodies get table, column, function and procedure suggestions from their own scopes. Known composite array sources add the record fields within the loop.
- Diagnostics identify missing destinations, provably non-array sources, incompatible slice destinations, and unsupported slice dimensions. Incomplete catalog data leaves relation fields eligible for validation by the server.
- Validated nine PostgreSQL functions by comparing the results of the original, formatted and regenerated SQL.

## 中文

- PL/pgSQL 支持 `FOREACH` 的元素和切片循环，保留变量、记录字段、多目标赋值、标签与完整数组表达式。
- 数组表达式里的表名、字段名和函数按 SQL 作用域提示。循环体继续提示过程和本地变量，已知复合类型数组还能提示迭代记录的字段。
- 补充操作数和目标类型诊断，完善循环标签和过程体内的排序规则提示。
