# Navidog 0.56.15

## English

- MySQL and MariaDB databases have a Triggers folder in the navigation tree. Database and table trigger lists show the owning table, timing and event.
- Trigger menus support creating, editing, reading definitions, deleting, properties, refresh and copying names. The definition editor supports compound trigger bodies and restores local drafts. Triggers have no direct-call or enable/disable controls.
- Editing checks the server definition and trigger group before rebuilding. It preserves the definer, SQL mode, client character set, connection collation and relative execution order unless the definition explicitly changes the ordering, table, event or timing. Failed rebuilds attempt to restore the original definition and order.

## 简体中文

- MySQL、MariaDB 数据库在左侧导航中提供“触发器”分类，数据库级与表级列表显示所属表、触发时机及事件。
- 触发器菜单支持新建、设计／编辑定义、查看定义、删除、属性、刷新和复制名称。定义编辑器支持复合语句和本地草稿恢复，不提供触发器直接调用或启用／禁用操作。
- 修改前核对服务器定义及触发器组，重建时保留定义者、SQL 模式、客户端字符集、连接排序规则及相对执行顺序；显式改变顺序、表、事件或时机时按新定义执行。重建失败时尝试恢复原定义和顺序。
