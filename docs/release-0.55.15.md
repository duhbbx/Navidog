# Navidog 0.55.15

- Parse and format TiDB RECOVER TABLE by name or DDL job ID, FLASHBACK TABLE, and FLASHBACK DATABASE. Preserve qualified historical names, replacement names, and job numbers in the model.
- Suggest historical names from matching DROP or TRUNCATE statements earlier in the editor. Check a known destination collision before execution and refresh the object tree after a successful restore.
- Verify syntax, restored table definitions, and implicit commit behavior in TiDB 8.5.3. The standalone test uses mock storage, which does not retain dropped rows.

## 中文

- 支持 TiDB 按表名或 DDL 作业号执行 RECOVER TABLE，并解析和格式化 FLASHBACK TABLE 与 FLASHBACK DATABASE。在模型中保留历史限定名、目标名及作业号。
- 补全同一脚本前文中 DROP 或 TRUNCATE 涉及的历史对象名，检查已知的目标名称冲突，恢复成功后刷新对象树。
- 已在 TiDB 8.5.3 验证语法、恢复的表结构和隐式提交行为。独立测试使用模拟存储，无法验证已删除数据行的恢复。
