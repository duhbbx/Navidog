# Quesail 0.54.70

## SQL editor

- Check directly written dynamic SQL in MySQL-family `PREPARE`, PostgreSQL `EXECUTE`, Oracle `EXECUTE IMMEDIATE`, and local SQL Server `EXEC` and `sp_executesql`. Recognized syntax errors appear as advisories, with the underline and tooltip pointing into the original string.
- Share the source mapping used by diagnostics and completion. The mapping stores an entry only where quoting or escaping changes a character's position, so plain and dollar-quoted SQL do not need a position array.
- Keep computed SQL and remote or impersonated SQL batches outside local diagnostics. The database checks the final command at execution.
