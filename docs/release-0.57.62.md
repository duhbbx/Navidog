# Navidog 0.57.62

- Integrates SQL frontends for additional database products and compatibility modes. The [dialect progress tracker](sql-dialect-progress.md) lists each profile and its verified grammar coverage.
- H2 scripts preserve native comment, string, and identifier boundaries. Numbered JDBC parameters share values within a statement.
- H2 Regular, Oracle, and STRICT modes apply across `SET MODE` statements. H2 Legacy JDBC URLs can select the same compiler profiles for editor diagnostics and execution analysis.
- MySQL NDB analysis covers Disk Data tablespaces, log file groups, file ownership, and indexes on explicitly disk-backed columns.
- SQL analysis workers have stack space for nested queries. Transwarp package scripts preserve their slash-delimited definitions.
