# Navidog 0.54.92

- Bind nested Oracle PL/SQL record fields in expressions, assignments and `%TYPE` declarations. Complete each segment of a known record path, including block-qualified variables and catalog-backed row fields.
- Support nested field destinations in `SELECT INTO`, cursor `FETCH INTO` and dynamic SQL. Retain paths in the model and validate known destination widths and fields.
- Verified seven original, formatted and regenerated SQL cases on Oracle.

## 中文

- 支持 Oracle PL/SQL 在表达式、赋值和 `%TYPE` 中使用嵌套记录字段，根据当前路径逐层补全，支持带块标签和有元数据的行记录。
- 支持 `SELECT INTO`、游标 `FETCH INTO` 和动态 SQL 的嵌套字段目标。模型保留完整路径，检查已知字段和结果列数。
- 在 Oracle 实库比对七个场景的原始、格式化和生成 SQL。
