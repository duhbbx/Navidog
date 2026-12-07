# Quesail 0.54.64

## Completion inside prepared SQL text

- Complete table, column, function, and procedure names inside direct SQL string literals passed to `PREPARE`. This includes MySQL, MariaDB, TiDB, and OceanBase MySQL-compatible queries, plus MySQL and MariaDB procedure bodies.
- Continue using the selected connection and namespace catalog, as well as preceding script declarations. Routine-local variables stay outside the prepared SQL scope.
- Map completion edits back to the original quoted text, preserving UTF-8, escaped quotes, and backslashes. Allow completion while typing an unfinished literal.
- Verify the resulting completion edits on MySQL 8.4 and MariaDB 11.4, including Unicode identifiers and `NO_BACKSLASH_ESCAPES`.
