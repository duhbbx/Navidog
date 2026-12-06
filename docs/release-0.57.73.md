# Navidog 0.57.73

- Snowflake parses Time Travel row sources and zero-copy clones. The editor offers snapshot kinds, and AST and IR retain historical expressions, source relations, and clone options. Local catalog binding checks current clones and leaves historical clone columns unresolved.
- Db2 LUW parses application-period table definitions and temporal UPDATE, DELETE, and MERGE branches. The compiler checks period columns, maps parameter markers to known date or timestamp types, and preserves the period in native SQL output.
- Added 83 SQL fixtures and verified the new coverage locally against the Snowflake and Db2 language references. Live service behavior remains pending for both. See the [dialect progress tracker](sql-dialect-progress.md).
