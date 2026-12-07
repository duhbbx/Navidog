# Quesail 0.58.33

## 中文

- Qdrant 接入集合、别名、向量字段和属性索引目录。对象名称与描述可搜索，目录变更后会刷新缓存。
- 查询工作区支持原生向量查找、按 ID 读取、属性筛选、点数统计和分页。结果可按属性执行离线 WHERE，保留无符号 64 位点 ID 和下一页偏移。
- 对象菜单支持管理集合、别名和属性索引。点表单支持写入、属性更新和按 ID 或条件删除。
- 兼容版保留 Milvus 大整数的显示精度。需要精确提交大整数时，可使用当前应用版本或在查询条件中传入整数表达式。

## English

- Browse Qdrant collections, aliases, vector fields, and payload indexes. Search catalog names and descriptions with automatic cache invalidation after catalog changes.
- Run vector searches, ID lookups, payload filters, counts, and paged reads. Apply cached WHERE filters to payload fields. Unsigned 64-bit point IDs and page offsets retain their exact values.
- Manage collections, aliases, and payload indexes from their object menus. Point forms support upserts, payload updates, and deletes by ID or filter.
- The legacy build preserves display precision for wide Milvus integers. Submit wide integers through a filter expression or the current application build.
