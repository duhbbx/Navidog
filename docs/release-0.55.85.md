# Navidog 0.55.85

## English

- Added Db2 aggregate syntax diagnostics, builtin completion and configuration-aware result types for COUNT, COUNT_BIG, SUM, AVG, MIN and MAX. DECFLOAT retains its own decimal floating-point identity.
- The editor consumes current Db2 aggregation settings when they are visible in verified JDBC metadata. Offline analysis leaves configuration-dependent types undetermined. The CLI also accepts explicit Db2 aggregation and decimal-mode settings.
- Live JDBC metadata now records freshness and precomputes column types so table and column diagnostics can use newly retrieved metadata.
- Cross-dialect conversion reports cases where Db2 aggregate result domains and overflow behavior need an explicit mapping. The Db2 rules were checked against IBM documentation and compiler tests.

## 简体中文

- 补充 Db2 聚合函数语义和补全。COUNT、COUNT_BIG、SUM、AVG、MIN、MAX 的结果类型遵循已知配置，DECFLOAT 保留十进制浮点类型。
- 编辑器使用 JDBC 已验证的 Db2 当前聚合设置。离线检查保留类型中尚未确定的部分，命令行可显式指定聚合和 DECIMAL 模式。
- JDBC 元数据刷新后记录有效时间并预计算字段类型，让编辑器可以使用刚读取的对象结构执行校验。
- Db2 聚合的返回类型或溢出行为需要显式映射时，转换会提示原因。Db2 规则依据 IBM 文档实现，并通过编译器测试。
