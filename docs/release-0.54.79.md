# Navidog 0.54.79

- Parse Oracle `SYS_REFCURSOR` declarations and parameters, static and dynamic `OPEN FOR`, `FETCH`, and `CLOSE`.
- Complete tables, columns, and functions in a static cursor query or a literal SQL string. Complete cursor variables, dynamic bind expressions, fetch targets, and cursor attributes in their PL/SQL scope.
- Preserve `%ISOPEN`, `%FOUND`, `%NOTFOUND`, and `%ROWCOUNT` through local variable renaming. Check that `OPEN FOR` uses a writable cursor and input-only dynamic bind arguments.
- Verified equivalent results for original, formatted, and generated SQL on an isolated Oracle server, including cursors returned through OUT parameters.
