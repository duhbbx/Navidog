# Quesail 0.57.68

- Snowflake recognizes native JSON parsing, array and object construction, path extraction, and type predicates. Function completion and typed IR reflect VARIANT, OBJECT, and ARRAY results.
- Redshift recognizes SUPER and VARBYTE declarations, JSON conversion and inspection functions, and mixed PartiQL field and array paths. Local analysis binds the relational column at the root of a path while leaving dynamic object members to the database.
- Spanner PostgreSQL tracks generated-column dependencies across ALTER TABLE. Local checks diagnose a dependency drop or an incompatible type change and validate the generated result type where it is known.
- Added 72 SQL regressions. Spanner behavior was compared with the official 1.5.59 emulator. Redshift and Snowflake were checked against their reference documentation and tested locally. See the [dialect progress tracker](sql-dialect-progress.md).

- OpenTenBase 接入数据库和 Schema 目录、数据页与结果集编辑、视图和物化视图、账号及逻辑表空间管理。新建数据库可显式选择 PostgreSQL 或 Oracle 兼容模式。
- 复制普通分布式表时保留分布方式、分片键和节点组。复杂分区通过原生 SQL 转储保留。转储使用 OpenTenBase 自带的 `pg_dump`，通过 `QUESAIL_OPENTENBASE_PG_DUMP` 配置其绝对路径。
- Oracle 兼容模式按数据库和程序包目录读取公开成员，按 OID 和参数类型调用。包体删除使用事务内重放既有包规范，提交前核对包身份、授权和保留的规范。
- 开发验证使用编译和离线检查。PL/pgSQL 调试需要协调节点部署匹配的调试扩展，实际数据库验收待核。
