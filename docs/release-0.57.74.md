# Navidog 0.57.74

- Redshift binds relation identifiers and SUPER attribute paths using the active session configuration. The compiler retains SET, SET LOCAL, RESET, and SHOW settings and tracks setting changes across transactions and savepoints.
- Spanner GoogleSQL and PostgreSQL scripts track dependencies among views, tables, and referenced columns. Diagnostics identify conflicting DROP and RENAME statements, cycles, and incompatible changes to directly projected columns. This release checks definitions available within the script.
- Added 70 SQL fixtures. Spanner behavior was checked against emulator 1.5.59. Redshift coverage follows the AWS language reference, with service verification pending. See the [dialect progress tracker](sql-dialect-progress.md).
