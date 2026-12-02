# Navidog 0.54.41

## SQL language support

- **PostgreSQL** gains `DISTINCT ON`, all four row lock strengths and relation targets, index inference collations and operator classes in `ON CONFLICT`, and identity overrides. `MERGE` recognizes the PostgreSQL 17 branches and `RETURNING`, while PostgreSQL 18 adds explicit `OLD` and `NEW` row references and aliases in `RETURNING`. Query and source editors use the selected or detected PostgreSQL version for diagnostics and completion.
- **Oracle** gains hierarchical queries with `START WITH`, `CONNECT BY`, `PRIOR`, `CONNECT_BY_ROOT`, and `ORDER SIBLINGS BY`, plus the hierarchy pseudocolumns and path function. Hierarchy validation follows the documented Oracle 19c predicate grammar. The locking grammar recognizes column targets and `NOWAIT`, `WAIT`, and `SKIP LOCKED`.
- **MySQL** gains expression-based and column-based `RANGE` and `LIST` layouts and named or automatic `HASH` and `KEY` subpartitions. The parser checks partition bounds, unique keys, definition counts, and duplicated names. `ALTER TABLE` covers adding, reorganizing, truncating, exchanging and maintaining partitions, as well as removing partitioning. `SELECT`, `INSERT`, `REPLACE`, `UPDATE`, and `DELETE` preserve explicit partition selection. Query safety confirmations identify the affected partitions and can preview how many rows a partition truncation would clear.
- **MariaDB, TiDB, and OceanBase in MySQL mode** gain their native locking clauses and supported wait forms. TiDB validates `FOR UPDATE OF` table or alias targets. These engines and MySQL accept `USING` on `CROSS JOIN` and `STRAIGHT_JOIN`, preserving the fixed order of `STRAIGHT_JOIN`.
- **SQL Server** gains table-valued functions and `APPLY`, including typed `OPENJSON … WITH` output and metadata-backed user-defined function columns. `FOR JSON`, `FOR XML`, and `FOR BROWSE` are represented in the query model.
- **SQLite** gains multiple ordered UPSERT branches and native join precedence when comma joins and explicit joins are mixed. `USING` preserves SQLite's column order, and generated SQL preserves explicit `CROSS JOIN` order.

These additions feed the syntax tree, shared SQL model, formatter, and same-dialect generation. Editor diagnostics and completion use the relevant dialect context. Cross-dialect conversion reports cases that require an explicit mapping, including physical partition layouts and incompatible lock clauses.

## Verification

Database comparisons use disposable databases to check results, output column order, and table definitions alongside the C++ fixtures. SQL Server syntax was checked against Microsoft's ScriptDom parser. MySQL partition bounds that depend on server collation or storage engine configuration are resolved by the database.
