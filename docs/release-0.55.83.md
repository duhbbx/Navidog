# Quesail 0.55.83

## English

- Parse, validate, format, and complete SQL Server 2022 `APPROX_PERCENTILE_CONT` and `APPROX_PERCENTILE_DISC` with `WITHIN GROUP`. Diagnostics cover compatibility level, fraction bounds, and invalid ordering forms.
- Preserve native result types in the shared IR and reject cross-dialect conversion when an equivalent ordered-set implementation is unavailable.
- Verified with the C++ compiler test suites. Native SQL Server execution remains unverified for this release.

## 简体中文

- 支持 SQL Server 2022 两种近似分位数聚合的语法、格式化和补全，检查数据库兼容级别、分位数范围和排序子句。
- 统一 IR 保留数据库返回类型。目标方言缺少等价实现时，转换会报告原因。
- 已通过 C++ 编译器测试。此版本的 SQL Server 实库执行尚未验证。
