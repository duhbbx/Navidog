# Quesail 0.57.63

- H2 PostgreSQL mode supports script mode changes, ordinal grouping, a single source for `UPDATE FROM`, and `ON CONFLICT DO NOTHING`. Type analysis follows H2's behavior for `MONEY`, `OID`, `JSONB`, and unsized numeric declarations.
- Fabric Warehouse supports `SELECT INTO`, including set queries, and checks UTC snapshots specified with `OPTION (FOR TIMESTAMP AS OF ...)`.
- Fabric Warehouse `COPY INTO` supports CSV, JSONL and Parquet sources. The compiler checks mappings and options and omits credentials and storage URLs from AST and IR output.
- EDB Postgres Advanced Server 12 and later supports `WITH (ROWIDS)` and transactional `default_with_rowids` settings. The script catalog binds explicit references to `ROWID` and hides the generated column from wildcard expansion.

H2 coverage was checked against H2 2.5.252. Fabric Warehouse and EDB coverage was checked using vendor documentation and local compiler tests. See the [dialect progress tracker](sql-dialect-progress.md).

- Huawei GaussDB supports browsing accessible databases and schemas, editing table definitions and row data, and searching native routine catalogs.
- GaussDB shares the JDBC result editor and transaction framework. Row changes verify database, relation and storage identity with the original record values.
- Tablespace operations include capacity limits and existing storage placement. Native SQL export uses the Huawei distribution of gs_dump configured through QUESAIL_GAUSSDB_GS_DUMP.
- Materialized views, function calls, procedure debugging and program packages use GaussDB catalogs. Package compilation follows the server's plpgsql_dependency setting.
