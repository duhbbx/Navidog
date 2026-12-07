# Quesail 0.54.62

## PostgreSQL row policy grammar and expression completion

- Parse, validate, format, and regenerate `CREATE POLICY`, `ALTER POLICY`, policy renames, and `DROP POLICY`.
- Complete the target table and legal clause keywords. Complete row fields and functions in `USING` and `WITH CHECK`, and recognize table scope inside their subqueries.
- Validate boolean predicates and disallowed command/clause combinations. Preserve guarded drops when the referenced table is absent.
- Verify on PostgreSQL 18 that original, formatted, and regenerated policies expose identical rows through creation, alteration, and removal.
