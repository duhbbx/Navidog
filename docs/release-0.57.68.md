# Navidog 0.57.68

- Snowflake recognizes native JSON parsing, array and object construction, path extraction, and type predicates. Function completion and typed IR reflect VARIANT, OBJECT, and ARRAY results.
- Redshift recognizes SUPER and VARBYTE declarations, JSON conversion and inspection functions, and mixed PartiQL field and array paths. Local analysis binds the relational column at the root of a path while leaving dynamic object members to the database.
- Spanner PostgreSQL tracks generated-column dependencies across ALTER TABLE. Local checks diagnose a dependency drop or an incompatible type change and validate the generated result type where it is known.
- Added 72 SQL regressions. Spanner behavior was compared with the official 1.5.59 emulator. Redshift and Snowflake were checked against their reference documentation and tested locally. See the [dialect progress tracker](sql-dialect-progress.md).
