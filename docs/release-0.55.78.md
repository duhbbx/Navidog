# Quesail 0.55.78

## English

- Oracle 26ai scripts track ALTER SESSION SET GROUP_BY_POSITION_ENABLED for following statements. Explicit SELECT positions bind to their expressions, including signed-positive and decimal spellings that Oracle truncates. Completion offers valid positions and excludes aggregates.
- Conversion expands resolved positions and preserves numeric grouping constants independently of the target session setting. Nine live Oracle and PostgreSQL comparisons matched, including both Oracle target modes, ROLLUP, and empty input.

## 简体中文

- Oracle 26ai 脚本可通过 ALTER SESSION SET GROUP_BY_POSITION_ENABLED 切换后续语句的分组位置解析。位置可绑定到明确的 SELECT 项，支持正号和 Oracle 会截去小数部分的写法。补全会排除聚合项的位置。
- 转换把已解析的位置展开为原表达式，并保留数值分组键的含义。九组 Oracle 和 PostgreSQL 实库对照结果一致，覆盖 Oracle 目标端两种开关状态、ROLLUP 和空输入。

[Oracle GROUP_BY_POSITION_ENABLED](https://docs.oracle.com/en/database/oracle/oracle-database/26/refrn/GROUP_BY_POSITION_ENABLED.html)
