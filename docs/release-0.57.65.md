# Navidog 0.57.65

- UXDB uses its native catalog for database and schema navigation, table editing, result sets, object search and materialized views.
- SQL export uses the matching `ux_dump` on `PATH`, or the executable selected with `NAVIDOG_UXDB_UX_DUMP`.
- Tablespace tools cover relation placement, storage properties and capacity limits through `max_space_size`. UXDB controls enforcement through `enable_resource_limit`.
- Routine validation recognizes the native PL/uxSQL and PL/SQL validators. The debugger selects the matching `pldbgapi` or `plsqlpldbgapi` extension.
- Package compilation validates current definitions in a transaction. Public member browsing and calls use the package specification and typed JDBC parameters.
