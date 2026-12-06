# Navidog 0.57.98

- 修复 MinGW 8.1 编译 Spanner 变更流、Athena 表属性及 Vitess 对象检查时的兼容问题。
- 统一对象管理、远程 SQLite 和结果集界面的 Qt 5、Qt 6 兼容用法。
- 补齐 Linux GCC 所需的标准库声明，并为 MSVC 的 SQL 编译器目标启用大对象文件支持。
- 消除 MSVC 编译 Spanner 时间间隔处理时的类型名称冲突。
