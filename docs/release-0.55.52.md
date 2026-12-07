# Quesail 0.55.52

## English

- Oracle and PostgreSQL can translate navigation windows with explicit NULL treatment when the argument domain, ordering keys and window frame have an equivalent representation. The transfer covers LEAD, LAG, FIRST_VALUE, LAST_VALUE and NTH_VALUE with ordinary forward positioning.
- The conversion checks exact numeric types, explicit ROWS frames for frame-relative calls, and literal offsets or positions. It keeps IGNORE NULLS on PostgreSQL 19 and Oracle, and explains when an older server or an incompatible offset prevents conversion.
- PostgreSQL routine qualifiers and Oracle's explicit FROM FIRST are normalized when needed. Earlier PostgreSQL targets can use their implicit RESPECT NULLS behavior. Changes appear in the conversion report.

## 简体中文

- Oracle 和 PostgreSQL 之间可转换带显式空值处理的导航窗口函数。支持值类型、排序键和窗口帧可等价表达的 LEAD、LAG、FIRST_VALUE、LAST_VALUE 和从帧首计数的 NTH_VALUE。
- 转换检查精确数值类型、显式 ROWS 帧以及常量偏移和位置。PostgreSQL 19 和 Oracle 之间可保留 IGNORE NULLS。版本或偏移条件不满足时会给出诊断。
- 必要时转换会调整 PostgreSQL 函数限定名和 Oracle 的显式 FROM FIRST。较早的 PostgreSQL 可使用等价的默认 RESPECT NULLS 行为，相关改动出现在转换明细中。

[PostgreSQL 19 window functions](https://www.postgresql.org/docs/19/functions-window.html) · [Oracle NTH_VALUE](https://docs.oracle.com/en/database/oracle/oracle-database/23/sqlrf/NTH_VALUE.html)
