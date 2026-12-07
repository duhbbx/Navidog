# Quesail 0.55.56

## English

- Oracle standalone functions and procedures support CREATE IF NOT EXISTS on Oracle 19.28 and newer supported releases. Completion and diagnostics use the release update, and the routine IR preserves the clause and its source range.
- Guarded creation keeps an existing routine signature in script analysis. Oracle routine creation also resets the transaction context, including a guarded no-op.
- Formatting recognizes valid routine scripts. Oracle routine SQL generation can preserve local variables used directly in INSERT VALUES when the target table has no scope over those expressions.

## 简体中文

- Oracle 独立函数和存储过程支持 CREATE IF NOT EXISTS。补全和诊断按 Oracle 19.28 及支持该语法的新版本处理，例程 IR 保留子句和源码位置。
- 脚本分析保留已存在的例程签名，并记录 Oracle 例程创建的隐式提交，包括存在性保护触发的空操作。
- 格式化可识别有效的例程脚本。Oracle 例程生成 SQL 时可保留直接用于 INSERT VALUES 的局部变量，按该位置的实际作用域绑定。

[Oracle PL/SQL existence guards](https://docs.oracle.com/en/database/oracle/oracle-database/19/lnpls/release-changes.html)
