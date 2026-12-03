# Navidog 0.55.77

## English

- Oracle 23ai and later resolve SELECT aliases in GROUP BY, grouping sets, and HAVING. Input columns take precedence over output aliases. The editor completes eligible aliases and checks their grouping scope. Oracle queries can write HAVING before GROUP BY.
- Conversion expands bound aliases when targeting older Oracle versions or another dialect and lists each replacement in the conversion report. Eight live Oracle and PostgreSQL comparisons matched results, including quoted aliases, collisions, NULL groups, and empty inputs.

## 简体中文

- Oracle 23ai 起支持在 GROUP BY、分组集合和 HAVING 中解析 SELECT 别名。同名输入列优先，编辑器补全符合当前分组作用域的别名。Oracle 查询也可在 GROUP BY 前书写 HAVING。
- 转换到旧版 Oracle 或其他方言时，绑定成功的别名会展开为原表达式，并逐项列在转换说明中。八组 Oracle 和 PostgreSQL 实库对照结果一致，覆盖带引号的别名、同名列、NULL 分组和空输入。

[Oracle SELECT and grouping syntax](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/SELECT.html)
