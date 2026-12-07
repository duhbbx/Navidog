# Quesail 0.57.66

- Snowflake analysis recognizes `TABLE(FLATTEN(...))` and chained `LATERAL FLATTEN`. It binds the six output columns, validates named arguments and input types, and suggests options and columns in the SQL editor.
- SQL Server and Fabric Warehouse analysis recognizes `BULK INSERT`. It checks available options, destination names, `ORDER` columns, and SQL Server version limits. Fabric-only formats and options accepted without effect are recorded in the IR. Source paths are redacted in AST and IR displays.
- Added 56 documented SQL cases and editor completion checks. Cloud and server ingestion were outside this release verification. See the [dialect progress tracker](sql-dialect-progress.md).

- HighGo uses the PostgreSQL-compatible catalog, table designer, result editor, bulk table tools and server account workspace.
- Tablespace tools list placement and storage, migrate tables and indexes, and manage owners and planner settings using the native catalog.
- SQL export accepts the matching HighGo `pg_dump` executable through `QUESAIL_HIGHGO_PG_DUMP`.
- Functions, procedures, triggers and materialized views use shared PostgreSQL object operations. The HighGo debugger checks the server's `pldbgapi` extension.
- Public members of Oracle-compatible packages can be browsed and called with typed arguments. Package compilation uses native `ALTER PACKAGE`.
