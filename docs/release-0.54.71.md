# Quesail 0.54.71

## Oracle SQL editor

- Parse named cursors in PL/SQL blocks and package bodies. Model the declaration scope, formal inputs, default expressions, and positional and named arguments in cursor `FOR` loops.
- Complete table, column, function, and parameter names inside cursor queries. Complete visible cursor names and argument labels in loop headers, and suggest projected record fields inside the loop.
- Validate duplicate projections, missing or duplicate cursor arguments, and references to fields outside their scope. Preserve unqualified cursor parameter spellings when metadata cannot resolve column precedence.
- Parse `OPEN`, `FETCH INTO`, `CLOSE`, and procedural cursor attributes. Complete the cursor name, `%ROWTYPE` anchors, record members, and `%FOUND`, `%ISOPEN`, `%NOTFOUND`, and `%ROWCOUNT`.
- Check known fetch widths and record fields using the cursor query's projected columns. Keep Oracle's named, positional, and default argument behavior when regenerating SQL.
