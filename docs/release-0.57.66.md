# Navidog 0.57.66

- Snowflake analysis recognizes `TABLE(FLATTEN(...))` and chained `LATERAL FLATTEN`. It binds the six output columns, validates named arguments and input types, and suggests options and columns in the SQL editor.
- SQL Server and Fabric Warehouse analysis recognizes `BULK INSERT`. It checks available options, destination names, `ORDER` columns, and SQL Server version limits. Fabric-only formats and options accepted without effect are recorded in the IR. Source paths are redacted in AST and IR displays.
- Added 56 documented SQL cases and editor completion checks. Cloud and server ingestion were outside this release verification. See the [dialect progress tracker](sql-dialect-progress.md).
