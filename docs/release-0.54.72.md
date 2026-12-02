# Navidog 0.54.72

## PostgreSQL SQL editor

- Parse and regenerate `EXPLAIN`, including typed options and legacy `ANALYZE VERBOSE` syntax. Analyze enclosed queries, data-changing statements, and `CREATE TABLE AS` or `CREATE MATERIALIZED VIEW AS`.
- Complete plan options and the tables, columns, aliases, functions, and CTE names inside the planned statement. The SQL model retains the typed options and the separate query being planned.
- Keep `ANALYZE OFF` planning separate from statements that execute writes. Apply write warnings to analyzed updates and deletes, refresh metadata for successful analyzed object creation, and keep generic plans' positional parameters in the server's scope.
