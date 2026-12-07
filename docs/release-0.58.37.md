# Navidog 0.58.37

## 中文

- etcd v2 支持按目录搜索名称和键值，持续返回匹配。从目录、搜索和查询结果可新增、编辑和删除键，也可新建目录或删除空目录。
- 键更新和删除使用 modifiedIndex 核对当前版本。TTL 可在写入时指定，结果显示当前 TTL 和到期时间。
- 用户与权限工作区支持用户、密码、角色和单键或前缀授权。创建用户时请选择已有角色，使服务器按新建请求处理。
- 支持查看成员统计、检查健康状态、键监听，以及结果内离线 WHERE 和 CSV、JSON 导出。

## English

- Search etcd v2 directory paths and key values with streamed results. Create, edit, and delete keys from the catalog and results. Create directories and remove empty directories.
- Key updates and deletes check the modified index. Set a TTL when writing and inspect the live TTL and expiration time in query results.
- Manage users, passwords, roles, and permissions for exact keys or prefixes. Assign an initial role when creating a user so the server uses the create operation.
- Inspect member statistics and health, watch keys, filter cached results with WHERE, and export results as CSV or JSON.
