# Quesail 0.57.99

- The OceanBase connection card shows its configured MySQL or Oracle compatibility mode. Confirmed built-in namespaces follow the system-object visibility setting and cannot be deleted from the navigator.
- The navigation tree places supported account and tablespace workbenches under the connection, omits namespace counts on connection rows, and distinguishes keys, checks, and tablespaces.
- Connection forms can fetch and refresh database names on demand while keeping the field editable. The connection-test status keeps its footer layout stable.
- Table design uses amber for pending SQL, decorates primary-key fields, validates common MySQL-family foreign-key mismatches, and keeps generated trigger targets synchronized with draft table names.
- Connection-edit confirmation lists tabs with their icons. Namespace and source-object deletion dialogs wait for the database response. Tall navigation menus wrap into columns when available space is limited.

## 中文

- 统一普通图标文字按钮的左右留白。按钮宽度按当前字体计量，下拉按钮继续为菜单箭头保留空间。
- OceanBase 连接卡片显示配置的 MySQL 或 Oracle 兼容模式。已确认的内置命名空间和 OBShell 的 `ocs` 库遵循系统对象显示设置，并受导航删除保护。OceanBase 社区版保留表空间只读目录入口。
- 连接下集中展示已支持的用户与权限和表空间入口，连接行省略命名空间计数。主键、检查和表空间采用各自图标。
- 连接表单支持手填初始数据库或主动获取、刷新列表。测试结果更新保持底部布局稳定。
- 表设计以黄色显示待执行 SQL，为主键列显示钥匙图标，校验 MySQL 兼容外键常见的不匹配，并让草稿触发器的目标随表名更新。
- 编辑连接前关闭标签的确认框展示标签图标。删除数据库、Schema 和源码对象时等待服务端结果。过长的导航菜单可分列。
