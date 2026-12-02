# Navidog 0.54.44

## SQL completion

- Keep preceding CTEs visible while a FROM or JOIN clause is incomplete. CTEs declared inside a nested query stay in that scope.
- Suggest eligible functions after PostgreSQL JOIN LATERAL and SQL Server APPLY. TABLE queries continue to suggest relations and CTEs.
- The table designer's trigger SQL editor receives the same background catalog snapshots as query and routine editors, including columns for NEW and OLD where the triggering event permits them. SQLite editors match snapshots by database file even when the tree labels the database as main.

## GROUP_CONCAT

- Parse and display multiple arguments, DISTINCT and DISTINCTROW, ordered arguments, and constant separators in the SQL model. Format and generate these expressions in MySQL, MariaDB, TiDB, and OceanBase MySQL mode.
- MariaDB accepts the three native aggregate LIMIT forms and identifies both limit and offset bind values as integers.
- Completion follows the aggregate clause and dialect. Native quirks covered include MySQL and MariaDB binary separators, TiDB parenthesized ordering constants, and OceanBase's window form.
- Compare the original, formatted and generated results for 26 statements across the four native engines.
