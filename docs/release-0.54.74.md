# Navidog 0.54.74

## PostgreSQL SQL editor

- Parse SQL-level `DECLARE CURSOR`, `FETCH`, `MOVE`, `CLOSE`, and `EXPLAIN DECLARE`. Keep the cursor's query, holdability, scroll mode, direction, and signed count in the SQL model.
- Complete tables, columns, aliases, and functions inside the cursor query. Suggest active cursor names in fetch, move, and close commands. Track holdable and non-holdable cursors across commits, explicit closes, and savepoint rollbacks in the current script.
- Check known closed cursors, incompatible hold/lock options, and backward movement on an explicit `NO SCROLL` cursor.
