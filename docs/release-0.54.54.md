# Quesail 0.54.54

## PostgreSQL SQL-language routine bodies

- Parse and complete SQL inside dollar-quoted function and procedure bodies, standard `RETURN` expressions, and PostgreSQL 14+ `BEGIN ATOMIC` blocks.
- Use SQL-language name resolution for parameters and columns, including positional parameters and qualification with the routine name.
- Keep atomic bodies intact when splitting scripts for execution. Preserve the distinction between quoted and parse-time SQL bodies when regenerating definitions.
- Validate the results and definition timing of original, formatted, and regenerated SQL on PostgreSQL.
