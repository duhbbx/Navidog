# Navidog 0.57.69

- Apache Derby recognizes declared global temporary tables and session schema changes. Local analysis tracks row-retention clauses, resolves qualified temporary tables before same-name physical tables, and restores the physical table binding after the temporary table is dropped.
- Derby analysis checks restrictions on temporary table constraints, generated-column writes, and ALTER TABLE and CREATE INDEX targets. Known schema changes affect later statements and dynamic schema inputs defer unqualified name resolution.
- EDB SPL recognizes autonomous transaction pragmas and transaction control statements. The procedural model and editor outline retain the pragma and its source range, and embedded SQL carries the inherited autonomous scope.
- Added 46 SQL fixtures. Derby behavior was compared with embedded Derby 10.17.1.0. EDB was verified locally against the official grammar. See the [dialect progress tracker](sql-dialect-progress.md).
