# Navidog 0.57.90

- MonetDB understands `SET SCHEMA`, `SET CURRENT_SCHEMA`, and the `CURRENT_SCHEMA` value. Schema selection changes unqualified table binding and persists across rollback and savepoints, as verified on MonetDB 11.55.1.
- Exasol reuses semantic validation across projection expressions with shared `LOCAL` dependencies. A regression test compiles a chain of 2,048 aliases.
- Adds 17 SQL fixtures for 14,503 total and supplies schema completion in both native forms.

## 数据库方言

- MonetDB 模式切换进入脚本上下文。未限定的表使用当前模式，编辑器按该模式提示字段。
- 支持 `CURRENT_SCHEMA` 字符串类型，并提示删除当前模式的错误。
- Exasol 投影共享 `LOCAL` 依赖的语义检查，回归覆盖 2,048 层别名链。
