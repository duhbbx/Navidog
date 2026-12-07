# Quesail 0.57.65

- Added local SQL compiler profiles for H2 Legacy, DB2, Derby and HSQLDB compatibility modes. Analysis recognizes each mode’s pagination, identity and type declarations, sequences, system tables and reading clauses.
- H2 scripts honor SQL Server bracket identifiers in the editor, SQL file execution, prepared parameter detection and mutation checks. Mode switches affect subsequent statements within the same script.
- Verified 51 new SQL cases against H2 2.5.252. See the [dialect progress tracker](sql-dialect-progress.md) for covered syntax and remaining session behavior.

- UXDB uses its native catalog for database and schema navigation, table editing, result sets, object search and materialized views.
- SQL export uses the matching `ux_dump` on `PATH`, or the executable selected with `QUESAIL_UXDB_UX_DUMP`.
- Tablespace tools cover relation placement, storage properties and capacity limits through `max_space_size`. UXDB controls enforcement through `enable_resource_limit`.
- Routine validation recognizes the native PL/uxSQL and PL/SQL validators. The debugger selects the matching `pldbgapi` or `plsqlpldbgapi` extension.
- Package compilation validates current definitions in a transaction. Public member browsing and calls use the package specification and typed JDBC parameters.
