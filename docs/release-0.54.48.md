# Quesail 0.54.48

## PostgreSQL function row sources

- Parse PostgreSQL functions in FROM, JOIN, UPDATE FROM, DELETE USING, and MERGE USING. Support ROWS FROM, typed record columns, LATERAL, column aliases, and WITH ORDINALITY.
- Complete function names and named arguments in row sources. Complete the available input columns inside function arguments and result fields in the enclosing statement.
- Cache named OUT columns, RETURNS TABLE columns, and composite result fields in SQLite for use in completion and diagnostics.
- Preserve lateral join predicates and source ordering when generating PostgreSQL SQL. Cross-engine conversion and local planning require an explicit function implementation.
