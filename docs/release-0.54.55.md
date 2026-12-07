# Quesail 0.54.55

## PostgreSQL routine signatures and table result completion

- Support unnamed PostgreSQL routine parameters and complete their positional references, such as `$1` and `$2`.
- Parse and regenerate SQL-language functions declared with `RETURNS TABLE` or `RETURNS SETOF`, preserving result names, argument modes, and identifier quoting.
- Offer declared result columns when a function is used as a row source later in the same script. Use server metadata for existing functions.
- Verify result rows, positional binding, and regenerated signatures on PostgreSQL.
