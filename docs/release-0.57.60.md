# Quesail 0.57.60

- openGauss uses the JDBC catalog for database and Schema operations. The result editor verifies the table identity, primary key, and cached row values before writing. Cached results support offline WHERE filters and typed SQL export.
- Use gs_dump for a Schema or table SQL export. Select the installed openGauss tool through PATH or the absolute executable path in QUESAIL_OPENGAUSS_GS_DUMP. Scoped table dumps follow gs_dump's dependency and trigger rules.
- Move ordinary indexes and database defaults with the native tablespace commands. Table copies use native LIKE and preserve supported foreign keys and independent serial sequences. Sequence renames leave their progress in place.
- Replace ordinary populated materialized views in a transaction and preserve supported indexes, ownership, comments, and placement. Incremental views and views with specialized storage or explicit grants remain available for definition inspection.
- Call routines and public package members using JDBC bindings and catalog signatures. Servers with the plpgsql_dependency option use native compilation. Other servers use native language validators or a rolled-back package validation transaction.
