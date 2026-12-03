# Navidog 0.55.84

## English

- Added a dedicated Db2 LUW SQL frontend for the CLI and the desktop editor, local analysis and conversion.
- Parse and format common SELECT, VALUES and DML statements, including Db2 pagination. Metadata binding and completion preserve Db2 uppercase folding and quoted identifier case.
- Preserve FOR READ ONLY, OPTIMIZE FOR and statement isolation and retained-lock options in the AST and IR. Conversion reports when it cannot preserve them, and the local optimizer defers these statements to the database.
- Cross-dialect NULL ordering requires sufficient evidence. Native Db2 execution of these additions remains unverified.

## 简体中文

- 增加独立的 Db2 LUW SQL 前端，供命令行、桌面编辑器、本地分析和转换使用。
- 支持常用 SELECT、VALUES、DML 及 Db2 分页语法。元数据校验与补全按 Db2 规则处理普通标识符和引号内的大小写。
- AST 和 IR 保留只读游标、优化目标行数、语句隔离级别和持有锁选项。无法等价转换时会指出具体原因，涉及这些选项的优化由数据库执行。
- 跨方言转换会检查 NULL 排序能否保持一致。这些新增功能尚未做 Db2 实库验证。
