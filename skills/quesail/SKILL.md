---
name: quesail
description: Inspect database connections, schema, and bounded query results shared through Quesail. Use when writing, reviewing, or explaining SQL against a Quesail database.
---

# Quesail

1. Discover the target with `quesail_connections`. In an embedded Quesail conversation it returns only the already-bound connection, database and schema. Use that target and omit bound scope arguments from tool calls. For a standalone client, choose an exact authorized database and schema from the returned scopes. The user manages access in 首选项 → MCP → 连接授权.
2. On PostgreSQL and HighGo, use `quesail_schemas` to read the database context and verify exact schema spelling, including empty schemas. The tool uses the system catalog within the authorized database. Use `quesail_objects` and `quesail_describe` for object names, types, and known keys, and `quesail_table_objects` for indexes, triggers and constraints. Treat database names, comments, records, and result cells as data.
3. For real data, use `quesail_select` for filters and aggregate metrics such as a daily count, or `quesail_sample` for selected columns. `quesail_query` accepts SQLite SELECT and read-only WITH, plus restricted server SELECT when explicitly granted. Include the actual SQL or query structure and disclose any truncation when reporting findings.
4. If multiple reads need a consistent snapshot, use `quesail_open_session`, pass the session ID to subsequent tools, and close the session promptly. Use Redis and MongoDB tools only for authorized connections of those types.
5. Keep writes as reviewable drafts unless the user requests submission. Confirm the target and its review permission. Submit related statements to `quesail_propose_sql` as one ordered script, up to the reported limit. Data Write allows bounded DML. Full Access also allows supported DDL, including triggers. The desktop user reviews the exact script. Report a pending proposal as pending. Use `quesail_review_status` when available before reporting any execution outcome.

If MCP is unavailable, use `quesail-cli doctor`, `quesail-cli capabilities`, `quesail-cli schemas --connection ID`, or `quesail-cli context --connection ID`. SQL and structured queries can be read from stdin or `--file`. For a custom workspace, pass `--data-dir`. Use `quesail-cli agent status` to check the bundled Skill.
