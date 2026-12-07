# Navidog 0.58.40

## 中文

- Nacos 3.x 连接支持浏览命名空间、分页读取配置和查看配置发布历史，可按名称、注释和配置内容搜索。
- 可在目录、搜索结果和查询结果编辑配置。更新时带上已读取的 MD5，创建和删除前核对服务端状态。并发创建或删除时，仍受 Nacos 发布接口的覆盖行为限制。
- 支持命名空间属性与增删改。删除前检查配置和服务均为空。默认命名空间受保护。
- 默认鉴权插件支持用户、角色和资源权限管理。密码通过绑定参数提交。

## English

- Browse Nacos 3.x namespaces, page through configurations, and read configuration history. Search names, descriptions, or configuration contents.
- Manage configurations from the catalog and results. Updates carry the loaded MD5. Creation and deletion check server state before submitting. Concurrent creation and deletion retain the Nacos publish API’s upsert semantics.
- Inspect, create, update, and delete namespaces. Deletion checks for configurations and services. The default namespace is protected.
- Manage local users, roles, and resource permissions when the default authentication plugin is enabled. Passwords are passed as bound parameters.
