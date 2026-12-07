# Quesail 0.58.74

- Edit the query of an existing OSCAR materialized view when it has a populated, on-demand complete refresh and the connected user owns it. The workflow verifies the original view and rebuilds it in a transaction using restrictive deletion.
- The editor preserves column names, the tablespace, and the query rewrite setting. It requires support for transactional DDL. Views with separate grants, indexes, triggers, comments, or a refresh job require their original migration workflow.

## 中文

- 神通 OSCAR 支持编辑已填充、按需全量刷新且由当前用户拥有的物化视图。事务内核对原视图，限制删除并重建。
- 保留列名、表空间和查询重写设置，并核对 JDBC 驱动支持事务内 DDL。带独立授权、索引、触发器、注释或定时刷新任务的视图继续使用原迁移流程。
