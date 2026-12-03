# Navidog 0.55.68

## English

- Oracle routine DDL supports recompiling functions, procedures and package specifications or bodies. Completion, formatting and SQL generation preserve compiler settings, debug mode, editionability and `REUSE SETTINGS`.
- Oracle 19.28 and later supported releases can use `IF EXISTS`. Script analysis applies the implicit commit and refreshes its view of signatures affected by conditional compilation.
- Eight Oracle Free 23.26 cases compared the original, formatted and regenerated statements, checking object status, compile settings, results and transaction behavior.

## 简体中文

- Oracle 函数、过程、包规范与包体可重新编译。补全、格式化和 SQL 生成保留编译设置、调试选项、版本化属性及 `REUSE SETTINGS`。
- 按 Oracle 版本识别 `IF EXISTS`。脚本分析记录隐式提交，并将受条件编译影响的函数和过程签名标记为需重新确认。
- 在 Oracle Free 23.26 上完成八组对照，比较原 SQL、格式化和重新生成的 SQL，检查对象状态、编译设置、返回值和事务结果。

[Oracle ALTER FUNCTION](https://docs.oracle.com/en/database/oracle/oracle-database/19/lnpls/ALTER-FUNCTION-statement.html) · [Oracle ALTER PACKAGE](https://docs.oracle.com/en/database/oracle/oracle-database/19/lnpls/ALTER-PACKAGE-statement.html)
