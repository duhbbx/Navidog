# Quesail 0.55.88

## English

- Added SQL Server 2017 STRING_AGG, including version-aware completion and multiple sort keys in WITHIN GROUP. The ordered form requires database compatibility level 110.
- Infer varchar(8000), nvarchar(4000) and MAX result types from known input types. Report row-dependent, oversized and incompatible Unicode separator expressions, along with invalid aggregate modifiers.
- The AST and IR share ordered arguments between dialect frontends while keeping the native placement of each sort clause. The SQL Server and PostgreSQL forms round-trip in compiler tests. Native SQL Server execution remains unverified.

## 简体中文

- 支持 SQL Server 2017 的 STRING_AGG。WITHIN GROUP 支持多个排序字段，并按数据库兼容级别提供语法检查和补全。
- 根据已知输入类型推导 varchar(8000)、nvarchar(4000) 或对应的 MAX 类型。分隔符依赖数据行、使用大对象或与输入的 Unicode 类型不兼容时会报错。
- SQL Server 和 PostgreSQL 共用有序聚合参数模型，并保留各自的排序子句位置。两种语法已通过编译器往返测试，尚未验证 SQL Server 实库执行。
