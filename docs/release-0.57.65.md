# Navidog 0.57.65

- Added local SQL compiler profiles for H2 Legacy, DB2, Derby and HSQLDB compatibility modes. Analysis recognizes each mode’s pagination, identity and type declarations, sequences, system tables and reading clauses.
- H2 scripts honor SQL Server bracket identifiers in the editor, SQL file execution, prepared parameter detection and mutation checks. Mode switches affect subsequent statements within the same script.
- Verified 51 new SQL cases against H2 2.5.252. See the [dialect progress tracker](sql-dialect-progress.md) for covered syntax and remaining session behavior.
