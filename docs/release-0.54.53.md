# Quesail 0.54.53

## Completion for database object management

- Complete relation and column names in PostgreSQL and Oracle `COMMENT ON COLUMN`. Check the column against the resolved relation when its metadata is complete.
- Parse `DROP FUNCTION` and `DROP PROCEDURE` in PostgreSQL, MySQL-family dialects, Oracle, and SQL Server. PostgreSQL also supports `DROP ROUTINE` and routine comments.
- Preserve PostgreSQL signatures, including named arguments, argument modes, variadic arrays, and column `%TYPE` references. Complete target routines and the argument types available in cached overloads.
- Apply routine name matching before the catalog result limit so completion can find matching names in large schemas.
