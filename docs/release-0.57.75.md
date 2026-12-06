# Navidog 0.57.75

- Apache Derby supports parsing, checking and editing CREATE TRIGGER and DROP TRIGGER. Completion uses the subject table and the declared OLD, NEW, OLD_TABLE and NEW_TABLE aliases. Diagnostics cover read-only transition tables, invalid BEFORE actions and SESSION references.
- Exasol parses PREFERRING in SELECT, UPDATE and DELETE. The editor completes preference operators, partition keys and visible columns. AST and IR preserve grouping and the sources of expressions. The compiler observes connection versions for FROM-less SELECT.
- Added 75 SQL fixtures. Representative Derby cases were checked against Derby 10.17.1.0. Exasol coverage follows its language reference, with service verification pending. See the [dialect progress tracker](sql-dialect-progress.md).
