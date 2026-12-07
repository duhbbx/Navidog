# Quesail 0.54.67

## SQL Server dynamic batches and completion

- Parse, validate, format, and regenerate parenthesized `EXEC` and `EXECUTE`, including command concatenation, linked servers, bind arguments, impersonation clauses, and named result-set options.
- Complete objects inside directly quoted local T-SQL batches. Preserve national character literals and quote escaping, including when editing a procedure.
- Keep remote and impersonated batches outside the local catalog scope. Invalidate script-local metadata after an anonymous block executes dynamic SQL.
- Compare 27 input cases and 36 formatted or regenerated statements with Microsoft ScriptDOM.
