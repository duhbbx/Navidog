# Navidog 0.55.55

## English

- SQL Server metadata refresh reads the selected database's compatibility level in the background. The editor uses the verified database settings for syntax diagnostics, completion and formatting.
- Named windows follow the selected database's case sensitivity. Changing the query's database switches the compiler context, and cached settings are scoped to their original database.
- The metadata cache retains the compatibility level. When database properties are unavailable, the editor continues with its server-version settings and the existing object metadata.

## 简体中文

- SQL Server 后台元数据刷新读取当前数据库的兼容级别。编辑器将已核实的数据库设置用于语法诊断、补全和格式化。
- 命名窗口遵循当前数据库的大小写规则。切换查询数据库时会一并切换编译上下文，缓存设置按原数据库使用。
- 元数据缓存保存兼容级别。数据库属性暂时不可读时，编辑器继续使用服务端版本设置和已有对象元数据。

[SQL Server database compatibility](https://learn.microsoft.com/en-us/sql/t-sql/queries/select-window-transact-sql)
