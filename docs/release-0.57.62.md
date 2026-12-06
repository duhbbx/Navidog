# Navidog 0.57.62

- Integrates SQL frontends for additional database products and compatibility modes. The [dialect progress tracker](sql-dialect-progress.md) lists each profile and its verified grammar coverage.
- H2 scripts preserve native comment, string, and identifier boundaries. Numbered JDBC parameters share values within a statement.
- H2 Regular, Oracle, and STRICT modes apply across `SET MODE` statements. H2 Legacy JDBC URLs can select the same compiler profiles for editor diagnostics and execution analysis.
- MySQL NDB analysis covers Disk Data tablespaces, log file groups, file ownership, and indexes on explicitly disk-backed columns.
- SQL analysis workers have stack space for nested queries. Transwarp package scripts preserve their slash-delimited definitions.

- MogDB exposes the current database, schemas, tables, views, routines, packages, accounts, and tablespaces through its JDBC driver.
- Table browsing and cached result editing preserve database and table identity. Table design, editing, copy, and index movement use explicit transactions where supported.
- SQL dumps use the MogDB-supplied gs_dump executable set by NAVIDOG_MOGDB_GS_DUMP. Scoped dumps follow MogDB's native dependency rules.
- Routine operations resolve overloads by native OID and bind JDBC arguments. Functions and procedures use DBE_PLDEBUGGER where the server grants access, and A mode packages expose public members. Program packages compile when saved.
- Table and index placement uses native tablespace DDL. Tablespace settings include location and a per-node capacity limit. User creation can set default and temporary tablespaces and a permanent space quota.
