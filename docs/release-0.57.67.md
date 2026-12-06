# Navidog 0.57.67

- EDB Postgres Advanced Server support recognizes SPL package specifications and bodies, public signatures and state, private declarations, member scope, and initialization. Package body completion can suggest variables from the specification. The script catalog restores package declarations on rollback.
- Spanner PostgreSQL supports stored, virtual, and hidden columns. Local analysis checks generation expressions, write restrictions, primary-key restrictions, and references to commit-timestamp columns. The stored or virtual form stays available in the compiler model.
- Added 55 SQL fixtures. Spanner acceptance and rejection cases were compared with the official 1.5.59 emulator. EDB was verified with local compiler tests. See the [dialect progress tracker](sql-dialect-progress.md) for remaining server coverage.
