# Quesail 0.54.46

## SQL Server EXECUTE

- Parse and display module invocations in queries and stored procedure bodies. The model retains return variables, named and positional arguments, DEFAULT and OUTPUT, module variables, multipart names, RECOMPILE, and the NONE and UNDEFINED result-set policies.
- Complete module and parameter names from known signatures, local variables at argument values, and valid EXECUTE options. The analysis checks parameter names without assuming defaults from incomplete system catalog facts.
- Preserve native hexadecimal binary literals and session variables during formatting and SQL generation.
- Validate 33 original, formatted, and generated scripts with Microsoft's T-SQL ScriptDOM parser.
