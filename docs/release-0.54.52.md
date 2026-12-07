# Quesail 0.54.52

## PostgreSQL and Oracle anchored routine declarations

- Support table-column and local-variable `%TYPE` references and table or view `%ROWTYPE` variables in supported procedural scopes.
- Complete schema-qualified relations and column type references. After declaring a record, suggest its cached fields in assignments and expressions, including when the closing body delimiter is missing.
- Bind single-record `SELECT INTO` targets and retain anchored declarations when regenerating SQL for the source dialect. PostgreSQL 17 and later also support array decoration on local anchored declarations.
- Support the matching routine name after an Oracle routine's closing `END`.
