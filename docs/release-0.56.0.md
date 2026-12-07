# Quesail 0.56.0

## English

- Add Db2 LUW SET PATH and CURRENT PACKAGE PATH. Track the written SQL path separately from CURRENT SCHEMA and preserve its non-transactional lifetime in a script.
- Diagnose duplicate schemas, SYSPUBLIC and oversized serialized paths. Runtime USER, host variables and package paths are deferred. Routine resolution uses a verified catalog for the complete SQL path and ranks matching schemas in completion.

## 简体中文

- 支持 Db2 LUW 的 SET PATH 和 CURRENT PACKAGE PATH。SQL 路径与 CURRENT SCHEMA 分开维护，并在脚本的事务边界后保留。
- 检查重复模式、SYSPUBLIC 和超长路径。USER、宿主变量及包路径在运行时确定。例程绑定要求完整路径的目录信息已验证，补全会优先展示路径内的例程。
