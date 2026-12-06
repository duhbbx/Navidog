# Navidog 0.57.64

- H2 MySQL and MariaDB modes support binary literals, conflict handling, `REPLACE INTO`, inline indexes and display-width types.
- H2 SQL Server mode supports bracket identifiers, binary literals, column identities, table hints, write limits with `TOP`, and compatibility types.
- EDB SPL analyzes procedures, functions and anonymous blocks. SQL completion includes routine parameters, cursor attributes and fields from cursor loops and `%ROWTYPE` declarations.
- Snowflake dynamic table analysis records refresh options, binds projected columns, checks known upstream target lags, and rejects writes to known dynamic tables. Explicit transactions track refresh restrictions and DDL implicit commits.

The 86 H2 cases were checked against H2 2.5.252. EDB and Snowflake were checked using vendor documentation and local compiler tests. See the [dialect progress tracker](sql-dialect-progress.md).

- KingbaseES browsing and search use native database, schema, relation, routine and trigger catalogs, including exact identities for overloaded routines.
- Table design, result editing, table copy and materialized view management reuse the PostgreSQL-compatible JDBC workflows. SQL export uses the matching sys_dump client from `NAVIDOG_KINGBASE_SYS_DUMP` or `PATH`.
- Tablespace management includes online, offline, read-only and read-write transitions, relation placement and optional capacity limits through the installed sys_spacequota extension.
- Routine and package compilation uses KingbaseES SQL. The debugger selects pldbgapi or plsql_pldbgapi according to the routine language and checks the installed extension before starting.
