# Navidog 0.57.89

- QuestDB `SAMPLE BY` recognizes explicit timestamp designation and diagnoses proven missing or descending timestamps in derived inputs.
- The analyzer checks `FILL(NONE)` combinations and counts a lower bound of distinct aggregate fill slots. `PREV(...)` retains its source argument in the AST and IR.
- Adds 20 SQL fixtures for 14,486 total. Native behavior was checked against QuestDB 9.1.0.

## 数据库方言

- QuestDB 检查采样的时间戳指定、已知排序和补点参数数量。
- `PREV(...)` 的参数进入 AST 和 IR。QuestDB 9.1.0 实库仍取当前聚合列的上一值。
