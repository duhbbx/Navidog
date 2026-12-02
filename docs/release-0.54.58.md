# Navidog 0.54.58

## PostgreSQL and Oracle table locks

- Parse, format, validate, and regenerate `LOCK TABLE`, including ordered target lists, dialect-specific lock modes and wait options, PostgreSQL inheritance syntax, and Oracle named partitions and subpartitions.
- Complete lockable relations and the next lock keyword in query editors and procedural bodies. Validate target names against available metadata and exclude PostgreSQL materialized views from candidates.
- Keep table-level locks visible in the AST and SQL model with their target ranges and transaction behavior.
- Verify equivalent lock acquisition on PostgreSQL and Oracle, including Oracle partition-lock contention and release after rollback.
