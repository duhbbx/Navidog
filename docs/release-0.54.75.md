# Navidog 0.54.75

## SQL editor

- Parse positioned `UPDATE` and `DELETE` through `WHERE CURRENT OF` in PostgreSQL, Oracle PL/SQL, and SQL Server. Retain the current-row operation in the SQL model, including SQL Server global cursor and cursor-variable forms.
- Complete visible PostgreSQL and Oracle cursor names and PostgreSQL procedural `refcursor` variables. Check known closed PostgreSQL cursors and verify that referenced Oracle cursors were declared with `FOR UPDATE`.
- Recognize a positioned write as targeting one cursor row in write-risk analysis. Show the cursor reference and the statements enclosed by PostgreSQL `EXPLAIN`, `PREPARE`, and `DECLARE` in SQL structure navigation.
