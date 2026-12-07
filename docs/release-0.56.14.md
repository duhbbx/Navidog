# Quesail 0.56.14

## English

- MySQL and MariaDB have a dedicated Users and Privileges workspace. Browse accounts by user, host or lock status, read authentication metadata and server grants, and manage account creation, host changes, password resets, locking and deletion.
- Grant and revoke selected privileges at global, database or table scope after reviewing the generated SQL. Database names are treated as literal scopes. The workspace masks credentials in previews and removes authentication hashes from MariaDB grant output.

## 简体中文

- MySQL 和 MariaDB 新增「用户与权限」工作台。可按用户名、主机和锁定状态筛选，查看认证信息及现有授权，并新建用户、修改主机和密码、锁定、解锁或删除账号。
- 支持全局、数据库和单表范围的授权及撤权。执行前核对 SQL，库名按字面范围处理。密码在预览中隐藏，MariaDB 授权明细中的认证哈希会移除。
