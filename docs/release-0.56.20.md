# Navidog 0.56.20

## 简体中文

- 数据库搜索默认使用“全部”范围，一次搜索数据、对象和字段名称、定义及注释；仍可单独指定范围和匹配方式。
- 数据库留空时搜索连接下可访问的数据库，Schema 留空时覆盖相应库内的 Schema。连接、数据库和 Schema 提供统一搜索入口。
- 为全部受支持数据库开放搜索，按 MySQL、PostgreSQL、Oracle、SQL Server、JDBC、分析型数据库及文件数据库分别处理目录和数据查询。Redis 支持跨非空逻辑库搜索键名与值，MongoDB 支持跨库集合、文档字段、值和集合／索引定义搜索。
- 结果标明命中范围和注释摘要；定义和注释可复用本地缓存。单库或单表权限不足会提示并继续其余范围，支持停止并限制结果内存。
- 目录读取、定义长度和结果数量均有上限；MongoDB 每集合最多读取 2000 个文档，Redis 每键最多读取 100 项、每项 64 KiB。达到上限会明确提示结果可能不完整。数据库本身不支持的 SQL 对象类型不会虚构。

## English

- Database search defaults to All: data, object and column names, definitions, and comments. Individual scopes and literal matching modes remain available.
- Leaving the database blank searches accessible databases on the connection; leaving the schema blank covers schemas within that database. Search actions are available across supported database families, including Redis and MongoDB.
- Results show matching scopes and comment excerpts. Definitions and comments can be reused from the local cache. Permission failures are reported per scope while other searches continue; work stays cancellable and memory bounded.
- Catalogs, definition sizes and displayed results have limits. MongoDB scans up to 2,000 documents per collection; Redis reads up to 100 items per key and 64 KiB per item. Partial results are reported explicitly.
