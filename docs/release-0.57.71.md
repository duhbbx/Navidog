# Navidog 0.57.71

- Spanner views retain `SQL SECURITY INVOKER` or `DEFINER` in the AST and typed model. The editor suggests view security keywords. PostgreSQL profiles retain the legacy `security_invoker` option and GoogleSQL profiles apply stricter column qualification and output naming rules.
- Redshift supports `UNNEST WITH OFFSET`, PartiQL array iteration, and object `UNPIVOT … AT`. The compiler binds the row sources to their preceding inputs and exposes their typed outputs in editor completion.
- Added 84 SQL fixtures. Spanner view behavior was checked against Emulator 1.5.59. Redshift work was validated locally against the AWS syntax reference. See the [dialect progress tracker](sql-dialect-progress.md).
