# Quesail 0.55.80

## English

- Oracle grouped wildcards expand against verified relation columns before position resolution and GROUP BY ALL inference. The model preserves column order, quoted names, and invisible-column behavior for direct relations and joins with explicit conditions.
- Eight live Oracle and PostgreSQL comparisons matched both result rows and output columns. Incomplete shapes and coalesced join keys retain native wildcard syntax and require more information for conversion.

## 简体中文

- Oracle 分组查询会先按已验证的关系字段展开通配列，再解析分组位置或推导 GROUP BY ALL。支持直接关系和显式条件连接，保留列顺序、带引号的名称和不可见字段规则。
- 八组 Oracle 和 PostgreSQL 实库对照的结果与输出列一致。表结构不完整或连接合并字段时，保留原生通配符，并提示转换缺少必要的字段信息。

[Oracle SELECT projection and grouping](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/SELECT.html)
