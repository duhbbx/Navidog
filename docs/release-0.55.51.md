# Navidog 0.55.51

## English

- Oracle analytic functions support the standard NULL-treatment suffix and the alternative form inside FIRST_VALUE and LAST_VALUE. NTH_VALUE retains FROM FIRST and FROM LAST explicitly.
- MySQL 8 accepts RESPECT NULLS and NTH_VALUE FROM FIRST. Unavailable IGNORE NULLS and FROM LAST clauses receive diagnostics at the clause. SQL Server 2022 supports explicit NULL treatment on its four navigation functions.
- Completion, formatting, AST/IR and native SQL generation follow each dialect's syntax. A conversion can replace explicit defaults with equivalent implicit behavior and reports modes that require a verified target rewrite.

## 简体中文

- Oracle 分析函数支持标准的空值处理后缀，以及写在 FIRST_VALUE 和 LAST_VALUE 括号内的语法。NTH_VALUE 保留 FROM FIRST 和 FROM LAST。
- MySQL 8 支持 RESPECT NULLS 和 NTH_VALUE FROM FIRST，并能定位不支持的 IGNORE NULLS 与 FROM LAST。SQL Server 2022 的四种导航窗口函数支持显式空值处理。
- 补全、格式化、AST/IR 和原生 SQL 生成按各方言处理。转换可使用等价的隐式默认行为，并提示需要额外验证的改写。

[Oracle FIRST_VALUE](https://docs.oracle.com/en/database/oracle/oracle-database/23/sqlrf/FIRST_VALUE.html) · [MySQL window functions](https://dev.mysql.com/doc/refman/8.4/en/window-function-descriptions.html) · [SQL Server FIRST_VALUE](https://learn.microsoft.com/en-us/sql/t-sql/functions/first-value-transact-sql)
