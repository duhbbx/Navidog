# Quesail 0.57.44

- OceanBase MySQL table data pages support transactional editing and eligible cached query edits. Cached changes verify the tenant, table, tablets, and original row values. Table tools support bound CSV import and consistent data export.
- OceanBase MySQL supports bound routine calls, assisted routine debugging, view renames, and independent view compilation on 5.0.1 or later. Supported servers can browse, create, change settings, refresh, and drop materialized views.
- The OceanBase MySQL tablespace catalog lists logical tablespaces or encryption IDs, depending on permissions. Tablespaces can be created, encrypted, decrypted, and dropped. Database and new-user defaults are available on 5.0.1 or later.

The release was built and checked offline. Live verification is pending.

## 简体中文

- OceanBase MySQL 接入表数据页事务编辑和适用单表查询的缓存编辑。缓存提交时校验租户、表、分区 tablet 和原始行。表工具支持绑定参数导入 CSV 和一致性数据导出。
- 支持绑定参数调用例程、辅助调试、重命名视图。5.0.1 起支持独立编译视图。适用版本可浏览、新建、设置、刷新和删除物化视图。
- 表空间目录按权限展示租户逻辑表空间或加密 ID。支持创建、加密、解密和删除逻辑表空间。5.0.1 起可为数据库和新建用户设置默认表空间。

已完成构建与离线检查，实库验证待核。
