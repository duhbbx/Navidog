# Navidog 0.57.21

- Add **Launch settings** under **Driver manager → JDBC and Java → Java runtime**. Configure the initial/maximum heap, one JVM option per line, and environment variable overrides/removals, with a live JVM argument preview.
- Keep the default maximum heap at 384 MiB per Java helper; leave the initial heap automatic. Save launch settings separately from the selected Java installation and restore defaults without changing the system environment.
- New Java helpers use the saved configuration. Existing JDBC connections keep their original process; changed configurations are not silently attached to an older shared helper. Preserve vendor-specific JVM options and Spanner environment handling.
- Fix GCC standard-header dependencies, Qt 5 routine-name list assignment and overloaded combo-box signals found by the cross-platform release builds. Include the sequence parameter forms and workspace changes from [0.57.19](release-0.57.19.md), and clear SQL formatting completion notices from [0.57.20](release-0.57.20.md).

## 中文

- 在“驱动管理 → JDBC 与 Java → Java 运行时”新增“启动配置”，统一设置初始堆、最大堆、额外 JVM 参数，以及环境变量覆盖和移除，并实时预览 JVM 参数。
- 默认每个 Java 辅助进程最大堆为 384 MiB，初始堆自动。配置单独保存，支持恢复默认，不修改系统环境或 Java 运行时来源。
- 保存后新建 Java 辅助进程使用新配置，已有连接继续使用原进程。保留驱动专用参数和 Spanner 环境处理。
- 修复发布构建发现的 GCC 头文件、Qt 5 列表赋值和下拉控件信号重载兼容性问题；包含序列可视化参数编辑、此前的工作区改进及格式化完成提示清理。

Usage and scope: [Java launch settings](../BUILDING.md#java-launch-settings).

## Validation

- All 26 local CTest targets passed (81.57 seconds), including JDBC, UI, sequence, view, routine, package and SQL compiler coverage.
- Owned H2 helpers verified actual JVM heap limits after a 128-to-192 MiB setting change, properties containing spaces, environment overrides/removals, reuse with unchanged configuration and uninterrupted existing connections.
- UI tests covered the real driver-manager entry, live parameter previews, invalid settings and duplicate variable names, explicit saving, cancellation and restoring defaults. No saved user database was contacted.
