# Quesail 0.54.68

## SQL Server sp_executesql scope and parameters

- Identify SQL Server's system procedure and retain the command and parameter declarations in the SQL model.
- Complete tables, columns, functions, procedures, and declared parameters inside the command string. Preserve argument types and output direction from a literal `@params` declaration.
- Use the database named in a three-part system procedure call. Separate the dynamic batch's variables from its caller's variables and keep remote calls outside the local metadata scope.
