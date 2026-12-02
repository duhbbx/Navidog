# Navidog 0.54.57

## Object completion in inspection and partition statements

- Complete the optional column of MySQL-family `DESCRIBE`, `DESC`, and table-form `EXPLAIN` from the selected table or view.
- Offer views for `SHOW CREATE TABLE` and restrict `EXCHANGE PARTITION … WITH TABLE` to base tables.
- Filter relation kind, namespace, and name before applying catalog candidate limits. Resolve explicit MySQL database qualifiers when the catalog contains that database.
- Verify the generated and formatted inspection statements on MySQL 8.4 and MariaDB 11.4 and check the effects of a MySQL partition exchange.
