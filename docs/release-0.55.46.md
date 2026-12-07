# Quesail 0.55.46

## English

- Oracle DDL recognizes `CREATE ... IF NOT EXISTS`, `ALTER ... IF EXISTS`, and `DROP ... IF EXISTS` for supported tables, views, indexes, sequences, and routine drop statements. Completion, diagnostics, formatting, and conversion share the Oracle 19.28 and 23+ requirements.
- Detected Oracle 19c release updates apply to diagnostics, completion, formatting, and script analysis through one version context. `quesail-sql --oracle-version 19.28` selects the equivalent CLI check. OceanBase Oracle mode uses a separate language profile.
- Guarded Oracle DDL keeps the existence checks during SQL generation. Conversion reports when the selected Oracle target version lacks a required guard.

## 简体中文

- Oracle 的表、视图、索引、序列及例程删除语句支持对应的 `IF EXISTS` 或 `IF NOT EXISTS`。解析、补全、格式化与转换统一校验 Oracle 19.28 或 23 及以上版本要求。
- Oracle 19c 自动检测到的 Release Update 统一传递到诊断、补全、格式化和脚本检查。命令行可用 `quesail-sql --oracle-version 19.28` 校验。OceanBase Oracle 模式使用独立方言配置。
- SQL 生成保留对象存在性检查。选择的 Oracle 转换目标版本缺少语法支持时会给出诊断。

[Oracle 19.28 SQL language changes](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/Changes-in-This-Release-for-Oracle-Database-SQL-Language-Reference.html)
