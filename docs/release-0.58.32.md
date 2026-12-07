# Quesail 0.58.32

## 中文

- Milvus REST v2 接入数据库、集合、字段、索引和分区目录。对象搜索支持名称和注释，可复用有效的本地目录缓存，目录写入后会刷新。
- 查询工作区支持标量筛选、主键查找、相似度检索和结果内 WHERE 筛选。结果支持 CSV 和 JSON 导出，保留长整型 ID 与向量数组。
- 对象菜单提供 JSON 命令模板，用于管理数据库、集合、字段、分区、索引和实体。字段和索引属性操作取决于 Milvus 服务端版本，只读连接仅开放查看和搜索。
- 实体表单支持插入、更新或插入，以及按条件删除。修改或删除前核对完整的数据库、集合和分区名称。
- 用户与权限工作区支持浏览和管理 Milvus 用户、角色、成员关系及权限。密码通过参数传递，预览只显示掩码。

## English

- Browse Milvus REST v2 databases, collections, fields, indexes, and partitions. Search names and descriptions using the current catalog cache, which is invalidated after catalog changes.
- Run scalar queries, primary-key lookups, and similarity searches. Filter cached rows using WHERE and export results as CSV or JSON with exact int64 IDs and vector arrays.
- Object menus provide JSON templates for database, collection, field, partition, index, and entity operations. Field and index property changes depend on the server version. Read-only connections support browsing and search.
- The entity form supports insert, upsert, and filtered delete. Upserts and deletes require confirmation of the complete target scope.
- Browse and manage Milvus users, roles, membership, and privileges in the accounts workspace. Passwords are bound separately and masked in previews.
