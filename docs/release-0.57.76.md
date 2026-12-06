# Navidog 0.57.76

- Spanner GoogleSQL and PostgreSQL recognize their change stream reader functions, validate standalone query shape and arguments, bind named parameters, and expose the correct result types in local analysis and completion. GoogleSQL preserves nested change-record types and PostgreSQL exposes the function's named JSONB result column.
- Trino and PrestoSQL preserve ROW types through CTEs, derived tables and UNNEST. The binder resolves qualified row members, validates constant one-based positions, and provides member completion and diagnostics after ARRAY or MAP access.
- Adds 108 SQL fixtures. The dialect matrix contains 13,494 cases. Native behavior was checked on the official Spanner emulator 1.5.59, Trino 484, and PrestoSQL 350.

Spanner streaming execution through the query editor and Trino ROW wildcard expansion are pending.

## 数据库方言

- Spanner 两种模式支持在本地编辑器中检查变更流读取语句、绑定命名参数、识别返回列类型，并按模式提供补全。通过官方模拟器验证。
- Trino 和 PrestoSQL 支持 ROW 的命名成员和从 1 开始的常量下标。经过 CTE、派生表、UNNEST 或数组和映射访问后，仍可检查并补全成员。
- 本版新增 108 条 SQL 用例，累计 13,494 条。查询编辑器的 Spanner 流式执行与 Trino 的 ROW 通配符投影仍待接入。
