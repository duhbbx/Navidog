# Navidog 0.58.34

## 中文

- Weaviate 接入集合、属性、租户和索引目录。对象搜索按名称和描述返回结果，并复用有效的本地目录缓存。
- 查询工作区支持 UUID 查找、对象浏览和 GraphQL 向量或文本检索。多租户集合需要明确选择租户。查询结果支持离线 WHERE 筛选及 CSV 和 JSON 导出。
- 可浏览和修改集合定义、添加属性、管理租户及增删改对象。具有相应版本的服务器支持集合别名和独立属性索引操作，可查看异步索引任务状态。
- 用户与权限工作区支持数据库用户、角色和集合授权。创建或轮换 API 密钥后会单独显示新密钥。

## English

- Browse Weaviate collections, properties, tenants, and indexes. Search catalog names and descriptions using the current local metadata cache.
- Look up objects by UUID, page through results, and run GraphQL vector or text searches. Multi-tenant collections require an explicit tenant. Filter cached results with WHERE and export them as CSV or JSON.
- View and change collection definitions, add properties, manage tenants, and edit objects. Collection aliases and independent property index operations are available on compatible server versions, with status for asynchronous index tasks.
- Manage database users, roles, and collection permissions. The accounts workspace displays the new API key after creation or rotation.
