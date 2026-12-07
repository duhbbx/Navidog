# Quesail 0.54.51

## PostgreSQL trigger function bodies

- Complete `NEW`, `OLD`, and `TG_*` variables inside PL/pgSQL trigger functions, including trigger arguments such as `TG_ARGV[0]`.
- Bind fields in expressions, assignments, and SQL inside the function. Suggest fields using the cached table shape when the function has one known row-trigger target.
- Preserve qualified records and whole-row expansion when regenerating PostgreSQL. Report invalid formal parameters and unknown fields with a known row shape.
- Verify original, formatted, and regenerated functions against PostgreSQL, including field completion after restoring metadata from disk.
