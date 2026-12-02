# Navidog 0.55.10

- Add a dedicated SQL compiler frontend for H2. The editor uses H2 identifier folding and catalog rules for H2 connections, with quoted spelling preserved.
- Parse, validate, complete, and regenerate keyed `MERGE INTO` and `MERGE USING`. Bind target columns, validate row widths and key lists, and complete source and branch keywords.
- Support H2 `TOP`, `LIMIT`, `OFFSET`, `FETCH`, `MINUS`, named windows, filtered aggregates, `DISTINCT ON`, `QUALIFY`, and `FOR UPDATE` wait policies.
- Verify representative SQL and generated SQL against H2 2.3.232 in memory.

## 中文

- 为 H2 增加独立 SQL 前端，连接编辑器按 H2 规则匹配元数据，保留引用标识符的原始大小写。
- 支持 H2 两种 `MERGE` 的语法、语义、补全与原生生成，检查列名、匹配键和数据列数。
- 支持 `TOP`、`LIMIT`、`OFFSET`、`FETCH`、`MINUS`、命名窗口、聚合过滤、`DISTINCT ON`、`QUALIFY` 和 `FOR UPDATE` 等查询语法。
- 在 H2 2.3.232 内存库验证代表性语句和生成结果。
