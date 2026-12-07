# Quesail 0.57.19

- Show the workspace tab dropdown only when tabs overflow; its menu and search include only folded tabs. Close the overflow menu when all tabs fit, while Cmd/Ctrl + P continues to search every workspace tab.
- Add a visual sequence parameter dialog: fill engine-specific fields, inspect generated SQL and execute it explicitly. Numeric fields retain exact integers beyond JavaScript/64-bit limits.
- Add visual create/edit actions to the navigation tree and object list; retain the separate SQL definition editor and its unsaved drafts.
- Generate only changed ALTER clauses, without START/RESTART or implicit type conversion. Honor read-only connections, unsupported ALTER operations, legacy Gauss MAXVALUE-only edits, typed PolarDB sequences and Spanner counter/skip-range syntax.
- Execute through the existing background source service with fresh identity/baseline checks. Retain input on errors; cancellation or uncertain results require server reconciliation before retrying. Refresh sequence catalogs and mark existing definition drafts for reload after changes.
- Include `<utility>` explicitly in SQL parser sources using `std::exchange`, fixing GCC compilation without relying on indirect standard-library includes.

## 中文

- 工作区标签栏的下拉箭头只在有标签页因空间不足而收起时显示。
- 下拉菜单及其搜索范围只包含已收起的标签页。窗口扩大到可以显示全部标签页时，自动关闭已打开的溢出菜单。
- 使用 Cmd/Ctrl + P 可继续搜索所有工作区标签页。
- 序列菜单新增可视化新建和参数编辑，填写参数后实时预览 SQL，点击“执行 SQL”才提交。
- 保留“编辑定义”和 SQL 草稿；修改已有序列只提交改变的参数，不默认重置起点或切换类型。
- 按数据库、版本及序列类型显示适用参数；不支持修改的序列提供参数查看和可视化新建。
- 补齐 SQL 解析器的 `<utility>` 头文件，修复 GCC 下 `std::exchange` 的编译失败。

See [sequence objects](sequence-objects.md) for capability boundaries and validation.
