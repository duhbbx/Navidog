# Navidog 0.54.78

- Parse bound and unbound PL/pgSQL cursors in functions, procedures, and anonymous blocks. Support named cursor arguments, static and dynamic `OPEN FOR`, `FETCH`, `MOVE`, `CLOSE`, and loops over bound cursors.
- Complete table, column, and function names inside cursor queries. Complete cursor names, named arguments, destination variables, and fields projected by a cursor inside its loop.
- Keep cursor variables, query output, movement expressions, and argument scopes in the shared model. Check known cursor target types, argument counts, row-locking conflicts, and one-row `FETCH` rules.
- Verified original, formatted, and generated SQL against a disposable PostgreSQL test schema, including positioned writes and a cursor returned from a function.
