# Navidog 0.54.80

- Parse SQL Server cursor declarations, cursor variables and assignments, `OPEN`, directional `FETCH`, `CLOSE`, and `DEALLOCATE`.
- Complete tables, columns, and functions in the cursor's SELECT, plus qualified columns in `FOR UPDATE OF`, declared cursors, and procedure variables in `FETCH INTO`.
- Keep local cursors inside their batch and respect explicit `GLOBAL` lookups. Validate cursor, offset, and destination variable usage in procedures, and check update columns against complete source metadata.
- Compare original, formatted, and regenerated SQL with Microsoft ScriptDOM, including ISO-style cursors, cursor variables, and GLOBAL references.
