# Navidog 0.57.19

- Add a visual sequence parameter dialog: fill engine-specific fields, inspect generated SQL and execute it explicitly. Numeric fields retain exact integers beyond JavaScript/64-bit limits.
- Add visual create/edit actions to the navigation tree and object list; retain the separate SQL definition editor and its unsaved drafts.
- Generate only changed ALTER clauses, without START/RESTART or implicit type conversion. Honor read-only connections, unsupported ALTER operations, legacy Gauss MAXVALUE-only edits, typed PolarDB sequences and Spanner counter/skip-range syntax.
- Execute through the existing background source service with fresh identity/baseline checks. Retain input on errors; cancellation or uncertain results require server reconciliation before retrying. Refresh sequence catalogs and mark existing definition drafts for reload after changes.

## 中文

- 序列菜单新增可视化新建和参数编辑，填写参数后实时预览 SQL，点击“执行 SQL”才提交。
- 保留“编辑定义”和 SQL 草稿；修改已有序列只提交改变的参数，不默认重置起点或切换类型。
- 按数据库、版本及序列类型显示适用参数；不支持修改的序列提供参数查看和可视化新建。

See [sequence objects](sequence-objects.md) for capability boundaries and validation.
