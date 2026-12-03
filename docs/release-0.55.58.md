# Navidog 0.55.58

## English

- SQL conversion and local optimization use the connection's verified server version and database compatibility level. The conversion input editor uses the same options for diagnostics and completion.
- Conversion can validate and format the output for an independently selected target release. Oracle 19.28 and SQL Server database compatibility levels can be selected in the dialog. The CLI provides matching target version flags, including `--target-postgres-major`.
- Optimizer SQL previews are checked against the active server grammar before display. The local plan remains available when a preview cannot be generated for that server.

## 简体中文

- SQL 转换和本地优化沿用当前连接的服务器版本和数据库兼容级别。转换输入区的诊断与补全使用同一套选项。
- 转换可独立选择目标版本，并按目标规则校验和格式化。窗口提供 Oracle 19.28 和 SQL Server 数据库兼容级别选项。命令行提供 `--target-postgres-major` 等参数。
- 本地优化的 SQL 预览通过当前服务器的语法检查后才显示。即使预览无法生成，仍可查看本地执行计划。
