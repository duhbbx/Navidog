# Quesail 0.55.50

## English

- PostgreSQL 19 window calls support IGNORE NULLS and RESPECT NULLS on LEAD, LAG, FIRST_VALUE, LAST_VALUE and NTH_VALUE. Completion, formatting and AST/IR retain the explicit null mode and any named window.
- Converting to an earlier PostgreSQL version replaces explicit RESPECT NULLS with the equivalent default and lists that change. Conversion reports when a target lacks an equivalent way to skip NULL values.
- The C++ evaluator builds a non-null position index per partition for supported window operands. It selects adjacent or frame-relative values without rescanning NULL rows and preserves frame exclusions, negative offsets and offset zero. The optimizer estimates the extra indexing work and memory.

## 简体中文

- PostgreSQL 19 的 LEAD、LAG、FIRST_VALUE、LAST_VALUE 和 NTH_VALUE 支持 IGNORE NULLS 与 RESPECT NULLS。补全、格式化和 AST/IR 保留显式空值处理方式与命名窗口。
- 转换到较早的 PostgreSQL 时，显式 RESPECT NULLS 可使用等价的默认行为，转换明细会列出这一改动。目标无法等价跳过空值时会给出诊断。
- C++ 本地执行为支持的窗口值按分区建立非空位置索引，避免重复扫描空值行，保留窗口帧排除、负偏移和零偏移的行为。优化器计入索引的构建耗时与内存开销。

[PostgreSQL 19 window functions](https://www.postgresql.org/docs/19/functions-window.html)
