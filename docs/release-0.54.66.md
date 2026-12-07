# Quesail 0.54.66

## Oracle EXECUTE IMMEDIATE and completion

- Parse, validate, format, and regenerate `EXECUTE IMMEDIATE`, including `INTO`, `BULK COLLECT INTO`, `USING IN/OUT/IN OUT`, and `RETURNING INTO`.
- Complete tables, fields, functions, and procedures inside a direct command literal, including Oracle alternative quotes and unfinished text.
- Resolve writable variables and record fields in the enclosing PL/SQL scope for `INTO` and output binds. Keep command text in its separate SQL scope.
- Verify original, formatted, and regenerated procedures against Oracle Database Free using output binds, DML returning, and collection results.
