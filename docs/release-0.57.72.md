# Quesail 0.57.72

- Spanner GoogleSQL now parses change stream declarations and changes, including tracked tables, selected columns, and typed options. The editor suggests physical columns with case-insensitive catalog lookup. The catalog tracks dependencies across statements. Both Spanner dialects honor a guarded creation when the stream is known to exist.
- EDB SPL resolves public package record and REF CURSOR declarations in the package body and callers. The script catalog preserves anchored types, record defaults, and strong cursor shapes across statements. Completion offers public types and fields.
- Added 66 SQL fixtures. Shared Spanner behavior was checked against Emulator 1.5.59. Hosted service limits follow the Google documentation. EDB coverage was verified locally with the EDB language reference. See the [dialect progress tracker](sql-dialect-progress.md).

- 自定义 PostgreSQL 连接启用 PostgreSQL 对象目录和表设计、数据页与结果集编辑、原生视图与物化视图、例程、触发器、序列及角色工作流。
- 支持为索引、表和数据库选用表空间，创建登录角色时可以指定默认及临时表空间。逻辑转储复用 PostgreSQL 客户端。
- 数据库删除前复核库名和 OID。强制删除需要 PostgreSQL 13 或以上的相应服务端能力。例程调试依赖服务器安装调试扩展。
- DoltgreSQL 的表设计隐藏表空间分配入口，与其服务端能力一致。
- 本轮覆盖 PostgreSQL 兼容语法及离线回归。定制服务端的目录、权限和扩展行为待核。
