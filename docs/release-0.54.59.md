# Navidog 0.54.59

## Database-qualified object completion

- Offer tables, columns, functions, and procedures in explicit MySQL database qualifiers and SQL Server database/schema qualifiers.
- Reuse database snapshots already cached for the same connection. Keep unqualified lookup in the current database, discard invalidated snapshots, and isolate connections.
- Use only verified definitions for cross-database binding. Unverified cached names can still appear as candidates and cannot assert missing objects.
- Verify qualifier scope, metadata invalidation, fuzzy completion, and editor replacement behavior.
