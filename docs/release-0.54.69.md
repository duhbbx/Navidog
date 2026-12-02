# Navidog 0.54.69

## Anonymous blocks and query loop completion

- Parse dollar-quoted PostgreSQL `DO` blocks with leading or trailing `LANGUAGE plpgsql`. Preserve their script boundaries and show the block in SQL analysis and structure navigation.
- Parse PostgreSQL query loops with `SELECT`, `RETURNING`, and `IN EXECUTE ... USING`. Complete object names at the source query and infer record fields from its result columns inside the loop.
- Parse Oracle inline cursor `FOR` loops, with implicit record scope, aliases, and record field access. Diagnose duplicate result names and references to fields outside the known record.
- Keep loop-specific record fields scoped to the body and avoid inferring a PostgreSQL record shape if it can be replaced inside the loop.
- Verify original, formatted, and regenerated forms on PostgreSQL 18 and Oracle Database Free.
