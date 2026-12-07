# Quesail 0.54.81

- Parse SQL Server table variable declarations and use them as local relations in SELECT, INSERT, UPDATE, DELETE, and OUTPUT INTO.
- Complete table variable names and declared columns in the current batch or procedure. Check missing and duplicate declarations and unknown columns against the local definition.
- Keep local tables out of separately executed dynamic SQL and clear the batch namespace at GO. Preserve GO boundaries in regenerated Transact-SQL.
- Validate original, formatted, and generated scripts with Microsoft ScriptDOM, including OUTPUT INTO and repeated names in separate batches.
