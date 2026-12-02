# Navidog 0.54.45

## Named routine arguments

- Parse named and mixed argument lists in PostgreSQL and Oracle function expressions and CALL statements. PostgreSQL also retains its legacy named association spelling.
- Preserve quoted formal names, argument order and association tokens in the SQL model, formatter and native SQL generator.
- Suggest applicable parameters from earlier routine declarations or verified catalog signatures. Existing formal names and positions already supplied are excluded. After a named association token, completion offers values from the current expression scope.
- Report duplicate names, positional arguments following named arguments, and mismatched or missing formals when the signature is known. PostgreSQL defaults and procedure output parameters participate in signature checks.
- Compare nine statements on native PostgreSQL and Oracle across original, formatted and generated SQL.
