# Quesail 0.57.7

- Add independent PolarDB-X / DRDS and DoltgreSQL connection presets, using the bundled MySQL and PostgreSQL protocol clients. Saved profiles keep distinct product keys.
- Add GreatSQL sequence catalogs using its DB/NAME dictionary fields and preserve CACHE_NUM, cycle and order options in generated CREATE DDL. Existing sequence edits omit START and unchanged bound clauses.
- Add PolarDB-X typed sequence definitions for SIMPLE, NEW, GROUP and TIME. Read SHOW SEQUENCES in the selected database, preserve group unit settings, omit volatile allocation values from conflict checks, and reject parameter editing of TIME sequences or implicit type conversion.
- Add DoltgreSQL sequence browsing and the existing definition workspace, with PostgreSQL quoting and parameter validation. Disable parameter ALTER and sequence rename, which DoltgreSQL 1.4 does not implement.

## 中文

- 新增 PolarDB-X / DRDS、DoltgreSQL 独立连接入口与序列功能。
- 补齐 GreatSQL 序列目录、属性、定义、新建、修改、删除和工作区草稿恢复。
- PolarDB-X 按序列类型生成定义和修改草稿；TIME 序列只读，修改既有序列不默认重置起点或切换类型。

See [sequence objects](sequence-objects.md) for prerequisites, product boundaries and validation evidence.

---

# Quesail 0.57.7 · 对象列表布局

- 移除对象页工具栏下方的连接与数据库路径栏，让列表表头紧接工具栏。
