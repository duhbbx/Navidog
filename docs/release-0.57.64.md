# Navidog 0.57.64

- KingbaseES browsing and search use native database, schema, relation, routine and trigger catalogs, including exact identities for overloaded routines.
- Table design, result editing, table copy and materialized view management reuse the PostgreSQL-compatible JDBC workflows. SQL export uses the matching sys_dump client from `NAVIDOG_KINGBASE_SYS_DUMP` or `PATH`.
- Tablespace management includes online, offline, read-only and read-write transitions, relation placement and optional capacity limits through the installed sys_spacequota extension.
- Routine and package compilation uses KingbaseES SQL. The debugger selects pldbgapi or plsql_pldbgapi according to the routine language and checks the installed extension before starting.
