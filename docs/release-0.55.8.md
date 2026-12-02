# Navidog 0.55.8

- Apache Doris wildcard projections support `REPLACE` and can combine it with `EXCEPT` in either order. The AST and IR retain each replacement expression and its output name.
- Completion offers replacement targets from the current wildcard, skips removed and already replaced columns, and keeps expression completion in the source scope. Diagnostics report ambiguous, missing, repeated and excluded targets.

## 简体中文

- Apache Doris 支持在通配符投影中使用 `REPLACE`，并可按任意先后顺序与 `EXCEPT` 组合。AST 和 IR 保留替换表达式及其输出列名。
- 编辑器根据当前通配符补全替换列，跳过已排除或替换的列。替换表达式使用来源表作用域，检查会定位歧义、缺失、重复和已排除的目标。
