# Navidog 0.54.43

## SQL completion

- Relation names now follow parser context in incomplete DML and DDL. Covered positions include MERGE and DELETE sources, qualified write targets, index and foreign-key targets, MySQL table cloning, SQLite trigger targets, and PostgreSQL COPY, TRUNCATE and VACUUM targets.
- MERGE write lists, COPY and VACUUM suggest columns from the owning table. Projection commas, relation commas and function argument parentheses can open completion while the statement is still being written.
- SQL Server suggests schema-qualified scalar functions in expressions and completes modules after EXECUTE, including optional return assignments. PostgreSQL suggests eligible functions in FROM and includes the current routine in recursive calls.
- SQL Server FORCESEEK validates index key prefixes when the catalog knows their order. Completion offers the next key and excludes included columns.

## SQLite maintenance SQL

- Parse, format and generate VACUUM, VACUUM INTO, ANALYZE and REINDEX with SQLite-specific targets.
- Completion suggests available schemas, relations, indexes and built-in collations. VACUUM INTO checks known filename types and detects explicit active transactions during local script analysis.
