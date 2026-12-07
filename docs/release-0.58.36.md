# Navidog 0.58.36

## 中文

- etcd v3 支持按键名或键值搜索，分页读取固定 Revision 并持续返回匹配。值搜索可在连接设置中通过键前缀缩小范围。
- 可以从目录、搜索结果和查询结果新增、编辑或删除键。支持文本和 Base64，编辑和删除通过原生事务核对修改 Revision。可以保留、绑定或解除现有租约。
- 用户与权限工作区可管理用户、角色和密码，按单键或键前缀授予读写权限。
- 从目录可以启动键监听、查看成员状态和检查健康状态。查询结果支持离线 WHERE 筛选及 CSV、JSON 导出。

## English

- Search etcd v3 keys by name or value and stream matches while paging at a fixed revision. Narrow value searches with a connection key prefix.
- Create, edit, and delete keys from the catalog, search results, and query results. Enter text or Base64 and use revision-checked writes. Keep, attach, or remove an existing lease.
- Manage users, roles, passwords, and read or write permissions for exact keys or key prefixes.
- Start a key watch and inspect member status or health from the catalog. Filter cached query results with WHERE and export results as CSV or JSON.
