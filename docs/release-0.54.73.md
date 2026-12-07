# Quesail 0.54.73

## PostgreSQL SQL editor

- Parse SQL-level `PREPARE`, `EXECUTE`, `DEALLOCATE`, and `EXPLAIN EXECUTE`. Keep the prepared query and its positional parameter types in the SQL model, with PostgreSQL's base-type semantics for declared parameters.
- Complete tables, fields, aliases, and functions inside prepared queries. Suggest handles defined earlier in the same script in execution and deallocation commands, respecting quoted case and removing deallocated handles.
- Check duplicate declarations, missing parameter types, argument counts, and known deallocated handles while retaining uncertainty about commands that were issued outside the script.
