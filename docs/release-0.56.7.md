# Navidog 0.56.7

## English

- Integrates the SQL dialect and optimizer updates with main's workspace performance improvements, including deferred query analysis, result previews, reusable data-page readers, and background draft writes.
- Completion handles long runs of ordinary SELECT statements while preserving tracked schema changes. Metadata reads can run alongside server refreshes, and requests superseded by a schema change are retried.
- Adds version-aware Oracle joined DELETE and set operations, TiDB TTL, Db2 routine paths, and PostgreSQL generated column checks. PostgreSQL plan previews can show serializable alternatives selected by the cost planner.
- UOS, Kylin, and HarmonyOS release builds produce versioned packages. The release workflow verifies the source build and asset names before attaching packages.

## 简体中文

- 将 SQL 方言和优化器改进与主干的工作区性能改动合并，包含按需生成查询分析、结果预览、复用数据翻页连接和后台写入草稿。
- 长脚本中连续出现的普通 SELECT 不会耗尽补全上下文预算。元数据磁盘读取与服务器刷新可并行，失效的补全请求会重试。
- 新增或扩展版本感知的 Oracle 联表 DELETE 和集合运算、TiDB TTL、Db2 例程搜索路径及 PostgreSQL 生成列检查。PostgreSQL 的计划 SQL 可展示代价优化器选中且能生成 SQL 的候选。
- 统信 UOS、麒麟和鸿蒙支持生成带版本号的发布包。发布工作流会核对构建来源和包名后再附加文件。
