# Quesail 0.58.35

## 中文

- 在 ChromaDB 左侧目录浏览租户内的数据库、集合、字段和索引配置。对象搜索支持名称和描述，并读取有效的本地缓存。
- 查询工作区支持按 ID、元数据和文档条件查询记录、按偏移量分页，以及相似向量检索。结果可使用本地 WHERE 筛选，并导出为 CSV 或 JSON。
- 支持新建租户和数据库，管理集合及其元数据，使用 JSON 表单增删改记录。删除数据库会同时删除其集合。删除数据库或集合前会核对 UUID。
- 租户显示名称和集合 Fork 取决于服务部署支持。Chroma REST 写入新记录时需要提供向量。

## English

- Browse ChromaDB databases, collections, fields, and index configuration within a tenant. Search object names and descriptions using current cached metadata.
- Look up records by ID, metadata, or document conditions, page by offset, and run vector similarity queries. Apply a cached WHERE filter and export results as CSV or JSON.
- Create tenants and databases, manage collections and metadata, and edit records with JSON forms. Deleting a database deletes its collections. The app verifies the UUID before deleting a database or collection.
- Tenant display names and collection forks depend on server support. The Chroma REST API requires embeddings when adding records.
