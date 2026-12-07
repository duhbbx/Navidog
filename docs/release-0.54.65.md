# Quesail 0.54.65

## PostgreSQL dynamic SQL and completion

- Parse PL/pgSQL `EXECUTE` with `USING` and optional `INTO STRICT` in either supported order. Keep destination variables and record fields bound to the enclosing procedural scope.
- Complete tables, columns, functions, and procedures in direct command literals for `EXECUTE` and `RETURN QUERY EXECUTE`. Support single quotes, escape strings, and tagged dollar quotes.
- Keep outer routine variables available in `USING` and writable destinations in `INTO`. Preserve both levels of quoting in completion edits.
- Verify PostgreSQL 18 execution of original, formatted, and regenerated routines with bound input values and record-field output.
