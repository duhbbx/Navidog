# Quesail 0.56.88

## 中文

- 对象搜索的内容、类型和匹配方式采用留白更充足的布局。可以收起搜索条件栏，也可以拖动分隔线调整栏宽。工作区会记住每个搜索页的栏宽和折叠状态。
- 恢复搜索页时，后台会按连接类型重新读取数据库和 Schema 列表，并保留已选范围。需要重新验证的连接可点击「刷新目录」。
- 数据库命令行补全读取目录元数据。MySQL 系列和 SQL Server 的补全可跟随 `USE` 切换后的数据库。结果按列宽对齐并支持横向滚动。首选项提供输入和输出字号及行数设置。

## English

- Object search gives content scopes, object types, and matching modes more room. Collapse the criteria sidebar or drag the divider to resize it. The workspace remembers each search tab's sidebar width and visibility.
- Restored search tabs refresh database and schema lists in the background based on the connection type while keeping the saved selections. Use Refresh Catalog when authentication is required.
- Database console completion uses catalog metadata and follows standalone `USE` statements in the MySQL family and SQL Server. Results align by column width and support horizontal scrolling. Preferences include input and output font sizes and row limits.
