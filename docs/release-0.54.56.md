# Quesail 0.54.56

## PostgreSQL set-returning procedural functions

- Parse, validate, format, and regenerate PL/pgSQL `RETURN NEXT`, `RETURN QUERY`, and `RETURN QUERY EXECUTE … USING`.
- Complete tables, columns, functions, and variables in row-producing queries inside procedural functions. Complete visible variables and expressions in the dynamic command and its `USING` arguments.
- Bind `RETURNS TABLE` columns as output variables, including their PostgreSQL positional aliases. Check whether the function signature allows an expression in `RETURN NEXT` or a bare `RETURN`.
- Verify returned rows and write results for the original, formatted, and regenerated SQL on PostgreSQL 18.
