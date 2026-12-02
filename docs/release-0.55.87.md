# Navidog 0.55.87

## English

- Added the exact SQL Server PERCENTILE_CONT and PERCENTILE_DISC analytic functions from SQL Server 2012 and compatibility level 110. The AST and IR distinguish sort columns inside WITHIN GROUP from partition columns inside OVER.
- Validate fractions, sort types and window clauses. The editor completes the percentile template, ordering expression and partition columns. Continuous percentiles return float(53), and discrete percentiles keep the ordering expression's type.
- Native generation and formatting round-trip through the C++ compiler. Cross-dialect conversion rejects changes in window cardinality or ordering semantics that it cannot prove. Native SQL Server execution remains unverified.

## 简体中文

- 支持 SQL Server 2012 起、兼容级别 110 及以上的精确分位数窗口函数。AST 和 IR 分别保留 WITHIN GROUP 的排序列和 OVER 的分区列。
- 检查分位数取值、可排序类型和窗口子句，补全函数模板、排序表达式和分区字段。连续分位数返回 float(53)，离散分位数保留排序表达式的类型。
- 原方言生成和格式化已通过编译器往返验证。转换无法保证窗口结果行数和排序语义时会提示具体原因。尚未验证 SQL Server 实库执行。
