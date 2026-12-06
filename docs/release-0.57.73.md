# Navidog 0.57.73

- Snowflake parses Time Travel row sources and zero-copy clones. The editor offers snapshot kinds, and AST and IR retain historical expressions, source relations, and clone options. Local catalog binding checks current clones and leaves historical clone columns unresolved.
- Db2 LUW parses application-period table definitions and temporal UPDATE, DELETE, and MERGE branches. The compiler checks period columns, maps parameter markers to known date or timestamp types, and preserves the period in native SQL output.
- Added 83 SQL fixtures and verified the new coverage locally against the Snowflake and Db2 language references. Live service behavior remains pending for both. See the [dialect progress tracker](sql-dialect-progress.md).

- MongoDB 用户数据库可使用 Database Tools 的 `mongodump` 导出 gzip BSON 归档。归档包含数据和索引元数据，可使用 `mongorestore` 恢复。
- 集合目录标记原生主键索引并保护编辑和删除入口。普通索引可以生成 `collMod` 命令草稿，修改 TTL 或隐藏选项时由服务器判定版本和权限。
- 增加可选的索引名称搜索。查询页可按 JSON 字段路径和条件筛选已缓存文档。
- 本轮使用构建和离线回归验证。归档、服务端权限和索引选项变更待实库验收。
