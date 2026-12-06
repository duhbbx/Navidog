# Navidog 0.57.63

- H2 PostgreSQL mode supports script mode changes, ordinal grouping, a single source for `UPDATE FROM`, and `ON CONFLICT DO NOTHING`. Type analysis follows H2's behavior for `MONEY`, `OID`, `JSONB`, and unsized numeric declarations.
- Fabric Warehouse supports `SELECT INTO`, including set queries, and checks UTC snapshots specified with `OPTION (FOR TIMESTAMP AS OF ...)`.
- Fabric Warehouse `COPY INTO` supports CSV, JSONL and Parquet sources. The compiler checks mappings and options and omits credentials and storage URLs from AST and IR output.
- EDB Postgres Advanced Server 12 and later supports `WITH (ROWIDS)` and transactional `default_with_rowids` settings. The script catalog binds explicit references to `ROWID` and hides the generated column from wildcard expansion.

H2 coverage was checked against H2 2.5.252. Fabric Warehouse and EDB coverage was checked using vendor documentation and local compiler tests. See the [dialect progress tracker](sql-dialect-progress.md).
