# Navidog 0.57.70

- Spanner PostgreSQL supports creating, altering, and dropping change streams. The typed model records tracked relations, key-only tracking, and filter options. Local analysis detects missing tables and columns and rejects changes that would drop a tracked relation or column.
- When editing a Spanner change stream, Navidog suggests tables, eligible columns, existing stream names, and configuration options. Common statements were checked against Spanner Emulator 1.5.59. For retention limits, Navidog follows the managed service range of 24 hours to 30 days. The emulator allows up to 7 days.
- Derby supports `FOR UPDATE OF`, `FOR READ ONLY`, `FOR FETCH ONLY`, and query-level isolation. Analysis checks whether the query shape permits updates and resolves physical column names for completion. Positioned writes retain cursors named through JDBC. Local acceptance and rejection were checked against Derby 10.17.1.0.
- Added 77 SQL fixtures. See the [dialect progress tracker](sql-dialect-progress.md).
