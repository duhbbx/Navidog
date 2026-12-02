# Navidog 0.54.76

- Parse Oracle `INSERT ALL` and `INSERT FIRST` with multiple destinations, ordered `WHEN` arms, and optional `ELSE` in the shared SQL model.
- Complete each destination table and column list independently. Conditions and value expressions use the source query's output names. The source query keeps its own table, alias, column, and function completion.
- Validate known destination columns and arity, and retain the difference between all-match and first-match routing through Oracle SQL generation. Cross-dialect conversion reports the need for a destination-specific routing rewrite.
- Verified original, formatted, and regenerated SQL against an isolated Oracle server, including unconditional and conditional inserts.
