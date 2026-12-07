# Quesail 0.57.22

- Remove trailing ellipses from button, toolbar and menu action names throughout the desktop app, including navigation context menus, SQL tools, connection management, exports, SSH/SFTP and driver settings.
- Stop appending ellipses to generated object actions. Keep action names consistent when buttons change their labels or appear in overflow menus.
- Preserve progress messages, search placeholders and truncated-content indicators. Dialogs, confirmations and action behavior remain unchanged.
- Record the naming rule in the repository's [UI conventions](ui-conventions.md).
- Keep Settings in the Tools menu on macOS so Qt does not rename it to Preferences with an ellipsis; keep Cmd/Ctrl + comma available.

## 中文

- 全局移除按钮、工具栏和菜单操作名称末尾的“…”或“...”，覆盖对象导航、SQL 工具、连接管理、导入导出、SSH/SFTP 和驱动设置。
- 动态生成的对象操作也不再追加省略号，按钮状态恢复及工具栏溢出菜单使用一致名称。
- 保留加载进度、搜索输入提示和内容截断标记；操作流程及确认对话框保持不变。
- 将命名规则写入仓库的[界面交互规范](ui-conventions.md)，后续新增操作遵守同一规则。
- macOS 的“设置”保留在“工具”菜单，避免 Qt 自动改成带省略号的“首选项”；继续支持 Cmd/Ctrl + 逗号快捷键。
