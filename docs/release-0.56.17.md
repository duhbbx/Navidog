# Navidog 0.56.17

## English

- Open Users and Privileges from the Users toolbar or a connection menu. Account and role lists, direct grants, role membership and change previews use the server’s own catalog and commands. Restored account tabs wait for an explicit refresh.
- PostgreSQL-family and CockroachDB adapters handle login roles and object permissions. SQL Server manages database users and roles as well as instance logins and server roles, with grant, deny and revoke statements. Oracle-compatible adapters manage users, roles, system grants and object grants. SQL Server server logins may be mapped to database users by name.
- The catalog also supports ClickHouse, H2, Db2, MySQL-compatible servers, Doris and StarRocks. Db2 users are provisioned externally. Available metadata and actions can vary by server version, configuration and connection privileges.
- MongoDB manages users and roles in the selected database, including collection privileges on custom roles. Redis uses server ACL users and command, key and channel rules. SQLite and DuckDB display file access guidance. Existing MySQL and MariaDB user management remains available.

## 简体中文

- 从顶部「用户」或连接右键菜单打开「用户与权限」。工作台按数据库类型显示用户、角色及直接授权，并在提交前预览原生命令。恢复标签页后可以手动刷新目录。
- PostgreSQL 系和 CockroachDB 提供登录角色与对象权限管理。SQL Server 可在数据库级和实例级之间切换，管理数据库用户、数据库角色、实例登录和服务器角色，支持授权、拒绝及撤权。Oracle 兼容库提供用户、角色、系统权限和对象权限管理。
- ClickHouse、H2、Db2、MySQL 兼容库、Doris 和 StarRocks 使用各自的原生目录和语法。Db2 用户由外部服务创建，各服务器版本、配置与当前连接权限会影响可读取的目录和可执行的操作。
- MongoDB 支持当前数据库的用户、角色和自定义角色的集合权限。Redis 支持 ACL 用户以及命令、键和频道规则。SQLite、DuckDB 提供文件访问说明。原有 MySQL、MariaDB 用户管理入口可继续使用。
