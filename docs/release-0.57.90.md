# Navidog 0.57.90

- MonetDB understands `SET SCHEMA`, `SET CURRENT_SCHEMA`, and the `CURRENT_SCHEMA` value. Schema selection changes unqualified table binding and persists across rollback and savepoints, as verified on MonetDB 11.55.1.
- Exasol reuses semantic validation across projection expressions with shared `LOCAL` dependencies. A regression test compiles a chain of 2,048 aliases.
- Adds 17 SQL fixtures for 14,503 total and supplies schema completion in both native forms.

## 数据库方言

- MonetDB 模式切换进入脚本上下文。未限定的表使用当前模式，编辑器按该模式提示字段。
- 支持 `CURRENT_SCHEMA` 字符串类型，并提示删除当前模式的错误。
- Exasol 投影共享 `LOCAL` 依赖的语义检查，回归覆盖 2,048 层别名链。

## rqlite

- 查询工作区使用 rqlite HTTP SQL 接口，支持参数绑定、服务器强一致读、查询取消和结果上限。服务信息入口继续使用现有探测方式。
- 查询结果里的 64 位整数和 BLOB 按原值保留，支持离线 WHERE 和缓存 INSERT。服务端 SQL 错误随结果显示。
- 对象目录列出表、视图、字段、索引及触发器。表菜单可预览数据、查看定义、生成 SQL、查看字典、统计行数和导出有上限的完整 HTTP 查询结果。

构建和离线检查通过后，对象操作矩阵标记为待核。实际数据库验收仍待执行。
